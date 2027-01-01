#include "index/search.h"

#include "core/os.h"
#include "core/simd.h"
#include "core/utf.h"
#include "index/volumeindex_p.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <mutex>

namespace qtx {

namespace {

bool isLetter(char folded) { return folded >= 'a' && folded <= 'z'; }
char foldByte(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

// Rough frequency of a folded byte in file names; the scan looks for rare ones.
int commonness(char c)
{
    static constexpr std::string_view kOrder = "jqzxkvwyb~'()+,=@[]!#$%&;^`{}7968543hgufpmdlcsrnoiat2_-10 .e";
    const size_t at = kOrder.find(c);
    return at == std::string_view::npos ? 0 : static_cast<int>(at);
}

// Case-insensitive substring search for an ASCII needle that is folded already.
// Compares two needle bytes at their offsets for 16 positions at a time, and the
// whole needle only where both match.
class Finder {
public:
    explicit Finder(std::string needle) : needle_(std::move(needle))
    {
        for (size_t i = 1; i < needle_.size(); ++i) {
            if (commonness(needle_[i]) < commonness(needle_[a_]))
                a_ = i;
        }
        b_ = a_ == 0 ? needle_.size() - 1 : 0;
        for (size_t i = 0; i < needle_.size(); ++i) {
            if (i != a_ && commonness(needle_[i]) < commonness(needle_[b_]))
                b_ = i;
        }
    }

    size_t size() const { return needle_.size(); }

    bool matchesAt(const char *p) const
    {
        for (size_t i = 0; i < needle_.size(); ++i) {
            if (foldByte(p[i]) != needle_[i])
                return false;
        }
        return true;
    }

    // Calls found(position) for matches in ascending order. It returns the position to
    // continue from. Reads nothing outside [begin, end).
    template <typename Found>
    void scan(const char *begin, const char *end, Found found) const
    {
        const size_t n = needle_.size();
        if (static_cast<size_t>(end - begin) < n)
            return;
        const char *const last = end - n; // last possible start
        const char *p = begin;
#if QTX_SSE2
        const __m128i wantA = _mm_set1_epi8(needle_[a_]), wantB = _mm_set1_epi8(needle_[b_]);
        const __m128i caseA = _mm_set1_epi8(isLetter(needle_[a_]) ? 0x20 : 0);
        const __m128i caseB = _mm_set1_epi8(isLetter(needle_[b_]) ? 0x20 : 0);
        while (last - p >= 15) {
            const __m128i blockA = _mm_loadu_si128(reinterpret_cast<const __m128i *>(p + a_));
            const __m128i blockB = _mm_loadu_si128(reinterpret_cast<const __m128i *>(p + b_));
            const __m128i both = _mm_and_si128(_mm_cmpeq_epi8(_mm_or_si128(blockA, caseA), wantA),
                                               _mm_cmpeq_epi8(_mm_or_si128(blockB, caseB), wantB));
            auto mask = static_cast<unsigned>(_mm_movemask_epi8(both));
            const char *next = p + 16;
            while (mask) {
                const char *at = p + std::countr_zero(mask);
                mask &= mask - 1;
                if (n > 2 && !matchesAt(at))
                    continue;
                const char *resume = found(at);
                if (resume >= p + 16) {
                    next = resume;
                    break;
                }
                mask &= ~0u << (resume - p);
            }
            p = next;
        }
#endif
        while (p <= last)
            p = matchesAt(p) ? found(p) : p + 1;
    }

    bool in(std::string_view text) const
    {
        for (size_t i = 0; i + needle_.size() <= text.size(); ++i) {
            if (matchesAt(text.data() + i))
                return true;
        }
        return false;
    }

private:
    std::string needle_;
    size_t a_ = 0, b_ = 0;
};

bool isAscii(std::string_view s)
{
    return std::ranges::all_of(s, [](char c) { return static_cast<unsigned char>(c) < 0x80; });
}

std::string_view longestAsciiRun(std::string_view s)
{
    std::string_view best;
    for (size_t i = 0; i < s.size();) {
        size_t end = i;
        while (end < s.size() && static_cast<unsigned char>(s[end]) < 0x80)
            ++end;
        if (end - i > best.size())
            best = s.substr(i, end - i);
        i = end + 1;
    }
    return best;
}

struct Candidate {
    int32_t score;
    EntryId id;
};

bool isBetter(const Candidate &a, const Candidate &b)
{
    return a.score != b.score ? a.score > b.score : a.id < b.id;
}

// The best `limit` candidates, as a heap with the worst one on top.
class Best {
public:
    explicit Best(size_t limit) : limit_(limit) {}
    void add(Candidate c)
    {
        if (heap_.size() < limit_) {
            heap_.push_back(c);
            std::ranges::push_heap(heap_, isBetter);
        } else if (limit_ && isBetter(c, heap_.front())) {
            std::ranges::pop_heap(heap_, isBetter);
            heap_.back() = c;
            std::ranges::push_heap(heap_, isBetter);
        }
    }
    const std::vector<Candidate> &items() const { return heap_; }

private:
    size_t limit_;
    std::vector<Candidate> heap_;
};

// Calls found(position) for bytes >= 0x80 like Finder::scan: names that are pure ASCII
// cannot match a term without any ASCII part.
template <typename Found>
void scanNonAscii(const char *p, const char *end, Found found)
{
    while (p < end) {
#if QTX_SSE2
        if (end - p >= 16) {
            const auto mask = static_cast<unsigned>(
                _mm_movemask_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i *>(p))));
            p = mask ? found(p + std::countr_zero(mask)) : p + 16;
            continue;
        }
#endif
        p = static_cast<unsigned char>(*p) >= 0x80 ? found(p) : p + 1;
    }
}

class Matcher {
public:
    explicit Matcher(const Query &q) : query(q)
    {
        const std::string folded = foldCase(q.text);
        for (size_t i = 0; i < folded.size();) {
            const size_t end = std::min(folded.find(' ', i), folded.size());
            if (end > i)
                terms.push_back(folded.substr(i, end - i));
            i = end + 1;
        }
        // Scan for the longest ASCII part of any term; a name without it cannot match.
        size_t anchorTerm = 0;
        std::string_view anchor;
        for (size_t i = 0; i < terms.size(); ++i) {
            asciiTerms = asciiTerms && isAscii(terms[i]);
            if (const auto run = longestAsciiRun(terms[i]); run.size() > anchor.size()) {
                anchor = run;
                anchorTerm = i;
            }
        }
        if (!anchor.empty())
            scanner.emplace_back(std::string(anchor));
        for (size_t i = 0; i < terms.size(); ++i) {
            if (i != anchorTerm && asciiTerms)
                others.emplace_back(terms[i]);
        }
        for (const std::string &e : q.exts)
            exts.push_back(foldCase(e));
        whole = folded;
        while (!whole.empty() && whole.back() == ' ')
            whole.pop_back();
        filtered = q.mustAttrs || q.notAttrs || !q.exts.empty() || q.minSize || q.maxSize != UINT64_MAX
            || q.minMtimeMs != INT64_MIN || q.maxMtimeMs != INT64_MAX;
    }

    bool empty() const { return terms.empty() && !filtered; }

    // at: where the scanner hit, or null if there was no scan.
    bool nameMatches(std::string_view name, const char *at, std::string &scratch) const
    {
        if (terms.empty() || (at && asciiTerms && others.empty()))
            return true;
        if (at && asciiTerms)
            return std::ranges::all_of(others, [&](const Finder &f) { return f.in(name); });
        scratch.clear();
        appendFolded(scratch, name);
        return std::ranges::all_of(
            terms, [&](const std::string &t) { return scratch.find(t) != std::string::npos; });
    }

    bool metaMatches(const VolumeIndex::Impl &d, EntryId id, std::string_view name) const
    {
        if (!filtered)
            return true;
        const uint16_t attrs = d.attrs[id];
        if ((attrs & query.mustAttrs) != query.mustAttrs || (attrs & query.notAttrs))
            return false;
        if (d.size[id] < query.minSize || d.size[id] > query.maxSize)
            return false;
        const int64_t mtime = int64_t(d.mtime[id]) * 1000;
        if (mtime < query.minMtimeMs || mtime > query.maxMtimeMs)
            return false;
        if (exts.empty())
            return true;
        const size_t dot = name.rfind('.');
        if ((attrs & kDir) || dot == std::string_view::npos || dot == 0)
            return false;
        const std::string_view ext = name.substr(dot + 1);
        return std::ranges::any_of(exts, [&](const std::string &e) {
            return isAscii(ext) ? ext.size() == e.size() && std::ranges::equal(ext, e, {}, foldByte)
                                : foldCase(ext) == e;
        });
    }

    // Exact name, exact name without extension, prefix, word start, anywhere. Shorter
    // names win within a class, and folders win over files of the same rank.
    int32_t score(std::string_view name, const char *at, uint16_t attrs, std::string &scratch) const
    {
        int32_t rank = 0;
        if (!terms.empty()) {
            size_t where;
            if (at && asciiTerms && terms.size() == 1) {
                where = static_cast<size_t>(at - name.data());
            } else {
                scratch.clear();
                appendFolded(scratch, name);
                where = scratch.find(whole);
                if (where == std::string::npos)
                    where = scratch.find(terms.front());
            }
            const size_t end = where + whole.size();
            if (where == 0)
                rank = end == name.size() ? 4 : end < name.size() && name[end] == '.' ? 3 : 2;
            else if (where < name.size() && isWordStart(name, where))
                rank = 1;
        }
        return rank * 65536 - static_cast<int32_t>(name.size()) * 2 + ((attrs & kDir) ? 1 : 0);
    }

    const Query &query;
    std::vector<std::string> terms; // folded
    std::vector<Finder> scanner;    // none or one
    std::vector<Finder> others;     // the terms that the scan does not prove
    std::vector<std::string> exts;  // folded
    std::string whole;
    bool asciiTerms = true;
    bool filtered = false;

private:
    static bool isWordStart(std::string_view name, size_t at)
    {
        const auto alnum = [](char c) {
            return isLetter(foldByte(c)) || (c >= '0' && c <= '9') || static_cast<unsigned char>(c) >= 0x80;
        };
        const char before = name[at - 1], here = name[at];
        return !alnum(before) || (here >= 'A' && here <= 'Z' && !(before >= 'A' && before <= 'Z'));
    }
};

// Last id in [low, high) whose name starts at or before `offset`. Hits come in
// ascending order, so the answer is near `low`.
EntryId entryAt(const VolumeIndex::Impl &d, EntryId low, EntryId high, uint32_t offset)
{
    for (int i = 0; i < 4; ++i, ++low) { // dense hits: this name or one of the next few
        if (low + 1 == high || d.nameOff[low + 1] > offset)
            return low;
    }
    uint32_t step = 1;
    while (step < high - low && d.nameOff[low + step] <= offset) {
        low += step;
        step *= 2;
    }
    high = static_cast<EntryId>(std::min<uint64_t>(high, uint64_t(low) + step));
    const uint32_t *begin = d.nameOff.data();
    return static_cast<EntryId>(std::upper_bound(begin + low, begin + high, offset) - begin - 1);
}

} // namespace

SearchResult search(std::span<const IndexPtr> indexes, const Query &query, Jobs &jobs,
                    const CancelToken &token)
{
    const auto started = std::chrono::steady_clock::now();
    SearchResult result;
    const Matcher matcher(query);
    if (matcher.empty())
        return result;

    for (const IndexPtr &index : indexes) {
        if (!index)
            continue;
        const VolumeIndex::Reader reader(*index);
        const VolumeIndex::Impl &d = IndexAccess::impl(reader);
        EntryId under = d.root;
        if (!query.under.empty() && (under = d.find(query.under)) == kNoEntry)
            continue;

        std::mutex mutex;
        Best best(query.limit);
        uint64_t total = 0;
        constexpr size_t kShard = 32768;
        jobs.parallelFor(d.count(), kShard, [&](size_t first, size_t last) {
            if (token.cancelled())
                return;
            Best mine(query.limit);
            uint64_t count = 0;
            std::string scratch;
            const auto consider = [&](EntryId id, const char *at) {
                if ((d.attrs[id] & kDead) || id == d.root)
                    return;
                const std::string_view name = d.name(id);
                if (!matcher.nameMatches(name, at, scratch) || !matcher.metaMatches(d, id, name))
                    return;
                if (under != d.root && (id == under || !d.isInside(id, under)))
                    return;
                ++count;
                mine.add({matcher.score(name, at, d.attrs[id], scratch), id});
            };

            const auto end = static_cast<EntryId>(last);
            const char *pool = d.pool.data();
            const char *const from = pool + d.nameOff[first];
            const char *const to = pool + (last < d.count() ? d.nameOff[last] : d.pool.size());
            auto cursor = static_cast<EntryId>(first);
            const auto hit = [&](const char *at, bool isAnchor) {
                cursor = entryAt(d, cursor, end, static_cast<uint32_t>(at - pool));
                consider(cursor, isAnchor ? at : nullptr);
                const std::string_view name = d.name(cursor);
                return name.data() + name.size() + 1;
            };
            if (matcher.terms.empty()) {
                for (auto id = static_cast<EntryId>(first); id < end; ++id)
                    consider(id, nullptr);
            } else if (matcher.scanner.empty()) {
                scanNonAscii(from, to, [&](const char *at) { return hit(at, false); });
            } else {
                matcher.scanner.front().scan(from, to, [&](const char *at) { return hit(at, true); });
            }
            const std::lock_guard lock(mutex);
            total += count;
            for (const Candidate &c : mine.items())
                best.add(c);
        });
        if (token.cancelled())
            return {};

        result.total += total;
        for (const Candidate &c : best.items()) {
            Hit hit{d.path(c.id), 0, d.size[c.id], int64_t(d.mtime[c.id]) * 1000,
                    static_cast<uint16_t>(d.attrs[c.id] & kStoredAttrs), c.score};
            hit.nameOff = static_cast<uint32_t>(hit.path.size() - d.name(c.id).size());
            result.hits.push_back(std::move(hit));
        }
    }
    std::ranges::sort(result.hits, [](const Hit &a, const Hit &b) {
        return a.score != b.score ? a.score > b.score : a.path < b.path;
    });
    if (result.hits.size() > query.limit)
        result.hits.resize(query.limit);
    result.ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    return result;
}

} // namespace qtx

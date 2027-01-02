#include "listing/dirview.h"

#include "core/hash.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <unordered_map>
#include <utility>

namespace qtx {

namespace {

constexpr size_t kCancelStride = 8192;

struct SortItem {
    uint64_t key;
    uint32_t index;
};

std::string_view extensionOf(std::string_view name)
{
    const size_t dot = name.rfind('.');
    return dot == std::string_view::npos || dot == 0 ? std::string_view{} : name.substr(dot + 1);
}

uint64_t loadBigEndian(const char *p, size_t available)
{
    unsigned char b[8] = {};
    std::memcpy(b, p, std::min<size_t>(available, 8));
    uint64_t v = 0;
    for (const unsigned char c : b)
        v = (v << 8) | c;
    return v;
}

// Orders items by key. Equal keys keep their order if the indexes were ascending.
void sortItems(std::span<SortItem> items, std::vector<SortItem> &scratch)
{
    if (items.size() < 1024) {
        std::ranges::sort(items, [](const SortItem &a, const SortItem &b) {
            return a.key != b.key ? a.key < b.key : a.index < b.index;
        });
        return;
    }
    std::array<std::array<uint32_t, 256>, 8> counts{};
    for (const SortItem &item : items) {
        for (size_t b = 0; b < 8; ++b)
            ++counts[b][(item.key >> (8 * b)) & 0xFF];
    }
    scratch.resize(std::max(scratch.size(), items.size()));
    std::span<SortItem> from = items, to = std::span(scratch).first(items.size());
    for (size_t b = 0; b < 8; ++b) {
        if (counts[b][(items[0].key >> (8 * b)) & 0xFF] == items.size())
            continue; // the same byte everywhere
        uint32_t start = 0;
        for (uint32_t &n : counts[b])
            start += std::exchange(n, start);
        for (const SortItem &item : from)
            to[counts[b][(item.key >> (8 * b)) & 0xFF]++] = item;
        std::swap(from, to);
    }
    if (from.data() != items.data())
        std::ranges::copy(from, items.begin());
}

// Sorts byte strings 8 bytes at a time: by the bytes at `depth`, then every run that
// is still equal by the next 8. Long common parts are therefore read only once.
struct KeySorter {
    const std::string &keys;
    const std::vector<size_t> &offsets;
    const CancelToken &token;
    std::vector<SortItem> items;
    std::vector<SortItem> scratch;

    size_t length(const SortItem &i) const { return offsets[i.index + 1] - offsets[i.index]; }

    void sort(size_t begin, size_t end, size_t depth)
    {
        if (token.cancelled())
            return;
        for (size_t i = begin; i < end; ++i) {
            const size_t from = offsets[items[i].index] + depth;
            items[i].key = loadBigEndian(keys.data() + from, length(items[i]) - depth);
        }
        sortItems(std::span(items).subspan(begin, end - begin), scratch);
        for (size_t i = begin; i < end;) {
            size_t run = i + 1;
            while (run < end && items[run].key == items[i].key)
                ++run;
            if (run - i > 1) {
                // Keys that end here were padded with zeros: they go first, by length.
                const auto at = [&](size_t n) { return items.begin() + static_cast<ptrdiff_t>(n); };
                const auto longer = std::partition(
                    at(i), at(run), [&](const SortItem &k) { return length(k) <= depth + 8; });
                std::sort(at(i), longer,
                          [&](const SortItem &a, const SortItem &b) { return length(a) < length(b); });
                const auto rest = static_cast<size_t>(longer - items.begin());
                if (run - rest > 1)
                    sort(rest, run, depth + 8);
            }
            i = run;
        }
    }
};

// Names in one folder often share a long prefix ("IMG_2024..."), so that part is
// stripped before sorting.
bool sortByName(const DirListing &listing, std::span<uint32_t> rows, const CancelToken &token)
{
    if (rows.size() < 2)
        return true;
    std::string keys;
    keys.reserve(rows.size() * 32);
    std::vector<size_t> offsets;
    offsets.reserve(rows.size() + 1);
    for (size_t i = 0; i < rows.size(); ++i) {
        if (i % kCancelStride == 0 && token.cancelled())
            return false;
        offsets.push_back(keys.size());
        appendNaturalKey(keys, listing.name(rows[i]));
    }
    offsets.push_back(keys.size());

    size_t common = offsets[1];
    for (size_t i = 1; i < rows.size() && common; ++i) {
        const size_t n = std::min(common, offsets[i + 1] - offsets[i]);
        const char *a = keys.data(), *b = keys.data() + offsets[i];
        if (n == common && std::memcmp(a, b, n) == 0)
            continue;
        common = static_cast<size_t>(std::mismatch(a, a + n, b).first - a);
    }

    KeySorter sorter{keys, offsets, token, std::vector<SortItem>(rows.size()), {}};
    for (size_t i = 0; i < rows.size(); ++i)
        sorter.items[i].index = static_cast<uint32_t>(i);
    sorter.sort(0, rows.size(), common);
    if (token.cancelled())
        return false;
    std::vector<uint32_t> sorted(rows.size());
    for (size_t i = 0; i < rows.size(); ++i)
        sorted[i] = rows[sorter.items[i].index];
    std::ranges::copy(sorted, rows.begin());
    return true;
}

// Rows are in name order already, so their position breaks ties.
template <typename Key>
void sortByNumber(std::span<uint32_t> rows, bool descending, Key keyOf)
{
    std::vector<SortItem> items(rows.size());
    for (size_t i = 0; i < rows.size(); ++i) {
        const uint64_t key = keyOf(rows[i]);
        items[i] = {descending ? ~key : key, static_cast<uint32_t>(i)};
    }
    std::vector<SortItem> scratch;
    sortItems(items, scratch);
    std::vector<uint32_t> sorted(rows.size());
    for (size_t i = 0; i < items.size(); ++i)
        sorted[i] = rows[items[i].index];
    std::ranges::copy(sorted, rows.begin());
}

void sortByType(const DirListing &listing, std::span<uint32_t> rows, bool descending)
{
    std::unordered_map<std::string, uint32_t> ids;
    std::vector<uint32_t> idOfRow(listing.entries.size());
    std::string extension;
    for (const uint32_t row : rows) {
        extension.clear();
        if (!(listing.entries[row].attrs & kDir))
            appendFolded(extension, extensionOf(listing.name(row)));
        idOfRow[row] = ids.try_emplace(extension, static_cast<uint32_t>(ids.size())).first->second;
    }
    std::vector<const std::pair<const std::string, uint32_t> *> order;
    for (const auto &item : ids)
        order.push_back(&item);
    std::ranges::sort(order, {}, [](const auto *item) { return std::string_view(item->first); });
    std::vector<uint32_t> rank(order.size());
    for (size_t i = 0; i < order.size(); ++i)
        rank[order[i]->second] = static_cast<uint32_t>(i);
    sortByNumber(rows, descending, [&](uint32_t row) { return rank[idOfRow[row]]; });
}

} // namespace

ViewPtr buildView(ListingPtr listing, ViewSpec spec, std::span<const uint64_t> folderSizes,
                  const CancelToken &token)
{
    auto view = std::make_shared<DirView>();
    const DirListing &l = *listing;
    const std::string filter = foldCase(spec.filter);
    std::vector<uint32_t> &rows = view->rows;
    rows.reserve(l.entries.size());

    std::string folded;
    for (uint32_t row = 0; row < l.entries.size(); ++row) {
        if (row % kCancelStride == 0 && token.cancelled())
            return nullptr;
        const Entry &e = l.entries[row];
        if ((e.attrs & kHidden) && !spec.showHidden)
            continue;
        if (!filter.empty()) {
            folded.clear();
            appendFolded(folded, l.name(row));
            if (folded.find(filter) == std::string::npos)
                continue;
        }
        if (e.attrs & kDir) {
            ++view->dirs;
        } else {
            ++view->files;
            view->bytes += e.size;
        }
        rows.push_back(row);
    }

    size_t split = 0;
    if (spec.dirsFirst) {
        std::vector<uint32_t> files;
        files.reserve(view->files);
        for (const uint32_t row : rows) {
            if (l.entries[row].attrs & kDir)
                rows[split++] = row;
            else
                files.push_back(row);
        }
        std::ranges::copy(files, rows.begin() + static_cast<ptrdiff_t>(split));
    }

    const auto sizeOf = [&](uint32_t row) -> uint64_t {
        if (!(l.entries[row].attrs & kDir))
            return l.entries[row].size;
        const uint64_t size = row < folderSizes.size() ? folderSizes[row] : kUnknownSize;
        return size == kUnknownSize ? 0 : size;
    };
    // Flipping the sign bit keeps times before 1970 in order as unsigned keys.
    const auto timeKey = [](int64_t ms) { return static_cast<uint64_t>(ms) ^ (uint64_t(1) << 63); };

    const std::span<uint32_t> all = rows;
    for (const std::span<uint32_t> group : {all.first(split), all.subspan(split)}) {
        if (!sortByName(l, group, token))
            return nullptr;
        switch (spec.key) {
        case SortKey::Name:
            if (spec.descending)
                std::ranges::reverse(group);
            break;
        case SortKey::Size:
            sortByNumber(group, spec.descending, sizeOf);
            break;
        case SortKey::Modified:
            sortByNumber(group, spec.descending,
                         [&](uint32_t row) { return timeKey(l.entries[row].mtimeMs); });
            break;
        case SortKey::Created:
            sortByNumber(group, spec.descending,
                         [&](uint32_t row) { return timeKey(l.entries[row].ctimeMs); });
            break;
        case SortKey::Type:
            sortByType(l, group, spec.descending);
            break;
        }
    }
    if (token.cancelled())
        return nullptr;
    view->listing = std::move(listing);
    view->spec = std::move(spec);
    return view;
}

std::vector<uint32_t> mapRows(const DirListing &from, const DirListing &to)
{
    LookupTable byName(to.entries.size()), byId(to.entries.size());
    for (uint32_t row = 0; row < to.entries.size(); ++row) {
        byName.insert(hashBytes(to.name(row)), row);
        if (to.entries[row].fileId)
            byId.insert(mixBits(to.entries[row].fileId), row);
    }
    std::optional<LookupTable> oldNames; // only needed once something was renamed
    const auto existedBefore = [&](std::string_view name) {
        if (!oldNames) {
            oldNames.emplace(from.entries.size());
            for (uint32_t row = 0; row < from.entries.size(); ++row)
                oldNames->insert(hashBytes(from.name(row)), row);
        }
        return oldNames->find(hashBytes(name), [&](uint32_t r) { return from.name(r) == name; })
            != LookupTable::kNone;
    };

    std::vector<uint32_t> map(from.entries.size(), UINT32_MAX);
    for (uint32_t row = 0; row < from.entries.size(); ++row) {
        const std::string_view name = from.name(row);
        const uint64_t id = from.entries[row].fileId;
        const uint32_t named =
            byName.find(hashBytes(name), [&](uint32_t r) { return to.name(r) == name; });
        if (named != LookupTable::kNone && (!id || to.entries[named].fileId == id)) {
            map[row] = named;
            continue;
        }
        const uint32_t moved = !id
            ? LookupTable::kNone
            : byId.find(mixBits(id), [&](uint32_t r) { return to.entries[r].fileId == id; });
        // Another hard link that was already listed is not a new name for this one.
        if (moved != LookupTable::kNone
            && (to.name(moved) == name || !existedBefore(to.name(moved))))
            map[row] = moved;
        else
            map[row] = named;
    }
    return map;
}

} // namespace qtx

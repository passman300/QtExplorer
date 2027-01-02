#include "ntfs/mftscan.h"

#include "core/utf.h"
#include "ntfs/mftrecord.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <mutex>
#include <new>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace qtx {

namespace {

class AlignedBuffer { // unbuffered reads need sector alignment
public:
    explicit AlignedBuffer(size_t bytes)
        : data_(static_cast<std::byte *>(::operator new(bytes, std::align_val_t(4096)))), size_(bytes)
    {
    }
    ~AlignedBuffer() { ::operator delete(data_, std::align_val_t(4096)); }
    AlignedBuffer(const AlignedBuffer &) = delete;
    AlignedBuffer &operator=(const AlignedBuffer &) = delete;
    std::span<std::byte> span() const { return {data_, size_}; }

private:
    std::byte *data_;
    size_t size_;
};

constexpr uint64_t alignDown(uint64_t v, uint64_t to) { return v & ~(to - 1); }
constexpr uint64_t alignUp(uint64_t v, uint64_t to) { return alignDown(v + to - 1, to); }

bool sound(const NtfsGeometry &g)
{
    const auto power = [](uint32_t v, uint32_t low, uint32_t high) {
        return std::has_single_bit(v) && v >= low && v <= high;
    };
    return power(g.sectorBytes, 512, 4096) && power(g.clusterBytes, g.sectorBytes, 2u << 20)
        && power(g.recordBytes, 1024, 4096) && g.totalClusters <= uint64_t(INT64_MAX) / g.clusterBytes
        && g.mftLcn < g.totalClusters && g.mftValidBytes >= (kMftRootRecord + 1) * g.recordBytes
        && mftRecordCount(g) < UINT32_MAX;
}

// The bytes of a file on the volume, addressed by their position in the file.
class MappedFile {
public:
    MappedFile(const VolumeSource &source, const NtfsGeometry &geometry) : source_(source), g_(geometry) {}

    // Extents must follow each other without holes and lie on the volume.
    bool append(const std::vector<MftExtent> &extents)
    {
        for (const MftExtent &e : extents) {
            if (e.vcn != clusters_ || e.lcn > g_.totalClusters || e.clusters > g_.totalClusters - e.lcn)
                return false;
            extents_.push_back(e);
            clusters_ += e.clusters;
        }
        return true;
    }
    uint64_t bytes() const { return clusters_ * g_.clusterBytes; }

    // `offset` and the size are sector aligned.
    Status read(uint64_t offset, std::span<std::byte> out) const
    {
        if (offset > bytes() || out.size() > bytes() - offset)
            return {Err::Corrupt, 0};
        auto at = std::upper_bound(extents_.begin(), extents_.end(), offset / g_.clusterBytes,
                                   [](uint64_t vcn, const MftExtent &e) { return vcn < e.vcn; });
        for (--at; !out.empty(); ++at) {
            const uint64_t skip = offset - at->vcn * g_.clusterBytes;
            const uint64_t n = std::min<uint64_t>(out.size(), at->clusters * g_.clusterBytes - skip);
            if (const Status s = source_.read(at->lcn * g_.clusterBytes + skip, out.first(n)); !s)
                return s;
            out = out.subspan(n);
            offset += n;
        }
        return {};
    }

    // Reads one record into `buffer` and returns where it is in there.
    Status readRecord(uint64_t recordNo, const AlignedBuffer &buffer, std::span<std::byte> &record) const
    {
        const uint64_t offset = recordNo * g_.recordBytes, from = alignDown(offset, g_.sectorBytes);
        const uint64_t to = alignUp(offset + g_.recordBytes, g_.sectorBytes);
        const auto area = buffer.span().first(to - from);
        record = area.subspan(offset - from, g_.recordBytes);
        return read(from, area);
    }

private:
    const VolumeSource &source_;
    const NtfsGeometry &g_;
    std::vector<MftExtent> extents_;
    uint64_t clusters_ = 0;
};

// Finds all parts of the MFT. Its own record may list them in extension records.
Status mapMft(const VolumeSource &source, const NtfsGeometry &g, MappedFile &mft)
{
    constexpr Status kCorrupt{Err::Corrupt, 0};
    constexpr uint64_t kMaxList = 256 * 1024; // NTFS allows no more
    constexpr int kAttempts = 3;              // the first record may be caught in a write, too
    const AlignedBuffer first(alignUp(g.recordBytes, g.sectorBytes)), more(8192);
    const auto self = first.span().first(g.recordBytes);
    for (int attempt = 1;; ++attempt) {
        if (const Status s = source.read(g.mftLcn * g.clusterBytes, first.span()); !s)
            return s;
        if (applyFixups(self))
            break;
        if (attempt == kAttempts)
            return kCorrupt;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    MftDataRuns data;
    if (!readDataRuns(self, data) || !data.hasRuns || data.startVcn != 0 || !mft.append(data.runs))
        return kCorrupt;
    if (data.hasList) {
        std::vector<MftListEntry> parts;
        if (data.listRuns.empty()) {
            if (!readAttributeList(data.list, parts))
                return kCorrupt;
        } else {
            MappedFile list(source, g);
            if (!data.listBytes || data.listBytes > kMaxList || !list.append(data.listRuns))
                return kCorrupt;
            const AlignedBuffer bytes(alignUp(data.listBytes, g.sectorBytes));
            if (const Status s = list.read(0, bytes.span()); !s)
                return s;
            if (!readAttributeList(bytes.span().first(data.listBytes), parts))
                return kCorrupt;
        }
        std::ranges::stable_sort(parts, {}, &MftListEntry::startVcn);
        for (const MftListEntry &part : parts) {
            if (part.recordNo == 0)
                continue;
            std::span<std::byte> record;
            MftDataRuns next;
            for (int attempt = 1;; ++attempt) {
                if (const Status s = mft.readRecord(part.recordNo, more, record); !s)
                    return s;
                if (applyFixups(record))
                    break;
                if (attempt == kAttempts)
                    return kCorrupt;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (!readDataRuns(record, next) || !next.hasRuns || next.startVcn != part.startVcn
                || !mft.append(next.runs))
                return kCorrupt;
        }
    }
    return mft.bytes() >= g.mftValidBytes ? Status{} : kCorrupt;
}

// What the index stores must be a plain name, and Builder turns away anything else.
bool plainName(std::u16string_view name)
{
    return !name.empty() && name != u"." && name != u".."
        && std::ranges::none_of(name, [](char16_t c) { return c == 0 || c == u'/' || c == u'\\'; });
}

bool plainFrn(uint64_t frn)
{
    return ((frn >> 32) & 0xFFFF) == 0 && uint32_t(frn) != UINT32_MAX;
}

// A base record with an attribute list, or an extension record. They meet at the end.
struct Part {
    uint64_t frn; // of the base record
    bool isBase;
    MftRecord record; // links is empty
    std::vector<std::pair<uint64_t, std::string>> links;
};

struct Worker {
    const std::function<void(unsigned, const RawEntry &)> &emit;
    unsigned number;
    std::vector<Part> parts;
    std::string name;
    uint64_t entries = 0;

    void send(const MftRecord &r, uint64_t parentFrn, std::string_view text)
    {
        emit(number, {r.frn, parentFrn, r.isDir ? 0 : r.size, r.isDir ? 0 : r.allocated, r.mtimeMs,
                      mftAttrs(r), text});
        ++entries;
    }

    void take(const MftRecord &r)
    {
        const uint32_t own = static_cast<uint32_t>(r.frn);
        const uint32_t base = r.baseFrn ? static_cast<uint32_t>(r.baseFrn) : own;
        if (base < kMftFirstUserRecord && base != kMftRootRecord)
            return;
        if (r.baseFrn || r.hasList) {
            Part &p = parts.emplace_back(Part{r.baseFrn ? r.baseFrn : r.frn, !r.baseFrn, {}, {}});
            for (const MftLink &link : r.links) {
                if (plainFrn(link.parentFrn) && plainName(link.name))
                    p.links.emplace_back(link.parentFrn, toWtf8(link.name));
            }
            p.record = r;
            p.record.links = {};
            return;
        }
        if (own == kMftRootRecord)
            return send(r, r.frn, {});
        for (const MftLink &link : r.links) {
            if (!plainFrn(link.parentFrn) || link.parentFrn == r.frn || !plainName(link.name))
                continue;
            name.clear();
            appendWtf8(name, link.name);
            send(r, link.parentFrn, name);
        }
    }

    // Parts of the same file are neighbours, its base record first.
    void join(std::span<const Part> group)
    {
        if (!group.front().isBase || (group.size() > 1 && group[1].isBase))
            return;
        MftRecord r = group.front().record;
        for (const Part &p : group.subspan(1)) {
            if (!r.hasInfo && p.record.hasInfo) {
                r.hasInfo = true;
                r.mtimeMs = p.record.mtimeMs;
                r.winAttrs = p.record.winAttrs;
            }
            if (!r.hasSize && p.record.hasSize) {
                r.hasSize = true;
                r.size = p.record.size;
                r.allocated = p.record.allocated;
            }
            if (!r.hasTag && p.record.hasTag) {
                r.hasTag = true;
                r.reparseTag = p.record.reparseTag;
            }
        }
        if (uint32_t(r.frn) == kMftRootRecord)
            return send(r, r.frn, {});
        for (const Part &p : group) {
            for (const auto &[parentFrn, text] : p.links) {
                if (parentFrn != r.frn)
                    send(r, parentFrn, text);
            }
        }
    }
};

} // namespace

unsigned mftScanThreads(const MftScanOptions &options)
{
    return options.threads ? std::min(options.threads, 64u)
                           : std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
}

uint64_t mftRecordCount(const NtfsGeometry &g) { return g.mftValidBytes / g.recordBytes; }

Status scanMft(const VolumeSource &source, const MftScanOptions &options, const CancelToken &token,
               const std::function<void(unsigned, const RawEntry &)> &emit, MftScanStats *stats)
{
    const NtfsGeometry g = source.geometry();
    if (!sound(g))
        return {Err::Unsupported, 0};
    MappedFile mft(source, g);
    if (const Status s = mapMft(source, g, mft); !s)
        return s;

    const uint64_t records = mftRecordCount(g);
    const uint64_t chunkBytes =
        std::max<uint64_t>({std::bit_ceil(options.chunkBytes), g.clusterBytes, g.recordBytes});
    const uint64_t perChunk = chunkBytes / g.recordBytes, chunks = (records + perChunk - 1) / perChunk;
    std::atomic<uint64_t> nextChunk{0}, torn{0}, rereads{0};
    std::atomic<bool> failed{false};
    std::mutex mutex;
    Status failure;

    const auto work = [&](Worker &me) {
        const AlignedBuffer buffer(chunkBytes), single(8192);
        MftRecord record;
        for (uint64_t c; !failed && !token.cancelled()
             && (c = nextChunk.fetch_add(1, std::memory_order_relaxed)) < chunks;) {
            const uint64_t first = c * perChunk, count = std::min(perChunk, records - first);
            const auto area = buffer.span().first(alignUp(count * g.recordBytes, g.sectorBytes));
            if (const Status s = mft.read(first * g.recordBytes, area); !s) {
                const std::lock_guard lock(mutex);
                if (!failed.exchange(true))
                    failure = s;
                return;
            }
            for (uint64_t i = 0; i < count; ++i) {
                const auto bytes = area.subspan(i * g.recordBytes, g.recordBytes);
                bool ok = parseMftRecord(bytes, first + i, record);
                // NTFS was writing it just now. That does not take long, but a damaged
                // disk must not make us wait for every record.
                constexpr uint64_t kMaxRereads = 2048;
                for (int attempt = 0; record.torn && attempt < 3; ++attempt) {
                    if (rereads.fetch_add(1, std::memory_order_relaxed) >= kMaxRereads)
                        break;
                    if (attempt)
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    std::span<std::byte> again;
                    if (!mft.readRecord(first + i, single, again))
                        break;
                    ok = parseMftRecord(again, first + i, record);
                }
                if (ok)
                    me.take(record);
                else if (record.torn)
                    torn.fetch_add(1, std::memory_order_relaxed);
            }
        }
    };

    const unsigned n = mftScanThreads(options);
    std::vector<Worker> workers;
    for (unsigned i = 0; i < n; ++i)
        workers.push_back({emit, i, {}, {}, 0});
    std::vector<std::thread> threads;
    try {
        for (unsigned i = 1; i < n; ++i)
            threads.emplace_back([&work, &worker = workers[i]] { work(worker); });
    } catch (const std::system_error &) {
        // The chunks are shared out as they come, so fewer threads only take longer.
    }
    work(workers[0]);
    for (std::thread &t : threads)
        t.join();
    if (token.cancelled())
        return {Err::Cancelled, 0};
    if (failed)
        return failure;

    std::vector<Part> &parts = workers[0].parts;
    for (unsigned i = 1; i < n; ++i)
        std::ranges::move(workers[i].parts, std::back_inserter(parts));
    std::ranges::sort(parts, [](const Part &a, const Part &b) {
        return a.frn != b.frn ? a.frn < b.frn
            : a.isBase != b.isBase ? a.isBase
                                   : a.record.frn < b.record.frn;
    });
    for (size_t i = 0, end; i < parts.size() && !token.cancelled(); i = end) {
        for (end = i + 1; end < parts.size() && parts[end].frn == parts[i].frn;)
            ++end;
        workers[0].join(std::span(parts).subspan(i, end - i));
    }
    if (stats) {
        *stats = {records, 0, torn};
        for (const Worker &w : workers)
            stats->entries += w.entries;
    }
    return token.cancelled() ? Status{Err::Cancelled, 0} : Status{};
}

} // namespace qtx

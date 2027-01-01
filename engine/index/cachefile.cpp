#include "index/volumeindex_p.h"

#include "core/os.h"
#include "core/simd.h"

#include <atomic>
#include <bit>
#include <cstdio>
#include <utility>

// Cache file: Header, root path, size u64[n], parent, clusters, mtime, record u32[n],
// seq, attrs u16[n], then the NUL terminated names. Little endian, live entries only.
// Name offsets, links and totals are always rebuilt. The bytes are untrusted: every
// length is checked against the real file size before anything is allocated.
namespace qtx {

static_assert(std::endian::native == std::endian::little);

namespace {

struct Header {
    uint64_t magic;
    uint32_t version, flags;
    uint32_t clusterBytes, count, root, rootPathBytes;
    uint64_t poolBytes, volumeSerial;
    int64_t takenMs;
    uint64_t checksum; // of everything, with this field as zero
};
static_assert(sizeof(Header) == 64 && std::has_unique_object_representations_v<Header>);

constexpr uint64_t kMagic = 0x3158444e49585451; // "QTXINDX1"
constexpr uint32_t kVersion = 1;
constexpr uint32_t kRealIds = 1;
constexpr uint64_t kBytesPerEntry = 8 + 4 * 4 + 2 * 2;

// Four independent multiply-rotate lanes. Every step is a bijection of its lane, so
// a change confined to one word always changes the result.
} // namespace

uint64_t cacheChecksum(const void *data, size_t n, uint64_t seed)
{
    constexpr uint64_t kPrime = 0x9E3779B97F4A7C15;
    const auto *p = static_cast<const unsigned char *>(data);
    uint64_t lane[4] = {seed ^ n, seed + 1, seed + 2, seed + 3};
    const auto step = [](uint64_t h, uint64_t word) { return std::rotl((h ^ word) * kPrime, 29); };
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        uint64_t w[4];
        std::memcpy(w, p + i, 32);
        for (int k = 0; k < 4; ++k)
            lane[k] = step(lane[k], w[k]);
    }
    for (int k = 0; i < n; i += 8, ++k) {
        uint64_t w = 0;
        std::memcpy(&w, p + i, std::min<size_t>(8, n - i));
        lane[k] = step(lane[k], w);
    }
    uint64_t h = 0;
    for (const uint64_t l : lane)
        h = step(h, l);
    return h ^ (h >> 32);
}

namespace {

struct FileCloser {
    void operator()(std::FILE *f) const { std::fclose(f); }
};
using File = std::unique_ptr<std::FILE, FileCloser>;

// Fills nameOff from the pool. False unless there are exactly n valid names, where
// only the root's is empty.
bool indexNames(VolumeIndex::Impl &d, uint32_t n)
{
    const char *pool = d.pool.data();
    const size_t bytes = d.pool.size();
    if (bytes == 0 || pool[bytes - 1] != '\0')
        return false;
    d.nameOff.resize(n);
    uint32_t id = 0;
    size_t start = 0;
    const auto endName = [&](size_t end) {
        const size_t length = end - start;
        if (id == n || length > kMaxNameBytes || (length == 0) != (id == d.root)
            || (length <= 2 && length && pool[start] == '.' && pool[end - 1] == '.'))
            return false;
        d.nameOff[id++] = static_cast<uint32_t>(start);
        start = end + 1;
        return true;
    };
    size_t i = 0;
#if QTX_SSE2
    const __m128i zero = _mm_setzero_si128();
    const __m128i slash = _mm_set1_epi8('/'), separator = _mm_set1_epi8(kSeparator);
    for (; i + 16 <= bytes; i += 16) {
        const __m128i block = _mm_loadu_si128(reinterpret_cast<const __m128i *>(pool + i));
        if (_mm_movemask_epi8(_mm_or_si128(_mm_cmpeq_epi8(block, slash),
                                           _mm_cmpeq_epi8(block, separator))))
            return false;
        auto ends = static_cast<unsigned>(_mm_movemask_epi8(_mm_cmpeq_epi8(block, zero)));
        for (; ends; ends &= ends - 1) {
            if (!endName(i + static_cast<size_t>(std::countr_zero(ends))))
                return false;
        }
    }
#endif
    for (; i < bytes; ++i) {
        if (isSeparator(pool[i]) || (pool[i] == '\0' && !endName(i)))
            return false;
    }
    return id == n;
}

} // namespace

Status VolumeIndex::save(const std::string &file) const
{
    if (d_->dead)
        return compacted()->save(file);

    const Impl &d = *d_;
    const std::shared_lock lock(d.mutex);
    const size_t n = d.count();
    Header header{};
    header.magic = kMagic;
    header.version = kVersion;
    header.flags = d.realIds ? kRealIds : 0;
    header.clusterBytes = d.clusterBytes;
    header.count = d.count();
    header.root = d.root;
    header.rootPathBytes = static_cast<uint32_t>(d.rootPath.size());
    header.poolBytes = d.pool.size();
    header.volumeSerial = d.checkpoint.volumeSerial;
    header.takenMs = d.checkpoint.takenMs;

    // Aliases are derived again on load, so their marker is not stored.
    std::vector<uint16_t> attrs(n);
    for (size_t i = 0; i < n; ++i)
        attrs[i] = d.attrs[i] & kStoredAttrs;

    const std::pair<const void *, size_t> sections[] = {
        {d.rootPath.data(), d.rootPath.size()}, {d.size.data(), n * 8},
        {d.parent.data(), n * 4},               {d.clusters.data(), n * 4},
        {d.mtime.data(), n * 4},                {d.record.data(), n * 4},
        {d.seq.data(), n * 2},                  {attrs.data(), n * 2},
        {d.pool.data(), d.pool.size()},
    };
    uint64_t sum = cacheChecksum(&header, sizeof header, 0);
    for (const auto &[data, bytes] : sections)
        sum = cacheChecksum(data, bytes, sum);
    header.checksum = sum;

    static std::atomic<unsigned> counter{0};
    const std::string temporary = file + ".tmp" + std::to_string(counter.fetch_add(1));
    File out(createPrivateFile(temporary));
    if (!out)
        return lastOsStatus();
    std::setvbuf(out.get(), nullptr, _IONBF, 0);
    bool ok = std::fwrite(&header, sizeof header, 1, out.get()) == 1;
    for (const auto &[data, bytes] : sections)
        ok = ok && (bytes == 0 || std::fwrite(data, bytes, 1, out.get()) == 1);
    Status status = ok ? Status{} : lastOsStatus();
    if (std::fclose(out.release()) != 0 && ok) {
        ok = false;
        status = lastOsStatus();
    }
    if (ok)
        status = replaceFile(temporary, file);
    if (!status)
        removeFile(temporary);
    return status;
}

std::shared_ptr<VolumeIndex> VolumeIndex::load(const std::string &file, Status &status)
{
    status = {Err::Corrupt, 0};
    const File in(openFile(file, "rb"));
    if (!in) {
        status = lastOsStatus();
        return nullptr;
    }
    std::setvbuf(in.get(), nullptr, _IONBF, 0);
    const auto read = [&](void *to, size_t bytes) {
        return bytes == 0 || std::fread(to, bytes, 1, in.get()) == 1;
    };

    Header header;
    const int64_t length = fileSize(in.get());
    if (length < static_cast<int64_t>(sizeof header) || !read(&header, sizeof header))
        return nullptr;
    const uint32_t n = header.count;
    if (header.magic != kMagic || header.version != kVersion || (header.flags & ~kRealIds)
        || header.clusterBytes == 0 || n == 0 || n > kMaxEntries || header.root >= n
        || header.rootPathBytes == 0 || header.rootPathBytes > 32768 * 3
        || header.poolBytes > UINT32_MAX)
        return nullptr;
    if (sizeof header + header.rootPathBytes + n * kBytesPerEntry + header.poolBytes
        != static_cast<uint64_t>(length))
        return nullptr;

    auto index = std::make_unique<Impl>();
    Impl &d = *index;
    d.clusterBytes = header.clusterBytes;
    d.realIds = header.flags & kRealIds;
    d.checkpoint = {header.volumeSerial, header.takenMs};
    d.root = header.root;
    d.rootPath.resize(header.rootPathBytes);
    d.allocate(n, header.poolBytes);
    for (auto *c : {&d.parent, &d.clusters, &d.mtime, &d.record, &d.firstChild, &d.nextSibling})
        c->resize(n);
    d.size.resize(n);
    d.seq.resize(n);
    d.attrs.resize(n);
    d.pool.resize(header.poolBytes);

    const uint64_t expected = std::exchange(header.checksum, 0);
    uint64_t sum = cacheChecksum(&header, sizeof header, 0);
    const std::pair<void *, size_t> sections[] = {
        {d.rootPath.data(), d.rootPath.size()}, {d.size.data(), n * size_t(8)},
        {d.parent.data(), n * size_t(4)},       {d.clusters.data(), n * size_t(4)},
        {d.mtime.data(), n * size_t(4)},        {d.record.data(), n * size_t(4)},
        {d.seq.data(), n * size_t(2)},          {d.attrs.data(), n * size_t(2)},
        {d.pool.data(), d.pool.size()},
    };
    for (const auto &[data, bytes] : sections) {
        if (!read(data, bytes))
            return nullptr;
        sum = cacheChecksum(data, bytes, sum);
    }
    if (sum != expected || normalizePath(d.rootPath) != d.rootPath
        || d.rootPath.find('\0') != std::string::npos || !indexNames(d, n))
        return nullptr;
    for (EntryId id = 0; id < n; ++id) {
        if (d.attrs[id] & ~kStoredAttrs)
            return nullptr;
    }
    d.parent[d.root] = kNoEntry;
    if (!d.linkRecords(true) || !d.linkTree(true))
        return nullptr;
    status = {};
    return std::make_shared<VolumeIndex>(std::move(index));
}

} // namespace qtx

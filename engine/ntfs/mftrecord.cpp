#include "ntfs/mftrecord.h"

#include "core/types.h"

#include <cstring>

namespace qtx {

namespace {

constexpr uint32_t kStandardInfo = 0x10, kAttributeList = 0x20, kFileName = 0x30, kData = 0x80,
                   kReparsePoint = 0xC0, kEnd = 0xFFFFFFFF;
constexpr size_t kStripe = 512;
constexpr uint8_t kDosName = 2;

template <typename T>
T get(std::span<const std::byte> bytes, size_t at)
{
    T v;
    std::memcpy(&v, bytes.data() + at, sizeof v); // NTFS and every target are little endian
    return v;
}

struct Attribute {
    std::span<const std::byte> bytes;
    uint32_t type;
    bool resident, named;
    uint16_t flags;
    std::span<const std::byte> value; // if resident

    uint64_t startVcn() const { return get<uint64_t>(bytes, 0x10); }
    uint64_t allocatedBytes() const
    {
        // Compressed and sparse files have a field for what they really use.
        const bool partial = (flags & 0x80FF) && bytes.size() >= 0x48;
        return get<uint64_t>(bytes, partial ? 0x40 : 0x28);
    }
    uint64_t dataBytes() const { return get<uint64_t>(bytes, 0x30); }
    std::span<const std::byte> runs() const
    {
        const size_t at = get<uint16_t>(bytes, 0x20);
        return at >= 0x40 && at <= bytes.size() ? bytes.subspan(at) : std::span<const std::byte>{};
    }
};

// Calls fn(attribute) -> bool for each one. False if the record is malformed or fn says so.
template <typename Fn>
bool forEachAttribute(std::span<const std::byte> rec, Fn fn)
{
    size_t at = get<uint16_t>(rec, 0x14);
    const size_t used = get<uint32_t>(rec, 0x18);
    if (at < 0x2A || at % 8 || used > rec.size())
        return false;
    for (;;) {
        if (at + 4 > used)
            return false;
        Attribute a{};
        a.type = get<uint32_t>(rec, at);
        if (a.type == kEnd)
            return true;
        if (at + 0x18 > used)
            return false;
        const size_t length = get<uint32_t>(rec, at + 4);
        if (length < 0x18 || length % 8 || length > used - at)
            return false;
        a.bytes = rec.subspan(at, length);
        a.resident = a.bytes[8] == std::byte{0};
        a.named = a.bytes[9] != std::byte{0};
        a.flags = get<uint16_t>(a.bytes, 0x0C);
        if (a.resident) {
            const size_t bytes = get<uint32_t>(a.bytes, 0x10), offset = get<uint16_t>(a.bytes, 0x14);
            if (offset > length || bytes > length - offset)
                return false;
            a.value = a.bytes.subspan(offset, bytes);
        } else if (length < 0x40) {
            return false;
        }
        if (!fn(a))
            return false;
        at += length;
    }
}

int64_t fileTimeToMs(int64_t ticks)
{
    constexpr int64_t kUnixEpoch = 116444736000000000;
    return ticks <= 0 ? 0 : (ticks - kUnixEpoch) / 10000;
}

bool hasHeader(std::span<const std::byte> rec)
{
    return rec.size() >= kStripe && rec.size() % kStripe == 0 && !std::memcmp(rec.data(), "FILE", 4);
}

} // namespace

bool applyFixups(std::span<std::byte> rec)
{
    if (!hasHeader(rec))
        return false;
    const size_t at = get<uint16_t>(rec, 4), count = get<uint16_t>(rec, 6);
    if (at < 0x2A || at % 2 || count != rec.size() / kStripe + 1 || at + count * 2 > kStripe - 2)
        return false;
    const auto tail = [&](size_t i) { return rec.data() + i * kStripe - 2; };
    for (size_t i = 1; i < count; ++i) {
        if (std::memcmp(tail(i), rec.data() + at, 2) != 0)
            return false;
    }
    for (size_t i = 1; i < count; ++i)
        std::memcpy(tail(i), rec.data() + at + i * 2, 2);
    return true;
}

bool parseMftRecord(std::span<std::byte> rec, uint64_t recordNo, MftRecord &out)
{
    out.frn = out.baseFrn = out.size = out.allocated = 0;
    out.isDir = out.hasList = out.hasInfo = out.hasSize = out.hasTag = out.torn = false;
    out.mtimeMs = 0;
    out.winAttrs = out.reparseTag = 0;
    out.links.clear();

    constexpr uint16_t kInUse = 1, kDirectory = 2;
    if (!hasHeader(rec) || !(get<uint16_t>(rec, 0x16) & kInUse))
        return false;
    if (!applyFixups(rec)) {
        out.torn = true;
        return false;
    }
    // Since Windows XP a record knows its own number. A difference means that this is not
    // the place in the MFT that the caller takes it for.
    if (get<uint16_t>(rec, 4) >= 0x30 && get<uint32_t>(rec, 0x2C) != static_cast<uint32_t>(recordNo))
        return false;
    out.frn = (uint64_t(get<uint16_t>(rec, 0x10)) << 48) | recordNo;
    out.baseFrn = get<uint64_t>(rec, 0x20);
    out.isDir = get<uint16_t>(rec, 0x16) & kDirectory;

    return forEachAttribute(rec, [&](const Attribute &a) {
        switch (a.type) {
        case kStandardInfo:
            if (!a.resident || a.value.size() < 0x24)
                return false;
            out.hasInfo = true;
            out.mtimeMs = fileTimeToMs(get<int64_t>(a.value, 0x08));
            out.winAttrs = get<uint32_t>(a.value, 0x20);
            break;
        case kAttributeList:
            out.hasList = true;
            break;
        case kFileName: {
            if (!a.resident || a.value.size() < 0x42)
                return false;
            const size_t units = std::to_integer<size_t>(a.value[0x40]);
            const std::byte *name = a.value.data() + 0x42;
            if (a.value.size() < 0x42 + units * 2 || (name - rec.data()) % 2)
                return false;
            if (std::to_integer<uint8_t>(a.value[0x41]) != kDosName && units)
                out.links.push_back({get<uint64_t>(a.value, 0),
                                     {reinterpret_cast<const char16_t *>(name), units}});
            break;
        }
        case kData:
            if (a.named)
                break;
            if (a.resident) {
                out.hasSize = true;
                out.size = a.value.size();
                out.allocated = (out.size + 7) & ~uint64_t(7); // as Windows reports it
            } else if (a.startVcn() == 0) { // only the first part carries the sizes
                out.hasSize = true;
                out.size = a.dataBytes();
                out.allocated = a.allocatedBytes();
                if (out.size > INT64_MAX || out.allocated > INT64_MAX)
                    return false;
            }
            break;
        case kReparsePoint:
            if (a.resident && a.value.size() >= 4) {
                out.hasTag = true;
                out.reparseTag = get<uint32_t>(a.value, 0);
            }
            break;
        default:
            break;
        }
        return true;
    });
}

uint16_t mftAttrs(const MftRecord &r)
{
    constexpr uint32_t kWinReadOnly = 1, kWinHidden = 2, kWinSystem = 4, kWinReparse = 0x400,
                       kWinOffline = 0x1000, kWinRecallOnDataAccess = 0x400000;
    constexpr uint32_t kTagSymlink = 0xA000000C, kTagMountPoint = 0xA0000003;
    uint16_t out = r.isDir ? kDir : 0;
    if (r.winAttrs & kWinHidden)
        out |= kHidden;
    if (r.winAttrs & kWinSystem)
        out |= kSystem;
    if (r.winAttrs & kWinReadOnly)
        out |= kReadOnly;
    // Not 0x40000: a listing means "recall on open" by it, but on disk it says that the file
    // has extended attributes, as most of Windows' own programs do.
    if (r.winAttrs & (kWinOffline | kWinRecallOnDataAccess))
        out |= kCloudOnly;
    if ((r.winAttrs & kWinReparse)
        && (r.reparseTag == 0 || r.reparseTag == kTagSymlink || r.reparseTag == kTagMountPoint))
        out |= kReparse;
    return out;
}

bool decodeRuns(std::span<const std::byte> bytes, uint64_t startVcn, std::vector<MftExtent> &out)
{
    constexpr uint64_t kMaxCluster = uint64_t(1) << 62;
    uint64_t vcn = startVcn, lcn = 0;
    if (vcn > kMaxCluster)
        return false;
    for (size_t at = 0;;) {
        if (at >= bytes.size())
            return false; // no terminator
        const auto head = std::to_integer<unsigned>(bytes[at++]);
        if (head == 0)
            return true;
        const size_t lengthBytes = head & 15, offsetBytes = head >> 4;
        if (lengthBytes == 0 || lengthBytes > 8 || offsetBytes > 8
            || lengthBytes + offsetBytes > bytes.size() - at)
            return false;
        uint64_t length = 0, delta = 0;
        std::memcpy(&length, bytes.data() + at, lengthBytes);
        at += lengthBytes;
        if (offsetBytes) {
            std::memcpy(&delta, bytes.data() + at, offsetBytes);
            if (offsetBytes < 8 && (bytes[at + offsetBytes - 1] & std::byte{0x80}) != std::byte{0})
                delta |= ~uint64_t(0) << (8 * offsetBytes);
            at += offsetBytes;
            lcn += delta; // modular, so that negative steps work; checked below
        }
        if (length == 0 || length > kMaxCluster || lcn > kMaxCluster || vcn + length > kMaxCluster)
            return false;
        out.push_back({vcn, offsetBytes ? lcn : MftExtent::kSparse, length});
        vcn += length;
    }
}

bool readDataRuns(std::span<const std::byte> rec, MftDataRuns &out)
{
    out = {};
    if (!hasHeader(rec))
        return false;
    return forEachAttribute(rec, [&](const Attribute &a) {
        if (a.type == kAttributeList) {
            out.hasList = true;
            if (a.resident) {
                out.list = a.value;
                out.listBytes = a.value.size();
                return true;
            }
            out.listBytes = a.dataBytes();
            return a.startVcn() == 0 && decodeRuns(a.runs(), 0, out.listRuns);
        }
        if (a.type != kData || a.named)
            return true;
        if (a.resident || out.hasRuns)
            return false;
        out.hasRuns = true;
        out.startVcn = a.startVcn();
        out.dataBytes = out.startVcn == 0 ? a.dataBytes() : 0;
        return decodeRuns(a.runs(), out.startVcn, out.runs);
    });
}

bool readAttributeList(std::span<const std::byte> list, std::vector<MftListEntry> &out)
{
    for (size_t at = 0; at < list.size();) {
        const auto rest = list.subspan(at);
        if (rest.size() < 0x1A)
            return false;
        const size_t length = get<uint16_t>(rest, 4);
        if (length < 0x1A || length % 8 || length > rest.size())
            return false;
        if (get<uint32_t>(rest, 0) == kData && rest[6] == std::byte{0})
            out.push_back({get<uint64_t>(rest, 8), get<uint64_t>(rest, 0x10) & 0xFFFFFFFFFFFF});
        at += length;
    }
    return true;
}

} // namespace qtx

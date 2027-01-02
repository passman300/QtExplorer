#pragma once

#include "ntfs/mftscan.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// Builds NTFS structures byte by byte, independently of the parser.
namespace test {

inline uint64_t frn(uint64_t record, uint16_t seq = 1) { return uint64_t(seq) << 48 | record; }
inline const uint64_t kRootFrn = frn(5, 5);
inline int64_t ticks(int64_t unixMs) { return unixMs * 10000 + 116444736000000000; }

using Buf = std::vector<std::byte>;

template <typename T>
void poke(Buf &b, size_t at, T v)
{
    if (b.size() < at + sizeof v)
        b.resize(at + sizeof v);
    std::memcpy(b.data() + at, &v, sizeof v);
}

struct Run {
    int64_t step; // relative to the run before, as on disk
    uint64_t clusters;
    bool hole = false;
};
inline Buf runBytes(const std::vector<Run> &runs)
{
    Buf out;
    const auto bytesFor = [](int64_t v) { // smallest two's complement size
        int n = 1;
        while (n < 8 && (v < -(int64_t(1) << (8 * n - 1)) || v >= int64_t(1) << (8 * n - 1)))
            ++n;
        return n;
    };
    for (const Run &r : runs) {
        const int l = bytesFor(static_cast<int64_t>(r.clusters)), o = r.hole ? 0 : bytesFor(r.step);
        out.push_back(static_cast<std::byte>(o << 4 | l));
        for (int i = 0; i < l; ++i)
            out.push_back(static_cast<std::byte>(r.clusters >> (8 * i)));
        for (int i = 0; i < o; ++i)
            out.push_back(static_cast<std::byte>(uint64_t(r.step) >> (8 * i)));
    }
    out.push_back(std::byte{0});
    return out;
}

class RecordMaker {
public:
    enum Space : uint8_t { Posix, Win32, Dos, Both };
    static constexpr uint16_t kInUse = 1, kDir = 2;

    RecordMaker(uint64_t number, uint16_t seq, uint16_t flags, uint64_t base = 0, uint32_t size = 1024)
        : bytes(size)
    {
        std::memcpy(bytes.data(), "FILE", 4);
        poke<uint16_t>(bytes, 0x04, 0x30);
        poke<uint16_t>(bytes, 0x06, static_cast<uint16_t>(size / 512 + 1));
        poke<uint16_t>(bytes, 0x10, seq);
        poke<uint16_t>(bytes, 0x14, kFirst);
        poke<uint16_t>(bytes, 0x16, flags);
        poke<uint32_t>(bytes, 0x1C, size);
        poke<uint64_t>(bytes, 0x20, base);
        poke<uint32_t>(bytes, 0x2C, static_cast<uint32_t>(number));
    }

    RecordMaker &resident(uint32_t type, const Buf &value, bool named = false)
    {
        Buf a(0x18 + (named ? 8 : 0));
        poke<uint8_t>(a, 9, named ? 4 : 0);
        poke<uint16_t>(a, 0x0A, 0x18);
        poke<uint32_t>(a, 0x10, static_cast<uint32_t>(value.size()));
        poke<uint16_t>(a, 0x14, static_cast<uint16_t>(a.size()));
        a.insert(a.end(), value.begin(), value.end());
        return attribute(type, std::move(a));
    }
    RecordMaker &info(int64_t unixMs, uint32_t winAttrs)
    {
        Buf v(0x48);
        poke<int64_t>(v, 0x00, ticks(1)); // created
        poke<int64_t>(v, 0x08, ticks(unixMs));
        poke<int64_t>(v, 0x10, ticks(2)); // record changed
        poke<uint32_t>(v, 0x20, winAttrs);
        return resident(0x10, v);
    }
    RecordMaker &name(uint64_t parent, std::u16string_view text, Space space = Win32)
    {
        Buf v(0x42);
        poke<uint64_t>(v, 0, parent);
        poke<uint64_t>(v, 0x30, 424242); // sizes in names are stale in real life, too
        poke<uint8_t>(v, 0x40, static_cast<uint8_t>(text.size()));
        poke<uint8_t>(v, 0x41, space);
        for (const char16_t c : text)
            poke<char16_t>(v, v.size(), c);
        return resident(0x30, v);
    }
    RecordMaker &data(size_t n) { return resident(0x80, Buf(n, std::byte{'d'})); }
    RecordMaker &reparse(uint32_t tag)
    {
        Buf v(8);
        poke<uint32_t>(v, 0, tag);
        return resident(0xC0, v);
    }
    // flags: 1 = compressed, 0x8000 = sparse; `used` is then what it takes on disk.
    RecordMaker &runs(uint64_t size, uint64_t allocated, const std::vector<Run> &list, uint64_t startVcn = 0,
                      uint16_t flags = 0, uint64_t used = 0, uint32_t type = 0x80)
    {
        const size_t head = flags ? 0x48 : 0x40;
        Buf a(head);
        poke<uint8_t>(a, 8, 1);
        poke<uint16_t>(a, 0x0A, static_cast<uint16_t>(head));
        poke<uint16_t>(a, 0x0C, flags);
        poke<uint64_t>(a, 0x10, startVcn);
        poke<uint16_t>(a, 0x20, static_cast<uint16_t>(head));
        poke<uint64_t>(a, 0x28, allocated);
        poke<uint64_t>(a, 0x30, size);
        poke<uint64_t>(a, 0x38, size);
        if (flags)
            poke<uint64_t>(a, 0x40, used);
        const Buf encoded = runBytes(list);
        a.insert(a.end(), encoded.begin(), encoded.end());
        return attribute(type, std::move(a));
    }

    struct ListItem {
        uint32_t type;
        uint64_t startVcn, record;
    };
    static Buf listBytes(const std::vector<ListItem> &items)
    {
        Buf v;
        for (const ListItem &i : items) {
            const size_t at = v.size();
            v.resize(at + 0x20);
            poke<uint32_t>(v, at, i.type);
            poke<uint16_t>(v, at + 4, 0x20);
            poke<uint8_t>(v, at + 7, 0x1A);
            poke<uint64_t>(v, at + 8, i.startVcn);
            poke<uint64_t>(v, at + 0x10, i.record);
        }
        return v;
    }
    RecordMaker &list(const std::vector<ListItem> &items = {}) { return resident(0x20, listBytes(items)); }

    // Ends the attributes and applies the update sequence.
    Buf done(uint16_t sequence = 0xBEEF)
    {
        Buf out = bytes;
        poke<uint32_t>(out, at_, 0xFFFFFFFF);
        poke<uint32_t>(out, 0x18, static_cast<uint32_t>(at_ + 8));
        poke<uint16_t>(out, 0x30, sequence);
        for (size_t i = 1; i <= out.size() / 512; ++i) {
            std::memcpy(out.data() + 0x30 + 2 * i, out.data() + i * 512 - 2, 2);
            poke<uint16_t>(out, i * 512 - 2, sequence);
        }
        return out;
    }

    Buf bytes;

private:
    static constexpr uint16_t kFirst = 0x48; // room for the update sequence of 4 KB records

    RecordMaker &attribute(uint32_t type, Buf a)
    {
        a.resize((a.size() + 7) & ~size_t(7));
        poke<uint32_t>(a, 0, type);
        poke<uint32_t>(a, 4, static_cast<uint32_t>(a.size()));
        if (at_ + a.size() + 8 > bytes.size())
            throw std::runtime_error("the synthetic record is full");
        std::memcpy(bytes.data() + at_, a.data(), a.size());
        at_ += a.size();
        return *this;
    }

    size_t at_ = kFirst;
};

// A volume in memory whose MFT is cut into pieces of `pieceClusters`, in reverse order
// on the disk, so that a reader that ignores the run list finds nothing.
class MftImage final : public qtx::VolumeSource {
public:
    explicit MftImage(qtx::NtfsGeometry g = {}) : g_(g)
    {
        add(5, RecordMaker(5, 5, 3, 0, g_.recordBytes)
                   .info(1000, 0x16)
                   .name(kRootFrn, u".", RecordMaker::Both)
                   .done());
    }

    uint32_t recordBytes() const { return g_.recordBytes; }
    RecordMaker make(uint64_t n, uint16_t seq = 1, uint16_t flags = 1, uint64_t base = 0) const
    {
        return RecordMaker(n, seq, flags, base, g_.recordBytes);
    }
    void add(uint64_t n, Buf record) { records_[n] = std::move(record); }
    void addFile(uint64_t n, uint64_t parent, std::u16string_view name, size_t size = 0, int64_t mtimeMs = 5000)
    {
        add(n, make(n).info(mtimeMs, 0x20).name(parent, name).data(size).done());
    }
    void addDir(uint64_t n, uint64_t parent, std::u16string_view name)
    {
        add(n, make(n, 1, 3).info(5000, 0).name(parent, name).done());
    }

    enum class Spread { InRecord, ResidentList, OuterList }; // where the run list of the MFT goes

    void build(uint64_t serial, uint64_t pieceClusters = 0, Spread spread = Spread::InRecord)
    {
        g_.serial = serial;
        const uint64_t count = std::max<uint64_t>(records_.rbegin()->first + 1, 32);
        const uint64_t bytes = count * g_.recordBytes;
        uint64_t clusters = (bytes + g_.clusterBytes - 1) / g_.clusterBytes;
        if (!pieceClusters) // few enough that the run list fits into one record
            pieceClusters = std::max<uint64_t>(3, clusters / 40);
        const uint64_t pieces = (clusters + pieceClusters - 1) / pieceClusters;
        clusters = pieces * pieceClusters;
        // Piece i is at 16 + (pieces - 1 - i) * (pieceClusters + 1).
        const auto lcnOf = [&](uint64_t piece) { return 16 + (pieces - 1 - piece) * (pieceClusters + 1); };
        const uint64_t listLcn = 8;
        g_.totalClusters = lcnOf(0) + pieceClusters;
        g_.mftLcn = lcnOf(0);
        g_.mftValidBytes = bytes;
        disk_.assign(g_.totalClusters * g_.clusterBytes, std::byte{0xCC}); // old rubbish

        std::vector<Run> runs;
        for (uint64_t i = 0; i < pieces; ++i)
            runs.push_back({i ? -int64_t(pieceClusters + 1) : int64_t(lcnOf(0)), pieceClusters});
        RecordMaker self = make(0).info(0, 6);
        self.name(kRootFrn, u"$MFT", RecordMaker::Both);
        const uint64_t all = clusters * g_.clusterBytes;
        if (spread == Spread::InRecord) {
            self.runs(bytes, all, runs);
        } else { // the first half here, the rest in records 20 and 21
            const size_t a = std::max<size_t>(1, runs.size() / 2), b = a + (runs.size() - a) / 2;
            const auto part = [&](size_t from, size_t to) {
                std::vector<Run> p(runs.begin() + ptrdiff_t(from), runs.begin() + ptrdiff_t(to));
                if (!p.empty())
                    p[0].step = int64_t(lcnOf(from)); // each part starts from 0 again
                return p;
            };
            const std::vector<RecordMaker::ListItem> items = {
                {0x10, 0, frn(0)},
                {0x80, b * pieceClusters, frn(21)}, // out of order on purpose
                {0x80, 0, frn(0)},
                {0x80, a * pieceClusters, frn(20)},
            };
            if (spread == Spread::ResidentList) {
                self.list(items);
            } else {
                const Buf list = RecordMaker::listBytes(items);
                std::memcpy(disk_.data() + listLcn * g_.clusterBytes, list.data(), list.size());
                self.runs(list.size(), g_.clusterBytes, {{int64_t(listLcn), 1}}, 0, 0, 0, 0x20);
            }
            self.runs(bytes, all, part(0, a));
            add(20, make(20, 1, 1, frn(0)).runs(0, 0, part(a, b), a * pieceClusters).done());
            add(21, make(21, 1, 1, frn(0)).runs(0, 0, part(b, runs.size()), b * pieceClusters).done());
        }
        add(0, self.done());

        const Buf unused(g_.recordBytes);
        for (uint64_t n = 0; n < count; ++n) {
            const auto it = records_.find(n);
            const Buf &record = it == records_.end() ? unused : it->second;
            for (uint32_t i = 0; i < g_.recordBytes; i += 512) { // a record may span two pieces
                const uint64_t at = n * g_.recordBytes + i, vcn = at / g_.clusterBytes;
                std::memcpy(disk_.data() + where(vcn, pieceClusters, lcnOf) + at % g_.clusterBytes,
                            record.data() + i, 512);
            }
        }
    }

    qtx::NtfsGeometry geometry() const override { return g_; }
    qtx::Status read(uint64_t offset, std::span<std::byte> out) const override
    {
        ++reads;
        const auto address = reinterpret_cast<uintptr_t>(out.data());
        if (offset % g_.sectorBytes || out.size() % g_.sectorBytes || address % g_.sectorBytes
            || offset > disk_.size() || out.size() > disk_.size() - offset)
            return {qtx::Err::Io, 87};
        std::memcpy(out.data(), disk_.data() + offset, out.size());
        return onRead ? onRead(offset, out) : qtx::Status{};
    }

    std::vector<std::byte> &disk() { return disk_; }
    qtx::NtfsGeometry &geometryRef() { return g_; }
    std::function<qtx::Status(uint64_t, std::span<std::byte>)> onRead;
    mutable std::atomic<int> reads{0};

private:
    template <typename Lcn>
    uint64_t where(uint64_t vcn, uint64_t pieceClusters, const Lcn &lcnOf) const
    {
        return (lcnOf(vcn / pieceClusters) + vcn % pieceClusters) * g_.clusterBytes;
    }

    qtx::NtfsGeometry g_;
    std::map<uint64_t, Buf> records_;
    std::vector<std::byte> disk_;
};

} // namespace test

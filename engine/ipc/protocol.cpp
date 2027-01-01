#include "ipc/protocol.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace qtx {

namespace {

static_assert(std::endian::native == std::endian::little);

constexpr size_t kEntryBytes = 5 * 8 + 2 * 2;

template <typename T>
void put(Bytes &out, T v)
{
    const size_t at = out.size();
    out.resize(at + sizeof v);
    std::memcpy(out.data() + at, &v, sizeof v);
}

// The caller has checked the size.
template <typename T>
T take(std::span<const std::byte> &in)
{
    T v;
    std::memcpy(&v, in.data(), sizeof v);
    in = in.subspan(sizeof v);
    return v;
}

Bytes header(Msg type, size_t payload)
{
    Bytes out;
    out.reserve(kIpcHeaderBytes + payload);
    put(out, kIpcMagic);
    put(out, static_cast<uint16_t>(type));
    put(out, kIpcVersion);
    put(out, static_cast<uint32_t>(payload));
    return out;
}

// Every message but Entries has one size only.
bool validSize(uint16_t type, uint32_t bytes)
{
    switch (static_cast<Msg>(type)) {
    case Msg::Hello:
        return bytes == 4;
    case Msg::Scan:
        return bytes == 1;
    case Msg::Cancel:
        return bytes == 0;
    case Msg::VolumeInfo:
        return bytes == 20;
    case Msg::Entries:
        return bytes <= kIpcMaxPayload;
    case Msg::Done:
        return bytes == 16;
    case Msg::Failed:
        return bytes == 5;
    }
    return false;
}

} // namespace

Bytes encode(const HelloMsg &m)
{
    Bytes out = header(Msg::Hello, 4);
    put(out, m.pid);
    return out;
}

Bytes encode(const ScanMsg &m)
{
    Bytes out = header(Msg::Scan, 1);
    put(out, static_cast<uint8_t>(m.letter));
    return out;
}

Bytes encode(const VolumeInfoMsg &m)
{
    Bytes out = header(Msg::VolumeInfo, 20);
    put(out, m.clusterBytes);
    put(out, m.recordCount);
    put(out, m.rootFrn);
    return out;
}

Bytes encode(const DoneMsg &m)
{
    Bytes out = header(Msg::Done, 16);
    put(out, m.volumeSerial);
    put(out, m.takenMs);
    return out;
}

Bytes encodeCancel() { return header(Msg::Cancel, 0); }

Bytes encodeFailed(Status s)
{
    Bytes out = header(Msg::Failed, 5);
    put(out, static_cast<uint8_t>(s.err));
    put(out, s.os);
    return out;
}

bool decode(std::span<const std::byte> in, HelloMsg &m)
{
    if (in.size() != 4)
        return false;
    m.pid = take<uint32_t>(in);
    return true;
}

bool decode(std::span<const std::byte> in, ScanMsg &m)
{
    if (in.size() != 1)
        return false;
    const auto letter = take<uint8_t>(in);
    m.letter = static_cast<char>(letter);
    return letter >= 'A' && letter <= 'Z';
}

bool decode(std::span<const std::byte> in, VolumeInfoMsg &m)
{
    if (in.size() != 20)
        return false;
    m.clusterBytes = take<uint32_t>(in);
    m.recordCount = take<uint64_t>(in);
    m.rootFrn = take<uint64_t>(in);
    return std::has_single_bit(m.clusterBytes) && m.recordCount < UINT32_MAX;
}

bool decode(std::span<const std::byte> in, DoneMsg &m)
{
    if (in.size() != 16)
        return false;
    m.volumeSerial = take<uint64_t>(in);
    m.takenMs = take<int64_t>(in);
    return true;
}

bool decodeFailed(std::span<const std::byte> in, Status &s)
{
    if (in.size() != 5)
        return false;
    const auto err = take<uint8_t>(in);
    if (err == 0 || err > static_cast<uint8_t>(Err::Io))
        return false;
    s = {static_cast<Err>(err), take<uint32_t>(in)};
    return true;
}

bool decodeEntries(std::span<const std::byte> in, const std::function<bool(const RawEntry &)> &fn)
{
    while (!in.empty()) {
        if (in.size() < kEntryBytes)
            return false;
        RawEntry e;
        e.frn = take<uint64_t>(in);
        e.parentFrn = take<uint64_t>(in);
        e.size = take<uint64_t>(in);
        e.allocated = take<uint64_t>(in);
        e.mtimeMs = take<int64_t>(in);
        e.attrs = take<uint16_t>(in);
        const size_t nameBytes = take<uint16_t>(in);
        if (nameBytes > in.size())
            return false;
        e.name = {reinterpret_cast<const char *>(in.data()), nameBytes};
        in = in.subspan(nameBytes);
        if (!fn(e))
            return false;
    }
    return true;
}

EntriesFrame::EntriesFrame() : frame_(header(Msg::Entries, 0)) {}

bool EntriesFrame::add(const RawEntry &e)
{
    const size_t at = frame_.size(), bytes = kEntryBytes + e.name.size();
    if (e.name.size() > UINT16_MAX || at - kIpcHeaderBytes + bytes > kIpcMaxPayload)
        return false;
    frame_.resize(at + bytes);
    std::byte *to = frame_.data() + at;
    const auto store = [&to](auto v) {
        std::memcpy(to, &v, sizeof v);
        to += sizeof v;
    };
    store(e.frn);
    store(e.parentFrn);
    store(e.size);
    store(e.allocated);
    store(e.mtimeMs);
    store(e.attrs);
    store(static_cast<uint16_t>(e.name.size()));
    if (!e.name.empty())
        std::memcpy(to, e.name.data(), e.name.size());
    return true;
}

Bytes EntriesFrame::take()
{
    const auto payload = static_cast<uint32_t>(frame_.size() - kIpcHeaderBytes);
    std::memcpy(frame_.data() + 8, &payload, sizeof payload);
    Bytes next = header(Msg::Entries, 0);
    next.reserve(frame_.size());
    frame_.swap(next);
    return next;
}

bool FrameReader::feed(std::span<const std::byte> in,
                       const std::function<bool(Msg, std::span<const std::byte>)> &fn)
{
    // The size of the frame at the front, as soon as its header is complete. 0 = not yet.
    const auto frameBytes = [this](std::span<const std::byte> at) -> size_t {
        if (at.size() < kIpcHeaderBytes)
            return 0;
        const auto magic = take<uint32_t>(at);
        const auto type = take<uint16_t>(at);
        const auto version = take<uint16_t>(at);
        const auto payload = take<uint32_t>(at);
        bad_ = magic != kIpcMagic || version != kIpcVersion || !validSize(type, payload);
        return bad_ ? 0 : kIpcHeaderBytes + payload;
    };
    const auto deliver = [&](std::span<const std::byte> frame) {
        uint16_t type;
        std::memcpy(&type, frame.data() + 4, sizeof type);
        bad_ = !fn(static_cast<Msg>(type), frame.subspan(kIpcHeaderBytes));
    };

    while (!bad_ && !in.empty()) {
        if (buf_.empty()) { // the usual case: whole frames, used where they are
            const size_t whole = frameBytes(in);
            if (bad_)
                break;
            if (whole && whole <= in.size()) {
                deliver(in.first(whole));
                in = in.subspan(whole);
                continue;
            }
        }
        // First the header alone, so that nothing is kept for a frame that is not valid.
        const size_t wanted = buf_.size() < kIpcHeaderBytes ? kIpcHeaderBytes : frameBytes(buf_);
        const size_t n = std::min(wanted - buf_.size(), in.size());
        buf_.insert(buf_.end(), in.begin(), in.begin() + static_cast<ptrdiff_t>(n));
        in = in.subspan(n);
        const size_t whole = frameBytes(buf_);
        if (!bad_ && whole && whole == buf_.size()) {
            deliver(buf_);
            buf_.clear();
        }
    }
    if (bad_)
        buf_ = {};
    return !bad_;
}

} // namespace qtx

#pragma once

#include "core/types.h"
#include "index/volumeindex.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

// What the app and the elevated helper say to each other. Little endian, written field
// by field. Both sides treat everything they receive as hostile.
namespace qtx {

inline constexpr uint32_t kIpcMagic = 0x31585451; // "QTX1"
inline constexpr uint16_t kIpcVersion = 1;
inline constexpr size_t kIpcHeaderBytes = 12; // u32 magic, u16 type, u16 version, u32 payload bytes
inline constexpr size_t kIpcMaxPayload = 1u << 20;

enum class Msg : uint16_t {
    Hello = 1,  // helper->UI  u32 pid
    Scan,       // UI->helper  u8 letter 'A'..'Z'
    Cancel,     // UI->helper  empty
    VolumeInfo, // helper->UI  u32 clusterBytes, u64 recordCount, u64 rootFrn
    Entries,    // helper->UI  n x { u64 frn, parentFrn, size, allocated; i64 mtimeMs;
                //                   u16 attrs, nameBytes; name }; n = 0 is a sign of life
    Done,       // helper->UI  u64 volumeSerial, i64 takenMs
    Failed,     // helper->UI  u8 Err, u32 os
};

using Bytes = std::vector<std::byte>;

struct HelloMsg {
    uint32_t pid = 0;
};
struct ScanMsg {
    char letter = 0;
};
struct VolumeInfoMsg {
    uint32_t clusterBytes = 0;
    uint64_t recordCount = 0, rootFrn = 0;
};
struct DoneMsg {
    uint64_t volumeSerial = 0;
    int64_t takenMs = 0;
};

// Whole frames.
Bytes encode(const HelloMsg &);
Bytes encode(const ScanMsg &);
Bytes encode(const VolumeInfoMsg &);
Bytes encode(const DoneMsg &);
Bytes encodeCancel();
Bytes encodeFailed(Status);

// Payloads. False unless the size and every value are exactly right.
bool decode(std::span<const std::byte>, HelloMsg &);
bool decode(std::span<const std::byte>, ScanMsg &);
bool decode(std::span<const std::byte>, VolumeInfoMsg &);
bool decode(std::span<const std::byte>, DoneMsg &);
bool decodeFailed(std::span<const std::byte>, Status &);
// False if the payload is malformed or fn returns false. Names are not checked here:
// VolumeIndex::Builder does that for every source.
bool decodeEntries(std::span<const std::byte>, const std::function<bool(const RawEntry &)> &fn);

// Collects entries into one Entries frame.
class EntriesFrame {
public:
    EntriesFrame();
    // False if it does not fit any more. An empty frame has room for any NTFS name.
    bool add(const RawEntry &);
    bool empty() const { return frame_.size() == kIpcHeaderBytes; }
    size_t size() const { return frame_.size(); }
    Bytes take(); // and start over

private:
    Bytes frame_;
};

// Cuts a byte stream into frames, whatever the sizes of the pieces it arrives in. Keeps
// at most one frame. After false the peer must be dropped; it then stays false.
class FrameReader {
public:
    bool feed(std::span<const std::byte>, const std::function<bool(Msg, std::span<const std::byte>)> &);

private:
    Bytes buf_;
    bool bad_ = false;
};

} // namespace qtx

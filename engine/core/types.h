#pragma once

#include <cstdint>

// All engine text is WTF-8 in std::string / std::string_view. On Linux, names
// that are not valid UTF-8 keep their raw bytes so that paths stay usable.
namespace qtx {

enum class Err : uint8_t {
    None,
    Cancelled,
    NotFound,
    AccessDenied,
    NotADirectory,
    Offline,
    Unsupported,
    Corrupt,
    ElevationDeclined,
    HelperLost,
    Io,
};

struct Status {
    Err err = Err::None;
    uint32_t os = 0;
    explicit operator bool() const { return err == Err::None; }
};

enum Attr : uint16_t {
    kDir = 1,
    kHidden = 2,
    kSystem = 4,
    kReparse = 8, // symlink, junction or mount point: listed, never followed
    kReadOnly = 16,
    kCloudOnly = 32,
    kLinkAlias = 64, // index only: an extra hard link, adds no bytes to folder totals
    kDead = 128,     // index only
};

} // namespace qtx

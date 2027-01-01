#pragma once

#include "ipc/transport.h"
#include "ntfs/mftscan.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>

namespace qtx {

struct HelperOptions {
    std::chrono::milliseconds idle{10000}; // without a request, or with a UI that reads nothing
    MftScanOptions scan;
};
using VolumeOpener = std::function<std::unique_ptr<VolumeSource>(char driveLetter, Status &)>;

// The whole life of the elevated helper: says hello, serves Scan requests and returns
// when the UI hangs up, stays silent or says anything else than the protocol allows.
void serveHelper(Transport &, uint32_t ownPid, const VolumeOpener &, const HelperOptions & = {});

} // namespace qtx

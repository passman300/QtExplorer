#pragma once

#include "core/jobs.h"
#include "index/volumeindex.h"
#include "ipc/transport.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace qtx {

// Starts the elevated helper. The app has one for Windows; tests have their own.
class HelperLauncher {
public:
    virtual ~HelperLauncher() = default;
    // The letter to ask the helper for, or 0 if root is not a whole local NTFS drive or
    // there is no helper. Does not ask the user anything. Any thread but the UI's.
    virtual char driveLetter(const std::string &root) = 0;

    struct Started {
        std::unique_ptr<Transport> link; // null on failure
        uint32_t pid = 0;                // of the process that was started
        Status status;                   // ElevationDeclined if the user said no
    };
    // May show the UAC prompt and blocks until it is answered.
    virtual Started start(const CancelToken &) = 0;
};
// Null where there is no helper. helperPath: empty = qtx_idxhelper.exe beside the app.
std::shared_ptr<HelperLauncher> makeHelperLauncher(std::string helperPath = {});
// False if a program without administrator rights could replace the helper, or put a library
// beside it, and so would get those rights with the next prompt. Also false when in doubt.
// Reads permissions from disk, so not on the UI thread. True where there is no helper.
bool helperIsProtected(std::string helperPath = {});

struct MftScanResult {
    IndexPtr index; // null on failure
    Status status;
    uint64_t records = 0, entries = 0;
};
struct MftScanRequest {
    std::string root;
    std::chrono::milliseconds silence{30000}; // then the helper counts as lost
};
// Elevates, scans and builds the index. Blocking; not on the UI thread. Nothing that the
// helper sends is trusted: the first wrong byte ends the scan with Corrupt.
MftScanResult scanWithHelper(HelperLauncher &, const MftScanRequest &, const CancelToken &,
                             const std::function<void(uint64_t entries)> &progress = {});

} // namespace qtx

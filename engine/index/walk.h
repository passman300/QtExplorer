#pragma once

#include "core/jobs.h"
#include "core/types.h"
#include "index/volumeindex.h"

#include <cstdint>
#include <functional>
#include <string>

namespace qtx {

struct WalkOptions {
    unsigned threads = 0;    // 0 = one per core, at most 8
    bool background = false; // low CPU and I/O priority, and half the threads
};

struct WalkResult {
    IndexPtr index; // null if the root could not be read or the walk was cancelled
    Status status;
    uint64_t unreadable = 0; // folders that were skipped, mostly for lack of permission
};

// Indexes everything below root that is on the same volume, without privileges. Ids
// are synthetic. Hard links are recognised on Linux only: Windows does not report link
// counts while listing, so there each name counts its full size.
// progress runs on a worker thread, now and then.
WalkResult walkTree(const std::string &root, const WalkOptions &, const CancelToken &,
                    const std::function<void(uint64_t entries)> &progress = {});

} // namespace qtx

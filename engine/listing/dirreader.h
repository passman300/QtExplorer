#pragma once

#include "core/types.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace qtx {

struct RawDirEntry {
    std::string_view name; // valid until the next call to next() or open()
    uint64_t size = 0, allocated = 0, fileId = 0;
    int64_t mtimeMs = 0, ctimeMs = 0;
    uint32_t links = 1; // 1 when the platform does not report it while listing
    uint16_t attrs = 0;
};

// Streams one directory at a time, one OS buffer per call. Reusable, so that a
// tree walk allocates its buffers once per thread. Internal to the engine.
class DirReader {
public:
    // helpers: extra threads for folders larger than one buffer, where the
    // platform needs a system call per file for its metadata.
    // oldSystem: behave as on a file system without the fast request (Windows, for tests).
    explicit DirReader(unsigned helpers = 0, bool oldSystem = false);
    ~DirReader();

    Status open(const std::string &path);
    // Replaces `batch`. `end` is set together with the last entries when that is
    // known without waiting, otherwise with a final empty batch.
    Status next(std::vector<RawDirEntry> &batch, bool &end);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

} // namespace qtx

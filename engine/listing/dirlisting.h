#pragma once

#include "core/jobs.h"
#include "core/types.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace qtx {

struct Entry {
    uint64_t size, allocated, fileId; // fileId 0 = unknown
    int64_t mtimeMs, ctimeMs;         // Unix ms, 0 = unknown
    uint32_t nameOff;
    uint16_t nameLen, attrs; // bytes of WTF-8; Attr bits
};
static_assert(sizeof(Entry) == 48);

struct DirListing {   // immutable once published
    std::string path; // absolute, native separators, no \\?\ prefix
    std::vector<Entry> entries; // enumeration order; row id = index
    std::string names;
    bool complete = false;

    std::string_view name(uint32_t row) const
    {
        const Entry &e = entries[row];
        return {names.data() + e.nameOff, e.nameLen};
    }
};
using ListingPtr = std::shared_ptr<const DirListing>;

struct ListEvent {
    ListingPtr listing; // never null
    Status status;
    bool last = false;
};

// Blocking. The first event follows the first OS buffer, later ones come at most
// every 50 ms, then exactly one with last = true (not sent when cancelled). Each
// listing is cumulative and keeps earlier row ids. The sink runs on the calling
// thread. After a failure the last listing holds what was read and is not complete.
void listDirectory(std::string path, const CancelToken &,
                   const std::function<void(ListEvent)> &sink);

} // namespace qtx

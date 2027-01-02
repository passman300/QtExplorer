#pragma once

#include "listing/dirview.h"

#include <algorithm>
#include <memory>
#include <vector>

// Everything a FileView needs to show a folder. Made on a worker thread, immutable after.
struct FolderSnapshot {
    qtx::ViewPtr view;
    std::shared_ptr<const std::vector<uint64_t>> sizes; // per row id, kUnknownSize allowed; null = not asked yet
    uint64_t largest = 0;                               // of the shown items, for the measure bars

    // Where the items of an earlier view are now: old position -> new one, or UINT32_MAX.
    qtx::ViewPtr from;
    std::shared_ptr<const std::vector<uint32_t>> moved;

    std::shared_ptr<const std::vector<uint32_t>> mounts; // ascending rows where another drive appears; may be null
    bool isMount(uint32_t row) const { return mounts && std::ranges::binary_search(*mounts, row); }

    uint64_t sizeOf(uint32_t row) const
    {
        const qtx::Entry &e = view->listing->entries[row];
        if (!(e.attrs & qtx::kDir))
            return e.size;
        return sizes ? (*sizes)[row] : qtx::kUnknownSize;
    }
};

// `from` may be null. keptRows: the listing is the one behind `from`, or a longer version of
// it, so equal row ids mean the same file. The view is null if the token was cancelled.
FolderSnapshot makeSnapshot(qtx::ListingPtr, const qtx::ViewSpec &, std::shared_ptr<const std::vector<uint64_t>> sizes,
                            qtx::ViewPtr from, bool keptRows, const qtx::CancelToken &);

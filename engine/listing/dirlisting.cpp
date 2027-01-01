#include "listing/dirlisting.h"

#include "core/os.h"
#include "listing/dirreader.h"

#include <algorithm>
#include <chrono>
#include <thread>

namespace qtx {

void listDirectory(std::string path, const CancelToken &token,
                   const std::function<void(ListEvent)> &sink)
{
    using Clock = std::chrono::steady_clock;

    auto listing = std::make_shared<DirListing>();
    listing->path = normalizePath(path);

    DirReader reader(std::min(3u, std::max(1u, std::thread::hardware_concurrency()) - 1));
    Status status = reader.open(listing->path);
    std::vector<RawDirEntry> batch;
    bool end = !status, published = false;
    Clock::time_point nextPublish{};

    while (!end) {
        if (token.cancelled())
            return;
        status = reader.next(batch, end);
        end = end || !status;
        // Grow geometrically ourselves: an exact reserve per batch would copy every time.
        const size_t needed = listing->entries.size() + batch.size();
        if (needed > listing->entries.capacity())
            listing->entries.reserve(end ? needed : std::max(needed, listing->entries.size() * 2));
        for (const RawDirEntry &e : batch) {
            listing->entries.push_back({e.size, e.allocated, e.fileId, e.mtimeMs, e.ctimeMs,
                                        static_cast<uint32_t>(listing->names.size()),
                                        static_cast<uint16_t>(e.name.size()), e.attrs});
            listing->names.append(e.name);
        }
        if (end)
            break;
        const auto now = Clock::now();
        if (!published || now >= nextPublish) {
            if (token.cancelled())
                return;
            published = true;
            sink({std::make_shared<const DirListing>(*listing), {}, false});
            const auto done = Clock::now();
            // A huge folder must not spend its time copying and re-sorting snapshots.
            nextPublish = done + std::max<Clock::duration>(std::chrono::milliseconds(50), (done - now) * 4);
        }
    }
    if (token.cancelled())
        return;
    listing->complete = static_cast<bool>(status);
    sink({std::move(listing), status, true});
}

} // namespace qtx

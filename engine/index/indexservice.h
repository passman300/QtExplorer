#pragma once

#include "core/jobs.h"
#include "index/search.h"
#include "listing/dirlisting.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace qtx {

class HelperLauncher;

struct VolumeState {
    std::string root;
    enum Phase : uint8_t {
        None,
        Cached,   // usable, from an earlier run; a walk follows
        Scanning, // entries counts up; an older index stays usable meanwhile
        Ready,    // read completely in this session
        Failed,   // the walk failed; an older index stays usable
    } phase = None;
    enum Source : uint8_t { Nothing, Walk, Mft } source = Nothing; // of the usable index
    uint64_t entries = 0;
    int64_t asOfMs = 0; // when the usable index was taken; 0 = none
    uint64_t unreadable = 0;
    Status status; // of the last walk
    bool canUseMft = false;    // fastScan can work here; the user may still decline
    bool fastScanning = false; // from fastScan, including the UAC prompt, to its end
    Status fastStatus;         // of the last fastScan, e.g. ElevationDeclined; kept until the next
};

// Owns one index per opened volume: cache first, then a background walk or, if the user
// asks for it, a fast scan, kept in step with the folders that the user opens. Public methods are called on the UI thread and
// never block; callbacks arrive there too, and not after the service or the returned
// token is gone. Must be destroyed before the Jobs it was given.
class IndexService {
public:
    // launcher: null = the platform's own.
    IndexService(Jobs &, std::string cacheDir, std::function<void(const VolumeState &)> changed,
                 std::shared_ptr<HelperLauncher> launcher = nullptr);
    ~IndexService();
    IndexService(const IndexService &) = delete;
    IndexService &operator=(const IndexService &) = delete;

    void open(std::string root);   // no effect if it is open already
    void rescan(std::string root); // walk again, also if it is not open yet
    // Explicit user action only, because it shows the UAC prompt. Opens the volume if
    // needed. A walk goes on meanwhile; the fast scan ends it only when it has succeeded.
    void fastScan(std::string root);
    void clearCache();             // deletes the cache files; indexes in memory stay
    void observed(ListingPtr);     // a folder the user opened; reconciles it

    CancelToken search(Query, std::function<void(SearchResult)>);
    // One per row id: the subtree total of a folder, a file's own size, or kUnknownSize.
    CancelToken folderSizes(ListingPtr, std::function<void(std::vector<uint64_t>)>);

    struct MapNode {
        std::string name;
        uint64_t bytes;
        uint16_t attrs;
        uint32_t parent; // position in the result; [0] is the folder itself
        int64_t mtimeMs; // whole seconds, 0 = unknown
    };
    // The largest maxNodes entries below folder. A parent always precedes its children,
    // and what its children do not add up to was left out. Empty if it is not indexed.
    CancelToken treemap(std::string folder, uint32_t maxNodes,
                        std::function<void(std::vector<MapNode>)>);

private:
    struct Impl;
    std::shared_ptr<Impl> d_;
};

} // namespace qtx

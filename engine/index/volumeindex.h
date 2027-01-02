#pragma once

#include "core/types.h"
#include "listing/dirlisting.h"

#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace qtx {

// Never leaves the engine: compaction renumbers ids.
using EntryId = uint32_t;
inline constexpr EntryId kNoEntry = UINT32_MAX;

struct RawEntry { // the only input format, from any source
    uint64_t frn, parentFrn; // NTFS: seq<<48|record. Elsewhere: synthetic, seq 0
    uint64_t size, allocated;
    int64_t mtimeMs;
    uint16_t attrs;
    std::string_view name; // ignored for the root
};

struct Checkpoint {
    uint64_t volumeSerial = 0;
    int64_t takenMs = 0;
};

struct Delta {
    enum Kind : uint8_t {
        UpsertLink, // add or refresh (parentFrn, name) -> frn
        RemoveLink, // remove (parentFrn, name)
    } kind;
    uint64_t frn = 0, parentFrn = 0, size = 0, allocated = 0;
    int64_t mtimeMs = 0;
    uint16_t attrs = 0;
    std::string name = {};
};

// All names, sizes and links of one volume, as a mutable structure of arrays.
// Any number of Readers may be open while the single writer thread waits its turn.
class VolumeIndex {
public:
    struct Impl;

    class Builder { // not thread safe; use one per worker, then merge
    public:
        Builder(std::string rootPath, uint64_t rootFrn, uint32_t clusterBytes);
        ~Builder();
        Builder(Builder &&) noexcept;
        Builder &operator=(Builder &&) noexcept;
        // False = rejected input (bad name or ids, pool full). The root itself must
        // be added once, with frn == rootFrn.
        bool add(const RawEntry &);
        void merge(Builder &&);
        // Entries that do not lead back to the root are dropped. Null if there is no root.
        std::shared_ptr<VolumeIndex> finish(Checkpoint);

    private:
        struct Impl;
        std::unique_ptr<Impl> d_;
    };

    class Reader { // holds the shared lock: never on the UI thread, never nested
    public:
        explicit Reader(const VolumeIndex &);
        uint32_t count() const; // includes dead ids
        uint32_t liveCount() const;
        EntryId root() const;
        EntryId parent(EntryId) const;
        EntryId firstChild(EntryId) const;  // kNoEntry for files
        EntryId nextSibling(EntryId) const; // skips dead entries
        EntryId find(std::string_view absPath) const;
        std::string_view name(EntryId) const;
        std::string path(EntryId) const;
        uint64_t size(EntryId) const; // directories: subtree total
        uint64_t allocated(EntryId) const;
        int64_t mtimeMs(EntryId) const; // whole seconds, 0 = unknown
        uint16_t attrs(EntryId) const;

    private:
        const Impl &v_;
        std::shared_lock<std::shared_mutex> l_;
        friend struct IndexAccess;
    };

    enum class Apply : uint8_t {
        Ok,
        NeedsCompaction, // replace the index by compacted() and apply the same input again
        NeedsRescan,     // the input refers to things that the index does not know
    };

    explicit VolumeIndex(std::unique_ptr<Impl>);
    ~VolumeIndex();

    // apply, reconcile and setCheckpoint: one writer thread only. Applying the same
    // input twice gives the same result as once. For a renamed directory the upsert
    // must come before the removal of the old name, or its contents are lost.
    Apply apply(std::span<const Delta>);
    // Makes one directory match a complete listing. Paths of directories whose
    // contents the index has not seen yet are appended to newDirs.
    Apply reconcile(const DirListing &, std::vector<std::string> *newDirs = nullptr);
    // A copy without dead entries, with room for at least this many more.
    std::shared_ptr<VolumeIndex> compacted(size_t extraEntries = 0, size_t extraNameBytes = 0) const;

    const std::string &rootPath() const;
    Checkpoint checkpoint() const;
    void setCheckpoint(Checkpoint);
    size_t memoryBytes() const;

    Status save(const std::string &file) const; // temp file + atomic replace
    static std::shared_ptr<VolumeIndex> load(const std::string &file, Status &);

private:
    std::unique_ptr<Impl> d_;
    friend struct IndexAccess;
};
using IndexPtr = std::shared_ptr<VolumeIndex>;

} // namespace qtx

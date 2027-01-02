#pragma once

#include "index/volumeindex.h"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <memory>
#include <mutex>

namespace qtx {

// Fixed-capacity array that never reallocates, so appending under the lock is
// always cheap, and that leaves new elements uninitialised.
template <typename T>
class Column {
public:
    void allocate(size_t capacity)
    {
        data_ = std::make_unique_for_overwrite<T[]>(capacity);
        capacity_ = capacity;
        size_ = 0;
    }
    void resize(size_t n)
    {
        assert(n <= capacity_);
        size_ = n;
    }
    void push(T v)
    {
        assert(size_ < capacity_);
        data_[size_++] = v;
    }
    void append(const T *from, size_t n)
    {
        assert(n <= capacity_ - size_);
        if (n)
            std::memcpy(data_.get() + size_, from, n * sizeof(T));
        size_ += n;
    }
    void fill(T v) { std::fill_n(data_.get(), size_, v); }
    T &operator[](size_t i)
    {
        assert(i < size_);
        return data_[i];
    }
    const T &operator[](size_t i) const
    {
        assert(i < size_);
        return data_[i];
    }
    T *data() { return data_.get(); }
    const T *data() const { return data_.get(); }
    size_t size() const { return size_; }
    size_t room() const { return capacity_ - size_; }
    size_t bytes() const { return capacity_ * sizeof(T); }

private:
    std::unique_ptr<T[]> data_;
    size_t size_ = 0, capacity_ = 0;
};

inline constexpr uint32_t kMaxEntries = UINT32_MAX - (1u << 20);
inline constexpr uint64_t kMaxPoolBytes = UINT32_MAX - (16u << 20);
inline constexpr size_t kMaxNameBytes = 2048;
inline constexpr uint32_t kMaxDepth = 16384; // Windows paths have at most 32767 characters
inline constexpr uint16_t kStoredAttrs = kDir | kHidden | kSystem | kReparse | kReadOnly | kCloudOnly;

// Record numbers index a table, so they may not be much larger than the entry count.
inline uint64_t maxRecord(uint64_t entries)
{
    return std::min<uint64_t>(entries * 64 + (16u << 20), UINT32_MAX - 1);
}

bool validName(std::string_view name);
uint64_t cacheChecksum(const void *data, size_t bytes, uint64_t seed);

struct VolumeIndex::Impl {
    mutable std::shared_mutex mutex;

    std::string rootPath;
    uint32_t clusterBytes = 4096;
    bool realIds = false; // ids are NTFS file references, so listings can be matched by id
    Checkpoint checkpoint;
    EntryId root = kNoEntry;
    uint32_t dead = 0;

    // One row per EntryId. Names never change for an id, so nameOff strictly
    // increases and maps a position in the pool back to its entry.
    Column<uint32_t> nameOff, parent;
    Column<uint32_t> firstChild; // files: next hard link of the same record
    Column<uint32_t> nextSibling;
    Column<uint64_t> size; // directories: subtree totals
    Column<uint32_t> clusters, mtime, record;
    Column<uint16_t> seq, attrs;
    Column<char> pool;             // NUL terminated names
    Column<uint32_t> idOfRecord;   // the primary entry of each record

    uint32_t nextRecord = 0; // one past the highest record in use: the next synthetic id

    // Reserves slack on top, so that deltas rarely need a compaction.
    void allocate(size_t entries, size_t poolBytes);
    void allocateRecords(uint32_t highest, size_t extra = 0);
    uint32_t count() const { return static_cast<uint32_t>(nameOff.size()); }
    bool has(EntryId id) const { return id < count(); }
    bool live(EntryId id) const { return has(id) && !(attrs[id] & kDead); }
    bool isDir(EntryId id) const { return attrs[id] & kDir; }
    std::string_view name(EntryId id) const
    {
        const size_t end = id + 1 < count() ? nameOff[id + 1] : pool.size();
        return {pool.data() + nameOff[id], end - nameOff[id] - 1};
    }
    uint32_t toClusters(uint64_t bytes) const
    {
        return static_cast<uint32_t>(bytes / clusterBytes + (bytes % clusterBytes != 0));
    }
    std::string path(EntryId id) const;
    EntryId find(std::string_view absPath) const;
    EntryId childNamed(EntryId dir, std::string_view name) const; // exact match
    EntryId nextLive(EntryId id) const
    {
        while (id != kNoEntry && (attrs[id] & kDead))
            id = nextSibling[id];
        return id;
    }

    // Fills idOfRecord and the hard link chains. Entries that clash are marked dead,
    // or make it return false if `strict`.
    bool linkRecords(bool strict, size_t extraRecords = 0);
    // Then derives children and folder totals from `parent`. Entries that do not lead
    // to the root are marked dead, or make it return false if `strict`.
    bool linkTree(bool strict);
    // Takes dead entries out of a file's hard link chain and returns its primary,
    // promoting an alias if the old primary died. kNoEntry if no link is left.
    EntryId repairChain(EntryId primary);

    // --- mutation, under the exclusive lock
    EntryId idOf(uint64_t frn) const;
    bool isInside(EntryId id, EntryId ancestor) const; // or the same entry
    void addToAncestors(EntryId parentId, uint64_t bytes, uint32_t clusterCount);
    void subtractFromAncestors(EntryId parentId, uint64_t bytes, uint32_t clusterCount);
    bool hasRoom(size_t nameBytes, uint32_t rec) const;
    // The caller has checked hasRoom and links the new entry to its record.
    EntryId append(EntryId parentId, uint64_t frn, std::string_view name, uint64_t bytes,
                   uint32_t clusterCount, uint32_t mtimeSec, uint16_t a);
    void remove(EntryId top);
    void refresh(EntryId primary, uint64_t bytes, uint32_t clusterCount, uint32_t mtimeSec, uint16_t a);
    // Adds a new name for frn: a new entry, another hard link, or a moved directory.
    // The caller deals with an existing child of the same name.
    Apply addLink(EntryId parentId, uint64_t frn, std::string_view name, uint64_t bytes,
                  uint32_t clusterCount, uint32_t mtimeSec, uint16_t a);
    bool wantsCompaction() const { return dead > 1024 && dead > count() / 8; }
};

struct IndexAccess {
    static const VolumeIndex::Impl &impl(const VolumeIndex::Reader &r) { return r.v_; }
    static VolumeIndex::Impl &impl(const VolumeIndex &v) { return *v.d_; }
};

inline uint32_t toSeconds(int64_t ms)
{
    return ms <= 0 ? 0 : static_cast<uint32_t>(std::min<int64_t>(ms / 1000, UINT32_MAX));
}
inline uint32_t recordOf(uint64_t frn) { return static_cast<uint32_t>(frn & 0xFFFFFFFF); }
inline uint16_t seqOf(uint64_t frn) { return static_cast<uint16_t>(frn >> 48); }
inline bool validFrn(uint64_t frn)
{
    return ((frn >> 32) & 0xFFFF) == 0 && recordOf(frn) != UINT32_MAX;
}
inline uint64_t makeFrn(uint32_t record, uint16_t seq) { return (uint64_t(seq) << 48) | record; }

} // namespace qtx

#pragma once

#include "ops/fileops.h"

#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Internal to engine/ops. Portable: work, planning, names. Per platform: lookup() and
// the functions marked "backend".
namespace qtx::ops {

struct Info { // of the item itself, never of a link's target
    bool exists = false, isDir = false, isLink = false;
    bool isMount = false; // the root of a mounted file system
    uint64_t size = 0;
    int64_t mtimeMs = 0;
    uint64_t dev = 0, ino = 0;
    Status status; // why not, when !exists
    bool sameAs(const Info &o) const { return exists && o.exists && ino && dev == o.dev && ino == o.ino; }
};
Info lookup(const std::string &path);
Info lookupTarget(const std::string &path); // follows links
Status listNames(const std::string &dir, std::vector<std::string> &names);
// The same with what the listing knows about each; identities may be missing.
Status listInfos(const std::string &dir, std::vector<std::pair<std::string, Info>> &out);
bool isRoot(const std::string &path, const Info &info); // a drive, share or mount point
// True if `dir` is the folder `folder`, or lies anywhere below it. Sees through links.
bool isWithin(const std::string &dir, const Info &folder, const std::string &folderPath);
Why whyOf(Status);

// What an operation did, and so what undo has to revert.
enum class StepKind : uint8_t {
    Created,    // `to` is new, a copy of `from` (empty for a new folder)
    Moved,      // from -> to
    Trashed,    // from -> to, a path inside the trash
    Restored,   // from (inside the trash) -> to
    RemovedDir, // `from` was an empty folder
    Uncopied,   // `to`, a copy of `from`, was removed in a way that only copying again reverts
};
struct Step {
    StepKind kind = StepKind::Created;
    OpKind op = OpKind::Copy; // the operation that this belongs to, for backends that redo
    std::string from, to;
    uint64_t dev = 0, ino = 0; // Moved, Restored, Trashed: identity of `to`
    uint64_t digest = 0;       // Created: see Digest
    uint32_t mode = 0777;      // RemovedDir
};

// Order-independent summary of a tree: names, types, sizes and mtimes to 2 s, which is
// what every file system can keep. Tells whether a copy was touched since.
struct Digest {
    static uint64_t root();
    static uint64_t child(uint64_t parent, std::string_view name);
    static uint64_t entry(uint64_t path, bool isDir, bool isLink, uint64_t size, int64_t mtimeSec);
};
uint64_t digestTree(const std::string &path, bool &complete);

class Work { // one running operation; shared by its threads
public:
    Work(CancelToken t, std::function<void(OpProgress)> emitProgress)
        : token(std::move(t)), emit(std::move(emitProgress)) {}

    // True means: leave the rest undone. Ask only before work that remains.
    bool stopped()
    {
        if (!fatal_.load(std::memory_order_relaxed) && !token.cancelled())
            return false;
        cutShort = true;
        return true;
    }
    bool outOfSpace() const { return fatal_; }
    // Records a failure. A full disk also stops everything else.
    void problem(std::string from, std::string to, Why, Status = {});
    void addDone(uint64_t items, uint64_t bytes = 0)
    {
        itemsDone += items;
        bytesDone += bytes;
    }
    // Call often: posts at most one report per 50 ms.
    void tick(std::string_view current);
    // Index into result.items for a source, whose first failure it then shows.
    void setItem(size_t index, Why, Status = {});

    CancelToken token;
    std::function<void(OpProgress)> emit;
    std::atomic<bool> cutShort{false};
    std::atomic<uint64_t> itemsDone{0}, itemsTotal{0}, bytesDone{0}, bytesTotal{0};
    OpResult result;
    std::vector<Step> steps; // op thread only
    std::mutex mutex;        // result

private:
    std::atomic<bool> fatal_{false};
    std::atomic<int64_t> lastTick_{0};
    std::mutex tickMutex_;
};

struct Action {
    std::string from, to;
    Info info;            // of from
    bool replace = false; // `to` is a file the user gave up
    size_t item = 0;      // index into result.items
};
struct Plan {
    std::vector<Action> actions;
    struct Dir {
        std::string from;
        size_t item;
        uint64_t dev = 0, ino = 0;
    };
    std::vector<Dir> merged; // folders whose contents are in `actions`, parents first
};
// Decides what goes where. Changes nothing on disk. Refusals go to work.result; with
// `collisions` it only collects them.
Plan planTransfer(const OpRequest &, Work &, std::vector<Collision> *collisions);

// "name (2).ext", or "name (2)" for a folder; the first that is neither on disk nor in `taken`.
std::string uniquePath(const std::string &path, bool isDir, const std::unordered_set<std::string> *taken);
std::string baseName(const std::string &path);
std::string pathKey(const std::string &path); // equal for paths the platform takes as equal
// Without duplicates and without anything inside another of the sources.
std::vector<std::string> topmost(const std::vector<std::string> &sources);
uint64_t emptyDirDigest();

// backend
void transfer(Work &, Plan, bool move, void *ownerWindow);
void recycle(Work &, const OpRequest &);
void deleteForever(Work &, const OpRequest &);
void rename(Work &, const OpRequest &);
void newFolder(Work &, const OpRequest &);
// Undoes a rename by another one: a move cannot tell names that differ only in case.
void revertRename(Work &, const Step &);
// Reverts `steps` from the last to the first and records what that did in work.steps.
// Steps not tried because of a cancel remain in `steps`.
void revert(Work &, std::vector<Step> &steps, void *ownerWindow);

// For the revert of Created: None if `to` is still exactly what the operation made.
Why unchanged(const Step &);
// True if `from` is still identical to the copy, so that the copy may go without a trash.
bool originalRemains(const Step &);

} // namespace qtx::ops

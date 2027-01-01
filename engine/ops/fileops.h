#pragma once

#include "core/jobs.h"
#include "core/types.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// File operations. The rules every one of them keeps:
//  - a source is removed only after its copy is complete and on disk;
//  - a file has its final name only when it is complete;
//  - nothing is overwritten unless the caller chose Replace for exactly that source.
namespace qtx {

enum class OpKind : uint8_t { Copy, Move, Recycle, DeleteForever, Rename, NewFolder };

// Why an item was not processed, in terms a person can act on.
enum class Why : uint8_t {
    None,
    Skipped, // the caller's choice, not a failure
    Cancelled,
    NotFound,
    AccessDenied,
    InUse,
    NoSpace,
    TooLarge, // for the destination file system
    NameTooLong,
    InvalidName,
    ReadOnly, // the whole volume
    Exists,   // a collision nobody chose a policy for
    TypeMismatch, // a file would have to replace a folder, or a folder a file
    SameFile, // source and destination are the same item
    IntoItself,
    IsRoot,
    NoTrash,
    Changed, // the item is no longer the one the operation dealt with
    Offline,
    Unsupported,
    Io,
};

enum class Policy : uint8_t {
    Skip,
    Replace,  // files only; a folder merges with a folder
    KeepBoth, // "report (2).pdf"
};
struct Choice {
    std::string from; // as in Collision::from
    Policy policy = Policy::Skip;
};

struct OpRequest {
    OpKind kind = OpKind::Copy;
    std::vector<std::string> sources; // absolute
    std::string destDir;              // Copy, Move, NewFolder
    std::string newName;              // Rename, NewFolder
    void *ownerWindow = nullptr;      // Windows: parent of an elevation prompt
    std::vector<Choice> choices;      // answers to check()
    std::vector<std::string> targets; // Copy, Move: full target paths, used instead of destDir
};

struct ItemInfo {
    bool isDir = false, isLink = false;
    uint64_t size = 0;
    int64_t mtimeMs = 0;
};
struct Collision {
    std::string from, to;
    ItemInfo incoming, existing;
    bool canReplace = true; // false when one is a folder and the other is not
};
struct CheckResult {
    std::vector<Collision> collisions; // folders merge, so theirs are the files inside them
    bool sourceIsDir = false;          // of the first source
    bool cancelled = false;
};

struct OpItem {
    std::string from, to; // Recycle: to = the path inside the trash, where it is known
    Status status;
    Why why = Why::None;
};
struct OpProgress {
    uint64_t done = 0, total = 0; // files and folders
    uint64_t bytesDone = 0, bytesTotal = 0;
    std::string current;
};
struct OpResult {
    OpKind kind = OpKind::Copy;
    std::vector<OpItem> items;    // one per source; for undo and redo, one per step
    std::vector<OpItem> problems; // failures at any depth, at most kMaxProblems
    uint64_t problemCount = 0;
    uint64_t done = 0;            // files and folders processed
    bool aborted = false;         // cancelled, or given up because the disk is full
    bool originalsKept = false;   // Move: aborted after copying, before removing the sources
    // Existing files overwritten. Nothing brings their old contents back: undo leaves them
    // as they are, and its result has the same number here.
    uint64_t replaced = 0;
    Status status;                // the first failure
    uint64_t undoId = 0;          // 0 = cannot be undone
};
inline constexpr size_t kMaxProblems = 1000;
inline constexpr size_t kUndoSteps = 50;

// None, or InvalidName / NameTooLong by this platform's rules. Does not touch the disk.
Why checkName(std::string_view name);

class FileOps { // public methods and callbacks: UI thread
public:
    using OnProgress = std::function<void(OpProgress)>; // at most every 50 ms
    using OnResult = std::function<void(OpResult)>;     // exactly once, also after a cancel

    explicit FileOps(Poster);
    ~FileOps(); // shutdown(2 s). No callback runs afterwards.
    FileOps(const FileOps &) = delete;
    FileOps &operator=(const FileOps &) = delete;

    // Cancels what is running and waits for it. False means that a worker is stuck in the
    // system, so that the process must end with _Exit instead of unwinding, as after
    // Jobs::shutdown(). Only the first call waits.
    bool shutdown(std::chrono::milliseconds timeout);
    // The same question about every FileOps so far, also those that are gone. Any thread.
    static bool allWorkersEnded();

    // Copy and Move: every collision, so that the user is asked once, before anything happens.
    CancelToken check(OpRequest, std::function<void(CheckResult)>);
    CancelToken start(OpRequest, OnProgress, OnResult);

    // False while an undo or redo is running, so that steps never overlap.
    bool canUndo() const;
    bool canRedo() const;
    OpKind undoKind() const; // of the operation that undo() would revert
    OpKind redoKind() const;
    // A cancelled undo keeps its remaining steps on the stack; a failed step is dropped.
    CancelToken undo(void *ownerWindow, OnProgress, OnResult);
    CancelToken redo(void *ownerWindow, OnProgress, OnResult);

private:
    struct Impl;
    std::shared_ptr<Impl> d_;
};

} // namespace qtx

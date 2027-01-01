#pragma once

#include "ops/ops_p.h"

#include <string>
#include <vector>

// The shell's file operation engine, IFileOperation. Internal to the Windows backend.
namespace qtx::ops {

enum class Verb : uint8_t { Copy, Move, Recycle, Delete, Rename, NewFolder };

struct ShellItem { // one top-level item of a batch
    std::string from, to;
    bool replace = false; // `to` is a file that may be overwritten
    // results
    bool done = false;
    Why why = Why::Cancelled; // stays so when the batch ended before this item
    Status status;
    std::string created; // what the shell reports; may differ from `to` after a collision
};

// Runs the items on the calling thread, which becomes a COM STA for the time being, with
// the shell's own dialogs off except for an elevation prompt. Failures below a top-level
// item go to work.problem(); those of the items themselves are in the results only.
void runShell(Work &, Verb, std::vector<ShellItem> &, void *ownerWindow);

} // namespace qtx::ops

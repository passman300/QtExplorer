#pragma once

#include "ops/ops_p.h"

#include <iterator>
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

// The shell ends a whole batch at an item that its Recycle Bin does not take, and one such
// item can make it say so of the first. Only a batch of one tells whom it means: that one is
// marked NoTrash. `run` gets a batch and returns true if something in it was refused, which
// was not touched. Portable, so that it is tested everywhere.
template <typename Run>
void recycleInBatches(Work &w, std::vector<ShellItem> &items, Run run)
{
    const auto open = [&](size_t i) { return !items[i].done && items[i].why == Why::Cancelled; };
    if (!run(items))
        return;
    // In order, and with a small batch after every refusal: a batch costs time for each of
    // its items, and there may be thousands that are refused.
    for (size_t at = 0, size = 1;;) {
        while (at < items.size() && !open(at))
            ++at;
        if (at == items.size() || w.stopped())
            return;
        size_t end = at;
        while (end < items.size() && end - at < size && open(end))
            ++end;
        const auto first = items.begin() + ptrdiff_t(at), last = items.begin() + ptrdiff_t(end);
        std::vector<ShellItem> batch(std::make_move_iterator(first), std::make_move_iterator(last));
        const bool refused = run(batch);
        std::move(batch.begin(), batch.end(), first);
        if (refused) {
            if (end - at == 1)
                items[at].why = Why::NoTrash;
            size = 1;
            continue;
        }
        for (size_t i = at; i < end; ++i) { // the shell had its chance with these
            if (open(i))
                return; // cancelled, which ends everything
        }
        size *= 2;
    }
}

// Runs the items on the calling thread, which becomes a COM STA for the time being, with
// the shell's own dialogs off except for an elevation prompt. Failures below a top-level
// item go to work.problem(); those of the items themselves are in the results only.
void runShell(Work &, Verb, std::vector<ShellItem> &, void *ownerWindow);

} // namespace qtx::ops

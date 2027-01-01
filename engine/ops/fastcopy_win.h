#pragma once

#include "ops/shellop_win.h"

// Copying without the shell, which takes milliseconds for every file.
namespace qtx::ops {

// Copies the items to where nothing may be yet, several files at a time, and sets their
// results as runShell() does. Whatever needs the shell is not touched and goes to `rest`:
// links, names taken meanwhile, and everything that may need an administrator. `from`
// tells where each of those comes from.
struct Origin {
    size_t item;
    bool inside; // a part of that item, and not the item itself
};
void copyFast(Work &, std::vector<ShellItem> &items, std::vector<ShellItem> &rest, std::vector<Origin> &from);

} // namespace qtx::ops

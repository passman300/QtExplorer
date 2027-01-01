#pragma once

#include "ops/shellop_win.h"

// Copying without the shell, which takes milliseconds for every file.
namespace qtx::ops {

// Copies the items to where nothing may be yet, several files at a time, and sets their
// results as runShell() does. Whatever needs the shell is not touched and goes to `rest`:
// links, names taken meanwhile, and everything that may need an administrator. There, an
// item that is one of `items` itself has its index in `owner`, and others have kInside.
inline constexpr size_t kInside = SIZE_MAX;
void copyFast(Work &, std::vector<ShellItem> &items, std::vector<ShellItem> &rest, std::vector<size_t> &owner);

} // namespace qtx::ops

#pragma once

#include "core/types.h"

#include <functional>
#include <memory>
#include <string>

namespace qtx {

// Watches one directory, not its subfolders, and coalesces changes over 100 ms.
// The constructor opens the directory, so call it off the UI thread, and before
// listing the folder: then no change can fall between the two. `changed` runs on
// the watcher's thread; after the folder itself disappears it is called one last
// time. The destructor is quick, but must not run inside `changed`.
class DirWatcher {
public:
    DirWatcher(std::string path, std::function<void()> changed);
    ~DirWatcher();
    DirWatcher(const DirWatcher &) = delete;
    DirWatcher &operator=(const DirWatcher &) = delete;

    Status status() const; // why the folder is not being watched, if it is not

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

} // namespace qtx

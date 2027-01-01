#pragma once

#include "ops/ops_p.h"

#include <cerrno>
#include <string>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

// Internal to the Linux backend.
namespace qtx::ops {

class Fd {
public:
    explicit Fd(int fd = -1) : fd_(fd) {}
    Fd(Fd &&o) noexcept : fd_(std::exchange(o.fd_, -1)) {}
    Fd &operator=(Fd &&o) noexcept
    {
        std::swap(fd_, o.fd_);
        return *this;
    }
    ~Fd()
    {
        if (fd_ >= 0)
            ::close(fd_);
    }
    int get() const { return fd_; }
    explicit operator bool() const { return fd_ >= 0; }
    int release() { return std::exchange(fd_, -1); }

private:
    int fd_;
};

// A path as the *at() calls want it. Paths beyond PATH_MAX go through the parent folder.
class Loc {
public:
    explicit Loc(const std::string &path);
    int dir = AT_FDCWD;
    const char *name; // points into the path given

private:
    Fd hold_;
};

// Both return 0 or an errno. renameNew never replaces anything.
int renameNew(const std::string &from, const std::string &to);
int renameOver(const std::string &from, const std::string &to);
// Copies what rename cannot move; with `move`, removes each source once its copy is on disk.
void copyTrees(Work &, std::vector<Action> &, bool move);
void removeTrees(Work &, const std::vector<std::string> &paths);

class Trash {
public:
    // Moves `from` into the trash of its own volume. `to` = where it is now.
    Why put(const std::string &from, const Info &, std::string &to, Status &);
    bool available(const std::string &path, uint64_t dev) { return !placeFor(path, dev).dir.empty(); }
    // Back to `to`, which must be free.
    static Why restore(const std::string &trashed, const std::string &to, Status &);

private:
    struct Place {
        uint64_t dev = 0;
        std::string dir; // empty: this volume has no usable trash
        std::string top; // paths are recorded relative to it; empty for the home trash
        std::unordered_map<std::string, uint32_t> next; // first number to try per taken name
    };
    Place &placeFor(const std::string &path, uint64_t dev);
    std::vector<Place> places_;
};

} // namespace qtx::ops

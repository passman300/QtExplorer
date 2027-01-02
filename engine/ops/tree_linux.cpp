#include "core/os.h"
#include "ops/linux_p.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <thread>

#include <dirent.h>
#include <signal.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/xattr.h>

namespace qtx::ops {

namespace {

constexpr uint32_t kNone = UINT32_MAX;
constexpr int kReplaced = -1; // instead of an errno: something else took its place since the scan
constexpr size_t kBuffer = 256 * 1024;
constexpr size_t kOpenDepth = 24; // folders that one thread holds open, per tree
constexpr size_t kStep = 16 * 1024 * 1024; // between two looks at the cancel token

struct Id {
    dev_t dev = 0;
    ino_t ino = 0; // 0: not seen yet
    bool operator==(const Id &) const = default;
};
Id idOf(const struct stat &st) { return {st.st_dev, st.st_ino}; }

struct Node {
    uint32_t parent = kNone; // kNone: a root, named by roots_[root]
    uint32_t root = 0;
    uint32_t nameOff = 0;
    uint16_t nameLen = 0;
    enum State : uint8_t { Waiting, Done, Failed } state = Waiting;
    uint8_t type = DT_UNKNOWN;
    struct stat st {}; // of the source; refreshed from the open file when it is copied
    uint64_t hash = 0; // Digest path
    Id made;           // the folder that makeFolder() created
};

struct Root {
    std::string from, to;
    bool replace = false;
    size_t item = 0;
    bool troubled = false; // something in it failed or was not reached
    Id fromDir, toDir;     // the folders that hold `from` and `to`, as scan() found them
};

bool sameFile(const struct stat &a, const struct stat &b)
{
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size
        && a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec
        && a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}

// A snapshot of some trees, taken before anything changes. What appears in them later is
// neither copied nor deleted, and a copy into a tree cannot chase its own output. Every
// folder is reached from the one above it, without following a link, and has to be the one
// that the scan saw or the copy made: a folder swapped for a link leads nowhere.
class Trees {
public:
    explicit Trees(Work &w) : w_(w) {}

    void add(std::string from, std::string to, bool replace, size_t item)
    {
        Node n;
        n.root = uint32_t(roots_.size());
        n.hash = Digest::root();
        nodes_.push_back(n);
        roots_.push_back({std::move(from), std::move(to), replace, item, false, {}, {}});
    }

    void scan();
    void copy();
    void finishFolders();
    bool flush(); // every copy is on disk
    void removeSources(bool onlyCopied);
    std::vector<uint64_t> digests() const;
    std::vector<bool> removedAny() const; // per root, after removeSources(true)

    std::vector<Root> &roots() { return roots_; }
    const Node &rootNode(size_t i) const { return nodes_[i]; } // the first nodes are the roots

private:
    class Chain; // the way to one folder
    struct Dirs; // one thread's open folders
    std::string_view name(const Node &n) const { return {names_.data() + n.nameOff, n.nameLen}; }
    std::string nodeName(uint32_t i, bool target) const;
    std::string path(uint32_t i, bool target) const;
    void fail(uint32_t i, int error)
    {
        if (error == kReplaced)
            return fail(i, Why::Changed);
        const Status status = osStatus(uint32_t(error));
        fail(i, whyOf(status), status);
    }
    void fail(uint32_t i, Why, Status = {});
    bool makeFolder(uint32_t i, Chain &);
    void copyNode(uint32_t i, Dirs &);
    int copyFile(Node &, int from, const char *name, int to, const char *target, bool replace);
    int copyData(int in, int out, const struct stat &);
    int copyRange(int in, int out, off_t offset, off_t end, bool toEof);
    int commit(int dir, int fd, const char *temp, const char *target, bool replace);
    std::string tempName();
    void eachInParallel(const std::vector<uint32_t> &files, const std::function<void(uint32_t, Dirs &)> &);

    Work &w_;
    std::vector<Root> roots_;
    std::vector<Node> nodes_; // parents before children, siblings together
    std::string names_;
    std::atomic<bool> noClone_{false}, noRange_{false}, noTmpfile_{false};
    std::atomic<uint32_t> tempCounter_{0};
    const uint32_t tempId_ = std::random_device{}();
};

class Trees::Chain {
public:
    Chain(const Trees &t, bool target) : t_(t), target_(target) {}
    int error = 0; // why the last call returned -1

    // The open folder that holds root r.
    int above(const Root &r)
    {
        const std::string &path = target_ ? r.to : r.from;
        if (!top_ || !within(path, topPath_)) {
            topPath_ = parentPath(path);
            const Loc at(topPath_); // the user's own path: links in it count
            top_ = Fd(::openat(at.dir, at.name, O_RDONLY | O_DIRECTORY | O_CLOEXEC));
            struct stat st;
            if (!top_ || ::fstat(top_.get(), &st) != 0) {
                error = errno;
                top_ = Fd();
                return -1;
            }
            topId_ = idOf(st);
        }
        const Id &seen = target_ ? r.toDir : r.fromDir;
        if (seen.ino && seen != topId_) {
            error = kReplaced;
            return -1;
        }
        return top_.get();
    }
    Id aboveId() const { return topId_; } // of what above() returned

    // The open folder that is node i.
    int folder(uint32_t i)
    {
        todo_.clear();
        uint32_t at = i;
        for (;; at = t_.nodes_[at].parent) {
            while (!open_.empty() && (at == kNone || open_.back().node > at))
                open_.pop_back(); // parents have lower numbers, so this is not on the way
            if (at == kNone || (!open_.empty() && open_.back().node == at))
                break;
            todo_.push_back(at);
        }
        int dir = open_.empty() ? above(t_.roots_[t_.nodes_[i].root]) : open_.back().fd.get();
        for (size_t k = todo_.size(); dir >= 0 && k-- > 0;) {
            const Node &n = t_.nodes_[todo_[k]];
            Fd next = enter(dir, t_.nodeName(todo_[k], target_), target_ ? n.made : idOf(n.st));
            dir = next.get();
            if (!next)
                break;
            if (open_.size() == kOpenDepth)
                open_.erase(open_.begin());
            open_.push_back({todo_[k], std::move(next)});
        }
        return dir;
    }

    // The open folder that holds node i.
    int holding(uint32_t i)
    {
        const Node &n = t_.nodes_[i];
        return n.parent == kNone ? above(t_.roots_[n.root]) : folder(n.parent);
    }

private:
    struct Level {
        uint32_t node;
        Fd fd;
    };
    Fd enter(int dir, const std::string &name, const Id &seen)
    {
        Fd fd(::openat(dir, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        struct stat st;
        if (!fd || ::fstat(fd.get(), &st) != 0)
            error = errno == ENOTDIR || errno == ELOOP ? kReplaced : errno;
        else if (idOf(st) != seen)
            error = kReplaced;
        else
            return fd;
        return Fd();
    }
    static bool within(const std::string &path, const std::string &dir) // directly
    {
        const size_t slash = path.rfind('/');
        return !dir.empty() && slash != std::string::npos
            && std::string_view(path).substr(0, std::max<size_t>(slash, 1)) == dir;
    }

    const Trees &t_;
    const bool target_;
    std::string topPath_;
    Fd top_;
    Id topId_;
    std::vector<Level> open_; // each in the one before it; the upper ones may be closed
    std::vector<uint32_t> todo_;
};

struct Trees::Dirs {
    const Trees &t;
    const bool targets;
    Chain fromChain{t, false}, toChain{t, true};
    int from = -1, to = -1;
    std::string name, target; // NUL-terminated for the system calls
    int error = 0;

    // Opens the folders that hold node i and sets its names.
    bool enter(uint32_t i)
    {
        name = t.nodeName(i, false);
        if ((from = fromChain.holding(i)) < 0) {
            error = fromChain.error;
            return false;
        }
        if (!targets)
            return true;
        target = t.nodeName(i, true);
        to = toChain.holding(i);
        error = toChain.error;
        return to >= 0;
    }
};

std::string Trees::nodeName(uint32_t i, bool target) const
{
    const Node &n = nodes_[i];
    if (n.parent != kNone)
        return std::string(name(n));
    return baseName(target ? roots_[n.root].to : roots_[n.root].from);
}

std::string Trees::path(uint32_t i, bool target) const
{
    std::vector<uint32_t> chain;
    for (; nodes_[i].parent != kNone; i = nodes_[i].parent)
        chain.push_back(i);
    const Root &r = roots_[nodes_[i].root];
    std::string out = target ? r.to : r.from;
    for (size_t k = chain.size(); k-- > 0;) {
        out.push_back('/');
        out += name(nodes_[chain[k]]);
    }
    return out;
}

void Trees::fail(uint32_t i, Why why, Status status)
{
    Node &n = nodes_[i];
    n.state = Node::Failed;
    w_.setItem(roots_[n.root].item, why, status);
    w_.problem(path(i, false), roots_[n.root].to.empty() ? std::string() : path(i, true), why, status);
}

void Trees::scan()
{
    w_.itemsTotal += nodes_.size();
    uint64_t bytes = 0;
    Chain sources(*this, false), targets(*this, true);
    for (uint32_t i = 0; i < nodes_.size(); ++i) {
        if (w_.stopped())
            return;
        Node n = nodes_[i];
        if (n.parent == kNone) {
            Root &r = roots_[n.root];
            const int from = sources.above(r);
            r.fromDir = sources.aboveId();
            if (from < 0 || ::fstatat(from, nodeName(i, false).c_str(), &nodes_[i].st, AT_SYMLINK_NOFOLLOW) != 0) {
                fail(i, from < 0 ? sources.error : errno);
                continue;
            }
            if (!r.to.empty()) {
                if (targets.above(r) < 0) {
                    fail(i, targets.error);
                    continue;
                }
                r.toDir = targets.aboveId();
            }
            n.type = nodes_[i].type = IFTODT(nodes_[i].st.st_mode);
            if (n.type == DT_REG)
                bytes += uint64_t(nodes_[i].st.st_size);
        }
        if (n.type != DT_DIR)
            continue;
        const std::string dir = path(i, false);
        const int above = sources.holding(i);
        if (above < 0) {
            fail(i, sources.error);
            continue;
        }
        Fd fd(::openat(above, nodeName(i, false).c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        struct statx own;
        if (!fd || ::statx(fd.get(), "", AT_EMPTY_PATH, STATX_MODE | STATX_INO, &own) != 0) {
            fail(i, errno);
            continue;
        }
        nodes_[i].st.st_dev = makedev(own.stx_dev_major, own.stx_dev_minor);
        nodes_[i].st.st_ino = own.stx_ino;
#ifdef STATX_ATTR_MOUNT_ROOT
        // Never delete through a mount point into another volume.
        if (roots_[n.root].to.empty() && (own.stx_attributes & STATX_ATTR_MOUNT_ROOT)) {
            fail(i, Why::IsRoot);
            continue;
        }
#endif
        DIR *stream = ::fdopendir(fd.get());
        if (!stream) {
            fail(i, errno);
            continue;
        }
        fd.release();
        const size_t before = nodes_.size();
        for (;;) {
            errno = 0;
            const dirent *e = ::readdir(stream);
            if (!e) {
                if (errno)
                    fail(i, errno);
                break;
            }
            const std::string_view entry(e->d_name);
            if (entry == "." || entry == "..")
                continue;
            Node c;
            c.parent = i;
            c.root = n.root;
            c.nameOff = uint32_t(names_.size());
            c.nameLen = uint16_t(entry.size());
            c.type = e->d_type;
            if (names_.size() + entry.size() > UINT32_MAX - 1 || nodes_.size() >= kNone - 1) {
                fail(i, Why::Unsupported);
                break;
            }
            // Deleting needs only the type, which the folder usually tells.
            if (!roots_[n.root].to.empty() || c.type == DT_UNKNOWN) {
                if (::fstatat(::dirfd(stream), e->d_name, &c.st, AT_SYMLINK_NOFOLLOW) != 0) {
                    if (errno == ENOENT)
                        continue;
                    names_ += entry;
                    nodes_.push_back(c);
                    fail(uint32_t(nodes_.size() - 1), errno);
                    continue;
                }
                c.type = IFTODT(c.st.st_mode);
                if (c.type == DT_REG)
                    bytes += uint64_t(c.st.st_size);
            }
            c.hash = Digest::child(n.hash, entry);
            names_ += entry;
            nodes_.push_back(c);
        }
        ::closedir(stream);
        w_.itemsTotal += nodes_.size() - before;
        w_.tick(dir);
    }
    w_.bytesTotal += bytes;
}

void Trees::eachInParallel(const std::vector<uint32_t> &files,
                           const std::function<void(uint32_t, Dirs &)> &fn)
{
    // Measured with 10,000 files of 4 KB: 4 threads take half the time of one. Few or
    // large files gain nothing, and a mechanical disk would lose.
    const unsigned threads = files.size() < 64 ? 1 : std::clamp(std::thread::hardware_concurrency(), 1u, 4u);
    std::atomic<size_t> next{0};
    const bool targets = !roots_.empty() && !roots_.front().to.empty();
    const auto run = [&] {
        Dirs dirs{.t = *this, .targets = targets, .name = {}, .target = {}};
        for (size_t at; (at = next.fetch_add(8)) < files.size();) {
            for (size_t k = at; k < std::min(at + 8, files.size()); ++k)
                fn(files[k], dirs);
        }
    };
    std::vector<std::thread> helpers;
    for (unsigned i = 1; i < threads; ++i)
        helpers.emplace_back(run);
    run();
    for (std::thread &t : helpers)
        t.join();
}

void copyXattrs(int in, int out)
{
    char list[4096];
    const ssize_t size = ::flistxattr(in, list, sizeof(list));
    std::vector<char> value;
    for (ssize_t at = 0; at < size; at += ssize_t(std::strlen(list + at)) + 1) {
        const char *key = list + at;
        if (std::strncmp(key, "security.", 9) == 0)
            continue;
        const ssize_t n = ::fgetxattr(in, key, nullptr, 0);
        if (n < 0)
            continue;
        value.resize(size_t(n) + 1);
        const ssize_t got = ::fgetxattr(in, key, value.data(), value.size());
        if (got >= 0)
            (void)::fsetxattr(out, key, value.data(), size_t(got), 0);
    }
}

// Best effort: a file system that cannot keep an owner or a mode still gets the data.
void copyMetadata(int in, int out, const struct stat &st)
{
    mode_t mode = st.st_mode & 07777;
    const bool root = ::geteuid() == 0;
    const bool owned = ::fchown(out, root ? st.st_uid : uid_t(-1), st.st_gid) == 0
        && (root || st.st_uid == ::geteuid());
    if (!owned)
        mode &= ~mode_t(S_ISUID | S_ISGID); // never lend someone else's rights to this user
    copyXattrs(in, out);
    (void)::fchmod(out, mode);
    const timespec times[2] = {st.st_atim, st.st_mtim};
    (void)::futimens(out, times);
}

bool Trees::makeFolder(uint32_t i, Chain &targets)
{
    Node &n = nodes_[i];
    const int dir = targets.holding(i);
    const std::string name = nodeName(i, true);
    struct stat st;
    // Private until finishFolders() applies the real mode.
    if (dir < 0 || ::mkdirat(dir, name.c_str(), 0700) != 0
        || ::fstatat(dir, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
        fail(i, dir < 0 ? targets.error : errno);
        return false;
    }
    if (!S_ISDIR(st.st_mode)) {
        fail(i, kReplaced);
        return false;
    }
    n.made = idOf(st);
    n.state = Node::Done;
    w_.addDone(1);
    return true;
}

std::string Trees::tempName()
{
    char text[48];
    std::snprintf(text, sizeof(text), ".qtx-%08x-%u.part", tempId_, tempCounter_.fetch_add(1));
    return text;
}

int Trees::copyRange(int in, int out, off_t offset, off_t end, bool toEof)
{
    thread_local std::unique_ptr<char[]> buffer;
    while (toEof || offset < end) {
        if (w_.stopped())
            return ECANCELED;
        const size_t want = toEof ? kStep : size_t(std::min<off_t>(kStep, end - offset));
        ssize_t n;
        if (!noRange_) {
            loff_t a = offset, b = offset;
            n = ::copy_file_range(in, &a, out, &b, want, 0);
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                if (errno == ENOSPC || errno == EDQUOT || errno == EFBIG || errno == EIO)
                    return errno;
                noRange_ = true; // not across these file systems
                continue;
            }
        } else {
            if (!buffer)
                buffer.reset(new char[kBuffer]);
            n = ::pread(in, buffer.get(), std::min(want, kBuffer), offset);
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0)
                return errno;
            for (ssize_t done = 0; done < n;) {
                const ssize_t m = ::pwrite(out, buffer.get() + done, size_t(n - done), offset + done);
                if (m < 0 && errno != EINTR)
                    return errno;
                done += std::max<ssize_t>(m, 0);
            }
        }
        if (n == 0)
            return 0;
        offset += n;
        w_.bytesDone += uint64_t(n);
        w_.tick({});
    }
    return 0;
}

int Trees::copyData(int in, int out, const struct stat &st)
{
    if (st.st_size <= off_t(kBuffer)) { // also files like /proc's, which claim to be empty
        thread_local std::unique_ptr<char[]> buffer(new char[kBuffer]);
        for (off_t at = 0;;) {
            const ssize_t n = ::read(in, buffer.get(), kBuffer);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                return n < 0 ? errno : 0;
            for (ssize_t done = 0; done < n;) {
                const ssize_t m = ::write(out, buffer.get() + done, size_t(n - done));
                if (m < 0 && errno != EINTR)
                    return errno;
                done += std::max<ssize_t>(m, 0);
            }
            at += n;
            w_.bytesDone += uint64_t(n);
            if (at >= st.st_size && n < ssize_t(kBuffer))
                return 0;
            if (w_.stopped())
                return ECANCELED;
        }
    }
    if (!noClone_) {
        if (::ioctl(out, FICLONE, in) == 0) {
            w_.bytesDone += uint64_t(st.st_size);
            return 0;
        }
        noClone_ = true;
    }
    if (off_t(st.st_blocks) * 512 >= st.st_size)
        return copyRange(in, out, 0, st.st_size, true);
    // Sparse: copy only the data, or a 100 GB image with 1 GB in it would fill the disk.
    if (::ftruncate(out, st.st_size) != 0)
        return errno;
    for (off_t at = 0; at < st.st_size;) {
        const off_t data = ::lseek(in, at, SEEK_DATA);
        if (data < 0 && errno == ENXIO) {
            w_.bytesDone += uint64_t(st.st_size - at);
            return 0;
        }
        const off_t hole = data < 0 ? -1 : ::lseek(in, data, SEEK_HOLE);
        if (hole < 0)
            return copyRange(in, out, at, st.st_size, true);
        w_.bytesDone += uint64_t(data - at);
        if (const int error = copyRange(in, out, data, std::min(hole, st.st_size), false))
            return error;
        at = hole;
    }
    return 0;
}

// Gives the finished file its name. Without `replace`, an existing one is an error.
int Trees::commit(int dir, int fd, const char *temp, const char *target, bool replace)
{
    std::string linked;
    if (!*temp) { // an unnamed file: a link gives it a name, and never replaces one
        char self[40];
        std::snprintf(self, sizeof(self), "/proc/self/fd/%d", fd);
        if (!replace)
            return ::linkat(AT_FDCWD, self, dir, target, AT_SYMLINK_FOLLOW) == 0 ? 0 : errno;
        linked = tempName();
        if (::linkat(AT_FDCWD, self, dir, linked.c_str(), AT_SYMLINK_FOLLOW) != 0)
            return errno;
        temp = linked.c_str();
    }
    // The old file is gone for good after this, so the new one must be on disk first.
    int error = replace && fd >= 0 && ::fdatasync(fd) != 0 ? errno : 0;
    if (!error && replace)
        error = ::renameat(dir, temp, dir, target) == 0 ? 0 : errno;
    else if (!error && ::renameat2(dir, temp, dir, target, RENAME_NOREPLACE) != 0) {
        error = errno;
        if (error == EINVAL || error == ENOSYS) {
            struct stat st;
            error = ::fstatat(dir, target, &st, AT_SYMLINK_NOFOLLOW) == 0 ? EEXIST
                : ::renameat(dir, temp, dir, target) == 0                 ? 0
                                                                          : errno;
        }
    }
    if (error)
        ::unlinkat(dir, temp, 0);
    return error;
}

int Trees::copyFile(Node &n, int from, const char *name, int to, const char *target, bool replace)
{
    const Fd in(::openat(from, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    struct stat st;
    if (!in || ::fstat(in.get(), &st) != 0)
        return errno;
    if (!S_ISREG(st.st_mode))
        return kReplaced;
    n.st = st;

    std::string temp;
    Fd out;
    if (!noTmpfile_) {
        out = Fd(::openat(to, ".", O_TMPFILE | O_RDWR | O_CLOEXEC, 0600));
        if (!out) {
            if (errno == ENOSPC || errno == EDQUOT || errno == EACCES || errno == EROFS)
                return errno;
            noTmpfile_ = true;
        }
    }
    if (!out) {
        temp = tempName();
        out = Fd(::openat(to, temp.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600));
        if (!out)
            return errno;
    }
    int error = copyData(in.get(), out.get(), st);
    if (!error) {
        struct stat now, copy;
        if (::fstat(in.get(), &now) != 0 || ::fstat(out.get(), &copy) != 0)
            error = errno;
        else if (copy.st_size < st.st_size && sameFile(st, now))
            error = EIO; // the source ended early without having changed
    }
    if (!error) {
        copyMetadata(in.get(), out.get(), st);
        error = commit(to, out.get(), temp.c_str(), target, replace);
        if (error == ENOENT && temp.empty()) { // no /proc to link through
            noTmpfile_ = true;
            return copyFile(n, from, name, to, target, replace);
        }
        temp.clear();
    }
    if (!temp.empty())
        ::unlinkat(to, temp.c_str(), 0);
    // Some network file systems report a full disk only here.
    if (::close(out.release()) != 0 && !error && errno != EINTR) {
        error = errno;
        if (!replace)
            ::unlinkat(to, target, 0);
    }
    return error;
}

void Trees::copyNode(uint32_t i, Dirs &dirs)
{
    Node &n = nodes_[i];
    if (n.state != Node::Waiting || w_.stopped())
        return;
    if (n.parent != kNone && nodes_[n.parent].state != Node::Done)
        return; // reported once, for the folder
    if (!dirs.enter(i))
        return fail(i, dirs.error);
    w_.tick(dirs.name);
    const bool replace = n.parent == kNone && roots_[n.root].replace;
    const char *name = dirs.name.c_str(), *target = dirs.target.c_str();
    const int from = dirs.from, to = dirs.to;
    int error = 0;
    if (n.type == DT_REG) {
        error = copyFile(n, from, name, to, target, replace);
    } else if (n.type == DT_LNK || n.type == DT_FIFO) {
        const std::string temp = replace ? tempName() : std::string(target);
        if (n.type == DT_LNK) {
            std::string link(size_t(std::max<off_t>(n.st.st_size, 0)) + 4096, '\0');
            const ssize_t size = ::readlinkat(from, name, link.data(), link.size());
            link.resize(size_t(std::max<ssize_t>(size, 0)));
            if (size < 0 || ::symlinkat(link.c_str(), to, temp.c_str()) != 0)
                error = errno;
        } else if (::mkfifoat(to, temp.c_str(), n.st.st_mode & 0777) != 0) {
            error = errno;
        }
        if (!error) {
            if (::geteuid() == 0
                && ::fchownat(to, temp.c_str(), n.st.st_uid, n.st.st_gid, AT_SYMLINK_NOFOLLOW) != 0) {
                // Best effort, as in copyMetadata().
            }
            const timespec times[2] = {n.st.st_atim, n.st.st_mtim};
            (void)::utimensat(to, temp.c_str(), times, AT_SYMLINK_NOFOLLOW);
            if (replace)
                error = commit(to, -1, temp.c_str(), target, true);
        }
    } else {
        return fail(i, Why::Unsupported); // sockets and devices
    }
    if (error == ECANCELED)
        return; // stays Waiting
    if (error)
        return fail(i, error);
    n.state = Node::Done;
    w_.addDone(1);
}

void Trees::copy()
{
    std::vector<uint32_t> files;
    Chain targets(*this, true);
    for (uint32_t i = 0; i < nodes_.size(); ++i) {
        Node &n = nodes_[i];
        if (n.state == Node::Failed)
            continue;
        if (n.type != DT_DIR)
            files.push_back(i);
        else if (w_.stopped())
            break;
        else if (n.parent == kNone || nodes_[n.parent].state == Node::Done)
            makeFolder(i, targets);
    }
    eachInParallel(files, [this](uint32_t i, Dirs &dirs) { copyNode(i, dirs); });

    const bool full = w_.outOfSpace();
    for (uint32_t i = 0; i < nodes_.size(); ++i) {
        const Node &n = nodes_[i];
        if (n.state == Node::Done)
            continue;
        Root &r = roots_[n.root];
        r.troubled = true;
        if (n.state == Node::Waiting && n.type != DT_DIR && full)
            fail(i, Why::NoSpace, osStatus(ENOSPC)); // not reached: say so for each
        else if (n.state == Node::Waiting && !full)
            w_.setItem(r.item, Why::Cancelled);
    }
}

void Trees::finishFolders()
{
    Chain sources(*this, false), targets(*this, true);
    for (size_t i = nodes_.size(); i-- > 0;) { // children first: they change the parent's mtime
        const Node &n = nodes_[i];
        if (n.type != DT_DIR || n.state != Node::Done)
            continue;
        if (const int out = targets.folder(uint32_t(i)); out >= 0)
            copyMetadata(sources.folder(uint32_t(i)), out, n.st);
    }
}

bool Trees::flush()
{
    std::vector<dev_t> seen;
    Chain targets(*this, true);
    for (size_t i = 0; i < roots_.size(); ++i) {
        if (nodes_[i].state != Node::Done)
            continue;
        const dev_t dev = roots_[i].toDir.dev;
        if (std::find(seen.begin(), seen.end(), dev) != seen.end())
            continue;
        seen.push_back(dev);
        const int dir = targets.above(roots_[i]);
        if (dir < 0) {
            w_.problem(roots_[i].from, roots_[i].to, targets.error == kReplaced ? Why::Changed : Why::Io);
            return false;
        }
        if (::syncfs(dir) != 0) {
            const Status status = lastOsStatus();
            w_.problem(roots_[i].from, roots_[i].to, whyOf(status), status);
            return false;
        }
    }
    return true;
}

// After a move: only what was copied and has not changed since. Otherwise: everything.
void Trees::removeSources(bool onlyCopied)
{
    std::vector<uint32_t> files;
    for (uint32_t i = 0; i < nodes_.size(); ++i) {
        if (nodes_[i].type != DT_DIR && (onlyCopied ? nodes_[i].state == Node::Done : nodes_[i].state == Node::Waiting))
            files.push_back(i);
    }
    eachInParallel(files, [this, onlyCopied](uint32_t i, Dirs &dirs) {
        if (!onlyCopied && w_.stopped())
            return;
        if (!dirs.enter(i))
            return fail(i, dirs.error);
        if (onlyCopied) {
            struct stat now;
            if (::fstatat(dirs.from, dirs.name.c_str(), &now, AT_SYMLINK_NOFOLLOW) != 0)
                return fail(i, errno);
            if (!sameFile(now, nodes_[i].st))
                return fail(i, Why::Changed);
        }
        if (::unlinkat(dirs.from, dirs.name.c_str(), 0) != 0)
            return fail(i, errno);
        if (!onlyCopied) {
            nodes_[i].state = Node::Done;
            w_.addDone(1);
            w_.tick(dirs.name);
        }
    });
    std::vector<bool> keep(nodes_.size(), false); // holds something that stays
    Chain sources(*this, false);
    for (size_t i = nodes_.size(); i-- > 0;) {
        const Node &n = nodes_[i];
        const bool wanted = n.type == DT_DIR && (onlyCopied ? n.state == Node::Done : n.state == Node::Waiting);
        bool gone = wanted && !keep[i];
        if (gone) {
            const int dir = sources.holding(uint32_t(i));
            const std::string name = nodeName(uint32_t(i), false);
            struct stat now;
            int error = dir < 0                                                         ? sources.error
                : ::fstatat(dir, name.c_str(), &now, AT_SYMLINK_NOFOLLOW) != 0          ? errno
                : !S_ISDIR(now.st_mode) || idOf(now) != idOf(n.st)                      ? kReplaced
                : ::unlinkat(dir, name.c_str(), AT_REMOVEDIR) != 0                      ? errno
                                                                                        : 0;
            if (error) {
                gone = false;
                if (error == ENOTEMPTY) // something new appeared in it
                    fail(uint32_t(i), Why::Changed, osStatus(ENOTEMPTY));
                else
                    fail(uint32_t(i), error);
            } else if (!onlyCopied) {
                nodes_[i].state = Node::Done;
                w_.addDone(1);
            }
        } else if (n.type != DT_DIR) {
            gone = n.state == Node::Done;
        }
        if (!gone && n.parent != kNone)
            keep[n.parent] = true;
    }
    if (!onlyCopied) {
        for (size_t i = 0; i < roots_.size(); ++i) {
            if (nodes_[i].state != Node::Done)
                w_.setItem(roots_[i].item, Why::Cancelled); // unless it has a failure already
        }
    }
}

std::vector<bool> Trees::removedAny() const
{
    std::vector<bool> out(roots_.size(), false);
    for (const Node &n : nodes_) {
        if (n.state == Node::Done)
            out[n.root] = true;
    }
    return out;
}

std::vector<uint64_t> Trees::digests() const
{
    std::vector<uint64_t> sums(roots_.size(), 0);
    for (const Node &n : nodes_) {
        if (n.state == Node::Done)
            sums[n.root] += Digest::entry(n.hash, n.type == DT_DIR, n.type == DT_LNK,
                                          uint64_t(n.st.st_size), n.st.st_mtim.tv_sec);
    }
    return sums;
}

} // namespace

void copyTrees(Work &w, std::vector<Action> &actions, bool move)
{
    // A file-size limit must be an error, not the default action of SIGXFSZ, which ends the
    // process. The helper threads inherit the mask.
    sigset_t blocked, before;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGXFSZ);
    pthread_sigmask(SIG_BLOCK, &blocked, &before);

    Trees trees(w);
    for (Action &a : actions)
        trees.add(std::move(a.from), std::move(a.to), a.replace, a.item);
    trees.scan();
    trees.copy();
    trees.finishFolders();
    const std::vector<uint64_t> digests = trees.digests(); // before a removal changes states
    std::vector<bool> made;
    for (size_t i = 0; i < trees.roots().size(); ++i)
        made.push_back(trees.rootNode(i).state == Node::Done);

    std::vector<bool> moved(made.size(), false);
    if (move && !w.cutShort && !w.outOfSpace() && trees.flush()) {
        trees.removeSources(true);
        moved = trees.removedAny();
    } else if (move) {
        w.result.originalsKept = true;
    }
    for (size_t i = 0; i < trees.roots().size(); ++i) {
        const Root &r = trees.roots()[i];
        if (!made[i])
            continue;
        if (r.replace) {
            ++w.result.replaced;
            continue;
        }
        Step s{.kind = moved[i] ? StepKind::Moved : StepKind::Created, .from = r.from, .to = r.to};
        s.digest = digests[i];
        if (moved[i]) {
            const Info info = lookup(r.to);
            s.dev = info.dev;
            s.ino = info.ino;
        }
        w.steps.push_back(std::move(s));
    }
    const timespec now{};
    while (sigtimedwait(&blocked, nullptr, &now) > 0) {} // else unblocking would deliver it
    pthread_sigmask(SIG_SETMASK, &before, nullptr);
}

void removeTrees(Work &w, const std::vector<std::string> &paths)
{
    Trees trees(w);
    for (size_t i = 0, item = 0; i < paths.size(); ++i, ++item) {
        while (w.result.items[item].from != paths[i])
            ++item;
        trees.add(paths[i], {}, false, item);
    }
    trees.scan();
    trees.removeSources(false);
}

} // namespace qtx::ops

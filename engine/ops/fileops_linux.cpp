#include "core/os.h"
#include "ops/linux_p.h"

#include <cstring>

#include <dirent.h>
#include <linux/fs.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

namespace qtx {

Why checkName(std::string_view name)
{
    if (name.empty() || name == "." || name == ".." || name.find('/') != std::string_view::npos
        || name.find('\0') != std::string_view::npos)
        return Why::InvalidName;
    return name.size() > 255 ? Why::NameTooLong : Why::None;
}

namespace ops {

Why whyOf(Status status)
{
    if (status.err == Err::Cancelled)
        return Why::Cancelled;
    switch (status.os) {
    case 0: return status ? Why::None : Why::Io;
    case ENOENT: return Why::NotFound;
    case EACCES: case EPERM: return Why::AccessDenied;
    case EBUSY: case ETXTBSY: return Why::InUse;
    case ENOSPC: case EDQUOT: return Why::NoSpace;
    case EFBIG: return Why::TooLarge;
    case ENAMETOOLONG: return Why::NameTooLong;
    case EILSEQ: return Why::InvalidName;
    case EROFS: return Why::ReadOnly;
    case EEXIST: case ENOTEMPTY: return Why::Exists;
    case EISDIR: case ENOTDIR: return Why::TypeMismatch;
    case EOPNOTSUPP: case ENOSYS: return Why::Unsupported;
    default: return osStatus(status.os).err == Err::Offline ? Why::Offline : Why::Io;
    }
}

Loc::Loc(const std::string &path) : name(path.c_str())
{
    constexpr size_t kChunk = 4000; // below PATH_MAX
    size_t at = 0;
    while (path.size() - at > kChunk) {
        const size_t slash = path.rfind('/', at + kChunk);
        if (slash == std::string::npos || slash < at || slash == 0)
            break; // a single name this long: the system call reports it
        const std::string part = path.substr(at, slash - at);
        Fd next(::openat(dir, part.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC));
        if (!next)
            break;
        hold_ = std::move(next);
        dir = hold_.get();
        at = slash + 1;
        name = path.c_str() + at;
    }
}

namespace {

Info lookupAt(const std::string &path, int flags)
{
    Info info;
    const Loc at(path);
    struct statx st;
    if (::statx(at.dir, at.name, flags | AT_NO_AUTOMOUNT,
                STATX_TYPE | STATX_MODE | STATX_SIZE | STATX_MTIME | STATX_INO, &st) != 0) {
        info.status = lastOsStatus();
        return info;
    }
    info.exists = true;
    info.isDir = S_ISDIR(st.stx_mode);
    info.isLink = S_ISLNK(st.stx_mode);
    info.size = st.stx_size;
    info.mtimeMs = st.stx_mtime.tv_sec * 1000 + st.stx_mtime.tv_nsec / 1000000;
    info.dev = (uint64_t(st.stx_dev_major) << 32) | st.stx_dev_minor;
    info.ino = st.stx_ino;
#ifdef STATX_ATTR_MOUNT_ROOT
    info.isMount = st.stx_attributes & st.stx_attributes_mask & STATX_ATTR_MOUNT_ROOT;
#endif
    return info;
}

} // namespace

Info lookup(const std::string &path) { return lookupAt(path, AT_SYMLINK_NOFOLLOW); }
Info lookupTarget(const std::string &path) { return lookupAt(path, 0); }

Status listNames(const std::string &dir, std::vector<std::string> &names)
{
    const Loc at(dir);
    Fd fd(::openat(at.dir, at.name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    DIR *stream = fd ? ::fdopendir(fd.get()) : nullptr;
    if (!stream)
        return lastOsStatus();
    fd.release();
    errno = 0;
    while (const dirent *e = ::readdir(stream)) {
        if (std::strcmp(e->d_name, ".") != 0 && std::strcmp(e->d_name, "..") != 0)
            names.emplace_back(e->d_name);
    }
    const Status status = lastOsStatus();
    ::closedir(stream);
    return status;
}

Status listInfos(const std::string &dir, std::vector<std::pair<std::string, Info>> &out)
{
    std::vector<std::string> names;
    const Status status = listNames(dir, names);
    for (std::string &name : names) {
        const Info info = lookup(joinPath(dir, name));
        out.emplace_back(std::move(name), info);
    }
    return status;
}

bool isRoot(const std::string &path, const Info &info)
{
    return path == "/" || (info.isDir && info.isMount);
}

bool isWithin(const std::string &dir, const Info &folder, const std::string &)
{
    const Loc at(dir);
    Fd here(::openat(at.dir, at.name, O_PATH | O_DIRECTORY | O_CLOEXEC));
    struct stat st;
    uint64_t lastDev = 0, lastIno = 0;
    while (here && ::fstat(here.get(), &st) == 0) {
        const uint64_t dev = (uint64_t(major(st.st_dev)) << 32) | minor(st.st_dev);
        if (dev == folder.dev && st.st_ino == folder.ino)
            return true;
        if (dev == lastDev && st.st_ino == lastIno)
            return false; // the root is its own parent
        lastDev = dev;
        lastIno = st.st_ino;
        here = Fd(::openat(here.get(), "..", O_PATH | O_DIRECTORY | O_CLOEXEC));
    }
    return false; // undecidable; harmless, because a copy never follows what it creates
}

int renameOver(const std::string &from, const std::string &to)
{
    const Loc a(from), b(to);
    return ::renameat(a.dir, a.name, b.dir, b.name) == 0 ? 0 : errno;
}

int renameNew(const std::string &from, const std::string &to)
{
    const Loc a(from), b(to);
    if (::renameat2(a.dir, a.name, b.dir, b.name, RENAME_NOREPLACE) == 0)
        return 0;
    if (errno != EINVAL && errno != ENOSYS)
        return errno;
    // A file system without RENAME_NOREPLACE, or a folder going into itself.
    if (lookup(to).exists)
        return EEXIST;
    return renameOver(from, to);
}

namespace {

// Recycle and undo both end here. Returns false if the item stayed where it was.
bool trashOne(Work &w, Trash &trash, const std::string &from, const Info &info, size_t item)
{
    std::string to;
    Status status;
    const Why why = trash.put(from, info, to, status);
    if (why != Why::None) {
        w.setItem(item, why, status);
        w.problem(from, {}, why, status);
        return false;
    }
    w.result.items[item].to = to;
    w.steps.push_back({.kind = StepKind::Trashed, .from = from, .to = to, .dev = info.dev, .ino = info.ino});
    w.addDone(1);
    return true;
}

size_t addItem(Work &w, const std::string &from, const std::string &to)
{
    w.result.items.push_back({from, to, {}, Why::None});
    return w.result.items.size() - 1;
}

void fail(Work &w, size_t item, Why why, Status status = {})
{
    const OpItem i = w.result.items[item];
    w.setItem(item, why, status);
    w.problem(i.from, i.to, why, status);
}

} // namespace

void transfer(Work &w, Plan plan, bool move, void *)
{
    std::vector<Action> copies;
    if (!move) {
        copies = std::move(plan.actions);
    } else {
        w.itemsTotal += plan.actions.size();
        for (Action &a : plan.actions) {
            if (w.stopped()) {
                w.setItem(a.item, w.outOfSpace() ? Why::NoSpace : Why::Cancelled);
                continue;
            }
            int error = 0;
            if (!a.replace) {
                error = renameNew(a.from, a.to);
            } else if (a.info.sameAs(lookup(a.to))) {
                // Two names of one file: rename() would do nothing, and the data is at `to` already.
                const Loc at(a.from);
                error = ::unlinkat(at.dir, at.name, 0) == 0 ? 0 : errno;
            } else {
                error = renameOver(a.from, a.to);
            }
            if (error == EXDEV) {
                --w.itemsTotal; // counted again with its contents
                copies.push_back(std::move(a));
                continue;
            }
            if (error) {
                const Status status = osStatus(uint32_t(error));
                const Why why = error == EINVAL ? Why::IntoItself : whyOf(status);
                w.setItem(a.item, why, status);
                w.problem(a.from, a.to, why, status);
                continue;
            }
            w.addDone(1);
            w.tick(a.from);
            if (a.replace)
                ++w.result.replaced;
            else
                w.steps.push_back({.kind = StepKind::Moved, .from = a.from, .to = a.to,
                                   .dev = a.info.dev, .ino = a.info.ino});
        }
    }
    if (!copies.empty())
        copyTrees(w, copies, move);
    if (!move)
        return;
    for (size_t i = plan.merged.size(); i-- > 0;) { // emptied by the merge; children first
        const Plan::Dir &dir = plan.merged[i];
        const std::string above = parentPath(dir.from), name = baseName(dir.from);
        const Loc at(above);
        const Fd in(::openat(at.dir, at.name, O_PATH | O_DIRECTORY | O_CLOEXEC));
        struct stat st;
        // Only the folder that was merged: a link may have taken the place of one above it.
        if (in && ::fstatat(in.get(), name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0
            && ((uint64_t(major(st.st_dev)) << 32) | minor(st.st_dev)) == dir.dev && st.st_ino == dir.ino
            && ::unlinkat(in.get(), name.c_str(), AT_REMOVEDIR) == 0)
            w.steps.push_back({.kind = StepKind::RemovedDir, .from = dir.from, .to = {}, .mode = st.st_mode & 07777u});
    }
}

void recycle(Work &w, const OpRequest &request)
{
    Trash trash;
    w.itemsTotal = request.sources.size();
    w.steps.reserve(request.sources.size());
    for (const std::string &from : request.sources) {
        const size_t item = addItem(w, from, {});
        if (w.stopped()) {
            w.setItem(item, Why::Cancelled);
            continue;
        }
        const Info info = lookup(from);
        const std::string name = baseName(from);
        if (!info.exists)
            fail(w, item, whyOf(info.status), info.status);
        else if (isRoot(from, info))
            fail(w, item, Why::IsRoot);
        else if (name == "." || name == "..")
            fail(w, item, Why::InvalidName);
        else
            trashOne(w, trash, from, info, item);
        w.tick(from);
    }
}

void deleteForever(Work &w, const OpRequest &request)
{
    std::vector<std::string> paths;
    for (const std::string &from : request.sources) {
        const size_t item = addItem(w, from, {});
        const Info info = lookup(from);
        const std::string name = baseName(from);
        if (!info.exists)
            fail(w, item, whyOf(info.status), info.status);
        else if (isRoot(from, info))
            fail(w, item, Why::IsRoot);
        else if (name == "." || name == "..")
            fail(w, item, Why::InvalidName);
        else
            paths.push_back(from);
    }
    removeTrees(w, paths);
}

void rename(Work &w, const OpRequest &request)
{
    if (request.sources.empty())
        return;
    const std::string &from = request.sources.front();
    const std::string to = joinPath(parentPath(from), request.newName);
    const size_t item = addItem(w, from, to);
    const Info info = lookup(from);
    if (const Why why = checkName(request.newName); why != Why::None)
        return fail(w, item, why);
    if (!info.exists)
        return fail(w, item, whyOf(info.status), info.status);
    if (isRoot(from, info))
        return fail(w, item, Why::IsRoot);
    if (from == to)
        return;
    int error = renameNew(from, to);
    if (error == EEXIST && baseName(from) != request.newName && info.sameAs(lookup(to))) {
        // The same item under another case on a case-insensitive volume, or a second hard
        // link. Going through a third name tells them apart: then `to` is still there.
        const std::string temp = uniquePath(joinPath(parentPath(from), ".qtx-rename"), true, nullptr);
        error = renameNew(from, temp);
        if (!error && (error = renameNew(temp, to)))
            renameNew(temp, from);
    }
    if (error) {
        const Status status = osStatus(uint32_t(error));
        return fail(w, item, whyOf(status), status);
    }
    w.addDone(1);
    w.steps.push_back({.kind = StepKind::Moved, .from = from, .to = to, .dev = info.dev, .ino = info.ino});
}

void newFolder(Work &w, const OpRequest &request)
{
    const std::string wanted = joinPath(normalizePath(request.destDir), request.newName);
    const size_t item = addItem(w, {}, wanted);
    if (const Why why = checkName(request.newName); why != Why::None)
        return fail(w, item, why);
    std::string path = wanted;
    for (;;) {
        const Loc at(path);
        if (::mkdirat(at.dir, at.name, 0777) == 0)
            break;
        if (errno != EEXIST) {
            const Status status = lastOsStatus();
            return fail(w, item, whyOf(status), status);
        }
        path = uniquePath(wanted, true, nullptr);
    }
    w.result.items[item].to = path;
    w.addDone(1);
    w.steps.push_back({.kind = StepKind::Created, .from = {}, .to = path, .digest = emptyDirDigest()});
}

namespace {

// Why `step.to` is no longer what the operation left there, or None.
Why identity(const Step &step, Info &info, Status &status)
{
    info = lookup(step.to);
    status = info.status;
    if (!info.exists)
        return whyOf(info.status);
    return info.dev == step.dev && info.ino == step.ino ? Why::None : Why::Changed;
}

void revertMoves(Work &w, std::vector<Step> run, std::vector<Step> &left)
{
    OpRequest back;
    back.kind = OpKind::Move;
    std::vector<Step> tried;
    for (Step &s : run) {
        Info info;
        Status status;
        if (const Why why = identity(s, info, status); why != Why::None) {
            fail(w, addItem(w, s.to, s.from), why, status);
            continue;
        }
        back.sources.push_back(s.to);
        back.targets.push_back(s.from);
        tried.push_back(std::move(s));
    }
    const size_t first = w.result.items.size();
    transfer(w, planTransfer(back, w, nullptr), true, nullptr);
    for (size_t i = tried.size(); i-- > 0;) {
        if (w.result.items[first + i].why == Why::Cancelled)
            left.push_back(std::move(tried[i])); // back in the original order
    }
}

void revertOne(Work &w, Trash &trash, const Step &s)
{
    Info info;
    Status status;
    switch (s.kind) {
    case StepKind::Created: {
        const size_t item = addItem(w, s.to, {});
        if (const Why why = unchanged(s); why != Why::None)
            return fail(w, item, why);
        info = lookup(s.to);
        if (s.digest != emptyDirDigest()) {
            if (!trash.available(s.to, info.dev) && originalRemains(s)) {
                removeTrees(w, {s.to}); // counts for itself
                if (!lookup(s.to).exists)
                    w.steps.push_back({.kind = StepKind::Uncopied, .from = s.from, .to = s.to});
            } else {
                trashOne(w, trash, s.to, info, item);
            }
            return;
        }
        struct stat st {};
        const Loc at(s.to);
        ::fstatat(at.dir, at.name, &st, AT_SYMLINK_NOFOLLOW);
        if (::unlinkat(at.dir, at.name, AT_REMOVEDIR) != 0) {
            status = lastOsStatus();
            return fail(w, item, errno == ENOTEMPTY ? Why::Changed : whyOf(status), status);
        }
        w.steps.push_back({.kind = StepKind::RemovedDir, .from = s.to, .to = {}, .mode = st.st_mode & 07777u});
        break;
    }
    case StepKind::Trashed: {
        const size_t item = addItem(w, s.to, s.from);
        Why why = identity(s, info, status);
        if (why == Why::None)
            why = Trash::restore(s.to, s.from, status);
        if (why != Why::None)
            return fail(w, item, why, status);
        w.steps.push_back({.kind = StepKind::Restored, .from = s.to, .to = s.from, .dev = s.dev, .ino = s.ino});
        break;
    }
    case StepKind::Restored: {
        const size_t item = addItem(w, s.to, {});
        if (const Why why = identity(s, info, status); why != Why::None)
            return fail(w, item, why, status);
        trashOne(w, trash, s.to, info, item);
        return;
    }
    case StepKind::RemovedDir: {
        const size_t item = addItem(w, {}, s.from);
        const Loc at(s.from);
        if (::mkdirat(at.dir, at.name, 0700) != 0) {
            status = lastOsStatus();
            if (errno == EEXIST && lookup(s.from).isDir)
                return; // someone made it again: as good
            return fail(w, item, whyOf(status), status);
        }
        if (::fchmodat(at.dir, at.name, s.mode, 0) != 0) {} // it exists, which is what matters
        w.steps.push_back({.kind = StepKind::Created, .from = {}, .to = s.from, .digest = emptyDirDigest()});
        break;
    }
    case StepKind::Uncopied: {
        OpRequest again;
        again.sources = {s.from};
        again.targets = {s.to};
        transfer(w, planTransfer(again, w, nullptr), false, nullptr);
        return;
    }
    case StepKind::Moved:
        break;
    }
    w.addDone(1);
}

} // namespace

void revert(Work &w, std::vector<Step> &steps, void *)
{
    Trash trash;
    w.itemsTotal = steps.size();
    while (!steps.empty() && !w.stopped()) {
        if (steps.back().kind != StepKind::Moved || steps.back().op == OpKind::Rename) {
            const Step step = std::move(steps.back());
            steps.pop_back();
            if (step.kind == StepKind::Moved)
                revertRename(w, step);
            else
                revertOne(w, trash, step);
            w.tick(step.to);
            continue;
        }
        std::vector<Step> run;
        for (; !steps.empty() && steps.back().kind == StepKind::Moved; steps.pop_back())
            run.push_back(std::move(steps.back()));
        w.itemsTotal -= std::min<uint64_t>(w.itemsTotal, run.size()); // transfer counts them itself
        revertMoves(w, std::move(run), steps);
    }
}

} // namespace ops
} // namespace qtx

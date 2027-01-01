#include "core/os.h"
#include "core/utf.h"
#include "ops/fastcopy_win.h"
#include "ops/ops_p.h"
#include "ops/shellop_win.h"

#include <windows.h>

namespace qtx {

Why checkName(std::string_view name)
{
    if (name.empty() || name == "." || name == ".." || name.back() == ' ' || name.back() == '.')
        return Why::InvalidName;
    for (const char c : name) {
        if (static_cast<unsigned char>(c) < 32 || std::string_view("\\/:*?\"<>|").find(c) != std::string_view::npos)
            return Why::InvalidName;
    }
    std::string stem = foldCase(name.substr(0, name.find('.')));
    while (!stem.empty() && stem.back() == ' ')
        stem.pop_back();
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul"
        || (stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) && stem[3] >= '1' && stem[3] <= '9'))
        return Why::InvalidName;
    return toUtf16(name).size() > 255 ? Why::NameTooLong : Why::None;
}

namespace ops {

Why whyOf(Status status)
{
    if (status.err == Err::Cancelled)
        return Why::Cancelled;
    switch (status.os) {
    case ERROR_SUCCESS: return status ? Why::None : Why::Io;
    case ERROR_ACCESS_DENIED: case ERROR_PRIVILEGE_NOT_HELD: return Why::AccessDenied;
    case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION: case ERROR_BUSY: return Why::InUse;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: case ERROR_DISK_QUOTA_EXCEEDED: return Why::NoSpace;
    case ERROR_FILE_TOO_LARGE: return Why::TooLarge;
    case ERROR_FILENAME_EXCED_RANGE: case ERROR_BUFFER_OVERFLOW: return Why::NameTooLong;
    case ERROR_INVALID_NAME: return Why::InvalidName;
    case ERROR_WRITE_PROTECT: return Why::ReadOnly;
    case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: case ERROR_DIR_NOT_EMPTY: return Why::Exists;
    case ERROR_DIRECTORY: return Why::TypeMismatch;
    default: break;
    }
    switch (osStatus(status.os).err) {
    case Err::NotFound: return Why::NotFound;
    case Err::AccessDenied: return Why::AccessDenied;
    case Err::Offline: return Why::Offline;
    case Err::Unsupported: return Why::Unsupported;
    default: return Why::Io;
    }
}

namespace {

class Handle {
public:
    explicit Handle(HANDLE h) : h_(h) {}
    ~Handle()
    {
        if (h_ != INVALID_HANDLE_VALUE)
            CloseHandle(h_);
    }
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
    HANDLE get() const { return h_; }
    explicit operator bool() const { return h_ != INVALID_HANDLE_VALUE; }

private:
    HANDLE h_;
};

int64_t unixMs(FILETIME t)
{
    return ((int64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 10000 - 11644473600000;
}

// The rule of core: links and junctions are links, cloud placeholders are plain files.
void setKind(Info &info, DWORD attributes, DWORD tag)
{
    info.isLink = (attributes & FILE_ATTRIBUTE_REPARSE_POINT)
        && (tag == IO_REPARSE_TAG_SYMLINK || tag == IO_REPARSE_TAG_MOUNT_POINT);
    info.isDir = (attributes & FILE_ATTRIBUTE_DIRECTORY) && !info.isLink;
}

Info fromFind(const WIN32_FIND_DATAW &d)
{
    Info info;
    info.exists = true;
    info.size = (uint64_t(d.nFileSizeHigh) << 32) | d.nFileSizeLow;
    info.mtimeMs = unixMs(d.ftLastWriteTime);
    setKind(info, d.dwFileAttributes, d.dwReserved0);
    return info;
}

Info lookupWith(const std::string &path, DWORD flags)
{
    Info info;
    const Handle h(CreateFileW(widePath(path).c_str(), FILE_READ_ATTRIBUTES,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS | flags, nullptr));
    BY_HANDLE_FILE_INFORMATION f;
    if (!h || !GetFileInformationByHandle(h.get(), &f)) {
        info.status = lastOsStatus();
        // A file without even this right can still be listed, and so it does exist.
        WIN32_FIND_DATAW d;
        const HANDLE find = info.status.err == Err::NotFound ? INVALID_HANDLE_VALUE
                                                             : FindFirstFileW(widePath(path).c_str(), &d);
        if (find == INVALID_HANDLE_VALUE)
            return info;
        FindClose(find);
        return fromFind(d);
    }
    info.exists = true;
    info.size = (uint64_t(f.nFileSizeHigh) << 32) | f.nFileSizeLow;
    info.mtimeMs = unixMs(f.ftLastWriteTime);
    info.dev = f.dwVolumeSerialNumber;
    info.ino = (uint64_t(f.nFileIndexHigh) << 32) | f.nFileIndexLow;
    FILE_ATTRIBUTE_TAG_INFO tag{};
    if (f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
        GetFileInformationByHandleEx(h.get(), FileAttributeTagInfo, &tag, sizeof(tag));
    setKind(info, f.dwFileAttributes, tag.ReparseTag);
    return info;
}

std::string finalPath(const std::string &path)
{
    const Handle h(CreateFileW(widePath(path).c_str(), FILE_READ_ATTRIBUTES,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    std::wstring text(32768, L'\0');
    const DWORD n = h ? GetFinalPathNameByHandleW(h.get(), text.data(), DWORD(text.size()), 0) : 0;
    if (!n || n >= text.size())
        return normalizePath(path);
    return normalizePath(toWtf8({reinterpret_cast<const char16_t *>(text.data()), n}));
}

} // namespace

Info lookup(const std::string &path) { return lookupWith(path, FILE_FLAG_OPEN_REPARSE_POINT); }
Info lookupTarget(const std::string &path) { return lookupWith(path, 0); }

Status listInfos(const std::string &dir, std::vector<std::pair<std::string, Info>> &out)
{
    WIN32_FIND_DATAW d;
    const HANDLE find = FindFirstFileExW(widePath(joinPath(dir, "*")).c_str(), FindExInfoBasic, &d,
                                         FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (find == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? Status{} : lastOsStatus(); // an empty root
    do {
        const std::string name = toWtf8(reinterpret_cast<const char16_t *>(d.cFileName));
        if (name != "." && name != "..")
            out.emplace_back(name, fromFind(d));
    } while (FindNextFileW(find, &d));
    const DWORD error = GetLastError();
    FindClose(find);
    return error == ERROR_NO_MORE_FILES ? Status{} : osStatus(error);
}

Status listNames(const std::string &dir, std::vector<std::string> &names)
{
    std::vector<std::pair<std::string, Info>> infos;
    const Status status = listInfos(dir, infos);
    for (auto &[name, info] : infos)
        names.push_back(std::move(name));
    return status;
}

bool isRoot(const std::string &path, const Info &info)
{
    if (parentPath(path).empty())
        return true;
    if (!info.isDir && !info.isLink)
        return false;
    wchar_t mount[MAX_PATH + 1]; // a volume mounted in a folder is a junction
    return info.isLink && GetVolumeNameForVolumeMountPointW((widePath(path) + L"\\").c_str(), mount, MAX_PATH + 1);
}

bool isWithin(const std::string &dir, const Info &folder, const std::string &folderPath)
{
    const std::string inside = pathKey(finalPath(dir)), outer = pathKey(finalPath(folderPath));
    if (inside == outer || inside.starts_with(outer + "\\"))
        return true;
    for (std::string up = finalPath(dir); !up.empty(); up = parentPath(up)) {
        if (lookupTarget(up).sameAs(folder))
            return true;
    }
    return false;
}

namespace {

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

void countTree(Work &w, const std::string &path, const Info &info)
{
    ++w.itemsTotal;
    if (!info.isDir)
        w.bytesTotal += info.isLink ? 0 : info.size;
    if (!info.isDir || w.token.cancelled())
        return;
    std::vector<std::pair<std::string, Info>> children;
    (void)listInfos(path, children);
    for (const auto &[name, child] : children)
        countTree(w, joinPath(path, name), child);
    w.tick(path);
}

void report(Work &w, const ShellItem &s, size_t item)
{
    if (s.why == Why::None)
        return;
    w.setItem(item, s.why, s.status);
    if (s.why != Why::Cancelled)
        w.problem(s.from, s.to, s.why, s.status);
}

bool removeEmptyDir(const std::string &path) { return RemoveDirectoryW(widePath(path).c_str()); }

// Drives without a Recycle Bin, where the shell would delete for good.
bool hasBin(const std::string &path)
{
    wchar_t volume[MAX_PATH + 1];
    return GetVolumePathNameW(widePath(path).c_str(), volume, MAX_PATH + 1) && GetDriveTypeW(volume) == DRIVE_FIXED;
}

void copyNew(Work &w, std::vector<ShellItem> &items, void *owner)
{
    std::vector<ShellItem> rest;
    std::vector<Origin> origin;
    copyFast(w, items, rest, origin);
    if (!w.stopped())
        runShell(w, Verb::Copy, rest, owner);
    for (size_t i = 0; i < rest.size(); ++i) {
        ShellItem &whole = items[origin[i].item];
        if (!origin[i].inside) {
            whole = std::move(rest[i]);
        } else if (!rest[i].done && rest[i].why == Why::Cancelled) {
            whole.done = false;
            whole.why = Why::Cancelled;
        } else if (!rest[i].done)
            w.problem(rest[i].from, rest[i].to, rest[i].why, rest[i].status);
    }
}

} // namespace

void transfer(Work &w, Plan plan, bool move, void *owner)
{
    std::unordered_map<std::string, VolumeInfo> volumes; // by folder
    const auto serial = [&](const std::string &path) {
        const std::string dir = parentPath(path);
        const auto [at, fresh] = volumes.try_emplace(dir);
        if (fresh)
            at->second = volumeInfo(dir);
        return at->second.serial;
    };
    for (const Action &a : plan.actions) {
        if (move && serial(a.from) == serial(a.to))
            ++w.itemsTotal; // a rename, whatever is inside
        else
            countTree(w, a.from, a.info);
    }
    // Two batches, because the shell takes one rule for collisions: new names must never
    // overwrite, chosen replacements must.
    for (const bool replace : {false, true}) {
        std::vector<ShellItem> items;
        std::vector<const Action *> actions;
        for (const Action &a : plan.actions) {
            if (a.replace != replace)
                continue;
            items.push_back({.from = a.from, .to = a.to, .replace = replace, .done = false,
                             .why = Why::Cancelled, .status = {}, .created = {}});
            actions.push_back(&a);
        }
        if (w.stopped()) {
            for (const Action *a : actions)
                w.setItem(a->item, Why::Cancelled);
            continue;
        }
        if (move || replace)
            runShell(w, move ? Verb::Move : Verb::Copy, items, owner);
        else
            copyNew(w, items, owner);
        for (size_t i = 0; i < items.size(); ++i) {
            const ShellItem &s = items[i];
            report(w, s, actions[i]->item);
            if (!s.done && (replace || !actions[i]->info.isDir))
                continue; // a folder may have been done in part
            const std::string to = s.created.empty() ? s.to : s.created;
            const Info made = lookup(to);
            if (!made.exists)
                continue;
            if (replace) {
                ++w.result.replaced;
                continue;
            }
            Step step{.kind = move ? StepKind::Moved : StepKind::Created, .from = s.from, .to = to,
                      .dev = made.dev, .ino = made.ino};
            bool complete = true;
            if (!move)
                step.digest = digestTree(to, complete);
            if (complete)
                w.steps.push_back(std::move(step));
        }
    }
    if (!move)
        return;
    for (size_t i = plan.merged.size(); i-- > 0;) { // emptied by the merge; children first
        if (removeEmptyDir(plan.merged[i].from))
            w.steps.push_back({.kind = StepKind::RemovedDir, .from = plan.merged[i].from, .to = {}});
    }
}

namespace {

// An item in the bin is C:\$Recycle.Bin\<user>\$Rxxxxxx.txt, beside a small $Ixxxxxx.txt
// that says where it came from. Empty for any other path.
std::string binRecord(const std::string &path)
{
    const std::string name = baseName(path);
    return name.starts_with("$R") && foldCase(path).find("\\$recycle.bin\\") != std::string::npos
        ? joinPath(parentPath(path), "$I" + name.substr(2))
        : std::string();
}

void binned(Work &w, const ShellItem &s, size_t item)
{
    if (!s.done || binRecord(s.created).empty())
        return;
    w.result.items[item].to = s.created;
    if (const Info there = lookup(s.created); there.exists)
        w.steps.push_back({.kind = StepKind::Trashed, .from = s.from, .to = s.created, .dev = there.dev, .ino = there.ino});
}

Why identity(const Step &s, Status &status)
{
    const Info info = lookup(s.to);
    status = info.status;
    return !info.exists ? whyOf(info.status) : s.ino && (info.ino != s.ino || info.dev != s.dev) ? Why::Changed : Why::None;
}

void restore(Work &w, const Step &s)
{
    const size_t item = addItem(w, s.to, s.from);
    Status status;
    if (const Why why = identity(s, status); why != Why::None)
        return fail(w, item, why, status);
    // Without MOVEFILE_REPLACE_EXISTING, so whatever took the old place stays.
    if (!MoveFileExW(widePath(s.to).c_str(), widePath(s.from).c_str(), 0)) {
        status = lastOsStatus();
        return fail(w, item, whyOf(status), status);
    }
    if (const std::string record = binRecord(s.to); !record.empty())
        removeFile(record);
    w.addDone(1);
    w.steps.push_back({.kind = StepKind::Restored, .from = s.to, .to = s.from, .dev = s.dev, .ino = s.ino});
}

void removeAll(Work &w, const OpRequest &request, bool forever)
{
    std::vector<ShellItem> items;
    std::vector<size_t> index;
    std::unordered_map<std::string, bool> bins; // by folder: asking takes longer than the rest
    const auto binFor = [&](const std::string &from, const Info &info) {
        if (info.isDir || info.isLink) // may be where a volume is mounted
            return hasBin(from);
        const auto [at, fresh] = bins.try_emplace(parentPath(from));
        if (fresh)
            at->second = hasBin(from);
        return at->second;
    };
    for (const std::string &from : request.sources) {
        const size_t item = addItem(w, from, {});
        const Info info = lookup(from);
        const std::string name = baseName(from);
        if (isRoot(from, info))
            fail(w, item, Why::IsRoot);
        else if (!info.exists)
            fail(w, item, whyOf(info.status), info.status);
        else if (name == "." || name == "..")
            fail(w, item, Why::InvalidName);
        else if (!forever && !binFor(from, info))
            fail(w, item, Why::NoTrash);
        else {
            if (forever)
                countTree(w, from, info);
            else
                ++w.itemsTotal;
            items.push_back({.from = from, .to = {}, .status = {}, .created = {}});
            index.push_back(item);
        }
    }
    w.bytesTotal = 0;
    if (!w.stopped())
        runShell(w, forever ? Verb::Delete : Verb::Recycle, items, request.ownerWindow);
    for (size_t i = 0; i < items.size(); ++i) {
        if (!forever)
            binned(w, items[i], index[i]);
        report(w, items[i], index[i]);
    }
}

} // namespace

void recycle(Work &w, const OpRequest &request) { removeAll(w, request, false); }
void deleteForever(Work &w, const OpRequest &request) { removeAll(w, request, true); }

void rename(Work &w, const OpRequest &request)
{
    if (request.sources.empty())
        return;
    const std::string &from = request.sources.front();
    const std::string to = joinPath(parentPath(from), request.newName);
    const size_t item = addItem(w, from, to);
    const Info info = lookup(from);
    if (isRoot(from, info))
        return fail(w, item, Why::IsRoot);
    if (const Why why = checkName(request.newName); why != Why::None)
        return fail(w, item, why);
    if (!info.exists)
        return fail(w, item, whyOf(info.status), info.status);
    if (from == to)
        return;
    const Info other = lookup(to);
    if (other.exists && !(info.sameAs(other) && sameFileName(baseName(from), request.newName)))
        return fail(w, item, Why::Exists);
    std::vector<ShellItem> items{{.from = from, .to = to, .status = {}, .created = {}}};
    runShell(w, Verb::Rename, items, request.ownerWindow);
    report(w, items[0], item);
    if (items[0].done) {
        const Info made = lookup(to);
        w.steps.push_back({.kind = StepKind::Moved, .from = from, .to = to, .dev = made.dev, .ino = made.ino});
    }
}

void newFolder(Work &w, const OpRequest &request)
{
    const std::string wanted = joinPath(normalizePath(request.destDir), request.newName);
    const size_t item = addItem(w, {}, wanted);
    if (const Why why = checkName(request.newName); why != Why::None)
        return fail(w, item, why);
    std::string path = lookup(wanted).exists ? uniquePath(wanted, true, nullptr) : wanted;
    while (!CreateDirectoryW(widePath(path).c_str(), nullptr)) {
        const DWORD error = GetLastError();
        if (error == ERROR_ALREADY_EXISTS) {
            path = uniquePath(wanted, true, nullptr);
            continue;
        }
        if (error != ERROR_ACCESS_DENIED)
            return fail(w, item, whyOf(osStatus(error)), osStatus(error));
        std::vector<ShellItem> items{{.from = {}, .to = path, .status = {}, .created = {}}};
        runShell(w, Verb::NewFolder, items, request.ownerWindow); // may ask for elevation
        if (!items[0].done)
            return fail(w, item, items[0].why, items[0].status);
        if (!items[0].created.empty())
            path = items[0].created;
        break;
    }
    w.result.items[item].to = path;
    w.addDone(1);
    w.steps.push_back({.kind = StepKind::Created, .from = {}, .to = path, .digest = emptyDirDigest()});
}

namespace {

// Moves things back, or copies again what an undo threw away.
void transferRun(Work &w, std::vector<Step> run, bool move, std::vector<Step> &left, void *owner)
{
    OpRequest request;
    request.kind = move ? OpKind::Move : OpKind::Copy;
    std::vector<Step> tried;
    for (Step &s : run) {
        if (move) {
            const Info info = lookup(s.to);
            const Why why = !info.exists                                   ? whyOf(info.status)
                : s.ino && (info.ino != s.ino || info.dev != s.dev) ? Why::Changed
                                                                           : Why::None;
            if (why != Why::None) {
                fail(w, addItem(w, s.to, s.from), why, info.status);
                continue;
            }
        }
        request.sources.push_back(move ? s.to : s.from);
        request.targets.push_back(move ? s.from : s.to);
        tried.push_back(std::move(s));
    }
    const size_t first = w.result.items.size();
    transfer(w, planTransfer(request, w, nullptr), move, owner);
    for (size_t i = tried.size(); i-- > 0;) {
        if (w.result.items[first + i].why == Why::Cancelled)
            left.push_back(std::move(tried[i]));
    }
}

void uncopyRun(Work &w, std::vector<Step> run, std::vector<Step> &left, void *owner)
{
    std::vector<ShellItem> bin, gone;
    std::vector<std::pair<size_t, Step>> binSteps, goneSteps;
    for (Step &s : run) {
        const size_t item = addItem(w, s.to, {});
        if (const Why why = unchanged(s); why != Why::None) {
            fail(w, item, why);
            continue;
        }
        if (s.digest == emptyDirDigest()) {
            if (!removeEmptyDir(s.to)) {
                fail(w, item, whyOf(lastOsStatus()), lastOsStatus());
                continue;
            }
            w.addDone(1);
            w.steps.push_back({.kind = StepKind::RemovedDir, .from = s.to, .to = {}});
        } else if (hasBin(s.to)) {
            bin.push_back({.from = s.to, .to = {}, .status = {}, .created = {}});
            binSteps.emplace_back(item, std::move(s));
        } else if (originalRemains(s)) {
            gone.push_back({.from = s.to, .to = {}, .status = {}, .created = {}});
            goneSteps.emplace_back(item, std::move(s));
        } else {
            fail(w, item, Why::NoTrash);
        }
    }
    const auto finish = [&](Verb verb, std::vector<ShellItem> &items, std::vector<std::pair<size_t, Step>> &steps) {
        if (!w.stopped())
            runShell(w, verb, items, owner);
        for (size_t i = items.size(); i-- > 0;) {
            auto &[item, step] = steps[i];
            report(w, items[i], item);
            if (items[i].why == Why::Cancelled)
                left.push_back(std::move(step));
            else if (items[i].done && !step.from.empty())
                w.steps.push_back({.kind = StepKind::Uncopied, .from = step.from, .to = step.to});
        }
    };
    finish(Verb::Recycle, bin, binSteps);
    finish(Verb::Delete, gone, goneSteps);
}

} // namespace

void revert(Work &w, std::vector<Step> &steps, void *owner)
{
    while (!steps.empty() && !w.stopped()) {
        const StepKind kind = steps.back().kind;
        if (kind == StepKind::Moved && steps.back().op == OpKind::Rename) {
            const Step step = std::move(steps.back());
            steps.pop_back();
            revertRename(w, step);
            continue;
        }
        std::vector<Step> run;
        for (; !steps.empty() && steps.back().kind == kind; steps.pop_back())
            run.push_back(std::move(steps.back()));
        switch (kind) {
        case StepKind::Moved:
        case StepKind::Uncopied:
            transferRun(w, std::move(run), kind == StepKind::Moved, steps, owner);
            break;
        case StepKind::Created:
            w.itemsTotal += run.size();
            uncopyRun(w, std::move(run), steps, owner);
            break;
        case StepKind::RemovedDir:
            for (const Step &s : run) {
                const size_t item = addItem(w, {}, s.from);
                if (CreateDirectoryW(widePath(s.from).c_str(), nullptr))
                    w.steps.push_back({.kind = StepKind::Created, .from = {}, .to = s.from, .digest = emptyDirDigest()});
                else if (!lookup(s.from).isDir)
                    fail(w, item, whyOf(lastOsStatus()), lastOsStatus());
            }
            break;
        case StepKind::Trashed:
            w.itemsTotal += run.size();
            for (size_t i = 0; i < run.size(); ++i) {
                if (w.stopped()) { // the rest stays on the stack
                    steps.insert(steps.end(), run.rbegin(), run.rend() - ptrdiff_t(i));
                    return;
                }
                restore(w, run[i]);
            }
            break;
        case StepKind::Restored: {
            std::vector<ShellItem> items;
            std::vector<size_t> index;
            std::vector<Step> tried;
            w.itemsTotal += run.size();
            for (Step &s : run) {
                const size_t item = addItem(w, s.to, {});
                Status status;
                if (const Why why = identity(s, status); why != Why::None) {
                    fail(w, item, why, status);
                    continue;
                }
                items.push_back({.from = s.to, .to = {}, .status = {}, .created = {}});
                index.push_back(item);
                tried.push_back(std::move(s));
            }
            runShell(w, Verb::Recycle, items, owner);
            for (size_t i = items.size(); i-- > 0;) {
                binned(w, items[i], index[i]);
                report(w, items[i], index[i]);
                if (items[i].why == Why::Cancelled)
                    steps.push_back(std::move(tried[i]));
            }
            break;
        }
        }
    }
}

} // namespace ops
} // namespace qtx

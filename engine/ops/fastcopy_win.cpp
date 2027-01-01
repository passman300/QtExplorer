#include "ops/fastcopy_win.h"

#include "core/os.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <utility>

namespace qtx::ops {
namespace {

// Larger files are copied one after the other: a single one keeps the disk busy.
constexpr uint64_t kLarge = 4 << 20;

struct File {
    std::string from, to;
    uint64_t size;
    size_t item;
    bool inside; // in a folder that is copied
};

bool needsShell(DWORD error)
{
    switch (error) {
    case ERROR_ACCESS_DENIED: case ERROR_PRIVILEGE_NOT_HELD: case ERROR_ELEVATION_REQUIRED:
    case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS: case ERROR_ENCRYPTION_FAILED:
        return true;
    default:
        return false;
    }
}

struct Progress {
    Work &w;
    const std::string &path;
    uint64_t told = 0;
};

DWORD CALLBACK onProgress(LARGE_INTEGER, LARGE_INTEGER done, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE, LPVOID data)
{
    auto &p = *static_cast<Progress *>(data);
    const uint64_t now = uint64_t(done.QuadPart);
    if (now > p.told)
        p.w.addDone(0, now - std::exchange(p.told, now));
    p.w.tick(p.path);
    return p.w.stopped() ? PROGRESS_CANCEL : PROGRESS_CONTINUE;
}

class Copier {
public:
    Copier(Work &w, std::vector<ShellItem> &items, std::vector<ShellItem> &rest, std::vector<Origin> &origin)
        : w_(w), items_(items), rest_(rest), origin_(origin), cut_(items.size()) {}

    void run()
    {
        for (size_t i = 0; i < items_.size() && !w_.stopped(); ++i) {
            const Info info = lookup(items_[i].from);
            if (!info.exists)
                finish(i, lastError(info.status));
            else
                add(items_[i].from, items_[i].to, info, i, false);
            while (!folders_.empty())
                folder();
        }
        const auto large = std::stable_partition(files_.begin(), files_.end(), [](const File &f) { return f.size < kLarge; });
        const size_t small = size_t(large - files_.begin());
        const unsigned threads = small < 16 ? 1 : std::clamp(std::thread::hardware_concurrency(), 2u, 8u);
        std::atomic<size_t> next{0};
        const auto work = [&] {
            for (size_t i; (i = next++) < small;)
                copy(files_[i]);
        };
        std::vector<std::thread> helpers;
        for (unsigned i = 1; i < threads; ++i)
            helpers.emplace_back(work);
        work();
        for (std::thread &t : helpers)
            t.join();
        for (size_t i = small; i < files_.size(); ++i)
            copy(files_[i]);
        for (size_t i = 0; i < items_.size(); ++i) {
            if (cut_[i]) {
                items_[i].done = false;
                items_[i].why = Why::Cancelled;
            }
        }
    }

private:
    struct Folder {
        std::string from, to;
        size_t item;
        bool inside;
    };

    static DWORD lastError(Status s) { return s.os ? s.os : DWORD(ERROR_FILE_NOT_FOUND); }

    void add(std::string from, std::string to, const Info &info, size_t item, bool inside)
    {
        if (info.isLink)
            leave(from, to, item, inside);
        else if (info.isDir)
            folders_.push_back({std::move(from), std::move(to), item, inside});
        else
            files_.push_back({std::move(from), std::move(to), info.size, item, inside});
    }

    void folder()
    {
        const Folder f = std::move(folders_.back());
        folders_.pop_back();
        if (w_.stopped()) {
            cut_[f.item] = true;
            return;
        }
        // Read before it is made: the shell gets a folder that we cannot read as a whole.
        std::vector<std::pair<std::string, Info>> children;
        DWORD error = listInfos(f.from, children).os;
        if (!error && !CreateDirectoryExW(widePath(f.from).c_str(), widePath(f.to).c_str(), nullptr))
            error = GetLastError();
        // Making one fails in more ways than copying a file: placeholders, encryption.
        if (error && whyOf(osStatus(error)) != Why::NoSpace)
            return leave(f.from, f.to, f.item, f.inside);
        settle(f.from, f.to, f.item, f.inside, error);
        if (error)
            return;
        for (auto &[name, info] : children)
            add(joinPath(f.from, name), joinPath(f.to, name), info, f.item, true);
    }

    void copy(const File &f) // any thread
    {
        if (w_.stopped()) {
            cut_[f.item] = true;
            return;
        }
        Progress progress{w_, f.from};
        BOOL cancel = FALSE;
        if (CopyFileExW(widePath(f.from).c_str(), widePath(f.to).c_str(), onProgress, &progress, &cancel, COPY_FILE_FAIL_IF_EXISTS)) {
            w_.addDone(0, f.size > progress.told ? f.size - progress.told : 0);
            return settle(f.from, f.to, f.item, f.inside, ERROR_SUCCESS);
        }
        const DWORD error = GetLastError();
        w_.bytesDone -= progress.told;
        if (error == ERROR_REQUEST_ABORTED)
            cut_[f.item] = true;
        else if (needsShell(error))
            leave(f.from, f.to, f.item, f.inside);
        else
            settle(f.from, f.to, f.item, f.inside, error);
    }

    void settle(const std::string &from, const std::string &to, size_t item, bool inside, DWORD error)
    {
        if (!inside)
            finish(item, error);
        else if (error)
            w_.problem(from, to, whyOf(osStatus(error)), osStatus(error));
        if (!error)
            w_.addDone(1);
        w_.tick(from);
    }

    // Each item has one thread that knows its result.
    void finish(size_t i, DWORD error)
    {
        ShellItem &item = items_[i];
        item.done = !error;
        item.status = error ? osStatus(error) : Status{};
        item.why = error ? whyOf(item.status) : Why::None;
        item.created = item.to;
    }

    void leave(const std::string &from, const std::string &to, size_t item, bool inside)
    {
        const std::lock_guard lock(mutex_);
        rest_.push_back({.from = from, .to = to, .status = {}, .created = {}});
        origin_.push_back({item, inside});
    }

    Work &w_;
    std::vector<ShellItem> &items_, &rest_;
    std::vector<Origin> &origin_;
    std::vector<std::atomic<bool>> cut_; // a part is missing because of a cancel
    std::vector<Folder> folders_;
    std::vector<File> files_;
    std::mutex mutex_; // rest_, origin_
};

} // namespace

void copyFast(Work &w, std::vector<ShellItem> &items, std::vector<ShellItem> &rest, std::vector<Origin> &origin)
{
    Copier(w, items, rest, origin).run();
}

} // namespace qtx::ops

#include "listing/dirwatcher.h"

#include "core/os.h"

#include <system_error>
#include <thread>

#include <windows.h>

namespace qtx {

struct DirWatcher::Impl {
    std::function<void()> changed;
    HANDLE dir = INVALID_HANDLE_VALUE, stop = nullptr;
    OVERLAPPED io{};
    Status status;
    std::thread thread;
    alignas(DWORD) char buffer[16 * 1024];

    bool arm()
    {
        constexpr DWORD kFilter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME
            | FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;
        ResetEvent(io.hEvent);
        return ReadDirectoryChangesW(dir, buffer, sizeof buffer, FALSE, kFilter, nullptr, &io, nullptr);
    }

    void run()
    {
        const HANDLE handles[2] = {stop, io.hEvent};
        for (bool alive = true; alive;) {
            if (WaitForMultipleObjects(2, handles, FALSE, INFINITE) != WAIT_OBJECT_0 + 1)
                break;
            // What changed does not matter, and an overflow (zero bytes) is a change
            // too: the folder is listed again either way.
            DWORD bytes = 0;
            alive = GetOverlappedResult(dir, &io, &bytes, FALSE) && arm();
            const ULONGLONG deadline = GetTickCount64() + 100;
            for (ULONGLONG now; (now = GetTickCount64()) < deadline;) {
                const DWORD count = alive ? 2 : 1;
                const DWORD w =
                    WaitForMultipleObjects(count, handles, FALSE, static_cast<DWORD>(deadline - now));
                if (w == WAIT_OBJECT_0)
                    return cancel(alive);
                if (w != WAIT_OBJECT_0 + 1)
                    break;
                alive = GetOverlappedResult(dir, &io, &bytes, FALSE) && arm();
            }
            changed();
            if (!alive)
                return;
        }
        cancel(true);
    }

    // The kernel writes into `buffer` until the request has really ended.
    void cancel(bool pending)
    {
        DWORD bytes = 0;
        if (pending && CancelIoEx(dir, &io))
            GetOverlappedResult(dir, &io, &bytes, TRUE);
    }

    ~Impl()
    {
        if (dir != INVALID_HANDLE_VALUE)
            CloseHandle(dir);
        if (stop)
            CloseHandle(stop);
        if (io.hEvent)
            CloseHandle(io.hEvent);
    }
};

DirWatcher::DirWatcher(std::string path, std::function<void()> changed) : d_(std::make_unique<Impl>())
{
    d_->changed = std::move(changed);
    d_->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    d_->io.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    d_->dir = CreateFileW(widePath(path).c_str(), FILE_LIST_DIRECTORY,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                          FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (!d_->stop || !d_->io.hEvent || d_->dir == INVALID_HANDLE_VALUE || !d_->arm()) {
        d_->status = lastOsStatus();
        return;
    }
    try {
        d_->thread = std::thread([d = d_.get()] { d->run(); });
    } catch (const std::system_error &) {
        d_->cancel(true);
        d_->status = {Err::Io, ERROR_NO_SYSTEM_RESOURCES};
    }
}

DirWatcher::~DirWatcher()
{
    if (d_->thread.joinable()) {
        SetEvent(d_->stop);
        d_->thread.join();
    }
}

Status DirWatcher::status() const { return d_->status; }

} // namespace qtx

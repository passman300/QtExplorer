#include "listing/dirwatcher.h"

#include "core/os.h"

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <system_error>
#include <thread>

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <unistd.h>

namespace qtx {

struct DirWatcher::Impl {
    std::function<void()> changed;
    int notifyFd = -1, stopFd = -1;
    Status status;
    std::thread thread;

    enum class Wait { Stop, Event, Timeout };

    Wait wait(int timeoutMs) const
    {
        pollfd fds[2] = {{stopFd, POLLIN, 0}, {notifyFd, POLLIN, 0}};
        for (;;) {
            const int n = poll(fds, 2, timeoutMs);
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 || fds[0].revents)
                return Wait::Stop;
            return n == 0 ? Wait::Timeout : Wait::Event;
        }
    }

    // Returns false once the kernel has dropped the watch.
    bool drain() const
    {
        alignas(inotify_event) char buffer[16 * 1024];
        bool alive = true;
        for (ssize_t n; (n = read(notifyFd, buffer, sizeof buffer)) > 0;) {
            for (ssize_t at = 0; at < n;) {
                inotify_event event;
                std::memcpy(&event, buffer + at, sizeof event);
                if (event.mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT))
                    alive = false;
                at += static_cast<ssize_t>(sizeof event + event.len);
            }
        }
        return alive;
    }

    void run() const
    {
        using Clock = std::chrono::steady_clock;
        for (bool alive = true; alive;) {
            if (wait(-1) == Wait::Stop)
                return;
            const auto deadline = Clock::now() + std::chrono::milliseconds(100);
            for (;;) {
                alive = drain() && alive;
                const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
                if (left.count() <= 0)
                    break;
                const Wait w = wait(static_cast<int>(left.count()));
                if (w == Wait::Stop)
                    return;
                if (w == Wait::Timeout)
                    break;
            }
            changed();
        }
    }
};

DirWatcher::DirWatcher(std::string path, std::function<void()> changed) : d_(std::make_unique<Impl>())
{
    d_->changed = std::move(changed);
    d_->stopFd = eventfd(0, EFD_CLOEXEC);
    d_->notifyFd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    constexpr uint32_t kMask = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE
        | IN_MODIFY | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR;
    if (d_->stopFd < 0 || d_->notifyFd < 0
        || inotify_add_watch(d_->notifyFd, path.c_str(), kMask) < 0) {
        d_->status = lastOsStatus();
        return;
    }
    try {
        d_->thread = std::thread([d = d_.get()] { d->run(); });
    } catch (const std::system_error &) {
        d_->status = {Err::Io, EAGAIN};
    }
}

DirWatcher::~DirWatcher()
{
    if (d_->thread.joinable()) {
        eventfd_write(d_->stopFd, 1);
        d_->thread.join();
    }
    if (d_->notifyFd >= 0)
        close(d_->notifyFd);
    if (d_->stopFd >= 0)
        close(d_->stopFd);
}

Status DirWatcher::status() const { return d_->status; }

} // namespace qtx

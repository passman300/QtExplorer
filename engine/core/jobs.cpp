#include "core/jobs.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>

#include <objbase.h>
#endif

namespace qtx {

struct Jobs::Impl {
    struct Item {
        CancelToken token;
        std::function<void(const CancelToken &)> fn;
    };
    struct Worker {
        std::thread thread;
        const CancelToken *running = nullptr;
        bool exited = false;
#ifdef _WIN32
        HANDLE handle = nullptr; // native_handle() is a pthread_t with mingw
        ~Worker()
        {
            if (handle)
                CloseHandle(handle);
        }
#endif
    };
    struct LaneState {
        std::mutex mutex;
        std::condition_variable wake, exited;
        std::deque<Item> queue;
        std::vector<std::unique_ptr<Worker>> workers;
        size_t maxWorkers = 1;
        size_t idle = 0;
        bool stop = false;
#ifdef _WIN32
        // Shell workers wait on this instead of `wake`, so that they can pump messages.
        HANDLE semaphore = nullptr;
        ~LaneState()
        {
            if (semaphore)
                CloseHandle(semaphore);
        }
#endif
    };

    Poster toUi;
    LaneState lanes[3];

    LaneState &lane(Lane l) { return lanes[static_cast<size_t>(l)]; }

    static void wakeOne(LaneState &s)
    {
#ifdef _WIN32
        if (s.semaphore) {
            ReleaseSemaphore(s.semaphore, 1, nullptr);
            return;
        }
#endif
        s.wake.notify_one();
    }

    static void waitForWork(LaneState &s, std::unique_lock<std::mutex> &lock)
    {
#ifdef _WIN32
        if (s.semaphore) {
            lock.unlock();
            MsgWaitForMultipleObjectsEx(1, &s.semaphore, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            lock.lock();
            return;
        }
#endif
        s.wake.wait(lock);
    }

    static void work(const std::shared_ptr<Impl> &self, Lane which, Worker *me)
    {
#ifdef _WIN32
        const bool com = which == Lane::Shell
            && SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
#endif
        LaneState &s = self->lane(which);
        std::unique_lock lock(s.mutex);
#ifdef _WIN32
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &me->handle, 0,
                        FALSE, DUPLICATE_SAME_ACCESS);
#endif
        for (;;) {
            if (s.queue.empty()) {
                if (s.stop)
                    break;
                ++s.idle;
                waitForWork(s, lock);
                --s.idle;
                continue;
            }
            Item item = std::move(s.queue.front());
            s.queue.pop_front();
            me->running = &item.token;
            lock.unlock();
            if (!item.token.cancelled())
                item.fn(item.token);
            item.fn = nullptr;
            lock.lock();
            me->running = nullptr;
        }
#ifdef _WIN32
        if (com) {
            lock.unlock();
            CoUninitialize();
            lock.lock();
        }
#endif
        me->exited = true;
        s.exited.notify_all();
    }
};

Jobs::Jobs(Poster toUi) : d_(std::make_shared<Impl>())
{
    d_->toUi = std::move(toUi);
    d_->lane(Lane::Io).maxWorkers = 16;
    d_->lane(Lane::Cpu).maxWorkers = std::max(1u, std::thread::hardware_concurrency());
    d_->lane(Lane::Shell).maxWorkers = 3;
#ifdef _WIN32
    d_->lane(Lane::Shell).semaphore = CreateSemaphoreW(nullptr, 0, LONG_MAX, nullptr);
#endif
}

Jobs::~Jobs() { shutdown(std::chrono::seconds(2)); }

void Jobs::run(Lane which, CancelToken token, std::function<void(const CancelToken &)> fn)
{
    Impl::LaneState &s = d_->lane(which);
    std::lock_guard lock(s.mutex);
    if (s.stop)
        return;
    s.queue.push_back({std::move(token), std::move(fn)});
    if (s.queue.size() > s.idle && s.workers.size() < s.maxWorkers) {
        s.workers.push_back(std::make_unique<Impl::Worker>());
        Impl::Worker *worker = s.workers.back().get();
        try {
            worker->thread = std::thread(Impl::work, d_, which, worker);
        } catch (const std::system_error &) {
            s.workers.pop_back();
            if (s.workers.empty()) {
                s.queue.pop_back();
                throw;
            }
        }
    }
    Impl::wakeOne(s);
}

void Jobs::post(CancelToken token, Task fn)
{
    d_->toUi([token = std::move(token), fn = std::move(fn)] {
        if (!token.cancelled())
            fn();
    });
}

void Jobs::parallelFor(size_t n, size_t grain, const std::function<void(size_t, size_t)> &fn)
{
    if (n == 0)
        return;
    grain = std::max<size_t>(grain, 1);
    const size_t chunks = (n - 1) / grain + 1;
    if (chunks == 1) {
        fn(0, n);
        return;
    }

    // A helper that starts late finds no chunk left and never touches `fn`, so the
    // caller only waits for chunks that were really claimed.
    struct Shared {
        std::atomic<size_t> next{0};
        std::mutex mutex;
        std::condition_variable allDone;
        size_t done = 0;
    };
    const auto shared = std::make_shared<Shared>();
    const auto body = [shared, n, grain, chunks, f = &fn] {
        size_t mine = 0;
        for (size_t c; (c = shared->next.fetch_add(1, std::memory_order_relaxed)) < chunks; ++mine)
            (*f)(c * grain, std::min(n, (c + 1) * grain));
        if (mine) {
            std::lock_guard lock(shared->mutex);
            shared->done += mine;
            if (shared->done == chunks)
                shared->allDone.notify_all();
        }
    };
    const size_t helpers = std::min(chunks - 1, d_->lane(Lane::Cpu).maxWorkers - 1);
    try {
        for (size_t i = 0; i < helpers; ++i)
            run(Lane::Cpu, CancelToken(), [body](const CancelToken &) { body(); });
    } catch (const std::system_error &) {
        // No worker could be started: the caller does all chunks itself.
    }
    body();
    std::unique_lock lock(shared->mutex);
    shared->allDone.wait(lock, [&] { return shared->done == chunks; });
}

bool Jobs::shutdown(std::chrono::milliseconds timeout)
{
    for (Impl::LaneState &s : d_->lanes) {
        std::deque<Impl::Item> dropped;
        std::lock_guard lock(s.mutex);
        s.stop = true;
        dropped.swap(s.queue);
        for (const auto &item : dropped)
            item.token.cancel();
        for (const auto &worker : s.workers) {
            if (worker->running)
                worker->running->cancel();
        }
        s.wake.notify_all();
#ifdef _WIN32
        if (s.semaphore)
            ReleaseSemaphore(s.semaphore, static_cast<LONG>(s.workers.size()) + 1, nullptr);
#endif
    }

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    bool clean = true;
    for (Impl::LaneState &s : d_->lanes) {
        std::unique_lock lock(s.mutex);
        const auto allExited = [&] {
            return std::ranges::all_of(
                s.workers, [](const auto &w) { return w->exited || !w->thread.joinable(); });
        };
        while (!allExited() && std::chrono::steady_clock::now() < deadline) {
#ifdef _WIN32
            // Repeated, because a worker can enter a blocking call after the first one.
            for (const auto &worker : s.workers) {
                if (!worker->exited && worker->handle && worker->thread.joinable())
                    CancelSynchronousIo(worker->handle);
            }
#endif
            const auto slice = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
            s.exited.wait_until(lock, std::min(slice, deadline));
        }
        for (const auto &worker : s.workers) {
            if (!worker->thread.joinable()) { // dealt with by an earlier call
                clean = clean && worker->exited;
                continue;
            }
            if (worker->exited) {
                lock.unlock();
                worker->thread.join();
                lock.lock();
            } else {
                // The thread keeps Impl alive through its own shared_ptr.
                worker->thread.detach();
                clean = false;
            }
        }
    }
    return clean;
}

} // namespace qtx

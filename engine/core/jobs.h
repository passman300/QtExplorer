#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

namespace qtx {

class CancelToken { // copyable; copies share one flag
public:
    CancelToken() : f_(std::make_shared<std::atomic<bool>>(false)) {}
    void cancel() const { f_->store(true, std::memory_order_release); }
    bool cancelled() const { return f_->load(std::memory_order_acquire); }

private:
    std::shared_ptr<std::atomic<bool>> f_;
};

using Task = std::function<void()>;
using Poster = std::function<void(Task)>; // runs a Task on the UI thread, FIFO

enum class Lane : uint8_t {
    Io,    // elastic, because a dead share can hold a worker
    Cpu,   // one worker per core
    Shell, // COM STA workers that pump messages
};

class Jobs {
public:
    explicit Jobs(Poster toUi);
    ~Jobs(); // shutdown(2 s)
    Jobs(const Jobs &) = delete;
    Jobs &operator=(const Jobs &) = delete;

    // Skipped entirely if the token is cancelled before a worker picks it up.
    void run(Lane, CancelToken, std::function<void(const CancelToken &)>);
    // Tests the token again on the UI thread immediately before calling fn.
    void post(CancelToken, Task fn);
    // Calls fn(begin, end) on Cpu workers and the calling thread; returns when all
    // of [0, n) is done. fn must not throw. Safe to call from any lane, including Cpu.
    void parallelFor(size_t n, size_t grain, const std::function<void(size_t, size_t)> &fn);

    // Cancels queued and running work and waits for the workers. False means that
    // one is stuck in the OS: it may still touch whatever its job captured, so the
    // process must end with _Exit instead of unwinding. Idempotent.
    bool shutdown(std::chrono::milliseconds timeout);

private:
    struct Impl;
    std::shared_ptr<Impl> d_;
};

} // namespace qtx

#pragma once

#include "test_ntfs_image.h"

#include "ipc/helpersession.h"
#include "ipc/mftclient.h"
#include "ipc/protocol.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace test {

// Two connected ends in memory. Like a pipe, it takes only so much before a writer has
// to wait, and what was written before a hang-up can still be read.
class MemoryLink final : public qtx::Transport {
    struct Way {
        std::deque<std::byte> bytes;
        bool closed = false;
    };
    struct Shared {
        std::mutex mutex;
        std::condition_variable changed;
        Way ways[2];
    };

public:
    static std::pair<std::unique_ptr<MemoryLink>, std::unique_ptr<MemoryLink>> pair(size_t room = 64 * 1024)
    {
        const auto s = std::make_shared<Shared>();
        return {std::unique_ptr<MemoryLink>(new MemoryLink(s, 0, room)),
                std::unique_ptr<MemoryLink>(new MemoryLink(s, 1, room))};
    }
    ~MemoryLink() override
    {
        const std::lock_guard lock(s_->mutex);
        s_->ways[0].closed = s_->ways[1].closed = true;
        s_->changed.notify_all();
    }
    qtx::Status read(std::span<std::byte> out, size_t &got, std::chrono::milliseconds timeout) override
    {
        std::unique_lock lock(s_->mutex);
        Way &in = s_->ways[1 - side_];
        s_->changed.wait_for(lock, timeout, [&] { return in.closed || !in.bytes.empty(); });
        got = std::min(out.size(), in.bytes.size());
        std::copy_n(in.bytes.begin(), got, out.begin());
        in.bytes.erase(in.bytes.begin(), in.bytes.begin() + ptrdiff_t(got));
        s_->changed.notify_all();
        return got == 0 && in.closed ? qtx::Status{qtx::Err::HelperLost, 0} : qtx::Status{};
    }
    qtx::Status write(std::span<const std::byte> bytes, std::chrono::milliseconds timeout) override
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        std::unique_lock lock(s_->mutex);
        Way &out = s_->ways[side_];
        while (!bytes.empty()) {
            if (!s_->changed.wait_until(lock, deadline, [&] { return out.closed || out.bytes.size() < room_; })
                || out.closed)
                return {qtx::Err::HelperLost, 0};
            const size_t n = std::min(bytes.size(), room_ - out.bytes.size());
            out.bytes.insert(out.bytes.end(), bytes.begin(), bytes.begin() + ptrdiff_t(n));
            bytes = bytes.subspan(n);
            s_->changed.notify_all();
        }
        return {};
    }

private:
    MemoryLink(std::shared_ptr<Shared> s, int side, size_t room) : s_(std::move(s)), side_(side), room_(room) {}
    const std::shared_ptr<Shared> s_;
    const int side_;
    const size_t room_;
};

// Runs `helper` on a thread with the other end of a link, in place of a real process.
class FakeLauncher final : public qtx::HelperLauncher {
public:
    using Helper = std::function<void(std::unique_ptr<qtx::Transport>, uint32_t pid)>;
    static constexpr uint32_t kPid = 4321;

    explicit FakeLauncher(Helper h) : helper(std::move(h)) {}
    ~FakeLauncher() override { join(); }

    char driveLetter(const std::string &) override { return supported ? 'T' : 0; }
    Started start(const qtx::CancelToken &token) override
    {
        ++prompts;
        while (promptOpen && !token.cancelled())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (declined)
            return {nullptr, 0, {qtx::Err::ElevationDeclined, 1223}};
        auto [ours, theirs] = MemoryLink::pair();
        join();
        thread_ = std::thread([this, link = std::move(theirs)]() mutable { helper(std::move(link), kPid); });
        return {std::move(ours), kPid, {}};
    }
    void join()
    {
        if (thread_.joinable())
            thread_.join();
    }

    Helper helper;
    std::atomic<bool> supported{true}, declined{false}, promptOpen{false};
    std::atomic<int> prompts{0};

private:
    std::thread thread_;
};

// The real helper session over a synthetic volume.
inline FakeLauncher::Helper serve(const std::shared_ptr<MftImage> &image, qtx::HelperOptions options = {})
{
    options.scan.threads = 2;
    return [image, options](std::unique_ptr<qtx::Transport> link, uint32_t pid) {
        struct Borrowed final : qtx::VolumeSource {
            std::shared_ptr<MftImage> image;
            qtx::NtfsGeometry geometry() const override { return image->geometry(); }
            qtx::Status read(uint64_t o, std::span<std::byte> out) const override { return image->read(o, out); }
        };
        qtx::serveHelper(*link, pid, [&](char letter, qtx::Status &status) -> std::unique_ptr<qtx::VolumeSource> {
            if (letter != 'T') {
                status = {qtx::Err::NotFound, 2};
                return nullptr;
            }
            auto volume = std::make_unique<Borrowed>();
            volume->image = image;
            return volume;
        }, options);
    };
}

} // namespace test

#include "ipc/helpersession.h"

#include "core/os.h"
#include "ipc/protocol.h"
#include "ntfs/mftrecord.h"

#include <array>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>
#include <vector>

namespace qtx {

namespace {

using namespace std::chrono_literals;

constexpr size_t kFrameBytes = 256 * 1024;
constexpr size_t kMaxQueued = 32; // frames that wait for the UI
constexpr auto kSignOfLife = 1000ms;

// Frames from the parser threads to the one thread that talks to the UI.
class FrameQueue {
public:
    bool push(Bytes frame) // waits for room; false once closed
    {
        std::unique_lock lock(mutex_);
        room_.wait(lock, [&] { return closed_ || frames_.size() < kMaxQueued; });
        if (closed_)
            return false;
        frames_.push_back(std::move(frame));
        ready_.notify_one();
        return true;
    }
    std::optional<Bytes> pop(std::chrono::milliseconds timeout)
    {
        std::unique_lock lock(mutex_);
        ready_.wait_for(lock, timeout, [&] { return !frames_.empty() || finished_; });
        if (frames_.empty())
            return std::nullopt;
        Bytes frame = std::move(frames_.front());
        frames_.pop_front();
        room_.notify_one();
        return frame;
    }
    void finish() // nothing more will be pushed
    {
        const std::lock_guard lock(mutex_);
        finished_ = true;
        ready_.notify_all();
    }
    bool drained()
    {
        const std::lock_guard lock(mutex_);
        return finished_ && frames_.empty();
    }
    void close() // drops everything
    {
        const std::lock_guard lock(mutex_);
        closed_ = true;
        frames_.clear();
        room_.notify_all();
    }

private:
    std::mutex mutex_;
    std::condition_variable ready_, room_;
    std::deque<Bytes> frames_;
    bool finished_ = false, closed_ = false;
};

class Session {
public:
    Session(Transport &link, const VolumeOpener &open, const HelperOptions &options)
        : link_(link), open_(open), options_(options)
    {
    }

    void run(uint32_t ownPid)
    {
        if (!send(encode(HelloMsg{ownPid})))
            return;
        auto quietSince = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - quietSince < options_.idle) {
            if (!poll(std::min<std::chrono::milliseconds>(options_.idle, 200ms)))
                return;
            cancel_ = false; // for a scan that is over already
            if (!letter_)
                continue;
            const char letter = *letter_;
            letter_.reset();
            if (!scan(letter))
                return;
            quietSince = std::chrono::steady_clock::now();
        }
    }

private:
    bool send(const Bytes &frame) { return bool(link_.write(frame, options_.idle)); }

    // Reads what the UI has sent. False if it hung up or broke the rules.
    bool poll(std::chrono::milliseconds timeout)
    {
        std::array<std::byte, 256> bytes;
        size_t got = 0;
        if (!link_.read(bytes, got, timeout))
            return false;
        return got == 0
            || reader_.feed(std::span(bytes).first(got), [&](Msg type, std::span<const std::byte> payload) {
                   if (type == Msg::Cancel) {
                       cancel_ = true;
                       letter_.reset(); // not even started
                       return true;
                   }
                   ScanMsg request;
                   if (type != Msg::Scan || busy_ || letter_ || !decode(payload, request))
                       return false;
                   letter_ = request.letter;
                   return true;
               });
    }

    // False if the session is over.
    bool scan(char letter)
    {
        const int64_t started = nowMs();
        Status status;
        const std::unique_ptr<VolumeSource> volume = open_(letter, status);
        if (!volume)
            return send(encodeFailed(status ? Status{Err::Io, 0} : status));
        const NtfsGeometry g = volume->geometry();
        if (g.recordBytes == 0 || mftRecordCount(g) >= UINT32_MAX)
            return send(encodeFailed({Err::Unsupported, 0}));

        // The root's sequence number is always 5, like its record number.
        constexpr uint64_t kRootFrn = (kMftRootRecord << 48) | kMftRootRecord;
        if (!send(encode(VolumeInfoMsg{g.clusterBytes, mftRecordCount(g), kRootFrn})))
            return false;

        FrameQueue queue;
        const CancelToken token;
        std::thread scanner;
        const auto work = [&] {
            std::vector<EntriesFrame> frames(mftScanThreads(options_.scan));
            status = scanMft(*volume, options_.scan, token, [&](unsigned worker, const RawEntry &e) {
                EntriesFrame &frame = frames[worker];
                if (frame.size() + e.name.size() + 64 > kFrameBytes && !queue.push(frame.take()))
                    return;
                frame.add(e);
            });
            for (EntriesFrame &frame : frames) {
                if (!frame.empty() && !queue.push(frame.take()))
                    break;
            }
            queue.finish();
        };
        try {
            scanner = std::thread(work);
        } catch (const std::system_error &) {
            return send(encodeFailed({Err::Io, 0}));
        }

        busy_ = true;
        bool alive = true;
        auto lastSent = std::chrono::steady_clock::now();
        while (alive && !cancel_ && !queue.drained()) {
            const auto now = std::chrono::steady_clock::now();
            if (const auto frame = queue.pop(50ms)) {
                alive = send(*frame);
                lastSent = now;
            } else if (now - lastSent > kSignOfLife) {
                alive = send(EntriesFrame().take());
                lastSent = now;
            }
            alive = alive && poll(0ms);
        }
        if (!alive || cancel_) {
            token.cancel();
            queue.close();
        }
        scanner.join();
        busy_ = false;
        if (!alive)
            return false;
        if (cancel_) {
            cancel_ = false;
            status = {Err::Cancelled, 0};
        }
        return send(status ? encode(DoneMsg{g.serial, started}) : encodeFailed(status));
    }

    Transport &link_;
    const VolumeOpener &open_;
    const HelperOptions &options_;
    FrameReader reader_;
    std::optional<char> letter_;
    bool busy_ = false, cancel_ = false;
};

} // namespace

void serveHelper(Transport &link, uint32_t ownPid, const VolumeOpener &open, const HelperOptions &options)
{
    Session(link, open, options).run(ownPid);
}

} // namespace qtx

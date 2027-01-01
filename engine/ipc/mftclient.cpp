#include "ipc/mftclient.h"

#include "core/os.h"
#include "ipc/protocol.h"
#include "ntfs/mftrecord.h"

#include <optional>

namespace qtx {

namespace {

using namespace std::chrono_literals;

// Accepts Hello, VolumeInfo, Entries..., Done in this order and nothing else.
class Receiver {
public:
    Receiver(const std::string &root, uint32_t pid, char letter, Transport &link)
        : root_(root), volume_(volumeInfo(root)), pid_(pid), letter_(letter), link_(link)
    {
    }

    bool take(Msg type, std::span<const std::byte> payload)
    {
        switch (type) {
        case Msg::Hello: {
            HelloMsg hello;
            if (state_ != State::Hello || !decode(payload, hello) || hello.pid != pid_)
                return false;
            state_ = State::Volume;
            status_ = link_.write(encode(ScanMsg{letter_}), 5s);
            return bool(status_);
        }
        case Msg::VolumeInfo: {
            VolumeInfoMsg info;
            if (state_ != State::Volume || !decode(payload, info)
                || (info.rootFrn & 0xFFFFFFFFFFFF) != kMftRootRecord || info.rootFrn >> 48 == 0)
                return false;
            state_ = State::Entries;
            result.records = info.recordCount;
            builder_.emplace(root_, info.rootFrn, volume_.clusterBytes);
            return true;
        }
        case Msg::Entries:
            return state_ == State::Entries && decodeEntries(payload, [&](const RawEntry &e) {
                // NTFS allows 1024 names per file. This bounds our memory, too.
                return ++result.entries <= result.records * 1024 && builder_->add(e);
            });
        case Msg::Done: {
            DoneMsg done;
            if (state_ != State::Entries || !decode(payload, done)
                || uint32_t(done.volumeSerial) != uint32_t(volume_.serial))
                return false;
            state_ = State::Done;
            return true;
        }
        case Msg::Failed:
            if (state_ == State::Hello || !decodeFailed(payload, status_))
                status_ = {};
            return false;
        default:
            return false;
        }
    }

    bool done() const { return state_ == State::Done; }
    // Why take() returned false.
    Status failure() const { return status_ ? Status{Err::Corrupt, 0} : status_; }

    void finish(int64_t takenMs)
    {
        result.index = builder_->finish({volume_.serial, takenMs});
        if (!result.index)
            result.status = {Err::Corrupt, 0};
    }

    MftScanResult result;

private:
    enum class State : uint8_t { Hello, Volume, Entries, Done } state_ = State::Hello;
    const std::string &root_;
    const VolumeInfo volume_;
    const uint32_t pid_;
    const char letter_;
    Transport &link_;
    std::optional<VolumeIndex::Builder> builder_;
    Status status_;
};

MftScanResult failed(Status s)
{
    MftScanResult r;
    r.status = s;
    return r;
}

} // namespace

MftScanResult scanWithHelper(HelperLauncher &launcher, const MftScanRequest &request,
                             const CancelToken &token, const std::function<void(uint64_t)> &progress)
{
    const std::string root = normalizePath(request.root);
    const char letter = launcher.driveLetter(root);
    if (!letter)
        return failed({Err::Unsupported, 0});
    HelperLauncher::Started helper = launcher.start(token);
    if (token.cancelled())
        return failed({Err::Cancelled, 0});
    if (!helper.link)
        return failed(helper.status ? Status{Err::HelperLost, 0} : helper.status);

    const int64_t started = nowMs();
    Receiver receiver(root, helper.pid, letter, *helper.link);
    FrameReader reader;
    Bytes buffer(1u << 20);
    auto lastHeard = std::chrono::steady_clock::now(), lastReport = lastHeard;
    while (!receiver.done()) {
        if (token.cancelled()) {
            // Hanging up is enough, but this way it stops reading the disk at once.
            (void)helper.link->write(encodeCancel(), 100ms);
            return failed({Err::Cancelled, 0});
        }
        size_t got = 0;
        if (const Status s = helper.link->read(buffer, got, 50ms); !s)
            return failed({Err::HelperLost, s.os});
        const auto now = std::chrono::steady_clock::now();
        if (got == 0) {
            if (now - lastHeard > request.silence)
                return failed({Err::HelperLost, 0});
            continue;
        }
        lastHeard = now;
        const auto take = [&](Msg type, std::span<const std::byte> payload) {
            return receiver.take(type, payload);
        };
        if (!reader.feed(std::span(buffer).first(got), take))
            return failed(receiver.failure());
        if (progress && receiver.result.entries && now - lastReport > 100ms) {
            lastReport = now;
            progress(receiver.result.entries);
        }
    }
    helper.link.reset(); // the helper is not needed any more, so it ends now
    receiver.finish(started);
    return std::move(receiver.result);
}

} // namespace qtx

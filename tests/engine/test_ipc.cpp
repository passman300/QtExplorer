#include "indexcheck.h"
#include "test.h"
#include "test_ipc_fakes.h"

#include "core/os.h"
#include "core/utf.h"
#include "ntfs/mftrecord.h"

#include <array>
#include <atomic>
#include <mutex>
#include <span>
#include <thread>

#ifdef _WIN32
#include "ipc/pipe_win.h"

#include <windows.h>
#endif

using namespace qtx;
using namespace std::chrono_literals;
using test::Buf;
using test::FakeLauncher;
using test::frn;
using test::kRootFrn;
using test::MemoryLink;
using test::MftImage;

namespace {

struct Frame {
    Msg type;
    Bytes payload;
};

Bytes operator+(Bytes a, const Bytes &b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// Feeds `bytes` in pieces of `step` and returns the frames, and whether all were fine.
std::pair<std::vector<Frame>, bool> cut(const Bytes &bytes, size_t step)
{
    FrameReader reader;
    std::vector<Frame> out;
    bool ok = true;
    for (size_t i = 0; i < bytes.size() && ok; i += step) {
        ok = reader.feed(std::span(bytes).subspan(i, std::min(step, bytes.size() - i)),
                         [&](Msg type, std::span<const std::byte> p) {
                             out.push_back({type, Bytes(p.begin(), p.end())});
                             return true;
                         });
    }
    if (!ok) // and it stays that way
        CHECK(!reader.feed(encodeCancel(), [](Msg, std::span<const std::byte>) { return true; }));
    return {std::move(out), ok};
}

Bytes raw(uint32_t magic, uint16_t type, uint16_t version, uint32_t size, size_t sent)
{
    Bytes b;
    test::poke(b, 0, magic);
    test::poke(b, 4, type);
    test::poke(b, 6, version);
    test::poke(b, 8, size);
    b.resize(kIpcHeaderBytes + sent);
    return b;
}

const std::string &rootPath()
{
    static const std::string path = normalizePath(test::TempDir().path());
    return path;
}

struct Fixture {
    std::shared_ptr<MftImage> image = std::make_shared<MftImage>();
    std::atomic<uint64_t> progress{0};

    explicit Fixture(uint64_t files = 50)
    {
        image->addDir(64, kRootFrn, u"dir");
        for (uint64_t i = 0; i < files; ++i)
            image->addFile(65 + i, frn(64), toUtf16("file " + std::to_string(i)), 10);
        image->build(volumeInfo(rootPath()).serial);
    }
    MftScanResult scan(HelperLauncher &launcher, const CancelToken &token = {}, std::chrono::milliseconds silence = 20s)
    {
        return scanWithHelper(launcher, {.root = rootPath(), .silence = silence}, token,
                              [&](uint64_t n) { progress = n; });
    }
    // A peer that says these bytes after the real hello and then does `after`.
    MftScanResult against(Bytes bytes, const std::function<void(Transport &)> &after = {},
                          std::chrono::milliseconds silence = 20s)
    {
        FakeLauncher launcher([&](std::unique_ptr<Transport> link, uint32_t) {
            link->write(bytes, 5s);
            if (after)
                after(*link);
        });
        return scan(launcher, {}, silence);
    }
};

const Bytes kHello = encode(HelloMsg{FakeLauncher::kPid});
const Bytes kVolume = encode(VolumeInfoMsg{4096, 100, kRootFrn});

Bytes entries(std::initializer_list<RawEntry> list)
{
    EntriesFrame f;
    for (const RawEntry &e : list)
        CHECK(f.add(e));
    return f.take();
}
const RawEntry kRoot{kRootFrn, kRootFrn, 0, 0, 0, kDir, ""};

} // namespace

TEST(ipc, messages_survive_any_cutting)
{
    EntriesFrame f;
    CHECK(f.add(kRoot));
    CHECK(f.add({frn(9), kRootFrn, 1, 4096, -5, kHidden, "n\xC3\xA4me"}));
    const Bytes all = encode(HelloMsg{77}) + encode(ScanMsg{'C'}) + encodeCancel()
        + encode(VolumeInfoMsg{4096, 123456, kRootFrn}) + f.take() + EntriesFrame().take()
        + encode(DoneMsg{0xFEDCBA9876543210, -3}) + encodeFailed({Err::AccessDenied, 5});
    for (size_t step = 1; step <= all.size(); ++step) {
        const auto [frames, ok] = cut(all, step);
        REQUIRE(ok);
        REQUIRE(frames.size() == 8);
        HelloMsg hello;
        ScanMsg scan;
        VolumeInfoMsg volume;
        DoneMsg done;
        Status failed;
        CHECK(decode(frames[0].payload, hello) && hello.pid == 77);
        CHECK(decode(frames[1].payload, scan) && scan.letter == 'C');
        CHECK(frames[2].type == Msg::Cancel);
        CHECK(decode(frames[3].payload, volume) && volume.recordCount == 123456 && volume.rootFrn == kRootFrn);
        std::vector<std::string> names;
        CHECK(decodeEntries(frames[4].payload, [&](const RawEntry &e) {
            names.emplace_back(e.name);
            return names.size() == 1 || (e.frn == frn(9) && e.mtimeMs == -5 && e.attrs == kHidden && e.allocated == 4096);
        }));
        CHECK(names == (std::vector<std::string>{"", "n\xC3\xA4me"}));
        CHECK(frames[5].payload.empty());
        CHECK(decode(frames[6].payload, done) && done.volumeSerial == 0xFEDCBA9876543210 && done.takenMs == -3);
        CHECK(decodeFailed(frames[7].payload, failed) && failed.err == Err::AccessDenied && failed.os == 5);
    }
}

TEST(ipc, bad_frames)
{
    const auto entriesType = static_cast<uint16_t>(Msg::Entries);
    CHECK(cut(raw(kIpcMagic, entriesType, 1, kIpcMaxPayload, kIpcMaxPayload), 100000).first.size() == 1);
    const Bytes bad[] = {
        raw(kIpcMagic + 1, entriesType, 1, 0, 0),
        raw(kIpcMagic, entriesType, 2, 0, 0),
        raw(kIpcMagic, 0, 1, 0, 0),
        raw(kIpcMagic, 8, 1, 0, 0),
        raw(kIpcMagic, 0xFFFF, 1, 0, 0),
        raw(kIpcMagic, entriesType, 1, kIpcMaxPayload + 1, 0), // refused by its header alone
        raw(kIpcMagic, entriesType, 1, 0xFFFFFFFF, 0),
        raw(kIpcMagic, 1, 1, 5, 5), // Hello has 4 bytes, no more and no less
        raw(kIpcMagic, 1, 1, 3, 3),
        raw(kIpcMagic, 3, 1, 1, 1),
    };
    for (const Bytes &b : bad) {
        for (const size_t step : {size_t(1), size_t(7), b.size()}) {
            const auto [frames, ok] = cut(b, step);
            CHECK(!ok);
            CHECK(frames.empty());
        }
    }
    // A frame that never ends is no frame.
    const auto [frames, ok] = cut(raw(kIpcMagic, entriesType, 1, 1000, 999), 10);
    CHECK(ok && frames.empty());

    ScanMsg scan;
    for (const int letter : {0, 'A' - 1, 'Z' + 1, int('c'), int('\\'), 255})
        CHECK(!decode(Bytes{static_cast<std::byte>(letter)}, scan));
    Status s;
    Bytes failed(5);
    CHECK(!decodeFailed(failed, s)); // "failed without an error"
    failed[0] = std::byte{200};
    CHECK(!decodeFailed(failed, s));
    const Bytes one = entries({{frn(9), kRootFrn, 1, 1, 1, 0, "name"}});
    for (size_t n = 1; n < one.size() - kIpcHeaderBytes; ++n)
        CHECK(!decodeEntries(std::span(one).subspan(kIpcHeaderBytes, n), [](const RawEntry &) { return true; }));
}

TEST(ipc, entries_frame_is_bounded)
{
    EntriesFrame f;
    const std::string name(60000, 'n');
    size_t n = 0;
    while (f.add({1, 2, 3, 4, 5, 6, name}))
        ++n;
    CHECK_EQ(n, kIpcMaxPayload / (44 + name.size()));
    CHECK(f.size() <= kIpcHeaderBytes + kIpcMaxPayload);
    CHECK(!EntriesFrame().add({1, 2, 3, 4, 5, 6, std::string(70000, 'n')}));
    CHECK(cut(f.take(), 1000).second);
    CHECK(f.empty() && f.add(kRoot));
}

TEST(ipc, fuzz_codec)
{
    std::mt19937_64 random(99);
    EntriesFrame f;
    for (int i = 0; i < 20; ++i)
        f.add({frn(20 + uint64_t(i)), kRootFrn, 1, 1, 1, 0, std::string(size_t(i), 'x')});
    const Bytes good = encode(HelloMsg{1}) + encode(VolumeInfoMsg{4096, 9, kRootFrn}) + f.take()
        + encode(DoneMsg{1, 2}) + encodeFailed({Err::Io, 1});
    int clean = 0;
    for (int i = 0; i < 30000; ++i) {
        Bytes b = good;
        for (uint64_t n = random() % 4; n > 0; --n)
            b[random() % 4 ? random() % b.size() : random() % 64] = static_cast<std::byte>(random());
        if (random() % 4 == 0)
            b.resize(random() % b.size());
        const auto [frames, ok] = cut(b, random() % 200 + 1);
        clean += ok;
        for (const Frame &frame : frames) {
            HelloMsg a;
            ScanMsg c;
            VolumeInfoMsg v;
            DoneMsg d;
            Status s;
            decode(frame.payload, a);
            decode(frame.payload, c);
            decode(frame.payload, v);
            decode(frame.payload, d);
            decodeFailed(frame.payload, s);
            // What Builder makes of it must be a sound index or none.
            VolumeIndex::Builder builder("/", kRootFrn, 4096);
            builder.add(kRoot);
            decodeEntries(frame.payload, [&](const RawEntry &e) { return builder.add(e); });
            if (i % 16 == 0) {
                if (const IndexPtr index = builder.finish({}))
                    test::checkInvariants(*index);
            }
        }
    }
    CHECK(clean > 5000);
}

TEST(ipc, a_whole_scan)
{
    Fixture f(5000);
    FakeLauncher launcher(test::serve(f.image));
    const MftScanResult r = f.scan(launcher);
    REQUIRE(r.status);
    REQUIRE(r.index);
    CHECK_EQ(r.entries, 5002u);
    CHECK_EQ(r.records, 5065u);
    test::checkInvariants(*r.index);
    CHECK_EQ(r.index->checkpoint().volumeSerial, volumeInfo(rootPath()).serial);
    CHECK(std::abs(r.index->checkpoint().takenMs - nowMs()) < 60000);
    const VolumeIndex::Reader reader(*r.index);
    CHECK_EQ(reader.size(reader.root()), 50000u);
    CHECK(reader.find(joinPath(joinPath(rootPath(), "dir"), "file 4999")) != kNoEntry);
    launcher.join(); // the helper ends by itself once we hang up

    launcher.supported = false;
    CHECK_EQ(f.scan(launcher).status.err, Err::Unsupported);
    launcher.supported = true;
    launcher.declined = true;
    CHECK_EQ(f.scan(launcher).status.err, Err::ElevationDeclined);
}

TEST(ipc, helper_reports_its_failures)
{
    Fixture f;
    f.image->onRead = [](uint64_t, std::span<std::byte>) { return Status{Err::Io, 23}; };
    FakeLauncher launcher(test::serve(f.image));
    MftScanResult r = f.scan(launcher);
    CHECK_EQ(r.status.err, Err::Io);
    CHECK_EQ(r.status.os, 23u);
    CHECK(!r.index);

    launcher.join();
    launcher.helper = [](std::unique_ptr<Transport> link, uint32_t pid) {
        serveHelper(*link, pid, [](char, Status &s) {
            s = {Err::AccessDenied, 5};
            return std::unique_ptr<VolumeSource>();
        });
    };
    r = f.scan(launcher);
    CHECK_EQ(r.status.err, Err::AccessDenied);
    CHECK_EQ(r.status.os, 5u);
}

TEST(ipc, cancel_and_lost_helper)
{
    // A disk that stops answering in the middle, until the scan is over.
    Fixture f(5000);
    std::atomic<bool> release{false};
    HelperOptions small;
    small.scan.chunkBytes = 1 << 16;
    f.image->onRead = [&](uint64_t, std::span<std::byte>) {
        test::waitFor([&] { return f.image->reads < 50 || release; }, 10s);
        return Status{};
    };
    FakeLauncher launcher(test::serve(f.image, small));
    const CancelToken token;
    std::thread canceller([&] {
        test::waitFor([&] { return f.image->reads >= 50; });
        token.cancel();
    });
    const MftScanResult r = f.scan(launcher, token);
    CHECK_EQ(r.status.err, Err::Cancelled);
    canceller.join();
    std::this_thread::sleep_for(200ms); // the helper listens every 50 ms while the disk is silent
    const int reads = f.image->reads;
    release = true;
    launcher.join();
    CHECK(f.image->reads <= reads + 4); // it did not go on reading the disk

    // Gone at any point of the conversation, also in the middle of a frame.
    const Bytes all = kHello + kVolume + entries({kRoot, {frn(70), kRootFrn, 1, 1, 1, 0, "x"}});
    for (size_t n = 0; n <= all.size(); n += n < all.size() - 9 ? 9 : 1)
        CHECK_EQ(f.against(Bytes(all.begin(), all.begin() + ptrdiff_t(n))).status.err, Err::HelperLost);

    // There, but silent.
    const auto sleep = [](Transport &) { std::this_thread::sleep_for(300ms); };
    CHECK_EQ(f.against({}, sleep, 60ms).status.err, Err::HelperLost);
    CHECK_EQ(f.against(kHello + kVolume, sleep, 60ms).status.err, Err::HelperLost);
}

TEST(ipc, hostile_helper)
{
    Fixture f;
    const auto serial = volumeInfo(rootPath()).serial;
    const Bytes good = entries({kRoot, {frn(70), kRootFrn, 1, 1, 1, 0, "x"}}), done = encode(DoneMsg{serial, 1});
    const auto wait = [](Transport &link) { // until we hang up
        std::array<std::byte, 64> b;
        size_t got;
        while (link.read(b, got, 100ms)) {
        }
    };
    const MftScanResult ok = f.against(kHello + kVolume + good + done, wait);
    CHECK(ok.status && ok.index);

    const std::string longName(3000, 'n');
    const Bytes bad[] = {
        encode(HelloMsg{1}) + kVolume,                                // somebody else
        kHello + kHello,
        kVolume,
        kHello + good,                                                // before VolumeInfo
        kHello + done,
        kHello + kVolume + kVolume,
        kHello + encode(VolumeInfoMsg{4096, 100, frn(6)}),            // not a root
        kHello + encode(VolumeInfoMsg{4096, 100, 5}),                 // an id without a sequence number
        kHello + encode(VolumeInfoMsg{4095, 100, kRootFrn}),
        kHello + encode(VolumeInfoMsg{4096, ~uint64_t(0), kRootFrn}),
        kHello + encode(ScanMsg{'C'}),                                // ours to say
        kHello + encodeCancel(),
        kHello + kVolume + entries({kRoot, kRoot}),                   // two roots
        kHello + kVolume + entries({{frn(70), kRootFrn, 1, 1, 1, 0, ".."}}),
        kHello + kVolume + entries({{frn(70), kRootFrn, 1, 1, 1, 0, std::string_view("a\0b", 3)}}),
        kHello + kVolume + entries({{frn(70), kRootFrn, 1, 1, 1, 0, std::string("a") + kSeparator + "b"}}),
        kHello + kVolume + entries({{frn(70), kRootFrn, 1, 1, 1, 0, ""}}),
        kHello + kVolume + entries({{frn(70), kRootFrn, 1, 1, 1, 0, longName}}),
        kHello + kVolume + entries({{~uint64_t(0), kRootFrn, 1, 1, 1, 0, "x"}}),
        kHello + kVolume + entries({{frn(70), frn(70), 1, 1, 1, 0, "x"}}),
        kHello + encode(VolumeInfoMsg{4096, 0, kRootFrn}) + good,     // more entries than announced
        kHello + kVolume + done,                                      // no root
        kHello + kVolume + good + encode(DoneMsg{serial + 1, 1}),     // another volume
        kHello + raw(kIpcMagic, 5, 1, kIpcMaxPayload + 1, 0),
        kHello + raw(kIpcMagic, 7, 1, 5, 5),                          // failed with no error
        encodeFailed({Err::Io, 1}),                                   // before hello
        Bytes(100, std::byte{'A'}),
    };
    for (size_t i = 0; i < std::size(bad); ++i) {
        const MftScanResult r = f.against(bad[i], wait);
        if (r.status.err != Err::Corrupt || r.index)
            test::fail(__FILE__, __LINE__, "peer " + std::to_string(i) + " was not refused");
    }
    // Sizes that overflow and folders in circles do no harm.
    const MftScanResult odd = f.against(
        kHello + kVolume
            + entries({kRoot, {frn(70), kRootFrn, ~uint64_t(0), ~uint64_t(0), INT64_MAX, 0xFFFF, "a"},
                       {frn(71), kRootFrn, ~uint64_t(0), ~uint64_t(0), INT64_MIN, 0, "b"},
                       {frn(72), frn(73), 0, 0, 0, kDir, "c"}, {frn(73), frn(72), 0, 0, 0, kDir, "d"}})
            + done,
        wait);
    REQUIRE(odd.index);
    test::checkInvariants(*odd.index);
}

TEST(ipc, hostile_app)
{
    Fixture f;
    // Everything the helper says until it hangs up. It must do so by itself.
    const auto talk = [&](const Bytes &bytes, std::chrono::milliseconds idle = 5s) {
        auto [ours, theirs] = MemoryLink::pair();
        std::thread helper([&, link = std::move(theirs)]() mutable {
            test::serve(f.image, {.idle = idle, .scan = {}})(std::move(link), 1);
        });
        ours->write(bytes, 1s);
        Bytes heard;
        std::array<std::byte, 4096> b;
        size_t got = 0;
        const auto start = std::chrono::steady_clock::now();
        while (ours->read(b, got, 100ms) && std::chrono::steady_clock::now() - start < 10s)
            heard.insert(heard.end(), b.begin(), b.begin() + ptrdiff_t(got));
        ours.reset();
        helper.join();
        CHECK(std::chrono::steady_clock::now() - start < 4s);
        std::vector<Msg> types;
        const auto [frames, ok] = cut(heard, heard.size() + 1);
        CHECK(ok);
        for (const Frame &frame : frames)
            types.push_back(frame.type);
        return types;
    };
    using Types = std::vector<Msg>;
    f.image->reads = 0;
    const Bytes refused[] = {
        Bytes(50, std::byte{0}),
        encode(ScanMsg{'c'}),
        encode(ScanMsg{'\\'}),
        encode(HelloMsg{1}),
        encode(DoneMsg{1, 1}),
        raw(kIpcMagic, 2, 1, 100, 100), // a path instead of a letter
        raw(kIpcMagic, 5, 1, kIpcMaxPayload + 1, 0),
        encode(ScanMsg{'T'}) + encode(ScanMsg{'T'}),
    };
    for (const Bytes &b : refused)
        CHECK(talk(b) == Types{Msg::Hello});
    CHECK_EQ(f.image->reads, 0); // and the disk was never touched

    // Idle: it leaves. An unknown drive: it says so, then leaves.
    CHECK(talk({}, 50ms) == Types{Msg::Hello});
    CHECK((talk(encode(ScanMsg{'Q'}), 50ms) == Types{Msg::Hello, Msg::Failed}));
    const Types scanned = talk(encode(ScanMsg{'T'}), 50ms);
    CHECK(scanned.size() >= 4 && scanned[1] == Msg::VolumeInfo && scanned.back() == Msg::Done);

    // An app that asks for a scan and then reads nothing.
    Fixture big(20000);
    auto [ours, theirs] = MemoryLink::pair(1024);
    std::atomic<bool> ended{false};
    std::thread helper([&, link = std::move(theirs)]() mutable {
        test::serve(big.image, {.idle = 100ms, .scan = {}})(std::move(link), 1);
        ended = true;
    });
    ours->write(encode(ScanMsg{'T'}), 1s);
    CHECK(test::waitFor([&] { return ended.load(); }, 5s));
    ours.reset();
    helper.join();
}

TEST(ipc, sign_of_life_from_a_slow_disk)
{
    Fixture f;
    f.image->onRead = [&](uint64_t, std::span<std::byte>) {
        if (f.image->reads == 2)
            std::this_thread::sleep_for(1500ms);
        return Status{};
    };
    FakeLauncher launcher(test::serve(f.image));
    CHECK(f.scan(launcher, {}, 1400ms).status);
}

#ifdef _WIN32

TEST(ipc, named_pipe)
{
    Status status;
    const DWORD self = GetCurrentProcessId();
    auto server = PipeServer::create(status);
    REQUIRE(server);
    CHECK_EQ(server->id().size(), 32u);
    CHECK(server->id() != PipeServer::create(status)->id());

    // The name is taken, so nobody can add an instance of their own.
    const std::wstring path = L"\\\\.\\pipe\\qtx-" + std::wstring(server->id().begin(), server->id().end());
    const HANDLE second = CreateNamedPipeW(path.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE, 1, 0, 0, 0, nullptr);
    CHECK(second == INVALID_HANDLE_VALUE);

    CHECK(!connectPipe("..\\other", self, 10ms, status));
    CHECK(!connectPipe(std::string(32, 'G'), self, 10ms, status));
    CHECK(!connectPipe(std::string(32, 'a'), self, 10ms, status));
    CHECK_EQ(status.err, Err::NotFound);

    std::unique_ptr<Transport> theirs;
    std::thread client([&] {
        Status s;
        theirs = connectPipe(server->id(), self, 5s, s);
        CHECK(s);
    });
    const auto ours = server->accept(self, nullptr, 5s, {}, status);
    client.join();
    REQUIRE(ours && theirs);

    std::array<std::byte, 16> small;
    size_t got = 1;
    CHECK(ours->read(small, got, 0ms) && got == 0);
    CHECK(ours->read(small, got, 30ms) && got == 0);

    // More than the pipe holds, both ways; then a hang-up after the last byte.
    Bytes big(5u << 20);
    std::mt19937_64 random(3);
    for (std::byte &b : big)
        b = static_cast<std::byte>(random());
    const auto transfer = [&](Transport &from, Transport &to, const std::function<void()> &then) {
        std::thread writer([&] {
            CHECK(from.write(big, 10s));
            then();
        });
        Bytes heard, buffer(1u << 20);
        while (heard.size() < big.size() && to.read(buffer, got, 5s) && got)
            heard.insert(heard.end(), buffer.begin(), buffer.begin() + ptrdiff_t(got));
        writer.join();
        CHECK(heard == big);
    };
    transfer(*ours, *theirs, [] {});
    transfer(*theirs, *ours, [&] {});
    CHECK_EQ(ours->write(big, 50ms).err, Err::HelperLost); // nobody reads
    theirs.reset();
    Status s;
    while ((s = ours->read(small, got, 1s)) && got) {
    }
    CHECK_EQ(s.err, Err::HelperLost);
}

TEST(ipc, named_pipe_checks_both_process_ids)
{
    Status status;
    const DWORD self = GetCurrentProcessId();
    auto server = PipeServer::create(status);
    REQUIRE(server);
    // The client refuses a pipe of another process than the one that started it.
    std::thread client([&] {
        Status s;
        CHECK(!connectPipe(server->id(), self + 4, 1s, s));
        CHECK_EQ(s.err, Err::AccessDenied);
    });
    // The server turns away whoever is not the process it has started, and goes on waiting.
    CHECK(!server->accept(self + 4, nullptr, 400ms, {}, status));
    CHECK_EQ(status.err, Err::HelperLost);
    client.join();

    server = PipeServer::create(status);
    const CancelToken token;
    token.cancel();
    CHECK(!server->accept(self, nullptr, 5s, token, status));
    CHECK_EQ(status.err, Err::Cancelled);
    const HANDLE over = CreateEventW(nullptr, TRUE, TRUE, nullptr); // like a process that has ended
    CHECK(!server->accept(self, over, 5s, {}, status));
    CHECK_EQ(status.err, Err::HelperLost);
    CloseHandle(over);
}

namespace {

// The whole scan over a real named pipe, with the helper on a thread of this process.
class PipeLauncher final : public HelperLauncher {
public:
    explicit PipeLauncher(std::shared_ptr<MftImage> image) : image_(std::move(image)) {}
    ~PipeLauncher() override { thread_.join(); }
    char driveLetter(const std::string &) override { return 'T'; }
    Started start(const CancelToken &token) override
    {
        Started out;
        const auto server = PipeServer::create(out.status);
        if (!server)
            return out;
        out.pid = GetCurrentProcessId();
        thread_ = std::thread([image = image_, id = server->id(), pid = out.pid] {
            Status s;
            if (auto link = connectPipe(id, pid, 5s, s))
                test::serve(image)(std::move(link), pid);
        });
        out.link = server->accept(out.pid, nullptr, 5s, token, out.status);
        return out;
    }

private:
    std::shared_ptr<MftImage> image_;
    std::thread thread_;
};

std::string helperPath()
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    const std::string exe = normalizePath(toWtf8(reinterpret_cast<const char16_t *>(path)));
    return joinPath(joinPath(parentPath(parentPath(parentPath(exe))), "app"), "qtx_idxhelper.exe");
}

} // namespace

TEST(ipc, a_whole_scan_over_a_named_pipe)
{
    Fixture f(20000);
    PipeLauncher launcher(f.image);
    const auto start = std::chrono::steady_clock::now();
    const MftScanResult r = f.scan(launcher);
    REQUIRE(r.status && r.index);
    CHECK_EQ(r.entries, 20002u);
    test::checkInvariants(*r.index);
    std::printf("  20002 entries in %.0f ms\n",
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
}

// The real program. Wine has no raw NTFS volume and may not ask for elevation, so this
// shows that it starts, connects, is recognised and answers, not that it reads an MFT.
TEST(ipc, the_real_helper_answers)
{
    const std::string path = helperPath();
    if (std::FILE *file = openFile(path, "rb"))
        std::fclose(file);
    else
        return test::skip("no helper at " + path);
    if (!GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version"))
        return test::skip("real Windows: real_win.the_helper_scans_the_drive does more");

    const auto launcher = makeHelperLauncher(path);
    CHECK_EQ(launcher->driveLetter("C:\\windows"), char(0));
    CHECK_EQ(launcher->driveLetter("\\\\server\\share"), char(0));
    CHECK_EQ(makeHelperLauncher(path + "x")->driveLetter("C:\\"), char(0));
    auto started = launcher->start({});
    std::printf("  started: err %d os %u, pid %u\n", int(started.status.err), started.status.os, started.pid);
    REQUIRE(started.link);
    started.link->write(encode(ScanMsg{'C'}), 1s);
    FrameReader reader;
    std::vector<Msg> types;
    Status answer;
    std::array<std::byte, 4096> b;
    size_t got = 0;
    for (int i = 0; i < 100 && (types.empty() || types.back() != Msg::Failed) && started.link->read(b, got, 100ms); ++i) {
        CHECK(reader.feed(std::span(b).first(got), [&](Msg type, std::span<const std::byte> payload) {
            types.push_back(type);
            HelloMsg hello;
            if (type == Msg::Hello)
                CHECK(decode(payload, hello) && hello.pid == started.pid);
            if (type == Msg::Failed)
                CHECK(decodeFailed(payload, answer));
            return true;
        }));
    }
    CHECK((types == std::vector<Msg>{Msg::Hello, Msg::Failed}));
    std::printf("  the helper cannot read C: here: err %d os %u\n", int(answer.err), answer.os);
}

#endif

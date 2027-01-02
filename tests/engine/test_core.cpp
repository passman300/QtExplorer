#include "test.h"

#include "core/hash.h"
#include "core/jobs.h"
#include "core/os.h"
#include "core/utf.h"

#include <atomic>
#include <mutex>
#include <thread>

using namespace qtx;

TEST(core, utf_round_trip)
{
    const std::u16string lone{u'a', char16_t(0xD800), u'b', char16_t(0xDC00)};
    for (const std::u16string &s : {std::u16string(u"plain"), std::u16string(u"Zażółć ünï 日本 😀"), lone})
        CHECK(toUtf16(toWtf8(s)) == s);
    CHECK_EQ(toWtf8(u"é€😀"), "\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80");
}

TEST(core, utf_invalid_bytes_never_read_past_the_end)
{
    std::mt19937 random(1);
    for (int i = 0; i < 20000; ++i) {
        std::string s(random() % 8, '\0');
        for (char &c : s)
            c = static_cast<char>(random() % 3 ? 0x80 + random() % 128 : random() % 256);
        size_t pos = 0;
        while (pos < s.size()) {
            const size_t before = pos;
            decodeWtf8(s, pos);
            REQUIRE(pos > before && pos <= s.size());
        }
        foldCase(s);
    }
    CHECK_EQ(foldCase("\xff\xc3"), "\xff\xc3");
}

TEST(core, fold_case)
{
    CHECK_EQ(foldCase("ReadMe.TXT"), "readme.txt");
    CHECK_EQ(foldCase("ÀÉÖ ŁÓDŹ ΑΣ ЖЯ Ǆ"), "àéö łódź ασ жя ǆ");
    CHECK_EQ(foldCase("\xe2\x84\xaa"), "\xe2\x84\xaa"); // Kelvin sign must not become ASCII k
}

TEST(core, paths)
{
#ifdef _WIN32
    CHECK_EQ(normalizePath("C:"), "C:\\");
    CHECK_EQ(normalizePath("c:/a//b/"), "c:\\a\\b");
    CHECK_EQ(normalizePath("\\\\?\\C:\\x"), "C:\\x");
    CHECK_EQ(normalizePath("\\\\?\\UNC\\srv\\share\\x\\"), "\\\\srv\\share\\x");
    CHECK_EQ(normalizePath("//srv/share"), "\\\\srv\\share");
    CHECK_EQ(parentPath("C:\\a"), "C:\\");
    CHECK_EQ(parentPath("C:\\a\\b"), "C:\\a");
    CHECK_EQ(parentPath("C:\\"), "");
    CHECK_EQ(parentPath("\\\\srv\\share"), "");
    CHECK_EQ(parentPath("\\\\srv\\share\\x"), "\\\\srv\\share");
    CHECK(widePath("\\\\srv\\share\\x") == L"\\\\?\\UNC\\srv\\share\\x");
    CHECK(widePath("C:/x") == L"\\\\?\\C:\\x");
    CHECK(sameFileName("Ärger.TXT", "ärger.txt"));
#else
    CHECK_EQ(normalizePath("//a//b/"), "/a/b");
    CHECK_EQ(normalizePath("/"), "/");
    CHECK_EQ(parentPath("/a"), "/");
    CHECK_EQ(parentPath("/a/b"), "/a");
    CHECK_EQ(parentPath("/"), "");
    CHECK_EQ(joinPath("/", "a"), "/a");
    CHECK(!sameFileName("A", "a"));
#endif
}

TEST(core, lookup_table)
{
    std::vector<std::string> names;
    for (int i = 0; i < 1000; ++i)
        names.push_back("n" + std::to_string(i));
    LookupTable table(names.size());
    for (uint32_t i = 0; i < names.size(); ++i)
        table.insert(hashBytes(names[i]), i);
    const auto find = [&](std::string_view s) {
        return table.find(hashBytes(s), [&](uint32_t i) { return names[i] == s; });
    };
    for (uint32_t i = 0; i < names.size(); ++i)
        CHECK_EQ(find(names[i]), i);
    CHECK_EQ(find("other"), LookupTable::kNone);
    CHECK_EQ(LookupTable(0).find(1, [](uint32_t) { return true; }), LookupTable::kNone);
}

namespace {
Poster inlinePoster()
{
    return [](Task t) { t(); };
}
} // namespace

TEST(core, parallel_for_covers_every_index_once)
{
    Jobs jobs(inlinePoster());
    for (const size_t n : {size_t(0), size_t(1), size_t(7), size_t(1000), size_t(100001)}) {
        std::vector<std::atomic<int>> seen(n);
        jobs.parallelFor(n, 13, [&](size_t b, size_t e) {
            for (; b < e; ++b)
                ++seen[b];
        });
        for (const auto &s : seen)
            REQUIRE(s == 1);
    }
}

TEST(core, parallel_for_nests_on_a_busy_lane)
{
    Jobs jobs(inlinePoster());
    std::atomic<int> done{0};
    std::atomic<long> sum{0};
    const int outer = 64;
    for (int i = 0; i < outer; ++i) {
        jobs.run(Lane::Cpu, {}, [&](const CancelToken &) {
            jobs.parallelFor(1000, 10, [&](size_t b, size_t e) { sum += long(e - b); });
            ++done;
        });
    }
    CHECK(test::waitFor([&] { return done == outer; }));
    CHECK_EQ(sum.load(), outer * 1000L);
}

TEST(core, cancelled_work_is_not_delivered)
{
    std::vector<Task> ui;
    std::mutex mutex;
    Jobs jobs([&](Task t) {
        const std::lock_guard lock(mutex);
        ui.push_back(std::move(t));
    });
    CancelToken token, before;
    before.cancel();
    std::atomic<bool> ran{false}, finished{false};
    int delivered = 0;
    jobs.run(Lane::Io, before, [&](const CancelToken &) { ran = true; });
    jobs.run(Lane::Io, token, [&](const CancelToken &t) {
        jobs.post(t, [&] { ++delivered; });
        jobs.post({}, [&] { delivered += 10; });
        finished = true;
    });
    REQUIRE(test::waitFor([&] { return finished.load(); }));
    token.cancel(); // after posting, before the UI thread gets to it
    const std::lock_guard lock(mutex);
    for (const Task &t : ui)
        t();
    CHECK_EQ(delivered, 10);
    CHECK(!ran);
}

TEST(core, shutdown_cancels_running_work)
{
    for (const Lane lane : {Lane::Io, Lane::Cpu, Lane::Shell}) {
        Jobs jobs(inlinePoster());
        std::atomic<bool> started{false}, sawCancel{false};
        jobs.run(lane, {}, [&](const CancelToken &t) {
            started = true;
            sawCancel = test::waitFor([&] { return t.cancelled(); });
        });
        REQUIRE(test::waitFor([&] { return started.load(); }));
        CHECK(jobs.shutdown(std::chrono::seconds(10)));
        CHECK(sawCancel);
        std::atomic<bool> late{false};
        jobs.run(lane, {}, [&](const CancelToken &) { late = true; });
        CHECK(!late);
    }
}

TEST(core, shutdown_reports_a_stuck_worker)
{
    const auto release = std::make_shared<std::atomic<bool>>(false);
    const auto left = std::make_shared<std::atomic<bool>>(false);
    {
        Jobs jobs(inlinePoster());
        const auto started = std::make_shared<std::atomic<bool>>(false);
        jobs.run(Lane::Io, {}, [=](const CancelToken &) {
            *started = true;
            test::waitFor([&] { return release->load(); });
            *left = true;
        });
        REQUIRE(test::waitFor([&] { return started->load(); }));
        CHECK(!jobs.shutdown(std::chrono::milliseconds(50)));
    }
    *release = true;
    CHECK(test::waitFor([&] { return left->load(); }));
}

TEST(core, io_lane_grows_past_blocked_workers)
{
    Jobs jobs(inlinePoster());
    std::atomic<int> waiting{0};
    std::atomic<bool> release{false};
    for (int i = 0; i < 15; ++i) {
        jobs.run(Lane::Io, {}, [&](const CancelToken &) {
            ++waiting;
            test::waitFor([&] { return release.load(); });
        });
    }
    std::atomic<bool> ran{false};
    jobs.run(Lane::Io, {}, [&](const CancelToken &) { ran = true; });
    CHECK(test::waitFor([&] { return ran.load(); }));
    release = true;
}

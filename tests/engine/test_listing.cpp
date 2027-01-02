#include "test.h"

#include "core/os.h"
#include "listing/dirlisting.h"
#include "listing/dirwatcher.h"

#include <atomic>
#include <filesystem>
#include <thread>
#include <set>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace qtx;

namespace {

std::vector<ListEvent> list(const std::string &path, const CancelToken &token = {})
{
    std::vector<ListEvent> events;
    listDirectory(path, token, [&](ListEvent e) { events.push_back(std::move(e)); });
    return events;
}

const Entry *entryNamed(const DirListing &l, std::string_view name)
{
    for (uint32_t i = 0; i < l.entries.size(); ++i) {
        if (l.name(i) == name)
            return &l.entries[i];
    }
    return nullptr;
}

} // namespace

TEST(listing, failures_are_distinct)
{
    const test::TempDir dir;
    const auto missing = list(dir / "nope");
    REQUIRE(missing.size() == 1 && missing[0].last);
    CHECK_EQ(missing[0].status.err, Err::NotFound);
    CHECK(!missing[0].listing->complete);
    const auto file = list(dir.file("plain", 3));
    REQUIRE(file.size() == 1);
    CHECK_EQ(file[0].status.err, Err::NotADirectory);
    const auto empty = list(dir.dir("empty"));
    REQUIRE(empty.size() == 1);
    CHECK(empty[0].status && empty[0].listing->complete && empty[0].listing->entries.empty());
#ifndef _WIN32
    const std::string denied = dir.dir("denied");
    chmod(denied.c_str(), 0);
    if (geteuid() == 0)
        test::skip("access denied cannot be provoked as root");
    else
        CHECK_EQ(list(denied)[0].status.err, Err::AccessDenied);
    chmod(denied.c_str(), 0700);
#endif
}

TEST(listing, metadata)
{
    const test::TempDir dir;
    dir.file("a.txt", 5000);
    dir.file("Übergröße 日本😀.dat", 1);
    dir.dir("sub");
    const int64_t now = nowMs();
    const auto events = list(dir.path() + kSeparator);
    REQUIRE(events.size() == 1 && events[0].status);
    const DirListing &l = *events[0].listing;
    CHECK_EQ(l.path, dir.path());
    CHECK_EQ(l.entries.size(), 3u);
    const Entry *a = entryNamed(l, "a.txt"), *u = entryNamed(l, "Übergröße 日本😀.dat"),
                *sub = entryNamed(l, "sub");
    REQUIRE(a && u && sub);
    CHECK_EQ(a->size, 5000u);
    CHECK(a->allocated >= 4096);
    CHECK(a->fileId != 0 && a->fileId != u->fileId);
    CHECK(std::abs(a->mtimeMs - now) < 60000);
    CHECK(!(a->attrs & kDir));
    CHECK_EQ(sub->attrs & (kDir | kReparse), int(kDir));
    CHECK_EQ(sub->size, 0u);
}

#ifndef _WIN32
TEST(listing, links_and_attributes)
{
    const test::TempDir dir;
    dir.dir("real");
    dir.file("target", 10);
    REQUIRE(symlink("real", (dir / "todir").c_str()) == 0);
    REQUIRE(symlink("target", (dir / "tofile").c_str()) == 0);
    REQUIRE(symlink("gone", (dir / "broken").c_str()) == 0);
    chmod(dir.file(".hidden").c_str(), 0444);
    test::writeFile(dir / "bad\xff", "x");
    const auto l = list(dir.path()).back().listing;
    REQUIRE(entryNamed(*l, "todir") && entryNamed(*l, "bad\xff") && entryNamed(*l, ".hidden"));
    CHECK_EQ(entryNamed(*l, "todir")->attrs, kDir | kReparse);
    CHECK_EQ(entryNamed(*l, "tofile")->attrs, int(kReparse));
    CHECK_EQ(entryNamed(*l, "broken")->attrs, int(kReparse));
    CHECK_EQ(entryNamed(*l, ".hidden")->attrs, kHidden | kReadOnly);
}
#endif

TEST(listing, snapshots_are_cumulative)
{
    const test::TempDir dir;
    constexpr int kFiles = 12000; // more than one OS buffer
    for (int i = 0; i < kFiles; ++i)
        dir.file("some longer file name " + std::to_string(i) + ".txt");
    const auto events = list(dir.path());
    REQUIRE(events.size() >= 2);
    const DirListing &last = *events.back().listing;
    CHECK(events.back().last && last.complete);
    CHECK_EQ(last.entries.size(), size_t(kFiles));
    std::set<std::string> names;
    for (uint32_t i = 0; i < last.entries.size(); ++i)
        names.insert(std::string(last.name(i)));
    CHECK_EQ(names.size(), size_t(kFiles));
    for (size_t e = 0; e + 1 < events.size(); ++e) {
        const DirListing &l = *events[e].listing;
        CHECK(!events[e].last && !l.complete && !l.entries.empty());
        for (uint32_t i = 0; i < l.entries.size(); ++i)
            REQUIRE(l.name(i) == last.name(i));
    }

    const CancelToken cancelled;
    int seen = 0;
    listDirectory(dir.path(), cancelled, [&](ListEvent e) {
        ++seen;
        CHECK(!e.last);
        cancelled.cancel();
    });
    CHECK_EQ(seen, 1);
}

TEST(listing, watcher_reports_changes)
{
    const test::TempDir dir;
    const std::string watched = dir.dir("w");
    std::atomic<int> calls{0};
    {
        DirWatcher watcher(watched, [&] { ++calls; });
        REQUIRE(watcher.status());
        const auto next = [&](const std::function<void()> &change) {
            const int before = calls;
            change();
            return test::waitFor([&] { return calls > before; }, std::chrono::seconds(2));
        };
        CHECK(next([&] { test::writeFile(joinPath(watched, "new"), "x"); }));
        CHECK(next([&] { test::writeFile(joinPath(watched, "new"), "longer"); }));
        CHECK(next([&] { removeFile(joinPath(watched, "new")); }));
        // A burst is one change, or a few when the machine is slow.
        const int before = calls;
        for (int i = 0; i < 200; ++i)
            test::writeFile(joinPath(watched, "f" + std::to_string(i)), "x");
        CHECK(test::waitFor([&] { return calls > before; }, std::chrono::seconds(2)));
        CHECK(calls - before < 50);
    }
    const int after = calls;
    test::writeFile(joinPath(watched, "late"), "x");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    CHECK_EQ(calls.load(), after);
}

TEST(listing, watcher_survives_a_vanishing_folder)
{
    const test::TempDir dir;
    const std::string watched = dir.dir("w");
    std::atomic<int> calls{0};
    {
        DirWatcher watcher(watched, [&] { ++calls; });
        test::removeTree(watched);
#ifdef _WIN32
        if (!test::waitFor([&] { return calls > 0; }, std::chrono::seconds(2)))
            test::skip("no notification for the watched folder's own deletion here");
#else
        CHECK(test::waitFor([&] { return calls > 0; }, std::chrono::seconds(2)));
#endif
    }
    const DirWatcher missing(dir / "nope", [] {});
    CHECK_EQ(missing.status().err, Err::NotFound);
}

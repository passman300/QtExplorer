#include "test.h"
#include "test_ipc_fakes.h"

#include "core/os.h"
#include "core/utf.h"
#include "index/indexservice.h"
#include "listing/dirview.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>

using namespace qtx;

namespace {

// Stands in for the UI thread's event loop.
class Ui {
public:
    Poster poster()
    {
        return [this](Task t) {
            const std::lock_guard lock(mutex_);
            tasks_.push_back(std::move(t));
        };
    }
    void pump()
    {
        for (;;) {
            Task t;
            {
                const std::lock_guard lock(mutex_);
                if (tasks_.empty())
                    return;
                t = std::move(tasks_.front());
                tasks_.pop_front();
            }
            t();
        }
    }
    bool until(const std::function<bool()> &done, std::chrono::milliseconds limit = std::chrono::seconds(20))
    {
        return test::waitFor([&] { pump(); return done(); }, limit);
    }

private:
    std::mutex mutex_;
    std::deque<Task> tasks_;
};

struct Fixture {
    test::TempDir dir;
    std::string tree = dir.dir("tree"), cache = dir / "cache";
    Ui ui;
    Jobs jobs{ui.poster()};
    std::vector<VolumeState> states;
    std::shared_ptr<HelperLauncher> launcher; // outlives the service that uses it
    std::optional<IndexService> service;

    void start()
    {
        states.clear();
        service.emplace(jobs, cache, [this](const VolumeState &s) { states.push_back(s); }, launcher);
    }
    bool settled()
    {
        return ui.until([&] { return !states.empty() && !states.back().fastScanning
                                  && states.back().phase != VolumeState::Scanning; });
    }
    bool ready()
    {
        return ui.until([&] { return !states.empty() && states.back().phase == VolumeState::Ready; });
    }
    SearchResult find(Query q)
    {
        std::optional<SearchResult> out;
        service->search(std::move(q), [&](SearchResult r) { out = std::move(r); });
        CHECK(ui.until([&] { return out.has_value(); }));
        return out.value_or(SearchResult{});
    }
    size_t count(const std::string &text) { return find({.text = text}).hits.size(); }
    ListingPtr list(const std::string &path)
    {
        ListingPtr l;
        listDirectory(path, {}, [&](ListEvent e) { l = std::move(e.listing); });
        return l;
    }
};

} // namespace

TEST(service, walk_cache_and_reopen)
{
    Fixture f;
    f.dir.dir("tree/sub/inner");
    f.dir.file("tree/sub/inner/needle.txt", 300);
    f.dir.file("tree/other", 50);
    f.start();
    CHECK_EQ(f.count("needle"), 0u); // nothing is open
    f.service->open(f.tree);
    REQUIRE(f.ready());
    CHECK_EQ(f.states.front().phase, VolumeState::Scanning);
    CHECK_EQ(f.states.back().entries, 5u);
    CHECK(std::abs(f.states.back().asOfMs - nowMs()) < 60000);
    const SearchResult r = f.find({.text = "NEEDLE", .under = f.tree});
    REQUIRE(r.hits.size() == 1);
    CHECK_EQ(r.hits[0].path, joinPath(joinPath(joinPath(f.tree, "sub"), "inner"), "needle.txt"));
    f.service.reset(); // waits for the cache to be written

    f.start();
    f.service->open(f.tree);
    REQUIRE(f.ready());
    CHECK_EQ(f.states.front().phase, VolumeState::Cached);
    CHECK_EQ(f.states.front().entries, 5u);

    const size_t before = f.states.size();
    f.dir.file("tree/added later");
    f.service->rescan(f.tree);
    REQUIRE(f.ui.until([&] { return f.states.size() > before && f.states.back().phase == VolumeState::Ready; }));
    CHECK_EQ(f.count("added later"), 1u);

    f.service->clearCache();
    CHECK(f.ui.until([&] { return f.list(f.cache)->entries.empty(); }));
}

TEST(service, corrupt_cache_is_replaced)
{
    Fixture f;
    f.dir.file("tree/x");
    f.start();
    f.service->open(f.tree);
    REQUIRE(f.ready());
    REQUIRE(f.ui.until([&] { const auto l = f.list(f.cache); return l->entries.size() == 1 && l->name(0).ends_with("qtxindex"); }));
    f.service.reset();
    const std::string file = joinPath(f.cache, f.list(f.cache)->name(0));
    test::writeFile(file, "garbage");
    f.start();
    f.service->open(f.tree);
    REQUIRE(f.ready());
    CHECK_EQ(f.states.front().phase, VolumeState::Scanning);
    CHECK_EQ(f.count("x"), 1u);
}

TEST(service, missing_root_fails)
{
    Fixture f;
    f.start();
    f.service->open(f.dir / "nope");
    CHECK(f.ui.until([&] { return !f.states.empty() && f.states.back().phase == VolumeState::Failed; }));
    CHECK_EQ(f.states.back().status.err, Err::NotFound);
}

TEST(service, observed_folders_are_followed)
{
    Fixture f;
    f.dir.dir("tree/a");
    f.start();
    f.service->open(f.tree);
    REQUIRE(f.ready());
    f.dir.dir("tree/a/new/deeper");
    f.dir.file("tree/a/new/deeper/found.me", 10);
    f.dir.file("tree/a/direct.me", 10);
    f.service->observed(f.list(joinPath(f.tree, "a")));
    CHECK(f.ui.until([&] { return f.count("direct.me") == 1 && f.count("found.me") == 1; }));

    // A folder whose parents are new as well.
    f.dir.dir("tree/p/q/r");
    f.dir.file("tree/p/q/r/hidden away");
    f.dir.file("tree/p/beside");
    f.service->observed(f.list(joinPath(joinPath(joinPath(f.tree, "p"), "q"), "r")));
    CHECK(f.ui.until([&] { return f.count("hidden away") == 1 && f.count("beside") == 1; }));

    test::removeTree(joinPath(f.tree, "a"));
    f.service->observed(f.list(f.tree));
    CHECK(f.ui.until([&] { return f.count("found.me") == 0; }));
    f.service->observed(f.list(f.dir.path())); // outside every volume: ignored
}

TEST(service, sizes_and_treemap)
{
    Fixture f;
    f.dir.dir("tree/big");
    f.dir.dir("tree/small");
    f.dir.file("tree/big/one", 9000);
    f.dir.file("tree/big/two", 1000);
    f.dir.file("tree/small/three", 500);
    f.dir.file("tree/file", 2000);
    f.start();
    f.service->open(f.tree);
    REQUIRE(f.ready());

    f.dir.dir("tree/unknown");
    const ListingPtr l = f.list(f.tree);
    std::optional<std::vector<uint64_t>> sizes;
    f.service->folderSizes(l, [&](std::vector<uint64_t> s) { sizes = std::move(s); });
    REQUIRE(f.ui.until([&] { return sizes.has_value(); }));
    REQUIRE(sizes->size() == l->entries.size());
    for (uint32_t row = 0; row < sizes->size(); ++row) {
        const std::string_view name = l->name(row);
        CHECK_EQ((*sizes)[row], name == "big"     ? 10000u
                     : name == "small" ? 500u
                     : name == "file"  ? 2000u
                                       : kUnknownSize);
    }

    std::optional<std::vector<IndexService::MapNode>> map;
    f.service->treemap(f.tree, 5, [&](auto nodes) { map = std::move(nodes); });
    REQUIRE(f.ui.until([&] { return map.has_value(); }));
    REQUIRE(map->size() == 5);
    CHECK_EQ((*map)[0].name, f.tree);
    CHECK_EQ((*map)[0].bytes, 12500u);
    const char *expected[] = {"big", "one", "file", "two"};
    for (uint32_t i = 1; i < 5; ++i) {
        CHECK_EQ((*map)[i].name, expected[i - 1]);
        CHECK((*map)[i].parent < i);
        CHECK_EQ((*map)[i].parent, i == 2 || i == 4 ? 1u : 0u);
        CHECK(std::abs((*map)[i].mtimeMs - nowMs()) < 60000);
    }
    map.reset();
    f.service->treemap(f.dir / "elsewhere", 5, [&](auto nodes) { map = std::move(nodes); });
    REQUIRE(f.ui.until([&] { return map.has_value(); }));
    CHECK(map->empty());
}

TEST(service, nothing_arrives_after_cancel_or_destruction)
{
    Fixture f;
    for (int i = 0; i < 300; ++i)
        f.dir.file("tree/f" + std::to_string(i));
    f.start();
    f.service->open(f.tree);
    REQUIRE(f.ready());
    int calls = 0;
    const CancelToken t = f.service->search({.text = "f"}, [&](SearchResult) { ++calls; });
    t.cancel();
    f.service->search({.text = "f"}, [&](SearchResult) { ++calls; });
    f.service->rescan(f.tree); // destroyed in the middle of the walk
    f.service->observed(f.list(f.tree));
    f.service.reset();
    const size_t states = f.states.size();
    CHECK(f.jobs.shutdown(std::chrono::seconds(10)));
    f.ui.pump();
    CHECK_EQ(calls, 0);
    CHECK_EQ(f.states.size(), states);
}

TEST(service, changes_are_saved_when_it_closes)
{
    Fixture f;
    f.dir.file("tree/before");
    f.start();
    f.service->open(f.tree);
    REQUIRE(f.ready());
    f.dir.file("tree/after");
    f.service->observed(f.list(f.tree));
    REQUIRE(f.ui.until([&] { return f.count("after") == 1; }));
    f.service.reset();
    f.start();
    f.service->open(f.tree);
    REQUIRE(f.ready());
    REQUIRE(f.states.front().phase == VolumeState::Cached);
    CHECK_EQ(f.states.front().entries, 3u); // not only found again by the walk

    f.service->clearCache(); // and a cleared cache does not come back
    REQUIRE(f.ui.until([&] { return f.list(f.cache)->entries.empty(); }));
    f.service.reset();
    CHECK(f.list(f.cache)->entries.empty());
}

namespace {

// A tree on disk, and a volume image that differs, so that the source can be told.
struct FastFixture : Fixture {
    std::shared_ptr<test::MftImage> image = std::make_shared<test::MftImage>();
    std::shared_ptr<test::FakeLauncher> fake = std::make_shared<test::FakeLauncher>(test::serve(image));

    FastFixture()
    {
        dir.file("tree/only on disk", 10);
        image->addDir(64, test::kRootFrn, u"folder");
        image->addFile(65, test::frn(64), u"only in the mft", 300, 1700000000000);
        image->add(66, image->make(66).info(1, 0).name(test::frn(64), u"link a").name(test::frn(64), u"link b").data(50).done());
        for (uint64_t i = 0; i < 20000; ++i)
            image->addFile(100 + i, test::frn(64), toUtf16("f" + std::to_string(i)));
        image->build(volumeInfo(normalizePath(tree)).serial);
        launcher = fake;
    }
};

} // namespace

TEST(service, fast_scan)
{
    FastFixture f;
    f.start();
    f.service->open(f.tree);
    REQUIRE(f.settled());
    CHECK(f.states.back().canUseMft);
    CHECK_EQ(f.states.back().source, VolumeState::Walk);
    CHECK_EQ(f.fake->prompts, 0); // never without being asked

    f.service->fastScan(f.tree);
    // Look through all reports: the scan may have ended before this thread sees the first.
    const auto scanning = [&] { return std::ranges::find(f.states, true, &VolumeState::fastScanning); };
    REQUIRE(f.ui.until([&] { return scanning() != f.states.end(); }));
    CHECK_EQ(scanning()->phase, VolumeState::Scanning);
    CHECK_EQ(scanning()->source, VolumeState::Walk); // the old index is usable meanwhile
    REQUIRE(f.settled());
    const VolumeState s = f.states.back();
    CHECK_EQ(s.phase, VolumeState::Ready);
    CHECK_EQ(s.source, VolumeState::Mft);
    CHECK(s.fastStatus);
    CHECK_EQ(s.entries, 20005u);
    CHECK_EQ(f.fake->prompts, 1);
    CHECK_EQ(f.count("only in the mft"), 1u);
    CHECK_EQ(f.count("link"), 2u); // both names of one file
    CHECK_EQ(f.count("only on disk"), 0u);

    std::optional<std::vector<IndexService::MapNode>> map;
    f.service->treemap(f.tree, 3, [&](auto nodes) { map = std::move(nodes); });
    REQUIRE(f.ui.until([&] { return map.has_value(); }));
    REQUIRE(map->size() == 3);
    CHECK_EQ((*map)[0].bytes, 350u); // and its size once
    CHECK_EQ((*map)[2].name, "only in the mft");
    CHECK_EQ((*map)[2].mtimeMs, 1700000000000);

    // A folder that is opened afterwards is matched by its real file ids.
    auto listing = std::make_shared<DirListing>();
    listing->path = joinPath(normalizePath(f.tree), "folder");
    listing->names = "renamed";
    listing->entries.push_back({.size = 300, .allocated = 304, .fileId = test::frn(65), .mtimeMs = 1, .ctimeMs = 0, .nameOff = 0, .nameLen = 7, .attrs = 0});
    listing->complete = true;
    f.service->observed(listing);
    CHECK(f.ui.until([&] { return f.count("renamed") == 1 && f.count("only in the mft") == 0; }));

    // The cache remembers all that, and where it came from.
    f.service.reset();
    f.start();
    f.service->open(f.tree);
    REQUIRE(f.ui.until([&] { return !f.states.empty(); }));
    CHECK_EQ(f.states.front().phase, VolumeState::Cached);
    CHECK_EQ(f.states.front().source, VolumeState::Mft);
    CHECK_EQ(f.states.front().entries, 3u);
    REQUIRE(f.settled());
    CHECK_EQ(f.states.back().source, VolumeState::Walk);
}

TEST(service, fast_scan_declined)
{
    FastFixture f;
    f.fake->promptOpen = true;
    f.start();
    f.service->fastScan(f.tree); // opens it as well; the walk goes on behind the prompt
    REQUIRE(f.ui.until([&] { return f.count("only on disk") == 1; }));
    CHECK(f.states.back().fastScanning);
    f.fake->declined = true;
    f.fake->promptOpen = false;
    REQUIRE(f.settled());
    VolumeState s = f.states.back();
    CHECK_EQ(s.phase, VolumeState::Ready);
    CHECK_EQ(s.source, VolumeState::Walk);
    CHECK_EQ(s.fastStatus.err, Err::ElevationDeclined);
    CHECK(s.status);
    CHECK(s.canUseMft);

    // It is still known after a rescan, and nobody was asked again.
    const size_t before = f.states.size();
    f.service->rescan(f.tree);
    REQUIRE(f.ui.until([&] { return f.states.size() > before + 1 && f.states.back().phase == VolumeState::Ready; }));
    CHECK_EQ(f.states.back().fastStatus.err, Err::ElevationDeclined);
    CHECK_EQ(f.fake->prompts, 1);

    // The user may change their mind.
    f.fake->declined = false;
    f.service->fastScan(f.tree);
    REQUIRE(f.ui.until([&] { return f.states.back().source == VolumeState::Mft; }));
    CHECK(f.states.back().fastStatus);
}

TEST(service, fast_scan_unsupported)
{
    FastFixture f;
    f.fake->supported = false;
    f.start();
    f.service->fastScan(f.tree);
    REQUIRE(f.settled());
    CHECK(!f.states.back().canUseMft);
    CHECK_EQ(f.states.back().fastStatus.err, Err::Unsupported);
    CHECK_EQ(f.states.back().phase, VolumeState::Ready);
    CHECK_EQ(f.fake->prompts, 0);
}

TEST(service, fast_scan_helper_dies_midway)
{
    FastFixture f;
    f.fake->helper = [](std::unique_ptr<Transport> link, uint32_t pid) {
        EntriesFrame some;
        some.add({test::kRootFrn, test::kRootFrn, 0, 0, 0, kDir, ""});
        some.add({test::frn(70), test::kRootFrn, 0, 0, 0, 0, "half a scan"});
        link->write(encode(HelloMsg{pid}), std::chrono::seconds(1));
        link->write(encode(VolumeInfoMsg{4096, 1000, test::kRootFrn}), std::chrono::seconds(1));
        link->write(some.take(), std::chrono::seconds(1));
    };
    f.start();
    f.service->open(f.tree);
    REQUIRE(f.settled());
    f.service->fastScan(f.tree);
    REQUIRE(f.ui.until([&] { return !f.states.back().fastStatus; }));
    CHECK_EQ(f.states.back().fastStatus.err, Err::HelperLost);
    CHECK_EQ(f.states.back().phase, VolumeState::Ready);
    CHECK_EQ(f.states.back().entries, 2u); // the walk's index stays, untouched
    CHECK_EQ(f.count("half a scan"), 0u);
    CHECK_EQ(f.count("only on disk"), 1u);
}

TEST(service, closing_ends_a_fast_scan)
{
    for (const bool prompt : {true, false}) {
        FastFixture f;
        f.fake->promptOpen = prompt;
        f.image->onRead = [](uint64_t, std::span<std::byte>) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            return Status{};
        };
        f.start();
        f.service->fastScan(f.tree);
        REQUIRE(f.ui.until([&] { return f.fake->prompts == 1 && (prompt || f.image->reads > 1); }));
        const auto start = std::chrono::steady_clock::now();
        f.service.reset();
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(1500));
    }
}

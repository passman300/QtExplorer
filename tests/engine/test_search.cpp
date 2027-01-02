#include "test.h"

#include "core/os.h"
#include "core/utf.h"
#include "index/search.h"
#include "indexcheck.h"

#include <algorithm>
#include <atomic>
#include <set>
#include <thread>

using namespace qtx;

namespace {

Jobs &jobs()
{
    static Jobs j([](Task t) { t(); });
    return j;
}

#ifdef _WIN32
const std::string kRoot = "X:\\";
#else
const std::string kRoot = "/";
#endif

struct File {
    std::string name;
    uint64_t size = 0;
    int64_t mtimeMs = 0;
    uint16_t attrs = 0;
    uint32_t parent = 0; // position in the list + 1, 0 = root
};

IndexPtr indexOf(const std::vector<File> &files)
{
    VolumeIndex::Builder b(kRoot, 1, 4096);
    b.add({1, 1, 0, 0, 0, kDir, {}});
    for (uint32_t i = 0; i < files.size(); ++i) {
        const File &f = files[i];
        CHECK(b.add({i + 2, f.parent + 1, f.size, f.size, f.mtimeMs, f.attrs, f.name}));
    }
    return b.finish({});
}

std::vector<std::string> find(const IndexPtr &v, const Query &q)
{
    std::vector<std::string> out;
    const SearchResult r = search({&v, 1}, q, jobs(), {});
    for (const Hit &h : r.hits)
        out.push_back(h.path.substr(h.nameOff));
    return out;
}

using Names = std::vector<std::string>;

} // namespace

TEST(search, ranking)
{
    const IndexPtr v = indexOf({{"my report.txt"},
                                {"Report"},
                                {"report.pdf"},
                                {"reporting tool"},
                                {"preporter"},
                                {"AnnualReport"},
                                {"unrelated"}});
    CHECK(find(v, {.text = "report"})
          == Names({"Report", "report.pdf", "reporting tool", "AnnualReport", "my report.txt", "preporter"}));
    CHECK(find(v, {.text = "REPORT txt"}) == Names({"my report.txt"}));
    CHECK(find(v, {.text = "my report"}) == Names({"my report.txt"}));
    CHECK(find(v, {.text = "r", .limit = 2}) == Names({"Report", "report.pdf"}));
    CHECK_EQ(search({&v, 1}, {.text = "r", .limit = 2}, jobs(), {}).total, 7u);
    CHECK(find(v, {.text = ""}).empty());
    CHECK(find(v, {.text = "  "}).empty());
    CHECK(find(v, {.text = "r", .limit = 0}).empty());
}

TEST(search, filters)
{
    const IndexPtr v = indexOf({{"Dir", 0, 1000, kDir},
                                {"a.TXT", 10, 2000, 0, 1},
                                {"b.txt", 20, 3000, 0, 1},
                                {"c.md", 30, 4000, kHidden},
                                {"sub", 0, 0, kDir, 1},
                                {"d.txt", 40, 5000, 0, 5}});
    const auto sorted = [&](const Query &q) {
        Names n = find(v, q);
        std::ranges::sort(n);
        return n;
    };
    CHECK(sorted({.exts = {"txt"}}) == Names({"a.TXT", "b.txt", "d.txt"}));
    CHECK(sorted({.exts = {"MD", "nope"}}) == Names({"c.md"}));
    CHECK(sorted({.mustAttrs = kDir}) == Names({"Dir", "sub"}));
    CHECK(sorted({.notAttrs = kDir | kHidden}) == Names({"a.TXT", "b.txt", "d.txt"}));
    CHECK(sorted({.notAttrs = kDir, .minSize = 20, .maxSize = 30}) == Names({"b.txt", "c.md"}));
    CHECK(sorted({.minMtimeMs = 3000, .maxMtimeMs = 4000}) == Names({"b.txt", "c.md"}));
    CHECK(sorted({.text = "t", .under = joinPath(kRoot, "Dir")}) == Names({"a.TXT", "b.txt", "d.txt"}));
    CHECK(sorted({.text = "s", .under = joinPath(kRoot, "Dir")}) == Names({"sub"}));
    CHECK(sorted({.text = "t", .under = joinPath(kRoot, "missing")}).empty());
}

// Everything the scan does, against the obvious implementation.
TEST(search, matches_a_naive_search)
{
    std::mt19937 random(17);
    const std::vector<std::string> parts = {"a", "B", "ab", "ABA", "x", "é", "É", "日", "1", ".", "_", "-",
                                            "@", "`", "[", "{", "long part of a name", "\xff"};
    const auto word = [&](unsigned most) {
        std::string s;
        for (unsigned k = 1 + random() % most; k > 0; --k)
            s += parts[random() % parts.size()];
        return s;
    };
    for (int round = 0; round < 12; ++round) {
        std::vector<File> files;
        const size_t n = round % 3 == 2 ? 70000 : 1 + random() % 60; // several shards, or a tiny pool
        while (files.size() < n) {
            std::string name = word(6);
            if (validName(name))
                files.push_back({std::move(name)});
        }
        const IndexPtr v = indexOf(files);
        for (int k = 0; k < 40; ++k) {
            std::string text = word(3);
            if (random() % 3 == 0)
                text += " " + word(2);
            std::vector<std::string> terms;
            std::istringstream split(foldCase(text));
            for (std::string t; split >> t;)
                terms.push_back(t);
            uint64_t expected = 0;
            for (const File &f : files) {
                const std::string name = foldCase(f.name);
                expected += std::ranges::all_of(
                    terms, [&](const std::string &t) { return name.find(t) != std::string::npos; });
            }
            const SearchResult r = search({&v, 1}, {.text = text, .limit = 50}, jobs(), {});
            if (!CHECK_EQ(r.total, expected))
                test::fail(__FILE__, __LINE__, "query: " + text);
            CHECK_EQ(r.hits.size(), std::min<uint64_t>(50, expected));
        }
    }
}

TEST(search, several_volumes_and_dead_entries)
{
    const IndexPtr both[] = {indexOf({{"one match"}, {"gone match"}}), indexOf({{"match"}}), nullptr};
    const std::vector<Delta> removal{{.kind = Delta::RemoveLink, .parentFrn = 1, .name = "gone match"}};
    both[0]->apply(removal);
    const SearchResult r = search(both, {.text = "match"}, jobs(), {});
    REQUIRE(r.hits.size() == 2);
    CHECK_EQ(r.total, 2u);
    CHECK_EQ(r.hits[0].path, kRoot + "match");
    const CancelToken cancelled;
    cancelled.cancel();
    CHECK(search(both, {.text = "match"}, jobs(), cancelled).hits.empty());
}

// Readers on several threads while the writer keeps changing the index. Mostly for
// ThreadSanitizer, but every result must be consistent too.
TEST(search, while_the_index_changes)
{
    std::vector<File> files;
    for (int i = 0; i < 20000; ++i)
        files.push_back({"file " + std::to_string(i), 1});
    const IndexPtr v = indexOf(files);
    std::atomic<bool> stop{false};
    std::atomic<int> searches{0};
    std::vector<std::thread> readers;
    for (int t = 0; t < 2; ++t) {
        readers.emplace_back([&] {
            while (!stop) {
                const SearchResult r = search({&v, 1}, {.text = "file 1"}, jobs(), {});
                CHECK(r.total > 0 && !r.hits.empty());
                const VolumeIndex::Reader reader(*v);
                CHECK(reader.size(reader.root()) >= 20000);
                ++searches;
            }
        });
    }
    uint32_t record = 100000;
    for (int i = 0; i < 100 || (searches < 20 && i < 20000); ++i) {
        std::vector<Delta> batch;
        for (int k = 0; k < 20; ++k)
            batch.push_back({Delta::UpsertLink, record++ % 30000 + 100000, 1, 5, 5, 0, 0,
                             "file 1 new " + std::to_string(record % 500)});
        CHECK(v->apply(batch) != VolumeIndex::Apply::NeedsRescan);
        v->setCheckpoint({1, i});
        if (VolumeIndex::Reader(*v).count() > 60000)
            break;
    }
    test::waitFor([&] { return searches >= 4; });
    stop = true;
    for (std::thread &t : readers)
        t.join();
    test::checkInvariants(*v);
}

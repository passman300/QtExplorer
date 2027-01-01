#include "test.h"

#include "core/os.h"
#include "index/walk.h"
#include "indexcheck.h"

#include <filesystem>
#include <set>

#ifndef _WIN32
#include <unistd.h>
#endif

using namespace qtx;
using Apply = VolumeIndex::Apply;

namespace test {

std::ostream &operator<<(std::ostream &out, const Node &n)
{
    return out << "{" << n.size << "," << n.mtimeMs << "," << n.attrs << "}";
}

std::map<std::string, Node> dump(const VolumeIndex &index)
{
    std::map<std::string, Node> out;
    const VolumeIndex::Reader r(index);
    for (EntryId id = 0; id < r.count(); ++id) {
        const uint16_t attrs = r.attrs(id);
        if (!(attrs & kDead))
            out[r.path(id)] = {attrs & kDir ? 0 : r.size(id), r.mtimeMs(id), uint16_t(attrs & kStoredAttrs)};
    }
    return out;
}

void checkInvariants(const VolumeIndex &index)
{
    const VolumeIndex::Reader r(index);
    const VolumeIndex::Impl &d = IndexAccess::impl(r);
    const uint32_t n = d.count();
    std::vector<uint64_t> bytes(n);
    std::vector<uint32_t> clusters(n), listed(n);
    uint32_t dead = 0;
    REQUIRE(d.live(d.root) && d.isDir(d.root) && r.name(d.root).empty());
    for (EntryId id = 0; id < n; ++id) {
        if (id)
            REQUIRE(d.nameOff[id] > d.nameOff[id - 1]);
        if (!d.live(id)) {
            ++dead;
            continue;
        }
        if (d.isDir(id)) {
            REQUIRE(d.idOfRecord[d.record[id]] == id);
            for (EntryId c = r.firstChild(id); c != kNoEntry; c = r.nextSibling(c)) {
                REQUIRE(d.parent[c] == id);
                REQUIRE(++listed[c] == 1);
            }
        } else {
            // Exactly one link of each file is the primary, and the chain finds all.
            const EntryId primary = d.idOfRecord[d.record[id]];
            REQUIRE(d.live(primary) && !(d.attrs[primary] & kLinkAlias));
            bool found = false;
            for (EntryId l = primary; l != kNoEntry; l = d.firstChild[l]) {
                REQUIRE(d.live(l) && d.size[l] == d.size[primary]);
                REQUIRE((l == primary) == !(d.attrs[l] & kLinkAlias));
                found |= l == id;
            }
            REQUIRE(found);
        }
        if (id == d.root)
            continue;
        REQUIRE(d.live(d.parent[id]) && d.isDir(d.parent[id]));
        if (d.isDir(id) || (d.attrs[id] & kLinkAlias))
            continue;
        uint32_t steps = 0;
        for (EntryId up = d.parent[id];; up = d.parent[up]) {
            REQUIRE(++steps <= n);
            bytes[up] += d.size[id];
            clusters[up] += d.clusters[id];
            if (up == d.root)
                break;
        }
    }
    CHECK_EQ(dead, d.dead);
    for (EntryId id = 0; id < n; ++id) {
        if (!d.live(id))
            continue;
        if (id != d.root)
            REQUIRE(listed[id] == 1);
        if (d.isDir(id))
            REQUIRE(d.size[id] == bytes[id] && d.clusters[id] == clusters[id]);
    }
}

} // namespace test

namespace {

#ifdef _WIN32
const std::string kRoot = "X:\\";
#else
const std::string kRoot = "/";
#endif

std::string at(std::string_view rest) // "a/b" below the root, with native separators
{
    std::string out = kRoot + std::string(rest);
    std::ranges::replace(out, '/', kSeparator);
    return out;
}

constexpr uint64_t kTop = (5ull << 48) | 5; // like an NTFS root directory
uint64_t frn(uint32_t record, uint16_t seq = 1) { return makeFrn(record, seq); }

struct Maker {
    VolumeIndex::Builder builder{kRoot, kTop, 4096};
    Maker() { CHECK(builder.add({kTop, kTop, 0, 0, 0, kDir, "."})); }
    Maker &dir(uint32_t rec, uint64_t parent, std::string_view name)
    {
        CHECK(builder.add({frn(rec), parent, 0, 0, 1000, kDir, name}));
        return *this;
    }
    Maker &file(uint32_t rec, uint64_t parent, std::string_view name, uint64_t size)
    {
        CHECK(builder.add({frn(rec), parent, size, size, 2000, 0, name}));
        return *this;
    }
    IndexPtr finish() { return builder.finish({7, 42}); }
};

IndexPtr small()
{
    return Maker()
        .file(13, frn(12), "deep.bin", 5000) // children may come before their folders
        .dir(10, kTop, "a")
        .dir(11, kTop, "b")
        .dir(12, frn(10), "sub")
        .file(14, frn(10), "one.txt", 100)
        .file(14, frn(11), "link.txt", 100)
        .file(15, kTop, "top", 1)
        .finish();
}

uint64_t sizeOf(const VolumeIndex &v, std::string_view path)
{
    const VolumeIndex::Reader r(v);
    const EntryId id = r.find(at(path));
    return id == kNoEntry ? UINT64_MAX : r.size(id);
}

Delta upsert(uint64_t id, uint64_t parent, std::string name, uint64_t size = 0, uint16_t attrs = 0)
{
    return {Delta::UpsertLink, id, parent, size, size, 3000, attrs, std::move(name)};
}
Delta removal(uint64_t parent, std::string name) { return {.kind = Delta::RemoveLink, .parentFrn = parent, .name = std::move(name)}; }

Apply apply(VolumeIndex &v, std::vector<Delta> deltas) { return v.apply(deltas); }

} // namespace

TEST(index, builds_tree_totals_and_links)
{
    const IndexPtr v = small();
    REQUIRE(v);
    test::checkInvariants(*v);
    CHECK_EQ(sizeOf(*v, ""), 5101u);
    CHECK_EQ(sizeOf(*v, "a/sub"), 5000u);
    CHECK_EQ(sizeOf(*v, "b/link.txt"), 100u);
    CHECK_EQ(sizeOf(*v, "a") + sizeOf(*v, "b"), 5100u); // the shared file counts once
    const VolumeIndex::Reader r(*v);
    CHECK_EQ(r.allocated(r.find(at("a/sub"))), 8192u);
    CHECK_EQ(r.path(r.find(at("a/sub/deep.bin"))), at("a/sub/deep.bin"));
    CHECK_EQ(r.find(at("a/nope")), kNoEntry);
    CHECK_EQ(r.find(at("top/x")), kNoEntry);
    CHECK_EQ(r.find("elsewhere"), kNoEntry);
    CHECK_EQ(r.mtimeMs(r.find(at("top"))), 2000);
#ifdef _WIN32
    CHECK_EQ(r.find("x:/A/SUB/"), r.find(at("a/sub")));
#endif
}

TEST(index, builder_rejects_and_drops_bad_input)
{
    Maker m;
    for (const std::string_view bad : {std::string_view(""), std::string_view("."), std::string_view(".."),
                                       std::string_view("a/b"), std::string_view("a\0b", 3)})
        CHECK(!m.builder.add({frn(20), kTop, 0, 0, 0, 0, bad}));
    CHECK(!m.builder.add({frn(20), kTop, 0, 0, 0, 0, std::string(5000, 'x')}));
    CHECK(!m.builder.add({frn(20), frn(20), 0, 0, 0, kDir, "self"}));
    CHECK(!m.builder.add({(1ull << 40) | 3, kTop, 0, 0, 0, 0, "wide record"}));
    CHECK(!m.builder.add({kTop, kTop, 0, 0, 0, kDir, "second root"}));

    m.dir(10, kTop, "good").file(11, frn(10), "kept", 5);
    m.file(12, frn(99), "orphan", 1000).file(13, frn(11), "child of a file", 1000);
    m.file(14, frn(10, 2), "stale parent", 1000);
    m.dir(20, frn(21), "cycle1").dir(21, frn(20), "cycle2").file(22, frn(20), "in cycle", 1000);
    m.dir(10, kTop, "same record");
    m.file(4000000000u, kTop, "absurd record", 1000);
    // The first link is an orphan, so the second one has to carry the bytes.
    m.file(30, frn(99), "lost link", 70).file(30, frn(10), "good link", 70);
    const IndexPtr v = m.finish();
    REQUIRE(v);
    test::checkInvariants(*v);
    const auto entries = test::dump(*v);
    CHECK_EQ(entries.size(), 4u);
    CHECK(entries.contains(at("good/kept")) && entries.contains(at("good/good link")));
    CHECK_EQ(sizeOf(*v, ""), 75u);

    VolumeIndex::Builder rootless(kRoot, kTop, 4096);
    CHECK(rootless.add({frn(10), kTop, 0, 0, 0, 0, "x"}));
    CHECK(!rootless.finish({}));
}

TEST(index, very_deep_trees_are_bounded)
{
    Maker m;
    uint64_t parent = kTop;
    for (uint32_t i = 0; i < kMaxDepth + 100; ++i) {
        m.dir(100 + i, parent, "d");
        parent = frn(100 + i);
    }
    const IndexPtr v = m.finish();
    REQUIRE(v);
    CHECK_EQ(VolumeIndex::Reader(*v).liveCount(), kMaxDepth + 1);
}

TEST(index, apply_changes)
{
    const IndexPtr v = small();
    CHECK_EQ(apply(*v, {upsert(frn(20), frn(11), "new", 900)}), Apply::Ok);
    CHECK_EQ(sizeOf(*v, "b") + sizeOf(*v, "a"), 6000u);
    CHECK_EQ(apply(*v, {upsert(frn(20), frn(11), "new", 300)}), Apply::Ok); // resize
    CHECK_EQ(sizeOf(*v, ""), 5401u);
    test::checkInvariants(*v);

    // Moving a folder keeps its contents. The removal of the old name then has no effect.
    CHECK_EQ(apply(*v, {upsert(frn(12), frn(11), "moved", 0, kDir), removal(frn(10), "sub")}), Apply::Ok);
    CHECK_EQ(sizeOf(*v, "b/moved/deep.bin"), 5000u);
    CHECK_EQ(sizeOf(*v, "a/sub"), UINT64_MAX);
    test::checkInvariants(*v);

    // Removing one hard link leaves the bytes with the other, wherever it is.
    CHECK_EQ(apply(*v, {removal(frn(10), "one.txt")}), Apply::Ok);
    CHECK_EQ(sizeOf(*v, "a"), 0u);
    CHECK_EQ(sizeOf(*v, "b"), 5400u);
    test::checkInvariants(*v);

    CHECK_EQ(apply(*v, {removal(kTop, "b")}), Apply::Ok);
    CHECK_EQ(sizeOf(*v, ""), 1u);
    test::checkInvariants(*v);

    // The record was reused for something else, and a name now belongs to another file.
    CHECK_EQ(apply(*v, {upsert(frn(15, 2), kTop, "other", 8, 0)}), Apply::Ok);
    CHECK_EQ(sizeOf(*v, "top"), UINT64_MAX);
    CHECK_EQ(apply(*v, {upsert(frn(33), kTop, "other", 9, 0)}), Apply::Ok);
    CHECK_EQ(sizeOf(*v, ""), 9u);
    test::checkInvariants(*v);
}

TEST(index, apply_refuses_nonsense)
{
    const IndexPtr v = small();
    const auto before = test::dump(*v);
    CHECK_EQ(apply(*v, {upsert(frn(10), frn(12), "into itself", 0, kDir)}), Apply::NeedsRescan);
    CHECK_EQ(apply(*v, {upsert(kTop, frn(12), "root", 0, kDir)}), Apply::NeedsRescan);
    CHECK_EQ(apply(*v, {upsert(frn(50), frn(99), "no parent")}), Apply::NeedsRescan);
    CHECK_EQ(apply(*v, {upsert(frn(50), kTop, "a/b")}), Apply::NeedsRescan);
    CHECK_EQ(apply(*v, {upsert(0, kTop, "x")}), Apply::NeedsRescan);
    CHECK_EQ(apply(*v, {upsert(frn(10, 9), frn(12), "reused under itself")}), Apply::NeedsRescan);
    CHECK_EQ(apply(*v, {removal(frn(99), "x"), removal(kTop, "x")}), Apply::Ok);
    CHECK(test::dump(*v) == before);
    test::checkInvariants(*v);
}

// Random changes against a plain model. Every batch is applied twice, because a
// replay after a compaction does that too.
TEST(index, apply_random_changes)
{
    struct Model {
        struct File {
            bool dir = false;
            uint64_t size = 0;
            std::set<std::pair<uint64_t, std::string>> links;
        };
        std::map<uint64_t, File> files;
        void removeLink(uint64_t parent, const std::string &name)
        {
            for (auto it = files.begin(); it != files.end(); ++it) {
                if (!it->second.links.erase({parent, name}))
                    continue;
                if (it->second.links.empty()) {
                    const uint64_t id = it->first;
                    const bool dir = it->second.dir;
                    files.erase(it);
                    if (dir)
                        removeBelow(id);
                }
                return;
            }
        }
        void removeBelow(uint64_t parent)
        {
            std::vector<std::pair<uint64_t, std::string>> links;
            for (const auto &[id, f] : files) {
                for (const auto &l : f.links) {
                    if (l.first == parent)
                        links.push_back(l);
                }
            }
            for (const auto &[p, name] : links)
                removeLink(p, name);
        }
        bool inside(uint64_t id, uint64_t ancestor) const
        {
            for (; id != kTop; id = files.at(id).links.begin()->first) {
                if (id == ancestor)
                    return true;
            }
            return ancestor == kTop;
        }
        std::string path(uint64_t id) const
        {
            if (id == kTop)
                return "";
            const auto &[parent, name] = *files.at(id).links.begin();
            return path(parent) + "/" + name;
        }
    };

    for (unsigned seed = 0; seed < 20; ++seed) {
        std::mt19937 random(seed);
        IndexPtr v = Maker().finish();
        Model m;
        uint32_t nextRecord = 10;
        for (int step = 0; step < 150; ++step) {
            std::vector<Delta> batch;
            for (int k = 0; k < 8; ++k) {
                std::vector<uint64_t> dirs{kTop}, files;
                for (const auto &[id, f] : m.files)
                    (f.dir ? dirs : files).push_back(id);
                const uint64_t parent = dirs[random() % dirs.size()];
                const std::string name = "n" + std::to_string(random() % 12);
                const unsigned what = random() % 10;
                if (what < 3) { // delete a name, which may not exist
                    batch.push_back(removal(parent, name));
                    m.removeLink(parent, name);
                    continue;
                }
                uint64_t id = frn(nextRecord);
                bool dir = random() % 3 == 0;
                if (what < 6 && dirs.size() > 1 && dir)
                    id = dirs[1 + random() % (dirs.size() - 1)]; // move
                else if (what < 6 && !dir && !files.empty())
                    id = files[random() % files.size()]; // hard link or refresh
                else
                    ++nextRecord;
                if (dir && m.inside(parent, id))
                    continue;
                const uint64_t size = dir ? 0 : random() % 100000;
                batch.push_back(upsert(id, parent, name, size, dir ? kDir : 0));
                // The name may have belonged to a folder that holds the moved one.
                const bool same = m.files.contains(id) && m.files[id].links.contains({parent, name});
                Model::File moved = m.files.contains(id) ? m.files[id] : Model::File{};
                if (!same) {
                    if (dir)
                        m.files[id].links = {{kTop, "*in transit*"}};
                    else
                        m.files[id].links.insert({kTop, "*in transit*"});
                    m.removeLink(parent, name);
                    moved.links = m.files[id].links;
                    moved.links.erase({kTop, "*in transit*"});
                    moved.links.insert({parent, name});
                }
                moved.dir = dir;
                moved.size = size;
                m.files[id] = moved;
            }
            const Apply first = v->apply(batch);
            CHECK(first != Apply::NeedsRescan);
            if (first == Apply::NeedsCompaction || random() % 20 == 0)
                v = v->compacted();
        }
        test::checkInvariants(*v);
        std::map<std::string, uint64_t> expected, actual;
        for (const auto &[id, f] : m.files) {
            for (const auto &[parent, name] : f.links)
                expected[at(m.path(parent).substr(m.path(parent).empty() ? 0 : 1)
                            + (parent == kTop ? "" : "/") + name)] = f.size;
        }
        for (const auto &[path, node] : test::dump(*v)) {
            if (path != kRoot)
                actual[path] = node.size;
        }
        CHECK(actual == expected);
        const auto packed = v->compacted();
        test::checkInvariants(*packed);
        CHECK(test::dump(*packed) == test::dump(*v));
        CHECK_EQ(VolumeIndex::Reader(*packed).liveCount(), VolumeIndex::Reader(*packed).count());
    }
}

TEST(index, bursts_and_compaction)
{
    IndexPtr v = small();
    std::vector<Delta> burst;
    for (uint32_t i = 0; i < 100000; ++i)
        burst.push_back(upsert(frn(1000 + i), frn(11), "f" + std::to_string(i), 1));
    CHECK_EQ(v->apply(burst), Apply::NeedsCompaction); // more than the slack
    v = v->compacted(burst.size(), burst.size() * 8);
    CHECK_EQ(v->apply(burst), Apply::Ok);
    CHECK_EQ(sizeOf(*v, "b") + sizeOf(*v, "a"), 105100u);
    for (Delta &d : burst)
        d.kind = Delta::RemoveLink;
    CHECK_EQ(v->apply(burst), Apply::NeedsCompaction); // mostly dead now
    test::checkInvariants(*v);
    v = v->compacted();
    test::checkInvariants(*v);
    CHECK(test::dump(*v) == test::dump(*small()));
}

// ------------------------------------------------------------------- reconcile

namespace {

std::shared_ptr<DirListing> listingFor(const std::string &path)
{
    auto l = std::make_shared<DirListing>();
    l->path = path;
    l->complete = true;
    return l;
}
void put(DirListing &l, std::string_view name, uint64_t size, uint16_t attrs = 0, uint64_t id = 0,
         int64_t mtimeMs = 2000)
{
    l.entries.push_back({size, size, id, mtimeMs, 0, uint32_t(l.names.size()), uint16_t(name.size()), attrs});
    l.names += name;
}

} // namespace

TEST(index, reconcile_with_real_ids)
{
    const IndexPtr v = small();
    const auto l = listingFor(at("a"));
    put(*l, "renamed", 0, kDir, frn(12));      // was "sub", so its contents must stay
    put(*l, "one.txt", 250, 0, frn(14));       // grew
    put(*l, "fresh", 7, 0, frn(70));
    put(*l, "fresh dir", 0, kDir, frn(71));
    std::vector<std::string> newDirs;
    CHECK_EQ(v->reconcile(*l, &newDirs), Apply::Ok);
    test::checkInvariants(*v);
    CHECK_EQ(sizeOf(*v, "a/renamed/deep.bin"), 5000u);
    CHECK_EQ(sizeOf(*v, "a/sub"), UINT64_MAX);
    CHECK_EQ(sizeOf(*v, "b/link.txt"), 250u); // the other link of the same file
    CHECK_EQ(sizeOf(*v, ""), 5258u);
    CHECK(newDirs == std::vector<std::string>{at("a/fresh dir")});

    // The same name, but another file.
    const auto l2 = listingFor(at("a"));
    put(*l2, "fresh", 9, 0, frn(80));
    CHECK_EQ(v->reconcile(*l2), Apply::Ok);
    test::checkInvariants(*v);
    CHECK_EQ(sizeOf(*v, ""), 260u);

    const auto incomplete = listingFor(at("a"));
    incomplete->complete = false;
    CHECK_EQ(v->reconcile(*incomplete), Apply::Ok);
    CHECK_EQ(sizeOf(*v, "a/fresh"), 9u);
    CHECK_EQ(v->reconcile(*listingFor(at("nowhere"))), Apply::NeedsRescan);
}

TEST(index, reconcile_random_listings)
{
    for (unsigned seed = 0; seed < 30; ++seed) {
        std::mt19937 random(seed);
        VolumeIndex::Builder b(kRoot, 1, 4096); // synthetic ids
        CHECK(b.add({1, 1, 0, 0, 0, kDir, {}}));
        IndexPtr v = b.finish({});
        std::map<std::string, test::Node> expected{{kRoot, {0, 0, kDir}}};
        for (int round = 0; round < 15; ++round) {
            std::vector<std::string> dirs;
            for (const auto &[path, node] : expected) {
                if (node.attrs & kDir)
                    dirs.push_back(path);
            }
            const std::string dir = dirs[random() % dirs.size()];
            const auto l = listingFor(dir);
            std::map<std::string, test::Node> now;
            for (int i = 0; i < 20; ++i) {
                if (random() % 3 == 0)
                    continue;
                const std::string name = "n" + std::to_string(i);
                const bool isDir = random() % 4 == 0;
                const test::Node node{isDir ? 0 : random() % 5 * 1000, int64_t(random() % 3) * 1000,
                                      uint16_t(isDir ? kDir : 0)};
                put(*l, name, node.size, node.attrs, 0, node.mtimeMs);
                now[joinPath(dir, name)] = node;
            }
            CHECK_EQ(v->reconcile(*l), Apply::Ok);
            // Keep what lies below folders that were there before and still are.
            std::erase_if(expected, [&](const auto &item) {
                const std::string prefix = joinPath(dir, "");
                if (item.first.size() <= prefix.size() || !item.first.starts_with(prefix))
                    return false;
                const std::string child = item.first.substr(0, item.first.find(kSeparator, prefix.size()));
                const auto it = now.find(child);
                return it == now.end() || !(it->second.attrs & kDir) || !(expected[child].attrs & kDir);
            });
            for (const auto &[path, node] : now)
                expected[path] = node;
            test::checkInvariants(*v);
            CHECK(test::dump(*v) == expected);
        }
    }
}

TEST(index, reconcile_a_huge_folder)
{
    VolumeIndex::Builder b(kRoot, 1, 4096);
    b.add({1, 1, 0, 0, 0, kDir, {}});
    IndexPtr v = b.finish({});
    const auto l = listingFor(kRoot);
    for (int i = 0; i < 90000; ++i)
        put(*l, "f" + std::to_string(i), 1);
    CHECK_EQ(v->reconcile(*l), Apply::NeedsCompaction);
    v = v->compacted(l->entries.size(), l->names.size() + l->entries.size());
    CHECK_EQ(v->reconcile(*l), Apply::Ok);
    CHECK_EQ(sizeOf(*v, ""), 90000u);
    test::checkInvariants(*v);
}

// ------------------------------------------------------------------------ walk

TEST(index, walk_matches_the_disk)
{
    const test::TempDir dir;
    std::map<std::string, uint64_t> expected;
    std::mt19937 random(9);
    std::vector<std::string> dirs{""};
    for (int i = 0; i < 60; ++i) {
        const std::string &parent = dirs[random() % dirs.size()];
        const std::string name = (parent.empty() ? "" : parent + kSeparator) + "d" + std::to_string(i);
        dirs.push_back(name);
        dir.dir(name);
        expected[dir / name] = 0;
    }
    for (int i = 0; i < 400; ++i) {
        const std::string &parent = dirs[random() % dirs.size()];
        const std::string name = (parent.empty() ? "" : parent + kSeparator) + "ф" + std::to_string(i);
        const uint64_t size = random() % 3000;
        dir.file(name, size);
        expected[dir / name] = size;
    }
    uint64_t total = 0;
    for (const auto &[path, size] : expected)
        total += size;
#ifndef _WIN32
    const std::string original = dir.file("original", 1000);
    REQUIRE(link(original.c_str(), (dir / "d0/other link").c_str()) == 0);
    REQUIRE(symlink(dir.path().c_str(), (dir / "loop").c_str()) == 0);
    total += 1000;
#endif
    for (const unsigned threads : {1u, 4u}) {
        const WalkResult w = walkTree(dir.path(), {.threads = threads}, {});
        REQUIRE(w.index && w.status);
        test::checkInvariants(*w.index);
        const auto found = test::dump(*w.index);
        for (const auto &[path, size] : expected) {
            REQUIRE(found.contains(path));
            CHECK_EQ(found.at(path).size, size);
        }
#ifndef _WIN32
        CHECK(!found.contains(dir / "loop/d0"));
        CHECK_EQ(found.at(dir / "d0/other link").size, 1000u);
#endif
        const VolumeIndex::Reader r(*w.index);
        CHECK_EQ(r.size(r.root()), total);
        CHECK_EQ(r.path(r.root()), dir.path());
    }
}

TEST(index, walk_failures)
{
    const test::TempDir dir;
    const WalkResult missing = walkTree(dir / "nope", {}, {});
    CHECK(!missing.index);
    CHECK_EQ(missing.status.err, Err::NotFound);
    const CancelToken cancelled;
    cancelled.cancel();
    const WalkResult w = walkTree(dir.path(), {.background = true}, cancelled);
    CHECK(!w.index);
    CHECK_EQ(w.status.err, Err::Cancelled);
    const WalkResult empty = walkTree(dir.path(), {}, {});
    REQUIRE(empty.index);
    CHECK_EQ(VolumeIndex::Reader(*empty.index).count(), 1u);
}

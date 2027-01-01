#include "test.h"

#include "core/os.h"
#include "indexcheck.h"

using namespace qtx;

namespace {

// Offsets in the file format, which these tests know on purpose.
constexpr size_t kHeader = 64, kCountAt = 20, kRootAt = 24, kPathBytesAt = 28, kPoolBytesAt = 32,
                 kChecksumAt = 56;

#ifdef _WIN32
const std::string kRoot = "X:\\data";
#else
const std::string kRoot = "/data";
#endif

IndexPtr sample(uint32_t files)
{
    std::mt19937 random(11);
    VolumeIndex::Builder b(kRoot, 1, 4096);
    b.add({1, 1, 0, 0, 0, kDir, {}});
    uint32_t dirs = 1;
    for (uint32_t i = 2; i < files + 2; ++i) {
        const bool dir = random() % 5 == 0;
        b.add({i, 1 + random() % dirs, random() % 9999, 4096, 1000 * int64_t(random() % 1000),
               uint16_t(dir ? kDir : 0), (dir ? "folder " : "datei ä ") + std::to_string(i)});
        if (dir && i == dirs + 1)
            ++dirs;
    }
    return b.finish({0x1234, 99});
}

template <typename T>
T get(const std::string &s, size_t at)
{
    T v;
    std::memcpy(&v, s.data() + at, sizeof v);
    return v;
}
template <typename T>
void set(std::string &s, size_t at, T v)
{
    std::memcpy(s.data() + at, &v, sizeof v);
}

// Gives tampered bytes a valid checksum, so that they reach the checks behind it.
void reseal(std::string &s)
{
    set<uint64_t>(s, kChecksumAt, 0);
    const uint64_t n = get<uint32_t>(s, kCountAt);
    const size_t sizes[] = {get<uint32_t>(s, kPathBytesAt), n * 8, n * 4, n * 4, n * 4, n * 4, n * 2, n * 2,
                            get<uint64_t>(s, kPoolBytesAt)};
    uint64_t sum = cacheChecksum(s.data(), kHeader, 0);
    size_t at = kHeader;
    for (const size_t bytes : sizes) {
        if (bytes > s.size() - at)
            return;
        sum = cacheChecksum(s.data() + at, bytes, sum);
        at += bytes;
    }
    set(s, kChecksumAt, sum);
}

struct Cache {
    test::TempDir dir;
    std::string file = dir / "index";
    IndexPtr load(const std::string &bytes, Status *status = nullptr) const
    {
        test::writeFile(file, bytes);
        Status s;
        IndexPtr v = VolumeIndex::load(file, s);
        CHECK_EQ(bool(v), bool(s));
        if (status)
            *status = s;
        return v;
    }
};

} // namespace

TEST(cache, round_trip)
{
    const Cache cache;
    const IndexPtr v = sample(5000);
    REQUIRE(v->save(cache.file));
    Status status;
    const IndexPtr back = VolumeIndex::load(cache.file, status);
    REQUIRE(back && status);
    test::checkInvariants(*back);
    CHECK(test::dump(*back) == test::dump(*v));
    CHECK_EQ(back->checkpoint().volumeSerial, 0x1234u);
    CHECK_EQ(back->checkpoint().takenMs, 99);
    CHECK_EQ(back->rootPath(), kRoot);

    // Dead entries are left out, and saving replaces the file.
    const std::vector<Delta> gone{{.kind = Delta::RemoveLink, .parentFrn = 1, .name = "folder 2"},
                                  {.kind = Delta::RemoveLink, .parentFrn = 1, .name = "datei ä 2"}};
    CHECK_EQ(v->apply(gone), VolumeIndex::Apply::Ok);
    REQUIRE(v->save(cache.file));
    const IndexPtr second = VolumeIndex::load(cache.file, status);
    REQUIRE(second);
    CHECK_EQ(VolumeIndex::Reader(*second).count(), VolumeIndex::Reader(*v).liveCount());
    CHECK(test::dump(*second) == test::dump(*v));

    CHECK(!VolumeIndex::load(cache.dir / "none", status));
    CHECK_EQ(status.err, Err::NotFound);
    CHECK(!v->save(cache.dir / "no such folder/index"));
}

TEST(cache, hard_links_survive)
{
    const Cache cache;
    VolumeIndex::Builder b(kRoot, 1, 4096);
    b.add({1, 1, 0, 0, 0, kDir, {}});
    b.add({2, 1, 700, 700, 0, 0, "a"});
    b.add({2, 1, 700, 700, 0, 0, "b"});
    const IndexPtr v = b.finish({});
    REQUIRE(v->save(cache.file));
    Status status;
    const IndexPtr back = VolumeIndex::load(cache.file, status);
    REQUIRE(back);
    test::checkInvariants(*back);
    const VolumeIndex::Reader r(*back);
    CHECK_EQ(r.size(r.root()), 700u);
}

TEST(cache, truncated_files_are_rejected)
{
    const Cache cache;
    REQUIRE(sample(40)->save(cache.file));
    const std::string good = test::readFile(cache.file);
    REQUIRE(cache.load(good));
    for (size_t n = 0; n < good.size(); ++n) {
        Status status;
        REQUIRE(!cache.load(good.substr(0, n), &status));
        CHECK_EQ(status.err, Err::Corrupt);
    }
    CHECK(!cache.load(good + "x"));
}

TEST(cache, every_flipped_bit_is_detected)
{
    const Cache cache;
    REQUIRE(sample(12)->save(cache.file));
    const std::string good = test::readFile(cache.file);
    for (size_t bit = 0; bit < good.size() * 8; ++bit) {
        std::string bad = good;
        bad[bit / 8] = static_cast<char>(bad[bit / 8] ^ (1 << (bit % 8)));
        REQUIRE(!cache.load(bad));
    }
}

TEST(cache, resealed_garbage_never_breaks_the_index)
{
    const Cache cache;
    REQUIRE(sample(40)->save(cache.file));
    const std::string good = test::readFile(cache.file);
    std::mt19937 random(21);
    int accepted = 0;
    for (int i = 0; i < 4000; ++i) {
        std::string bad = good;
        for (unsigned k = 0; k <= random() % 4; ++k) {
            const size_t at = random() % bad.size();
            bad[at] = static_cast<char>(random() % 2 ? random() : bad[at] ^ (1 << (random() % 8)));
        }
        reseal(bad);
        if (const IndexPtr v = cache.load(bad)) { // harmless changes, like another size
            ++accepted;
            test::checkInvariants(*v);
            test::dump(*v);
        }
    }
    CHECK(accepted > 0 && accepted < 4000);
}

TEST(cache, targeted_damage_is_rejected)
{
    const Cache cache;
    VolumeIndex::Builder b(kRoot, 1, 4096);
    b.add({1, 1, 0, 0, 0, kDir, {}});
    b.add({2, 1, 0, 0, 0, kDir, "aaaa"});
    b.add({3, 2, 0, 0, 0, kDir, "bbbb"});
    b.add({4, 3, 10, 10, 0, 0, "cccc"});
    REQUIRE(b.finish({})->save(cache.file));
    const std::string good = test::readFile(cache.file);
    constexpr size_t n = 4;
    const size_t sizes = kHeader + kRoot.size(), parents = sizes + n * 8, records = parents + n * 12,
                 seqs = records + n * 4, attrs = seqs + n * 2, pool = attrs + n * 2;

    const auto accepts = [&](const std::function<void(std::string &)> &change) {
        std::string bytes = good;
        change(bytes);
        reseal(bytes);
        const IndexPtr v = cache.load(bytes);
        if (v)
            test::checkInvariants(*v);
        return bool(v);
    };
    const auto put32 = [&](size_t at, uint32_t v) {
        return accepts([&](std::string &s) { set<uint32_t>(s, at, v); });
    };
    CHECK(accepts([](std::string &) {}));
    CHECK(!put32(parents + 4, 1));            // its own parent
    CHECK(!put32(parents + 4, 2));            // cycle of two folders
    CHECK(!put32(parents + 4, 3));            // inside a file
    CHECK(!put32(parents + 12, 4));           // no such entry
    CHECK(!put32(parents + 12, UINT32_MAX));  // no parent
    CHECK(!put32(records + 4, 3));            // two folders with one record
    CHECK(!put32(records + 4, UINT32_MAX));   // would need a huge table
    CHECK(!put32(kRootAt, 3));                // root is a file
    CHECK(!put32(kRootAt, 1));                // root has a name
    CHECK(!put32(kCountAt, UINT32_MAX));
    CHECK(!put32(16, 0));                     // no cluster size
    CHECK(!put32(8, 99));                     // another version
    const auto poolBytes = [&](size_t at, char c) {
        return accepts([&](std::string &s) { s[pool + at] = c; });
    };
    CHECK(poolBytes(1, 'X'));
    CHECK(!poolBytes(0, 'x'));                // the root gets a name
    CHECK(!poolBytes(2, '\0'));               // one name too many
    CHECK(!poolBytes(5, 'x'));                // one too few
    CHECK(!poolBytes(2, kSeparator));
    CHECK(!poolBytes(15, 'x'));               // no terminator at the end
    CHECK(!accepts([&](std::string &s) { set<uint16_t>(s, attrs + 2, kDir | kDead); }));
    CHECK(!accepts([&](std::string &s) { set<uint16_t>(s, attrs + 2, 0); }));
    CHECK(!accepts([&](std::string &s) { s.replace(pool + 1, 5, std::string("..\0b\0", 5)); }));
}

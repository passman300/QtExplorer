#include "indexcheck.h"
#include "test.h"
#include "test_ntfs_image.h"

#include "core/os.h"
#include "core/utf.h"
#include "ntfs/mftrecord.h"

#include <mutex>
#include <set>

using namespace qtx;
using test::Buf;
using test::frn;
using test::kRootFrn;
using test::MftImage;
using test::RecordMaker;

namespace {

#ifdef _WIN32
const std::string kTop = "T:\\";
#else
const std::string kTop = "/";
#endif
std::string at(std::string_view path)
{
    std::string out = kTop;
    for (const char c : path)
        out.push_back(c == '/' ? kSeparator : c);
    return out;
}

struct Scan {
    Status status;
    MftScanStats stats;
    IndexPtr index;
    bool allAccepted = true;
};

Scan scan(const VolumeSource &source, unsigned threads = 3, size_t chunk = 4096, const CancelToken &token = {})
{
    const MftScanOptions options{.threads = threads, .chunkBytes = chunk};
    std::vector<VolumeIndex::Builder> builders;
    for (unsigned i = 0; i < mftScanThreads(options); ++i)
        builders.emplace_back(kTop, kRootFrn, 4096);
    std::atomic<bool> accepted{true};
    Scan s;
    s.status = scanMft(source, options, token, [&](unsigned worker, const RawEntry &e) {
        if (!builders[worker].add(e))
            accepted = false;
    }, &s.stats);
    s.allAccepted = accepted;
    for (size_t i = 1; i < builders.size(); ++i)
        builders[0].merge(std::move(builders[i]));
    if (s.status)
        s.index = builders[0].finish({1, 2});
    return s;
}

std::set<std::string> names(const MftRecord &r)
{
    std::set<std::string> out;
    for (const MftLink &l : r.links)
        out.insert(toWtf8(l.name));
    return out;
}

} // namespace

TEST(ntfs, record_fields)
{
    Buf b = RecordMaker(77, 9, 1)
                .info(1700000000123, 0x1 | 0x2 | 0x4)
                .name(kRootFrn, u"LONGNA~1.TXT", RecordMaker::Dos)
                .name(kRootFrn, u"Long name \xD83D\xDE00 \xD800.txt", RecordMaker::Win32)
                .name(frn(40), u"second link", RecordMaker::Posix)
                .name(frn(41), u"SHORT", RecordMaker::Both)
                .resident(0x80, Buf(50), true) // an alternate stream does not count
                .data(13)
                .done();
    MftRecord r;
    REQUIRE(parseMftRecord(b, 77, r));
    CHECK_EQ(r.frn, frn(77, 9));
    CHECK_EQ(r.baseFrn, 0u);
    CHECK(!r.isDir && !r.hasList && r.hasInfo && r.hasSize);
    CHECK_EQ(r.size, 13u);
    CHECK_EQ(r.allocated, 16u);
    CHECK_EQ(r.mtimeMs, 1700000000123);
    CHECK_EQ(mftAttrs(r), kReadOnly | kHidden | kSystem);
    CHECK(names(r) == (std::set<std::string>{"Long name \xF0\x9F\x98\x80 \xED\xA0\x80.txt", "second link", "SHORT"}));
    CHECK_EQ(r.links[1].parentFrn, frn(40));

    // Non-resident data, plain and compressed, and a part that does not start at 0.
    b = RecordMaker(1, 1, 1).runs(100000, 102400, {{50, 25}}).done();
    REQUIRE(parseMftRecord(b, 1, r));
    CHECK_EQ(r.size, 100000u);
    CHECK_EQ(r.allocated, 102400u);
    CHECK(r.links.empty());
    b = RecordMaker(1, 1, 1).runs(100000, 131072, {{50, 4}, {0, 28, true}}, 0, 1, 16384).done();
    REQUIRE(parseMftRecord(b, 1, r));
    CHECK_EQ(r.allocated, 16384u);
    b = RecordMaker(1, 1, 1, frn(70)).runs(1, 1, {{50, 4}}, 25).done();
    REQUIRE(parseMftRecord(b, 1, r));
    CHECK(!r.hasSize);
    CHECK_EQ(r.baseFrn, frn(70));
}

TEST(ntfs, reparse_rule_is_the_one_of_the_directory_reader)
{
    const auto attrs = [](uint32_t winAttrs, uint32_t tag, bool hasTag = true) {
        RecordMaker m(9, 1, 3);
        m.info(0, winAttrs);
        if (hasTag)
            m.reparse(tag);
        Buf b = m.done();
        MftRecord r;
        CHECK(parseMftRecord(b, 9, r));
        return mftAttrs(r);
    };
    CHECK_EQ(attrs(0x400, 0xA000000C), kDir | kReparse); // symlink
    CHECK_EQ(attrs(0x400, 0xA0000003), kDir | kReparse); // junction
    CHECK_EQ(attrs(0x400, 0, false), kDir | kReparse);   // unknown
    CHECK_EQ(attrs(0x400, 0x9000301A), kDir);            // OneDrive folder
    CHECK_EQ(attrs(0x400 | 0x1000, 0x9000301A), kDir | kCloudOnly);
    CHECK_EQ(attrs(0x400000, 0, false), kDir | kCloudOnly);
    CHECK_EQ(attrs(0x40000, 0, false), kDir); // has extended attributes
}

TEST(ntfs, torn_and_malformed_records_are_rejected)
{
    const Buf good = RecordMaker(7, 1, 1).info(1, 0).name(kRootFrn, u"n").data(700).done();
    MftRecord r;
    const auto parse = [&](const std::function<void(Buf &)> &change, uint64_t number = 7) {
        Buf b = good;
        change(b);
        return parseMftRecord(b, number, r);
    };
    CHECK(parse([](Buf &) {}));
    CHECK(!parse([](Buf &) {}, 8)); // another record than expected
    for (const size_t stripe : {510, 1022}) { // one sector of the write is missing
        CHECK(!parse([&](Buf &b) { test::poke<uint16_t>(b, stripe, 0xBEEE); }));
        CHECK(r.torn);
    }
    CHECK(!parse([](Buf &b) { std::memcpy(b.data(), "BAAD", 4); }));
    CHECK(!r.torn);
    CHECK(!parse([](Buf &b) { test::poke<uint16_t>(b, 0x16, 0); })); // not in use
    CHECK(!r.torn);
    CHECK(!parse([](Buf &b) { test::poke<uint16_t>(b, 4, 0x3F0); }));  // update sequence outside
    CHECK(!parse([](Buf &b) { test::poke<uint16_t>(b, 6, 2); }));      // covers half the record
    CHECK(!parse([](Buf &b) { test::poke<uint16_t>(b, 0x14, 0x49); })); // misaligned attributes
    CHECK(!parse([](Buf &b) { test::poke<uint16_t>(b, 0x14, 0xFFF8); }));
    CHECK(!parse([](Buf &b) { test::poke<uint32_t>(b, 0x18, 1032); })); // more used than there is
    CHECK(!parse([](Buf &b) { test::poke<uint32_t>(b, 0x18, 0x50); })); // no end marker
    CHECK(!parse([](Buf &b) { test::poke<uint32_t>(b, 0x4C, 0); }));    // endless attribute
    CHECK(!parse([](Buf &b) { test::poke<uint32_t>(b, 0x4C, 0xFFFFFFF8); }));
    CHECK(!parse([](Buf &b) { test::poke<uint32_t>(b, 0x58, 0xFFFFFFF0); })); // value outside
    CHECK(!parse([](Buf &b) { test::poke<uint16_t>(b, 0x5C, 0xFFF0); }));
    const size_t name = 0x48 + 0x60 + 0x18;
    CHECK(!parse([&](Buf &b) { test::poke<uint8_t>(b, name + 0x40, 200); })); // longer than the value
    Buf tiny(100);
    CHECK(!parseMftRecord(tiny, 7, r));
}

TEST(ntfs, run_lists)
{
    std::vector<MftExtent> runs;
    REQUIRE(decodeRuns(test::runBytes({{1000, 5}, {-900, 300}, {0, 16, true}, {70000, 1}, {-70100, 2}}), 10, runs));
    const uint64_t expected[][3] = {
        {10, 1000, 5}, {15, 100, 300}, {315, MftExtent::kSparse, 16}, {331, 70100, 1}, {332, 0, 2}};
    REQUIRE(runs.size() == 5);
    for (size_t i = 0; i < 5; ++i) {
        CHECK_EQ(runs[i].vcn, expected[i][0]);
        CHECK_EQ(runs[i].lcn, expected[i][1]);
        CHECK_EQ(runs[i].clusters, expected[i][2]);
    }
    const auto decodes = [](std::initializer_list<int> bytes) {
        Buf b;
        for (const int v : bytes)
            b.push_back(static_cast<std::byte>(v));
        std::vector<MftExtent> out;
        return decodeRuns(b, 0, out);
    };
    CHECK(decodes({0}));
    CHECK(!decodes({}));                    // no terminator
    CHECK(!decodes({0x11, 1, 1}));          // neither here
    CHECK(!decodes({0x11, 1}));             // cut off
    CHECK(!decodes({0x10, 1, 0}));          // no length
    CHECK(!decodes({0x11, 0, 1, 0}));       // zero length
    CHECK(!decodes({0x19, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0})); // 9-byte length
    CHECK(!decodes({0x11, 1, 0xFF, 0}));    // before the start of the disk
    CHECK(!decodes({0x18, 255, 255, 255, 255, 255, 255, 255, 127, 1, 0})); // beyond any disk
}

TEST(ntfs, scan_a_volume)
{
    MftImage image;
    image.addDir(30, kRootFrn, u"docs");
    image.addDir(31, frn(30), u"deep");
    image.addFile(32, frn(31), u"a.txt", 100);
    // Two names in different folders, one size.
    image.add(33, image.make(33).info(7000, 0).name(frn(30), u"one").name(kRootFrn, u"two").name(
                          kRootFrn, u"TWO~1", RecordMaker::Dos).runs(9000, 12288, {{5, 3}}).done());
    // A junction: listed, not followed. A cloud folder is a folder.
    image.add(34, image.make(34, 1, 3).info(5000, 0x400).name(kRootFrn, u"link").reparse(0xA0000003).done());
    image.add(35, image.make(35, 1, 3).info(5000, 0x400).name(kRootFrn, u"OneDrive").reparse(0x9000101A).done());
    image.addFile(36, frn(35), u"in the cloud", 1);
    // Left out: the parent is gone (an older sequence number), deleted, without a name,
    // NTFS's own files and what is in $Extend.
    image.addFile(37, frn(30, 9), u"orphan", 1);
    image.add(38, image.make(38, 1, 0).info(1, 0).name(kRootFrn, u"deleted").data(5).done());
    image.add(39, image.make(39).info(1, 0).data(5).done());
    image.add(6, image.make(6).info(1, 6).name(kRootFrn, u"$Bitmap").data(5).done());
    image.addDir(11, kRootFrn, u"$Extend");
    image.addFile(40, frn(11), u"$UsnJrnl", 700);
    // Names that no path can hold.
    image.addFile(41, kRootFrn, u"..", 1);
    image.addFile(42, kRootFrn, std::u16string_view(u"a\0b", 3), 1);
    image.addFile(43, kRootFrn, u"a/b", 1);
    image.addFile(44, kRootFrn, u"a\\b", 1);
    image.addDir(45, frn(45), u"its own parent");
    image.build(1);

    const Scan s = scan(image);
    REQUIRE(s.status);
    REQUIRE(s.index);
    CHECK(s.allAccepted);
    CHECK_EQ(s.stats.records, 46u);
    test::checkInvariants(*s.index);
    const auto got = test::dump(*s.index);
    const std::map<std::string, test::Node> expected = {
        {at(""), {0, 1000, kDir}}, // the root's own hidden and system bits are checked below
        {at("docs"), {0, 5000, kDir}},
        {at("docs/deep"), {0, 5000, kDir}},
        {at("docs/deep/a.txt"), {100, 5000, 0}},
        {at("docs/one"), {9000, 7000, 0}},
        {at("two"), {9000, 7000, 0}},
        {at("link"), {0, 5000, kDir | kReparse}},
        {at("OneDrive"), {0, 5000, kDir}},
        {at("OneDrive/in the cloud"), {1, 5000, 0}},
    };
    CHECK_EQ(got.size(), expected.size());
    for (const auto &[path, node] : expected) {
        const auto it = got.find(path);
        if (it == got.end())
            test::fail(__FILE__, __LINE__, "missing " + path);
        else if (path != at(""))
            CHECK_EQ(it->second, node);
    }
    const VolumeIndex::Reader reader(*s.index);
    CHECK_EQ(reader.attrs(reader.root()), kDir | kHidden | kSystem);
    CHECK_EQ(reader.size(reader.root()), 9101u); // the linked file once
}

TEST(ntfs, extension_records)
{
    MftImage image;
    // Everything but the first name is elsewhere, before and after the base record.
    image.add(50, image.make(50, 3).info(7000, 0).list().name(kRootFrn, u"base name").done());
    image.add(49, image.make(49, 1, 1, frn(50, 3)).name(kRootFrn, u"early").runs(1 << 20, 1 << 20, {{9, 256}}).done());
    image.add(90, image.make(90, 1, 1, frn(50, 3)).name(kRootFrn, u"late").name(kRootFrn, u"LATE~1", RecordMaker::Dos).done());
    image.add(91, image.make(91, 1, 1, frn(50, 3)).runs(0, 0, {{9, 256}}, 256).done());
    // Of an earlier life of record 50, and of a record that is not there.
    image.add(92, image.make(92, 1, 1, frn(50, 2)).name(kRootFrn, u"stale").done());
    image.add(93, image.make(93, 1, 1, frn(94)).name(kRootFrn, u"baseless").done());
    // A junction whose tag did not fit, and a cloud file whose tag did not either.
    image.add(60, image.make(60, 1, 3).info(5000, 0x400).list().name(kRootFrn, u"junction").done());
    image.add(61, image.make(61, 1, 1, frn(60)).reparse(0xA0000003).done());
    image.add(62, image.make(62, 1, 3).info(5000, 0x400).list().name(kRootFrn, u"cloud").done());
    image.add(63, image.make(63, 1, 1, frn(62)).reparse(0x9000001A).done());
    image.build(1);
    for (const unsigned threads : {1u, 4u}) {
        const Scan s = scan(image, threads, threads == 1 ? 1 << 20 : 1);
        REQUIRE(s.status && s.index);
        CHECK(s.allAccepted);
        test::checkInvariants(*s.index);
        const auto got = test::dump(*s.index);
        CHECK_EQ(got.size(), 6u);
        for (const char *name : {"base name", "early", "late"}) {
            REQUIRE(got.contains(at(name)));
            CHECK_EQ(got.at(at(name)), (test::Node{1 << 20, 7000, 0}));
        }
        CHECK_EQ(got.at(at("junction")).attrs, kDir | kReparse);
        CHECK_EQ(got.at(at("cloud")).attrs, kDir);
        const VolumeIndex::Reader reader(*s.index);
        CHECK_EQ(reader.size(reader.root()), 1u << 20);
    }
}

TEST(ntfs, geometry_and_fragmentation)
{
    const auto fill = [](MftImage &image, uint64_t count) {
        for (uint64_t i = 0; i < count; ++i)
            image.addFile(100 + i, kRootFrn, toUtf16("f" + std::to_string(i)), 1);
    };
    struct Shape {
        uint32_t sector, cluster, record;
    };
    for (const Shape g : {Shape{512, 512, 1024}, {512, 4096, 1024}, {4096, 4096, 4096}, {4096, 4096, 1024},
                          {512, 65536, 1024}, {512, 1024, 4096}}) {
        for (const auto spread : {MftImage::Spread::InRecord, MftImage::Spread::ResidentList, MftImage::Spread::OuterList}) {
            MftImage image({.sectorBytes = g.sector, .clusterBytes = g.cluster, .recordBytes = g.record});
            fill(image, 300);
            // Records 20 and 21 must be in the part of the MFT that record 0 maps by itself.
            image.build(1, g.cluster == 512 ? 41 : g.cluster == 1024 ? 43 : 5, spread);
            const Scan s = scan(image, 3, 8192);
            CHECK(s.status);
            CHECK(s.index && test::dump(*s.index).size() == 301);
        }
    }

    // Run lists that lead nowhere are refused.
    const auto broken = [&](const std::function<void(MftImage &)> &change) {
        MftImage image;
        fill(image, 10);
        image.build(1);
        change(image);
        return scan(image).status.err;
    };
    CHECK_EQ(broken([](MftImage &i) { i.geometryRef().mftValidBytes *= 50; }), Err::Corrupt);
    CHECK_EQ(broken([](MftImage &i) { i.geometryRef().totalClusters -= 1; }), Err::Corrupt);
    CHECK_EQ(broken([](MftImage &i) { i.geometryRef().mftLcn = 1; }), Err::Corrupt);
    CHECK_EQ(broken([](MftImage &i) { i.geometryRef().clusterBytes = 0; }), Err::Unsupported);
    CHECK_EQ(broken([](MftImage &i) { i.geometryRef().recordBytes = 1000; }), Err::Unsupported);
    CHECK_EQ(broken([](MftImage &i) { i.geometryRef().mftValidBytes = ~uint64_t(0); }), Err::Unsupported);
    CHECK_EQ(broken([](MftImage &i) { i.geometryRef().mftValidBytes = 0; }), Err::Unsupported);
}

TEST(ntfs, torn_reads_are_repeated_and_errors_reported)
{
    MftImage image;
    for (uint64_t i = 0; i < 64; ++i)
        image.addFile(100 + i, kRootFrn, toUtf16("f" + std::to_string(i)), 1);
    image.build(1);
    // The first time anybody reads a sector with record data, its end is an old one.
    std::mutex mutex;
    std::set<uint64_t> seen;
    image.onRead = [&](uint64_t offset, std::span<std::byte> out) {
        const std::lock_guard lock(mutex);
        for (size_t i = 0; i < out.size(); i += 512) {
            if (seen.insert(offset + i).second)
                out[i + 510] = std::byte{0x11};
        }
        return Status{};
    };
    Scan s = scan(image);
    REQUIRE(s.status && s.index);
    CHECK_EQ(s.stats.torn, 0u);
    CHECK_EQ(test::dump(*s.index).size(), 65u);

    // One that stays torn is left out.
    image.onRead = nullptr;
    image.disk()[(image.geometry().mftLcn * 4096) + 5 * 1024 + 510] = std::byte{0}; // the root
    s = scan(image);
    CHECK(s.status);
    CHECK_EQ(s.stats.torn, 1u);
    CHECK(!s.index);

    image.reads = 0;
    image.onRead = [&](uint64_t, std::span<std::byte>) {
        return image.reads >= 4 ? Status{Err::Io, 23} : Status{};
    };
    s = scan(image);
    CHECK_EQ(s.status.err, Err::Io);
    CHECK_EQ(s.status.os, 23u);

    const CancelToken token;
    image.reads = 0;
    image.onRead = [&](uint64_t, std::span<std::byte>) {
        if (image.reads >= 4)
            token.cancel();
        return Status{};
    };
    CHECK_EQ(scan(image, 3, 4096, token).status.err, Err::Cancelled);
    CHECK(image.reads < 10);
}

// Deterministic: the seed is fixed, so a failure can be repeated. Mostly of use with
// -DQTX_SANITIZE=address,undefined.
TEST(ntfs, fuzz_records)
{
    std::mt19937_64 random(20260101);
    const Buf seeds[] = {
        RecordMaker(7, 1, 1).info(1, 0x20).name(kRootFrn, u"name one").name(frn(9), u"N~1", RecordMaker::Dos).data(300).done(),
        RecordMaker(7, 1, 3).info(1, 0x400).list({{0x80, 0, frn(7)}, {0x80, 9, frn(8)}}).name(kRootFrn, u"dir").reparse(0xA0000003).done(),
        RecordMaker(7, 1, 1).list({{0x80, 5, frn(3)}}).runs(1 << 20, 1 << 20, {{100, 30}, {-50, 300}, {7, 7}}).done(),
        RecordMaker(7, 1, 1, 0, 4096).info(1, 0).name(kRootFrn, u"big").runs(99, 4096, {{3, 1}}, 0, 0x8000, 7).done(),
    };
    const uint32_t nasty[] = {0, 1, 7, 8, 0x17, 0x18, 0x3F, 0x40, 0x7FFF, 0xFFF8, 0xFFFF, 0x7FFFFFFF, 0xFFFFFFF8, 0xFFFFFFFF};
    int accepted = 0;
    MftRecord r;
    for (int i = 0; i < 200000; ++i) {
        Buf b = seeds[random() % std::size(seeds)];
        // Undo the fixups first: otherwise hardly any change would get past them.
        const bool inside = random() % 8 != 0;
        if (inside)
            REQUIRE(applyFixups(b));
        for (uint64_t n = random() % 4 + 1; n > 0; --n) {
            // Most of the record is padding, so aim at the part that is used.
            const size_t where = random() % 4 ? random() % 0x200 : random() % (b.size() - 4);
            if (random() % 2)
                b[where] ^= static_cast<std::byte>(1u << random() % 8);
            else
                test::poke<uint32_t>(b, where & ~size_t(random() % 4), nasty[random() % std::size(nasty)]);
        }
        if (inside) { // and apply them again
            const size_t count = b.size() / 512;
            for (size_t s = 1; s <= count; ++s) {
                std::memcpy(b.data() + 0x30 + 2 * s, b.data() + s * 512 - 2, 2);
                std::memcpy(b.data() + s * 512 - 2, b.data() + 0x30, 2);
            }
        }
        // Exactly as large as the record, so that one byte too far is noticed.
        Buf exact(b.begin(), b.end());
        if (parseMftRecord(exact, 7, r)) {
            ++accepted;
            for (const MftLink &l : r.links)
                CHECK(toWtf8(l.name).size() <= 765);
            CHECK(r.size <= INT64_MAX);
        }
        MftDataRuns runs;
        std::vector<MftListEntry> list;
        if (readDataRuns(exact, runs))
            readAttributeList(runs.list, list);
    }
    CHECK(accepted > 20000 && accepted < 190000); // it really tests both sides
}

TEST(ntfs, fuzz_volumes)
{
    std::mt19937_64 random(7);
    int indexed = 0;
    for (int i = 0; i < 300; ++i) {
        MftImage image;
        for (uint64_t n = 24; n < 60; ++n) {
            if (n % 5 == 0)
                image.addDir(n, n == 25 ? kRootFrn : frn(n - 5), u"dir");
            else
                image.add(n, image.make(n).info(1, 0).list().name(frn(n / 5 * 5), toUtf16("f" + std::to_string(n))).data(9).done());
        }
        image.build(1, 20, i % 2 ? MftImage::Spread::ResidentList : MftImage::Spread::OuterList);
        // Anywhere, but without breaking the fixups of every record that is hit.
        auto &disk = image.disk();
        for (int n = 0; n < 12; ++n) {
            const size_t sector = random() % (disk.size() / 512) * 512, offset = random() % 500;
            disk[sector + offset] = static_cast<std::byte>(random());
        }
        const Scan s = scan(image, 2);
        CHECK(s.allAccepted);
        if (s.index) {
            ++indexed;
            test::checkInvariants(*s.index);
        }
    }
    CHECK(indexed > 100);
}

// Prints records per second: the parser alone on one thread, and the whole scan from
// memory into an index. Not a check, because other programs may be using the machine.
TEST(ntfs, throughput)
{
    constexpr uint64_t kCount = 100000;
    MftImage image;
    for (uint64_t i = 0; i < kCount; ++i) {
        const uint64_t n = 64 + i;
        if (i % 16 == 0)
            image.addDir(n, i < 16 ? kRootFrn : frn(64 + i / 16 / 16 * 16), toUtf16("folder " + std::to_string(i)));
        else
            image.add(n, image.make(n).info(1700000000000, 0x20).name(frn(64 + i / 16 * 16), toUtf16("some document " + std::to_string(i) + ".txt")).name(frn(64 + i / 16 * 16), u"SOMEDO~1.TXT", RecordMaker::Dos).runs(50000, 53248, {{int64_t(i), 13}}).done());
    }
    image.build(1, 4096);
    const auto seconds = [](auto fn) {
        const auto start = std::chrono::steady_clock::now();
        fn();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    };
    const auto rate = [&](double s) { return double(kCount) / s / 1e6; };
    const auto emptySink = [](unsigned, const RawEntry &) {};
    double parse = 1e9, all = 1e9, index = 1e9;
    for (int run = 0; run < 5; ++run) {
        parse = std::min(parse, seconds([&] { CHECK(scanMft(image, {.threads = 1}, {}, emptySink)); }));
        all = std::min(all, seconds([&] { CHECK(scanMft(image, {.threads = 4}, {}, emptySink)); }));
        index = std::min(index, seconds([&] { CHECK(scan(image, 4, 4 << 20).index); }));
    }
    std::printf("  million records/s, best of 5: parse on 1 thread %.1f, on 4 threads %.1f, with index %.1f\n",
                rate(parse), rate(all), rate(index));
}

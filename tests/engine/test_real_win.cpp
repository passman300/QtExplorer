// What only a real NTFS volume and a real token can show. Runs where QTX_REAL_WINDOWS is
// set, which the CI workflow does; anywhere else each test says that it was skipped.
// Writes only inside its own test::TempDir. The volume is otherwise only read.
#include "test.h"

#include "core/os.h"
#include "core/utf.h"
#include "index/walk.h"
#include "indexcheck.h"
#include "ipc/mftclient.h"
#include "listing/dirreader.h"
#include "ntfs/mftscan.h"

#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <vector>

#include <windows.h>

#include <winioctl.h>

using namespace qtx;
using namespace std::chrono_literals;
using test::Node;
using test::writeFile;

namespace {

bool elevated()
{
    HANDLE token = nullptr;
    TOKEN_ELEVATION e{};
    DWORD n = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &e, sizeof e, &n);
    CloseHandle(token);
    return ok && e.TokenIsElevated;
}

// The temp folder may be given by an 8.3 alias, which an index does not know.
std::string longPath(const std::string &path)
{
    std::wstring text(32768, L'\0');
    text.resize(GetLongPathNameW(widePath(path).c_str(), text.data(), DWORD(text.size())));
    return normalizePath(toWtf8({reinterpret_cast<const char16_t *>(text.data()), text.size()}));
}

class File { // for the FSCTLs of this test
public:
    explicit File(const std::string &path, DWORD access = GENERIC_READ | GENERIC_WRITE)
        : h_(CreateFileW(widePath(path).c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr))
    {
        CHECK(h_ != INVALID_HANDLE_VALUE);
    }
    ~File() { CloseHandle(h_); }
    File(const File &) = delete;
    File &operator=(const File &) = delete;
    HANDLE get() const { return h_; }
    bool control(DWORD code, void *in, DWORD bytes) const
    {
        DWORD n = 0;
        return DeviceIoControl(h_, code, in, bytes, nullptr, 0, &n, nullptr);
    }

private:
    HANDLE h_;
};

void junction(const std::string &at, const std::string &target)
{
    REQUIRE(makeDirs(at));
    const std::u16string print = toUtf16(target), real = u"\\??\\" + print;
    std::vector<std::byte> b;
    const auto put = [&](uint32_t v, int bytes) {
        for (int i = 0; i < bytes; ++i)
            b.push_back(std::byte(v >> 8 * i));
    };
    const auto text = [&](const std::u16string &s) {
        for (const char16_t c : s)
            put(c, 2);
        put(0, 2);
    };
    const auto a = uint32_t(real.size() * 2), p = uint32_t(print.size() * 2);
    put(IO_REPARSE_TAG_MOUNT_POINT, 4);
    put(8 + a + 2 + p + 2, 2);
    put(0, 2);
    put(0, 2);
    put(a, 2);
    put(a + 2, 2);
    put(p, 2);
    text(real);
    text(print);
    CHECK(File(at).control(FSCTL_SET_REPARSE_POINT, b.data(), DWORD(b.size())));
}

void hardLink(const std::string &at, const std::string &existing)
{
    CHECK(CreateHardLinkW(widePath(at).c_str(), widePath(existing).c_str(), nullptr));
}

// Raw reads of the volume see only what NTFS has written back. Changes no data.
void flushVolume(char letter)
{
    const std::wstring name = {L'\\', L'\\', L'.', L'\\', wchar_t(letter), L':'};
    const HANDLE h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    CHECK(FlushFileBuffers(h));
    CloseHandle(h);
}

using Tree = std::map<std::string, Node>;
void collect(const VolumeIndex::Reader &r, EntryId dir, const std::string &prefix, Tree &out)
{
    for (EntryId id = r.firstChild(dir); id != kNoEntry; id = r.nextSibling(id)) {
        const uint16_t attrs = r.attrs(id) & kStoredAttrs;
        const std::string path = prefix + std::string(r.name(id));
        out[path] = {attrs & kDir ? 0 : r.size(id), r.mtimeMs(id), attrs};
        collect(r, id, path + "\\", out);
    }
}
Tree collect(const VolumeIndex &index, const std::string &top)
{
    Tree out;
    const VolumeIndex::Reader r(index);
    const EntryId id = r.find(top);
    if (id == kNoEntry)
        test::fail(__FILE__, __LINE__, "not in the index: " + top);
    else
        collect(r, id, {}, out);
    return out;
}

// A listing shows copies of a file's size and time that NTFS updates late, or only for the
// name through which the file was written. The file itself knows better.
bool listingIsStale(const std::string &path, const Node &mft)
{
    const HANDLE h = CreateFileW(widePath(path).c_str(), FILE_READ_ATTRIBUTES,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    BY_HANDLE_FILE_INFORMATION f{};
    const BOOL ok = GetFileInformationByHandle(h, &f);
    CloseHandle(h);
    const uint64_t size = mft.attrs & kDir ? 0 : (uint64_t(f.nFileSizeHigh) << 32) | f.nFileSizeLow;
    const uint64_t ticks = (uint64_t(f.ftLastWriteTime.dwHighDateTime) << 32) | f.ftLastWriteTime.dwLowDateTime;
    return ok && size == mft.size && (int64_t(ticks) - 116444736000000000) / 10000000 == mft.mtimeMs / 1000;
}

// Number of differences; says what the first ones are.
size_t compare(const std::string &top, const Tree &walk, const Tree &mft)
{
    size_t stale = 0, missing = 0, extra = 0, size = 0, time = 0, attrs = 0, shown = 0;
    const auto show = [&](const std::string &path, const char *how, const Node *a, const Node *b) {
        if (++shown > 25)
            return;
        std::printf("    %s: %s", how, path.c_str());
        for (const Node *n : {a, b}) {
            if (n)
                std::printf("  [%llu bytes, %lld, attrs %x]", (unsigned long long)n->size, (long long)n->mtimeMs,
                            unsigned(n->attrs));
        }
        std::printf("\n");
    };
    for (const auto &[path, a] : walk) {
        const auto at = mft.find(path);
        if (at == mft.end()) {
            ++missing;
            show(path, "not in the MFT scan", &a, nullptr);
            continue;
        }
        const Node &b = at->second;
        if (!(a == b) && a.attrs == b.attrs && listingIsStale(joinPath(top, path), b)) {
            ++stale;
            continue;
        }
        size += a.size != b.size;
        time += a.mtimeMs != b.mtimeMs;
        attrs += a.attrs != b.attrs;
        if (!(a == b))
            show(path, "walk and MFT differ", &a, &b);
    }
    for (const auto &[path, b] : mft) {
        if (!walk.contains(path)) {
            ++extra;
            show(path, "not in the walk", nullptr, &b);
        }
    }
    std::printf("  %s: %zu walked, %zu in the MFT; only the listing was stale %zu; missing %zu, extra %zu, "
                "size %zu, time %zu, attributes %zu\n",
                top.c_str(), walk.size(), mft.size(), stale, missing, extra, size, time, attrs);
    return missing + extra + size + time + attrs;
}

// Everything that NTFS stores in its own way.
struct Zoo {
    test::TempDir temp;
    std::string top = longPath(temp.path());
    size_t files = 0;
    std::set<std::string> names;    // must be found
    std::vector<std::string> locked; // read-only, for the cleanup

    std::string add(const std::string &relative, size_t bytes = 3)
    {
        const std::string path = joinPath(top, relative);
        REQUIRE(makeDirs(parentPath(path)));
        writeFile(path, std::string(bytes, 'x'));
        names.insert(relative);
        ++files;
        return path;
    }

    Zoo()
    {
        for (int d = 0; d < 30; ++d) {
            for (int f = 0; f < 200; ++f) // both inside the record and outside
                add("many\\" + std::to_string(d) + "\\file " + std::to_string(f) + ".dat", size_t(f * 37 % 5000));
        }
        for (const char *n : {"\u00dcbersicht.txt", "\u5199\u771f.jpg", "\U0001F600 smile.png", "e\u0301 combining.txt",
                              "\u0434\u043e\u0433\u043e\u0432\u043e\u0440.docx", "\xED\xA0\x80 lone surrogate.bin",
                              ".dot", "no extension", "two  spaces.txt", "a.b.c.d"})
            add(std::string("names\\") + n, 11);
        add("names\\" + std::string(251, 'L') + ".txt", 700);
        std::string wide;
        for (int i = 0; i < 255; ++i)
            wide += "\u5199"; // 765 bytes as UTF-8
        add("names\\" + wide, 1);
        std::string deep = "deep";
        for (int i = 0; i < 12; ++i)
            deep += "\\" + std::string(60, char('a' + i));
        add(deep + "\\bottom.txt", 5000);

        const std::string linked = add("links\\first.txt", 9000);
        REQUIRE(makeDirs(joinPath(top, "links\\other")));
        hardLink(joinPath(top, "links\\second name.txt"), linked);
        hardLink(joinPath(top, "links\\other\\third.txt"), linked);
        // So many long names that NTFS has to spread them over several records.
        const std::string popular = add("popular\\0.bin", 123456);
        for (int i = 1; i < 150; ++i)
            hardLink(joinPath(top, "popular\\" + std::to_string(i) + std::string(80, 'n') + ".bin"), popular);

        add("target\\inside.txt", 50);
        junction(joinPath(top, "junction"), joinPath(top, "target"));
        CHECK(CreateSymbolicLinkW(widePath(joinPath(top, "soft.txt")).c_str(),
                                  widePath(joinPath(top, "target\\inside.txt")).c_str(), 0));
        CHECK(CreateSymbolicLinkW(widePath(joinPath(top, "soft folder")).c_str(), L"target",
                                  SYMBOLIC_LINK_FLAG_DIRECTORY));

        const struct {
            const char *name;
            DWORD attributes;
        } marked[] = {{"marked\\hidden", FILE_ATTRIBUTE_HIDDEN},
                      {"marked\\system", FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_HIDDEN},
                      {"marked\\readonly", FILE_ATTRIBUTE_READONLY}};
        for (const auto &m : marked) {
            locked.push_back(add(m.name));
            CHECK(SetFileAttributesW(widePath(locked.back()).c_str(), m.attributes));
        }
        const std::string stream = add("streams\\main.txt", 10);
        writeFile(stream + ":hidden stream", std::string(20000, 's'));
        add("streams\\empty", 0);
        {
            const File f(add("streams\\sparse.bin", 1));
            CHECK(f.control(FSCTL_SET_SPARSE, nullptr, 0));
            LARGE_INTEGER end{};
            end.QuadPart = 3LL << 30;
            CHECK(SetFilePointerEx(f.get(), end, nullptr, FILE_BEGIN) && SetEndOfFile(f.get()));
        }
        {
            const std::string path = add("streams\\compressed.bin", 0);
            USHORT format = COMPRESSION_FORMAT_DEFAULT;
            const File f(path);
            CHECK(f.control(FSCTL_SET_COMPRESSION, &format, sizeof format));
            const std::string data(400000, 'c');
            DWORD n = 0;
            CHECK(WriteFile(f.get(), data.data(), DWORD(data.size()), &n, nullptr));
        }
        {
            const File f(add("old.txt"));
            ULARGE_INTEGER t{};
            t.QuadPart = 125911584000000000ULL; // 2000-01-01
            const FILETIME when{t.LowPart, t.HighPart};
            CHECK(SetFileTime(f.get(), nullptr, nullptr, &when));
        }
        for (int i = 0; i < 100; ++i) {
            const std::string gone = joinPath(top, "gone " + std::to_string(i));
            writeFile(gone, "x");
            removeFile(gone);
        }
    }
    ~Zoo()
    {
        for (const std::string &path : locked)
            SetFileAttributesW(widePath(path).c_str(), FILE_ATTRIBUTE_NORMAL);
    }
    char letter() const { return static_cast<char>(top[0] & ~0x20); }
    std::string root() const { return {letter(), ':', '\\'}; }

    void check(const VolumeIndex &index) const
    {
        const WalkResult walk = walkTree(top, {}, {});
        REQUIRE(walk.index);
        CHECK_EQ(walk.unreadable, 0u);
        const Tree walked = collect(*walk.index, top), scanned = collect(index, top);
        for (const std::string &n : names) {
            if (!walked.contains(n))
                test::fail(__FILE__, __LINE__, "the walk lacks " + n);
        }
        CHECK(walked.contains("junction") && !walked.contains("junction\\inside.txt"));
        CHECK_EQ(compare(top, walked, scanned), 0u);

        // Several names of a file count once in the MFT, each time in a walk.
        const VolumeIndex::Reader w(*walk.index), m(index);
        const uint64_t twice = 2 * 9000 + 149 * uint64_t(123456);
        CHECK_EQ(m.size(m.find(top)) + twice, w.size(w.find(top)));
        std::printf("  space on disk: walk %llu, MFT %llu\n", (unsigned long long)w.allocated(w.find(top)),
                    (unsigned long long)m.allocated(m.find(top)));
    }
};

double msSince(std::chrono::steady_clock::time_point t)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

bool ready()
{
    if (!test::realWindows()) {
        test::skip("QTX_REAL_WINDOWS is not set");
        return false;
    }
    REQUIRE(elevated());
    return true;
}

std::string helperPath()
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    const std::string exe = normalizePath(toWtf8(reinterpret_cast<const char16_t *>(path)));
    return joinPath(joinPath(parentPath(parentPath(parentPath(exe))), "app"), "qtx_idxhelper.exe");
}

} // namespace

TEST(real_win, mft_agrees_with_the_walk)
{
    if (!ready())
        return;
    const Zoo zoo;
    flushVolume(zoo.letter());

    Status status;
    const auto volume = openVolume(zoo.letter(), status);
    std::printf("  volume %c: err %d os %u\n", zoo.letter(), int(status.err), status.os);
    REQUIRE(volume && status);
    const NtfsGeometry g = volume->geometry();
    std::printf("  sector %u, cluster %u, record %u, %llu records\n", g.sectorBytes, g.clusterBytes, g.recordBytes,
                (unsigned long long)mftRecordCount(g));

    for (int run = 0; run < 3; ++run) {
        const auto start = std::chrono::steady_clock::now();
        std::atomic<uint64_t> bytes{0};
        MftScanStats stats;
        CHECK(scanMft(*volume, {}, {}, [&](unsigned, const RawEntry &e) {
            bytes.fetch_add(e.name.size(), std::memory_order_relaxed);
        }, &stats));
        const double ms = msSince(start);
        std::printf("  parse only: %llu records, %llu names, %llu torn in %.0f ms = %.0f records/s (%u threads)\n",
                    (unsigned long long)stats.records, (unsigned long long)stats.entries,
                    (unsigned long long)stats.torn, ms, double(stats.records) / ms * 1000, mftScanThreads({}));
    }

    std::vector<VolumeIndex::Builder> builders;
    for (unsigned i = 0; i < mftScanThreads({}); ++i)
        builders.emplace_back(zoo.root(), (uint64_t(5) << 48) | 5, g.clusterBytes);
    const auto start = std::chrono::steady_clock::now();
    std::atomic<uint64_t> refused{0};
    CHECK(scanMft(*volume, {}, {}, [&](unsigned worker, const RawEntry &e) { refused += !builders[worker].add(e); }));
    for (size_t i = 1; i < builders.size(); ++i)
        builders[0].merge(std::move(builders[i]));
    const IndexPtr index = builders[0].finish({1, 1});
    REQUIRE(index);
    std::printf("  with the index: %.0f ms, %llu refused\n", msSince(start), (unsigned long long)refused.load());
    CHECK_EQ(refused.load(), 0u);
    test::checkInvariants(*index);
    zoo.check(*index);
}

TEST(real_win, the_helper_scans_the_drive)
{
    if (!ready())
        return;
    const Zoo zoo;
    flushVolume(zoo.letter());
    const auto launcher = makeHelperLauncher(helperPath());
    CHECK_EQ(launcher->driveLetter(zoo.root()), zoo.letter());
    CHECK_EQ(launcher->driveLetter(zoo.top), char(0));

    for (int run = 0; run < 2; ++run) {
        const auto start = std::chrono::steady_clock::now();
        uint64_t reports = 0;
        const MftScanResult r = scanWithHelper(*launcher, {.root = zoo.root()}, {}, [&](uint64_t) { ++reports; });
        const double ms = msSince(start);
        std::printf("  helper: err %d os %u; %llu records, %llu names, %llu reports in %.0f ms = %.0f records/s, "
                    "process start and index included\n",
                    int(r.status.err), r.status.os, (unsigned long long)r.records, (unsigned long long)r.entries,
                    (unsigned long long)reports, ms, double(r.records) / ms * 1000);
        REQUIRE(r.status && r.index);
        if (run == 0) {
            test::checkInvariants(*r.index);
            zoo.check(*r.index);
        }
    }

    // A cancel in the middle ends both sides soon.
    const CancelToken token;
    std::thread later([&] {
        std::this_thread::sleep_for(150ms);
        token.cancel();
    });
    const auto start = std::chrono::steady_clock::now();
    const MftScanResult r = scanWithHelper(*launcher, {.root = zoo.root()}, token);
    later.join();
    std::printf("  cancelled after %.0f ms: err %d\n", msSince(start), int(r.status.err));
    CHECK(r.status.err == Err::Cancelled && !r.index);
    CHECK(msSince(start) < 3000);
}

// Read only, on what Windows itself has: packed system files, thousands of hard links, and
// folders that change while we look. So a few differences are normal and a rule broken is not.
TEST(real_win, mft_agrees_with_the_walk_of_windows)
{
    if (!ready())
        return;
    const std::string windows = "C:\\Windows";
    flushVolume('C');
    using namespace std::chrono;
    const int64_t begun = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count() - 2000;
    const MftScanResult mft = scanWithHelper(*makeHelperLauncher(helperPath()), {.root = "C:\\"}, {});
    REQUIRE(mft.index);
    const auto start = std::chrono::steady_clock::now();
    const WalkResult walk = walkTree(windows, {}, {});
    REQUIRE(walk.index);
    std::printf("  walk of %s: %.0f ms, %llu unreadable\n", windows.c_str(), msSince(start),
                (unsigned long long)walk.unreadable);
    Tree walked = collect(*walk.index, windows);
    Tree scanned = collect(*mft.index, windows);
    // Windows may update itself between the two. What was written since the scan began, and
    // what lies in a folder that changed since, says nothing about the scan.
    std::vector<std::string> changed;
    for (const auto &[path, e] : walked) {
        const auto parent = walked.find(path.substr(0, std::min(path.rfind('\\'), path.size())));
        if (e.mtimeMs >= begun || (parent != walked.end() && parent->second.mtimeMs >= begun))
            changed.push_back(path);
    }
    REQUIRE(changed.size() < walked.size() / 20);
    for (const std::string &path : changed) {
        walked.erase(path);
        scanned.erase(path);
    }
    std::printf("  %zu names changed since the scan began\n", changed.size());
    // What lies below a folder that we may not list is only in the MFT.
    size_t unseen = 0;
    for (auto at = scanned.begin(); at != scanned.end();) {
        const bool drop = !walked.contains(at->first);
        unseen += drop;
        at = drop ? scanned.erase(at) : std::next(at);
    }
    std::printf("  %zu names are only in the MFT\n", unseen);
    REQUIRE(walked.size() > 10000);
    CHECK(compare(windows, walked, scanned) < walked.size() / 500);
}

TEST(real_win, a_folder_lists_the_same_without_the_fast_request)
{
    if (!ready())
        return;
    const Zoo zoo;
    using Row = std::tuple<std::string, uint64_t, uint64_t, uint64_t, int64_t, int64_t, uint16_t>;
    const auto list = [](const std::string &path, bool oldSystem) {
        DirReader reader(0, oldSystem);
        std::vector<Row> rows;
        std::vector<RawDirEntry> batch;
        Status status = reader.open(path);
        for (bool end = !status; !end;) {
            status = reader.next(batch, end);
            end = end || !status;
            for (const RawDirEntry &e : batch)
                rows.emplace_back(std::string(e.name), e.size, e.allocated, e.fileId, e.mtimeMs, e.ctimeMs, e.attrs);
        }
        CHECK(status);
        return rows;
    };
    size_t total = 0;
    std::vector<std::string> folders{zoo.top, zoo.temp.dir("empty"), "C:\\", "C:\\Windows\\System32"};
    for (size_t i = 0; i < folders.size(); ++i) {
        const auto fast = list(folders[i], false), old = list(folders[i], true);
        if (i != 2) // files in the root of a drive change all the time
            CHECK(fast == old);
        CHECK_EQ(fast.size(), old.size());
        total += fast.size();
        if (i < folders.size() && folders[i].starts_with(zoo.top)) {
            for (const Row &row : fast) {
                if ((std::get<6>(row) & kDir) && !(std::get<6>(row) & kReparse))
                    folders.push_back(joinPath(folders[i], std::get<0>(row)));
            }
        }
    }
    std::printf("  %zu folders with %zu entries, the same either way\n", folders.size(), total);
    CHECK(total > 6000);
}

TEST(real_win, a_helper_that_others_can_replace_is_noticed)
{
    if (!ready())
        return;
    const test::TempDir temp;
    writeFile(temp / "helper.exe", "x");
    CHECK(!helperIsProtected(temp / "helper.exe"));
    CHECK(!helperIsProtected(temp / "missing.exe"));
    CHECK(helperIsProtected("C:\\Windows\\System32\\notepad.exe"));
    CHECK(helperIsProtected("C:\\Program Files\\Common Files\\System\\ado\\msado15.dll"));
}

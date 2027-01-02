// What Windows itself needs for a listing and a scan, next to what the engine needs on top.
#include "core/os.h"
#include "dataset.h"
#include "engine_cases.h"
#include "index/walk.h"
#include "listing/dirreader.h"
#include "listing/dirview.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <thread>

#include <windows.h>
#include <winternl.h>

namespace bench {

using namespace qtx;

namespace {

// The offsets of NextEntryOffset and FileNameLength are all that is needed to count entries.
struct Layout {
    const char *name;
    int kind; // FILE_INFORMATION_CLASS
};
constexpr Layout kLayouts[] = {{"FileIdBothDirectory", 37}, {"FileIdFullDirectory", 38}, {"FileIdExtdDirectory", 60},
                               {"FileBothDirectory", 3},    {"FileFullDirectory", 2},    {"FileDirectory", 1},
                               {"FileNames", 12}};

constexpr int kUsed = 60; // by DirReader

using QueryFn = NTSTATUS(NTAPI *)(HANDLE, HANDLE, void *, void *, IO_STATUS_BLOCK *, void *, ULONG, int, BOOLEAN, UNICODE_STRING *, BOOLEAN);
QueryFn queryFn()
{
    static const auto fn = reinterpret_cast<QueryFn>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryDirectoryFile")));
    return fn;
}

HANDLE openDir(const std::string &path)
{
    return CreateFileW(widePath(path).c_str(), FILE_LIST_DIRECTORY | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
}

// Number of entries including "." and "..", or 0 on failure.
size_t drain(HANDLE dir, int kind, std::vector<std::byte> &buffer, unsigned &calls)
{
    size_t entries = 0;
    for (;;) {
        IO_STATUS_BLOCK io{};
        const NTSTATUS status = queryFn()(dir, nullptr, nullptr, nullptr, &io, buffer.data(), ULONG(buffer.size()), kind, FALSE, nullptr, FALSE);
        ++calls;
        if (uint32_t(status) == 0x80000006) // no more files
            return entries;
        if (status < 0)
            return 0;
        for (const std::byte *at = buffer.data();;) {
            ULONG next;
            std::memcpy(&next, at, sizeof next);
            ++entries;
            if (!next)
                break;
            at += next;
        }
    }
}

void folders(const std::string &path, std::vector<std::string> &out)
{
    out.push_back(path);
    listDirectory(path, {}, [&](ListEvent e) {
        if (!e.last)
            return;
        for (size_t i = 0; i < e.listing->entries.size(); ++i) {
            if (e.listing->entries[i].attrs & kDir)
                folders(joinPath(path, e.listing->name(uint32_t(i))), out);
        }
    });
}


} // namespace

bool floorCase(const Options &o, Report &report)
{
    using Clock = std::chrono::steady_clock;
    const std::string flat = cachedTree(0, 100000), tree = cachedTree(2000, 100);
    size_t entries = 0;
    unsigned calls = 0;
    const auto repeat = [&](const std::string &name, const auto &body) {
        std::vector<double> ms;
        for (unsigned run = 0; run <= o.runs; ++run) {
            const Timer timer;
            body();
            if (run)
                ms.push_back(timer.ms());
        }
        report.add("floor " + name, ms);
        std::ranges::sort(ms);
        return ms[ms.size() / 2];
    };

    repeat("FindFirstFileEx loop", [&] {
        WIN32_FIND_DATAW data;
        const HANDLE find = FindFirstFileExW((widePath(flat) + L"\\*").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (find == INVALID_HANDLE_VALUE)
            return;
        while (FindNextFileW(find, &data)) {}
        FindClose(find);
    });
    double listFloor = 0, treeFloor = 0;
    for (const size_t kb : {64, 256, 1024, 4096}) {
        std::vector<std::byte> buffer(kb * 1024);
        for (const Layout &layout : kLayouts) {
            if (kb != 256 && layout.kind != 37 && layout.kind != 60)
                continue;
            const double ms = repeat(std::string(layout.name) + " " + std::to_string(kb) + "K", [&] {
                const HANDLE dir = openDir(flat);
                calls = 0;
                entries = drain(dir, layout.kind, buffer, calls);
                CloseHandle(dir);
            });
            if (kb == 64 && layout.kind == kUsed)
                listFloor = ms;
            std::printf("%s, %zu KB: %zu entries in %u calls\n", layout.name, kb, entries, calls);
        }
    }
    repeat("open and close the folder", [&] { CloseHandle(openDir(flat)); });
    repeat("engine: DirReader", [&] {
        DirReader reader(3);
        std::vector<RawDirEntry> batch;
        bool end = !reader.open(flat);
        while (!end)
            end = !reader.next(batch, end) || end;
    });
    ListingPtr listing;
    repeat("engine: listDirectory", [&] { listDirectory(flat, {}, [&](ListEvent e) { listing = e.listing; }); });
    for (const bool partly : {false, true}) {
        unsigned events = 0;
        const uint64_t faults = pageFaults();
        const double ms = repeat(partly ? "engine: list, every step sorted" : "engine: list, sorted once", [&] {
            events = 0;
            listDirectory(flat, {}, [&](ListEvent e) {
                ++events;
                if (partly || e.last)
                    buildView(e.listing, {.showHidden = true}, {}, {});
            });
        });
        std::printf("%u snapshots, %llu page faults\n", events, (unsigned long long)((pageFaults() - faults) / (o.runs + 1)));
        if (partly)
            report.add("list and sort / system calls", {ms / listFloor}, 5, Judge::Median, "x");
    }
    repeat("engine: final sort", [&] { buildView(listing, {.showHidden = true}, {}, {}); });
    repeat("engine: copy of the listing", [&] { DirListing copy(*listing); });

    // The tree, with the folders known beforehand: nothing but system calls.
    std::vector<std::string> all;
    folders(tree, all);
    constexpr int kind = kUsed;
    for (const unsigned threads : {1u, 2u, 3u, 4u, 6u, 8u, 12u, 16u}) {
        std::atomic<uint64_t> opening{0}, first{0}, rest{0}, closing{0};
        const double ms = repeat("tree, raw, " + std::to_string(threads) + " threads", [&] {
            std::atomic<size_t> next{0};
            opening = first = rest = closing = 0;
            std::vector<std::thread> workers;
            for (unsigned t = 0; t < threads; ++t) {
                workers.emplace_back([&] {
                    std::vector<std::byte> buffer(256 * 1024);
                    for (size_t i; (i = next++) < all.size();) {
                        const auto t0 = Clock::now();
                        const HANDLE dir = openDir(all[i]);
                        const auto t1 = Clock::now();
                        IO_STATUS_BLOCK io{};
                        queryFn()(dir, nullptr, nullptr, nullptr, &io, buffer.data(), ULONG(buffer.size()), kind, FALSE, nullptr, FALSE);
                        const auto t2 = Clock::now();
                        unsigned n = 0;
                        drain(dir, kind, buffer, n);
                        const auto t3 = Clock::now();
                        CloseHandle(dir);
                        const auto t4 = Clock::now();
                        opening += uint64_t((t1 - t0).count());
                        first += uint64_t((t2 - t1).count());
                        rest += uint64_t((t3 - t2).count());
                        closing += uint64_t((t4 - t3).count());
                    }
                });
            }
            for (std::thread &w : workers)
                w.join();
        });
        if (threads == 4)
            treeFloor = ms;
        const auto us = [&](const std::atomic<uint64_t> &sum) {
            return std::chrono::duration<double, std::micro>(Clock::duration(sum.load())).count() / double(all.size());
        };
        std::printf("tree, %u threads: per folder open %.0f us, first query %.0f us, last query %.0f us, close %.0f us\n",
                    threads, us(opening), us(first), us(rest), us(closing));
    }
    for (const unsigned threads : {1u, 2u, 3u, 4u, 6u, 8u, 12u}) {
        const double ms = repeat("engine: walkTree, " + std::to_string(threads) + " threads", [&] { walkTree(tree, {.threads = threads}, {}); });
        if (threads == 4)
            report.add("scan / system calls", {ms / treeFloor}, 2, Judge::Median, "x");
    }
    return true;
}

} // namespace bench

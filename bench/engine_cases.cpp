#include "engine_cases.h"

#include "core/jobs.h"
#include "core/os.h"
#include "dataset.h"
#ifdef _WIN32
#include "ipc/mftclient.h"
#include "ui_cases.h"

#include <windows.h>

#include <psapi.h>
#endif
#include "index/search.h"
#include "index/walk.h"
#include "listing/dirview.h"

#include <cstdio>
#include <filesystem>
#include <utility>

namespace bench {

using namespace qtx;

uint64_t pageFaults()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    return K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters) ? counters.PageFaultCount : 0;
#else
    return 0;
#endif
}

namespace {

bool failed(const std::string &what)
{
    std::fprintf(stderr, "qtx_bench: %s\n", what.c_str());
    return false;
}

std::string flatFolder(const Options &o)
{
    return o.path.empty() ? cachedTree(0, o.files ? o.files : 100000) : o.path;
}

ListingPtr readAll(const std::string &path)
{
    ListingPtr listing;
    listDirectory(path, {}, [&](ListEvent e) {
        if (e.last && e.status)
            listing = std::move(e.listing);
    });
    return listing;
}

} // namespace

// What a window does on navigation: every snapshot is sorted as soon as it arrives.
bool listCase(const Options &o, Report &report)
{
    const std::string path = flatFolder(o);
    if (!readAll(path)) // also warms the cache
        return failed("cannot list " + path);
    std::vector<double> first, readDone, complete;
    size_t entries = 0;
    unsigned events = 0;
    const uint64_t faults = pageFaults();
    for (unsigned run = 0; run < o.runs; ++run) {
        const Timer timer;
        bool any = false;
        listDirectory(path, {}, [&](ListEvent e) {
            ++events;
            if (e.last)
                readDone.push_back(timer.ms());
            const ViewPtr view = buildView(e.listing, {.showHidden = true}, {}, {});
            if (!std::exchange(any, true))
                first.push_back(timer.ms());
            if (e.last) {
                complete.push_back(timer.ms());
                entries = view->rows.size();
            }
        });
    }
    std::fprintf(stderr, "list: per run %.1f snapshots, %llu page faults\n", double(events) / o.runs,
                (unsigned long long)((pageFaults() - faults) / o.runs));
    const std::string label = "list " + std::to_string(entries);
    report.add(label + ": first names", first, 30);
    report.add(label + ": read", readDone);
    report.add(label + ": complete, sorted", complete, 100);
    return true;
}

bool sortCase(const Options &o, Report &report)
{
    const ListingPtr listing = readAll(flatFolder(o));
    if (!listing)
        return failed("cannot list the folder");
    constexpr std::pair<SortKey, const char *> kKeys[] = {{SortKey::Name, "name"},
                                                          {SortKey::Size, "size"},
                                                          {SortKey::Modified, "modified"},
                                                          {SortKey::Created, "created"},
                                                          {SortKey::Type, "type"}};
    for (const auto &[key, name] : kKeys) {
        std::vector<double> ms;
        for (unsigned run = 0; run < o.runs; ++run) {
            const Timer timer;
            buildView(listing, {.key = key, .descending = run % 2 == 1}, {}, {});
            ms.push_back(timer.ms());
        }
        report.add("sort " + std::to_string(listing->entries.size()) + " by " + name, ms, 40);
    }
    std::vector<double> ms;
    for (unsigned run = 0; run < o.runs; ++run) {
        const Timer timer;
        buildView(listing, {.filter = "port"}, {}, {});
        ms.push_back(timer.ms());
    }
    report.add("filter " + std::to_string(listing->entries.size()), ms, 40);
    return true;
}

bool scanCase(const Options &o, Report &report)
{
    const std::string path = o.path.empty() ? cachedTree(o.folders, o.files ? o.files : 100) : o.path;
    std::vector<double> ms;
    uint32_t entries = 0;
    for (unsigned run = 0; run <= o.runs; ++run) {
        const Timer timer;
        const WalkResult walk = walkTree(path, {}, {});
        if (!walk.index)
            return failed("cannot scan " + path);
        if (run) // the first one warms the cache
            ms.push_back(timer.ms());
        entries = VolumeIndex::Reader(*walk.index).liveCount();
    }
    report.add("scan " + std::to_string(entries) + " entries", ms, 100);
    return true;
}

bool searchCase(const Options &o, Report &report)
{
    const auto entries = static_cast<uint32_t>(o.files ? o.files : 1000000);
    const IndexPtr index = makeIndex(entries);
    Jobs jobs([](Task t) { t(); });
    const char *const texts[] = {"report",  "invoice 42", "img_2019", "zzzz",   ".docx", "kernel", "übersicht",
                                 "写真",    "a",          "e",        "10",     "txt",   "final-b", "session_crash",
                                 "договор", "log log",    "README",   "(1234)", "im",    "q"};
    std::vector<double> all, worst;
    uint64_t total = 0;
    for (unsigned run = 0; run < o.runs * 2; ++run) {
        double slowest = 0;
        for (const char *text : texts) {
            const Timer timer;
            total += search({&index, 1}, {.text = text}, jobs, {}).total;
            all.push_back(timer.ms());
            slowest = std::max(slowest, all.back());
        }
        worst.push_back(slowest);
    }
    if (total == 0)
        return failed("the searches found nothing");
    const std::string label = "search " + std::to_string(entries);
    report.add(label + ": all queries", all, 15, Judge::P95);
    report.add(label + ": slowest query", worst);
    std::vector<double> sizes;
    for (unsigned run = 0; run < o.runs; ++run) {
        const Timer timer;
        search({&index, 1}, {.minSize = 1900000, .limit = 500}, jobs, {});
        sizes.push_back(timer.ms());
    }
    report.add(label + ": by size only", sizes);
    return true;
}

bool applyCase(const Options &o, Report &report)
{
    const auto entries = static_cast<uint32_t>(o.files ? o.files : 1000000);
    const IndexPtr index = makeIndex(entries);
    NameSource names(99);
    std::vector<double> ms;
    uint64_t id = entries + 1;
    for (unsigned run = 0; run < o.runs * 2; ++run) {
        std::vector<Delta> deltas;
        for (int i = 0; i < 1024; ++i, ++id) {
            const uint64_t parent =
                folderId(static_cast<uint32_t>(names.number((entries - 1) / kEntriesPerFolder)));
            deltas.push_back({Delta::UpsertLink, id, parent, 10, 10, 1000, 0, names.file()});
        }
        const Timer timer;
        if (index->apply(deltas) != VolumeIndex::Apply::Ok)
            return failed("deltas were refused");
        ms.push_back(timer.ms());
    }
    report.add("apply 1024 deltas to " + std::to_string(entries), ms, 2);
    return true;
}

bool cacheCase(const Options &o, Report &report)
{
    const auto entries = static_cast<uint32_t>(o.files ? o.files : 1000000);
    const IndexPtr index = makeIndex(entries);
    const std::string file = joinPath(
        normalizePath(std::filesystem::temp_directory_path().string()),
        "qtx-bench-cache-" + std::to_string(std::random_device()()));
    std::vector<double> save, load;
    IndexPtr loaded;
    Status status;
    for (unsigned run = 0; run < o.runs; ++run) {
        const Timer timer;
        status = index->save(file);
        save.push_back(timer.ms());
        if (!status)
            break;
    }
    for (unsigned run = 0; status && run < o.runs; ++run) {
        loaded.reset();
        const Timer timer;
        loaded = VolumeIndex::load(file, status);
        load.push_back(timer.ms());
    }
    removeFile(file);
    if (!loaded)
        return failed("the cache could not be written and read back");
    const std::string label = "cache " + std::to_string(entries);
    report.add(label + ": save", save);
    report.add(label + ": load to usable", load, 150);
    report.add("index " + std::to_string(entries) + ": memory",
               {static_cast<double>(loaded->memoryBytes()) / 1e6}, 90, Judge::Median, "MB");
    return true;
}

#ifdef _WIN32
// Once only, because every run asks the user. The time includes their answer, so the rate is
// given from the first entry on as well.
bool mftCase(const Options &o, Report &report)
{
    // Beside this program once installed, otherwise where the build puts it for the app.
    const std::string here = qtx::parentPath(ownPath());
    std::string helper = qtx::joinPath(here, "qtx_idxhelper.exe");
    if (std::FILE *found = qtx::openFile(helper, "rb"))
        std::fclose(found);
    else
        helper = qtx::joinPath(qtx::joinPath(qtx::parentPath(here), "app"), "qtx_idxhelper.exe");
    const auto launcher = qtx::makeHelperLauncher(helper);
    if (o.path.empty() || !launcher || !launcher->driveLetter(o.path)) {
        std::fprintf(stderr, "qtx_bench: mft needs a local NTFS drive, such as C:\\\n");
        return false;
    }
    const Timer timer;
    double first = 0;
    const qtx::MftScanResult result = qtx::scanWithHelper(*launcher, {.root = o.path}, {}, [&](uint64_t) {
        if (first == 0)
            first = timer.ms();
    });
    const double total = timer.ms();
    if (!result.index) {
        std::fprintf(stderr, "qtx_bench: the scan failed, error %d, system code %u\n", int(result.status.err), unsigned(result.status.os));
        return false;
    }
    report.add("mft: with the permission prompt", {total});
    report.add("mft: from the first entries", {total - first});
    report.add("mft: records", {double(result.records)}, 0, Judge::None, "");
    report.add("mft: entries", {double(result.entries)}, 0, Judge::None, "");
    return true;
}
#endif

} // namespace bench

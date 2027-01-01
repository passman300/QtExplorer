#include "dataset.h"
#include "engine_cases.h"
#include "ui_cases.h"

#include "core/os.h"
#include "core/utf.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#include <windows.h>

#include <shellapi.h>
#endif

namespace {

constexpr char kUsage[] =
    "qtx_bench <case>... [DIR] [options]\n"
    "  list [DIR]   first names and complete sorted list of a flat folder\n"
    "  sort [DIR]   sort by every column, and filter\n"
    "  scan [DIR]   recursive scan with folder totals\n"
    "  search       names in a synthetic index\n"
    "  apply        1024 changes to a synthetic index\n"
    "  cache        save and load a synthetic index, and its memory\n"
    "  paint [DIR]  frames while scrolling details and grid (needs qtx_uibench)\n"
    "  start [DIR]  process start to first painted folder (needs qtx_uibench)\n"
    "  all          everything above\n"
#ifdef _WIN32
    "  mft DRIVE    read the file table of an NTFS drive; asks for permission each time\n"
    "  floor        what Windows itself needs for list and scan, and the engine as a multiple of it\n"
#endif
    "  make DIR     only create files: --files N, --folders N (0 = flat)\n"
    "options: --files N  --folders N  --runs N  --scale X (times the budget)  --json\n"
    "Without DIR, folders are created once under the temp directory and kept.\n"
    "Exit status: 0 = within budget, 1 = over budget, 2 = error.\n";

struct Case {
    const char *name;
    bool (*run)(const bench::Options &, bench::Report &);
};
constexpr Case kCases[] = {{"list", bench::listCase},     {"sort", bench::sortCase},
                           {"scan", bench::scanCase},     {"search", bench::searchCase},
                           {"apply", bench::applyCase},   {"cache", bench::cacheCase},
                           {"paint", bench::paintCase},   {"start", bench::startCase},
#ifdef _WIN32
                           {"mft", bench::mftCase},       {"floor", bench::floorCase},
#endif
};

std::vector<std::string> arguments(int argc, char **argv)
{
    std::vector<std::string> out;
#ifdef _WIN32
    // argv is in the ANSI code page, which cannot name every folder.
    (void)argc;
    (void)argv;
    int n = 0;
    if (wchar_t **wide = CommandLineToArgvW(GetCommandLineW(), &n)) {
        for (int i = 1; i < n; ++i)
            out.push_back(qtx::toWtf8(reinterpret_cast<const char16_t *>(wide[i])));
        LocalFree(wide);
    }
#else
    out.assign(argv + 1, argv + argc);
#endif
    return out;
}

int usage(const std::string &problem)
{
    std::fprintf(stderr, "qtx_bench: %s\n%s", problem.c_str(), kUsage);
    return 2;
}

} // namespace

int main(int argc, char **argv)
{
    bench::Options options;
    bool json = false, make = false, foldersGiven = false;
    double scale = 1;
    std::vector<Case> wanted;

    const std::vector<std::string> args = arguments(argc, argv);
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string &a = args[i];
        if (a == "--json") {
            json = true;
        } else if (a.starts_with("--")) {
            if (i + 1 == args.size())
                return usage(a + " needs a value");
            const std::string &value = args[++i];
            char *end = nullptr;
            const double number = std::strtod(value.c_str(), &end);
            const bool numeric = !value.empty() && *end == '\0' && number >= 0 && number <= 1e9;
            if (!numeric)
                return usage("bad value for " + a);
            else if (a == "--files")
                options.files = static_cast<uint64_t>(number);
            else if (a == "--folders")
                options.folders = static_cast<uint64_t>(number), foldersGiven = true;
            else if (a == "--runs" && number >= 1)
                options.runs = static_cast<unsigned>(number);
            else if (a == "--scale" && number > 0)
                scale = number;
            else
                return usage("bad option " + a);
        } else if (a == "make") {
            make = true;
        } else {
            const size_t before = wanted.size();
            for (const Case &c : kCases) {
                if (a == c.name || (a == "all" && std::strcmp(c.name, "mft") != 0 && std::strcmp(c.name, "floor") != 0))
                    wanted.push_back(c);
            }
            if (wanted.size() > before)
                continue;
            if ((wanted.empty() && !make) || !options.path.empty())
                return usage("unknown case " + a);
            options.path = qtx::normalizePath(a);
        }
    }
    if (make) {
        if (options.path.empty())
            return usage("make needs a folder");
        if (!foldersGiven)
            options.folders = 0;
        const uint64_t files = options.files ? options.files : options.folders ? 100 : 100000;
        if (!bench::makeTree(options.path, options.folders, files)) {
            std::fprintf(stderr, "qtx_bench: cannot create files in %s\n", options.path.c_str());
            return 2;
        }
        return 0;
    }
    if (wanted.empty())
        return usage("no case given");

    bench::Report report(json, scale);
    bool ran = true;
    for (const Case &c : wanted)
        ran = c.run(options, report) && ran;
    const bool within = report.finish();
    return !ran ? 2 : within ? 0 : 1;
}

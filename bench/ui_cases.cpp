#include "ui_cases.h"

#include "core/os.h"
#include "core/utf.h"
#include "dataset.h"

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace bench {

#ifdef _WIN32
std::string ownPath()
{
    wchar_t path[32768];
    const DWORD n = GetModuleFileNameW(nullptr, path, 32768);
    return qtx::toWtf8({reinterpret_cast<const char16_t *>(path), n});
}
#else
std::string ownPath()
{
    char path[4096];
    const ssize_t n = readlink("/proc/self/exe", path, sizeof path);
    return n > 0 ? std::string(path, static_cast<size_t>(n)) : std::string();
}
#endif

namespace {

#ifdef _WIN32
constexpr char kHelper[] = "qtx_uibench.exe";

std::string quoted(const std::string &text) { return '"' + text + '"'; } // no name contains a quote
std::FILE *openPipe(const std::string &command)
{
    const std::u16string wide = qtx::toUtf16('"' + command + '"'); // cmd drops the outer pair
    return _wpopen(reinterpret_cast<const wchar_t *>(wide.c_str()), L"rt");
}
int closePipe(std::FILE *pipe) { return _pclose(pipe); }
#else
constexpr char kHelper[] = "qtx_uibench";

std::string quoted(const std::string &text)
{
    std::string out = "'";
    for (const char c : text)
        out += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return out + "'";
}
std::FILE *openPipe(const std::string &command) { return popen(command.c_str(), "r"); }
int closePipe(std::FILE *pipe) { return pclose(pipe); }
#endif

bool runHelper(const std::string &mode, const std::string &folder, const std::function<void(const std::string &)> &line)
{
    const std::string helper = qtx::joinPath(qtx::parentPath(ownPath()), kHelper);
    std::FILE *probe = qtx::openFile(helper, "rb");
    if (!probe) {
        std::fprintf(stderr, "qtx_bench: %s is not there; build with QTX_BUILD_APP\n", helper.c_str());
        return false;
    }
    std::fclose(probe);
    std::FILE *pipe = openPipe(quoted(helper) + " " + mode + " " + quoted(folder));
    if (!pipe)
        return false;
    char text[256];
    while (std::fgets(text, sizeof text, pipe))
        line(text);
    if (closePipe(pipe) == 0)
        return true;
    std::fprintf(stderr, "qtx_bench: %s %s failed\n", kHelper, mode.c_str());
    return false;
}

} // namespace

bool paintCase(const Options &o, Report &report)
{
    const std::string path = o.path.empty() ? cachedTree(0, o.files ? o.files : 100000) : o.path;
    std::map<std::string, std::vector<double>> samples;
    const bool ran = runHelper("paint", path, [&](const std::string &line) {
        const size_t space = line.find(' ');
        if (space != std::string::npos)
            samples[line.substr(0, space)].push_back(std::strtod(line.c_str() + space, nullptr));
    });
    if (!ran || samples.empty())
        return false;
    for (const auto &[name, ms] : samples) {
        report.add("paint " + name + ": p50", ms, 4);
        report.add("paint " + name + ": p99", ms, 8, Judge::P99);
    }
    return true;
}

// From starting the process, libraries included, until the folder is on screen.
bool startCase(const Options &o, Report &report)
{
    const std::string path = o.path.empty() ? cachedTree(0, o.files ? o.files : 1000) : o.path;
    std::vector<double> ms;
    for (unsigned run = 0; run <= o.runs; ++run) {
        const Timer timer;
        double painted = 0;
        if (!runHelper("start", path, [&](const std::string &line) {
                if (line.starts_with("painted"))
                    painted = timer.ms();
            }) || painted == 0)
            return false;
        if (run) // the first one loads the libraries from disk
            ms.push_back(painted);
    }
    report.add("start to first painted folder", ms, 300);
    return true;
}

} // namespace bench

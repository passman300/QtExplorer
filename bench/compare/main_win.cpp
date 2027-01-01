// qtx_compare: measures file managers from outside, all in the same way. See README.md.
#include "win.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <timeapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <thread>

namespace compare {

namespace fs = std::filesystem;

namespace {

struct Options {
    int runs = 5, small = 100, medium = 10000, large = 100000, copy = 10000, remove = 5000;
    std::vector<std::string> apps, tests;
    std::string out, config;
    bool doDelete = false, yes = false, gdi = false, pictures = true, selfTest = false, list = false;
    double timeoutMs = 60000;
};

constexpr char kUsage[] =
    "qtx_compare [options]\n"
    "  --runs N            repeated runs of each test (5)\n"
    "  --apps a,b          only these, by their id in apps.json\n"
    "  --tests a,b         of: small, medium, large, running, copy\n"
    "  --delete            also measure deleting; uses the real Recycle Bin and empties it\n"
    "                      of the files that this tool made, and of nothing else\n"
    "  --sizes S,M,L       files in the three folders (100,10000,100000)\n"
    "  --copy N            files to copy (10000)\n"
    "  --delete-files N    files to delete (5000)\n"
    "  --out FOLDER        where the report goes\n"
    "  --config FILE       instead of the apps.json beside this program\n"
    "  --no-pictures       no screenshots in the report\n"
    "  --gdi               do not use Desktop Duplication\n"
    "  --yes               start without asking\n"
    "  --list              show what is installed, and end\n"
    "  --self-test         check the measuring against a window with known times, and end\n"
    "Esc stops and cleans up.\n";

std::string leaf(const std::string &path) { return narrow(fs::path(wide(path)).filename().wstring()); }

// ---- test files ----

class Data {
public:
    Data()
    {
        wchar_t temp[MAX_PATH + 1], full[32768];
        GetTempPathW(MAX_PATH + 1, temp);
        base_ = fs::path(std::wstring(full, GetLongPathNameW(temp, full, 32768)));
        std::error_code error;
        for (const auto &old : fs::directory_iterator(base_, error)) { // of a run that was killed
            if (old.path().filename().wstring().starts_with(L"qtx-compare-") && fs::exists(old.path() / kMarker, error))
                fs::remove_all(old.path(), error);
        }
        std::random_device random;
        token_ = std::to_string(1000 + random() % 9000);
        root_ = base_ / (L"qtx-compare-" + std::to_wstring(random()));
        fs::create_directories(root_);
        std::ofstream(root_ / kMarker) << "Made by qtx_compare. Can be deleted.\n";
    }
    ~Data()
    {
        std::error_code error;
        for (int i = 0; i < 20; ++i, Sleep(250)) {
            fs::remove_all(root_, error);
            if (!fs::exists(root_, error))
                return;
        }
        std::printf("Could not delete %s. Delete it by hand.\n", root().c_str());
    }
    std::string root() const { return narrow(root_.wstring()); }
    // Without .txt, which Windows may hide. Sorted by name it is at the top.
    std::string firstFile() const { return "0000 first " + token_; }

    std::string folder(const std::string &name, int files, int bytes)
    {
        const fs::path dir = root_ / wide("qc " + name + " " + token_);
        fs::create_directories(dir);
        static const wchar_t *const kWords[] = {L"report", L"invoice", L"notes", L"backup", L"table", L"draft", L"index", L"summary"};
        static const wchar_t *const kKinds[] = {L"txt", L"log", L"csv", L"json", L"dat", L"ini"}; // none has a thumbnail
        std::atomic<int> next{1};
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&] {
                std::string content(size_t(bytes), 'x');
                for (int i; (i = next++) < files;) {
                    const unsigned mixed = unsigned(i) * 2654435761u; // so that the disk's order is not the sorted one
                    write(dir / (std::wstring(kWords[mixed >> 29]) + L" " + std::to_wstring(mixed >> 8) + L"-" + std::to_wstring(i) + L"." + kKinds[i % 6]),
                          content.data(), size_t(1 + i * 37 % bytes));
                }
            });
        }
        for (std::thread &t : threads)
            t.join();
        if (files > 0)
            write(dir / wide(firstFile() + ".txt"), "first", 5);
        return narrow(dir.wstring());
    }

private:
    static constexpr const wchar_t *kMarker = L"made-by-qtx-compare.txt";
    static void write(const fs::path &path, const char *data, size_t size)
    {
        const Handle file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        DWORD n = 0;
        if (!file || !WriteFile(file.h, data, DWORD(size), &n, nullptr))
            throw std::runtime_error("cannot write the test files; is the disk full?");
    }
    fs::path base_, root_;
    std::string token_;
};

struct Total {
    int files = 0;
    uint64_t bytes = 0;
    bool operator==(const Total &) const = default;
};
Total totalOf(const std::string &folder)
{
    Total out;
    WIN32_FIND_DATAW data;
    const HANDLE find = FindFirstFileExW((wide(folder) + L"\\*").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (find == INVALID_HANDLE_VALUE)
        return out;
    do {
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        ++out.files;
        out.bytes += uint64_t(data.nFileSizeHigh) << 32 | data.nFileSizeLow;
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return out;
}

// ---- watching ----

struct Watched {
    std::vector<Frame> frames;
    double window = -1, settled = -1;
    bool stillBusy = false;
    std::string problem;
    Picture last;
    HWND hwnd = nullptr;
    int missed = 0;
};

// From `began` until the app has finished. `running`: its window if it is open already.
Watched watch(Screen &screen, Session &session, int64_t began, const Picture &before, HWND running, double timeoutMs)
{
    Watched out;
    const double scale = GetDpiForSystem() / 96.0;
    SettleDetector detector({.minPixels = uint32_t(120 * scale * scale)});
    Picture now;
    out.hwnd = running;
    if (running)
        screen.grab(frameOf(running), out.last);
    const int missedBefore = screen.missed;
    double lastFind = -100, lastCpu = 0, cpu = session.cpuSeconds(), firstSeen = -1;
    for (;;) {
        stopIfAsked();
        int64_t when = 0;
        const bool fresh = screen.next(when);
        const double ms = msBetween(began, ticks());
        if (!out.hwnd || ms - lastFind >= 50) {
            lastFind = ms;
            if (const HWND w = session.window(); w && w != out.hwnd) {
                out.hwnd = w;
                out.last = {};
            }
        }
        if (fresh && out.hwnd && when > began) {
            const RECT r = frameOf(out.hwnd);
            const double at = msBetween(began, when);
            if (screen.grab(r, now)) {
                const bool same = now.width == out.last.width && now.height == out.last.height;
                const uint32_t all = uint32_t(now.width) * uint32_t(now.height);
                const uint32_t changed = same ? changedPixels(now.pixels.data(), out.last.pixels.data(), now.width, now.height, now.width * 4, now.width * 4) : all;
                if (firstSeen < 0)
                    firstSeen = at;
                if (out.window < 0 && !running && !before.pixels.empty() && r.left >= 0 && r.top >= 0 && r.left + now.width <= before.width && r.top + now.height <= before.height) {
                    const uint8_t *behind = before.pixels.data() + (size_t(r.top) * size_t(before.width) + size_t(r.left)) * 4;
                    if (changedPixels(now.pixels.data(), behind, now.width, now.height, now.width * 4, before.width * 4) > all / 10)
                        out.window = at;
                }
                if (changed) {
                    if (out.frames.size() >= 600)
                        out.frames.erase(out.frames.begin() + 300); // keeps the start and the end
                    out.frames.push_back({at, changed, makeCells(now.pixels.data(), now.width, now.height, now.width * 4)});
                    detector.frame(at, changed);
                    std::swap(out.last, now);
                }
            }
        }
        if (ms - lastCpu >= 200) {
            const double used = session.cpuSeconds();
            detector.tick(ms, (used - cpu) * 1000 > 0.1 * (ms - lastCpu));
            cpu = used;
            lastCpu = ms;
        }
        if (detector.settled())
            break;
        if (ms > timeoutMs) {
            out.problem = !out.hwnd ? "no window within the time limit" : detector.anything() ? "not finished within the time limit" : "nothing changed on the screen";
            return out;
        }
    }
    out.settled = detector.at();
    out.missed = screen.missed - missedBefore;
    out.stillBusy = detector.wasBusy();
    if (out.window < 0)
        out.window = firstSeen;
    const RECT r = frameOf(out.hwnd);
    if (r.left < 0 || r.top < 0 || r.right > GetSystemMetrics(SM_CXSCREEN) || r.bottom > GetSystemMetrics(SM_CYSCREEN))
        out.problem = "its window is not completely on the main screen";
    else if (const std::string text = session.dialog(); !text.empty())
        out.problem = "it showed a message: " + text;
    else if (covered(out.hwnd))
        out.problem = "another window covered it";
    else if (userInterfered())
        out.problem = "the mouse or the keyboard was used";
    return out;
}

// ---- the tests ----

class Bench {
public:
    Bench(Screen &screen, const Options &options, Data &data) : screen_(screen), o_(options), data_(data) {}

    std::string small, medium, large, empty, source;
    Total sourceTotal;
    std::map<std::string, Cells> emptyLooks; // by app
    std::map<std::string, std::string> windowSizes;
    struct Waiting { // runs before the look of the empty folder is known
        size_t run;
        std::vector<Frame> frames;
    };
    std::vector<std::pair<std::string, Waiting>> waiting;
    std::map<std::string, Report::Picture> pictures;
    int missed = 0;

    Picture background()
    {
        // Two compositions, so that the last window is gone.
        Sleep(400);
        int64_t when = 0;
        for (int i = 0; i < 10; ++i)
            screen_.next(when);
        Picture p;
        screen_.grab({0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)}, p);
        return p;
    }

    // Learns what the app looks like without files.
    std::string learnEmpty(const App &app, const std::string &path)
    {
        Session session(app, path);
        const Picture before = background();
        int64_t began = 0;
        std::string problem;
        forgetInput();
        if (!session.start(empty, began, problem))
            return problem;
        Watched w = watch(screen_, session, began, before, nullptr, o_.timeoutMs);
        if (!w.problem.empty())
            return w.problem;
        emptyLooks[app.id] = w.frames.back().cells;
        const RECT r = frameOf(w.hwnd);
        windowSizes[app.id] = std::to_string(r.right - r.left) + " x " + std::to_string(r.bottom - r.top);
        return {};
    }

    // Gives the window of every app one size, which they remember. `back` gives the old one
    // again. Without this, a small window would win.
    void resize(const App &app, const std::string &path, bool back)
    {
        if (back && !oldSizes_.contains(app.id))
            return;
        Session session(app, path);
        int64_t began = 0;
        std::string problem;
        if (!session.start(empty, began, problem))
            return;
        HWND w = nullptr;
        for (int i = 0; i < 200 && !(w = session.window()); ++i)
            Sleep(50);
        if (!w)
            return;
        Sleep(1500);
        if (back) {
            SetWindowPlacement(w, &oldSizes_[app.id]);
        } else {
            WINDOWPLACEMENT old{};
            old.length = sizeof old;
            if (GetWindowPlacement(w, &old))
                oldSizes_[app.id] = old;
            ShowWindow(w, SW_SHOWNORMAL);
            Sleep(400); // until the window has stopped moving
            RECT area{}, all{};
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
            const LONG dpi = LONG(GetDpiForSystem());
            const LONG width = std::min(1200 * dpi / 96, area.right - area.left - 40), height = std::min(800 * dpi / 96, area.bottom - area.top - 40);
            GetWindowRect(w, &all);
            const RECT seen = frameOf(w); // the rest is an invisible border
            SetWindowPos(w, nullptr, area.left + 20 - (seen.left - all.left), area.top + 20 - (seen.top - all.top),
                         width + (seen.left - all.left) + (all.right - seen.right), height + (seen.top - all.top) + (all.bottom - seen.bottom),
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        Sleep(1000);
    }

    Run run(const App &app, const std::string &path, const Step &step, size_t index)
    {
        Run out{step.app, step.test, step.round, {}, {}, {}};
        if (!app.explorer && isRunning(path)) {
            out.problem = "it was running already";
            return out;
        }
        Session session(app, path);
        if (step.test == "copy" || step.test == "delete")
            files(session, out);
        else
            open(app, session, out, index);
        if (!session.close() && out.note.empty())
            out.note = "did not close by itself";
        return out;
    }

private:
    void open(const App &app, Session &session, Run &out, size_t index)
    {
        const std::string &folder = out.test == "small" || out.test == "running" ? small : out.test == "medium" ? medium : large;
        Picture before = background();
        int64_t began = 0;
        forgetInput();
        if (!session.start(folder, began, out.problem))
            return;
        Watched w = watch(screen_, session, began, before, nullptr, o_.timeoutMs);
        missed += w.missed;
        std::string shown = folder;
        if (w.problem.empty() && out.test == "running") {
            shown = medium;
            const HWND first = w.hwnd;
            forgetInput();
            if (!session.start(medium, began, out.problem))
                return;
            w = watch(screen_, session, began, {}, first, o_.timeoutMs);
            missed += w.missed;
            out.note = w.hwnd == first ? "in the same window" : "in a new window";
        }
        if (!(out.problem = w.problem).empty())
            return;
        if (w.stillBusy)
            out.note += std::string(out.note.empty() ? "" : "; ") + "went on computing without a visible change";
        out.values["settled"] = w.settled;
        if (const auto at = mostlyDone(w.frames))
            out.values["mostly"] = *at;
        // How much of the window the last change touched. Not a result, but it tells whether
        // the app was finished long before in all but a detail.
        for (const Frame &f : w.frames) {
            if (f.ms == w.settled)
                out.values["lastPart"] = 100.0 * f.changed / std::max(1, w.last.width * w.last.height);
        }
        if (out.test != "running")
            out.values["window"] = w.window;
        if (out.test == "large") {
            out.values["cpu"] = session.cpuSeconds();
            const double used = session.cpuSeconds();
            for (int i = 0; i < 50; ++i, Sleep(100))
                stopIfAsked();
            out.values["idle"] = (session.cpuSeconds() - used) / 5 * 100;
            out.values["memory"] = session.memoryMb();
        }
        // Only now, because asking changes what an app does.
        switch (showsAny(w.hwnd, {leaf(shown), data_.firstFile()})) {
        case Shows::Yes:
            break;
        case Shows::No:
            out.problem = "it shows another folder";
            return;
        case Shows::Unknown:
            out.note += std::string(out.note.empty() ? "" : "; ") + "the folder could not be confirmed, see the picture";
        }
        if (o_.pictures && out.test == "medium" && !pictures.contains(app.id))
            pictures[app.id] = {app.name, asPng(w.last, w.last.width > 1500 ? 2 : 1)};
        if (out.test == "running")
            return;
        if (const auto look = emptyLooks.find(app.id); look != emptyLooks.end())
            content(out, w.frames, look->second);
        else
            waiting.push_back({app.id, {index, std::move(w.frames)}});
    }

public:
    static void content(Run &out, const std::vector<Frame> &frames, const Cells &look)
    {
        if (const auto at = firstContent(frames, look))
            out.values["content"] = *at;
        else if (!frames.empty() && frames.back().cells.sameSize(look))
            out.problem = "no files appeared";
        else
            out.note += std::string(out.note.empty() ? "" : "; ") + "its window had another size than before";
    }

private:
    void files(Session &session, Run &out)
    {
        const bool copy = out.test == "copy";
        const std::string folder = data_.folder((copy ? "target " : "remove ") + std::to_string(++made_), copy ? 1 : o_.remove, 100);
        const Picture before = background();
        int64_t began = 0;
        forgetInput();
        if (!session.start(folder, began, out.problem))
            return;
        Watched w = watch(screen_, session, began, before, nullptr, o_.timeoutMs);
        if (!(out.problem = w.problem).empty())
            return;
        // Keys go to whatever is open, so there must be no doubt. Either a click on the file
        // that only our folder has, which also picks the right half of a window with two
        // lists, or the title names the folder, and then the keys go where the app itself
        // put them.
        if (copy && !putFilesOnClipboard(sourceFiles())) {
            out.problem = "the clipboard was in use";
            return;
        }
        if (!bringToFront(w.hwnd)) {
            out.problem = "its window did not come to the front";
            return;
        }
        if (!clickItem(w.hwnd, data_.firstFile()) && !titleNames(w.hwnd, leaf(folder))) {
            out.problem = "it does not tell which folder is open, so no keys were sent";
            return;
        }
        Sleep(300);
        if (!copy) {
            press({VK_CONTROL, 'A'});
            Sleep(700);
        }
        if (GetForegroundWindow() != w.hwnd) {
            out.problem = "another window came to the front";
            return;
        }
        const Total start = totalOf(folder), goal = copy ? Total{sourceTotal.files + start.files, sourceTotal.bytes + start.bytes} : Total{};
        began = ticks();
        if (copy)
            press({VK_CONTROL, 'V'});
        else
            press({VK_DELETE});
        Total now = start;
        double lastChange = 0;
        for (;;) {
            stopIfAsked();
            const Total t = totalOf(folder);
            const double ms = msBetween(began, ticks());
            if (t == goal) {
                out.values["done"] = ms;
                break;
            }
            if (!(t == now))
                lastChange = ms;
            now = t;
            if (ms - lastChange > (now == start ? 15000 : 30000) || ms > 600000) {
                const std::string text = session.dialog();
                out.problem = !text.empty() ? "it asked: " + text
                    : now == start           ? std::string(copy ? "nothing was copied" : "nothing was deleted; it may ask first")
                                             : "it stopped at " + std::to_string(now.files) + " files";
                break;
            }
            Sleep(t.files > 2000 ? 1 : 3);
        }
        if (out.problem.empty() && userInterfered())
            out.problem = "the mouse or the keyboard was used";
        if (out.problem.empty() && copy && !sameContent(folder))
            out.problem = "a copied file had other content";
        session.close();
        if (!copy) {
            const int binned = emptyBinOf(data_.root());
            if (out.problem.empty() && binned < o_.remove)
                out.note = "only " + std::to_string(binned) + " files were in the Recycle Bin";
        }
        std::error_code error;
        fs::remove_all(wide(folder), error);
    }

    std::vector<std::string> sourceFiles() const
    {
        std::vector<std::string> out;
        for (const auto &e : fs::directory_iterator(wide(source)))
            out.push_back(narrow(e.path().wstring()));
        return out;
    }

    // Programs may set the size before they write, so a sample is read.
    bool sameContent(const std::string &folder) const
    {
        int n = 0;
        for (const auto &e : fs::directory_iterator(wide(source))) {
            if (n++ % 97)
                continue;
            const auto read = [](const fs::path &p) {
                std::ifstream in(p, std::ios::binary);
                return std::string(std::istreambuf_iterator<char>(in), {});
            };
            if (read(e.path()) != read(fs::path(wide(folder)) / e.path().filename()))
                return false;
        }
        return true;
    }

    Screen &screen_;
    const Options &o_;
    Data &data_;
    int made_ = 0;
    std::map<std::string, WINDOWPLACEMENT> oldSizes_;
};

// ---- checking the measure ----

struct Check {
    bool ok = false;
    std::string text;
};
// A window of our own paints at times that it writes down. The same code watches it.
Check selfTest(Screen &screen, Data &data, int runs)
{
    wchar_t self[32768];
    GetModuleFileNameW(nullptr, self, 32768);
    App probe;
    probe.id = "probe";
    const double frame = 1000 / refreshHz();
    std::vector<double> errors[3];
    Cells look;
    for (int i = 0; i <= runs; ++i) {
        probe.args = {i ? "--test-window" : "--test-window-empty", "{folder}"};
        Session session(probe, narrow(self));
        Sleep(400);
        int64_t when = 0, began = 0;
        for (int n = 0; n < 10; ++n)
            screen.next(when);
        Picture before;
        screen.grab({0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)}, before);
        const std::string log = data.root() + "\\probe" + std::to_string(i) + ".txt";
        std::string problem;
        forgetInput();
        if (!session.start(log, began, problem))
            return {false, "the test window did not start: " + problem};
        const Watched w = watch(screen, session, began, before, nullptr, 20000);
        if (!w.problem.empty())
            return {false, "the test window could not be watched: " + w.problem};
        session.close();
        if (i == 0) {
            look = w.frames.back().cells;
            continue;
        }
        int64_t shown = 0, content = 0, last = 0;
        std::ifstream(fs::path(wide(log))) >> shown >> content >> last;
        const auto seen = firstContent(w.frames, look);
        if (!last || !seen)
            return {false, last ? "the content of the test window was not recognised" : "the test window kept no record"};
        errors[0].push_back(w.window - msBetween(began, shown));
        errors[1].push_back(*seen - msBetween(began, content));
        errors[2].push_back(w.settled - msBetween(began, last));
    }
    Check out;
    char text[400];
    double worst = 0;
    for (const int k : {1, 2}) {
        for (const double e : errors[k])
            worst = std::max(worst, std::abs(e));
    }
    out.ok = worst <= 2 * frame + 1;
    std::snprintf(text, sizeof text,
                  "With %s, a window with known paint times was measured %.1f ms late for its first picture, %.1f ms for its content and %.1f ms for its last change (medians of %d). "
                  "The largest error of the last two was %.1f ms; one frame takes %.1f ms.",
                  screen.name(), median(errors[0]), median(errors[1]), median(errors[2]), runs, worst, frame);
    out.text = text;
    return out;
}

// ---- program ----

std::vector<std::string> split(const std::string &text)
{
    std::vector<std::string> out;
    std::istringstream in(text);
    for (std::string part; std::getline(in, part, ',');)
        out.push_back(part);
    return out;
}

bool readOptions(const std::vector<std::string> &args, Options &o)
{
    const auto number = [](const std::string &s, int low, int high) {
        const int n = std::atoi(s.c_str());
        if (n < low || n > high)
            throw std::runtime_error("bad number " + s);
        return n;
    };
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string &a = args[i];
        const auto value = [&]() -> const std::string & {
            if (i + 1 >= args.size())
                throw std::runtime_error(a + " needs a value");
            return args[++i];
        };
        if (a == "--runs")
            o.runs = number(value(), 1, 100);
        else if (a == "--apps")
            o.apps = split(value());
        else if (a == "--tests")
            o.tests = split(value());
        else if (a == "--delete")
            o.doDelete = true;
        else if (a == "--sizes") {
            const auto s = split(value());
            if (s.size() != 3)
                throw std::runtime_error("--sizes needs three numbers");
            o.small = number(s[0], 50, 1000000);
            o.medium = number(s[1], 50, 1000000);
            o.large = number(s[2], 50, 1000000);
        } else if (a == "--copy")
            o.copy = number(value(), 10, 200000);
        else if (a == "--delete-files")
            o.remove = number(value(), 50, 50000);
        else if (a == "--out")
            o.out = value();
        else if (a == "--config")
            o.config = value();
        else if (a == "--no-pictures")
            o.pictures = false;
        else if (a == "--gdi")
            o.gdi = true;
        else if (a == "--yes")
            o.yes = true;
        else if (a == "--list")
            o.list = true;
        else if (a == "--self-test")
            o.selfTest = true;
        else
            return false;
    }
    return true;
}

std::string readText(const std::string &path)
{
    std::ifstream in(fs::path(wide(path)), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

// Puts our console away while we measure, and brings it back.
class ConsoleAway {
public:
    ConsoleAway() : window_(GetAncestor(GetConsoleWindow(), GA_ROOTOWNER))
    {
        if (window_ && IsWindowVisible(window_))
            ShowWindow(window_, SW_MINIMIZE);
        else
            window_ = nullptr;
    }
    ~ConsoleAway()
    {
        if (window_)
            ShowWindow(window_, SW_RESTORE);
    }

private:
    HWND window_;
};

// Text on the clipboard comes back at the end; other things cannot be kept.
class ClipboardKeeper {
public:
    ClipboardKeeper()
    {
        if (!OpenClipboard(nullptr))
            return;
        if (const HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
            if (const auto *p = static_cast<const wchar_t *>(GlobalLock(h)))
                text_ = p;
            GlobalUnlock(h);
        }
        CloseClipboard();
    }
    ~ClipboardKeeper()
    {
        if (!OpenClipboard(nullptr))
            return;
        EmptyClipboard();
        if (!text_.empty()) {
            const HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (text_.size() + 1) * sizeof(wchar_t));
            std::copy_n(text_.c_str(), text_.size() + 1, static_cast<wchar_t *>(GlobalLock(h)));
            GlobalUnlock(h);
            SetClipboardData(CF_UNICODETEXT, h);
        }
        CloseClipboard();
    }

private:
    std::wstring text_;
};

int compareAll(const std::vector<std::string> &args)
{
    Options o;
    if (!readOptions(args, o)) {
        std::fputs(kUsage, stderr);
        return 2;
    }
    wchar_t self[32768];
    GetModuleFileNameW(nullptr, self, 32768);
    const fs::path here = fs::path(self).parent_path();

    Report report;
    std::vector<App> apps;
    std::map<std::string, std::string> paths;
    if (!o.selfTest) {
        const std::string config = o.config.empty() ? narrow((here / L"apps.json").wstring()) : o.config;
        std::string error;
        if (!readApps(readText(config), apps, error))
            throw std::runtime_error(config + ": " + error);
        if (!o.apps.empty()) {
            for (const std::string &id : o.apps) {
                if (std::ranges::none_of(apps, [&](const App &a) { return a.id == id; }))
                    throw std::runtime_error("there is no app " + id + " in apps.json");
            }
            std::erase_if(apps, [&](const App &a) { return std::ranges::find(o.apps, a.id) == o.apps.end(); });
        }
        for (const App &a : apps) {
            Found f = findApp(a);
            if (f.problem.empty() && !a.explorer && isRunning(f.path))
                f.problem = "it is running; close it, also beside the clock, and start again";
            report.apps.push_back({a.id, a.name, f.version, f.path, f.sha256, f.problem});
            if (f.problem.empty())
                paths[a.id] = f.path;
            std::printf("%-14s %s\n", a.name.c_str(), f.problem.empty() ? (f.version + "  " + f.path).c_str() : f.problem.c_str());
        }
        if (o.list)
            return 0;
        if (paths.empty())
            throw std::runtime_error("none of the apps was found");
    }

    std::vector<std::string> tests{"small", "medium", "large", "running", "copy"};
    for (const std::string &t : o.tests) {
        if (std::ranges::find(tests, t) == tests.end())
            throw std::runtime_error("unknown test " + t);
    }
    if (!o.tests.empty())
        std::erase_if(tests, [&](const std::string &t) { return std::ranges::find(o.tests, t) == o.tests.end(); });
    if (o.doDelete)
        tests.push_back("delete");
    if (!o.yes && !o.selfTest) {
        std::printf("\nThis opens and closes the apps about %d times. Close other programs first.\n"
                    "Then do not touch the mouse or the keyboard, except Esc to stop.\n", int(paths.size()) * (o.runs * int(tests.size()) + 2));
        if (o.doDelete)
            std::printf("--delete moves %d generated files at a time to the Recycle Bin and then removes those again.\n", o.remove);
        std::printf("Press Enter to start. ");
        if (std::getchar() == EOF)
            throw Stopped{};
    }

    Data data;
    std::string why;
    const std::unique_ptr<Screen> screen = openScreen(o.gdi, why);
    std::printf("Watching the screen with %s%s\n", screen->name(), why.empty() ? "" : (", because Desktop Duplication is not available: " + why).c_str());
    std::fflush(stdout);
    Check check;
    {
        const ConsoleAway away;
        GetAsyncKeyState(VK_ESCAPE);
        check = selfTest(*screen, data, 5);
    }
    std::printf("%s\n", check.text.c_str());
    if (o.selfTest)
        return check.ok ? 0 : 1;

    std::printf("Making the test files...\n");
    std::fflush(stdout);
    Bench bench(*screen, o, data);
    bench.small = data.folder("small", o.small, 300);
    bench.medium = data.folder("medium", o.medium, 300);
    bench.empty = data.folder("empty", 0, 1);
    if (std::ranges::find(tests, "large") != tests.end())
        bench.large = data.folder("large", o.large, 300);
    if (std::ranges::find(tests, "copy") != tests.end()) {
        bench.source = data.folder("source", o.copy + 1, 16000);
        fs::remove(fs::path(wide(bench.source)) / wide(data.firstFile() + ".txt")); // the target has one
        bench.sourceTotal = totalOf(bench.source);
    }
    report.machine = describeMachine(data.root());
    report.machine.emplace_back("Screen watched with", screen->name());
    report.machine.emplace_back("Test", std::to_string(o.runs) + " repeated runs, in random order");
    Sleep(3000); // the disk still writes

    std::unique_ptr<ClipboardKeeper> clipboard;
    if (!bench.source.empty())
        clipboard = std::make_unique<ClipboardKeeper>();
    std::vector<std::string> ids;
    for (const App &a : apps) {
        if (paths.contains(a.id))
            ids.push_back(a.id);
    }
    const auto byId = [&](const std::string &id) -> const App & { return *std::ranges::find(apps, id, &App::id); };
    const std::vector<Step> plan = makePlan(ids, tests, o.runs, std::random_device()());
    bool stopped = false;
    try {
        const ConsoleAway away;
        size_t n = 0;
        int round = -1;
        for (const Step &s : plan) {
            if (round == -1 && s.round > 0) { // after the first starts, which must stay the first
                const auto learn = [&](const std::string &id) {
                    std::string problem = bench.learnEmpty(byId(id), paths[id]);
                    if (!problem.empty())
                        problem = bench.learnEmpty(byId(id), paths[id]);
                    if (!problem.empty())
                        std::printf("%s with an empty folder: %s\n", id.c_str(), problem.c_str());
                };
                std::ranges::for_each(ids, learn);
                for (const auto &[id, w] : bench.waiting) {
                    if (const auto look = bench.emptyLooks.find(id); look != bench.emptyLooks.end())
                        Bench::content(report.runs[w.run], w.frames, look->second);
                }
                bench.waiting.clear();
                bench.emptyLooks.clear();
                for (const std::string &id : ids) {
                    stopIfAsked();
                    bench.resize(byId(id), paths[id], false);
                }
                std::ranges::for_each(ids, learn);
                round = s.round;
            }
            Run r = bench.run(byId(s.app), paths[s.app], s, report.runs.size());
            std::printf("%3zu/%zu  %-12s %-8s", ++n, plan.size(), s.app.c_str(), s.test.c_str());
            for (const auto &[key, v] : r.values)
                std::printf("  %s %.1f", key.c_str(), v);
            std::printf("%s%s%s%s\n", r.problem.empty() ? "" : "  DOES NOT COUNT: ", r.problem.c_str(), r.note.empty() ? "" : "  note: ", r.note.c_str());
            std::fflush(stdout);
            report.runs.push_back(std::move(r));
        }
    } catch (const Stopped &) {
        stopped = true;
        std::printf("Stopped. The report holds what was measured until then.\n");
    }
    std::printf("Giving the windows their old sizes again...\n");
    std::fflush(stdout);
    for (const std::string &id : ids)
        bench.resize(byId(id), paths[id], true);

    const auto text = [](int v) { return std::to_string(v) + " files"; };
    report.titles = {{"small", text(o.small)}, {"medium", text(o.medium)}, {"large", text(o.large)}, {"running", text(o.medium)}, {"copy", text(o.copy)}, {"delete", text(o.remove)}};
    for (const std::string &id : ids) {
        if (bench.pictures.contains(id))
            report.pictures.push_back(bench.pictures[id]);
    }
    std::vector<std::string> &d = report.doubts;
    if (stopped)
        d.push_back("The comparison was stopped before its end.");
    d.push_back(check.text + (check.ok ? "" : " That is more than two frames, so small differences here mean nothing."));
    if (!why.empty() || o.gdi)
        d.push_back("Desktop Duplication was not used, so times are up to a frame less exact.");
    if (elevated())
        d.push_back("The comparison ran as administrator, which is not how these apps normally run.");
    std::string sizes;
    for (const auto &[id, size] : bench.windowSizes)
        sizes += (sizes.empty() ? "" : ", ") + byId(id).name + " " + size;
    d.push_back("The windows had these sizes in the repeated runs, and a larger one has more to draw: " + sizes + ". The first run had the size from before. Each app kept its own settings.");
    d.push_back("File Explorer is part of the running desktop, so the tests that start a program compare a start with merely opening a window. Look at the test with the app already open, too. Apps that can stay beside the clock open faster then than these starts say.");
    d.push_back("Apps that open the tabs of the last time again do that work in these starts. Turn it off in all of them, or in none.");
    d.push_back("An app counts as finished after its last visible change. A change smaller than a blinking cursor is not seen.");
    d.push_back("Copying counts as done when Windows lists every file with its full size. What is still in the cache then reaches the disk later, for every app.");
    d.push_back("The test files are new and in Windows' cache. Folders that were not opened for long take longer in every app.");
    for (const Report::Entry &a : report.apps) {
        int unsure = 0, unbinned = 0;
        std::vector<double> late, part;
        for (const Run &r : report.runs) {
            if (r.app == a.id && r.problem.empty() && r.round > 0 && r.values.contains("content") && r.values.contains("lastPart")) {
                late.push_back(r.values.at("settled") - r.values.at("content"));
                part.push_back(r.values.at("lastPart"));
            }
            unbinned += r.app == a.id && r.note.find("in the Recycle Bin") != std::string::npos;
        }
        if (median(late) > 200 && median(part) < 5) {
            char line[300];
            std::snprintf(line, sizeof line, "%s drew its files and %.0f ms later changed another %.1f %% of its window. Its times until finished come from that small change; see the 98 %% instead.",
                          a.name.c_str(), median(late), median(part));
            d.push_back(line);
        }
        if (unbinned)
            d.push_back(a.name + " did not move all deleted files to the Recycle Bin. Deleting for good is less work.");
        for (const Run &r : report.runs)
            unsure += r.app == a.id && r.note.find("could not be confirmed") != std::string::npos;
        if (unsure)
            d.push_back(a.name + " does not tell other programs which folder it shows. Compare the picture.");
    }
    if (bench.missed)
        d.push_back(std::to_string(bench.missed) + " pictures in the whole session went by unseen because the computer was busy.");

    fs::path out = o.out.empty() ? here / L"results" : fs::path(wide(o.out));
    std::error_code error;
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t stamp[64];
    swprintf(stamp, 64, L"%04d-%02d-%02d %02d-%02d-%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    if (!fs::create_directories(out / stamp, error)) { // such as below Program Files
        wchar_t local[MAX_PATH];
        GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
        out = fs::path(local) / L"qtx_compare";
        fs::create_directories(out / stamp);
    }
    out /= stamp;
    std::ofstream(out / L"report.html", std::ios::binary) << asHtml(report);
    std::ofstream(out / L"results.csv", std::ios::binary) << asCsv(report);
    std::ofstream(out / L"results.json", std::ios::binary) << asJson(report);
    std::printf("%s\nReport: %s\n", asText(report).c_str(), narrow((out / L"report.html").wstring()).c_str());
    if (!o.yes)
        ShellExecuteW(nullptr, L"open", (out / L"report.html").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return 0;
}

// ---- the window with known times ----

int stage = 0;
void paintStage(HDC dc, const RECT &r)
{
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    SetBkMode(dc, TRANSPARENT);
    TextOutW(dc, 20, 10, L"A test window of qtx_compare", 28);
    const int lines = stage == 1 ? 10 : stage == 2 ? 20 : stage == 3 ? 28 : 0;
    for (int i = 0; i < lines; ++i)
        TextOutW(dc, 200, 40 + i * 18, L"report 12345678 of the year 2026 and more.txt", 45);
}

} // namespace

int runTestWindow(const std::vector<std::string> &args)
{
    const bool empty = args[0] == "--test-window-empty";
    WNDCLASSW c{};
    c.lpfnWndProc = [](HWND w, UINT m, WPARAM wp, LPARAM lp) -> LRESULT {
        if (m == WM_DESTROY)
            return PostQuitMessage(0), 0;
        if (m == WM_PAINT) {
            PAINTSTRUCT ps;
            RECT r;
            GetClientRect(w, &r);
            paintStage(BeginPaint(w, &ps), r);
            EndPaint(w, &ps);
            return 0;
        }
        return DefWindowProcW(w, m, wp, lp);
    };
    c.hInstance = GetModuleHandleW(nullptr);
    c.lpszClassName = L"qtx_compare_probe";
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&c);
    const HWND w = CreateWindowW(c.lpszClassName, L"Test window", WS_OVERLAPPEDWINDOW, 60, 60, 800, 620, nullptr, nullptr, c.hInstance, nullptr);
    int64_t shown = 0, at[4] = {};
    Sleep(200);
    ShowWindow(w, SW_SHOWNORMAL);
    UpdateWindow(w);
    shown = ticks();
    const auto pump = [] {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT)
                return false;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        return true;
    };
    const int when[] = {0, 613, 811, 1087}; // no multiples of a frame
    ULONGLONG blink = 0;
    while (pump()) {
        if (!empty && stage < 3 && msBetween(shown, ticks()) >= when[stage + 1]) {
            ++stage;
            RECT r;
            GetClientRect(w, &r);
            const HDC dc = GetDC(w);
            paintStage(dc, r);
            GdiFlush();
            at[stage] = ticks();
            ReleaseDC(w, dc);
            if (stage == 3) // the caret below goes on
                std::ofstream(fs::path(wide(args[1]))) << shown << ' ' << at[1] << ' ' << at[3] << '\n';
        }
        if (GetTickCount64() / 500 != blink) { // must not count as a change
            blink = GetTickCount64() / 500;
            const HDC dc = GetDC(w);
            const RECT caret{20, 300, 22, 320};
            InvertRect(dc, &caret);
            ReleaseDC(w, dc);
        }
        Sleep(1);
    }
    return 0;
}

} // namespace compare

int main()
{
    using namespace compare;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> args;
    int n = 0;
    if (wchar_t **list = CommandLineToArgvW(GetCommandLineW(), &n)) {
        for (int i = 1; i < n; ++i)
            args.push_back(narrow(list[i]));
        LocalFree(list);
    }
    timeBeginPeriod(1);
    if (args.size() == 2 && args[0].starts_with("--test-window"))
        return runTestWindow(args);
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
        return 2;
    // Ctrl+C has to clean up as well.
    SetConsoleCtrlHandler([](DWORD) -> BOOL { return stopAsked = true, TRUE; }, TRUE);
    try {
        return compareAll(args);
    } catch (const Stopped &) {
        std::printf("Stopped.\n");
        return 3;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "qtx_compare: %s\n", e.what());
        return 2;
    }
}

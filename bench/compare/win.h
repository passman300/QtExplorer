#pragma once

#include "frames.h"
#include "results.h"

#include <windows.h>

#include <ole2.h> // left out by WIN32_LEAN_AND_MEAN
#undef small       // defined in there

#include <atomic>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace compare {

std::wstring wide(const std::string &);
std::string narrow(const std::wstring &);

inline int64_t ticks()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
double msBetween(int64_t from, int64_t to);

template <typename T>
class Com {
public:
    Com() = default;
    Com(const Com &) = delete;
    Com &operator=(const Com &) = delete;
    ~Com() { reset(); }
    void reset()
    {
        if (p_)
            p_->Release();
        p_ = nullptr;
    }
    T *operator->() const { return p_; }
    T *get() const { return p_; }
    explicit operator bool() const { return p_; }
    T **out()
    {
        reset();
        return &p_;
    }
    void **any() { return reinterpret_cast<void **>(out()); }

private:
    T *p_ = nullptr;
};

struct Handle {
    HANDLE h = nullptr;
    Handle(HANDLE value = nullptr) : h(value == INVALID_HANDLE_VALUE ? nullptr : value) {}
    Handle(Handle &&o) noexcept : h(std::exchange(o.h, nullptr)) {}
    Handle &operator=(Handle &&o) noexcept
    {
        std::swap(h, o.h);
        return *this;
    }
    ~Handle()
    {
        if (h)
            CloseHandle(h);
    }
    explicit operator bool() const { return h; }
};

// Thrown when the user pressed Esc; main() cleans up.
struct Stopped {};
extern std::atomic<bool> stopAsked; // by Ctrl+C
void stopIfAsked();

// ---- the screen ----

struct Picture {
    int width = 0, height = 0; // BGRA, rows without gaps
    std::vector<uint8_t> pixels;
};

// The main screen as it is shown, with the time at which Windows showed each picture.
class Screen {
public:
    virtual ~Screen() = default;
    virtual const char *name() const = 0;
    // Waits a few milliseconds for a new picture. `when` is in ticks().
    virtual bool next(int64_t &when) = 0;
    virtual bool grab(const RECT &, Picture &) = 0; // from the newest picture
    int missed = 0; // pictures that Windows showed in between without our seeing them
};
// Desktop Duplication, or GDI if that is refused or asked for.
std::unique_ptr<Screen> openScreen(bool gdi, std::string &why);
std::string asPng(const Picture &, int divideBy);

// ---- apps ----

struct Found {
    std::string path, problem, version, sha256;
};
Found findApp(const App &);

// One start of an app, and everything that start brought with it.
class Session {
public:
    Session(const App &app, std::string path);
    ~Session(); // closes what is still open
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    // Also used to start it again while it runs. `began` is taken just before.
    bool start(const std::string &folder, int64_t &began, std::string &problem);
    // The newest large window that this session opened, or null.
    HWND window();
    // A question or an error that the app shows, by its title. Empty if there is none.
    std::string dialog();
    double cpuSeconds(); // of all its processes since the first start
    double memoryMb();   // private working set; for Explorer the increase since the first start
    // Asks the window to close, then ends the processes that were started here. Never ends
    // explorer.exe.
    bool close();

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};
bool isRunning(const std::string &path); // the same program, started by anybody

RECT frameOf(HWND); // without the invisible border
bool covered(HWND);
enum class Shows { Yes, No, Unknown };
// Does the window name one of these? By its title, then by what it tells screen readers.
Shows showsAny(HWND, const std::vector<std::string> &names);
bool titleNames(HWND, const std::string &name);
// Clicks the item of this name, so that the keys go to the list that holds it.
bool clickItem(HWND, const std::string &name);

// ---- input ----

bool bringToFront(HWND);
void click(POINT);
void press(std::initializer_list<WORD> keys); // together
bool userInterfered(); // since the last call; our own input does not count
void forgetInput();

// ---- files and machine ----

bool putFilesOnClipboard(const std::vector<std::string> &paths);
// Removes what this tool put into the Recycle Bin: only items that came from below `folder`.
int emptyBinOf(const std::string &folder);
std::vector<std::pair<std::string, std::string>> describeMachine(const std::string &dataFolder);
bool elevated();
double refreshHz();

// The window with known paint times that checks the measuring. Returns an exit code.
int runTestWindow(const std::vector<std::string> &args);

} // namespace compare

#include "win.h"

#include <ole2.h> // the others need it, and WIN32_LEAN_AND_MEAN leaves it out

#include <bcrypt.h>
#include <dwmapi.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <uiautomation.h>

#include <algorithm>
#include <filesystem>
#include <map>

namespace compare {

namespace fs = std::filesystem;

std::wstring wide(const std::string &s)
{
    std::wstring out(size_t(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0)), 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), int(out.size()));
    return out;
}
std::string narrow(const std::wstring &s)
{
    std::string out(size_t(WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr)), 0);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), out.data(), int(out.size()), nullptr, nullptr);
    return out;
}
double msBetween(int64_t from, int64_t to)
{
    static const double perMs = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return double(f.QuadPart) / 1000;
    }();
    return double(to - from) / perMs;
}

// ---- finding ----

namespace {

std::wstring lower(std::wstring s)
{
    CharLowerBuffW(s.data(), DWORD(s.size()));
    return s;
}
std::wstring fileName(const std::wstring &path) { return lower(fs::path(path).filename().wstring()); }

bool isFile(const std::wstring &path)
{
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring fromRegistry(HKEY root, const std::wstring &program)
{
    wchar_t value[1024];
    DWORD bytes = sizeof value;
    const std::wstring key = L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\" + program;
    if (RegGetValueW(root, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, value, &bytes) != ERROR_SUCCESS)
        return {};
    std::wstring path = value;
    std::erase(path, L'"');
    return path;
}

std::wstring resolve(const std::string &pattern)
{
    std::wstring text = wide(pattern);
    if (const size_t at = text.find(L"%TOOL%"); at != std::wstring::npos) {
        wchar_t self[32768];
        GetModuleFileNameW(nullptr, self, 32768);
        text.replace(at, 6, fs::path(self).parent_path().wstring());
    }
    wchar_t full[32768];
    if (text.find(L'\\') == std::wstring::npos) {
        for (const HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
            if (const std::wstring path = fromRegistry(root, text); isFile(path))
                return path;
        }
        // Not SearchPath alone: it would look in the current folder first.
        wchar_t path[32768];
        return GetEnvironmentVariableW(L"PATH", path, 32768) && SearchPathW(path, text.c_str(), nullptr, 32768, full, nullptr) ? full : L"";
    }
    if (!ExpandEnvironmentStringsW(text.c_str(), full, 32768))
        return {};
    text = full;
    if (text.find(L'*') == std::wstring::npos) {
        std::error_code error;
        const fs::path clean = fs::weakly_canonical(text, error);
        return isFile(text) ? (error ? text : clean.wstring()) : L"";
    }
    // One folder with a pattern for the file; the newest wins. Not a setup program.
    WIN32_FIND_DATAW data;
    std::wstring best;
    FILETIME newest{};
    const HANDLE find = FindFirstFileW(text.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE)
        return {};
    do {
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && lower(data.cFileName).find(L"setup") == std::wstring::npos
            && CompareFileTime(&data.ftLastWriteTime, &newest) > 0) {
            newest = data.ftLastWriteTime;
            best = (fs::path(text).parent_path() / data.cFileName).wstring();
        }
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return best;
}

std::string versionOf(const std::wstring &path)
{
    DWORD zero = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &zero);
    std::vector<std::byte> data(size);
    VS_FIXEDFILEINFO *info = nullptr;
    UINT length = 0;
    if (!size || !GetFileVersionInfoW(path.c_str(), 0, size, data.data()) || !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void **>(&info), &length) || !length)
        return "unknown";
    char text[64];
    std::snprintf(text, sizeof text, "%u.%u.%u.%u", unsigned(HIWORD(info->dwFileVersionMS)), unsigned(LOWORD(info->dwFileVersionMS)),
                  unsigned(HIWORD(info->dwFileVersionLS)), unsigned(LOWORD(info->dwFileVersionLS)));
    return text;
}

std::string sha256Of(const std::wstring &path)
{
    const Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string out;
    if (file && BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
            std::vector<UCHAR> buffer(1 << 20);
            DWORD n = 0;
            while (ReadFile(file.h, buffer.data(), DWORD(buffer.size()), &n, nullptr) && n)
                BCryptHashData(hash, buffer.data(), n, 0);
            UCHAR digest[32];
            if (BCryptFinishHash(hash, digest, sizeof digest, 0) == 0) {
                for (const UCHAR b : digest) {
                    char two[3];
                    std::snprintf(two, sizeof two, "%02x", b);
                    out += two;
                }
            }
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    return out;
}

} // namespace

Found findApp(const App &app)
{
    Found out;
    if (!app.path.empty()) {
        out.path = narrow(resolve(app.path));
        if (out.path.empty())
            out.problem = "there is no program at the path in apps.json: " + app.path;
    } else {
        for (const std::string &pattern : app.find) {
            if (out.path = narrow(resolve(pattern)); !out.path.empty())
                break;
        }
        if (out.path.empty())
            out.problem = "not installed, or not where apps.json looks; add its \"path\" there";
    }
    if (!out.path.empty()) {
        out.version = versionOf(wide(out.path));
        out.sha256 = sha256Of(wide(out.path));
    }
    return out;
}

bool isRunning(const std::string &path)
{
    const std::wstring name = fileName(wide(path));
    const Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof entry;
    for (BOOL more = Process32FirstW(snapshot.h, &entry); more; more = Process32NextW(snapshot.h, &entry)) {
        if (lower(entry.szExeFile) == name)
            return true;
    }
    return false;
}

// ---- windows ----

RECT frameOf(HWND window)
{
    RECT r{};
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r)))
        GetWindowRect(window, &r);
    return r;
}

namespace {

std::wstring titleOf(HWND window)
{
    wchar_t text[1024];
    return {text, size_t(std::max(0, GetWindowTextW(window, text, 1024)))};
}
std::wstring classOf(HWND window)
{
    wchar_t text[256];
    return {text, size_t(std::max(0, GetClassNameW(window, text, 256)))};
}
bool shown(HWND window)
{
    DWORD cloaked = 0;
    DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    return IsWindowVisible(window) && !IsIconic(window) && !cloaked;
}
std::vector<HWND> topWindows()
{
    std::vector<HWND> out;
    EnumWindows([](HWND w, LPARAM p) -> BOOL { return reinterpret_cast<std::vector<HWND> *>(p)->push_back(w), TRUE; }, reinterpret_cast<LPARAM>(&out));
    return out;
}
DWORD processOf(HWND window)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    return pid;
}

double privateMb(HANDLE process)
{
    // PROCESS_MEMORY_COUNTERS_EX2 is not in every SDK, and not in every Windows 10.
    struct Counters2 {
        PROCESS_MEMORY_COUNTERS_EX ex;
        SIZE_T privateWorkingSet;
        ULONG64 sharedCommit;
    } counters{};
    if (K32GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&counters), sizeof counters) && counters.privateWorkingSet)
        return double(counters.privateWorkingSet) / 1048576;
    if (!K32GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&counters.ex), sizeof counters.ex))
        return 0;
    std::vector<ULONG_PTR> pages(counters.ex.WorkingSetSize / 4096 * 5 / 4 + 1024);
    if (!K32QueryWorkingSet(process, pages.data(), DWORD(pages.size() * sizeof(ULONG_PTR))))
        return 0;
    size_t own = 0;
    for (size_t i = 1; i <= pages[0] && i < pages.size(); ++i)
        own += !(pages[i] & 0x100); // the Shared bit
    return double(own) * 4096 / 1048576;
}

double processSeconds(HANDLE process)
{
    FILETIME created, ended, kernel, user;
    if (!GetProcessTimes(process, &created, &ended, &kernel, &user))
        return 0;
    const auto value = [](const FILETIME &t) { return double(uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime) / 1e7; };
    return value(kernel) + value(user);
}

Handle openProcess(DWORD pid)
{
    Handle h(OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid));
    return h ? std::move(h) : Handle(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
}

} // namespace

bool covered(HWND window)
{
    const RECT r = frameOf(window);
    for (const double x : {0.1, 0.5, 0.9}) {
        for (const double y : {0.1, 0.5, 0.9}) {
            const POINT p{r.left + LONG(x * (r.right - r.left)), r.top + LONG(y * (r.bottom - r.top))};
            const HWND at = GetAncestor(WindowFromPoint(p), GA_ROOT);
            if (at != window && processOf(at) != processOf(window))
                return true;
        }
    }
    return false;
}

// ---- a session ----

struct Session::Impl {
    App app;
    std::wstring path;
    Handle job;
    std::set<HWND> before;
    std::vector<HWND> ours;
    // Explorer: what its processes had used before.
    std::map<DWORD, std::pair<double, double>> explorer; // seconds, MB

    bool owns(HWND window) const
    {
        if (app.explorer)
            return classOf(window) == L"CabinetWClass";
        const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processOf(window)));
        BOOL in = FALSE;
        return process && IsProcessInJob(process.h, job.h, &in) && in;
    }
    std::vector<HWND> opened() const
    {
        std::vector<HWND> out;
        for (const HWND w : topWindows()) {
            if (!before.contains(w) && shown(w) && owns(w))
                out.push_back(w);
        }
        return out;
    }
    std::vector<DWORD> processes() const
    {
        std::vector<DWORD> out;
        if (app.explorer) {
            const Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
            PROCESSENTRY32W entry{};
            entry.dwSize = sizeof entry;
            for (BOOL more = Process32FirstW(snapshot.h, &entry); more; more = Process32NextW(snapshot.h, &entry)) {
                if (lower(entry.szExeFile) == L"explorer.exe")
                    out.push_back(entry.th32ProcessID);
            }
            return out;
        }
        std::vector<std::byte> buffer(sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) + 1000 * sizeof(ULONG_PTR));
        auto *list = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST *>(buffer.data());
        if (QueryInformationJobObject(job.h, JobObjectBasicProcessIdList, list, DWORD(buffer.size()), nullptr))
            out.assign(list->ProcessIdList, list->ProcessIdList + list->NumberOfProcessIdsInList);
        return out;
    }
    bool run(const std::vector<std::string> &args, const std::string &folder, int64_t &began, DWORD &error)
    {
        std::wstring line = L"\"" + path + L"\"";
        for (const std::string &a : args) {
            std::string text = a;
            if (const size_t at = text.find("{folder}"); at != std::string::npos)
                text.replace(at, 8, folder);
            line += L" \"" + wide(text) + L"\"";
        }
        STARTUPINFOW info{};
        info.cb = sizeof info;
        PROCESS_INFORMATION made{};
        const std::wstring home = fs::path(path).parent_path().wstring();
        // So that the window may come to the front, as after a click.
        AllowSetForegroundWindow(ASFW_ANY);
        began = ticks();
        if (!CreateProcessW(path.c_str(), line.data(), nullptr, nullptr, FALSE, app.explorer ? 0 : CREATE_SUSPENDED, nullptr, home.c_str(), &info, &made))
            return error = GetLastError(), false;
        const Handle process(made.hProcess), thread(made.hThread);
        if (!app.explorer) {
            if (!AssignProcessToJobObject(job.h, process.h)) {
                error = GetLastError();
                TerminateProcess(process.h, 1);
                return false;
            }
            ResumeThread(thread.h);
        }
        return true;
    }
    bool ended(int ms) const
    {
        for (const ULONGLONG until = GetTickCount64() + ULONGLONG(ms); GetTickCount64() < until; Sleep(20)) {
            if (processes().empty())
                return true;
        }
        return processes().empty();
    }
};

Session::Session(const App &app, std::string path) : d_(std::make_unique<Impl>())
{
    d_->app = app;
    d_->path = wide(path);
    d_->job = Handle(CreateJobObjectW(nullptr, nullptr));
    for (const HWND w : topWindows()) {
        if (shown(w) || classOf(w) == L"CabinetWClass")
            d_->before.insert(w);
    }
    if (app.explorer) {
        for (const DWORD pid : d_->processes()) {
            const Handle p = openProcess(pid);
            d_->explorer[pid] = {processSeconds(p.h), privateMb(p.h)};
        }
    }
}

Session::~Session() { close(); }

bool Session::start(const std::string &folder, int64_t &began, std::string &problem)
{
    DWORD error = 0;
    if (d_->run(d_->app.args, folder, began, error))
        return true;
    problem = error == ERROR_ELEVATION_REQUIRED ? "it asks for administrator rights" : "it did not start, Windows error " + std::to_string(error);
    return false;
}

HWND Session::window()
{
    HWND best = nullptr;
    LONG area = 0;
    for (const HWND w : d_->opened()) {
        const RECT r = frameOf(w);
        const LONG width = r.right - r.left, height = r.bottom - r.top;
        if (width < 300 || height < 200)
            continue;
        const bool known = std::ranges::find(d_->ours, w) != d_->ours.end();
        if (!known)
            d_->ours.push_back(w);
        if (!known || width * height > area) {
            best = w;
            area = known ? width * height : LONG_MAX; // the newest window wins
        }
    }
    return best;
}

std::string Session::dialog()
{
    for (const HWND w : d_->app.explorer ? topWindows() : d_->opened()) {
        if (d_->app.explorer && (d_->before.contains(w) || !shown(w)))
            continue;
        const RECT r = frameOf(w);
        if (r.right - r.left < 150 || r.bottom - r.top < 80)
            continue;
        const std::wstring kind = classOf(w);
        const HWND owner = GetWindow(w, GW_OWNER);
        const bool oursOwned = owner && std::ranges::find(d_->ours, owner) != d_->ours.end();
        const bool system = kind == L"#32770" || kind == L"OperationStatusWindow";
        if (d_->app.explorer ? (system && fileName([&] {
                wchar_t name[1024];
                DWORD n = 1024;
                const Handle p = openProcess(processOf(w));
                return std::wstring(name, p && QueryFullProcessImageNameW(p.h, 0, name, &n) ? n : 0);
            }()) == L"explorer.exe") : (system || (oursOwned && !titleOf(w).empty())))
            return kind == L"OperationStatusWindow" ? std::string() : titleOf(w).empty() ? "a message without a title" : narrow(titleOf(w));
    }
    return {};
}

double Session::cpuSeconds()
{
    if (!d_->app.explorer) {
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
        QueryInformationJobObject(d_->job.h, JobObjectBasicAccountingInformation, &info, sizeof info, nullptr);
        return double(info.TotalUserTime.QuadPart + info.TotalKernelTime.QuadPart) / 1e7;
    }
    double sum = 0;
    for (const DWORD pid : d_->processes()) {
        const Handle p = openProcess(pid);
        sum += processSeconds(p.h) - (d_->explorer.contains(pid) ? d_->explorer[pid].first : 0);
    }
    return sum;
}

double Session::memoryMb()
{
    double sum = 0;
    for (const DWORD pid : d_->processes()) {
        const Handle p = openProcess(pid);
        sum += privateMb(p.h) - (d_->explorer.contains(pid) ? d_->explorer[pid].second : 0);
    }
    return std::max(0.0, sum);
}

bool Session::close()
{
    for (const HWND w : d_->opened())
        PostMessageW(w, WM_CLOSE, 0, 0);
    for (const ULONGLONG until = GetTickCount64() + 5000; !d_->opened().empty() && GetTickCount64() < until;)
        Sleep(20);
    if (d_->app.explorer)
        return d_->opened().empty();
    if (d_->processes().empty() || d_->ended(1500))
        return true;
    if (!d_->app.quit.empty()) {
        int64_t began = 0;
        DWORD error = 0;
        d_->run(d_->app.quit, {}, began, error);
        if (d_->ended(4000))
            return true;
    }
    TerminateJobObject(d_->job.h, 0); // holds only what was started here
    return d_->ended(3000);
}

// ---- what a window shows ----

namespace {

// What an app tells screen readers about its window.
struct Spoken {
    Com<IUIAutomation> automation;
    Com<IUIAutomationElement> root;
    explicit Spoken(HWND window)
    {
        if (FAILED(CoCreateInstance(CLSID_CUIAutomation8, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation), automation.any())))
            return;
        Com<IUIAutomation2> limited;
        if (SUCCEEDED(automation->QueryInterface(__uuidof(IUIAutomation2), limited.any()))) {
            limited->put_ConnectionTimeout(3000);
            limited->put_TransactionTimeout(3000);
        }
        automation->ElementFromHandle(window, root.out());
    }
    bool find(const std::string &name, Com<IUIAutomationElement> &out) const
    {
        VARIANT value;
        value.vt = VT_BSTR;
        value.bstrVal = SysAllocString(wide(name).c_str());
        Com<IUIAutomationCondition> condition;
        // 1 | 2: any case, and a part of the name is enough (Windows 10 1809).
        if (FAILED(automation->CreatePropertyConditionEx(UIA_NamePropertyId, value, PropertyConditionFlags(3), condition.out())))
            automation->CreatePropertyConditionEx(UIA_NamePropertyId, value, PropertyConditionFlags_IgnoreCase, condition.out());
        if (condition)
            root->FindFirst(TreeScope(7), condition.get(), out.out()); // 7 is the whole tree; its name differs between SDKs
        VariantClear(&value);
        return bool(out);
    }
};

} // namespace

bool titleNames(HWND window, const std::string &name) { return lower(titleOf(window)).find(lower(wide(name))) != std::wstring::npos; }

bool clickItem(HWND window, const std::string &name)
{
    const Spoken spoken(window);
    Com<IUIAutomationElement> item;
    RECT r{};
    const RECT f = frameOf(window);
    if (!spoken.root || !spoken.find(name, item) || FAILED(item->get_CurrentBoundingRectangle(&r)))
        return false;
    const POINT p{std::min((r.left + r.right) / 2, r.left + 80), (r.top + r.bottom) / 2};
    if (IsRectEmpty(&r) || !PtInRect(&f, p))
        return false;
    click(p);
    return true;
}

Shows showsAny(HWND window, const std::vector<std::string> &names)
{
    for (const std::string &n : names) {
        if (titleNames(window, n))
            return Shows::Yes;
    }
    const Spoken spoken(window);
    if (!spoken.root)
        return Shows::Unknown;
    for (const std::string &n : names) {
        Com<IUIAutomationElement> element;
        if (spoken.find(n, element))
            return Shows::Yes;
    }
    // Does it tell screen readers anything about its content at all?
    Com<IUIAutomationCondition> everything;
    Com<IUIAutomationElementArray> children;
    int count = 0;
    spoken.automation->CreateTrueCondition(everything.out());
    if (SUCCEEDED(spoken.root->FindAll(TreeScope_Descendants, everything.get(), children.out())) && children)
        children->get_Length(&count);
    return count > 30 ? Shows::No : Shows::Unknown;
}

} // namespace compare

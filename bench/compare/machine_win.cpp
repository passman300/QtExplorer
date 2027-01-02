#include "win.h"

#include <powrprof.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace compare {

// ---- input ----

namespace {
DWORD ownInput = 0; // tick of the last input that we sent
DWORD lastInput()
{
    LASTINPUTINFO info{sizeof info, 0};
    GetLastInputInfo(&info);
    return info.dwTime;
}
void sent()
{
    Sleep(1);
    ownInput = GetTickCount();
}
} // namespace

void forgetInput() { ownInput = GetTickCount(); }

bool userInterfered()
{
    const DWORD last = lastInput();
    if (int32_t(last - ownInput) <= 40)
        return false;
    ownInput = last;
    return true;
}

std::atomic<bool> stopAsked{false};

void stopIfAsked()
{
    if (stopAsked || GetAsyncKeyState(VK_ESCAPE) & 0x8001)
        throw Stopped{};
}

bool bringToFront(HWND window)
{
    for (int i = 0; i < 20 && GetForegroundWindow() != window; ++i) {
        SetForegroundWindow(window);
        Sleep(25);
    }
    return GetForegroundWindow() == window;
}

void click(POINT at)
{
    POINT old;
    GetCursorPos(&old);
    SetCursorPos(at.x, at.y);
    Sleep(50);
    INPUT in[2]{};
    in[0].type = in[1].type = INPUT_MOUSE;
    in[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(2, in, sizeof(INPUT));
    Sleep(50);
    SetCursorPos(old.x, old.y);
    sent();
}

void press(std::initializer_list<WORD> keys)
{
    std::vector<INPUT> in;
    for (const WORD k : keys) {
        INPUT i{};
        i.type = INPUT_KEYBOARD;
        i.ki.wVk = k;
        i.ki.wScan = WORD(MapVirtualKeyW(k, MAPVK_VK_TO_VSC));
        i.ki.dwFlags = k == VK_DELETE ? KEYEVENTF_EXTENDEDKEY : 0;
        in.push_back(i);
    }
    for (size_t n = in.size(); n-- > 0;) {
        INPUT up = in[n];
        up.ki.dwFlags |= KEYEVENTF_KEYUP;
        in.push_back(up);
    }
    SendInput(UINT(in.size()), in.data(), sizeof(INPUT));
    sent();
}

// ---- files ----

bool putFilesOnClipboard(const std::vector<std::string> &paths)
{
    std::wstring list;
    for (const std::string &p : paths)
        list += wide(p) + L'\0';
    list += L'\0';
    const HGLOBAL files = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + list.size() * sizeof(wchar_t));
    const HGLOBAL effect = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    auto *drop = static_cast<DROPFILES *>(GlobalLock(files));
    drop->pFiles = sizeof(DROPFILES);
    drop->fWide = TRUE;
    std::memcpy(drop + 1, list.data(), list.size() * sizeof(wchar_t));
    GlobalUnlock(files);
    *static_cast<DWORD *>(GlobalLock(effect)) = DROPEFFECT_COPY;
    GlobalUnlock(effect);
    bool open = false;
    for (int i = 0; i < 50 && !(open = OpenClipboard(GetConsoleWindow())); ++i)
        Sleep(20);
    if (!open)
        return GlobalFree(files), GlobalFree(effect), false;
    EmptyClipboard();
    const bool ok = SetClipboardData(CF_HDROP, files);
    SetClipboardData(RegisterClipboardFormatW(L"Preferred DropEffect"), effect);
    CloseClipboard();
    return ok;
}

int emptyBinOf(const std::string &folder)
{
    const std::wstring below = wide(folder) + L"\\";
    if (folder.size() < 12 || below.find(L"qtx-compare-") == std::wstring::npos)
        return 0;
    HANDLE raw = nullptr;
    OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw);
    const Handle token(raw);
    alignas(TOKEN_USER) std::byte buffer[256];
    DWORD size = 0;
    wchar_t *sid = nullptr;
    if (!GetTokenInformation(token.h, TokenUser, buffer, sizeof buffer, &size)
        || !ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(buffer)->User.Sid, &sid))
        return 0;
    const std::wstring bin = below.substr(0, 3) + L"$Recycle.Bin\\" + sid + L"\\";
    LocalFree(sid);
    int removed = 0;
    WIN32_FIND_DATAW data;
    const HANDLE find = FindFirstFileW((bin + L"$I*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE)
        return 0;
    do {
        // Version, size, time, then from version 2 on the length, and the path it came from.
        const Handle file(CreateFileW((bin + data.cFileName).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr));
        std::vector<std::byte> bytes(28 + 65536);
        DWORD n = 0;
        if (!file || !ReadFile(file.h, bytes.data(), DWORD(bytes.size() - 2), &n, nullptr) || n < 28)
            continue;
        uint64_t version = 0;
        std::memcpy(&version, bytes.data(), 8);
        const size_t at = version >= 2 ? 28 : 24;
        const std::wstring from(reinterpret_cast<const wchar_t *>(bytes.data() + at), (n - at) / 2);
        if (_wcsnicmp(from.c_str(), below.c_str(), below.size()) != 0)
            continue;
        std::wstring item = data.cFileName;
        item[1] = L'R';
        removed += DeleteFileW((bin + item).c_str());
        DeleteFileW((bin + data.cFileName).c_str());
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return removed;
}

// ---- machine ----

bool elevated()
{
    HANDLE raw = nullptr;
    OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw);
    const Handle token(raw);
    TOKEN_ELEVATION e{};
    DWORD size = 0;
    return GetTokenInformation(token.h, TokenElevation, &e, sizeof e, &size) && e.TokenIsElevated;
}

namespace {

std::string registryText(const wchar_t *key, const wchar_t *name)
{
    wchar_t text[512];
    DWORD bytes = sizeof text;
    return RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_SZ, nullptr, text, &bytes) == ERROR_SUCCESS ? narrow(text) : "";
}
unsigned registryNumber(const wchar_t *key, const wchar_t *name)
{
    DWORD value = 0, bytes = sizeof value;
    RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_DWORD, nullptr, &value, &bytes);
    return value;
}

std::string outputOf(const wchar_t *command)
{
    std::string out;
    if (std::FILE *pipe = _wpopen(command, L"rt")) {
        char line[256];
        while (std::fgets(line, sizeof line, pipe))
            out += line;
        _pclose(pipe);
    }
    while (!out.empty() && std::strchr(" \r\n", out.back()))
        out.pop_back();
    return out;
}

std::string powerMode()
{
    SYSTEM_POWER_STATUS status{};
    GetSystemPowerStatus(&status);
    std::string out = status.ACLineStatus == 1 ? "plugged in" : status.ACLineStatus == 0 ? "on battery" : "unknown supply";
    GUID *scheme = nullptr;
    if (PowerGetActiveScheme(nullptr, &scheme) == ERROR_SUCCESS) {
        wchar_t name[256] = {};
        DWORD bytes = sizeof name;
        if (PowerReadFriendlyName(nullptr, scheme, nullptr, nullptr, reinterpret_cast<UCHAR *>(name), &bytes) == ERROR_SUCCESS)
            out += ", plan " + narrow(name);
        LocalFree(scheme);
    }
    using Overlay = DWORD(WINAPI *)(GUID *);
    const auto overlay = reinterpret_cast<Overlay>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"powrprof.dll"), "PowerGetEffectiveOverlayScheme")));
    GUID mode{};
    if (overlay && overlay(&mode) == ERROR_SUCCESS) {
        out += mode.Data1 == 0xded574b5 ? ", best performance" : mode.Data1 == 0x961cc777 ? ", best power efficiency" : mode.Data1 == 0 ? ", balanced mode" : ", another mode";
    }
    return out;
}

} // namespace

std::vector<std::pair<std::string, std::string>> describeMachine(const std::string &dataFolder)
{
    const wchar_t *const kVersion = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    std::vector<std::pair<std::string, std::string>> out;
    const std::string build = registryText(kVersion, L"CurrentBuildNumber");
    std::string product = registryText(kVersion, L"ProductName");
    if (std::atoi(build.c_str()) >= 22000 && product.starts_with("Windows 10")) // it still says so
        product.replace(0, 10, "Windows 11");
    out.emplace_back("Windows", product + " " + registryText(kVersion, L"DisplayVersion") + ", build " + build + "." + std::to_string(registryNumber(kVersion, L"UBR")));
    out.emplace_back("Computer", registryText(L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"SystemManufacturer") + " " + registryText(L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"SystemProductName"));
    SYSTEM_INFO system;
    GetSystemInfo(&system);
    out.emplace_back("Processor", registryText(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString") + ", " + std::to_string(system.dwNumberOfProcessors) + " threads");
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof memory;
    GlobalMemoryStatusEx(&memory);
    out.emplace_back("Memory", std::to_string((memory.ullTotalPhys + (1ull << 29)) >> 30) + " GB");
    char text[128];
    std::snprintf(text, sizeof text, "%d x %d, %.0f Hz, scale %u%%", GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), refreshHz(), GetDpiForSystem() * 100 / 96);
    out.emplace_back("Main screen", text);
    out.emplace_back("Power", powerMode());
    wchar_t fileSystem[64] = L"?";
    GetVolumeInformationW(wide(dataFolder).substr(0, 3).c_str(), nullptr, 0, nullptr, nullptr, nullptr, fileSystem, 64);
    out.emplace_back("Test files on", dataFolder.substr(0, 2) + ", " + narrow(fileSystem));
    const std::string defender = outputOf(L"powershell -NoProfile -Command \"$s = Get-MpComputerStatus; 'real-time protection ' + $(if ($s.RealTimeProtectionEnabled) {'on'} else {'off'}) + ', ' + $s.AMRunningMode\" 2>nul");
    out.emplace_back("Microsoft Defender", defender.empty() ? "unknown" : defender);
    out.emplace_back("Administrator rights", elevated() ? "yes, and so do the apps" : "no");
    return out;
}

} // namespace compare

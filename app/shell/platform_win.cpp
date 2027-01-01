#include "shell/platform.h"

#include "core/os.h"
#include "core/utf.h"

#include <windows.h>

#include <shellapi.h>
#include <shlobj.h>

namespace platform {

namespace {

std::string narrow(const wchar_t *text) { return qtx::toWtf8(reinterpret_cast<const char16_t *>(text)); }

// The shell does not take \\?\ paths.
std::wstring wide(const std::string &text)
{
    const std::u16string units = qtx::toUtf16(text);
    return {reinterpret_cast<const wchar_t *>(units.data()), units.size()};
}

bool execute(const wchar_t *verb, const std::wstring &file, const wchar_t *arguments, const std::wstring &folder, ULONG flags)
{
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof info;
    info.fMask = flags | SEE_MASK_FLAG_NO_UI;
    info.lpVerb = verb;
    info.lpFile = file.c_str();
    info.lpParameters = arguments;
    info.lpDirectory = folder.empty() ? nullptr : folder.c_str();
    info.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&info) != FALSE;
}

} // namespace

bool isMountPoint(const std::string &path)
{
    WIN32_FIND_DATAW data;
    const HANDLE find = FindFirstFileW(wide(path).c_str(), &data); // tells the kind of link without following it
    if (find == INVALID_HANDLE_VALUE)
        return false;
    FindClose(find);
    wchar_t volume[64];
    return data.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT // a junction is one, too
        && GetVolumeNameForVolumeMountPointW((wide(path) + L'\\').c_str(), volume, 64);
}

std::vector<Drive> drives()
{
    std::vector<Drive> out;
    const DWORD letters = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(letters >> i & 1))
            continue;
        const wchar_t root[] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', 0};
        const UINT type = GetDriveTypeW(root);
        if (type == DRIVE_NO_ROOT_DIR || type == DRIVE_UNKNOWN)
            continue;
        Drive drive;
        drive.root = narrow(root);
        drive.remote = type == DRIVE_REMOTE;
        out.push_back(std::move(drive));
    }
    return out;
}

void describe(Drive &drive)
{
    // An empty card reader must not open an "insert a disk" box.
    DWORD before = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &before);
    const std::wstring root = wide(drive.root);
    wchar_t label[MAX_PATH + 1] = {};
    ULARGE_INTEGER available{}, total{};
    const bool ready = GetDiskFreeSpaceExW(root.c_str(), &available, &total, nullptr);
    if (ready) {
        GetVolumeInformationW(root.c_str(), label, MAX_PATH + 1, nullptr, nullptr, nullptr, nullptr, 0);
        drive.label = narrow(label);
        drive.total = total.QuadPart;
        drive.free = available.QuadPart;
    }
    drive.state = ready ? Drive::Ready : Drive::Absent;
    SetThreadErrorMode(before, nullptr);
}

qtx::Status openFile(const std::string &path)
{
    const std::wstring folder = wide(qtx::parentPath(path));
    if (execute(nullptr, wide(path), nullptr, folder, SEE_MASK_NOASYNC))
        return {};
    const DWORD error = GetLastError();
    if (error == ERROR_NO_ASSOCIATION) {
        openWith(path);
        return {};
    }
    return error == ERROR_CANCELLED ? qtx::Status{} : qtx::osStatus(error);
}

bool canOpenTerminal() { return true; }

// Full paths only: for a bare name Windows also looks in the folder that is shown, and would
// run a wt.exe that somebody put there.
bool openTerminal(const std::string &folder)
{
    const std::wstring where = wide(folder);
    wchar_t *local = nullptr;
    std::wstring terminal;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)))
        terminal = std::wstring(local) + L"\\Microsoft\\WindowsApps\\wt.exe";
    CoTaskMemFree(local);
    if (!terminal.empty() && execute(nullptr, terminal, L"-d .", where, SEE_MASK_NOASYNC))
        return true;
    wchar_t system[MAX_PATH] = {};
    const UINT size = GetSystemDirectoryW(system, MAX_PATH);
    return size > 0 && size < MAX_PATH
        && execute(nullptr, std::wstring(system) + L"\\WindowsPowerShell\\v1.0\\powershell.exe", nullptr, where, SEE_MASK_NOASYNC);
}

void openWith(const std::string &path)
{
    const std::wstring file = wide(path);
    OPENASINFO info{};
    info.pcszFile = file.c_str();
    info.oaifInFlags = OAIF_ALLOW_REGISTRATION | OAIF_EXEC;
    SHOpenWithDialog(nullptr, &info);
}

void showProperties(const std::vector<std::string> &paths)
{
    // The sheet lives on this thread, which pumps messages between jobs.
    if (!paths.empty())
        SHObjectProperties(nullptr, SHOP_FILEPATH, wide(paths.front()).c_str(), nullptr);
}

void openRecycleBin() { execute(nullptr, L"shell:RecycleBinFolder", nullptr, {}, SEE_MASK_NOASYNC); }

} // namespace platform

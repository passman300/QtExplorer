#include "ipc/mftclient.h"

#include "core/os.h"
#include "core/utf.h"
#include "ipc/pipe_win.h"

#include <windows.h>

#include <objbase.h>
#include <shellapi.h>

namespace qtx {

namespace {

std::string besideThisProgram(std::string_view name)
{
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    const std::u16string_view text(reinterpret_cast<const char16_t *>(path.data()), path.size());
    return joinPath(parentPath(normalizePath(toWtf8(text))), name);
}

class WindowsLauncher final : public HelperLauncher {
public:
    explicit WindowsLauncher(std::string helper)
        : helper_(helper.empty() ? besideThisProgram("qtx_idxhelper.exe") : std::move(helper))
    {
    }

    char driveLetter(const std::string &root) override
    {
        if (root.size() != 3 || root[1] != ':' || root[2] != '\\')
            return 0;
        const char letter = static_cast<char>(root[0] & ~0x20);
        if (letter < 'A' || letter > 'Z')
            return 0;
        const DWORD attrs = GetFileAttributesW(widePath(helper_).c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY))
            return 0;
        const wchar_t drive[] = {static_cast<wchar_t>(letter), L':', 0};
        const wchar_t path[] = {static_cast<wchar_t>(letter), L':', L'\\', 0};
        const UINT type = GetDriveTypeW(path);
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE)
            return 0;
        // A letter that `subst` made for a folder is not a volume.
        wchar_t target[MAX_PATH] = {};
        if (QueryDosDeviceW(drive, target, MAX_PATH) && std::wstring_view(target).starts_with(L"\\??\\"))
            return 0;
        wchar_t fileSystem[MAX_PATH + 1] = {};
        if (!GetVolumeInformationW(path, nullptr, 0, nullptr, nullptr, nullptr, fileSystem, MAX_PATH + 1)
            || std::wstring_view(fileSystem) != L"NTFS")
            return 0;
        return letter;
    }

    Started start(const CancelToken &token) override
    {
        Started out;
        const auto server = PipeServer::create(out.status);
        if (!server)
            return out;

        // The prompt belongs to our window if the user is there, or it may open behind it.
        HWND owner = GetForegroundWindow();
        DWORD ownerPid = 0;
        if (owner)
            GetWindowThreadProcessId(owner, &ownerPid);

        const std::wstring file = [&] { // the shell does not take \\?\ paths
            const std::u16string wide = toUtf16(helper_);
            return std::wstring(reinterpret_cast<const wchar_t *>(wide.data()), wide.size());
        }();
        const std::wstring args = L"--pipe " + std::wstring(server->id().begin(), server->id().end())
            + L" --parent " + std::to_wstring(GetCurrentProcessId());
        SHELLEXECUTEINFOW run{};
        run.cbSize = sizeof run;
        run.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        run.hwnd = ownerPid == GetCurrentProcessId() ? owner : nullptr;
        run.lpVerb = L"runas";
        run.lpFile = file.c_str();
        run.lpParameters = args.c_str();
        run.nShow = SW_HIDE;
        const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
        const BOOL started = ShellExecuteExW(&run);
        const DWORD error = GetLastError();
        if (com)
            CoUninitialize();
        if (!started) {
            out.status = error == ERROR_CANCELLED ? Status{Err::ElevationDeclined, error} : osStatus(error);
            if (out.status)
                out.status = {Err::Io, 0};
            return out;
        }
        if (!run.hProcess) {
            out.status = {Err::HelperLost, 0};
            return out;
        }
        out.pid = GetProcessId(run.hProcess);
        out.link = server->accept(out.pid, run.hProcess, std::chrono::seconds(30), token, out.status);
        CloseHandle(run.hProcess);
        return out;
    }

private:
    const std::string helper_;
};

} // namespace

std::shared_ptr<HelperLauncher> makeHelperLauncher(std::string helperPath)
{
    return std::make_shared<WindowsLauncher>(std::move(helperPath));
}

} // namespace qtx

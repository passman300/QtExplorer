// The only elevated part of QtExplorer. It connects to the pipe of the app that started
// it, takes a drive letter, sends back what the MFT of that drive lists, and ends. It
// opens the drive for reading only and writes nothing anywhere.
#include "ipc/helpersession.h"
#include "ipc/pipe_win.h"

#include <windows.h>

#include <shellapi.h>

#include <cwchar>
#include <string>

namespace {

enum Exit : int { Ended = 0, BadArguments = 2, NoPipe = 3 };

void hardenProcess()
{
    // Before anything can load a DLL at run time: System32 only, and no child processes.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetDllDirectoryW(L"");
    HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0);
    PROCESS_MITIGATION_IMAGE_LOAD_POLICY images{};
    images.NoRemoteImages = 1;
    images.NoLowMandatoryLabelImages = 1;
    images.PreferSystem32Images = 1;
    SetProcessMitigationPolicy(ProcessImageLoadPolicy, &images, sizeof images);
    PROCESS_MITIGATION_DYNAMIC_CODE_POLICY code{};
    code.ProhibitDynamicCode = 1;
    SetProcessMitigationPolicy(ProcessDynamicCodePolicy, &code, sizeof code);
}

} // namespace

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
    hardenProcess();

    // Exactly: --pipe <32 hex digits> --parent <pid>
    int count = 0;
    wchar_t **args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!args || count != 5 || std::wstring_view(args[1]) != L"--pipe"
        || std::wstring_view(args[3]) != L"--parent")
        return BadArguments;
    std::string id;
    for (const wchar_t *c = args[2]; *c; ++c)
        id.push_back(*c < 128 ? static_cast<char>(*c) : '?'); // connectPipe checks it
    wchar_t *end = nullptr;
    const unsigned long parent = std::wcstoul(args[4], &end, 10);
    if (!parent || *end)
        return BadArguments;
    LocalFree(args);

    qtx::Status status;
    const auto link = qtx::connectPipe(id, parent, std::chrono::seconds(5), status);
    if (!link)
        return NoPipe;
    qtx::serveHelper(*link, GetCurrentProcessId(), qtx::openVolume);
    return Ended;
}

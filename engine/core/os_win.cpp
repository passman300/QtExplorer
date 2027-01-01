#include "core/os.h"

#include "core/utf.h"

#include <chrono>

#include <windows.h>

#include <fcntl.h>
#include <io.h>

namespace qtx {

namespace {

bool isDriveRoot(std::string_view path)
{
    return path.size() == 3 && path[1] == ':' && path[2] == '\\';
}

// \\server\share has no parent that can be listed as a folder.
bool isShareRoot(std::string_view path)
{
    if (path.size() < 2 || path[0] != '\\' || path[1] != '\\')
        return false;
    const size_t server = path.find('\\', 2);
    return server == std::string_view::npos || path.find('\\', server + 1) == std::string_view::npos;
}

} // namespace

Status osStatus(uint32_t code)
{
    switch (code) {
    case ERROR_SUCCESS:
        return {};
    case ERROR_OPERATION_ABORTED:
    case ERROR_CANCELLED:
        return {Err::Cancelled, code};
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
    case ERROR_BAD_PATHNAME:
    case ERROR_INVALID_DRIVE:
        return {Err::NotFound, code};
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOGON_FAILURE:
    case ERROR_NETWORK_ACCESS_DENIED:
    case ERROR_PRIVILEGE_NOT_HELD:
        return {Err::AccessDenied, code};
    case ERROR_DIRECTORY:
        return {Err::NotADirectory, code};
    case ERROR_BAD_NETPATH:
    case ERROR_BAD_NET_NAME:
    case ERROR_NETNAME_DELETED:
    case ERROR_NETWORK_UNREACHABLE:
    case ERROR_HOST_UNREACHABLE:
    case ERROR_NO_NET_OR_BAD_PATH:
    case ERROR_NOT_READY:
    case ERROR_DEV_NOT_EXIST:
    case ERROR_DEVICE_NOT_CONNECTED:
    case ERROR_REM_NOT_LIST:
    case ERROR_SEM_TIMEOUT:
    case ERROR_UNEXP_NET_ERR:
        return {Err::Offline, code};
    case ERROR_INVALID_FUNCTION:
    case ERROR_NOT_SUPPORTED:
    case ERROR_CALL_NOT_IMPLEMENTED:
        return {Err::Unsupported, code};
    default:
        return {Err::Io, code};
    }
}

Status lastOsStatus() { return osStatus(GetLastError()); }

std::string normalizePath(std::string_view path)
{
    bool unc = false;
    if (path.starts_with("\\\\?\\UNC\\")) {
        path.remove_prefix(8);
        unc = true;
    } else if (path.starts_with("\\\\?\\")) {
        path.remove_prefix(4);
    } else if (path.size() >= 2 && isSeparator(path[0]) && isSeparator(path[1])) {
        path.remove_prefix(2);
        unc = true;
    }
    std::string out = unc ? "\\\\" : "";
    for (const char c : path) {
        if (!isSeparator(c))
            out.push_back(c);
        else if (out.empty() || out.back() != '\\')
            out.push_back('\\');
    }
    if (out.size() == 2 && out[1] == ':')
        out.push_back('\\');
    while (out.size() > 1 && out.back() == '\\' && !isDriveRoot(out))
        out.pop_back();
    return out;
}

std::string joinPath(std::string_view dir, std::string_view name)
{
    std::string out;
    out.reserve(dir.size() + 1 + name.size());
    out.append(dir);
    if (!out.empty() && out.back() != '\\')
        out.push_back('\\');
    out.append(name);
    return out;
}

std::string parentPath(std::string_view path)
{
    if (isDriveRoot(path) || isShareRoot(path))
        return {};
    const size_t slash = path.rfind('\\');
    if (slash == std::string_view::npos)
        return {};
    return std::string(path.substr(0, slash == 2 && path[1] == ':' ? 3 : slash));
}

bool sameFileName(std::string_view a, std::string_view b)
{
    return a == b || foldCase(a) == foldCase(b);
}

std::wstring widePath(std::string_view path)
{
    const std::u16string wide = toUtf16(normalizePath(path));
    std::wstring out;
    const wchar_t *text = reinterpret_cast<const wchar_t *>(wide.data());
    if (wide.starts_with(u"\\\\"))
        out.append(L"\\\\?\\UNC\\").append(text + 2, wide.size() - 2);
    else if (wide.size() >= 2 && wide[1] == u':')
        out.append(L"\\\\?\\").append(text, wide.size());
    else
        out.append(text, wide.size());
    return out;
}

VolumeInfo volumeInfo(const std::string &path)
{
    VolumeInfo info;
    wchar_t mount[MAX_PATH + 1];
    if (!GetVolumePathNameW(widePath(path).c_str(), mount, MAX_PATH + 1))
        return info;
    DWORD serial = 0;
    if (GetVolumeInformationW(mount, nullptr, 0, &serial, nullptr, nullptr, nullptr, 0))
        info.serial = serial;
    DWORD sectors = 0, sectorBytes = 0, freeClusters = 0, clusters = 0;
    if (!GetDiskFreeSpaceW(mount, &sectors, &sectorBytes, &freeClusters, &clusters))
        return info;
    uint64_t cluster = uint64_t(sectors) * sectorBytes;
    ULARGE_INTEGER total{};
    if (cluster && GetDiskFreeSpaceExW(mount, nullptr, &total, nullptr)) {
        while (total.QuadPart / cluster > UINT32_MAX)
            cluster *= 2;
    }
    if (cluster && cluster <= (1u << 30))
        info.clusterBytes = static_cast<uint32_t>(cluster);
    return info;
}

std::FILE *openFile(const std::string &path, const char *mode)
{
    std::wstring wideMode;
    for (const char *c = mode; *c; ++c)
        wideMode.push_back(static_cast<wchar_t>(*c));
    return _wfopen(widePath(path).c_str(), wideMode.c_str());
}

// The cache folder is under LocalAppData, whose inherited ACL already excludes
// other users, so no explicit security descriptor is needed.
std::FILE *createPrivateFile(const std::string &path) { return openFile(path, "wb"); }

int64_t fileSize(std::FILE *file) { return _filelengthi64(_fileno(file)); }

Status replaceFile(const std::string &from, const std::string &to)
{
    return MoveFileExW(widePath(from).c_str(), widePath(to).c_str(), MOVEFILE_REPLACE_EXISTING)
        ? Status{}
        : lastOsStatus();
}

void removeFile(const std::string &path) { DeleteFileW(widePath(path).c_str()); }

bool makeDirs(const std::string &path)
{
    const std::wstring wide = widePath(path);
    const DWORD attrs = GetFileAttributesW(wide.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES)
        return attrs & FILE_ATTRIBUTE_DIRECTORY;
    const std::string parent = parentPath(normalizePath(path));
    if (!parent.empty() && !makeDirs(parent))
        return false;
    return CreateDirectoryW(wide.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}

int64_t nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void enterBackgroundPriority()
{
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
}

} // namespace qtx

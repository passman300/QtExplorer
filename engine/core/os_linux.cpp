#include "core/os.h"

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace qtx {

Status osStatus(uint32_t code)
{
    switch (code) {
    case 0:
        return {};
    case ENOENT:
        return {Err::NotFound, code};
    case EACCES:
    case EPERM:
        return {Err::AccessDenied, code};
    case ENOTDIR:
        return {Err::NotADirectory, code};
    case EHOSTDOWN:
    case EHOSTUNREACH:
    case ENETDOWN:
    case ENETUNREACH:
    case ENODEV:
    case ENOTCONN:
    case ENXIO:
    case ESTALE:
    case ETIMEDOUT:
        return {Err::Offline, code};
    case ENOSYS:
    case EOPNOTSUPP:
        return {Err::Unsupported, code};
    default:
        return {Err::Io, code};
    }
}

Status lastOsStatus() { return osStatus(static_cast<uint32_t>(errno)); }

std::string normalizePath(std::string_view path)
{
    std::string out;
    out.reserve(path.size());
    for (const char c : path) {
        if (c != '/' || out.empty() || out.back() != '/')
            out.push_back(c);
    }
    if (out.size() > 1 && out.back() == '/')
        out.pop_back();
    return out;
}

std::string parentPath(std::string_view path)
{
    const size_t slash = path.rfind('/');
    if (slash == std::string_view::npos || path.size() <= 1)
        return {};
    return std::string(path.substr(0, slash == 0 ? 1 : slash));
}

bool sameFileName(std::string_view a, std::string_view b) { return a == b; }

VolumeInfo volumeInfo(const std::string &path)
{
    VolumeInfo info;
    struct statfs fs;
    if (statfs(path.c_str(), &fs) != 0)
        return info;
    std::memcpy(&info.serial, &fs.f_fsid, sizeof(info.serial));
    uint64_t cluster = fs.f_bsize > 0 ? static_cast<uint64_t>(fs.f_bsize) : 4096;
    uint64_t blocks = fs.f_blocks;
    while (blocks > UINT32_MAX) {
        blocks /= 2;
        cluster *= 2;
    }
    if (cluster <= (1u << 30))
        info.clusterBytes = static_cast<uint32_t>(cluster);
    return info;
}

std::FILE *openFile(const std::string &path, const char *mode)
{
    return std::fopen(path.c_str(), mode);
}

std::FILE *createPrivateFile(const std::string &path)
{
    unlink(path.c_str());
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
        return nullptr;
    std::FILE *file = fdopen(fd, "wb");
    if (!file)
        close(fd);
    return file;
}

int64_t fileSize(std::FILE *file)
{
    struct stat st;
    return fstat(fileno(file), &st) == 0 ? static_cast<int64_t>(st.st_size) : -1;
}

Status replaceFile(const std::string &from, const std::string &to)
{
    return rename(from.c_str(), to.c_str()) == 0 ? Status{} : lastOsStatus();
}

void removeFile(const std::string &path) { unlink(path.c_str()); }

bool makeDirs(const std::string &path)
{
    struct stat st;
    if (stat(path.c_str(), &st) == 0)
        return S_ISDIR(st.st_mode);
    const std::string parent = parentPath(path);
    if (!parent.empty() && !makeDirs(parent))
        return false;
    return mkdir(path.c_str(), 0700) == 0 || errno == EEXIST;
}

int64_t nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void enterBackgroundPriority()
{
    const auto tid = static_cast<id_t>(syscall(SYS_gettid));
    setpriority(PRIO_PROCESS, tid, 10);
    constexpr int kWhoProcess = 1, kClassIdle = 3, kClassShift = 13;
    syscall(SYS_ioprio_set, kWhoProcess, static_cast<int>(tid), kClassIdle << kClassShift);
}

std::string joinPath(std::string_view dir, std::string_view name)
{
    std::string out;
    out.reserve(dir.size() + 1 + name.size());
    out.append(dir);
    if (!out.empty() && out.back() != '/')
        out.push_back('/');
    out.append(name);
    return out;
}

} // namespace qtx

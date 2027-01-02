#include "shell/platform.h"

#include "core/os.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace platform {

namespace {

std::string findProgram(std::string_view name)
{
    const char *path = std::getenv("PATH");
    std::string_view rest = path ? path : "/usr/bin:/bin";
    while (!rest.empty()) {
        const size_t colon = rest.find(':');
        const std::string file = qtx::joinPath(rest.substr(0, colon), name);
        if (rest.starts_with('/') && access(file.c_str(), X_OK) == 0)
            return file;
        rest = colon == std::string_view::npos ? std::string_view() : rest.substr(colon + 1);
    }
    return {};
}

// Runs a program in `folder` without leaving a zombie behind.
bool launch(const std::string &program, const std::vector<std::string> &arguments, const std::string &folder)
{
    const pid_t child = fork();
    if (child < 0)
        return false;
    if (child == 0) {
        // Only async-signal-safe calls from here on. The argument strings exist already.
        if (fork() != 0)
            _exit(0);
        setsid();
        if (!folder.empty() && chdir(folder.c_str()) != 0)
            _exit(1);
        char *argv[8] = {};
        size_t n = 0;
        argv[n++] = const_cast<char *>(program.c_str());
        for (const std::string &a : arguments) {
            if (n < 7)
                argv[n++] = const_cast<char *>(a.c_str());
        }
        execve(program.c_str(), argv, environ);
        _exit(127);
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    return true;
}

std::string unescapeMount(std::string_view text)
{
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 3 < text.size()) {
            out.push_back(static_cast<char>((text[i + 1] - '0') * 64 + (text[i + 2] - '0') * 8 + (text[i + 3] - '0')));
            i += 3;
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

std::string terminal()
{
    for (const char *name : {"x-terminal-emulator", "gnome-terminal", "konsole", "xfce4-terminal", "xterm"}) {
        if (std::string found = findProgram(name); !found.empty())
            return found;
    }
    return {};
}

} // namespace

bool isMountPoint(const std::string &path)
{
    struct statx st;
    return statx(AT_FDCWD, path.c_str(), AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT | AT_STATX_DONT_SYNC, STATX_TYPE, &st) == 0
        && st.stx_attributes & STATX_ATTR_MOUNT_ROOT;
}

std::vector<Drive> drives()
{
    std::vector<Drive> out;
    Drive root;
    root.root = "/";
    out.push_back(root);
    std::FILE *file = std::fopen("/proc/self/mounts", "r");
    if (!file)
        return out;
    char line[4096];
    while (std::fgets(line, sizeof line, file)) {
        char device[1024], where[2048], type[128];
        if (std::sscanf(line, "%1023s %2047s %127s", device, where, type) != 3)
            continue;
        const std::string_view fs = type;
        const bool remote = fs.starts_with("nfs") || fs == "cifs" || fs == "smb3" || fs == "fuse.sshfs";
        if (!remote && std::strncmp(device, "/dev/", 5) != 0)
            continue;
        Drive drive;
        drive.root = unescapeMount(where);
        drive.remote = remote;
        const std::string_view at = drive.root;
        constexpr std::string_view kSystem[] = {"/boot", "/etc", "/proc", "/sys", "/dev", "/snap", "/run"};
        if (!at.starts_with("/run/media/") && std::ranges::any_of(kSystem, [&](auto s) { return at.starts_with(s); }))
            continue;
        if (std::ranges::none_of(out, [&](const Drive &d) { return d.root == drive.root; }))
            out.push_back(std::move(drive));
    }
    std::fclose(file);
    return out;
}

void describe(Drive &drive)
{
    struct statvfs fs;
    if (statvfs(drive.root.c_str(), &fs) != 0) {
        drive.state = Drive::Absent;
        return;
    }
    drive.total = uint64_t(fs.f_blocks) * fs.f_frsize;
    drive.free = uint64_t(fs.f_bavail) * fs.f_frsize;
    drive.label = drive.root == "/" ? "File system" : drive.root.substr(drive.root.rfind('/') + 1);
    drive.state = Drive::Ready;
}

qtx::Status openFile(const std::string &path)
{
    const std::string opener = findProgram("xdg-open");
    if (opener.empty())
        return {qtx::Err::Unsupported, 0};
    return launch(opener, {path}, {}) ? qtx::Status{} : qtx::lastOsStatus();
}

bool canOpenTerminal() { return !terminal().empty(); }

bool openTerminal(const std::string &folder)
{
    const std::string program = terminal();
    return !program.empty() && launch(program, {}, folder);
}

void openWith(const std::string &) {}
void showProperties(const std::vector<std::string> &) {}
void openRecycleBin() {}

} // namespace platform

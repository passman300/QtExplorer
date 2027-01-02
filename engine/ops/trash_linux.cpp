#include "core/os.h"
#include "ops/linux_p.h"

#include <cstdlib>
#include <ctime>

#include <sys/stat.h>

// The freedesktop.org trash, version 1.0: the home trash for files on the home volume,
// .Trash/$uid or .Trash-$uid at the top of every other one. Nothing is ever copied into
// a trash: where a rename cannot reach one, there is none and the caller asks the user.
namespace qtx::ops {

namespace {

bool ownFolder(const std::string &path) // a real folder of this user
{
    struct stat st;
    return ::lstat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == ::geteuid();
}

bool ensureOwnFolder(const std::string &path)
{
    return (::mkdir(path.c_str(), 0700) == 0 || errno == EEXIST) && ownFolder(path)
        && ::access(path.c_str(), W_OK | X_OK) == 0;
}

bool prepare(const std::string &dir)
{
    return ensureOwnFolder(dir) && ensureOwnFolder(dir + "/files") && ensureOwnFolder(dir + "/info");
}

std::string homeTrash()
{
    const char *data = std::getenv("XDG_DATA_HOME");
    if (data && *data == '/')
        return normalizePath(std::string(data) + "/Trash");
    const char *home = std::getenv("HOME");
    return home && *home == '/' ? normalizePath(std::string(home) + "/.local/share/Trash") : std::string();
}

std::string percentEncoded(std::string_view path)
{
    std::string out;
    for (const char c : path) {
        const auto u = static_cast<unsigned char>(c);
        if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9')
            || std::string_view("/-_.~").find(c) != std::string_view::npos) {
            out.push_back(c);
        } else {
            constexpr char kHex[] = "0123456789ABCDEF";
            out += {'%', kHex[u >> 4], kHex[u & 15]};
        }
    }
    return out;
}

int writeAll(int fd, std::string_view text)
{
    while (!text.empty()) {
        const ssize_t n = ::write(fd, text.data(), text.size());
        if (n < 0 && errno != EINTR)
            return errno;
        text.remove_prefix(n > 0 ? size_t(n) : 0);
    }
    return 0;
}

} // namespace

Trash::Place &Trash::placeFor(const std::string &path, uint64_t dev)
{
    for (Place &p : places_) {
        if (p.dev == dev)
            return p;
    }
    Place &p = places_.emplace_back();
    p.dev = dev;
    const std::string home = homeTrash();
    if (!home.empty()) {
        // Only create the home trash when this is its volume: look at the nearest existing parent.
        std::string probe = home;
        Info info = lookupTarget(probe);
        while (!info.exists && !(probe = parentPath(probe)).empty())
            info = lookupTarget(probe);
        if (info.exists && info.dev == dev && makeDirs(parentPath(home)) && prepare(home)
            && lookup(home).dev == dev) {
            p.dir = home;
            return p;
        }
    }
    // The top folder of the volume, found from the real path so that a link cannot mislead.
    std::string top = parentPath(path);
    if (char *real = ::realpath(top.c_str(), nullptr)) {
        top = real;
        std::free(real);
    }
    for (std::string up = parentPath(top); !up.empty() && lookup(up).dev == dev; up = parentPath(up))
        top = up;
    const std::string uid = std::to_string(::geteuid());
    struct stat st;
    const std::string shared = joinPath(top, ".Trash");
    if (::lstat(shared.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & S_ISVTX)
        && prepare(joinPath(shared, uid))) {
        p.dir = joinPath(shared, uid);
    } else if (prepare(joinPath(top, ".Trash-" + uid))) {
        p.dir = joinPath(top, ".Trash-" + uid);
    }
    p.top = top;
    return p;
}

Why Trash::put(const std::string &from, const Info &info, std::string &to, Status &status)
{
    Place &place = placeFor(from, info.dev);
    if (place.dir.empty() || from == place.dir || from.starts_with(place.dir + "/"))
        return Why::NoTrash;
    std::string recorded = from;
    if (!place.top.empty()) {
        // Record the real location, which may differ from `from` by links in the folders above.
        if (char *real = ::realpath(parentPath(from).c_str(), nullptr)) {
            recorded = joinPath(real, baseName(from));
            std::free(real);
        }
        const std::string prefix = place.top == "/" ? "/" : place.top + "/";
        if (recorded.starts_with(prefix))
            recorded.erase(0, prefix.size());
    }
    char date[32];
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    ::localtime_r(&now, &local);
    std::strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%S", &local);
    const std::string text = "[Trash Info]\nPath=" + percentEncoded(recorded) + "\nDeletionDate=" + date + "\n";

    std::string name = baseName(from);
    if (name.size() > 230) { // room for the number and for ".trashinfo"
        size_t cut = 230;
        while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0) == 0x80)
            --cut;
        name.resize(cut);
    }
    const auto known = place.next.find(name);
    for (uint32_t n = known == place.next.end() ? 1 : known->second;; ++n) {
        const std::string unique = n == 1 ? name : name + "." + std::to_string(n);
        const std::string infoFile = place.dir + "/info/" + unique + ".trashinfo";
        // The info file comes first and reserves the name, as the specification asks.
        const Fd fd(::open(infoFile.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600));
        if (!fd && errno == EEXIST)
            continue;
        int error = fd ? writeAll(fd.get(), text) : errno;
        if (!error) {
            to = place.dir + "/files/" + unique;
            error = renameNew(from, to);
        }
        if (!error) {
            if (n > 1)
                place.next[name] = n + 1;
            else
                place.next.emplace(name, 2);
            return Why::None;
        }
        if (fd)
            ::unlink(infoFile.c_str());
        if (fd && error == EEXIST) // an orphan without info file
            continue;
        status = osStatus(uint32_t(error));
        if (error == EXDEV)
            return Why::NoTrash;
        return error == EINVAL ? Why::IntoItself : whyOf(status);
    }
}

Why Trash::restore(const std::string &trashed, const std::string &to, Status &status)
{
    if (const int error = renameNew(trashed, to)) {
        status = osStatus(uint32_t(error));
        return whyOf(status);
    }
    const std::string files = parentPath(trashed);
    ::unlink((parentPath(files) + "/info/" + baseName(trashed) + ".trashinfo").c_str());
    return Why::None;
}

} // namespace qtx::ops

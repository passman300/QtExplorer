#include "listing/dirreader.h"

#include "core/os.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <semaphore>
#include <system_error>
#include <thread>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace qtx {

namespace {

constexpr size_t kBufferBytes = 256 * 1024;
constexpr size_t kStatGrain = 64;

struct LinuxDirent64 {
    uint64_t ino;
    int64_t off;
    uint16_t reclen;
    uint8_t type;
    char name[1];
};

int64_t toMs(const struct statx_timestamp &t)
{
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

} // namespace

struct DirReader::Impl {
    struct Pending {
        const char *name;
        uint64_t ino;
        uint8_t type;
    };
    struct Helper {
        std::binary_semaphore start{0};
        std::thread thread;
    };

    int fd = -1;
    uint32_t devMajor = 0, devMinor = 0;
    std::unique_ptr<char[]> current = std::make_unique_for_overwrite<char[]>(kBufferBytes);
    std::unique_ptr<char[]> ahead = std::make_unique_for_overwrite<char[]>(kBufferBytes);
    long aheadBytes = 0;
    bool first = true;
    std::vector<Pending> pending;
    std::vector<RawDirEntry> *out = nullptr;

    unsigned maxHelpers;
    std::vector<std::unique_ptr<Helper>> helpers;
    std::counting_semaphore<> finished{0};
    std::atomic<size_t> nextChunk{0};
    bool quit = false;

    explicit Impl(unsigned n) : maxHelpers(n) {}
    ~Impl()
    {
        quit = true;
        for (const auto &h : helpers)
            h->start.release();
        for (const auto &h : helpers)
            h->thread.join();
        close();
    }

    void close()
    {
        if (fd >= 0)
            ::close(fd);
        fd = -1;
    }

    long read(char *buffer) { return syscall(SYS_getdents64, fd, buffer, kBufferBytes); }

    // False when the entry vanished between listing and stat.
    bool describe(const Pending &p, RawDirEntry &e) const
    {
        e.name = p.name;
        e.fileId = p.ino;
        e.size = e.allocated = 0;
        e.mtimeMs = e.ctimeMs = 0;
        e.links = 1;
        e.attrs = e.name.front() == '.' ? kHidden : 0;

        struct statx st;
        constexpr unsigned kWanted = STATX_TYPE | STATX_MODE | STATX_NLINK | STATX_SIZE
            | STATX_BLOCKS | STATX_MTIME | STATX_BTIME;
        constexpr int kFlags = AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT | AT_STATX_DONT_SYNC;
        if (statx(fd, p.name, kFlags, kWanted, &st) != 0) {
            if (errno == ENOENT)
                return false;
            if (p.type == 4) // DT_DIR
                e.attrs |= kDir;
            else if (p.type == 10) // DT_LNK
                e.attrs |= kReparse;
            return true;
        }
        e.size = st.stx_size;
        e.allocated = st.stx_blocks * 512;
        e.mtimeMs = toMs(st.stx_mtime);
        if (st.stx_mask & STATX_BTIME)
            e.ctimeMs = toMs(st.stx_btime);
        e.links = st.stx_nlink;
        if ((st.stx_mode & 0222) == 0)
            e.attrs |= kReadOnly;
        if (S_ISDIR(st.stx_mode)) {
            e.attrs |= kDir;
            e.size = e.allocated = 0;
            if ((st.stx_attributes & STATX_ATTR_MOUNT_ROOT) || st.stx_dev_major != devMajor
                || st.stx_dev_minor != devMinor)
                e.attrs |= kReparse;
        } else if (S_ISLNK(st.stx_mode)) {
            e.attrs |= kReparse;
            struct stat target;
            if (fstatat(fd, p.name, &target, AT_NO_AUTOMOUNT) == 0 && S_ISDIR(target.st_mode)) {
                e.attrs |= kDir;
                e.size = e.allocated = 0;
            }
        }
        return true;
    }

    void describeChunks()
    {
        const size_t n = pending.size();
        for (size_t c; (c = nextChunk.fetch_add(1, std::memory_order_relaxed) * kStatGrain) < n;) {
            for (size_t i = c; i < std::min(n, c + kStatGrain); ++i) {
                if (!describe(pending[i], (*out)[i]))
                    (*out)[i].name = {};
            }
        }
    }

    void help(Helper *me)
    {
        for (;;) {
            me->start.acquire();
            if (quit)
                return;
            describeChunks();
            finished.release();
        }
    }

    void startHelpers()
    {
        while (helpers.size() < maxHelpers) {
            auto helper = std::make_unique<Helper>();
            try {
                helper->thread = std::thread(&Impl::help, this, helper.get());
            } catch (const std::system_error &) {
                maxHelpers = static_cast<unsigned>(helpers.size());
                return;
            }
            helpers.push_back(std::move(helper));
        }
    }

    void describeAll(std::vector<RawDirEntry> &batch, bool largeFolder)
    {
        batch.resize(pending.size());
        out = &batch;
        nextChunk.store(0, std::memory_order_relaxed);
        size_t used = 0;
        if (largeFolder && maxHelpers) {
            startHelpers();
            used = helpers.size();
        }
        for (size_t i = 0; i < used; ++i)
            helpers[i]->start.release();
        describeChunks();
        for (size_t i = 0; i < used; ++i)
            finished.acquire();
        std::erase_if(batch, [](const RawDirEntry &e) { return e.name.empty(); });
    }
};

DirReader::DirReader(unsigned helpers, bool) : d_(std::make_unique<Impl>(helpers)) {}
DirReader::~DirReader() = default;

Status DirReader::open(const std::string &path)
{
    d_->close();
    d_->first = true;
    d_->fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (d_->fd < 0)
        return lastOsStatus();
    struct statx st;
    if (statx(d_->fd, "", AT_EMPTY_PATH | AT_STATX_DONT_SYNC, STATX_TYPE, &st) != 0)
        return lastOsStatus();
    d_->devMajor = st.stx_dev_major;
    d_->devMinor = st.stx_dev_minor;
    return {};
}

Status DirReader::next(std::vector<RawDirEntry> &batch, bool &end)
{
    Impl &d = *d_;
    batch.clear();
    end = true;
    const bool large = !d.first;
    long bytes = d.aheadBytes;
    if (d.first)
        bytes = d.read(d.current.get());
    else
        std::swap(d.current, d.ahead);
    d.first = false;
    if (bytes < 0)
        return lastOsStatus();
    if (bytes == 0)
        return {};

    // Reading one buffer ahead is cheap and tells whether this one is the last.
    d.aheadBytes = d.read(d.ahead.get());
    const Status aheadStatus = d.aheadBytes < 0 ? lastOsStatus() : Status{};
    end = d.aheadBytes <= 0;

    d.pending.clear();
    for (long pos = 0; pos < bytes;) {
        const char *record = d.current.get() + pos;
        uint16_t length;
        Impl::Pending p;
        std::memcpy(&p.ino, record + offsetof(LinuxDirent64, ino), sizeof p.ino);
        std::memcpy(&length, record + offsetof(LinuxDirent64, reclen), sizeof length);
        p.type = static_cast<uint8_t>(record[offsetof(LinuxDirent64, type)]);
        p.name = record + offsetof(LinuxDirent64, name);
        if (std::strcmp(p.name, ".") != 0 && std::strcmp(p.name, "..") != 0)
            d.pending.push_back(p);
        pos += length;
    }
    d.describeAll(batch, large || !end);
    return aheadStatus;
}

} // namespace qtx

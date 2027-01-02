#include "index/walk.h"

#include "core/os.h"
#include "listing/dirreader.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>

namespace qtx {

namespace {

constexpr uint64_t kRootFrn = 1;

struct Folder {
    std::string path;
    uint64_t frn;
};

class Walk {
public:
    Walk(const std::string &root, unsigned workerCount, const CancelToken &cancel,
         const std::function<void(uint64_t)> &onProgress)
        : token(cancel), progress(onProgress), workers(workerCount), helpers(workerCount - 1)
    {
        queue.push_back({root, kRootFrn});
    }

    // Each worker keeps its own stack of folders and only shares when others starve.
    void work(VolumeIndex::Builder &builder)
    {
        // One huge folder would otherwise keep a single worker busy while the rest wait.
        DirReader reader(helpers);
        std::vector<RawDirEntry> batch;
        std::vector<Folder> mine;
        uint64_t nextId = 0, lastId = 0;
        for (;;) {
            if (mine.empty() && !take(mine))
                return;
            const Folder folder = std::move(mine.back());
            mine.pop_back();

            Status status = reader.open(folder.path);
            uint64_t found = 0;
            for (bool end = !status; !end;) {
                if (token.cancelled())
                    return stop();
                status = reader.next(batch, end);
                end = end || !status;
                found += batch.size();
                for (const RawDirEntry &e : batch) {
                    if (nextId == lastId) {
                        nextId = ids.fetch_add(kIdBlock, std::memory_order_relaxed);
                        lastId = nextId + kIdBlock;
                    }
                    const uint64_t own = nextId++;
                    const bool dir = e.attrs & kDir;
                    const uint64_t frn = !dir && e.links > 1 && e.fileId ? linked(e.fileId, own) : own;
                    if (builder.add({frn, folder.frn, e.size, e.allocated, e.mtimeMs, e.attrs, e.name})
                        && dir && !(e.attrs & kReparse))
                        mine.push_back({joinPath(folder.path, e.name), frn});
                }
            }
            if (!status) {
                unreadable.fetch_add(1, std::memory_order_relaxed);
                if (folder.frn == kRootFrn)
                    rootStatus = status;
            }
            count(found);
            if (waiting.load(std::memory_order_relaxed) && mine.size() > 1)
                share(mine);
        }
    }

    void setWorkers(unsigned n)
    {
        const std::lock_guard lock(mutex);
        workers = n;
        if (waiting == workers && queue.empty())
            done = true;
        wake.notify_all();
    }

    std::atomic<uint64_t> unreadable{0};
    Status rootStatus; // written by the one worker that reads the root

private:
    static constexpr uint64_t kIdBlock = 1024;

    bool take(std::vector<Folder> &mine)
    {
        std::unique_lock lock(mutex);
        waiting.fetch_add(1, std::memory_order_relaxed);
        if (waiting == workers && queue.empty())
            done = true; // nobody is left who could find more
        if (done)
            wake.notify_all();
        wake.wait(lock, [&] { return done || !queue.empty(); });
        waiting.fetch_sub(1, std::memory_order_relaxed);
        if (done)
            return false;
        // Take a fair part at once, so that a wide level does not fight for the lock.
        for (size_t n = std::max<size_t>(1, queue.size() / (2 * workers)); n > 0; --n) {
            mine.push_back(std::move(queue.back()));
            queue.pop_back();
        }
        return true;
    }

    void share(std::vector<Folder> &mine)
    {
        // The oldest folders are nearest to the root, so they carry the most work.
        const auto half = mine.begin() + static_cast<ptrdiff_t>(mine.size() / 2);
        {
            const std::lock_guard lock(mutex);
            queue.insert(queue.end(), std::make_move_iterator(mine.begin()),
                         std::make_move_iterator(half));
        }
        wake.notify_all();
        mine.erase(mine.begin(), half);
    }

    void stop()
    {
        const std::lock_guard lock(mutex);
        done = true;
        wake.notify_all();
    }

    uint64_t linked(uint64_t inode, uint64_t own)
    {
        const std::lock_guard lock(linkMutex);
        return links.try_emplace(inode, own).first->second;
    }

    void count(uint64_t n)
    {
        constexpr uint64_t kStep = 16384;
        const uint64_t before = seen.fetch_add(n, std::memory_order_relaxed);
        if (progress && before / kStep != (before + n) / kStep)
            progress(before + n);
    }

    const CancelToken &token;
    const std::function<void(uint64_t)> &progress;
    unsigned workers;
    const unsigned helpers;
    std::mutex mutex, linkMutex;
    std::condition_variable wake;
    std::vector<Folder> queue;
    std::unordered_map<uint64_t, uint64_t> links;
    std::atomic<unsigned> waiting{0};
    std::atomic<uint64_t> ids{kRootFrn + 1}, seen{0};
    bool done = false;
};

} // namespace

WalkResult walkTree(const std::string &root, const WalkOptions &options, const CancelToken &token,
                    const std::function<void(uint64_t)> &progress)
{
    const int64_t started = nowMs();
    const std::string path = normalizePath(root);
    const VolumeInfo volume = volumeInfo(path);
    unsigned n = options.threads ? options.threads
                                 : std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
    if (options.background)
        n = std::max(1u, n / 2);
    Walk walk(path, n, token, progress);

    std::vector<VolumeIndex::Builder> builders;
    for (unsigned i = 0; i < n; ++i)
        builders.emplace_back(path, kRootFrn, volume.clusterBytes);
    builders[0].add({kRootFrn, kRootFrn, 0, 0, 0, kDir, {}});

    std::vector<std::thread> threads;
    try {
        for (unsigned i = 0; i < n; ++i) {
            threads.emplace_back([&, i] {
                if (options.background)
                    enterBackgroundPriority();
                walk.work(builders[i]);
            });
        }
    } catch (const std::system_error &) {
        walk.setWorkers(std::max<unsigned>(1, static_cast<unsigned>(threads.size())));
        if (threads.empty())
            walk.work(builders[0]);
    }
    for (std::thread &t : threads)
        t.join();

    WalkResult result;
    result.unreadable = walk.unreadable;
    if (token.cancelled()) {
        result.status = {Err::Cancelled, 0};
        return result;
    }
    if (!walk.rootStatus) {
        result.status = walk.rootStatus;
        return result;
    }
    for (unsigned i = 1; i < n; ++i)
        builders[0].merge(std::move(builders[i]));
    result.index = builders[0].finish({volume.serial, started});
    if (!result.index)
        result.status = {Err::Unsupported, 0};
    return result;
}

} // namespace qtx

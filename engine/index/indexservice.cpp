#include "index/indexservice.h"

#include "core/hash.h"
#include "core/os.h"
#include "index/volumeindex_p.h"
#include "index/walk.h"
#include "ipc/mftclient.h"
#include "listing/dirview.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <queue>
#include <set>
#include <thread>
#include <tuple>

namespace qtx {

namespace {

// A thread that runs its tasks in order. Stopping drops what has not started, except for
// one last task.
class SerialThread {
public:
    void push(Task task)
    {
        const std::lock_guard lock(mutex_);
        if (stop_)
            return;
        tasks_.push_back(std::move(task));
        wake_.notify_one();
    }

    void run()
    {
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [&] { return stop_ || !tasks_.empty(); });
            if (stop_)
                break;
            Task task = std::move(tasks_.front());
            tasks_.pop_front();
            lock.unlock();
            task();
            task = nullptr;
            lock.lock();
        }
        const Task last = std::move(last_);
        lock.unlock();
        if (last)
            last();
        lock.lock();
        exited_ = true;
        wake_.notify_all();
    }

    void stop(Task last = {})
    {
        std::deque<Task> dropped;
        const std::lock_guard lock(mutex_);
        stop_ = true;
        last_ = std::move(last);
        dropped.swap(tasks_);
        wake_.notify_all();
    }

    bool waitExited(std::chrono::steady_clock::time_point deadline)
    {
        std::unique_lock lock(mutex_);
        return wake_.wait_until(lock, deadline, [&] { return exited_; });
    }

private:
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Task> tasks_;
    Task last_;
    bool stop_ = false, exited_ = false;
};

bool isUnder(std::string_view path, std::string_view root)
{
    return path.size() >= root.size() && sameFileName(path.substr(0, root.size()), root)
        && (path.size() == root.size() || root.back() == kSeparator || path[root.size()] == kSeparator);
}

} // namespace

struct IndexService::Impl : std::enable_shared_from_this<Impl> {
    struct Volume {
        std::string root;
        IndexPtr index;
        VolumeState state;
        bool fresh = false; // read completely in this session
        bool dirty = false; // has changed since it was saved
        bool walking = false;
        CancelToken walk, fast; // replaced under `mutex`
        // The fast scan counts entries, so a walk beside it does not report its own.
        std::shared_ptr<std::atomic<bool>> fastCounts = std::make_shared<std::atomic<bool>>(false);
        // Folders observed while the volume is read. That may have got to them before or
        // after, so they are simply read once more when it is done.
        std::set<std::string> during;

        bool reading() const { return walking || state.fastScanning; }
    };

    Jobs &jobs;
    const std::string cacheDir;
    const std::function<void(const VolumeState &)> changed;
    const CancelToken life;
    const std::shared_ptr<HelperLauncher> launcher; // may be null

    // `writer` is the only thread that changes an index or a Volume. `scanner` walks and
    // `fastScanner` waits for the helper, each for one volume at a time. They are detached if the OS never returns from a call, so
    // they hold Impl alive by themselves.
    SerialThread writer, scanner, fastScanner;
    std::thread writerThread, scannerThread, fastThread;

    std::mutex mutex; // guards `volumes` itself and Volume::index for other threads
    std::vector<std::unique_ptr<Volume>> volumes;

    // writer thread only: new folders whose contents have to be read
    std::deque<std::string> crawlQueue;
    unsigned crawling = 0;

    Impl(Jobs &j, std::string dir, std::function<void(const VolumeState &)> cb,
         std::shared_ptr<HelperLauncher> l)
        : jobs(j), cacheDir(std::move(dir)), changed(std::move(cb)), launcher(std::move(l))
    {
    }

    std::string cacheFile(const std::string &root) const
    {
        char name[32];
        std::snprintf(name, sizeof name, "%016llx.qtxindex",
                      static_cast<unsigned long long>(hashBytes(root)));
        return joinPath(cacheDir, name);
    }

    void report(const VolumeState &state)
    {
        if (!life.cancelled())
            jobs.post(life, [self = shared_from_this(), state] { self->changed(state); });
    }

    void publish(Volume &v, IndexPtr index)
    {
        const std::lock_guard lock(mutex);
        v.index = std::move(index);
    }

    // A token that ends with the service, too.
    CancelToken renew(CancelToken Volume::*token, Volume &v)
    {
        const std::lock_guard lock(mutex);
        v.*token = CancelToken();
        if (life.cancelled())
            (v.*token).cancel();
        return v.*token;
    }

    void cancelAll()
    {
        life.cancel();
        const std::lock_guard lock(mutex);
        for (const auto &v : volumes) {
            v->walk.cancel();
            v->fast.cancel();
        }
    }

    // The innermost opened volume that holds `path`.
    Volume *volumeFor(std::string_view path)
    {
        Volume *best = nullptr;
        for (const auto &v : volumes) {
            if (isUnder(path, v->root) && (!best || v->root.size() > best->root.size()))
                best = v.get();
        }
        return best;
    }

    std::vector<IndexPtr> snapshot(const std::string &under)
    {
        const std::lock_guard lock(mutex);
        std::vector<IndexPtr> out;
        if (!under.empty()) {
            if (const Volume *v = volumeFor(normalizePath(under)); v && v->index)
                out.push_back(v->index);
            return out;
        }
        for (const auto &v : volumes) {
            if (v->index)
                out.push_back(v->index);
        }
        return out;
    }

    // ------------------------------------------------------------ writer thread

    Volume &open(const std::string &root, bool again)
    {
        Volume *v = nullptr;
        for (const auto &known : volumes) {
            if (sameFileName(known->root, root))
                v = known.get();
        }
        const bool isNew = !v;
        if (isNew) {
            const std::lock_guard lock(mutex);
            volumes.push_back(std::make_unique<Volume>());
            v = volumes.back().get();
            v->root = root;
            v->state.root = root;
        }
        if (isNew) {
            v->state.canUseMft = launcher && launcher->driveLetter(root) != 0;
            loadCache(*v);
        }
        if ((isNew || again) && !v->walking)
            startWalk(*v);
        return *v;
    }

    void loadCache(Volume &v)
    {
        Status status;
        const std::string file = cacheFile(v.root);
        IndexPtr index = VolumeIndex::load(file, status);
        if (!index) {
            if (status.err == Err::Corrupt)
                removeFile(file);
            return;
        }
        // Another stick in the same drive letter is another volume.
        if (index->rootPath() != v.root
            || index->checkpoint().volumeSerial != volumeInfo(v.root).serial)
            return;
        v.state.phase = VolumeState::Cached;
        describe(v, *index);
        publish(v, std::move(index));
        report(v.state);
    }

    static void describe(Volume &v, const VolumeIndex &index)
    {
        const VolumeIndex::Reader reader(index);
        // Only the MFT scan knows real file ids.
        v.state.source = IndexAccess::impl(reader).realIds ? VolumeState::Mft : VolumeState::Walk;
        v.state.entries = reader.liveCount();
        v.state.asOfMs = IndexAccess::impl(reader).checkpoint.takenMs;
    }

    // After something has ended: what the volume is now.
    void settle(Volume &v)
    {
        if (v.index)
            describe(v, *v.index);
        else
            v.state.entries = 0;
        v.state.phase = v.reading() ? VolumeState::Scanning
            : v.fresh && v.state.status ? VolumeState::Ready
                                        : VolumeState::Failed;
        report(v.state);
    }

    void save(Volume &v)
    {
        v.dirty = false;
        if (makeDirs(cacheDir))
            v.index->save(cacheFile(v.root)); // without a cache the next start only takes longer
    }

    // Folders that changed while the volume was read have to be read again.
    void adopt(Volume &v, IndexPtr index)
    {
        publish(v, std::move(index));
        v.fresh = true;
        crawlQueue.insert(crawlQueue.end(), v.during.begin(), v.during.end());
        if (!v.reading())
            v.during.clear(); // otherwise whatever comes next needs them again
        crawlMore();
    }

    void startWalk(Volume &v)
    {
        v.walking = true;
        v.state.phase = VolumeState::Scanning;
        v.state.status = {};
        report(v.state);
        const CancelToken token = renew(&Volume::walk, v);
        scanner.push([this, vol = &v, root = v.root, token, silent = v.fastCounts] {
            auto nextReport = std::chrono::steady_clock::now();
            std::mutex reportMutex;
            const WalkResult walked =
                walkTree(root, {.background = true}, token, [&](uint64_t entries) {
                    const std::lock_guard lock(reportMutex);
                    const auto now = std::chrono::steady_clock::now();
                    if (now < nextReport)
                        return;
                    nextReport = now + std::chrono::milliseconds(200);
                    if (!*silent)
                        writer.push([this, vol, token, entries] { progress(*vol, token, entries); });
                });
            writer.push([this, vol, token, walked] { finishWalk(*vol, token, walked); });
        });
    }

    void progress(Volume &v, const CancelToken &token, uint64_t entries)
    {
        if (token.cancelled() || !v.reading())
            return;
        VolumeState now = v.state;
        now.entries = entries;
        report(now);
    }

    void finishWalk(Volume &v, const CancelToken &token, const WalkResult &walked)
    {
        if (token.cancelled())
            return; // a fast scan made it superfluous, and perhaps another walk runs by now
        v.walking = false;
        v.state.status = walked.status;
        v.state.unreadable = walked.unreadable;
        if (walked.index)
            adopt(v, walked.index);
        else if (!v.reading())
            v.during.clear();
        settle(v);
        if (walked.index)
            save(v);
    }

    void fastScan(const std::string &root)
    {
        Volume &v = open(root, false);
        if (v.state.fastScanning)
            return;
        if (!v.state.canUseMft) {
            v.state.fastStatus = {Err::Unsupported, 0};
            report(v.state);
            return;
        }
        v.state.fastScanning = true;
        v.state.fastStatus = {};
        v.state.phase = VolumeState::Scanning;
        report(v.state);
        const CancelToken token = renew(&Volume::fast, v);
        fastScanner.push([this, vol = &v, root = v.root, token, counts = v.fastCounts] {
            const MftScanResult scanned = scanWithHelper(*launcher, {.root = root}, token, [&](uint64_t entries) {
                *counts = true;
                writer.push([this, vol, token, entries] { progress(*vol, token, entries); });
            });
            *counts = false;
            writer.push([this, vol, scanned] { finishFastScan(*vol, scanned); });
        });
    }

    void finishFastScan(Volume &v, const MftScanResult &scanned)
    {
        v.state.fastScanning = false;
        v.state.fastStatus = scanned.status;
        if (scanned.index) {
            v.walk.cancel();
            v.walking = false;
            v.state.status = {};
            v.state.unreadable = 0;
            adopt(v, scanned.index);
        } else if (!v.reading()) {
            v.during.clear();
        }
        settle(v);
        if (scanned.index)
            save(v);
    }

    void observe(const ListingPtr &listing)
    {
        Volume *v = volumeFor(listing->path);
        if (!v || !listing->complete)
            return;
        if (v->reading()) {
            constexpr size_t kRemembered = 256;
            if (v->during.size() < kRemembered)
                v->during.insert(listing->path);
        }
        if (v->index)
            reconcile(*v, *listing);
    }

    void reconcile(Volume &v, const DirListing &listing)
    {
        // Cheap signs of a change. One that only touches dates is not worth a save.
        const auto marks = [&v] {
            const VolumeIndex::Reader reader(*v.index);
            return std::tuple(reader.count(), reader.liveCount(), reader.size(reader.root()));
        };
        const auto before = marks();
        std::vector<std::string> newDirs;
        auto applied = v.index->reconcile(listing, &newDirs);
        if (applied == VolumeIndex::Apply::NeedsCompaction) {
            publish(v, v.index->compacted(listing.entries.size(), listing.names.size() + listing.entries.size()));
            applied = v.index->reconcile(listing, &newDirs);
        }
        if (applied == VolumeIndex::Apply::NeedsRescan) {
            // The index does not know this folder: start from the nearest one it knows.
            const VolumeIndex::Reader reader(*v.index);
            if (reader.find(listing.path) == kNoEntry) {
                std::string path = parentPath(listing.path);
                EntryId id = kNoEntry;
                while (!path.empty() && (id = reader.find(path)) == kNoEntry)
                    path = parentPath(path);
                // Whatever lies behind a link or mount point is not part of this volume.
                if (id != kNoEntry && (id == reader.root() || !(reader.attrs(id) & kReparse)))
                    newDirs.push_back(path);
            }
        }
        v.dirty = v.dirty || marks() != before;
        for (std::string &path : newDirs)
            crawlQueue.push_back(std::move(path));
        crawlMore();
    }

    // The last thing the writer does. The app waits for it, so large indexes are left
    // out: they are read again after the next start anyway.
    void saveChanges()
    {
        constexpr size_t kCheapBytes = 256u << 20;
        for (const auto &v : volumes) {
            if (v->index && v->dirty && v->index->memoryBytes() <= kCheapBytes)
                save(*v);
        }
    }

    // Reads new folders with two jobs at most, so that the user's own listings come first.
    void crawlMore()
    {
        while (crawling < 2 && !crawlQueue.empty() && !life.cancelled()) {
            ++crawling;
            jobs.run(Lane::Io, life,
                     [self = shared_from_this(), path = std::move(crawlQueue.front())](const CancelToken &token) {
                         ListingPtr listing;
                         listDirectory(path, token, [&](ListEvent e) {
                             if (e.last)
                                 listing = std::move(e.listing);
                         });
                         self->writer.push([me = self.get(), listing = std::move(listing)] {
                             --me->crawling;
                             if (listing)
                                 me->observe(listing);
                             me->crawlMore();
                         });
                     });
            crawlQueue.pop_front();
        }
    }
};

IndexService::IndexService(Jobs &jobs, std::string cacheDir,
                           std::function<void(const VolumeState &)> changed,
                           std::shared_ptr<HelperLauncher> launcher)
    : d_(std::make_shared<Impl>(jobs, normalizePath(cacheDir), std::move(changed),
                                launcher ? std::move(launcher) : makeHelperLauncher()))
{
    d_->writerThread = std::thread([d = d_] { d->writer.run(); });
    d_->scannerThread = std::thread([d = d_] { d->scanner.run(); });
    d_->fastThread = std::thread([d = d_] { d->fastScanner.run(); });
}

IndexService::~IndexService()
{
    d_->cancelAll();
    d_->scanner.stop();
    d_->fastScanner.stop();
    d_->writer.stop([d = d_.get()] { d->saveChanges(); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    const auto end = [&](SerialThread &serial, std::thread &thread) {
        if (!thread.joinable())
            return;
        if (serial.waitExited(deadline))
            thread.join();
        else
            thread.detach();
    };
    end(d_->scanner, d_->scannerThread);
    end(d_->fastScanner, d_->fastThread);
    end(d_->writer, d_->writerThread);
}

void IndexService::open(std::string root)
{
    d_->writer.push([d = d_.get(), root = normalizePath(root)] { d->open(root, false); });
}

void IndexService::rescan(std::string root)
{
    d_->writer.push([d = d_.get(), root = normalizePath(root)] { d->open(root, true); });
}

void IndexService::fastScan(std::string root)
{
    d_->writer.push([d = d_.get(), root = normalizePath(root)] { d->fastScan(root); });
}

void IndexService::clearCache()
{
    d_->writer.push([d = d_.get()] {
        for (const auto &v : d->volumes)
            v->dirty = false;
        ListingPtr files;
        listDirectory(d->cacheDir, d->life, [&](ListEvent e) { files = std::move(e.listing); });
        for (uint32_t row = 0; files && row < files->entries.size(); ++row) {
            if (files->name(row).find(".qtxindex") != std::string_view::npos)
                removeFile(joinPath(d->cacheDir, files->name(row)));
        }
    });
}

void IndexService::observed(ListingPtr listing)
{
    d_->writer.push([d = d_.get(), listing = std::move(listing)] { d->observe(listing); });
}

CancelToken IndexService::search(Query query, std::function<void(SearchResult)> done)
{
    CancelToken token;
    d_->jobs.run(Lane::Cpu, token,
                 [d = d_, query = std::move(query), done = std::move(done)](const CancelToken &t) {
                     auto result = std::make_shared<SearchResult>(
                         qtx::search(d->snapshot(query.under), query, d->jobs, t));
                     d->jobs.post(t, [d, result, done] {
                         if (!d->life.cancelled())
                             done(std::move(*result));
                     });
                 });
    return token;
}

CancelToken IndexService::folderSizes(ListingPtr listing, std::function<void(std::vector<uint64_t>)> done)
{
    CancelToken token;
    d_->jobs.run(
        Lane::Cpu, token,
        [d = d_, listing = std::move(listing), done = std::move(done)](const CancelToken &t) {
            auto sizes = std::make_shared<std::vector<uint64_t>>(listing->entries.size(), kUnknownSize);
            LookupTable rows(listing->entries.size());
            for (uint32_t row = 0; row < sizes->size(); ++row) {
                if (listing->entries[row].attrs & kDir)
                    rows.insert(hashBytes(listing->name(row)), row);
                else
                    (*sizes)[row] = listing->entries[row].size;
            }
            for (const IndexPtr &index : d->snapshot(listing->path)) {
                const VolumeIndex::Reader reader(*index);
                const EntryId dir = reader.find(listing->path);
                if (dir == kNoEntry)
                    continue;
                for (EntryId id = reader.firstChild(dir); id != kNoEntry; id = reader.nextSibling(id)) {
                    // Nothing below a link or mount point was counted.
                    if (!(reader.attrs(id) & kDir) || (reader.attrs(id) & kReparse))
                        continue;
                    const std::string_view name = reader.name(id);
                    const uint32_t row = rows.find(
                        hashBytes(name), [&](uint32_t r) { return listing->name(r) == name; });
                    if (row != LookupTable::kNone)
                        (*sizes)[row] = reader.size(id);
                }
            }
            d->jobs.post(t, [d, sizes, done] {
                if (!d->life.cancelled())
                    done(std::move(*sizes));
            });
        });
    return token;
}

CancelToken IndexService::treemap(std::string folder, uint32_t maxNodes,
                                  std::function<void(std::vector<MapNode>)> done)
{
    CancelToken token;
    d_->jobs.run(
        Lane::Cpu, token,
        [d = d_, folder = normalizePath(folder), maxNodes, done = std::move(done)](const CancelToken &t) {
            auto nodes = std::make_shared<std::vector<MapNode>>();
            for (const IndexPtr &index : d->snapshot(folder)) {
                struct Open {
                    uint64_t bytes;
                    EntryId id;
                    uint32_t parent;
                    bool operator<(const Open &o) const
                    {
                        return bytes != o.bytes ? bytes < o.bytes : id > o.id;
                    }
                };
                const VolumeIndex::Reader reader(*index);
                std::priority_queue<Open> open;
                if (const EntryId top = reader.find(folder); top != kNoEntry)
                    open.push({reader.size(top), top, 0});
                // Always taking the largest entry left means a folder is opened before
                // anything inside it, and the small ones fall off the end.
                while (!open.empty() && nodes->size() < maxNodes && !t.cancelled()) {
                    const Open at = open.top();
                    open.pop();
                    const auto position = static_cast<uint32_t>(nodes->size());
                    nodes->push_back({std::string(reader.name(at.id)), at.bytes,
                                      static_cast<uint16_t>(reader.attrs(at.id) & ~kLinkAlias), at.parent,
                                      reader.mtimeMs(at.id)});
                    for (EntryId c = reader.firstChild(at.id); c != kNoEntry; c = reader.nextSibling(c)) {
                        if (reader.size(c) && !(reader.attrs(c) & kLinkAlias))
                            open.push({reader.size(c), c, position});
                    }
                }
            }
            if (!nodes->empty())
                nodes->front().name = folder;
            d->jobs.post(t, [d, nodes, done] {
                if (!d->life.cancelled())
                    done(std::move(*nodes));
            });
        });
    return token;
}

} // namespace qtx

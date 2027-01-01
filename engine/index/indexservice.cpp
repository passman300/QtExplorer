#include "index/indexservice.h"

#include "core/hash.h"
#include "core/os.h"
#include "index/volumeindex.h"
#include "index/walk.h"
#include "listing/dirview.h"

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <queue>
#include <set>
#include <thread>

namespace qtx {

namespace {

// A thread that runs its tasks in order. Stopping drops what has not started.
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
        exited_ = true;
        wake_.notify_all();
    }

    void stop()
    {
        std::deque<Task> dropped;
        const std::lock_guard lock(mutex_);
        stop_ = true;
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
        bool walking = false;
        // Folders observed while a walk runs. It may have read them before or after
        // that, so they are simply read once more when it is done.
        std::set<std::string> during;
    };

    Jobs &jobs;
    const std::string cacheDir;
    const std::function<void(const VolumeState &)> changed;
    const CancelToken life;

    // `writer` is the only thread that changes an index or a Volume. `scanner` walks,
    // one volume at a time. They are detached if the OS never returns from a call, so
    // they hold Impl alive by themselves.
    SerialThread writer, scanner;
    std::thread writerThread, scannerThread;

    std::mutex mutex; // guards `volumes` itself and Volume::index for other threads
    std::vector<std::unique_ptr<Volume>> volumes;

    // writer thread only: new folders whose contents have to be read
    std::deque<std::string> crawlQueue;
    unsigned crawling = 0;

    Impl(Jobs &j, std::string dir, std::function<void(const VolumeState &)> cb)
        : jobs(j), cacheDir(std::move(dir)), changed(std::move(cb))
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

    void open(const std::string &root, bool again)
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
        if (isNew)
            loadCache(*v);
        if ((isNew || again) && !v->walking)
            startWalk(*v);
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
        v.state.source = VolumeState::Walk;
        v.state.entries = VolumeIndex::Reader(*index).liveCount();
        v.state.asOfMs = index->checkpoint().takenMs;
        publish(v, std::move(index));
        report(v.state);
    }

    void startWalk(Volume &v)
    {
        v.walking = true;
        v.state.phase = VolumeState::Scanning;
        v.state.status = {};
        report(v.state);
        scanner.push([this, vol = &v, root = v.root, state = v.state] {
            auto nextReport = std::chrono::steady_clock::now();
            std::mutex reportMutex;
            const WalkResult walked =
                walkTree(root, {.background = true}, life, [&](uint64_t entries) {
                    const std::lock_guard lock(reportMutex);
                    const auto now = std::chrono::steady_clock::now();
                    if (now < nextReport)
                        return;
                    nextReport = now + std::chrono::milliseconds(200);
                    VolumeState progress = state;
                    progress.entries = entries;
                    report(progress);
                });
            writer.push([this, vol, walked] { finishWalk(*vol, walked); });
        });
    }

    void finishWalk(Volume &v, const WalkResult &walked)
    {
        v.walking = false;
        v.state.unreadable = walked.unreadable;
        v.state.status = walked.status;
        std::set<std::string> during;
        during.swap(v.during);
        if (!walked.index) {
            v.state.phase = VolumeState::Failed;
            if (v.index)
                v.state.entries = VolumeIndex::Reader(*v.index).liveCount();
            report(v.state);
            return;
        }
        publish(v, walked.index);
        crawlQueue.insert(crawlQueue.end(), during.begin(), during.end());
        crawlMore();
        v.state.phase = VolumeState::Ready;
        v.state.source = VolumeState::Walk;
        v.state.asOfMs = v.index->checkpoint().takenMs;
        v.state.entries = VolumeIndex::Reader(*v.index).liveCount();
        report(v.state);
        if (makeDirs(cacheDir))
            v.index->save(cacheFile(v.root)); // without a cache the next start only takes longer
    }

    void observe(const ListingPtr &listing)
    {
        Volume *v = volumeFor(listing->path);
        if (!v || !listing->complete)
            return;
        if (v->walking) {
            constexpr size_t kRemembered = 256;
            if (v->during.size() < kRemembered)
                v->during.insert(listing->path);
        }
        if (v->index)
            reconcile(*v, *listing);
    }

    void reconcile(Volume &v, const DirListing &listing)
    {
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
        for (std::string &path : newDirs)
            crawlQueue.push_back(std::move(path));
        crawlMore();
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
                           std::function<void(const VolumeState &)> changed)
    : d_(std::make_shared<Impl>(jobs, normalizePath(cacheDir), std::move(changed)))
{
    d_->writerThread = std::thread([d = d_] { d->writer.run(); });
    d_->scannerThread = std::thread([d = d_] { d->scanner.run(); });
}

IndexService::~IndexService()
{
    d_->life.cancel();
    d_->scanner.stop();
    d_->writer.stop();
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

void IndexService::clearCache()
{
    d_->writer.push([d = d_.get()] {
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

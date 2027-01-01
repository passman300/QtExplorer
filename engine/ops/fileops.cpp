#include "ops/fileops.h"

#include "ops/ops_p.h"

#include <condition_variable>
#include <deque>
#include <thread>
#include <utility>

namespace qtx {

using namespace ops;

struct FileOps::Impl : std::enable_shared_from_this<FileOps::Impl> {
    struct Record {
        uint64_t id;
        OpKind kind;
        std::vector<Step> steps;
        uint64_t replaced = 0;
    };

    explicit Impl(Poster p) : post(std::move(p)) {}

    // Runs `body` on its own thread and `done` on the UI thread, unless this object is gone.
    template <typename T>
    CancelToken launch(OnProgress onProgress, std::function<void(Work &, T &)> body,
                       std::function<void(Impl &, Work &, T &)> done);

    CancelToken history(std::deque<Record> Impl::*from, std::deque<Record> Impl::*to, void *owner,
                        OnProgress, OnResult);
    void push(std::deque<Record> &stack, Record r)
    {
        stack.push_back(std::move(r));
        if (stack.size() > kUndoSteps) {
            forget(std::move(stack.front()));
            stack.pop_front();
        }
    }
    // Freeing the steps of 100,000 files would take longer than a frame.
    static void forget(Record r)
    {
        if (r.steps.size() > 1000)
            std::thread([gone = std::move(r)] {}).detach();
    }

    const Poster post;
    // UI thread only
    std::deque<Record> undo, redo;
    uint64_t nextId = 1;
    bool reverting = false;
    std::vector<CancelToken> tokens;
    bool closed = false;

    std::mutex mutex;
    std::condition_variable idle;
    int running = 0;
};

namespace {
std::atomic<int> g_workers{0};
}

template <typename T>
CancelToken FileOps::Impl::launch(OnProgress onProgress, std::function<void(Work &, T &)> body,
                                  std::function<void(Impl &, Work &, T &)> done)
{
    CancelToken token;
    std::erase_if(tokens, [](const CancelToken &t) { return t.cancelled(); });
    tokens.push_back(token);
    if (closed)
        token.cancel();
    const std::weak_ptr<Impl> weak = weak_from_this();
    std::function<void(OpProgress)> emit;
    if (onProgress) {
        emit = [weak, poster = post, onProgress = std::move(onProgress)](OpProgress p) {
            poster([weak, onProgress, p = std::move(p)] {
                if (!weak.expired())
                    onProgress(p);
            });
        };
    }
    auto work = std::make_shared<Work>(token, std::move(emit));
    {
        const std::lock_guard lock(mutex);
        ++running;
    }
    ++g_workers;
    // The thread keeps the state alive, so a stuck one is harmless after ~FileOps.
    std::thread([self = shared_from_this(), weak, work, body = std::move(body), done = std::move(done)]() mutable {
        auto out = std::make_shared<T>();
        try {
            body(*work, *out);
        } catch (const std::exception &) { // out of memory: whatever was done is consistent
            work->problem({}, {}, Why::Io);
        }
        self->post([weak, work, out, done = std::move(done)] {
            if (const auto impl = weak.lock())
                done(*impl, *work, *out);
        });
        --g_workers;
        const std::lock_guard lock(self->mutex);
        --self->running;
        self->idle.notify_all();
    }).detach();
    return token;
}

FileOps::FileOps(Poster poster) : d_(std::make_shared<Impl>(std::move(poster))) {}

FileOps::~FileOps() { shutdown(std::chrono::seconds(2)); }

bool FileOps::allWorkersEnded() { return g_workers == 0; }

bool FileOps::shutdown(std::chrono::milliseconds timeout)
{
    if (std::exchange(d_->closed, true))
        timeout = {};
    for (const CancelToken &t : d_->tokens)
        t.cancel();
    std::unique_lock lock(d_->mutex);
    return d_->idle.wait_for(lock, timeout, [this] { return d_->running == 0; });
}

CancelToken FileOps::check(OpRequest request, std::function<void(CheckResult)> done)
{
    return d_->launch<CheckResult>(
        nullptr,
        [request = std::move(request)](Work &w, CheckResult &out) {
            if (!request.sources.empty())
                out.sourceIsDir = lookup(request.sources.front()).isDir;
            if (request.kind == OpKind::Copy || request.kind == OpKind::Move)
                planTransfer(request, w, &out.collisions);
            out.cancelled = w.token.cancelled();
            w.result = {}; // of no use, and not for the UI thread to free
        },
        [done = std::move(done)](Impl &, Work &, CheckResult &out) { done(std::move(out)); });
}

CancelToken FileOps::start(OpRequest request, OnProgress onProgress, OnResult done)
{
    const OpKind kind = request.kind;
    return d_->launch<int>(
        std::move(onProgress),
        [request = std::move(request)](Work &w, int &) mutable {
            w.result.kind = request.kind;
            if (request.targets.empty() && request.kind != OpKind::Copy)
                request.sources = topmost(request.sources);
            switch (request.kind) {
            case OpKind::Copy:
            case OpKind::Move: {
                Plan plan = planTransfer(request, w, nullptr);
                transfer(w, std::move(plan), request.kind == OpKind::Move, request.ownerWindow);
                break;
            }
            case OpKind::Recycle:
                recycle(w, request);
                break;
            case OpKind::DeleteForever:
                deleteForever(w, request);
                break;
            case OpKind::Rename:
                ops::rename(w, request);
                break;
            case OpKind::NewFolder:
                newFolder(w, request);
                break;
            }
            for (Step &s : w.steps)
                s.op = request.kind;
            w.result.done = w.itemsDone;
            w.result.aborted = w.cutShort;
        },
        [kind, done = std::move(done)](Impl &d, Work &w, int &) {
            if (!w.steps.empty()) {
                w.result.undoId = d.nextId++;
                d.push(d.undo, {w.result.undoId, kind, std::move(w.steps), w.result.replaced});
                for (Impl::Record &r : d.redo)
                    Impl::forget(std::move(r));
                d.redo.clear();
            }
            done(std::move(w.result));
        });
}

CancelToken FileOps::Impl::history(std::deque<Record> Impl::*from, std::deque<Record> Impl::*to,
                                   void *owner, OnProgress onProgress, OnResult done)
{
    if (reverting || (this->*from).empty()) {
        post([weak = weak_from_this(), done = std::move(done)] {
            if (!weak.expired())
                done({});
        });
        return {};
    }
    reverting = true;
    Record record = std::move((this->*from).back());
    (this->*from).pop_back();
    const OpKind kind = record.kind;
    const uint64_t id = record.id, replaced = record.replaced;
    return launch<std::vector<Step>>(
        std::move(onProgress),
        [record = std::move(record), owner](Work &w, std::vector<Step> &left) mutable {
            w.result.kind = record.kind;
            left = std::move(record.steps);
            revert(w, left, owner);
            left.shrink_to_fit(); // or the UI thread would have to give many megabytes back
            for (Step &s : w.steps)
                s.op = record.kind;
            w.result.done = w.itemsDone;
            w.result.aborted = w.cutShort;
        },
        [from, to, kind, id, replaced, done = std::move(done)](Impl &d, Work &w, std::vector<Step> &left) {
            d.reverting = false;
            w.result.replaced = replaced;
            if (!left.empty())
                d.push(d.*from, {id, kind, std::move(left), replaced});
            if (!w.steps.empty()) {
                w.result.undoId = id;
                d.push(d.*to, {id, kind, std::move(w.steps), replaced});
            }
            done(std::move(w.result));
        });
}

bool FileOps::canUndo() const { return !d_->reverting && !d_->undo.empty(); }
bool FileOps::canRedo() const { return !d_->reverting && !d_->redo.empty(); }
OpKind FileOps::undoKind() const { return d_->undo.empty() ? OpKind::Copy : d_->undo.back().kind; }
OpKind FileOps::redoKind() const { return d_->redo.empty() ? OpKind::Copy : d_->redo.back().kind; }

CancelToken FileOps::undo(void *owner, OnProgress onProgress, OnResult done)
{
    return d_->history(&Impl::undo, &Impl::redo, owner, std::move(onProgress), std::move(done));
}

CancelToken FileOps::redo(void *owner, OnProgress onProgress, OnResult done)
{
    return d_->history(&Impl::redo, &Impl::undo, owner, std::move(onProgress), std::move(done));
}

} // namespace qtx

#include "shell/tabcontroller.h"

#include "core/os.h"
#include "view/format.h"

#include <QFileInfo>

namespace {
constexpr int kLoadingMs = 150, kLongMs = 2000;
constexpr int kMaxHistory = 200;

// The listing does not tell a mounted drive from a link. There are few of both.
std::shared_ptr<const std::vector<uint32_t>> mountsIn(const qtx::DirListing &listing, const qtx::CancelToken &token)
{
    auto out = std::make_shared<std::vector<uint32_t>>();
    for (uint32_t i = 0; i < listing.entries.size() && !token.cancelled(); ++i) {
        const quint16 attrs = listing.entries[i].attrs;
        if (attrs & qtx::kDir && attrs & qtx::kReparse && platform::isMountPoint(qtx::joinPath(listing.path, listing.name(i))))
            out->push_back(i);
    }
    return out;
}
}

TabController::TabController(AppContext &ctx, qtx::ViewSpec spec, QObject *parent) : QObject(parent), ctx_(ctx), spec_(std::move(spec))
{
    live_->spec = spec_;
    loadingTimer_.setSingleShot(true);
    connect(&loadingTimer_, &QTimer::timeout, this, [this] {
        if (loading_ == Loading::No) {
            setLoading(Loading::Yes);
            loadingTimer_.start(kLongMs - kLoadingMs);
        } else {
            setLoading(Loading::Long);
        }
    });
    relistTimer_.setSingleShot(true);
    connect(&relistTimer_, &QTimer::timeout, this, [this] { list(true); });
}

TabController::~TabController() { dropWatcher(); }

// Closing a handle on a dead share can block, so the watcher dies on a worker.
void TabController::dropWatcher()
{
    watchToken_.cancel();
    watching_ = false;
    if (watcher_)
        ctx_.jobs().run(qtx::Lane::Io, {}, [w = std::exchange(watcher_, nullptr)](const qtx::CancelToken &) mutable { w.reset(); });
}

QString TabController::path() const { return opening_ ? target_.path : at_ >= 0 ? history_[at_].path : QString(); }
bool TabController::canGoUp() const { return !parentOf(path()).isEmpty(); }

void TabController::rememberPlace(const QString &current, int scroll)
{
    if (at_ >= 0 && !failed_) {
        history_[at_].current = current;
        history_[at_].scroll = scroll;
    }
}

void TabController::navigate(const QString &path, const QString &select)
{
    const QString clean = toQString(qtx::normalizePath(toNative(path)));
    if (clean.isEmpty())
        return;
    if (!opening_ && at_ >= 0 && history_[at_].path == clean) {
        // Already there. Read it again, and select what was asked for.
        history_[at_].current = select;
        return open(history_[at_], at_);
    }
    open({clean, select, 0}, -1);
}

void TabController::back()
{
    if (canGoBack())
        open(history_[at_ - 1], at_ - 1);
}

void TabController::forward()
{
    if (canGoForward())
        open(history_[at_ + 1], at_ + 1);
}

void TabController::up()
{
    const QString here = path(), parent = parentOf(here);
    if (!parent.isEmpty())
        navigate(parent, fileNameOf(here));
}

void TabController::refresh()
{
    if (opening_)
        return;
    if (failed_ && at_ >= 0)
        open(history_[at_], at_);
    else if (at_ >= 0)
        list(true);
}

void TabController::open(Place place, qsizetype historyIndex)
{
    nearestToken_.cancel();
    target_ = std::move(place);
    targetIndex_ = historyIndex;
    opening_ = true;
    relistTimer_.stop();
    loadingTimer_.start(kLoadingMs);
    setLoading(Loading::No);
    Q_EMIT started(target_.path);
    Q_EMIT historyChanged();
    list(false);
}

void TabController::cancel()
{
    if (!opening_)
        return;
    listToken_.cancel();
    dropWatcher(); // it may belong to the folder that is not opened after all
    listingNow_ = false;
    opening_ = false;
    stopLoading();
    Q_EMIT historyChanged();
    if (at_ >= 0) // the cancelled listing took the place of any relisting of the old folder
        relistTimer_.start(0);
}

void TabController::commit()
{
    if (targetIndex_ >= 0) {
        at_ = targetIndex_;
        history_[at_] = target_;
    } else {
        history_.resize(at_ + 1);
        history_.append(target_);
        if (history_.size() > kMaxHistory)
            history_.removeFirst();
        at_ = history_.size() - 1;
    }
    opening_ = false;
    buildToken_.cancel();
    sizesToken_.cancel();
    listing_ = nullptr;
    sizes_ = nullptr;
    Q_EMIT historyChanged();
}

void TabController::list(bool relist)
{
    const std::string path = toNative(relist ? history_[at_].path : target_.path);
    listingNow_ = true;
    changedAgain_ = false;
    clock_.start();
    // A watcher must exist before the folder is read, or a change in between is missed. A new
    // one each time: the old one may watch a folder that was deleted and made again since.
    const qtx::CancelToken watchToken = watchToken_.renew();
    if (watcher_) {
        watching_ = false;
        ctx_.jobs().run(qtx::Lane::Io, {}, [w = std::exchange(watcher_, nullptr)](const qtx::CancelToken &) mutable { w.reset(); });
    }
    ctx_.jobs().run(qtx::Lane::Io, listToken_.renew(),
                    [=, this, jobs = &ctx_.jobs(), lister = ctx_.lister(), live = live_, before = relist ? shown_.view : qtx::ViewPtr(),
                     oldSizes = relist && shown_.view && shown_.view->listing == listing_ ? sizes_ : nullptr](const qtx::CancelToken &token) {
        auto watcher = std::make_shared<qtx::DirWatcher>(path, [=, this] { jobs->post(watchToken, [this] { folderChanged(); }); });
        const bool works = bool(watcher->status());
        jobs->post(watchToken, [this, watcher = std::move(watcher), works] {
            watcher_ = watcher;
            watching_ = works;
        });
        qtx::ViewPtr from = before;
        lister(path, token, [&](qtx::ListEvent event) {
            // Reading again shows nothing until it is complete, or a big folder would shrink
            // and grow in front of the user.
            if (relist && !event.last)
                return;
            qtx::ViewSpec spec;
            quint64 number;
            {
                const std::lock_guard lock(live->mutex);
                spec = live->spec;
                number = live->number;
            }
            // Until the index answers again, folders that are still there keep their sizes.
            std::shared_ptr<std::vector<uint64_t>> sizes;
            if (oldSizes) {
                sizes = std::make_shared<std::vector<uint64_t>>(event.listing->entries.size(), qtx::kUnknownSize);
                const std::vector<uint32_t> rows = qtx::mapRows(*before->listing, *event.listing);
                for (size_t i = 0; i < rows.size(); ++i) {
                    if (rows[i] != UINT32_MAX)
                        (*sizes)[rows[i]] = (*oldSizes)[i];
                }
            }
            FolderSnapshot snapshot = makeSnapshot(event.listing, spec, sizes, from, !relist, token);
            if (!snapshot.view)
                return;
            from = snapshot.view;
            if (event.last)
                snapshot.mounts = mountsIn(*event.listing, token);
            jobs->post(token, [=, this, status = event.status, last = event.last] { deliver(snapshot, number, status, last); });
        });
    });
}

void TabController::deliver(FolderSnapshot snapshot, quint64 specNumber, const qtx::Status &status, bool last)
{
    const bool nothing = snapshot.view->listing->entries.empty();
    if (last && !status && nothing) {
        const QString where = path();
        if (opening_)
            commit();
        listingNow_ = false;
        stopLoading();
        failed_ = true;
        shown_ = {};
        listing_ = nullptr;
        buildToken_.cancel(); // or the old files come back
        sizesToken_.cancel();
        dropWatcher();
        Q_EMIT failed(where, status);
        return;
    }
    const bool first = opening_;
    if (first)
        commit();
    const bool newFolder = first || failed_;
    failed_ = false;
    stopLoading();
    listing_ = snapshot.view->listing;
    sizes_ = snapshot.sizes;
    mounts_ = snapshot.mounts;
    buildToken_.cancel();
    if (specNumber != live_->number || (snapshot.from && snapshot.from != shown_.view)) {
        // Sorted for a view that is no longer wanted, or related to one that is no longer shown.
        if (newFolder) {
            shown_ = snapshot;
            Q_EMIT published(shown_, true, history_[at_]);
        }
        rebuild();
    } else {
        shown_ = snapshot;
        Q_EMIT published(shown_, newFolder, history_[at_]);
    }
    if (last)
        listingDone(status);
}

void TabController::listingDone(const qtx::Status &status)
{
    listingNow_ = false;
    lastListMs_ = double(clock_.nsecsElapsed()) / 1e6;
    if (status) {
        ctx_.ensureIndexed(path());
        ctx_.index().observed(listing_);
        requestSizes();
    }
    Q_EMIT finished(status, lastListMs_);
    if (changedAgain_)
        folderChanged();
}

void TabController::folderChanged()
{
    if (opening_)
        return; // about to leave it
    if (listingNow_) {
        changedAgain_ = true;
        return;
    }
    // A folder that changes all the time must not keep a core busy.
    if (!relistTimer_.isActive())
        relistTimer_.start(qBound(0, int(lastListMs_ * 3), 700));
}

void TabController::requestSizes()
{
    if (!listing_ || !listing_->complete || opening_)
        return;
    if (!shown_.view || shown_.view->dirs == 0) // nothing to ask; rebuild() tries again
        return;
    sizesToken_ = ctx_.index().folderSizes(listing_, [this, listing = listing_](std::vector<uint64_t> sizes) {
        if (listing != listing_ || sizes.size() != listing->entries.size())
            return;
        sizes_ = std::make_shared<const std::vector<uint64_t>>(std::move(sizes));
        rebuild();
    });
}

void TabController::setSpec(const qtx::ViewSpec &spec)
{
    spec_ = spec;
    {
        const std::lock_guard lock(live_->mutex);
        live_->spec = spec;
        ++live_->number;
    }
    rebuild();
}

void TabController::rebuild()
{
    if (!listing_ || opening_)
        return;
    ctx_.jobs().run(qtx::Lane::Cpu, buildToken_.renew(),
                    [this, jobs = &ctx_.jobs(), listing = listing_, spec = spec_, sizes = sizes_, mounts = mounts_, from = shown_.view](const qtx::CancelToken &token) {
        const bool kept = from && from->listing == listing;
        FolderSnapshot snapshot = makeSnapshot(listing, spec, sizes, from, kept, token);
        if (!snapshot.view)
            return;
        snapshot.mounts = mounts;
        jobs->post(token, [this, snapshot] {
            shown_ = snapshot;
            Q_EMIT published(shown_, false, history_[at_]);
            if (!sizes_)
                requestSizes(); // folders may have been hidden or filtered out until now
        });
    });
}

void TabController::goToNearest()
{
    ctx_.jobs().run(qtx::Lane::Io, nearestToken_.renew(), [this, jobs = &ctx_.jobs(), from = path()](const qtx::CancelToken &token) {
        QString at = parentOf(from);
        while (!at.isEmpty() && !token.cancelled() && !QFileInfo(at).isDir())
            at = parentOf(at);
        if (!at.isEmpty())
            jobs->post(token, [this, at] { navigate(at); });
    });
}

void TabController::stopLoading()
{
    loadingTimer_.stop();
    setLoading(Loading::No);
}

void TabController::setLoading(Loading loading)
{
    if (loading == std::exchange(loading_, loading))
        return;
    Q_EMIT loadingChanged(loading);
}

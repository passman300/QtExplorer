#include "ops/opscontroller.h"

#include "core/os.h"
#include "ops/clipboard.h"
#include "ops/conflictdialog.h"
#include "view/format.h"
#include "ops/optext.h"
#include "ops/progressstrip.h"
#include "theme/theme.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QListWidget>
#include <QMimeData>
#include <QPointer>
#include <QRandomGenerator>
#include <QThreadPool>

#include <unordered_set>

using namespace Qt::StringLiterals;
using qtx::OpKind;
using qtx::Why;

struct OpsController::Job {
    qtx::OpRequest request;
    QStringList paths;    // the sources, where others have to know them
    QString dest;         // the folder's name, for the progress line
    bool clearClipboard = false;
    QByteArray cutMark;   // which cut: one of this window,
    quint64 cutTurn = 0;  // or else what was on the clipboard at this turn
    bool undoing = false; // or redoing
    bool redoing = false;
    bool cancelled = false;
    QPointer<JobRow> row;
    qtx::CancelToken token;
};

namespace {

constexpr qsizetype kFew = 1000; // so many paths cost the UI thread about a millisecond

std::vector<std::string> toEngineList(const QStringList &paths)
{
    std::vector<std::string> out;
    out.reserve(size_t(paths.size()));
    for (const QString &p : paths)
        out.push_back(qtx::normalizePath(toNative(p)));
    return out;
}

// Freeing 100,000 names takes longer than a frame, too.
template <typename T>
void discard(T &&big)
{
    QThreadPool::globalInstance()->start([gone = std::make_shared<std::decay_t<T>>(std::move(big))] {});
}

} // namespace

// What a result means for the views.
struct OpsController::Summary {
    QStringList paths, folders, newNames;
    QString firstNew;
    std::vector<std::string> noBin;
};

OpsController::Summary OpsController::summarise(const qtx::OpResult &r, bool undoing)
{
    Summary out;
    std::unordered_set<std::string> folders;
    std::string newIn;
    const auto touched = [&](const std::string &path) {
        out.paths.push_back(toQString(path));
        if (const auto [at, fresh] = folders.insert(qtx::parentPath(path)); fresh)
            out.folders.push_back(toQString(*at));
    };
    for (const qtx::OpItem &i : r.items) {
        if (i.why == Why::NoTrash && r.kind == OpKind::Recycle && !undoing)
            out.noBin.push_back(i.from);
        if (i.why != Why::None && i.why != Why::Cancelled)
            continue;
        const bool removed = r.kind != OpKind::Copy || undoing;
        if (removed && !i.from.empty())
            touched(i.from);
        if (r.kind == OpKind::Recycle && !undoing)
            continue; // `to` is inside the trash
        if (!i.to.empty()) {
            touched(i.to);
            if (i.why != Why::None)
                continue;
            if (out.firstNew.isEmpty()) {
                out.firstNew = out.paths.back();
                newIn = qtx::parentPath(i.to);
            }
            if (qtx::parentPath(i.to) == newIn)
                out.newNames.push_back(fileNameOf(out.paths.back()));
        }
    }
    return out;
}

// Runs `work` and then `then` on the UI thread: at once for a few items, and otherwise by
// way of a worker, because a folder can have 100,000 files and a frame has 16 ms.
template <typename T>
void OpsController::prepare(qsizetype items, std::function<T()> work, std::function<void(T &)> then)
{
    if (items <= kFew) {
        T out = work();
        return then(out);
    }
    QThreadPool::globalInstance()->start([self = QPointer(this), work = std::move(work), then = std::move(then)] {
        auto out = std::make_shared<T>(work());
        QMetaObject::invokeMethod(qApp, [self, out = std::move(out), then] {
            if (self)
                then(*out);
            discard(std::move(*out));
        }, Qt::QueuedConnection);
    });
}

OpsController::OpsController(QWidget *window) : QObject(window), window_(window), strip_(new ProgressStrip(window))
{
    ops_ = std::make_unique<qtx::FileOps>(
        [](qtx::Task t) { QMetaObject::invokeMethod(qApp, std::move(t), Qt::QueuedConnection); });
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, &OpsController::clipboardChanged);
    canPaste_ = clipboard::hasFiles(QGuiApplication::clipboard()->mimeData());
}

OpsController::~OpsController() = default;

QWidget *OpsController::progressStrip() { return strip_; }
bool OpsController::canUndo() const { return ops_->canUndo(); }
bool OpsController::canRedo() const { return ops_->canRedo(); }

void *OpsController::ownerHandle() const
{
#ifdef Q_OS_WIN
    return window_ ? reinterpret_cast<void *>(window_->window()->winId()) : nullptr;
#else
    return nullptr;
#endif
}

// ---- clipboard and drag and drop

void OpsController::put(const QStringList &paths, bool cut)
{
    if (paths.isEmpty())
        return;
    const QByteArray mark = QByteArray::number(QRandomGenerator::global()->generate64(), 16);
    discard(std::exchange(cut_, {}));
    own_ = {paths, cut, mark};
    pending_ = true;
    canPaste_ = true;
    struct Made {
        std::unique_ptr<QMimeData> mime;
        clipboard::Bulk bulk;
        QSet<QString> cut;
    };
    prepare<Made>(
        paths.size(),
        [paths, cut, mark] {
            Made out;
            out.mime.reset(clipboard::make(paths, cut ? clipboard::Intent::Cut : clipboard::Intent::Copy, mark));
            out.bulk = clipboard::bulkOf(out.mime.get());
            out.mime->moveToThread(qApp->thread());
            if (cut)
                out.cut = QSet<QString>(paths.begin(), paths.end());
            return out;
        },
        [this, mark](Made &made) {
            if (own_.mark != mark)
                return; // copied something else since, or pasted it already
            cut_ = std::move(made.cut);
            putting_ = true;
            lastMark_ = mark;
            QGuiApplication::clipboard()->setMimeData(made.mime.release());
            putting_ = false;
            pending_ = false;
            discard(std::exchange(bulk_, std::move(made.bulk)));
            Q_EMIT stateChanged();
        });
    if (pending_)
        Q_EMIT stateChanged();
}

void OpsController::clipboardChanged()
{
    ++clipboardTurn_;
    if (!putting_) { // did another window or program copy something?
        const QMimeData *now = QGuiApplication::clipboard()->mimeData();
        const QByteArray mark = clipboard::markOf(now);
        if (pending_ && !mark.isEmpty() && mark == lastMark_)
            return; // news of what we put there before; the next is on its way
        canPaste_ = clipboard::hasFiles(now);
        if (!own_.mark.isEmpty() && mark != own_.mark) {
            pending_ = false;
            forgetOwn();
        }
    }
    Q_EMIT stateChanged();
}

void OpsController::forgetOwn()
{
    discard(std::exchange(own_, {}));
    discard(std::exchange(bulk_, {}));
    discard(std::exchange(cut_, {}));
}

// A second paste of the same cut would find nothing. Whatever else was put on the clipboard
// since, perhaps while a question was open, is none of our business.
void OpsController::clearCut(const Job &job)
{
    if (job.cutMark.isEmpty() ? job.cutTurn != clipboardTurn_ : job.cutMark != own_.mark)
        return;
    pending_ = false;
    canPaste_ = false;
    own_.mark.clear();
    QGuiApplication::clipboard()->clear();
    forgetOwn();
}

void OpsController::copy(const QStringList &paths) { put(paths, false); }
void OpsController::cut(const QStringList &paths) { put(paths, true); }

void OpsController::paste(const QString &destDir)
{
    const clipboard::Files files = own_.mark.isEmpty() ? clipboard::read(QGuiApplication::clipboard()->mimeData()) : own_;
    if (!files.paths.isEmpty())
        transfer(files.cut ? OpKind::Move : OpKind::Copy, files, destDir, files.cut);
    else
        Q_EMIT message(tr("There are no files to paste"), false); // links to web pages, say
}

QMimeData *OpsController::mimeFor(const QStringList &paths) const
{
    return clipboard::make(paths, clipboard::Intent::Drag);
}

void OpsController::drop(const QMimeData *mime, Qt::DropAction action, const QString &destDir)
{
    const clipboard::Files files = clipboard::read(mime);
    if (!files.paths.isEmpty() && (action == Qt::CopyAction || action == Qt::MoveAction))
        transfer(action == Qt::MoveAction ? OpKind::Move : OpKind::Copy, files, destDir, false);
}

// ---- operations

void OpsController::transfer(OpKind kind, clipboard::Files files, const QString &destDir, bool fromClipboard)
{
    auto job = std::make_shared<Job>();
    job->request.kind = kind;
    job->request.destDir = qtx::normalizePath(toNative(destDir));
    job->dest = fileNameOf(destDir);
    job->clearClipboard = fromClipboard;
    job->cutMark = own_.mark == files.mark ? files.mark : QByteArray();
    job->cutTurn = clipboardTurn_;
    ++running_;
    struct Made {
        qtx::OpRequest request, copy;
        QStringList paths;
    };
    prepare<Made>(
        files.paths.size(),
        [request = job->request, paths = files.paths] {
            Made out{request, {}, {}};
            for (std::string &path : toEngineList(paths)) {
                if (qtx::parentPath(path) == request.destDir) {
                    if (request.kind == OpKind::Move)
                        continue; // it is there already
                    out.request.choices.push_back({path, qtx::Policy::KeepBoth}); // a duplicate
                }
                if (request.kind == OpKind::Move)
                    out.paths.push_back(toQString(path));
                out.request.sources.push_back(std::move(path));
            }
            out.copy = out.request;
            return out;
        },
        [this, job, fromClipboard](Made &made) {
            --running_;
            job->request = std::move(made.request);
            job->paths = std::move(made.paths);
            if (!job->request.sources.empty())
                return check(job, std::move(made.copy));
            Q_EMIT stateChanged();
            if (fromClipboard)
                Q_EMIT message(tr("These items are already in this folder"), false);
        });
}

void OpsController::startPaths(OpKind kind, const QStringList &paths)
{
    auto job = std::make_shared<Job>();
    job->request.kind = kind;
    job->paths = paths;
    ++running_;
    prepare<std::vector<std::string>>(
        paths.size(), [paths] { return toEngineList(paths); },
        [this, job](std::vector<std::string> &sources) {
            --running_;
            job->request.sources = std::move(sources);
            start(job);
        });
    if (running_ && !job->row)
        Q_EMIT stateChanged();
}

void OpsController::check(const std::shared_ptr<Job> &job, qtx::OpRequest request)
{
    ++running_;
    job->row = strip_->addJob(optext::running(job->request.kind, {}, job->dest, false));
    connect(job->row, &JobRow::cancel, this, [job] {
        job->cancelled = true;
        job->token.cancel();
    });
    Q_EMIT stateChanged();
    job->token = ops_->check(std::move(request), [this, job](qtx::CheckResult result) {
        if (job->cancelled)
            return end(job);
        if (result.collisions.empty())
            return start(job);
        end(job); // no progress to show while the question is open
        job->row = nullptr;
        auto *dialog = new ConflictDialog(window_, std::move(result.collisions), toQString(job->request.destDir));
        connect(dialog, &QDialog::accepted, this, [this, job, dialog] {
            for (qtx::Choice &c : dialog->list()->choices())
                job->request.choices.push_back(std::move(c));
            start(job);
        });
        dialog->open();
    });
}

void OpsController::start(const std::shared_ptr<Job> &job)
{
    if (!job->row) {
        ++running_;
        job->row = strip_->addJob(optext::running(job->request.kind, {}, job->dest, false));
        connect(job->row, &JobRow::cancel, this, [job] { job->token.cancel(); });
        Q_EMIT stateChanged();
    }
    if (job->clearClipboard)
        clearCut(*job);
    job->request.ownerWindow = ownerHandle();
    if (job->request.kind != OpKind::Copy && job->request.kind != OpKind::NewFolder) {
        if (job->paths.isEmpty()) {
            for (const std::string &path : job->request.sources)
                job->paths.append(toQString(path));
        }
        Q_EMIT aboutToChange(job->paths);
    }
    qtx::OpRequest request = std::move(job->request);
    job->request = {}; // all that a retry needs beside the failures
    job->request.kind = request.kind;
    job->request.destDir = request.destDir;
    job->request.newName = request.newName;
    if (request.kind == OpKind::Rename || request.kind == OpKind::NewFolder)
        job->request.sources = request.sources;
    job->token = ops_->start(
        std::move(request),
        [job](const qtx::OpProgress &p) {
            if (job->row)
                job->row->setProgress(optext::running(job->request.kind, p, job->dest, false), p);
        },
        [this, job](qtx::OpResult r) { done(job, std::move(r)); });
}

void OpsController::end(const std::shared_ptr<Job> &job)
{
    --running_;
    if (job->row && !job->row->failed())
        strip_->removeJob(job->row);
    Q_EMIT stateChanged();
}

void OpsController::done(const std::shared_ptr<Job> &job, qtx::OpResult result)
{
    const auto r = std::make_shared<qtx::OpResult>(std::move(result));
    prepare<Summary>(
        qsizetype(r->items.size()), [r, undoing = job->undoing] { return summarise(*r, undoing); },
        [this, job, r](Summary &s) {
            report(job, *r, s);
            if (r->items.size() > size_t(kFew)) {
                discard(std::move(*r));
                discard(std::exchange(job->paths, {}));
            }
        });
}

void OpsController::report(const std::shared_ptr<Job> &job, qtx::OpResult &r, const Summary &s)
{
    const std::vector<std::string> &noBin = s.noBin;
    if (!noBin.empty()) { // a question, not a failure
        std::erase_if(r.problems, [&](const qtx::OpItem &i) { return i.why == Why::NoTrash; });
        r.problemCount -= std::min<uint64_t>(r.problemCount, noBin.size());
    }
    if (r.problemCount && r.kind == OpKind::Rename && !job->undoing) {
        const qtx::OpItem &p = r.problems.front();
        end(job);
        Q_EMIT renameFailed(toQString(p.from),
                            p.why == Why::Exists ? tr("A file with this name already exists.")
                                                 : optext::reason(p) + u'.');
        return;
    }
    if (r.problemCount)
        fail(job, r);
    end(job);
    if (!s.paths.isEmpty())
        Q_EMIT finished(s.paths, s.firstNew, s.folders, s.newNames);
    if (!r.problemCount && (r.done || r.aborted || noBin.empty()) && !job->undoing)
        Q_EMIT message(optext::finished(r), r.undoId != 0);
    if (job->undoing && !r.problemCount) {
        Q_EMIT message(r.aborted ? (job->redoing ? tr("Redo cancelled.") : tr("Undo cancelled."))
                                 : optext::undone(r, job->redoing), false);
    }
    if (!noBin.empty())
        askPermanent(noBin, true);
}

void OpsController::fail(const std::shared_ptr<Job> &job, const qtx::OpResult &r)
{
    JobRow *row = job->row;
    if (!row)
        return;
    const QString title = optext::failed(r);
    const QString first = r.problems.empty() ? QString() : optext::reason(r.problems.front());
    row->setFailed(title, r.problemCount > 1 && r.problems.size() > 1 ? first + u" and others. See Details."_s : first,
                   !job->undoing && r.problems.size() == r.problemCount);
    strip_->showJob(row);
    connect(row, &JobRow::dismiss, this, [this, row] { strip_->removeJob(row); });
    connect(row, &JobRow::details, this, [this, title, problems = r.problems, count = r.problemCount] {
        auto *dialog = new OpDialog(window_, title, {});
        auto *list = new QListWidget(dialog);
        list->setFrameShape(QFrame::NoFrame);
        list->setFixedSize(488, 260);
        list->setWordWrap(true);
        for (const qtx::OpItem &p : problems) {
            const QString path = toQString(p.from.empty() ? p.to : p.from);
            auto *item = new QListWidgetItem(fileNameOf(path) + u'\n' + optext::reason(p), list);
            item->setToolTip(path.toHtmlEscaped());
        }
        if (count > problems.size())
            new QListWidgetItem(tr("And %1 more").arg(formatCount(count - problems.size())), list);
        dialog->addContent(list);
        dialog->setButtons(u"Close"_s, "primary", {});
        dialog->open();
    });
    connect(row, &JobRow::retry, this, [this, row, old = job->request, dest = job->dest, problems = r.problems] {
        auto again = std::make_shared<Job>();
        again->request = old;
        again->dest = dest;
        again->request.choices.clear();
        if (old.kind != OpKind::Rename && old.kind != OpKind::NewFolder) {
            again->request.sources.clear();
            again->request.targets.clear();
            for (const qtx::OpItem &p : problems) {
                again->request.sources.push_back(p.from);
                if (old.kind == OpKind::Copy || old.kind == OpKind::Move)
                    again->request.targets.push_back(p.to);
            }
        }
        strip_->removeJob(row);
        if (old.kind == OpKind::Copy || old.kind == OpKind::Move)
            check(again, again->request);
        else
            start(again);
    });
}

void OpsController::recycle(const QStringList &paths)
{
    if (paths.isEmpty())
        return;
    startPaths(OpKind::Recycle, paths);
}

void OpsController::deleteForever(const QStringList &paths)
{
    if (!paths.isEmpty())
        askPermanent(toEngineList(paths), false);
}

void OpsController::askPermanent(const std::vector<std::string> &paths, bool noBin)
{
    const QString what = paths.size() == 1 ? fileNameOf(toQString(paths.front())) : optext::items(paths.size());
    auto *dialog = new OpDialog(window_, tr("Permanently delete %1?").arg(what),
                                noBin ? tr("This location has no Recycle Bin. This can't be undone.")
                                      : tr("This can't be undone."));
    dialog->setButtons(tr("Delete permanently"), "danger", tr("Cancel"));
    connect(dialog, &QDialog::accepted, this, [this, paths] {
        auto job = std::make_shared<Job>();
        job->request.kind = OpKind::DeleteForever;
        job->request.sources = paths;
        start(job);
    });
    dialog->open();
}

void OpsController::newFolder(const QString &dir)
{
    auto job = std::make_shared<Job>();
    job->request.kind = OpKind::NewFolder;
    job->request.destDir = toNative(dir);
    job->request.newName = "New folder";
    start(job);
}

QString OpsController::nameError(const QString &name)
{
    if (name.trimmed().isEmpty())
        return tr("Enter a name.");
#ifdef Q_OS_WIN
    for (const QChar c : name) {
        if (c < u' ' || u"\\/:*?\"<>|"_s.contains(c))
            return tr("Names can't contain \\ / : * ? \" < > |");
    }
#else
    if (name.contains(u'/'))
        return tr("Names can't contain /");
#endif
    switch (qtx::checkName(toNative(name))) {
    case Why::None: return {};
    case Why::NameTooLong: return tr("This name is too long.");
    default: return tr("The system reserves this name.");
    }
}

void OpsController::rename(const QString &path, const QString &newName)
{
    if (const QString error = nameError(newName); !error.isEmpty()) {
        Q_EMIT renameFailed(path, error);
        return;
    }
    const auto extension = [](const QString &name) {
        const qsizetype dot = name.lastIndexOf(u'.');
        return dot > 0 ? name.mid(dot + 1) : QString();
    };
    const QString oldExt = extension(fileNameOf(path)), newExt = extension(newName);
    if (oldExt.isEmpty() || oldExt.compare(newExt, Qt::CaseInsensitive) == 0)
        return startRename(path, newName);
    // Only a file has an extension to lose, and only the disk knows which one it is.
    qtx::OpRequest request;
    request.kind = OpKind::Rename;
    request.sources = {toNative(path)};
    ops_->check(request, [=, this](const qtx::CheckResult &result) {
        if (result.sourceIsDir)
            return startRename(path, newName);
        auto *dialog = new OpDialog(window_,
                                    newExt.isEmpty() ? tr("Remove the extension .%1?").arg(oldExt)
                                                     : tr("Change the extension from .%1 to .%2?").arg(oldExt, newExt),
                                    tr("The file may not open."));
        dialog->setButtons(newExt.isEmpty() ? tr("Remove") : tr("Change"), "", tr("Keep .%1").arg(oldExt));
        connect(dialog, &QDialog::finished, this, [=, this](int code) {
            const QString stem = newExt.isEmpty() ? newName : newName.left(newName.size() - newExt.size() - 1);
            startRename(path, code == QDialog::Accepted ? newName : stem + u'.' + oldExt);
        });
        dialog->open();
    });
}

void OpsController::startRename(const QString &path, const QString &newName)
{
    if (newName == fileNameOf(path))
        return;
    auto job = std::make_shared<Job>();
    job->request.kind = OpKind::Rename;
    job->request.sources = {toNative(path)};
    job->request.newName = toNative(newName);
    start(job);
}

void OpsController::undo() { history(false); }
void OpsController::redo() { history(true); }

void OpsController::history(bool redo)
{
    if (redo ? !canRedo() : !canUndo())
        return;
    const OpKind kind = redo ? ops_->redoKind() : ops_->undoKind();
    auto job = std::make_shared<Job>();
    job->request.kind = kind;
    job->undoing = true;
    job->redoing = redo;
    ++running_;
    job->row = strip_->addJob(optext::running(kind, {}, {}, !redo));
    connect(job->row, &JobRow::cancel, this, [job] { job->token.cancel(); });
    const auto progress = [job, kind, redo](const qtx::OpProgress &p) {
        if (job->row)
            job->row->setProgress(optext::running(kind, p, {}, !redo), p);
    };
    const auto result = [this, job](qtx::OpResult r) { done(job, std::move(r)); };
    Q_EMIT aboutToChange({});
    job->token = redo ? ops_->redo(ownerHandle(), progress, result) : ops_->undo(ownerHandle(), progress, result);
    Q_EMIT stateChanged();
}

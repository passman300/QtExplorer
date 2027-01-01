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

using namespace Qt::StringLiterals;
using qtx::OpKind;
using qtx::Why;

struct OpsController::Job {
    qtx::OpRequest request;
    QString dest;         // the folder's name, for the progress line
    bool clearClipboard = false;
    bool undoing = false;
    bool cancelled = false;
    QPointer<JobRow> row;
    qtx::CancelToken token;
};

namespace {

std::vector<std::string> toEngineList(const QStringList &paths)
{
    std::vector<std::string> out;
    out.reserve(size_t(paths.size()));
    for (const QString &p : paths)
        out.push_back(qtx::normalizePath(toNative(p)));
    return out;
}

} // namespace

OpsController::OpsController(QWidget *window) : QObject(window), window_(window), strip_(new ProgressStrip(window))
{
    ops_ = std::make_unique<qtx::FileOps>(
        [](qtx::Task t) { QMetaObject::invokeMethod(qApp, std::move(t), Qt::QueuedConnection); });
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, [this] {
        const QClipboard *board = QGuiApplication::clipboard();
        if (!cut_.isEmpty() && !putting_) { // did another window or program copy something?
            const clipboard::Files now = clipboard::read(board->mimeData());
            if (!now.cut || QSet<QString>(now.paths.begin(), now.paths.end()) != cut_)
                cut_.clear();
        }
        Q_EMIT stateChanged();
    });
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
    cut_ = cut ? QSet<QString>(paths.begin(), paths.end()) : QSet<QString>();
    putting_ = true;
    QGuiApplication::clipboard()->setMimeData(
        clipboard::make(paths, cut ? clipboard::Intent::Cut : clipboard::Intent::Copy));
    putting_ = false;
    Q_EMIT stateChanged();
}

void OpsController::copy(const QStringList &paths) { put(paths, false); }
void OpsController::cut(const QStringList &paths) { put(paths, true); }

bool OpsController::canPaste() const
{
    return !clipboard::read(QGuiApplication::clipboard()->mimeData()).paths.isEmpty();
}

void OpsController::paste(const QString &destDir)
{
    const clipboard::Files files = clipboard::read(QGuiApplication::clipboard()->mimeData());
    if (!files.paths.isEmpty())
        transfer(files.cut ? OpKind::Move : OpKind::Copy, files.paths, destDir, files.cut);
}

QMimeData *OpsController::mimeFor(const QStringList &paths) const
{
    return clipboard::make(paths, clipboard::Intent::Drag);
}

void OpsController::drop(const QMimeData *mime, Qt::DropAction action, const QString &destDir)
{
    const clipboard::Files files = clipboard::read(mime);
    if (!files.paths.isEmpty() && (action == Qt::CopyAction || action == Qt::MoveAction))
        transfer(action == Qt::MoveAction ? OpKind::Move : OpKind::Copy, files.paths, destDir, false);
}

// ---- operations

void OpsController::transfer(OpKind kind, const QStringList &sources, const QString &destDir, bool fromClipboard)
{
    auto job = std::make_shared<Job>();
    job->request.kind = kind;
    job->request.destDir = qtx::normalizePath(toNative(destDir));
    job->dest = fileNameOf(destDir);
    job->clearClipboard = fromClipboard;
    for (std::string &path : toEngineList(sources)) {
        if (qtx::parentPath(path) == job->request.destDir) {
            if (kind == OpKind::Move)
                continue; // it is there already
            job->request.choices.push_back({path, qtx::Policy::KeepBoth}); // a duplicate
        }
        job->request.sources.push_back(std::move(path));
    }
    if (job->request.sources.empty()) {
        if (fromClipboard)
            Q_EMIT message(tr("These items are already in this folder"), false);
        return;
    }
    check(job);
}

void OpsController::check(const std::shared_ptr<Job> &job)
{
    ++running_;
    job->row = strip_->addJob(optext::running(job->request.kind, {}, job->dest, false));
    connect(job->row, &JobRow::cancel, this, [job] {
        job->cancelled = true;
        job->token.cancel();
    });
    Q_EMIT stateChanged();
    job->token = ops_->check(job->request, [this, job](qtx::CheckResult result) {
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
    if (job->clearClipboard) {
        cut_.clear();
        QGuiApplication::clipboard()->clear(); // a second paste of the same cut would find nothing
    }
    job->request.ownerWindow = ownerHandle();
    if (job->request.kind != OpKind::Copy && job->request.kind != OpKind::NewFolder) {
        QStringList paths;
        for (const std::string &path : job->request.sources)
            paths.append(toQString(path));
        Q_EMIT aboutToChange(paths);
    }
    job->token = ops_->start(
        job->request,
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

void OpsController::done(const std::shared_ptr<Job> &job, qtx::OpResult r)
{
    // What was deleted for lack of a Recycle Bin is a question, not a failure.
    std::vector<std::string> noBin;
    if (r.kind == OpKind::Recycle && !job->undoing) {
        std::erase_if(r.problems, [&](const qtx::OpItem &i) { return i.why == Why::NoTrash; });
        for (const qtx::OpItem &i : r.items) {
            if (i.why == Why::NoTrash)
                noBin.push_back(i.from);
        }
        r.problemCount -= std::min<uint64_t>(r.problemCount, noBin.size());
    }

    QStringList paths;
    QString firstNew;
    for (const qtx::OpItem &i : r.items) {
        if (i.why != Why::None && i.why != Why::Cancelled)
            continue;
        const bool removed = r.kind != OpKind::Copy || job->undoing;
        if (removed && !i.from.empty())
            paths.push_back(toQString(i.from));
        if (r.kind == OpKind::Recycle && !job->undoing)
            continue; // `to` is inside the trash
        if (!i.to.empty()) {
            paths.push_back(toQString(i.to));
            if (firstNew.isEmpty() && i.why == Why::None)
                firstNew = paths.back();
        }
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
    if (!paths.isEmpty())
        Q_EMIT finished(paths, firstNew);
    if (!r.problemCount && (r.done || r.aborted || noBin.empty()) && !job->undoing)
        Q_EMIT message(optext::finished(r), r.undoId != 0);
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
            check(again);
        else
            start(again);
    });
}

void OpsController::recycle(const QStringList &paths)
{
    if (paths.isEmpty())
        return;
    auto job = std::make_shared<Job>();
    job->request.kind = OpKind::Recycle;
    job->request.sources = toEngineList(paths);
    start(job);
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
    ++running_;
    job->row = strip_->addJob(optext::running(kind, {}, {}, !redo));
    connect(job->row, &JobRow::cancel, this, [job] { job->token.cancel(); });
    const auto progress = [job, kind, redo](const qtx::OpProgress &p) {
        if (job->row)
            job->row->setProgress(optext::running(kind, p, {}, !redo), p);
    };
    const auto result = [this, job, kind, redo](qtx::OpResult r) {
        const bool clean = !r.problemCount;
        const QString text = r.aborted ? (redo ? tr("Redo cancelled.") : tr("Undo cancelled.")) : optext::undone(kind, redo);
        done(job, std::move(r));
        if (clean)
            Q_EMIT message(text, false);
    };
    Q_EMIT aboutToChange({});
    job->token = redo ? ops_->redo(ownerHandle(), progress, result) : ops_->undo(ownerHandle(), progress, result);
    Q_EMIT stateChanged();
}

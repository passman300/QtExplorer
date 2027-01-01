#include "integration/workspace.h"

#include "ipc/mftclient.h"

#include "core/os.h"
#include "images/imagestore.h"
#include "ops/opscontroller.h"
#include "ops/opwidgets.h"
#include "overlay/overlay.h"
#include "preview/previewpane.h"
#include "shell/folderpage.h"
#include "shell/mainwindow.h"
#include "shell/sidebar.h"
#include "treemap/treemapview.h"
#include "view/format.h"

#include <QPointer>
#include <QApplication>
#include <QClipboard>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>

#include <cmath>

using namespace Qt::StringLiterals;
using qtx::VolumeState;

namespace {

constexpr int kMapDelayMs = 300; // the index takes a moment to learn what an operation did
constexpr int kReleaseDelayMs = 200;
constexpr int kMaxRead = 16;     // folders read again after one operation

// Null for a file that cannot have a picture of its own.
std::optional<ImageKey> imageKey(const ThumbnailRequest &r, qreal dpr)
{
    const QStringView ext = extensionOf(QStringView(r.path).mid(r.path.lastIndexOf(QLatin1Char(qtx::kSeparator)) + 1));
    const bool thumbnail = ImageStore::hasThumbnail(ext);
#ifdef Q_OS_WIN
    const bool icon = !thumbnail && (typeToken(ext) == Tok::Program || ext.compare(u"lnk", Qt::CaseInsensitive) == 0
                                     || ext.compare(u"ico", Qt::CaseInsensitive) == 0);
#else
    const bool icon = false;
#endif
    if (!thumbnail && !icon)
        return {};
    return ImageKey{r.path, r.mtimeMs, int(std::ceil(r.px * dpr)), thumbnail};
}

// While the sidebar has the focus, these keys would change files that the user is not
// looking at. It has no such commands itself.
class FileKeyGuard : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject *, QEvent *e) override
    {
        if (e->type() != QEvent::ShortcutOverride)
            return false;
        auto *key = static_cast<QKeyEvent *>(e);
        const bool ctrlKey = key->modifiers() == Qt::ControlModifier && (key->key() == Qt::Key_X || key->key() == Qt::Key_C);
        if (!ctrlKey && key->key() != Qt::Key_Delete && key->key() != Qt::Key_F2)
            return false;
        e->accept();
        return true;
    }
};

QString driveName(const std::string &root)
{
    QString name = toQString(root);
    if (name.endsWith(u'\\'))
        name.chop(1);
    return name;
}

} // namespace

void Workspace::attach(MainWindow &window) { new Workspace(window); }

Workspace *Workspace::of(const MainWindow &window) { return window.findChild<Workspace *>(QString(), Qt::FindDirectChildrenOnly); }

Workspace::Workspace(MainWindow &window)
    : QObject(&window), window_(window), ops_(new OpsController(&window)), images_(new ImageStore(window.context().jobs(), this)),
      preview_(new PreviewPane(window.context().jobs(), &window)), map_(new TreemapView(window.context().index(), &window)),
      overlay_(new Overlay(window))
{
    window.setPreviewWidget(preview_);
    window.setMapWidget(map_);
    window.addBottomStrip(ops_->progressStrip());
    window.setCloseGuard([this] { return mayClose(); });
    window.sidebar().installEventFilter(new FileKeyGuard(this));
    connectFiles();
    connectOps();
    connectPreview();
    connectMap();
    connectIndex();
    registerCommands();
}

// ---- files: drag and drop, thumbnails, rename ----

void Workspace::connectFiles()
{
    FileHooks hooks;
    hooks.mimeFor = [this](const QStringList &paths) { return ops_->mimeFor(paths); };
    hooks.isCut = [this](const QString &path) { return ops_->isCut(path); };
    hooks.nameError = &OpsController::nameError;
    hooks.thumbnail = [this](const ThumbnailRequest &r) -> const QPixmap * {
        const auto key = imageKey(r, window_.devicePixelRatioF());
        return key ? images_->find(*key) : nullptr;
    };
    hooks.wantThumbnails = [this](const QVector<ThumbnailRequest> &requests) {
        QVector<ImageKey> keys;
        for (const ThumbnailRequest &r : requests) {
            if (const auto key = imageKey(r, window_.devicePixelRatioF()))
                keys.append(*key);
        }
        images_->want(keys);
    };
    window_.setFileHooks(hooks);
    connect(images_, &ImageStore::ready, &window_, &MainWindow::thumbnailsChanged);
    connect(&window_, &MainWindow::dropRequested, ops_, &OpsController::drop);
    connect(&window_, &MainWindow::renameRequested, ops_, &OpsController::rename);
    window_.setDropsEnabled(true);
}

// ---- operations ----

void Workspace::connectOps()
{
    connect(ops_, &OpsController::message, this, [this](const QString &text, bool undoable) {
        window_.showMessage(text, undoable ? u"Undo"_s : QString(), [this] { window_.commands().run(cmd::Undo); });
    });
    connect(ops_, &OpsController::renameFailed, &window_, &MainWindow::renameFailed);
    connect(ops_, &OpsController::finished, this, &Workspace::settled);
    connect(ops_, &OpsController::aboutToChange, this, [this](const QStringList &paths) {
        // Windows does not move or delete a file that the preview has open.
        holdAll_ = holdAll_ || paths.isEmpty();
        held_.unite(QSet<QString>(paths.begin(), paths.end()));
        for (const FileItem &item : targets(1)) {
            if (holdAll_ || held_.contains(item.path))
                preview_->clear();
        }
    });
    const auto changed = [this] {
        if (!ops_->busy()) {
            releaseTimer_.start();
            if (closeQuestion_)
                closeQuestion_->reject(); // there is nothing left to stop
        }
        window_.commands().refresh();
        window_.thumbnailsChanged(); // repaints what has been cut
    };
    connect(ops_, &OpsController::stateChanged, this, changed);
    // Reading the clipboard can take long, so neither a menu nor an operation does it.
    const auto copied = [this] {
        canPaste_ = ops_->canPaste();
        window_.commands().refresh();
    };
    connect(QApplication::clipboard(), &QClipboard::dataChanged, this, copied);
    QMetaObject::invokeMethod(this, copied, Qt::QueuedConnection);
    // The list shows the old names until the folder has been read again.
    releaseTimer_.setSingleShot(true);
    releaseTimer_.setInterval(kReleaseDelayMs);
    connect(&releaseTimer_, &QTimer::timeout, this, [this] {
        if (ops_->busy())
            return;
        held_.clear();
        holdAll_ = false;
        updatePreview();
    });
    QMetaObject::invokeMethod(this, changed, Qt::QueuedConnection);
}

void Workspace::settled(const QStringList &paths, const QString &firstNew)
{
    const QString here = window_.page().controller().path();
    QSet<QString> parents;
    for (const QString &path : paths)
        parents.insert(parentOf(path));
    if (parents.remove(here)) {
        if (!firstNew.isEmpty() && parentOf(firstNew) == here) {
            if (newFolderIn_ == here) {
                window_.reveal(firstNew, !window_.isMapShown());
            } else {
                QStringList names{fileNameOf(firstNew)};
                for (const QString &path : paths) {
                    if (path != firstNew && parentOf(path) == here)
                        names.append(fileNameOf(path));
                }
                window_.page().reveal(names);
            }
        }
        window_.page().controller().refresh(); // sooner than the watcher
    }
    newFolderIn_.clear();

    // Opened folders keep the index right. Folders that nobody opened are read for it.
    auto &ctx = window_.context();
    int left = kMaxRead;
    for (const QString &parent : std::as_const(parents)) {
        if (parent.isEmpty() || !ctx.volumeState(parent) || left-- == 0)
            continue;
        ctx.jobs().run(qtx::Lane::Io, {}, [path = toNative(parent), ctx = &ctx](const qtx::CancelToken &token) {
            qtx::listDirectory(path, token, [&](qtx::ListEvent e) {
                if (e.last && e.listing->complete)
                    ctx->jobs().post(token, [ctx, listing = e.listing] { ctx->index().observed(listing); });
            });
        });
    }
    mapTimer_.start();
}

bool Workspace::mayClose()
{
    if (closing_ || !ops_->busy())
        return true;
    if (closeQuestion_ && closeQuestion_->isVisible())
        return false; // asked already
    auto *dialog = new OpDialog(&window_, u"Stop working on files?"_s, u"Files are still being copied, moved or deleted. Closing this window cancels that."_s);
    closeQuestion_ = dialog;
    dialog->setButtons(u"Close window"_s, "danger", u"Keep working"_s);
    connect(dialog, &QDialog::accepted, this, [this] {
        closing_ = true;
        window_.close();
    }, Qt::QueuedConnection);
    dialog->open();
    return false;
}

// ---- preview ----

QVector<FileItem> Workspace::targets(int most) const
{
    if (!window_.isMapShown())
        return window_.selectedItems(most);
    if (const auto item = map_->selectedItem())
        return {FileItem{item->path, item->attrs, item->size, item->mtimeMs}};
    return {};
}

QStringList Workspace::targetPaths() const
{
    if (!window_.isMapShown())
        return window_.selectedPaths();
    const auto item = map_->selectedItem();
    return item ? QStringList(item->path) : QStringList();
}

bool Workspace::hasTargets() const { return window_.isMapShown() ? map_->selectedItem().has_value() : window_.selectionCount() > 0; }
QString Workspace::folder() const { return window_.currentFolder(); }

void Workspace::connectPreview()
{
    connect(&window_, &MainWindow::selectionChanged, this, &Workspace::updatePreview);
    connect(&window_, &MainWindow::folderContentChanged, this, &Workspace::updatePreview);
    connect(&window_, &MainWindow::mapVisibleChanged, this, &Workspace::updatePreview);
    connect(preview_, &PreviewPane::closeEnlargedRequested, this, [this] { window_.setPreviewEnlarged(false); });
    connect(preview_, &PreviewPane::browseRequested, this, &Workspace::moveInFiles);
    connect(&window_, &MainWindow::previewEnlargedChanged, preview_, &PreviewPane::setEnlarged);
}

void Workspace::updatePreview()
{
    const int count = window_.selectionCount();
    if (count > 1)
        return preview_->showSummary(count, window_.selectedBytes());
    QVector<PreviewPane::Item> items;
    for (const FileItem &item : targets(1)) {
        if (!holdAll_ && !held_.contains(item.path))
            items.append({item.path, item.attrs, item.size, item.mtimeMs});
    }
    preview_->show(items);
}

// Keys that the enlarged preview passes on.
void Workspace::moveInFiles(Qt::Key key)
{
    QWidget *to = window_.isMapShown() ? static_cast<QWidget *>(map_) : &window_.view();
    if (to != map_ && window_.view().mode() == FileView::Mode::Details) // one column
        key = key == Qt::Key_Left ? Qt::Key_Up : key == Qt::Key_Right ? Qt::Key_Down : key;
    QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
    QApplication::sendEvent(to, &press);
}

// ---- map ----

void Workspace::connectMap()
{
    mapTimer_.setSingleShot(true);
    mapTimer_.setInterval(kMapDelayMs);
    connect(&mapTimer_, &QTimer::timeout, map_, &TreemapView::refresh);
    connect(&window_, &MainWindow::folderChanged, this, &Workspace::followFolder);
    connect(&window_, &MainWindow::folderContentChanged, &mapTimer_, qOverload<>(&QTimer::start));
    connect(&window_, &MainWindow::mapVisibleChanged, this, [this](bool on) {
        // A volume that is not indexed by itself, such as a share, is measured now.
        if (const QString root = window_.context().volumeOf(window_.page().path()); on && !root.isEmpty())
            window_.context().index().open(toNative(root));
    });
    connect(&window_.context(), &AppContext::volumeChanged, map_, &TreemapView::setVolumeState);
    connect(map_, &TreemapView::openFolder, this, [this](const QString &path) { window_.openPath(path); });
    connect(map_, &TreemapView::openFile, &window_, &MainWindow::openFile);
    connect(map_, &TreemapView::hovered, &window_, &MainWindow::setStatusHint);
    connect(map_, &TreemapView::contextMenuRequested, this, &Workspace::showMapMenu);
    const auto selected = [this] {
        if (window_.isMapShown()) {
            updatePreview();
            window_.commands().refresh();
        }
    };
    connect(map_, &TreemapView::selectionChanged, this, selected);
    connect(map_, &TreemapView::frameChanged, this, selected);
}

void Workspace::followFolder(const QString &path)
{
    window_.setPreviewEnlarged(false);
    map_->setFolder(path);
    if (const VolumeState *state = window_.context().volumeState(path))
        map_->setVolumeState(*state);
}

void Workspace::showMapMenu(QPoint at, const QString &path)
{
    const auto item = map_->selectedItem();
    if (!item || item->path != path)
        return window_.showItemMenu(at, path); // the folder itself
    auto *menu = new QMenu(&window_);
    menu->setObjectName(u"mapMenu"_s);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const bool dir = item->attrs & qtx::kDir;
    menu->addAction(u"Open"_s, this, [this, path, dir] { dir ? window_.openPath(path) : window_.openFile(path); });
    if (dir)
        menu->addAction(u"Open in new tab"_s, this, [this, path] { window_.openInNewTab(path); });
    menu->addAction(u"Show in folder"_s, this, [this, path] {
        window_.setMapShown(false);
        window_.reveal(path);
    });
    menu->addSeparator();
    for (const QAnyStringView id : {cmd::Cut, cmd::Copy})
        window_.addTo(menu, *window_.commands().find(id));
    menu->addAction(u"Copy path"_s, this, [path] { QApplication::clipboard()->setText(path); });
    menu->addSeparator();
    window_.addTo(menu, *window_.commands().find(cmd::Delete));
    menu->popup(at);
}

// ---- index ----

void Workspace::connectIndex()
{
    connect(&window_.context(), &AppContext::volumeChanged, this, [this](const VolumeState &s) {
        // Where there is no helper, no volume can do this, and the command does not exist.
        if (s.canUseMft && !window_.commands().find(u"fastIndex"))
            window_.commands().add({.id = u"fastIndex"_s, .text = u"Index drive faster…"_s, .key = {}, .run = [this] { askFastIndex(); },
                                    .enabled = [this] {
                                        const auto *v = window_.context().volumeState(window_.currentFolder());
                                        return v && v->canUseMft && !v->fastScanning;
                                    }, .glyph = Glyph::Scan});
        if (s.fastScanning || !fast_.contains(s.root))
            return window_.commands().refresh();
        fast_.remove(s.root);
        window_.commands().refresh();
        if (s.fastStatus)
            window_.showMessage(u"Indexed %1: %2"_s.arg(driveName(s.root), plural(s.entries, "item", "items")));
        else if (s.fastStatus.err == qtx::Err::ElevationDeclined)
            window_.showMessage(u"Permission wasn't given, so only folders you can open will be indexed."_s);
        else if (s.fastStatus.err != qtx::Err::Cancelled)
            window_.showMessage(u"Couldn't index %1 faster. The normal index is still used."_s.arg(driveName(s.root)));
    });
}

void Workspace::askFastIndex()
{
    const std::string root = toNative(window_.context().volumeOf(window_.currentFolder()));
    // Reads permissions from disk, so the question waits for a worker.
    const QPointer<Workspace> self(this);
    qtx::Jobs &jobs = window_.context().jobs();
    jobs.run(qtx::Lane::Io, {}, [self, root, &jobs](const qtx::CancelToken &token) {
        const bool safe = qtx::helperIsProtected();
        jobs.post(token, [self, root, safe] {
            if (self)
                self->askFastIndex(root, safe);
        });
    });
}

void Workspace::askFastIndex(const std::string &root, bool helperProtected)
{
    QString text = u"Windows will ask for permission. The index will list the names of all files on this drive, "
                   "including files that you may not be able to open."_s;
    if (!helperProtected)
        text += u" QtExplorer is in a folder that other programs can change. Move it to Program Files to be safe."_s;
    auto *dialog = new OpDialog(&window_, u"Index %1 faster?"_s.arg(driveName(root)), text);
    dialog->setObjectName(u"fastIndexQuestion"_s);
    dialog->setButtons(u"Index drive"_s, "primary", u"Cancel"_s);
    connect(dialog, &QDialog::accepted, this, [this, root] {
        fast_.insert(root);
        window_.context().index().fastScan(root);
    });
    dialog->open();
}

// ---- commands ----

void Workspace::registerCommands()
{
    auto &commands = window_.commands();
    const auto some = [this] { return hasTargets(); };
    const auto one = [this] { return window_.selectionCount() == 1; };
    const auto canPaste = [this] { return canPaste_ && !folder().isEmpty(); };
    const auto intoFolder = [this]() -> QString {
        const auto items = window_.selectionCount() == 1 ? window_.selectedItems(1) : QVector<FileItem>();
        return canPaste_ && !items.isEmpty() && items[0].attrs & qtx::kDir ? items[0].path : QString();
    };
    const auto ctrl = [](Qt::Key key) { return QKeySequence(Qt::CTRL | key); };

    commands.add({.id = QString(cmd::NewFolder), .text = u"New folder"_s, .key = QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_N),
                  .run = [this] { ops_->newFolder(newFolderIn_ = folder()); },
                  .enabled = [this] { return !folder().isEmpty() && !window_.isMapShown(); }, .glyph = Glyph::NewFolder});
    commands.add({.id = QString(cmd::Cut), .text = u"Cut"_s, .key = ctrl(Qt::Key_X), .run = [this] { ops_->cut(targetPaths()); }, .enabled = some, .glyph = Glyph::Cut});
    commands.add({.id = QString(cmd::Copy), .text = u"Copy"_s, .key = ctrl(Qt::Key_C), .run = [this] { ops_->copy(targetPaths()); }, .enabled = some, .glyph = Glyph::Copy});
    commands.add({.id = QString(cmd::Paste), .text = u"Paste"_s, .key = ctrl(Qt::Key_V), .run = [this] { ops_->paste(folder()); }, .enabled = canPaste, .glyph = Glyph::Paste});
    commands.add({.id = QString(cmd::PasteInto), .text = u"Paste into folder"_s, .key = {}, .run = [=, this] { ops_->paste(intoFolder()); },
                  .enabled = [=] { return !intoFolder().isEmpty(); }, .visible = [=] { return !intoFolder().isEmpty(); }});
    commands.add({.id = QString(cmd::Rename), .text = u"Rename"_s, .key = QKeySequence(Qt::Key_F2),
                  .run = [this] { window_.view().beginRename(window_.view().selection().ranges().front().first); }, .enabled = one, .glyph = Glyph::Rename});
    commands.add({.id = QString(cmd::Delete), .text = u"Delete"_s, .key = QKeySequence(Qt::Key_Delete), .run = [this] { ops_->recycle(targetPaths()); }, .enabled = some, .glyph = Glyph::Bin});
    commands.add({.id = QString(cmd::DeleteForever), .text = u"Delete permanently"_s, .key = QKeySequence(Qt::SHIFT | Qt::Key_Delete),
                  .run = [this] { ops_->deleteForever(targetPaths()); }, .enabled = some});
    commands.add({.id = QString(cmd::Undo), .text = u"Undo"_s, .key = ctrl(Qt::Key_Z), .run = [this] { ops_->undo(); }, .enabled = [this] { return ops_->canUndo() && !ops_->busy(); }, .glyph = Glyph::Undo});
    commands.add({.id = QString(cmd::Redo), .text = u"Redo"_s, .key = ctrl(Qt::Key_Y), .more = {QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z)},
                  .run = [this] { ops_->redo(); }, .enabled = [this] { return ops_->canRedo() && !ops_->busy(); }});
    commands.add({.id = QString(cmd::ShowInMap), .text = u"Show in map"_s, .key = {}, .run = [this] {
                      const QString path = window_.selectedPaths().first();
                      window_.setMapShown(true);
                      map_->selectPath(path);
                  }, .enabled = one, .visible = one});
    commands.add({.id = QString(cmd::EnlargePreview), .text = u"Enlarge preview"_s, .key = QKeySequence(Qt::Key_Space),
                  .run = [this] { window_.setPreviewEnlarged(!window_.isPreviewEnlarged()); },
                  .enabled = [this] { return window_.isPreviewEnlarged() || hasTargets(); }});
}

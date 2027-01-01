#include "shell/mainwindow.h"

#include "shell/addressbar.h"
#include "shell/controls.h"
#include "shell/folderpage.h"
#include "shell/sidebar.h"
#include "shell/statusbar.h"
#include "shell/tabstrip.h"
#include "view/format.h"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDateTime>
#include <QDrag>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QVBoxLayout>

#ifdef Q_OS_WIN
#include <dwmapi.h>
#endif

using namespace Qt::StringLiterals;
using qtx::SortKey;

std::function<void(MainWindow &)> MainWindow::extend;

namespace {

constexpr int kNarrow = 900, kVeryNarrow = 720;
constexpr int kPreviewMost = 560;
constexpr int kMaxOpenedAtOnce = 15, kMaxClosed = 20;

class Region : public QWidget { // a strip with one background colour
public:
    Region(Tok color, QWidget *parent) : QWidget(parent), color_(color)
    {
        connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
    }

protected:
    void paintEvent(QPaintEvent *) override { QPainter(this).fillRect(rect(), tok(color_)); }

private:
    Tok color_;
};

class ThinSplitter : public QSplitter {
public:
    using QSplitter::QSplitter;

protected:
    class Handle : public QSplitterHandle {
    public:
        using QSplitterHandle::QSplitterHandle;

    protected:
        // Qt makes a 1 px handle 5 px wide to grab and masks nothing, so paint its middle.
        void paintEvent(QPaintEvent *) override { QPainter(this).fillRect(contentsRect(), tok(Tok::Line)); }
    };
    QSplitterHandle *createHandle() override { return new Handle(orientation(), this); }
};

QString timeText(double ms) { return ms < 10 ? QLocale().toString(ms, 'f', 1) : formatCount(quint64(ms + 0.5)); }

} // namespace

// ---- construction ----

MainWindow::MainWindow(AppContext &ctx, QWidget *parent) : QMainWindow(parent), ctx_(ctx), commands_(new CommandRegistry(this))
{
    setAttribute(Qt::WA_DeleteOnClose);
    setMinimumSize(640, 420);
    resize(1200, 760);
    hooks_->sameVolume = [this](const QString &a, const QString &b) { return ctx_.volumeOf(a) == ctx_.volumeOf(b); };
    buildUi();
    registerCommands();
    registerViewCommands();
    if (extend)
        extend(*this);
    connect(commands_, &CommandRegistry::changed, this, &MainWindow::showCommands);
    connect(commands_, &CommandRegistry::stateChanged, this, &MainWindow::syncCommandRow);
    connect(&ctx_, &AppContext::volumeChanged, this, [this](const qtx::VolumeState &state) {
        updateIndexState();
        for (FolderPage *p : std::as_const(order_)) {
            p->setMeasuring(state.phase == qtx::VolumeState::Scanning && state.source == qtx::VolumeState::Nothing);
            if (state.phase != qtx::VolumeState::Scanning)
                p->controller().requestSizes();
        }
    });
    connect(&ctx_, &AppContext::drivesChanged, this, [this] {
        updateIndexState();
        if (!order_.isEmpty() && view().snapshot().view)
            ctx_.ensureIndexed(currentFolder()); // the folder may have opened before the drives were known
    });
}

MainWindow::~MainWindow()
{
    // The widgets go after this destructor, and losing the focus makes them emit.
    for (QObject *child : findChildren<QObject *>())
        child->disconnect(this);
    qApp->disconnect(this);
}

void MainWindow::buildUi()
{
    body_ = new Region(Tok::Surface, this);
    setCentralWidget(body_);
    auto *column = new QVBoxLayout(body_);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);

    tabs_ = new TabStrip(body_);
    column->addWidget(tabs_);

    addressRow_ = new Region(Tok::Surface, body_);
    auto *row = new QHBoxLayout(addressRow_);
    row->setContentsMargins(6, 6, 8, 6);
    row->setSpacing(2);
    address_ = new AddressBar(ctx_, addressRow_);
    row->addSpacing(6);
    row->addWidget(address_, 1);
    row->addSpacing(8);
    filterButton_ = new FlatButton(Glyph::Filter, u"Filter this folder"_s, addressRow_);
    filterButton_->hide();
    row->addWidget(filterButton_);
    filter_ = new QLineEdit(addressRow_);
    filter_->setAccessibleName(u"Filter this folder"_s);
    filter_->setFixedWidth(220);
    filter_->setClearButtonEnabled(true);
    filter_->setTextMargins(4, 0, 2, 0);
    row->addWidget(filter_);
    column->addWidget(addressRow_);
    column->addWidget(new Rule(Qt::Horizontal, body_));

    commandRow_ = new Region(Tok::Surface, body_);
    commandLayout_ = new QHBoxLayout(commandRow_);
    commandLayout_->setContentsMargins(6, 4, 8, 4);
    commandLayout_->setSpacing(2);
    column->addWidget(commandRow_);
    column->addWidget(new Rule(Qt::Horizontal, body_));

    splitter_ = new ThinSplitter(Qt::Horizontal, body_);
    splitter_->setHandleWidth(1);
    splitter_->setChildrenCollapsible(false);
    sidebar_ = new Sidebar(ctx_, splitter_);
    sidebar_->setMinimumWidth(160);
    sidebar_->setMaximumWidth(360);
    splitter_->addWidget(sidebar_);
    content_ = new QStackedWidget(splitter_);
    content_->setMinimumWidth(320);
    pages_ = new QStackedWidget(content_);
    content_->addWidget(pages_);
    splitter_->addWidget(content_);
    splitter_->setStretchFactor(0, 0);
    splitter_->setStretchFactor(1, 1);
    splitter_->setSizes({ctx_.settings.sidebarWidth, 1200 - ctx_.settings.sidebarWidth});
    column->addWidget(splitter_, 1);

    strips_ = new QVBoxLayout;
    strips_->setSpacing(0);
    column->addLayout(strips_);
    status_ = new StatusBar(body_);
    column->addWidget(status_);
    loading_ = new LoadingBar(body_);

    const auto restyle = [this] {
        const Theme &t = Theme::instance();
        addressRow_->setFixedHeight(t.rowHeight(28) + 12);
        commandRow_->setFixedHeight(t.rowHeight(28) + 8);
        address_->setFixedHeight(t.rowHeight(28));
        filter_->setFixedHeight(t.rowHeight(28));
        filter_->setFont(t.font(TextStyle::Body));
#ifdef Q_OS_WIN
        const BOOL dark = t.isDark();
        DwmSetWindowAttribute(HWND(winId()), 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
#endif
    };
    restyle();
    connect(&Theme::instance(), &Theme::changed, this, restyle);

    connect(tabs_, &TabStrip::activated, this, &MainWindow::setCurrentPage);
    connect(tabs_, &TabStrip::closeRequested, this, &MainWindow::closeTab);
    connect(tabs_, &TabStrip::newTabRequested, this, [this] { commands_->run(u"newTab"); });
    connect(tabs_, &TabStrip::moved, this, [this](int from, int to) { order_.move(from, to); });
    connect(address_, &AddressBar::folderRequested, this, [this](const QString &path) {
        openPath(path);
        page().focusTarget()->setFocus();
    });
    connect(address_, &AddressBar::folderInTabRequested, this, [this](const QString &path) { openInNewTab(path); });
    connect(address_, &AddressBar::fileRequested, this, &MainWindow::openFile);
    connect(address_, &AddressBar::editingFinished, this, [this](bool hadFocus) {
        if (hadFocus)
            page().focusTarget()->setFocus();
    });
    connect(filter_, &QLineEdit::textEdited, this, &MainWindow::applyFilter);
    connect(filter_, &QLineEdit::textChanged, this, [this](const QString &text) {
        if (text.isEmpty())
            applyFilter({}); // the clear button does not count as editing
    });
    connect(filter_, &QLineEdit::returnPressed, this, [this] { page().focusTarget()->setFocus(Qt::TabFocusReason); });
    connect(filterButton_, &FlatButton::clicked, this, &MainWindow::focusFilter);
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget *old, QWidget *) {
        if (old == filter_ && filterOpen_ && filter_->text().isEmpty()) {
            filterOpen_ = false;
            filter_->setVisible(width() >= kNarrow);
        }
    });
    connect(sidebar_, &Sidebar::folderRequested, this, [this](const QString &path) {
        openPath(path);
        if (sidebarOver_)
            setSidebarShown(false);
    });
    connect(sidebar_, &Sidebar::folderInTabRequested, this, [this](const QString &path) { openInNewTab(path); });
    connect(sidebar_, &Sidebar::fileRequested, this, &MainWindow::openFile);
    connect(sidebar_, &Sidebar::menuRequested, this, &MainWindow::showItemMenu);
    connect(sidebar_, &Sidebar::dropRequested, this, &MainWindow::dropRequested);
    connect(splitter_, &QSplitter::splitterMoved, this, [this] {
        if (!sidebarOver_ && !sidebar_->isHidden())
            ctx_.settings.sidebarWidth = sidebar_->width();
        if (preview_ && !preview_->isHidden() && !enlarged_)
            ctx_.settings.previewWidth = preview_->width();
    });
}

// ---- commands ----

void MainWindow::registerCommands()
{
    const auto add = [this](Command c) { commands_->add(std::move(c)); };
    const auto has = [this] { return selectionCount() > 0; };
    const auto folderSelected = [this] {
        return selectionCount() > 0 && !isMapShown() && view().entryAt(view().selection().ranges().front().first).attrs & qtx::kDir;
    };
    const auto controller = [this]() -> TabController & { return page().controller(); };

    add({.id = u"back"_s, .text = u"Back"_s, .key = QKeySequence(Qt::ALT | Qt::Key_Left), .more = {QKeySequence(Qt::Key_Backspace), QKeySequence(Qt::Key_Back)},
         .run = [=] { controller().back(); }, .enabled = [=] { return controller().canGoBack(); }, .glyph = Glyph::Back});
    add({.id = u"forward"_s, .text = u"Forward"_s, .key = QKeySequence(Qt::ALT | Qt::Key_Right), .more = {QKeySequence(Qt::Key_Forward)},
         .run = [=] { controller().forward(); }, .enabled = [=] { return controller().canGoForward(); }, .glyph = Glyph::Forward});
    add({.id = u"up"_s, .text = u"Up"_s, .key = QKeySequence(Qt::ALT | Qt::Key_Up), .run = [=] { controller().up(); },
         .enabled = [=] { return controller().canGoUp(); }, .glyph = Glyph::Up});
    add({.id = u"refresh"_s, .text = u"Refresh"_s, .key = QKeySequence(Qt::Key_F5), .more = {QKeySequence(Qt::CTRL | Qt::Key_R)},
         .run = [=, this] { controller().refresh(); ctx_.refreshDrives(); }, .glyph = Glyph::Refresh});
    add({.id = u"home"_s, .text = u"Go to Home"_s, .key = QKeySequence(Qt::ALT | Qt::Key_Home), .run = [this] { openPath(ctx_.places().first().path); }, .glyph = Glyph::Home});
    add({.id = u"editAddress"_s, .text = u"Edit address"_s, .key = QKeySequence(Qt::CTRL | Qt::Key_L), .more = {QKeySequence(Qt::ALT | Qt::Key_D), QKeySequence(Qt::Key_F4)},
         .run = [this] { address_->edit(); }});
    add({.id = u"filter"_s, .text = u"Filter this folder"_s, .key = QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_F), .run = [this] { focusFilter(); }, .glyph = Glyph::Filter});

    add({.id = QString(cmd::Open), .text = u"Open"_s, .key = QKeySequence(Qt::Key_Return), .run = [this] { openSelection(false); }, .enabled = has, .keyIsLocal = true});
    add({.id = QString(cmd::OpenTab), .text = u"Open in new tab"_s, .key = QKeySequence(Qt::CTRL | Qt::Key_Return), .run = [this] { openSelection(true); },
         .enabled = folderSelected, .visible = folderSelected, .keyIsLocal = true});
    add({.id = QString(cmd::CopyPath), .text = u"Copy path"_s, .key = QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_C), .run = [this] {
             const QStringList paths = selectionCount() ? selectedPaths() : QStringList(currentFolder());
             QApplication::clipboard()->setText(paths.join(u'\n'));
             showMessage(paths.size() == 1 ? u"Path copied"_s : u"%1 paths copied"_s.arg(formatCount(quint64(paths.size()))));
         }, .enabled = [this] { return !currentFolder().isEmpty(); }});
    const auto oneFolder = [this] {
        return selectionCount() == 1 && view().entryAt(view().selection().ranges().front().first).attrs & qtx::kDir ? selectedPaths().first() : QString();
    };
    add({.id = QString(cmd::Pin), .text = u"Pin to sidebar"_s, .key = {}, .run = [=, this] { sidebar_->pin(oneFolder()); commands_->refresh(); },
         .enabled = [=, this] { const QString p = oneFolder(); return !p.isEmpty() && !sidebar_->isPinned(p); },
         .visible = [=, this] { const QString p = oneFolder(); return !p.isEmpty() && !sidebar_->isPinned(p); }, .glyph = Glyph::Pin});
    add({.id = QString(cmd::Unpin), .text = u"Unpin from sidebar"_s, .key = {}, .run = [=, this] { sidebar_->unpin(oneFolder()); commands_->refresh(); },
         .enabled = [=, this] { return sidebar_->isPinned(oneFolder()); }, .visible = [=, this] { return sidebar_->isPinned(oneFolder()); }});
    add({.id = u"selectAll"_s, .text = u"Select all"_s, .key = QKeySequence(Qt::CTRL | Qt::Key_A), .run = [this] { view().selectAll(); },
         .enabled = [this] { return view().count() > selectionCount(); }});
    add({.id = u"clearSelection"_s, .text = u"Clear selection"_s, .key = QKeySequence(Qt::Key_Escape), .run = [this] { view().clearSelection(); }, .enabled = has, .keyIsLocal = true});

    if (platform::kWindows) {
        add({.id = QString(cmd::OpenWith), .text = u"Open with…"_s, .key = {}, .run = [this] {
                 ctx_.jobs().run(qtx::Lane::Shell, {}, [path = toNative(selectedPaths().first())](const qtx::CancelToken &) { platform::openWith(path); });
             }, .enabled = [=, this] { return selectionCount() == 1 && !folderSelected(); }, .visible = [=, this] { return selectionCount() == 1 && !folderSelected(); }});
        add({.id = QString(cmd::Properties), .text = u"Properties"_s, .key = QKeySequence(Qt::ALT | Qt::Key_Return), .run = [this] {
                 const QString path = selectionCount() ? selectedPaths().first() : currentFolder();
                 ctx_.jobs().run(qtx::Lane::Shell, {}, [path = toNative(path)](const qtx::CancelToken &) { platform::showProperties({path}); });
             }, .enabled = [this] { return selectionCount() <= 1; }});
    }
    // Looking for a terminal reads the disk, so the command appears once one was found.
    ctx_.jobs().run(qtx::Lane::Io, {}, [me = QPointer(this), jobs = &ctx_.jobs()](const qtx::CancelToken &t) {
        if (!platform::canOpenTerminal())
            return;
        jobs->post(t, [me] {
            if (!me)
                return;
            me->commands_->add({.id = QString(cmd::Terminal), .text = u"Open in Terminal"_s, .key = {}, .run = [w = me.data()] {
                w->ctx_.jobs().run(qtx::Lane::Shell, {}, [folder = toNative(w->currentFolder())](const qtx::CancelToken &) { platform::openTerminal(folder); });
            }, .enabled = [w = me.data()] { return !w->currentFolder().isEmpty(); }});
        });
    });

    add({.id = u"newTab"_s, .text = u"New tab"_s, .key = QKeySequence(Qt::CTRL | Qt::Key_T), .run = [this] { openInNewTab(page().controller().path(), true); }, .glyph = Glyph::Plus});
    add({.id = u"closeTab"_s, .text = u"Close tab"_s, .key = QKeySequence(Qt::CTRL | Qt::Key_W), .run = [this] { closeTab(tabs_->current()); }});
    add({.id = u"reopenTab"_s, .text = u"Reopen closed tab"_s, .key = QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_T), .run = [this] {
             const Closed last = closed_.takeLast();
             const int at = qMin(last.index, int(order_.size()));
             addPage(at, last.path, false);
             setCurrentPage(at);
         }, .enabled = [this] { return !closed_.isEmpty(); }});
    add({.id = u"nextTab"_s, .text = u"Next tab"_s, .key = QKeySequence(Qt::CTRL | Qt::Key_Tab), .run = [this] { setCurrentPage((tabs_->current() + 1) % tabs_->count()); },
         .enabled = [this] { return tabs_->count() > 1; }});
    add({.id = u"previousTab"_s, .text = u"Previous tab"_s, .key = QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Tab),
         .run = [this] { setCurrentPage((tabs_->current() + tabs_->count() - 1) % tabs_->count()); }, .enabled = [this] { return tabs_->count() > 1; }});
    for (int i = 1; i <= 9; ++i) {
        const auto target = [this, i] { return i == 9 ? tabs_->count() - 1 : i - 1; };
        add({.id = u"tab%1"_s.arg(i), .text = i == 9 ? u"Go to the last tab"_s : u"Go to tab %1"_s.arg(i), .key = QKeySequence(Qt::CTRL | Qt::Key(Qt::Key_0 + i)),
             .run = [=, this] { setCurrentPage(target()); }, .enabled = [=, this] { return target() < tabs_->count() && target() != tabs_->current(); }});
    }
    add({.id = u"newWindow"_s, .text = u"New window"_s, .key = QKeySequence(Qt::CTRL | Qt::Key_N), .run = [this] {
             auto *w = new MainWindow(ctx_);
             w->resize(size());
             w->move(pos() + QPoint(32, 32));
             w->fitToScreen();
             w->openPath(page().controller().path());
             w->show();
         }});
    add({.id = u"fullScreen"_s, .text = u"Full screen"_s, .key = QKeySequence(Qt::Key_F11), .run = [this] { setWindowState(windowState() ^ Qt::WindowFullScreen); commands_->refresh(); },
         .checked = [this] { return isFullScreen(); }});
    add({.id = u"nextRegion"_s, .text = u"Next region"_s, .key = QKeySequence(Qt::Key_F6), .run = [this] { moveRegion(true); }});
    add({.id = u"previousRegion"_s, .text = u"Previous region"_s, .key = QKeySequence(Qt::SHIFT | Qt::Key_F6), .run = [this] { moveRegion(false); }});
    add({.id = u"rescanIndex"_s, .text = u"Rescan this drive"_s, .key = {}, .run = [this] { ctx_.index().rescan(toNative(ctx_.volumeOf(currentFolder()))); },
         .enabled = [this] { const auto *s = ctx_.volumeState(currentFolder()); return s && s->phase != qtx::VolumeState::Scanning; }, .glyph = Glyph::Scan});
    add({.id = u"clearCache"_s, .text = u"Clear the index cache"_s, .key = {}, .run = [this] { ctx_.index().clearCache(); showMessage(u"Index cache cleared"_s); }});
    add({.id = u"shortcuts"_s, .text = u"Keyboard shortcuts"_s, .key = QKeySequence(Qt::Key_F1), .run = [this] { showShortcuts(); }});
}

void MainWindow::registerViewCommands()
{
    const auto add = [this](Command c) { commands_->add(std::move(c)); };
    using Mode = FileView::Mode;
    const struct {
        const char *id, *text;
        Mode mode;
        Qt::Key key;
    } kModes[] = {{"view.details", "Details", Mode::Details, Qt::Key_6}, {"view.list", "List", Mode::List, Qt::Key_5},
                  {"view.small", "Small grid", Mode::GridSmall, Qt::Key_3}, {"view.medium", "Medium grid", Mode::GridMedium, Qt::Key_2},
                  {"view.large", "Large grid", Mode::GridLarge, Qt::Key_1}};
    for (const auto &m : kModes)
        add({.id = QString::fromLatin1(m.id), .text = QString::fromLatin1(m.text), .key = QKeySequence(Qt::CTRL | Qt::SHIFT | m.key), .run = [this, mode = m.mode] { setMode(mode); },
             .checked = [this, mode = m.mode] { return view().mode() == mode && !isMapShown(); }});

    const struct {
        const char *id, *text;
        SortKey key;
    } kSorts[] = {{"sort.name", "Name", SortKey::Name}, {"sort.modified", "Date modified", SortKey::Modified}, {"sort.type", "Type", SortKey::Type},
                  {"sort.size", "Size", SortKey::Size}, {"sort.created", "Date created", SortKey::Created}};
    for (const auto &s : kSorts)
        add({.id = QString::fromLatin1(s.id), .text = u"Sort by %1"_s.arg(QString::fromLatin1(s.text).toLower()), .key = {}, .run = [this, key = s.key] {
                 qtx::ViewSpec spec = page().controller().spec();
                 if (spec.key != key) sortBy(key);
             }, .checked = [this, key = s.key] { return page().controller().spec().key == key; }});
    add({.id = u"sort.descending"_s, .text = u"Descending"_s, .key = {}, .run = [this] { sortBy(page().controller().spec().key); },
         .checked = [this] { return page().controller().spec().descending; }});

    add({.id = u"showHidden"_s, .text = u"Show hidden items"_s, .key = QKeySequence(Qt::CTRL | Qt::Key_H), .run = [this] { setShowHidden(!page().controller().spec().showHidden); },
         .checked = [this] { return page().controller().spec().showHidden; }});
    add({.id = u"sidebar"_s, .text = u"Sidebar"_s, .key = QKeySequence(Qt::CTRL | Qt::Key_B), .run = [this] { setSidebarShown(!sidebarShown()); },
         .checked = [this] { return sidebarShown(); }});
    add({.id = u"sidebarFiles"_s, .text = u"Show files in the sidebar"_s, .key = {}, .run = [this] {
             ctx_.settings.sidebarFiles = !ctx_.settings.sidebarFiles;
             sidebar_->setShowFiles(ctx_.settings.sidebarFiles);
             commands_->refresh();
         }, .checked = [this] { return ctx_.settings.sidebarFiles; }});
    const struct {
        const char *id, *text;
        Theme::Mode mode;
    } kThemes[] = {{"theme.system", "Theme: follow the system", Theme::Mode::System}, {"theme.light", "Theme: light", Theme::Mode::Light}, {"theme.dark", "Theme: dark", Theme::Mode::Dark}};
    for (const auto &t : kThemes)
        add({.id = QString::fromLatin1(t.id), .text = QString::fromLatin1(t.text), .key = {}, .run = [this, mode = t.mode] {
                 ctx_.settings.theme = mode;
                 Theme::instance().setMode(mode);
                 commands_->refresh();
             }, .checked = [mode = t.mode] { return Theme::instance().mode() == mode; }});
}

void MainWindow::showCommands()
{
    if (order_.isEmpty())
        return; // commands look at the current page; the first one calls this again
    bindShortcuts();
    fillCommandRow();
}

void MainWindow::bindShortcuts()
{
    qDeleteAll(shortcuts_);
    shortcuts_.clear();
    for (const Command &c : commands_->all()) {
        if (c.keyIsLocal)
            continue;
        QVector<QKeySequence> keys = c.more;
        keys.prepend(c.key);
        for (const QKeySequence &key : std::as_const(keys)) {
            if (key.isEmpty())
                continue;
            auto *shortcut = new QShortcut(key, this);
            connect(shortcut, &QShortcut::activated, this, [this, key, id = c.id] {
                // Space presses a focused button, whatever else it means in the window.
                if (auto *button = qobject_cast<QAbstractButton *>(focusWidget()); button && key == QKeySequence(Qt::Key_Space))
                    return button->click();
                commands_->run(id);
            });
            shortcuts_.append(shortcut);
        }
    }
}

// Commands that another module registers later get their button then.
void MainWindow::fillCommandRow()
{
    qDeleteAll(std::exchange(rowButtons_, {}));
    while (QLayoutItem *item = commandLayout_->takeAt(0))
        delete item;
    for (const QAnyStringView id : {cmd::NewFolder, cmd::Cut, cmd::Copy, cmd::Paste, cmd::Rename, cmd::Delete}) {
        if (FlatButton *b = commandButton(*commands_, id.toString(), commandRow_)) {
            commandLayout_->addWidget(b);
            rowButtons_.append(b);
        }
    }
    commandLayout_->addStretch(1);
    const auto menuButton = [this](Glyph glyph, const QString &text, void (MainWindow::*fill)(QMenu *) const) {
        auto *b = new FlatButton(glyph, text, commandRow_);
        b->setDropDown(true);
        connect(b, &FlatButton::clicked, this, [this, b, fill] {
            auto *menu = new QMenu(this);
            menu->setAttribute(Qt::WA_DeleteOnClose);
            (this->*fill)(menu);
            menu->popup(b->mapToGlobal(QPoint(0, b->height() + 2)));
        });
        commandLayout_->addWidget(b);
        rowButtons_.append(b);
    };
    menuButton(Glyph::Sort, u"Sort"_s, &MainWindow::fillSortMenu);
    menuButton(Glyph::View, u"View"_s, &MainWindow::fillViewMenu);
    for (const QAnyStringView id : {cmd::Map, cmd::Preview}) {
        if (FlatButton *b = commandButton(*commands_, id.toString(), commandRow_)) {
            commandLayout_->addWidget(b);
            rowButtons_.append(b);
        }
    }
    // The address row's buttons exist from the start.
    if (!addressRow_->findChild<FlatButton *>(u"back"_s)) {
        int at = 0;
        for (const QAnyStringView id : {QAnyStringView(u"back"), QAnyStringView(u"forward"), QAnyStringView(u"up"), QAnyStringView(u"refresh")})
            static_cast<QHBoxLayout *>(addressRow_->layout())->insertWidget(at++, commandButton(*commands_, id.toString(), addressRow_));
    }
    syncCommandRow();
}

void MainWindow::syncCommandRow()
{
    const bool labels = width() >= kNarrow;
    for (FlatButton *b : std::as_const(rowButtons_))
        b->setLabelVisible(labels);
}

// ---- tabs ----

FolderPage *MainWindow::pageAt(int index) const { return order_.value(index); }
FolderPage &MainWindow::page() const { return *static_cast<FolderPage *>(pages_->currentWidget()); }
FileView &MainWindow::view() const { return page().view(); }
QString MainWindow::currentFolder() const { return page().showsState() && !view().snapshot().view ? QString() : view().folder(); }

FolderPage *MainWindow::addPage(int at, const QString &path, bool later)
{
    qtx::ViewSpec spec;
    if (order_.isEmpty()) {
        spec.key = ctx_.settings.sortKey;
        spec.descending = ctx_.settings.sortDescending;
        spec.showHidden = ctx_.settings.showHidden;
    } else {
        spec = page().controller().spec();
        spec.filter.clear();
    }
    auto *p = new FolderPage(ctx_, spec, hooks_, pages_);
    p->view().setMode(order_.isEmpty() ? ctx_.settings.mode : view().mode());
    p->view().setColumns(ctx_.settings.columns);
    p->view().setAcceptDrops(drops_);
    connectPage(p);
    order_.insert(at, p);
    pages_->addWidget(p);
    tabs_->insert(at, fileNameOf(path), path);
    p->openLater(path);
    if (!later)
        p->activate();
    retitle();
    return p;
}

void MainWindow::connectPage(FolderPage *p)
{
    const auto isCurrent = [this, p] { return pages_->currentWidget() == p; };
    connect(p, &FolderPage::titleChanged, this, [=, this] {
        retitle();
        if (!isCurrent())
            return;
        updateAddress();
        if (!filter_->text().isEmpty()) {
            filter_->clear(); // a filter belongs to one folder
        } else if (!p->controller().spec().filter.empty()) {
            applyFilter({});
        }
    });
    connect(p, &FolderPage::shown, this, [=, this] {
        if (const auto &v = p->view().snapshot().view; v && v->listing->complete)
            sidebar_->folderRead(v->listing);
        if (!isCurrent())
            return;
        selectionMoved();
        updateIndexState();
        Q_EMIT folderContentChanged();
    });
    connect(p, &FolderPage::opened, this, [=, this](double ms) {
        if (isCurrent())
            status_->setTiming(u"Opened in %1 ms"_s.arg(timeText(ms)));
    });
    connect(p, &FolderPage::filterCleared, this, [this] { filter_->clear(); applyFilter({}); page().focusTarget()->setFocus(); });
    connect(p, &FolderPage::backgroundMenuRequested, this, [this](QPoint at) { showFileMenu(at, false); });
    connect(&p->controller(), &TabController::loadingChanged, this, [=, this](TabController::Loading loading) {
        if (!isCurrent())
            return;
        loading_->setRunning(loading != TabController::Loading::No);
        if (loading == TabController::Loading::No)
            status_->clearMessage();
        else
            status_->showMessage(u"Opening %1…"_s.arg(fileNameOf(p->controller().path())), loading == TabController::Loading::Long ? u"Cancel"_s : QString(),
                                 [c = QPointer(&p->controller())] { if (c) c->cancel(); }, true);
    });
    connect(&p->controller(), &TabController::historyChanged, this, [=, this] {
        retitle();
        if (isCurrent()) {
            updateAddress();
            commands_->refresh();
        }
    });
    connect(&p->controller(), &TabController::published, this, [=, this](const FolderSnapshot &, bool newFolder) {
        // "Show hidden items" on an empty page changes the tab directly. What is published may
        // be older than the last choice, so ask for that one.
        const bool shown = p->controller().spec().showHidden;
        if (isCurrent() && shown != ctx_.settings.showHidden && !newFolder)
            setShowHidden(shown);
    });
    FileView *v = &p->view();
    connect(v, &FileView::activated, this, [=, this](int index, Qt::KeyboardModifiers modifiers) { if (isCurrent()) activateItem(index, modifiers); });
    connect(v, &FileView::middleClicked, this, [=, this](int index) {
        if (v->entryAt(index).attrs & qtx::kDir)
            openInNewTab(v->pathAt(index));
    });
    connect(v, &FileView::selectionChanged, this, [=, this] { if (isCurrent()) selectionMoved(); });
    connect(v, &FileView::contextMenuRequested, this, [this](QPoint at, int index) { showFileMenu(at, index >= 0); });
    connect(v, &FileView::sortRequested, this, &MainWindow::sortBy);
    connect(v, &FileView::columnsChanged, this, [this](const Columns &c) {
        ctx_.settings.columns = c;
        for (FolderPage *other : std::as_const(order_))
            other->view().setColumns(c);
    });
    connect(v, &FileView::renameRequested, this, &MainWindow::renameRequested);
    connect(v, &FileView::dropRequested, this, &MainWindow::dropRequested);
    connect(v, &FileView::dragRequested, this, [this](const QStringList &paths) {
        QMimeData *mime = hooks_->mimeFor ? hooks_->mimeFor(paths) : nullptr;
        if (!mime)
            return;
        auto *drag = new QDrag(this);
        drag->setMimeData(mime);
        const int px = FileView::kDragPicture;
        drag->setPixmap(glyphPixmap(paths.size() == 1 && view().entryAt(qMax(0, view().current())).attrs & qtx::kDir ? Glyph::Folder : Glyph::File, tok(Tok::Accent), px, devicePixelRatioF()));
        drag->setHotSpot({-FileView::kDragOffset, -FileView::kDragOffset});
        drag->exec(Qt::CopyAction | Qt::MoveAction | Qt::LinkAction, Qt::CopyAction);
    });
}

void MainWindow::setCurrentPage(int index)
{
    FolderPage *p = pageAt(index);
    if (!p)
        return;
    const bool focus = pages_->isAncestorOf(focusWidget()) || !focusWidget() || tabs_->isAncestorOf(focusWidget());
    pages_->setCurrentWidget(p);
    if (rowButtons_.isEmpty())
        showCommands();
    tabs_->setCurrent(index);
    p->activate();
    showTitle();
    if (focus && !isMapShown())
        p->focusTarget()->setFocus();
    const QSignalBlocker block(filter_);
    filter_->setText(toQString(p->controller().spec().filter));
    loading_->setRunning(false);
    status_->clearMessage();
    status_->setTiming({});
    updateAddress();
    updateIndexState();
    selectionMoved();
}

void MainWindow::closeTab(int index)
{
    FolderPage *p = pageAt(index);
    if (!p)
        return;
    if (order_.size() == 1) {
        close();
        return;
    }
    closed_.append({p->path(), index});
    if (closed_.size() > kMaxClosed)
        closed_.removeFirst();
    const bool wasCurrent = pages_->currentWidget() == p;
    order_.removeAt(index);
    tabs_->remove(index);
    if (wasCurrent)
        setCurrentPage(qMin(index, int(order_.size()) - 1));
    p->disconnect(this);
    pages_->removeWidget(p);
    p->hide();
    p->deleteLater();
    retitle();
    commands_->refresh();
}

void MainWindow::retitle()
{
    QHash<QString, int> names;
    for (FolderPage *p : std::as_const(order_))
        ++names[p->title()];
    for (int i = 0; i < order_.size(); ++i) {
        const QString path = order_[i]->path(), name = order_[i]->title();
        const QString parent = names[name] > 1 ? fileNameOf(parentOf(path)) : QString();
        tabs_->setTitle(i, parent.isEmpty() ? name : u"%1 (%2)"_s.arg(name, parent), path);
    }
    showTitle();
}

void MainWindow::showTitle()
{
    if (pages_->currentWidget())
        setWindowTitle(u"%1 - QtExplorer"_s.arg(page().title()));
}

void MainWindow::restoreTabs()
{
    const QStringList saved = ctx_.settings.tabs;
    for (const QString &path : saved)
        addPage(int(order_.size()), path, true);
    if (order_.isEmpty())
        addPage(0, ctx_.places().first().path, true);
    setCurrentPage(qBound(0, ctx_.settings.activeTab, int(order_.size()) - 1));
}

void MainWindow::openPath(const QString &path, const QString &select)
{
    if (order_.isEmpty()) {
        addPage(0, path, true);
        setCurrentPage(0);
        if (!select.isEmpty())
            page().reveal(select, false);
        return;
    }
    page().controller().navigate(path, select);
}

void MainWindow::openInNewTab(const QString &path, bool activate)
{
    const int at = tabs_->current() + 1;
    addPage(at, path, false);
    if (activate)
        setCurrentPage(at);
    commands_->refresh();
}

// ---- opening ----

void MainWindow::activateItem(int index, Qt::KeyboardModifiers modifiers)
{
    if (selectionCount() > 1 && view().isSelected(index))
        return openSelection(modifiers & Qt::ControlModifier);
    if (!(view().entryAt(index).attrs & qtx::kDir))
        openFile(view().pathAt(index));
    else if (modifiers & Qt::ControlModifier)
        openInNewTab(view().pathAt(index));
    else
        openPath(view().pathAt(index));
}

void MainWindow::openSelection(bool inTabs)
{
    QStringList files, folders;
    for (const FileItem &item : selectedItems(kMaxOpenedAtOnce))
        (item.attrs & qtx::kDir ? folders : files).append(item.path);
    if (selectionCount() > kMaxOpenedAtOnce)
        showMessage(u"Opened the first %1 items"_s.arg(kMaxOpenedAtOnce));
    if (!inTabs)
        openFiles(files);
    if (folders.size() == 1 && !inTabs)
        openPath(folders.first());
    else
        for (const QString &folder : std::as_const(folders))
            openInNewTab(folder);
}

void MainWindow::openFile(const QString &path) { openFiles({path}); }

void MainWindow::openFiles(const QStringList &paths)
{
    for (const QString &path : paths) {
        ctx_.jobs().run(qtx::Lane::Shell, {}, [path, me = QPointer(this), jobs = &ctx_.jobs()](const qtx::CancelToken &t) {
            const qtx::Status status = platform::openFile(toNative(path));
            if (status)
                return;
            jobs->post(t, [me, path, status] {
                if (me)
                    me->showMessage(status.err == qtx::Err::Unsupported ? u"No program here can open %1"_s.arg(fileNameOf(path)) : u"Couldn't open %1"_s.arg(fileNameOf(path)));
            });
        });
    }
}

// ---- view state ----

void MainWindow::setMode(FileView::Mode mode)
{
    if (isMapShown())
        setMapShown(false);
    view().setMode(mode);
    ctx_.settings.mode = mode;
    commands_->refresh();
}

void MainWindow::stepMode(int by)
{
    const int to = qBound(0, int(view().mode()) + by, int(FileView::Mode::GridLarge));
    if (to != int(view().mode()))
        setMode(FileView::Mode(to));
}

void MainWindow::sortBy(SortKey key)
{
    qtx::ViewSpec spec = page().controller().spec();
    spec.descending = spec.key == key ? !spec.descending : (key == SortKey::Size || key == SortKey::Modified || key == SortKey::Created);
    spec.key = key;
    page().controller().setSpec(spec);
    ctx_.settings.sortKey = key;
    ctx_.settings.sortDescending = spec.descending;
    commands_->refresh();
}

void MainWindow::setShowHidden(bool on)
{
    ctx_.settings.showHidden = on;
    sidebar_->setShowHidden(on);
    for (FolderPage *p : std::as_const(order_)) {
        qtx::ViewSpec spec = p->controller().spec();
        if (spec.showHidden == on)
            continue;
        spec.showHidden = on;
        p->controller().setSpec(spec);
    }
    commands_->refresh();
}

void MainWindow::applyFilter(const QString &text)
{
    if (order_.isEmpty())
        return;
    qtx::ViewSpec spec = page().controller().spec();
    std::string filter = toNative(text);
    if (filter == spec.filter)
        return;
    spec.filter = std::move(filter);
    page().controller().setSpec(spec);
}

void MainWindow::focusFilter()
{
    filterOpen_ = true;
    filter_->show();
    filterButton_->setVisible(false);
    filter_->setFocus(Qt::ShortcutFocusReason);
    filter_->selectAll();
}

bool MainWindow::sidebarShown() const { return sidebar_->isVisibleTo(const_cast<MainWindow *>(this)); }

void MainWindow::setSidebarShown(bool on)
{
    if (width() < kVeryNarrow) {
        sidebarOver_ = on;
    } else {
        ctx_.settings.sidebar = on;
    }
    const bool focused = sidebar_->hasFocus();
    layoutSidebar();
    if (!on && focused)
        page().focusTarget()->setFocus();
    if (sidebarOver_)
        sidebar_->setFocus(Qt::ShortcutFocusReason);
    commands_->refresh();
}

// In a narrow window the sidebar floats over the content instead of taking room from it.
void MainWindow::layoutSidebar()
{
    const bool narrow = width() < kVeryNarrow;
    if (!narrow)
        sidebarOver_ = false;
    if (narrow) {
        if (sidebar_->parentWidget() != body_) {
            sidebar_->setParent(body_);
            sidebar_->hide();
        }
        sidebar_->setGeometry(0, splitter_->y(), qMin(ctx_.settings.sidebarWidth, 300), splitter_->height());
        sidebar_->setVisible(sidebarOver_);
        sidebar_->raise();
    } else {
        if (sidebar_->parentWidget() == body_) {
            splitter_->insertWidget(0, sidebar_);
            splitter_->setStretchFactor(0, 0);
            splitter_->setStretchFactor(1, 1);
            QList<int> sizes{ctx_.settings.sidebarWidth, width() - ctx_.settings.sidebarWidth};
            if (preview_)
                sizes = {sizes[0], sizes[1] - ctx_.settings.previewWidth, ctx_.settings.previewWidth};
            splitter_->setSizes(sizes);
        }
        sidebar_->setVisible(ctx_.settings.sidebar);
    }
}

void MainWindow::resizeEvent(QResizeEvent *e)
{
    QMainWindow::resizeEvent(e);
    const bool narrow = width() < kNarrow;
    filter_->setVisible(!narrow || filterOpen_ || !filter_->text().isEmpty());
    filterButton_->setVisible(narrow && filter_->isHidden());
    syncCommandRow();
    body_->layout()->activate();
    layoutSidebar();
    if (preview_)
        preview_->setVisible(enlarged_ || (ctx_.settings.preview && !narrow));
    loading_->setGeometry(0, addressRow_->geometry().bottom(), body_->width(), 2);
    commands_->refresh();
}

// ---- places for other modules ----

void MainWindow::setFileHooks(const FileHooks &hooks)
{
    const auto sameVolume = hooks_->sameVolume;
    *hooks_ = hooks; // every view holds the same object
    if (!hooks_->sameVolume)
        hooks_->sameVolume = sameVolume;
    sidebar_->setHooks(hooks_);
    for (FolderPage *p : std::as_const(order_))
        p->view().viewport()->update();
}

void MainWindow::setDropsEnabled(bool on)
{
    drops_ = on;
    for (FolderPage *p : std::as_const(order_))
        p->view().setAcceptDrops(on);
}

void MainWindow::setPreviewWidget(QWidget *w)
{
    preview_ = w;
    w->setMinimumWidth(240);
    w->setMaximumWidth(kPreviewMost);
    splitter_->addWidget(w);
    splitter_->setStretchFactor(splitter_->count() - 1, 0);
    w->setVisible(ctx_.settings.preview && width() >= kNarrow);
    splitter_->setSizes({ctx_.settings.sidebarWidth, qMax(320, width() - ctx_.settings.sidebarWidth - ctx_.settings.previewWidth), ctx_.settings.previewWidth});
    commands_->add({.id = QString(cmd::Preview), .text = u"Preview"_s, .key = QKeySequence(Qt::ALT | Qt::Key_P), .run = [this] { setPreviewShown(!isPreviewShown()); },
                    .enabled = [this] { return width() >= kNarrow; }, .checked = [this] { return isPreviewShown(); }, .glyph = Glyph::Preview});
}

bool MainWindow::isPreviewShown() const { return preview_ && !enlarged_ && !preview_->isHidden(); }

void MainWindow::setPreviewShown(bool on)
{
    setPreviewEnlarged(false);
    ctx_.settings.preview = on;
    preview_->setVisible(on);
    commands_->refresh();
    Q_EMIT previewVisibleChanged(on);
}

void MainWindow::setMapWidget(QWidget *w)
{
    map_ = w;
    content_->addWidget(w);
    commands_->add({.id = QString(cmd::Map), .text = u"Map"_s, .key = QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_M), .run = [this] { setMapShown(!isMapShown()); },
                    .checked = [this] { return isMapShown(); }, .glyph = Glyph::Map});
}

bool MainWindow::isMapShown() const { return map_ && content_->currentWidget() == map_; }

void MainWindow::setMapShown(bool on)
{
    if (!map_ || on == isMapShown())
        return;
    setPreviewEnlarged(false);
    content_->setCurrentWidget(on ? map_ : pages_);
    (on ? map_ : page().focusTarget())->setFocus();
    status_->setHint({});
    selectionMoved();
    Q_EMIT mapVisibleChanged(on);
}

// The files and the map keep their state; the splitter gives their room to the preview.
void MainWindow::setPreviewEnlarged(bool on)
{
    if (!preview_ || on == enlarged_)
        return;
    enlarged_ = on;
    if (on) {
        sizesBefore_ = splitter_->sizes();
        preview_->setMaximumWidth(QWIDGETSIZE_MAX);
        preview_->show();
        content_->hide();
        const int side = sidebar_->isHidden() || sidebarOver_ ? 0 : sidebar_->width();
        QList<int> sizes(splitter_->count(), 0);
        sizes[splitter_->indexOf(preview_)] = splitter_->width() - side - (side ? splitter_->handleWidth() : 0);
        if (const int at = splitter_->indexOf(sidebar_); at >= 0)
            sizes[at] = side;
        splitter_->setSizes(sizes);
        preview_->setFocus(Qt::OtherFocusReason);
    } else {
        content_->show();
        (isMapShown() ? map_ : page().focusTarget())->setFocus();
        preview_->setMaximumWidth(kPreviewMost);
        preview_->setVisible(ctx_.settings.preview && width() >= kNarrow);
        splitter_->setSizes(sizesBefore_);
    }
    commands_->refresh();
    Q_EMIT previewEnlargedChanged(on);
}

void MainWindow::addBottomStrip(QWidget *w) { strips_->addWidget(w); }
void MainWindow::showMessage(const QString &text, const QString &action, std::function<void()> run) { status_->showMessage(text, action, std::move(run)); }
void MainWindow::setStatusHint(const QString &text) { status_->setHint(text); }

void MainWindow::reveal(const QString &path, bool rename)
{
    const QString dir = parentOf(path), name = fileNameOf(path);
    if (dir != page().controller().path())
        return openPath(dir, name);
    page().reveal(name, rename);
    if (view().indexOfName(name) < 0)
        page().controller().refresh(); // sooner than the watcher
}

void MainWindow::renameFailed(const QString &path, const QString &reason) { view().showRenameError(path, reason); }
void MainWindow::thumbnailsChanged()
{
    if (!order_.isEmpty())
        view().thumbnailsChanged();
}

int MainWindow::selectionCount() const { return order_.isEmpty() || isMapShown() || !view().snapshot().view ? 0 : view().selection().count(); }
QStringList MainWindow::selectedPaths() const { return selectionCount() ? view().selectedPaths() : QStringList(); }

QVector<FileItem> MainWindow::selectedItems(int most) const
{
    QVector<FileItem> out;
    if (!selectionCount())
        return out;
    for (const auto &[begin, end] : view().selection().ranges()) {
        for (int i = begin; i < end && out.size() < most; ++i) {
            const qtx::Entry &e = view().entryAt(i);
            const uint64_t size = view().snapshot().sizeOf(view().snapshot().view->rows[size_t(i)]);
            out.append({view().pathAt(i), e.attrs, size == qtx::kUnknownSize ? 0 : size, e.mtimeMs});
        }
    }
    return out;
}

quint64 MainWindow::selectedBytes(bool *incomplete) const
{
    quint64 bytes = 0;
    bool unknown = false;
    if (selectionCount()) {
        const FolderSnapshot &s = view().snapshot();
        view().selection().forEach([&](int i) {
            const uint64_t size = s.sizeOf(s.view->rows[size_t(i)]);
            size == qtx::kUnknownSize ? void(unknown = true) : void(bytes += size);
        });
    }
    if (incomplete)
        *incomplete = unknown;
    return bytes;
}

// ---- menus ----

QAction *MainWindow::addTo(QMenu *menu, const Command &c) const
{
    QString text = QString(c.text).replace(u'&', u"&&"_s);
    if (!c.key.isEmpty())
        text += u'\t' + keyText(c.key);
    QAction *action = menu->addAction(text);
    action->setEnabled(CommandRegistry::isEnabled(c));
    if (c.checked) {
        action->setCheckable(true);
        action->setChecked(c.checked());
    }
    connect(action, &QAction::triggered, commands_, [this, id = c.id] { commands_->run(id); });
    return action;
}

// Null starts a new group. What is not registered or not visible leaves no gap.
void MainWindow::fillMenu(QMenu *menu, std::initializer_list<QAnyStringView> ids) const
{
    bool separate = false;
    for (const QAnyStringView id : ids) {
        if (id.isNull()) {
            separate = !menu->isEmpty();
            continue;
        }
        const Command *c = commands_->find(id);
        if (!c || !CommandRegistry::isVisible(*c))
            continue;
        if (std::exchange(separate, false))
            menu->addSeparator();
        addTo(menu, *c);
    }
}

void MainWindow::fillSortMenu(QMenu *menu) const
{
    fillMenu(menu, {u"sort.name", u"sort.modified", u"sort.type", u"sort.size", u"sort.created", nullptr, u"sort.descending"});
    for (QAction *a : menu->actions()) { // inside a menu called Sort the verb is noise
        if (a->text().startsWith(u"Sort by "_s)) {
            QString text = a->text().mid(8);
            text[0] = text[0].toUpper();
            a->setText(text);
        }
    }
}

void MainWindow::fillViewMenu(QMenu *menu) const
{
    fillMenu(menu, {u"view.details", u"view.list", u"view.small", u"view.medium", u"view.large", cmd::Map, nullptr, u"showHidden", u"sidebar", u"sidebarFiles", cmd::Preview, nullptr,
                    u"theme.system", u"theme.light", u"theme.dark", nullptr, u"rescanIndex", u"clearCache", nullptr, u"fullScreen", u"shortcuts"});
}

void MainWindow::showFileMenu(QPoint at, bool onItem)
{
    auto *menu = new QMenu(this);
    menu->setObjectName(onItem ? u"itemMenu"_s : u"backgroundMenu"_s);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    if (onItem) {
        fillMenu(menu, {cmd::Open, cmd::OpenTab, cmd::OpenWith, nullptr, cmd::Cut, cmd::Copy, cmd::CopyPath, cmd::PasteInto, nullptr, cmd::Rename, cmd::Delete, nullptr,
                        cmd::Pin, cmd::Unpin, cmd::ShowInMap, nullptr, cmd::Properties});
    } else {
        view().clearSelection();
        fillMenu(menu, {cmd::NewFolder, cmd::Paste, cmd::Undo});
        if (!menu->isEmpty())
            menu->addSeparator();
        fillSortMenu(menu->addMenu(u"Sort by"_s));
        fillViewMenu(menu->addMenu(u"View"_s));
        fillMenu(menu, {u"showHidden", u"refresh", nullptr, cmd::CopyPath, cmd::Terminal, cmd::Properties});
    }
    menu->popup(at);
}

void MainWindow::showItemMenu(QPoint at, const QString &path)
{
    auto *menu = new QMenu(this);
    menu->setObjectName(u"pathMenu"_s);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction(u"Open"_s, this, [this, path] { openPath(path); });
    menu->addAction(u"Open in new tab"_s, this, [this, path] { openInNewTab(path); });
    menu->addSeparator();
    menu->addAction(u"Copy path"_s, this, [path] { QApplication::clipboard()->setText(path); });
    bool place = false;
    for (const auto &p : ctx_.places())
        place = place || p.path == path;
    if (sidebar_->isPinned(path))
        menu->addAction(u"Unpin from sidebar"_s, this, [this, path] { sidebar_->unpin(path); });
    else if (!place)
        menu->addAction(u"Pin to sidebar"_s, this, [this, path] { sidebar_->pin(path); });
    menu->popup(at);
}

// ---- keyboard, focus, window ----

void MainWindow::moveRegion(bool next)
{
    const auto firstButton = [](QWidget *row) -> QWidget * {
        FlatButton *best = nullptr;
        for (FlatButton *b : row->findChildren<FlatButton *>()) {
            if (b->isVisible() && b->isEnabled() && (!best || b->mapTo(row, QPoint()).x() < best->mapTo(row, QPoint()).x()))
                best = b;
        }
        return best;
    };
    struct Area {
        QWidget *area, *target;
    };
    QVector<Area> areas;
    const auto add = [&](QWidget *area, QWidget *target) {
        if (area && target && area->isVisible())
            areas.append(Area{area, target});
    };
    add(addressRow_, firstButton(addressRow_));
    add(commandRow_, firstButton(commandRow_));
    add(sidebar_, sidebar_);
    FolderPage &p = page();
    QWidget *content = isMapShown() ? map_ : p.focusTarget();
    if (!isMapShown() && p.showsState()) {
        // The buttons of an earlier message may still wait for their deletion.
        for (auto *button : p.findChildren<QPushButton *>()) {
            if (button->isVisible()) {
                content = button;
                break;
            }
        }
    }
    add(content_, content);
    add(preview_, preview_);
    add(tabs_, tabs_->currentTab());
    if (areas.isEmpty())
        return;
    qsizetype at = -1;
    for (qsizetype i = 0; i < areas.size(); ++i) {
        if (focusWidget() && (areas[i].area == focusWidget() || areas[i].area->isAncestorOf(focusWidget())))
            at = i;
    }
    at = at < 0 ? 0 : (at + (next ? 1 : areas.size() - 1)) % areas.size();
    areas[at].target->setFocus(next ? Qt::TabFocusReason : Qt::BacktabFocusReason);
}

void MainWindow::focusContent() { (enlarged_ ? preview_ : isMapShown() ? map_ : page().focusTarget())->setFocus(Qt::OtherFocusReason); }

bool MainWindow::focusNextPrevChild(bool next)
{
    // Widgets with their own controls inside keep Qt's order.
    QWidget *w = focusWidget();
    if (w && !w->isVisible()) { // it was hidden, such as a Cancel button that did its work
        focusContent();
        return true;
    }
    if ((preview_ && preview_->isAncestorOf(w)) || (map_ && map_->isAncestorOf(w)) || (w && w->window() != this))
        return QMainWindow::focusNextPrevChild(next);
    moveRegion(next);
    return true;
}

void MainWindow::keyPressEvent(QKeyEvent *e)
{
    if (e->key() == Qt::Key_Escape) {
        if (page().controller().isOpening() && view().snapshot().view)
            return page().controller().cancel();
        if (sidebarOver_)
            return setSidebarShown(false);
        if (!filter_->text().isEmpty() || filter_->hasFocus()) {
            filter_->clear();
            applyFilter({});
            return page().focusTarget()->setFocus();
        }
        if (isFullScreen())
            return void(commands_->run(u"fullScreen"));
    }
    QMainWindow::keyPressEvent(e);
}

void MainWindow::mousePressEvent(QMouseEvent *e)
{
    if (e->button() == Qt::BackButton)
        commands_->run(u"back");
    else if (e->button() == Qt::ForwardButton)
        commands_->run(u"forward");
    else
        QMainWindow::mousePressEvent(e);
}

void MainWindow::wheelEvent(QWheelEvent *e)
{
    if (e->modifiers() & Qt::ControlModifier && e->angleDelta().y() && content_->geometry().contains(splitter_->mapFromGlobal(e->globalPosition().toPoint())))
        stepMode(e->angleDelta().y() > 0 ? 1 : -1);
    e->accept();
}

void MainWindow::fitToScreen()
{
    if (isMaximized() || isFullScreen())
        return;
    const QScreen *on = QGuiApplication::screenAt(geometry().center());
    const QRect free = (on ? on : screen())->availableGeometry();
    // The frame is not known before the window is shown. A title bar is about this high.
    const QMargins frame(8, 32, 8, 8);
    const QRect room = free.marginsRemoved(frame);
    const QSize size = this->size().boundedTo(room.size()).expandedTo(minimumSize());
    resize(size);
    move(qMax(free.x(), qMin(x(), free.right() + 1 - size.width() - frame.left() - frame.right())),
         qMax(free.y(), qMin(y(), free.bottom() + 1 - size.height() - frame.top() - frame.bottom())));
}

void MainWindow::showEvent(QShowEvent *e)
{
    QMainWindow::showEvent(e);
    if (!focusWidget() && !order_.isEmpty())
        page().focusTarget()->setFocus(Qt::OtherFocusReason);
}

void MainWindow::changeEvent(QEvent *e)
{
    QMainWindow::changeEvent(e);
    // A folder that cannot be watched is at least read again when the user comes back.
    if (e->type() == QEvent::ActivationChange && isActiveWindow() && !order_.isEmpty() && view().snapshot().view
        && !page().controller().isWatching() && !page().controller().isOpening())
        page().controller().refresh();
}

void MainWindow::syncSession()
{
    Settings &s = ctx_.settings;
    s.tabs.clear();
    for (FolderPage *p : std::as_const(order_))
        s.tabs.append(p->path());
    s.activeTab = tabs_->current();
    s.geometry = saveGeometry();
}

void MainWindow::closeEvent(QCloseEvent *e)
{
    if (mayClose_ && !mayClose_())
        return e->ignore();
    syncSession();
    ctx_.saveSettings();
    e->accept();
}

// ---- status ----

// A drag over the list changes the selection for every mouse move, so this is coalesced.
void MainWindow::selectionMoved()
{
    if (std::exchange(selectionPending_, true))
        return;
    QMetaObject::invokeMethod(this, [this] {
        selectionPending_ = false;
        if (order_.isEmpty())
            return;
        updateSummary();
        commands_->refresh();
        Q_EMIT selectionChanged();
    }, Qt::QueuedConnection);
}

int MainWindow::shownWithoutFilter() const
{
    const qtx::ViewPtr &v = view().snapshot().view;
    if (v->spec.showHidden)
        return int(v->listing->entries.size());
    if (visible_.first != v->listing)
        visible_ = {v->listing, int(std::ranges::count_if(v->listing->entries, [](const qtx::Entry &e) { return !(e.attrs & qtx::kHidden); }))};
    return visible_.second;
}

void MainWindow::updateSummary()
{
    const FolderSnapshot &s = view().snapshot();
    if (!s.view)
        return status_->setSummary({});
    const int total = int(s.view->rows.size()), chosen = selectionCount();
    if (chosen == 0 && !s.view->spec.filter.empty())
        return status_->setSummary(u"%1 of %2"_s.arg(formatCount(quint64(total)), plural(quint64(shownWithoutFilter()), "item", "items")));
    if (chosen == 0)
        return status_->setSummary(plural(quint64(total), "item", "items"));
    bool unknown = false;
    const quint64 bytes = selectedBytes(&unknown);
    QString text = u"%1 of %2 selected"_s.arg(formatCount(quint64(chosen)), formatCount(quint64(total)));
    if (!unknown)
        text += u", "_s + formatSize(bytes);
    else if (bytes)
        text += u", %1 without folders"_s.arg(formatSize(bytes)); // some folder sizes are not known
    status_->setSummary(text);
}

void MainWindow::updateIndexState()
{
    if (order_.isEmpty())
        return;
    const QString path = page().controller().path();
    const qtx::VolumeState *s = ctx_.volumeState(path);
    if (!s || s->phase == qtx::VolumeState::None)
        return status_->setIndexState({});
    QString root = toQString(s->root);
    if (root.endsWith(u'\\'))
        root.chop(1);
    const QString age = s->asOfMs ? formatDate(s->asOfMs, QDate::currentDate()) : QString();
    QString text;
    switch (s->phase) {
    case qtx::VolumeState::Scanning:
        if (s->fastScanning && !s->entries)
            text = u"Waiting for permission to index %1"_s.arg(root);
        else
            text = u"Indexing %1: %2"_s.arg(root, formatCount(s->entries));
        break;
    case qtx::VolumeState::Failed: text = age.isEmpty() ? u"Couldn't index %1"_s.arg(root) : u"Index from %1, couldn't update it"_s.arg(age); break;
    default: text = u"Index from %1"_s.arg(age);
    }
    // No volume is watched as a whole, so the state is the index's age and not "up to date".
    status_->setIndexState(text);
}

void MainWindow::updateAddress()
{
    const QString path = page().path();
    const bool changed = path != address_->path();
    address_->setPath(path);
    sidebar_->setCurrentPath(path);
    filter_->setPlaceholderText(u"Filter %1"_s.arg(fileNameOf(path)));
    if (changed)
        Q_EMIT folderChanged(path);
}

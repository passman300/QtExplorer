// The whole window with all modules, on real files.
#include "shellfixture.h"
#include "turnmeter.h"

#include "integration/workspace.h"
#include "ipc/mftclient.h"
#include "ops/opscontroller.h"
#include "ops/opwidgets.h"
#include "overlay/finder.h"
#include "overlay/overlaylist.h"
#include "preview/previewpane.h"
#include "shell/sidebar.h"
#include "shell/statusbar.h"
#include "theme/controls.h"
#include "treemap/treemapview.h"
#include "view/format.h"

#include <QApplication>
#include <QClipboard>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QPushButton>

using namespace Qt::StringLiterals;

namespace {

// Says no at the permission prompt.
struct DecliningLauncher : qtx::HelperLauncher {
    char driveLetter(const std::string &) override { return 'T'; }
    Started start(const qtx::CancelToken &) override
    {
        ++prompts;
        return {nullptr, 0, {qtx::Err::ElevationDeclined, 1223}};
    }
    std::atomic<int> prompts{0};
};

} // namespace

struct PaintCounter : QObject {
    explicit PaintCounter(QWidget *w) { w->installEventFilter(this); }
    bool eventFilter(QObject *, QEvent *e) override
    {
        count += e->type() == QEvent::Paint;
        return false;
    }
    int count = 0;
};

// Three frames, for 100,000 files at once. What a turn costs, and not what other programs take, except on Windows.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr double kLimitMs = 320;
#elif defined(Q_OS_WIN)
constexpr double kLimitMs = 100;
#else
constexpr double kLimitMs = 50; // 20 to 24 on a quick machine, up to 39 on a shared one
#endif

class TestWorkspace : public QObject {
    Q_OBJECT

    std::unique_ptr<Shell> shell_;
    QTemporaryDir data_;
    std::shared_ptr<DecliningLauncher> launcher_;

    MainWindow &window() const { return *shell_->window; }
    Workspace &all() const { return *Workspace::of(window()); }
    Overlay &overlay() const { return all().overlay(); }
    QString at(const QString &name) const { return shell_->at(name); }
    bool has(const QString &name) const { return QFileInfo::exists(at(name)); }
    bool shows(const QString &name) const { return window().view().indexOfName(name) >= 0; }
    void select(const QString &name)
    {
        QTRY_VERIFY2(shows(name), qPrintable(name));
        window().activateWindow(); // without a window manager, nothing does it after a dialog
        QTRY_COMPARE(QApplication::activeWindow(), static_cast<QWidget *>(&window()));
        window().view().setFocus();
        window().view().setCurrent(window().view().indexOfName(name));
        QTRY_COMPARE(window().selectionCount(), 1);
    }
    void press(Qt::Key key, Qt::KeyboardModifiers modifiers = {}) { QTest::keyClick(QApplication::focusWidget() ? QApplication::focusWidget() : window().focusWidget(), key, modifiers); }
    bool settled() { return QTest::qWaitFor([this] { return !all().ops().busy(); }, 5000); }
    QStringList rows() const
    {
        QStringList out;
        for (const auto &row : overlay().list().rows())
            out.append(row.text);
        return out;
    }
    void index()
    {
        window().context().refreshDrives();
        QTRY_VERIFY(!window().context().drives().isEmpty());
        window().context().index().open(toNative(shell_->root));
        QTRY_VERIFY(window().context().volumeState(shell_->root) && window().context().volumeState(shell_->root)->phase == qtx::VolumeState::Ready);
    }

private Q_SLOTS:
    void initTestCase()
    {
        Theme::install(*qApp);
        MainWindow::extend = &Workspace::attach;
        qputenv("XDG_DATA_HOME", data_.path().toUtf8()); // for the trash
    }
    void init()
    {
        launcher_ = std::make_shared<DecliningLauncher>();
        QGuiApplication::clipboard()->clear();
        shell_ = std::make_unique<Shell>(AppContext::Options{.cacheDir = {}, .autoIndex = false, .persist = false, .launcher = launcher_}, true);
        QDir(shell_->root).mkpath(u"docs/old"_s);
        QDir(shell_->root).mkpath(u"target"_s);
        QFile notes(at(u"notes.txt"_s));
        QVERIFY(notes.open(QIODevice::WriteOnly));
        notes.write("the first line");
        notes.close();
        writeFile(at(u"big.bin"_s), 300'000);
        writeFile(at(u"docs/report.txt"_s), 2000);
        writeFile(at(u"docs/old/report 2023.txt"_s), 1000);
        QVERIFY(shell_->open(shell_->root));
        window().activateWindow();
    }
    void cleanup() { shell_.reset(); }

    void copyCutPasteWithKeys()
    {
        select(u"notes.txt"_s);
        press(Qt::Key_C, Qt::ControlModifier);
        QVERIFY(shell_->open(at(u"target"_s)));
        window().page().focusTarget()->setFocus();
        press(Qt::Key_V, Qt::ControlModifier);
        QTRY_VERIFY(has(u"target/notes.txt"_s));
        QTRY_VERIFY(shows(u"notes.txt"_s));
        QTRY_COMPARE(window().selectedPaths(), QStringList(at(u"target/notes.txt"_s)));
        QCOMPARE(window().status().message(), u"Copied 1 item"_s);

        QVERIFY(shell_->open(shell_->root));
        select(u"big.bin"_s);
        press(Qt::Key_X, Qt::ControlModifier);
        QVERIFY(all().ops().isCut(at(u"big.bin"_s)));
        QVERIFY(shell_->open(at(u"target"_s)));
        window().page().focusTarget()->setFocus();
        press(Qt::Key_V, Qt::ControlModifier);
        QTRY_VERIFY(has(u"target/big.bin"_s) && !has(u"big.bin"_s));
        QTRY_VERIFY(shows(u"big.bin"_s));
        QTRY_VERIFY(!CommandRegistry::isEnabled(*window().commands().find(cmd::Paste))); // a cut is pasted once
    }

    void newFolderIsNamedAtOnce()
    {
        press(Qt::Key_N, Qt::ControlModifier | Qt::ShiftModifier);
        QLineEdit *editor = nullptr;
        QTRY_VERIFY((editor = window().view().findChild<QLineEdit *>()) && editor->isVisible());
        QCOMPARE(editor->text(), u"New folder"_s);
        editor->selectAll();
        QTest::keyClicks(editor, u"Plans"_s);
        QTest::keyClick(editor, Qt::Key_Return);
        QTRY_VERIFY(has(u"Plans"_s) && !has(u"New folder"_s));
        QTRY_COMPARE(window().selectedPaths(), QStringList(at(u"Plans"_s)));
    }

    void renameDeleteUndo()
    {
        writeFile(at(u"taken.txt"_s), 1);
        select(u"notes.txt"_s);
        press(Qt::Key_F2);
        QLineEdit *editor = nullptr;
        QTRY_VERIFY((editor = window().view().findChild<QLineEdit *>()) && editor->isVisible());
        editor->selectAll();
        QTest::keyClicks(editor, u"taken.txt"_s);
        QTest::keyClick(editor, Qt::Key_Return);
        QTRY_VERIFY((editor = window().view().findChild<QLineEdit *>()) && editor->isVisible()); // open again, with the reason
        QVERIFY(has(u"notes.txt"_s));
        QCOMPARE(window().page().path(), shell_->root);
        QTest::keyClick(editor, Qt::Key_Escape);

        // Another extension is a question, asked once.
        press(Qt::Key_F2);
        QTRY_VERIFY((editor = window().view().findChild<QLineEdit *>()) && editor->isVisible());
        editor->selectAll();
        QTest::keyClicks(editor, u"notes.md"_s);
        QTest::keyClick(editor, Qt::Key_Return);
        OpDialog *question = nullptr;
        QTRY_VERIFY(question = window().findChild<OpDialog *>());
        QCOMPARE(question->windowTitle(), u"Change the extension from .txt to .md?"_s);
        question->findChild<QPushButton *>(u"reject"_s)->click();
        QTRY_VERIFY(!window().findChild<OpDialog *>());
        QVERIFY(settled() && has(u"notes.txt"_s));

        QVERIFY(shell_->open(shell_->root));
        select(u"notes.txt"_s);
        press(Qt::Key_Delete);
        QTRY_VERIFY(!has(u"notes.txt"_s));
        QTRY_COMPARE(window().status().message(), u"Deleted 1 item"_s);
        QTRY_VERIFY(!shows(u"notes.txt"_s));
        auto *undo = [&]() -> FlatButton * {
            for (FlatButton *b : window().status().findChildren<FlatButton *>()) {
                if (b->isVisible() && b->text() == u"Undo")
                    return b;
            }
            return nullptr;
        }();
        QVERIFY(undo);
        undo->click();
        QTRY_VERIFY(has(u"notes.txt"_s));
        QTRY_COMPARE(window().status().message(), u"Delete undone"_s);
        QTRY_VERIFY(shows(u"notes.txt"_s));
        press(Qt::Key_Y, Qt::ControlModifier);
        QTRY_VERIFY(!has(u"notes.txt"_s));
        QVERIFY(settled());
    }

    void keysInTheSidebarChangeNoFiles()
    {
        select(u"notes.txt"_s);
        window().sidebar().setFocus();
        press(Qt::Key_Delete);
        press(Qt::Key_X, Qt::ControlModifier);
        QTest::qWait(50);
        QVERIFY(has(u"notes.txt"_s) && !all().ops().busy() && !all().ops().isCut(at(u"notes.txt"_s)));
    }

    void dropOnAFolder()
    {
        FileView &view = window().view();
        QTRY_VERIFY(shows(u"target"_s));
        std::unique_ptr<QMimeData> mime(all().ops().mimeFor({at(u"notes.txt"_s)}));
        const QPoint to = view.viewRect(view.indexOfName(u"target"_s)).topLeft() + QPoint(60, 8);
        QDragEnterEvent enter(to, Qt::CopyAction | Qt::MoveAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view.viewport(), &enter);
        QVERIFY(enter.isAccepted());
        QDragMoveEvent move(to, Qt::CopyAction | Qt::MoveAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view.viewport(), &move);
        QDropEvent drop(QPointF(to), Qt::CopyAction | Qt::MoveAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view.viewport(), &drop);
        QTRY_VERIFY(has(u"target/notes.txt"_s));
        QTRY_VERIFY(!has(u"notes.txt"_s)); // the same drive: moved
        QVERIFY(settled());
    }

    void dropOnTheSidebar()
    {
        window().context().refreshDrives();
        Sidebar &bar = window().sidebar();
        QTRY_VERIFY(bar.rowOf(shell_->root) >= 0);
        std::unique_ptr<QMimeData> mime(all().ops().mimeFor({at(u"docs/report.txt"_s)}));
        const QPoint to = bar.viewRect(bar.rowOf(shell_->root)).center();
        QDragEnterEvent enter(to, Qt::CopyAction | Qt::MoveAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(bar.viewport(), &enter);
        QDropEvent drop(QPointF(to), Qt::CopyAction | Qt::MoveAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(bar.viewport(), &drop);
        QCOMPARE(drop.dropAction(), Qt::TargetMoveAction); // the source must not delete the file
        QTRY_VERIFY(has(u"report.txt"_s) && !has(u"docs/report.txt"_s));
        QVERIFY(settled());
    }

    void previewFollowsTheSelection()
    {
        window().commands().run(cmd::Preview);
        QVERIFY(window().isPreviewShown());
        select(u"notes.txt"_s);
        QTRY_COMPARE(all().preview().kind(), PreviewContent::Kind::Text);
        QVERIFY(all().preview().detailsText().contains(u"notes.txt"_s));
        select(u"docs"_s);
        QTRY_VERIFY(all().preview().detailsText().contains(u"docs"_s));
        window().view().selectAll();
        QTRY_VERIFY(all().preview().message().startsWith(u"4 items"_s));

        // Enlarged, arrows go on through the files, and Space closes.
        select(u"big.bin"_s);
        const int sidebarWidth = window().sidebar().width();
        press(Qt::Key_Space);
        QVERIFY(window().isPreviewEnlarged() && all().preview().isEnlarged());
        QTRY_VERIFY(all().preview().width() > 700 && !window().view().isVisible());
        QVERIFY(qAbs(window().sidebar().width() - sidebarWidth) <= 1);
        press(Qt::Key_Down);
        QTRY_COMPARE(window().selectedPaths(), QStringList(at(u"notes.txt"_s)));
        QTRY_COMPARE(all().preview().kind(), PreviewContent::Kind::Text);
        press(Qt::Key_Space);
        QVERIFY(!window().isPreviewEnlarged() && window().view().isVisible() && window().view().hasFocus());
        QTRY_VERIFY(all().preview().width() <= 560);

        // It lets go of a file that is deleted.
        press(Qt::Key_Delete);
        QTRY_VERIFY(!has(u"notes.txt"_s));
        QVERIFY(!all().preview().detailsText().contains(u"notes.txt"_s));
        QVERIFY(settled());
    }

    void mapDrillsIn()
    {
        index();
        window().commands().run(cmd::Map);
        TreemapView &map = all().map();
        QVERIFY(map.isVisible());
        const auto tile = [&](const QString &name) {
            for (int i = 0; map.frame() && i < int(map.frame()->tiles.size()); ++i) {
                if (map.tileText(i).startsWith(name + u','))
                    return i;
            }
            return -1;
        };
        QTRY_VERIFY(tile(u"big.bin"_s) >= 0);
        QCOMPARE(window().selectionCount(), 0);
        map.selectTile(tile(u"docs"_s));
        map.setFocus();
        QTest::keyClick(&map, Qt::Key_Return);
        QVERIFY(shell_->settled(at(u"docs"_s)));
        QVERIFY(window().isMapShown());
        QTRY_VERIFY(tile(u"report.txt"_s) >= 0);
        QCOMPARE(map.folder(), at(u"docs"_s));
        QTest::keyClick(&map, Qt::Key_Backspace);
        QVERIFY(shell_->settled(shell_->root));
        QTRY_VERIFY(tile(u"big.bin"_s) >= 0);

        // Delete works on the tile, and the map forgets it.
        map.selectTile(tile(u"big.bin"_s));
        QTRY_VERIFY(CommandRegistry::isEnabled(*window().commands().find(cmd::Delete)));
        QTest::keyClick(&map, Qt::Key_Delete);
        QTRY_VERIFY(!has(u"big.bin"_s));
        QTRY_VERIFY(map.frame() && tile(u"big.bin"_s) < 0);
        window().setMapShown(false);
        select(u"docs"_s);
        window().commands().run(cmd::ShowInMap);
        QTRY_VERIFY(map.selectedItem() && map.selectedItem()->path == at(u"docs"_s));
    }

    void searchThisFolder()
    {
        // Nothing is indexed, so the folders are read.
        press(Qt::Key_F, Qt::ControlModifier);
        QVERIFY(overlay().isOpen());
        QCOMPARE(QApplication::focusWidget(), &overlay().field());
        QTest::keyClicks(&overlay().field(), u"rep txt"_s);
        QTRY_COMPARE(rows(), (QStringList{u"report.txt"_s, u"report 2023.txt"_s}));
        QTRY_VERIFY(overlay().footer().startsWith(u"2 results in "_s));
        press(Qt::Key_Down);
        press(Qt::Key_Return, Qt::ControlModifier);
        QVERIFY(!overlay().isOpen());
        QVERIFY(shell_->settled(at(u"docs/old"_s)));
        QTRY_COMPARE(window().selectedPaths(), QStringList(at(u"docs/old/report 2023.txt"_s)));
        QVERIFY(window().view().hasFocus());

        press(Qt::Key_F3);
        QCOMPARE(rows(), (QStringList{u"Recent searches"_s, u"rep txt"_s}));
        press(Qt::Key_Return);
        QTRY_COMPARE(rows(), QStringList(u"report 2023.txt"_s));
        overlay().field().setText(u"absent"_s);
        QTRY_COMPARE(overlay().message(), u"Nothing named \"absent\" in old."_s);
        press(Qt::Key_W, Qt::ControlModifier); // belongs to the window, which is covered
        QVERIFY(overlay().isOpen());
        press(Qt::Key_Escape);
        QVERIFY(!overlay().isOpen() && window().view().hasFocus());
    }

    void searchEverywhere()
    {
        window().context().refreshDrives();
        QTRY_VERIFY(!window().context().drives().isEmpty());
        QVERIFY(shell_->open(at(u"target"_s)));
        overlay().open(Overlay::Mode::Search);
        press(Qt::Key_Tab);
        QVERIFY(overlay().isEverywhere());
        QCOMPARE(overlay().notice(), u"Everywhere needs an index of your drives."_s);
        QTest::keyClicks(&overlay().field(), u"old"_s);
        auto *build = overlay().findChild<QPushButton *>();
        QVERIFY(build && build->isVisible());
        build->click();
        QTRY_COMPARE(rows(), QStringList(u"old"_s)); // without typing again
        QCOMPARE(overlay().notice(), QString());
        press(Qt::Key_Return);
        QVERIFY(shell_->settled(at(u"docs/old"_s)));
    }

    void palette()
    {
        index();
        QVERIFY(shell_->open(at(u"target"_s)));
        press(Qt::Key_K, Qt::ControlModifier);
        QVERIFY(rows().contains(u"Commands"_s) && rows().contains(u"New folder"_s));
        QVERIFY(!rows().contains(u"Rename"_s)); // nothing is selected
        QTest::keyClicks(&overlay().field(), u"old"_s);
        QTRY_VERIFY(rows().size() > 1 && rows()[0] == u"Folders" && rows()[1] == u"old"); // from the index
        press(Qt::Key_Return);
        QVERIFY(shell_->settled(at(u"docs/old"_s)));
        press(Qt::Key_K, Qt::ControlModifier);
        QTest::keyClicks(&overlay().field(), u"large grid"_s);
        QCOMPARE(rows(), (QStringList{u"Commands"_s, u"Large grid"_s}));
        QCOMPARE(overlay().list().rows()[1].detail, u"Ctrl+Shift+1"_s);
        press(Qt::Key_Return);
        QCOMPARE(window().view().mode(), FileView::Mode::GridLarge);
        press(Qt::Key_K, Qt::ControlModifier);
        QTest::keyClicks(&overlay().field(), u"t"_s); // folders and commands begin with it
        QTRY_VERIFY(rows().contains(u"Folders"_s) && rows().contains(u"target"_s));
        QCOMPARE(rows().first(), u"Commands"_s);
        press(Qt::Key_Escape);
        overlay().open(Overlay::Mode::Palette);
        overlay().field().setText(u"zzz"_s);
        QCOMPARE(overlay().message(), u"No folder or command matches \"zzz\"."_s);
        QTest::mouseClick(&overlay(), Qt::LeftButton, {}, QPoint(5, 5));
        QVERIFY(!overlay().isOpen());
    }

    void highlightFollowsTyping()
    {
        press(Qt::Key_F, Qt::ControlModifier);
        overlay().field().setText(u"repo"_s);
        QTRY_COMPARE(rows(), (QStringList{u"report.txt"_s, u"report 2023.txt"_s}));
        QTest::qWait(50);
        PaintCounter paints(overlay().list().viewport());
        QTest::keyClick(&overlay().field(), Qt::Key_R); // the same two files match
        QTRY_VERIFY(overlay().footer().startsWith(u"2 results"));
        QTest::qWait(50);
        QVERIFY(paints.count > 0);
    }

    void pasteSelectsEverything()
    {
        all().ops().copy({at(u"notes.txt"_s), at(u"big.bin"_s), at(u"docs"_s)});
        QVERIFY(shell_->open(at(u"target"_s)));
        window().page().focusTarget()->setFocus();
        press(Qt::Key_V, Qt::ControlModifier);
        QTRY_COMPARE(window().selectionCount(), 3);
        QVERIFY(settled());
        QTest::qWait(200);
        QCOMPARE(window().selectionCount(), 3);
        // A rename does not select the old name along with the new one.
        select(u"notes.txt"_s);
        window().view().beginRename(window().view().current());
        auto *edit = window().view().viewport()->findChildren<QLineEdit *>().last();
        edit->setText(u"other.txt"_s);
        QTest::keyClick(edit, Qt::Key_Return);
        QTRY_COMPARE(window().selectedPaths(), QStringList(at(u"target/other.txt"_s)));
    }

    // Every handler of the whole window takes part here, not only the operations.
    void hugeSelectionsNeverStallTheWindow()
    {
#ifdef Q_OS_WIN
        constexpr int kCount = 2'000; // the shell needs milliseconds for each
#else
        constexpr int kCount = 100'000;
#endif
        const QString many = at(u"many"_s);
        QDir().mkpath(many);
        for (int i = 0; i < kCount; ++i) {
            QFile f(many + u"/a file with a name of common length "_s + QString::number(i) + u".txt"_s);
            QVERIFY(f.open(QIODevice::WriteOnly));
        }
        QVERIFY(shell_->open(many));
        window().view().setFocus();
        window().view().selectAll();
        QCOMPARE(window().selectionCount(), kCount);
        const auto timed = [&](const char *what, const std::function<void()> &act, const std::function<bool()> &until) {
            TurnMeter meter;
            act();
            const bool ok = QTest::qWaitFor(until, 60'000);
            QTest::qWait(300); // what follows the operation counts as well
            const double ms = meter.worstMs();
            qInfo("%s %d items: longest turn %.1f ms", what, kCount, ms);
            return ok && ms < kLimitMs;
        };
        const auto idle = [&] { return !all().ops().busy(); };
        QVERIFY(timed("cut", [&] { press(Qt::Key_X, Qt::ControlModifier); }, [&] { return all().ops().isCut(window().view().pathAt(0)); }));
        QVERIFY(timed("recycle", [&] { press(Qt::Key_Delete); }, [&] { return idle() && window().view().count() == 0; }));
        QVERIFY(timed("undo", [&] { press(Qt::Key_Z, Qt::ControlModifier); }, [&] { return idle() && window().selectionCount() == kCount; }));
        // A click wins over names that are still being looked for, and a closed tab ends that.
        auto &page = window().page();
        QStringList names;
        for (int i = 0; i < kCount; ++i)
            names.append(window().view().nameAt(i));
        page.reveal(names);
        window().view().setCurrent(5);
        QTest::qWait(300);
        QCOMPARE(window().selectionCount(), 1);
        window().openInNewTab(shell_->root, false);
        QPointer<FolderPage> gone = &page;
        page.reveal(names);
        window().commands().run(u"closeTab"_s);
        QTRY_VERIFY(!gone);
        QTest::qWait(300);
    }

    void clipboardIsReadOnlyWhenItChanges()
    {
        struct Counting : QMimeData {
            mutable int reads = 0;
            QVariant retrieveData(const QString &type, QMetaType as) const override
            {
                ++reads;
                return QMimeData::retrieveData(type, as);
            }
        };
        auto *mime = new Counting;
        mime->setUrls({QUrl::fromLocalFile(at(u"notes.txt"_s))});
        QGuiApplication::clipboard()->setMimeData(mime);
        QTRY_VERIFY(CommandRegistry::isEnabled(*window().commands().find(cmd::Paste)));
        QTest::qWait(20);
        const int reads = mime->reads;
        for (int i = 0; i < 20; ++i)
            Q_EMIT all().ops().stateChanged();
        QTest::qWait(20);
        QCOMPARE(mime->reads, reads);
    }

    void filteredCount()
    {
        QTRY_COMPARE(window().status().summary(), u"4 items"_s);
#ifndef Q_OS_WIN // there, a dot hides nothing
        writeFile(at(u".hidden"_s), 1);
        window().commands().run(u"refresh");
#endif
        QTest::keyClicks(&window().filterField(), u"t"_s);
        QTRY_COMPARE(window().status().summary(), u"2 of 4 items"_s);
    }

    void fasterIndexIsDeclined()
    {
        QVERIFY(!window().commands().find(u"fastIndex")); // no drive can do it yet
        index();
        QTRY_VERIFY(window().commands().find(u"fastIndex"));
        QVERIFY(window().commands().run(u"fastIndex"));
        OpDialog *question = nullptr; // comes after a worker has looked at the helper
        QTRY_VERIFY((question = window().findChild<OpDialog *>(u"fastIndexQuestion"_s)) && question->isVisible());
        QCOMPARE(launcher_->prompts.load(), 0); // only after the explanation
        question->findChild<QPushButton *>(u"accept"_s)->click();
        QTRY_COMPARE(window().status().message(), u"Permission wasn't given, so only folders you can open will be indexed."_s);
        QCOMPARE(launcher_->prompts.load(), 1);
    }

    void thumbnailsInTheGrid()
    {
        QImage picture(64, 64, QImage::Format_RGB32);
        picture.fill(QColor(10, 200, 30));
        QVERIFY(picture.save(at(u"green.png"_s)));
        QVERIFY(shell_->open(at(u"target"_s)) && shell_->open(shell_->root));
        window().commands().run(u"view.medium");
        QTRY_VERIFY(shows(u"green.png"_s));
        QTRY_COMPARE(window().view().viewport()->grab(window().view().viewRect(window().view().indexOfName(u"green.png"_s))).toImage()
                         .pixelColor(window().view().viewRect(0).width() / 2, 50), QColor(10, 200, 30));
    }

    void undoWaitsForTheRunningOperation()
    {
        QDir(shell_->root).mkdir(u"many"_s);
        for (int i = 0; i < 1000; ++i)
            writeFile(at(u"many/%1"_s.arg(i)), 1);
        all().ops().newFolder(shell_->root);
        QTRY_VERIFY(has(u"New folder"_s));
        QVERIFY(settled());
        const auto undo = [&] { return CommandRegistry::isEnabled(*window().commands().find(cmd::Undo)); };
        QVERIFY(undo());
        all().ops().copy({at(u"many"_s)});
        all().ops().paste(at(u"target"_s));
        QVERIFY(all().ops().busy() && !undo());
        QVERIFY(QTest::qWaitFor([&] { return !all().ops().busy(); }, 20000));
        QVERIFY(undo());
    }

    void closingAsksWhileBusy()
    {
        // Many files, so that the copy is still running when the window is closed.
        QDir(shell_->root).mkdir(u"many"_s);
        for (int i = 0; i < 3000; ++i)
            writeFile(at(u"many/%1"_s.arg(i)), 1);
        all().ops().copy({at(u"many"_s)});
        all().ops().paste(at(u"target"_s));
        QVERIFY(all().ops().busy());
        window().close();
        QVERIFY(shell_->window && window().isVisible());
        QPointer<OpDialog> question = window().findChild<OpDialog *>();
        QVERIFY(question);
        question->findChild<QPushButton *>(u"reject"_s)->click();
        QVERIFY(all().ops().busy());
        window().close(); // asked again, but not answered before the copy is done
        window().close();
        question = nullptr;
        for (auto *d : window().findChildren<OpDialog *>()) {
            if (d->isVisible()) {
                QVERIFY(!question);
                question = d;
            }
        }
        QVERIFY(question);
        QVERIFY(QTest::qWaitFor([&] { return !all().ops().busy(); }, 20000));
        QTRY_VERIFY(!question || !question->isVisible());
        QVERIFY(shell_->window && window().isVisible());
        QVERIFY(has(u"target/many/2999"_s));
    }
};

QTEST_MAIN(TestWorkspace)
#include "tst_workspace.moc"

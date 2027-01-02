#include "shellfixture.h"

#include "integration/workspace.h"
#include "ops/opscontroller.h"
#include "ops/opwidgets.h"
#include "overlay/overlay.h"
#include "core/os.h"
#include "shell/addressbar.h"
#include "treemap/treemapview.h"
#include "shell/sidebar.h"
#include "shell/statusbar.h"
#include "shell/tabstrip.h"
#include "view/format.h"

#include <QClipboard>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalSpy>

#include <atomic>
#include <thread>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

using namespace Qt::StringLiterals;

namespace {

// The longest time the event loop did not come back.
class StallMeter : public QObject {
public:
    StallMeter()
    {
        clock_.start();
        startTimer(1, Qt::PreciseTimer);
    }
    double worst() const { return worst_; }

protected:
    void timerEvent(QTimerEvent *) override
    {
        worst_ = qMax(worst_, double(clock_.nsecsElapsed()) / 1e6);
        clock_.start();
    }

private:
    QElapsedTimer clock_;
    double worst_ = 0;
};

// Takes 5 s for folders called "slow", and ignores cancellation like a dead share does.
AppContext::Lister slowLister(std::atomic<int> *entered, std::atomic<bool> *release)
{
    return [=](std::string path, const qtx::CancelToken &token, const std::function<void(qtx::ListEvent)> &sink) {
        if (path.ends_with(qtx::kSeparator + std::string("slow"))) {
            ++*entered;
            for (int i = 0; i < 500 && !*release; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        qtx::listDirectory(path, token, sink);
    };
}

AppContext::Lister failingLister(qtx::Status status)
{
    return [status](std::string path, const qtx::CancelToken &token, const std::function<void(qtx::ListEvent)> &sink) {
        if (!path.ends_with(qtx::kSeparator + std::string("bad")))
            return qtx::listDirectory(path, token, sink);
        auto listing = std::make_shared<qtx::DirListing>();
        listing->path = path;
        sink({listing, status, true});
    };
}

} // namespace

class TestShell : public QObject {
    Q_OBJECT
private Q_SLOTS:
    void initTestCase() { Theme::install(*qApp); }

    void opensNavigatesAndRemembers()
    {
        Shell s;
        QDir(s.root).mkpath(u"a/b"_s);
        for (int i = 0; i < 100; ++i)
            writeFile(s.at(u"a/f%1"_s.arg(i)), i);
        QVERIFY(s.open(s.at(u"a"_s)));
        FileView &view = s.window->view();
        QCOMPARE(view.count(), 101);
        QTRY_VERIFY(s.window->status().timing().startsWith(u"Opened in "));
        QCOMPARE(s.window->windowTitle(), u"a - QtExplorer"_s);
        view.setCurrent(80);
        const int scroll = view.verticalScrollBar()->value();
        QVERIFY(scroll > 0);
        QVERIFY(s.open(s.at(u"a/b"_s)));
        QVERIFY(s.window->page().showsState());
        QCOMPARE(s.window->page().state().content().title, u"This folder is empty"_s);
        QVERIFY(s.window->commands().run(u"back"));
        QVERIFY(s.settled(s.at(u"a"_s)));
        QCOMPARE(view.current(), 80);
        QCOMPARE(view.verticalScrollBar()->value(), scroll);
        QVERIFY(s.window->commands().run(u"forward"));
        QVERIFY(s.settled(s.at(u"a/b"_s)));
        QVERIFY(s.window->commands().run(u"up"));
        QVERIFY(s.settled(s.at(u"a"_s)));
        QCOMPARE(view.nameAt(view.current()), u"b"_s); // where we came from
        QVERIFY(!CommandRegistry::isEnabled(*s.window->commands().find(u"forward")));
    }

    void eventLoopSurvivesASlowFolder()
    {
        std::atomic<int> entered = 0;
        std::atomic<bool> release = false;
        Shell s(slowLister(&entered, &release));
        QDir(s.root).mkpath(u"slow"_s);
        QDir(s.root).mkpath(u"fast"_s);
        writeFile(s.at(u"slow/stale"_s), 1);
        writeFile(s.at(u"fast/fresh"_s), 1);
        QVERIFY(s.open(s.root));
        QTest::qWait(50);
        QSignalSpy published(&s.window->page().controller(), &TabController::published);
        StallMeter meter;
        s.window->openPath(s.at(u"slow"_s));
        QTRY_COMPARE(entered.load(), 1);
        QCOMPARE(s.window->status().message(), QString()); // nothing before 150 ms
        QCOMPARE(s.window->view().folder(), s.root);       // the old rows stay
        QTRY_COMPARE(s.window->status().message(), u"Opening slow…"_s);
        QTest::keyClick(&s.window->view(), Qt::Key_Down); // still usable
        QVERIFY(s.open(s.at(u"fast"_s)));
        release = true;
        QTest::qWait(150);
        QVERIFY2(meter.worst() < 50, qPrintable(QString::number(meter.worst())));
        for (const auto &call : published)
            QVERIFY(!call[0].value<FolderSnapshot>().view->listing->path.ends_with("slow"));
        QCOMPARE(s.window->view().nameAt(0), u"fresh"_s);
    }

    // 200,000 files that arrive in parts: shown, scrolled, selected, sorted and read again.
    void hugeFolderKeepsTheWindowAlive()
    {
        auto full = std::make_shared<qtx::DirListing>();
        for (uint32_t i = 0; i < 200000; ++i) {
            const std::string name = "IMG_" + std::to_string(i * 7919u % 1000003u) + ".jpg";
            full->entries.push_back({i, i, i + 1, 1700000000000 + i, 0, uint32_t(full->names.size()), uint16_t(name.size()), 0});
            full->names += name;
        }
        Shell s([full](std::string path, const qtx::CancelToken &, const std::function<void(qtx::ListEvent)> &sink) {
            for (const size_t n : {2000, 60000, 200000}) {
                auto part = std::make_shared<qtx::DirListing>(*full);
                part->path = path;
                part->entries.resize(n);
                part->complete = n == full->entries.size();
                sink({part, {}, part->complete});
            }
        });
        s.window->show();
        s.window->openPath(s.root);
        QTest::qWait(30); // fonts and the first frame
        StallMeter meter;
        QVERIFY(s.settled(s.root));
        QCOMPARE(s.window->view().count(), 200000);
        s.window->commands().run(u"selectAll");
        QTest::qWait(20);
        QVERIFY(s.window->status().summary().startsWith(formatCount(200000) + u" of "_s));
        s.window->commands().run(u"sort.size");
        QTRY_COMPARE(s.window->view().nameAt(199999), toQString(full->name(0)));
        QCOMPARE(s.window->selectionCount(), 200000);
        QSignalSpy finished(&s.window->page().controller(), &TabController::finished);
        s.window->commands().run(u"refresh");
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(s.window->selectionCount(), 200000);
#ifndef __SANITIZE_ADDRESS__
        QVERIFY2(meter.worst() < 50, qPrintable(QString::number(meter.worst())));
#endif
        qInfo("longest stall %.1f ms", meter.worst());
    }

    void openingCanBeCancelled()
    {
        std::atomic<int> entered = 0;
        std::atomic<bool> release = false;
        Shell s(slowLister(&entered, &release));
        QDir(s.root).mkpath(u"slow"_s);
        QVERIFY(s.open(s.root));
        s.window->openPath(s.at(u"slow"_s));
        QTRY_COMPARE(entered.load(), 1);
        QCOMPARE(s.window->addressBar().path(), s.at(u"slow"_s));
        s.window->view().setFocus();
        s.window->view().clearSelection();
        QTest::keyClick(&s.window->view(), Qt::Key_Escape);
        QVERIFY(!s.window->page().controller().isOpening());
        QCOMPARE(s.window->addressBar().path(), s.root);
        release = true;
        // The old folder is watched again.
        QTRY_VERIFY(s.window->page().controller().isWatching());
        writeFile(s.at(u"new"_s), 1);
        QTRY_COMPARE_WITH_TIMEOUT(s.window->view().count(), 2, 1000);
    }

    void followsOutsideChanges()
    {
        Shell s;
        QDir(s.root).mkpath(u"parent/gone"_s);
        writeFile(s.at(u"parent/gone/one"_s), 1);
        QVERIFY(s.open(s.at(u"parent/gone"_s)));
        QTRY_VERIFY(s.window->page().controller().isWatching());
        writeFile(s.at(u"parent/gone/two"_s), 1);
        QTRY_COMPARE_WITH_TIMEOUT(s.window->view().count(), 2, 1000);
        QDir(s.at(u"parent"_s)).removeRecursively();
        QTRY_VERIFY(s.window->page().showsState());
        QTRY_COMPARE(s.window->page().state().content().title, u"gone isn't there any more"_s);
        QCOMPARE(s.window->page().state().content().body, u"It may have been moved, renamed or deleted."_s);
        QCOMPARE(s.window->page().state().content().actions.at(0).text, u"Go to nearest folder"_s);
        s.window->page().state().content().actions.at(0).run();
        QVERIFY(s.settled(s.root));
    }

    void aFolderThatIsMadeAgainIsWatched()
    {
        Shell s;
        QDir(s.root).mkdir(u"again"_s);
        QVERIFY(s.open(s.at(u"again"_s)));
        QTRY_VERIFY(s.window->page().controller().isWatching());
        QSignalSpy read(&s.window->page().controller(), &TabController::finished);
        QDir(s.root).rmdir(u"again"_s);
        QDir(s.root).mkdir(u"again"_s);
        QTRY_VERIFY(read.count() > 0);
        QTRY_VERIFY(s.window->page().controller().isWatching());
        QTest::qWait(300); // what the change itself set off is over
        writeFile(s.at(u"again/one"_s), 1);
        QTRY_COMPARE_WITH_TIMEOUT(s.window->view().count(), 1, 2000);
    }

    void aFolderThatIsGoneDoesNotComeBack()
    {
        Shell s;
        QDir(s.root).mkdir(u"gone"_s);
        writeFile(s.at(u"gone/one"_s), 1);
        QVERIFY(s.open(s.at(u"gone"_s)));
        QTRY_VERIFY(s.window->page().controller().isWatching());
        TabController &c = s.window->page().controller();
        QTest::qWait(50);
        QDir(s.at(u"gone"_s)).removeRecursively();
        c.refresh();
        QThread::msleep(150); // the failure is waiting to be delivered
        qtx::ViewSpec spec = c.spec();
        spec.descending = true;
        c.setSpec(spec); // sorts the old files on a worker
        QThread::msleep(100);
        QTRY_VERIFY(s.window->page().showsState());
        QTest::qWait(50);
        QVERIFY(!c.snapshot().view);
        QVERIFY(s.window->page().showsState());
        QCOMPARE(s.window->view().count(), 0);
    }

    void failures_data()
    {
        QTest::addColumn<int>("error");
        QTest::addColumn<QString>("title");
        QTest::addColumn<QStringList>("actions");
        QTest::newRow("denied") << int(qtx::Err::AccessDenied) << u"You don't have access to bad"_s << QStringList{u"Go back"_s, u"Try again"_s};
        QTest::newRow("missing") << int(qtx::Err::NotFound) << u"bad isn't there any more"_s << QStringList{u"Go to nearest folder"_s};
        QTest::newRow("offline") << int(qtx::Err::Offline) << u"Can't reach bad"_s << QStringList{u"Try again"_s, u"Go back"_s};
        QTest::newRow("other") << int(qtx::Err::Io) << u"Couldn't open bad"_s << QStringList{u"Try again"_s};
    }
    void failures()
    {
        QFETCH(int, error);
        QFETCH(QString, title);
        QFETCH(QStringList, actions);
        Shell s(failingLister({qtx::Err(error), 5}));
        QDir(s.root).mkpath(u"bad"_s);
        QVERIFY(s.open(s.root));
        QVERIFY(s.open(s.at(u"bad"_s)));
        const StatePanel::Content &content = s.window->page().state().content();
        QCOMPARE(content.title, title);
        QStringList texts;
        for (const auto &a : content.actions)
            texts.append(a.text);
        QCOMPARE(texts, actions);
        if (error == int(qtx::Err::Io))
            QVERIFY(content.body.endsWith(u"(code 5)"));
        QCOMPARE(s.window->currentFolder(), QString());
        QVERIFY(s.window->commands().run(u"back"));
        QVERIFY(s.settled(s.root));
        QVERIFY(!s.window->page().showsState());
    }

    void hiddenItemsAndFilter()
    {
        Shell s;
        QDir(s.root).mkpath(u"h"_s);
        writeFile(s.at(u"h/.one"_s), 1);
#ifdef Q_OS_WIN // there, a mark hides a file, not its name
        QVERIFY(::SetFileAttributesW(reinterpret_cast<const wchar_t *>(s.at(u"h/.one"_s).utf16()), FILE_ATTRIBUTE_HIDDEN));
#endif
        QVERIFY(s.open(s.at(u"h"_s)));
        QCOMPARE(s.window->page().state().content().title, u"Only hidden items here"_s);
        auto *show = s.window->page().findChild<QPushButton *>();
        QVERIFY(show);
        QCOMPARE(show->text(), u"Show hidden items"_s);
        QTest::mouseClick(show, Qt::LeftButton);
        QTRY_VERIFY(!s.window->page().showsState());
        QTRY_VERIFY(s.window->commands().find(u"showHidden")->checked());

        for (const char *name : {"Report.txt", "report 2.txt", "other"})
            writeFile(s.root + u'/' + QLatin1StringView(name), 1);
        QVERIFY(s.open(s.root));
        QVERIFY(s.window->commands().run(u"filter"));
        QCOMPARE(s.window->focusWidget(), &s.window->filterField());
        QTest::keyClicks(&s.window->filterField(), u"REPORT"_s);
        QTRY_COMPARE(s.window->view().count(), 2);
        QTest::keyClicks(&s.window->filterField(), u"zz"_s);
        QTRY_VERIFY(s.window->page().showsState());
        s.window->page().state().content().actions.at(0).run();
        QTRY_COMPARE(s.window->view().count(), 4);
        // Leaving the folder drops the filter.
        QTest::keyClicks(&s.window->filterField(), u"rep"_s);
        QTRY_COMPARE(s.window->view().count(), 2);
        QVERIFY(s.open(s.at(u"h"_s)));
        QCOMPARE(s.window->filterField().text(), QString());
        QCOMPARE(s.window->view().count(), 1);
    }

    void tabs()
    {
        Shell s;
        QDir(s.root).mkpath(u"x/src"_s);
        QDir(s.root).mkpath(u"y/src"_s);
        QVERIFY(s.open(s.at(u"x/src"_s)));
        s.window->openInNewTab(s.at(u"y/src"_s), true);
        QVERIFY(s.settled(s.at(u"y/src"_s)));
        QCOMPARE(s.window->tabStrip().title(0), u"src (x)"_s);
        QCOMPARE(s.window->tabStrip().title(1), u"src (y)"_s);
        QTest::keyClick(s.window.data(), Qt::Key_1, Qt::ControlModifier);
        QCOMPARE(s.window->tabStrip().current(), 0);
        QCOMPARE(s.window->addressBar().path(), s.at(u"x/src"_s));
        s.window->openInNewTab(s.at(u"y"_s), true);
        QVERIFY(s.settled(s.at(u"y"_s)));
        QTest::keyClick(s.window.data(), Qt::Key_1, Qt::ControlModifier);
        QCOMPARE(s.window->windowTitle(), u"src - QtExplorer"_s);
        QTest::keyClick(s.window.data(), Qt::Key_Tab, Qt::ControlModifier);
        QCOMPARE(s.window->windowTitle(), u"y - QtExplorer"_s);
        QTest::keyClick(s.window.data(), Qt::Key_W, Qt::ControlModifier);
        QTest::keyClick(s.window.data(), Qt::Key_1, Qt::ControlModifier);
        QTest::keyClick(s.window.data(), Qt::Key_W, Qt::ControlModifier);
        QCOMPARE(s.window->tabStrip().count(), 1);
        QCOMPARE(s.window->tabStrip().title(0), u"src"_s);
        QTest::keyClick(s.window.data(), Qt::Key_T, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(s.window->tabStrip().count(), 2);
        QCOMPARE(s.window->addressBar().path(), s.at(u"x/src"_s));
        s.window->commands().run(u"closeTab");
        s.window->commands().run(u"closeTab"); // the last one closes the window
        QTRY_VERIFY(!s.window);
    }

    void manyTabsLeaveTheNewTabButtonFree()
    {
        TabStrip strip;
        strip.resize(600, strip.sizeHint().height());
        for (int i = 0; i < 20; ++i)
            strip.insert(i, u"tab %1"_s.arg(i), {});
        strip.show();
        const QRect plus = [&] {
            for (auto *b : strip.findChildren<QAbstractButton *>()) {
                if (b->accessibleName() == u"New tab")
                    return b->geometry();
            }
            return QRect();
        }();
        QVERIFY(plus.isValid());
        for (const int at : {0, 7, 19}) {
            strip.setCurrent(at);
            for (auto *b : strip.findChildren<QAbstractButton *>()) {
                if (b->text().startsWith(u"tab"))
                    QVERIFY2(!b->visibleRegion().translated(b->mapTo(&strip, QPoint())).intersects(plus.adjusted(-3, 0, 3, 0)), qPrintable(b->text()));
            }
        }
    }

    void mountPointsAreNotLinks()
    {
#ifdef Q_OS_LINUX
        Shell s;
        QDir().mkdir(s.at(u"real"_s));
        QVERIFY(QFile::link(s.at(u"real"_s), s.at(u"link"_s)));
        QVERIFY(s.open(s.root));
        QVERIFY(s.window->view().accessibleText(s.window->view().indexOfName(u"link"_s)).contains(u"Folder link"));
        QVERIFY(s.open(u"/"_s));
        QVERIFY(s.window->view().indexOfName(u"proc"_s) >= 0);
        QVERIFY(s.window->view().accessibleText(s.window->view().indexOfName(u"proc"_s)).contains(u"Mounted folder"));
#endif
    }

    void focusFollowsWhatIsOnScreen()
    {
        std::atomic<int> entered = 0;
        std::atomic<bool> release = false;
        Shell s(slowLister(&entered, &release));
        QDir(s.root).mkpath(u"slow"_s);
        writeFile(s.at(u"one"_s), 1);
        QVERIFY(s.open(s.root));
        MainWindow &w = *s.window;
        w.activateWindow();
        QTRY_COMPARE(QApplication::activeWindow(), static_cast<QWidget *>(&w));
        w.view().setFocus();
        w.openPath(s.at(u"slow"_s));
        QAbstractButton *cancel = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            for (auto *b : w.status().findChildren<QAbstractButton *>()) {
                if (b->isVisible() && b->text() == u"Cancel")
                    cancel = b;
            }
            return cancel != nullptr;
        }(), 4000);
        cancel->setFocus(Qt::TabFocusReason);
        cancel->click();
        QVERIFY(w.view().hasFocus());
        release = true;
        // F6 reaches the button that an empty result offers.
        w.view().setFocus();
        QTest::keyClicks(&w.filterField(), u"nothing"_s);
        QTRY_VERIFY(w.page().showsState());
        w.sidebar().setFocus();
        QTest::keyClick(&w.sidebar(), Qt::Key_F6);
        auto *button = qobject_cast<QPushButton *>(w.focusWidget());
        QVERIFY(button && button->text() == u"Clear filter");
        button->click();
        QTRY_VERIFY(w.view().hasFocus());
        // In the sidebar, F6 lands on a row.
        s.context->refreshDrives();
        QTRY_VERIFY(!s.context->drives().isEmpty());
        w.commands().run(u"previousRegion");
        QVERIFY(w.sidebar().hasFocus());
        QVERIFY(w.sidebar().current() >= 0 && !w.sidebar().pathAt(w.sidebar().current()).isEmpty());
    }

    void addressEditing()
    {
        Shell s;
        QDir(s.root).mkpath(u"alpha one"_s);
        QDir(s.root).mkpath(u"alpha two"_s);
        writeFile(s.at(u"alpha.txt"_s), 1);
        QVERIFY(s.open(s.root));
        QTest::keyClick(s.window.data(), Qt::Key_L, Qt::ControlModifier);
        AddressBar &bar = s.window->addressBar();
        QVERIFY(bar.isEditing());
        QCOMPARE(bar.field()->selectedText(), s.root);
        QTest::keyClicks(bar.field(), s.at(u"ALPHA"_s));
        QTRY_COMPARE(bar.suggestions(), (QStringList{s.at(u"alpha one"_s), s.at(u"alpha two"_s)})); // folders only
        QTest::keyClick(bar.field(), Qt::Key_Down);
        QTest::keyClick(bar.field(), Qt::Key_Down);
        QTest::keyClick(bar.field(), Qt::Key_Tab);
        QCOMPARE(bar.field()->text(), s.at(u"alpha two/"_s));
        QTest::keyClicks(bar.field(), u"nope"_s);
        QTest::keyClick(bar.field(), Qt::Key_Return);
        QTRY_COMPARE(bar.error(), u"No folder or file at this path."_s);
        QVERIFY(bar.field()->text().endsWith(u"nope"));
        bar.field()->setText(u"\"alpha one\""_s);
        QTest::keyClick(bar.field(), Qt::Key_Return);
        QVERIFY(s.settled(s.at(u"alpha one"_s)));
        QVERIFY(!bar.isEditing());
        s.window->commands().run(u"editAddress");
        QTest::keyClick(bar.field(), Qt::Key_Escape);
        QVERIFY(!bar.isEditing());
        QCOMPARE(bar.path(), s.at(u"alpha one"_s));

        qputenv("QTX_TEST_DIR", "/from/env");
        QCOMPARE(AddressBar::expand(u"%QTX_TEST_DIR%/x"_s, u"/"_s), QDir::toNativeSeparators(u"/from/env/x"_s));
        QCOMPARE(AddressBar::expand(u"%NOT_SET_AT_ALL%"_s, u"/b"_s), QDir::toNativeSeparators(u"/b/%NOT_SET_AT_ALL%"_s));
        QCOMPARE(AddressBar::expand(u"~"_s, u"/"_s), QDir::toNativeSeparators(QDir::homePath()));
        QCOMPARE(AddressBar::expand(u"../c"_s, u"/a/b"_s), QDir::toNativeSeparators(u"/a/c"_s));
    }

    void sidebarTree()
    {
        std::atomic<int> entered = 0;
        std::atomic<bool> release = true;
        Shell s(slowLister(&entered, &release));
        QDir(s.root).mkpath(u"child/grandchild"_s);
        writeFile(s.at(u"file"_s), 1);
        QSignalSpy drives(s.context.get(), &AppContext::drivesChanged);
        s.context->refreshDrives();
        QTRY_VERIFY(drives.count() > 0);
        QVERIFY(s.open(s.root));
        Sidebar &bar = s.window->sidebar();
        // Down from the drive that holds the folder.
        QString at = s.context->volumeOf(s.root);
        QVERIFY(!at.isEmpty());
        QStringList steps;
        for (QString p = s.root; p != at; p = parentOf(p))
            steps.prepend(p);
        s.window->commands().run(u"showHidden"); // the temporary path may contain hidden folders
        // On Windows the path leads through the home folder, which is also a place above the
        // drives, and a place does not open.
        const auto inTree = [&](const QString &path) {
            for (int i = 0; i < bar.count(); ++i) {
                if (bar.isExpandable(i) && bar.pathAt(i) == path)
                    return i;
            }
            return -1;
        };
        bar.setExpanded(inTree(at), true);
        for (const QString &step : std::as_const(steps)) {
            QTRY_VERIFY2(inTree(step) >= 0, qPrintable(step));
            bar.setExpanded(inTree(step), true);
        }
        // A folder that is also pinned: what is current in the tree stays in the tree.
        QTRY_VERIFY(inTree(s.at(u"child"_s)) >= 0);
        bar.pin(s.at(u"child"_s));
        QVERIFY(bar.rowOf(s.at(u"child"_s)) < inTree(s.at(u"child"_s)));
        bar.setCurrent(inTree(s.at(u"child"_s)));
        bar.setExpanded(bar.current(), true);
        QTRY_VERIFY(inTree(s.at(u"child/grandchild"_s)) >= 0);
        QCOMPARE(bar.current(), inTree(s.at(u"child"_s)));
        bar.setExpanded(bar.current(), false);
        bar.unpin(s.at(u"child"_s));
        QTRY_VERIFY(bar.rowOf(s.at(u"child"_s)) >= 0);
        QCOMPARE(bar.rowOf(s.at(u"file"_s)), -1);
        s.window->commands().run(u"sidebarFiles");
        QVERIFY(bar.rowOf(s.at(u"file"_s)) >= 0);
        // A new folder shows up because the list on the right read it.
        QTRY_VERIFY(s.window->page().controller().isWatching());
        QDir(s.root).mkdir(u"later"_s);
        QTRY_VERIFY(bar.rowOf(s.at(u"later"_s)) >= 0);
        QTest::mouseClick(bar.viewport(), Qt::LeftButton, {}, [&] {
            bar.scrollTo(bar.rowOf(s.at(u"child"_s)));
            // On the name: this deep in the tree the middle may be the arrow or left of it.
            const QRect r = bar.viewRect(bar.rowOf(s.at(u"child"_s)));
            return QPoint(r.right() - 12, r.center().y());
        }());
        QVERIFY(s.settled(s.at(u"child"_s)));
        bar.setFocus();
        QTest::keyClick(&bar, Qt::Key_Right);
        QTRY_VERIFY(bar.rowOf(s.at(u"child/grandchild"_s)) >= 0);
        QTest::keyClick(&bar, Qt::Key_Left);
        QCOMPARE(bar.rowOf(s.at(u"child/grandchild"_s)), -1);
    }

    void sidebarKeepsTheCurrentFolderWhenTheTreeChanges()
    {
        Shell s(AppContext::Options{.cacheDir = {}, .autoIndex = false, .persist = false}, true);
        for (const char *name : {"a", "b", "c", "d"})
            QDir(s.root).mkdir(QString::fromLatin1(name));
        QVERIFY(s.open(s.root));
        s.context->refreshDrives();
        Sidebar &bar = s.window->sidebar();
        QTRY_VERIFY(bar.rowOf(s.root) >= 0);
        bar.setExpanded(bar.rowOf(s.root), true);
        QTRY_VERIFY(bar.rowOf(s.at(u"d"_s)) >= 0);
        QTRY_VERIFY(s.window->page().controller().isWatching());
        bar.setCurrent(bar.rowOf(s.at(u"c"_s)));
        QDir(s.root).rmdir(u"a"_s);
        QTRY_COMPARE(bar.rowOf(s.at(u"a"_s)), -1);
        QCOMPARE(bar.pathAt(bar.current()), s.at(u"c"_s));
        bar.setCurrent(bar.rowOf(s.at(u"d"_s))); // the last one: its old row does not exist afterwards
        QDir(s.root).rmdir(u"b"_s);
        QTRY_COMPARE(bar.rowOf(s.at(u"b"_s)), -1);
        QCOMPARE(bar.pathAt(bar.current()), s.at(u"d"_s));
        bar.setExpanded(bar.rowOf(s.root), false); // takes the current row away
        QCOMPARE(bar.pathAt(bar.current()), s.root);
    }

    void slowTreeAndCompletionDoNotBlock()
    {
        std::atomic<int> entered = 0;
        std::atomic<bool> release = false;
        Shell s(slowLister(&entered, &release));
        QDir(s.root).mkpath(u"slow/x"_s);
        QVERIFY(s.open(s.root));
        QTest::qWait(50);
        StallMeter meter;
        s.window->addressBar().edit();
        QTest::keyClicks(s.window->addressBar().field(), s.at(u"slow/"_s));
        QTRY_VERIFY(entered >= 1);
        QTest::qWait(100);
        QTest::keyClick(s.window->addressBar().field(), Qt::Key_Escape);
        QVERIFY2(meter.worst() < 50, qPrintable(QString::number(meter.worst())));
        release = true;
    }

    // Criterion 5: every command does something, and none is enabled without a reason.
    void everyCommandWorks()
    {
        // With everything attached that the program has.
        MainWindow::extend = &Workspace::attach;
        const auto reset = qScopeGuard([] { MainWindow::extend = {}; });
        Shell s({.cacheDir = {}, .autoIndex = false, .persist = false}, true);
        qputenv("XDG_DATA_HOME", s.dir.path().toUtf8()); // for the trash
        Workspace &all = *Workspace::of(*s.window);
        QDir(s.root).mkpath(u"one/two"_s);
        writeFile(s.at(u"one/file.txt"_s), 10);
        s.context->refreshDrives();
        QTRY_VERIFY(!s.context->drives().isEmpty());
        MainWindow &w = *s.window;
        QHash<QString, std::function<bool()>> effect; // true once the command has had its effect
        QHash<QString, std::function<void()>> before;
        const auto path = [&] { return w.page().controller().path(); };
        const QString one = s.at(u"one"_s);
        const auto clipboard = [] { return QGuiApplication::clipboard()->text(); };

        effect[u"back"_s] = effect[u"up"_s] = [&] { return path() == s.root; };
        effect[u"forward"_s] = [&] { return path() == s.at(u"one/two"_s); };
        before[u"up"_s] = [&] { s.open(one); };
        before[u"back"_s] = [&] { s.open(s.root); s.open(one); };
        int reads = 0;
        before[u"refresh"_s] = [&] { connect(&w.page().controller(), &TabController::finished, &w, [&] { ++reads; }); };
        effect[u"refresh"_s] = [&] { return reads > 0; };
        effect[u"home"_s] = [&] { return path() == s.context->places().first().path; };
        effect[u"editAddress"_s] = [&] { return w.addressBar().isEditing(); };
        effect[u"filter"_s] = [&] { return w.focusWidget() == &w.filterField(); };
        effect[u"open"_s] = [&] { return path() == s.at(u"one/two"_s); };
        effect[u"openTab"_s] = [&] { return w.tabStrip().count() == 2; };
        effect[u"copyPath"_s] = [&] { return clipboard() == s.at(u"one/two"_s); };
        effect[u"pin"_s] = [&] { return w.sidebar().isPinned(s.at(u"one/two"_s)); };
        before[u"unpin"_s] = [&] { w.sidebar().pin(s.at(u"one/two"_s)); };
        effect[u"unpin"_s] = [&] { return !w.sidebar().isPinned(s.at(u"one/two"_s)); };
        effect[u"selectAll"_s] = [&] { return w.selectionCount() == 2; };
        effect[u"clearSelection"_s] = [&] { return w.selectionCount() == 0; };
        effect[u"newTab"_s] = [&] { return w.tabStrip().count() == 2 && w.tabStrip().current() == 1; };
        const auto twoTabs = [&] { w.openInNewTab(s.root); };
        before[u"closeTab"_s] = twoTabs;
        effect[u"closeTab"_s] = [&] { return w.tabStrip().count() == 1; };
        before[u"reopenTab"_s] = [&] { twoTabs(); w.commands().run(u"closeTab"); };
        effect[u"reopenTab"_s] = [&] { return w.tabStrip().count() == 2; };
        before[u"nextTab"_s] = before[u"previousTab"_s] = before[u"tab2"_s] = before[u"tab9"_s] = twoTabs;
        effect[u"nextTab"_s] = effect[u"previousTab"_s] = effect[u"tab2"_s] = effect[u"tab9"_s] = [&] { return w.tabStrip().current() == 1; };
        before[u"tab1"_s] = [&] { w.openInNewTab(s.root, true); };
        effect[u"tab1"_s] = [&] { return w.tabStrip().current() == 0; };
        for (int i = 3; i <= 8; ++i) {
            const QString id = u"tab%1"_s.arg(i);
            before[id] = [&, i] { while (w.tabStrip().count() < i) w.openInNewTab(s.root); };
            effect[id] = [&, i] { return w.tabStrip().current() == i - 1; };
        }
        effect[u"newWindow"_s] = [&] {
            for (QWidget *other : QApplication::topLevelWidgets()) {
                if (qobject_cast<MainWindow *>(other) && other != &w && other->isVisible())
                    return delete other, true;
            }
            return false;
        };
        effect[u"fullScreen"_s] = [&] { return w.isFullScreen(); };
        effect[u"nextRegion"_s] = effect[u"previousRegion"_s] = [&] { return w.focusWidget() && w.focusWidget() != &w.view(); };
        effect[u"rescanIndex"_s] = [] { return false; }; // disabled: nothing is indexed here
        effect[u"clearCache"_s] = [&] { return w.status().message() == u"Index cache cleared"_s; };
        effect[u"shortcuts"_s] = [&] { auto *d = w.findChild<QWidget *>(u"shortcutList"_s); return d && d->isVisible() && d->close(); };
        const auto mode = [&](FileView::Mode m) { return [&w, m] { return w.view().mode() == m; }; };
        before[u"view.details"_s] = [&] { w.commands().run(u"view.list"); };
        effect[u"view.details"_s] = mode(FileView::Mode::Details);
        effect[u"view.list"_s] = mode(FileView::Mode::List);
        effect[u"view.small"_s] = mode(FileView::Mode::GridSmall);
        effect[u"view.medium"_s] = mode(FileView::Mode::GridMedium);
        effect[u"view.large"_s] = mode(FileView::Mode::GridLarge);
        const auto sorted = [&](qtx::SortKey k) { return [&w, k] { return w.view().snapshot().view && w.view().snapshot().view->spec.key == k; }; };
        before[u"sort.name"_s] = [&] { w.commands().run(u"sort.type"); QVERIFY(QTest::qWaitFor(sorted(qtx::SortKey::Type), 2000)); };
        effect[u"sort.name"_s] = sorted(qtx::SortKey::Name);
        effect[u"sort.modified"_s] = sorted(qtx::SortKey::Modified);
        effect[u"sort.type"_s] = sorted(qtx::SortKey::Type);
        effect[u"sort.size"_s] = sorted(qtx::SortKey::Size);
        effect[u"sort.created"_s] = sorted(qtx::SortKey::Created);
        before[u"sort.descending"_s] = [&] { w.commands().run(u"sort.name"); QVERIFY(QTest::qWaitFor([&] { return sorted(qtx::SortKey::Name)() && !w.view().snapshot().view->spec.descending; }, 2000)); };
        effect[u"sort.descending"_s] = [&] { return w.view().snapshot().view && w.view().snapshot().view->spec.descending; };
        effect[u"showHidden"_s] = [&] { return w.view().snapshot().view && w.view().snapshot().view->spec.showHidden; };
        effect[u"sidebar"_s] = [&] { return !w.sidebar().isVisible(); };
        effect[u"sidebarFiles"_s] = [&] { return s.context->settings.sidebarFiles; };
        effect[u"theme.system"_s] = [] { return Theme::instance().mode() == Theme::Mode::System; };
        effect[u"theme.light"_s] = [] { return Theme::instance().mode() == Theme::Mode::Light; };
        effect[u"theme.dark"_s] = [] { return Theme::instance().mode() == Theme::Mode::Dark; };
        effect[u"terminal"_s] = {}; // would start a program
#ifdef Q_OS_WIN
        effect[u"openWith"_s] = {}; // would open a dialog of Windows
        effect[u"properties"_s] = [] {
            const HWND sheet = FindWindowW(nullptr, L"two Properties");
            return sheet && PostMessageW(sheet, WM_CLOSE, 0, 0);
        };
#endif

        const QString two = s.at(u"one/two"_s);
        const auto exists = [&](const QString &name) { return QFileInfo::exists(one + name); };
        const auto operated = [&] { return QTest::qWaitFor([&] { return !all.ops().busy(); }, 3000); };
        effect[u"newFolder"_s] = [&] { return exists(u"/New folder"_s); };
        effect[u"cut"_s] = [&] { return all.ops().isCut(two); };
        before[u"copy"_s] = [&] { QGuiApplication::clipboard()->clear(); };
        effect[u"copy"_s] = [&] { return all.ops().canPaste() && !all.ops().isCut(two); };
        before[u"paste"_s] = before[u"pasteInto"_s] = [&] { all.ops().copy({s.at(u"one/file.txt"_s)}); };
        effect[u"paste"_s] = [&] { return exists(u"/file (2).txt"_s); };
        effect[u"pasteInto"_s] = [&] { return exists(u"/two/file.txt"_s); };
        effect[u"rename"_s] = [&] { auto *e = w.view().findChild<QLineEdit *>(); return e && e->isVisible(); };
        effect[u"delete"_s] = [&] { return !exists(u"/two"_s); };
        effect[u"deleteForever"_s] = [&] {
            if (auto *question = w.findChild<OpDialog *>())
                question->findChild<QPushButton *>(u"accept"_s)->click();
            return !exists(u"/two"_s);
        };
        before[u"undo"_s] = [&] { all.ops().newFolder(one); QVERIFY(operated() && exists(u"/New folder"_s)); };
        effect[u"undo"_s] = [&] { return !exists(u"/New folder"_s); };
        before[u"redo"_s] = [&] { before[u"undo"_s](); all.ops().undo(); QVERIFY(operated()); };
        effect[u"redo"_s] = [&] { return exists(u"/New folder"_s); };
        effect[u"map"_s] = [&] { return w.isMapShown(); };
        effect[u"showInMap"_s] = [&] { return w.isMapShown() && all.map().selectedPath() == two; };
        effect[u"preview"_s] = [&] { return w.isPreviewShown(); };
        effect[u"enlargePreview"_s] = [&] { return w.isPreviewEnlarged(); };
        effect[u"search"_s] = [&] { return all.overlay().isOpen() && all.overlay().mode() == Overlay::Mode::Search; };
        effect[u"palette"_s] = [&] { return all.overlay().isOpen() && all.overlay().mode() == Overlay::Mode::Palette; };

        QVERIFY(s.open(one));
        QStringList ids;
        for (const Command &c : w.commands().all())
            ids.append(c.id);
        for (const QString &id : std::as_const(ids)) {
            // The same starting point for each: one tab, two visited folders, a folder selected.
            while (w.tabStrip().count() > 1)
                w.commands().run(u"closeTab");
            w.setWindowState(Qt::WindowNoState);
            all.overlay().close();
            w.setPreviewEnlarged(false);
            w.setMapShown(false);
            for (const QFileInfo &made : QDir(one).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot)) {
                if (made.fileName() != u"two" && made.fileName() != u"file.txt")
                    made.isDir() ? QDir(made.filePath()).removeRecursively() : QFile::remove(made.filePath());
            }
            QDir(one).mkdir(u"two"_s);
            QFile::remove(s.at(u"one/two/file.txt"_s));
            w.addressBar().edit();
            QTest::keyClick(w.addressBar().field(), Qt::Key_Escape);
            Theme::instance().setMode(Theme::Mode::Light);
            if (id == u"theme.light")
                Theme::instance().setMode(Theme::Mode::Dark);
            QVERIFY(s.open(s.root) && s.open(s.at(u"one/two"_s)) && s.open(one));
            QVERIFY(w.view().indexOfName(u"two"_s) >= 0);
            w.view().setCurrent(w.view().indexOfName(u"two"_s));
            w.view().setFocus();
            if (const auto prepare = before.value(id))
                prepare();
            if (id == u"forward")
                QVERIFY(s.open(s.root) && s.open(s.at(u"one/two"_s)) && w.commands().run(u"back") && s.settled(s.root));
            QVERIFY2(effect.contains(id), qPrintable(u"no expectation for "_s + id));
            if (!effect[id])
                continue;
            const Command *command = w.commands().find(id);
            QVERIFY(!command->text.isEmpty());
            if (id == u"rescanIndex") {
                QVERIFY(!CommandRegistry::isEnabled(*command));
                continue;
            }
            QVERIFY2(QTest::qWaitFor([&] { return CommandRegistry::isEnabled(*w.commands().find(id)); }, 1000), qPrintable(id));
            QVERIFY2(!effect[id]() || id == u"newWindow" || id == u"shortcuts", qPrintable(id + u" has its effect before it ran"_s));
            QVERIFY(w.commands().run(id));
            QVERIFY2(QTest::qWaitFor([&] { return effect[id](); }, 10000), qPrintable(id + u" has no effect"_s));
            if (id == u"sidebar")
                w.commands().run(id);
            QVERIFY(operated());
        }
        Theme::instance().setMode(Theme::Mode::Light);
    }

    void keysAreUniqueAndBound()
    {
        MainWindow::extend = &Workspace::attach;
        Shell s;
        MainWindow::extend = {};
        QVERIFY(s.open(s.root));
        QHash<QString, QString> used;
        for (const Command &c : s.window->commands().all()) {
            for (const QKeySequence &k : QVector<QKeySequence>{c.key} + c.more) {
                if (k.isEmpty())
                    continue;
                QVERIFY2(!used.contains(k.toString()), qPrintable(k.toString()));
                used.insert(k.toString(), c.id);
            }
        }
        // Through the real key path, one alternative key included.
        QDir(s.root).mkpath(u"d"_s);
        QVERIFY(s.open(s.at(u"d"_s)));
        s.window->page().focusTarget()->setFocus();
        QTest::keyClick(s.window->focusWidget(), Qt::Key_Backspace);
        QVERIFY(s.settled(s.root));
        QTest::keyClick(s.window->focusWidget(), Qt::Key_5, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(s.window->view().mode(), FileView::Mode::List);
    }

    void otherModulesPlugIn()
    {
        int ran = 0;
        MainWindow::extend = [&](MainWindow &w) {
            w.commands().add({.id = QString(cmd::NewFolder), .text = u"New folder"_s, .key = QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_N), .run = [&] { ++ran; }, .glyph = Glyph::NewFolder});
            w.setPreviewWidget(new QWidget);
            w.setMapWidget(new QWidget);
            w.setDropsEnabled(true);
        };
        Shell s;
        MainWindow::extend = {};
        QVERIFY(s.open(s.root));
        QVERIFY(s.window->findChild<QAbstractButton *>(u"newFolder"_s));
        QVERIFY(!s.window->findChild<QAbstractButton *>(u"cut"_s)); // not registered, not shown
        QTest::keyClick(s.window.data(), Qt::Key_N, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(ran, 1);
        QVERIFY(s.window->page().state().content().body.contains(u"Ctrl+Shift+N"));
        QVERIFY(s.window->commands().run(cmd::Preview));
        QVERIFY(s.window->isPreviewShown());
        QVERIFY(s.window->commands().run(cmd::Map));
        QVERIFY(s.window->isMapShown());
        QVERIFY(s.window->commands().run(u"view.details"));
        QVERIFY(!s.window->isMapShown());
        // reveal() waits for an item that is only just being made.
        s.window->reveal(s.at(u"made"_s), true);
        QDir(s.root).mkdir(u"made"_s);
        QTRY_VERIFY(s.window->view().isRenaming());
    }

    void narrowWindows()
    {
        Shell s;
        QVERIFY(s.open(s.root));
        s.window->resize(700, 500);
        QTest::qWait(20);
        QVERIFY(!s.window->sidebar().isVisible());
        QVERIFY(!s.window->filterField().isVisible());
        s.window->commands().run(u"sidebar");
        QVERIFY(s.window->sidebar().isVisible());
        QTest::keyClick(&s.window->sidebar(), Qt::Key_Escape);
        QVERIFY(!s.window->sidebar().isVisible());
        s.window->resize(1200, 700);
        QTest::qWait(20);
        QVERIFY(s.window->sidebar().isVisible());
        QVERIFY(s.window->filterField().isVisible());
    }

    void settingsSurviveARestart()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(u"QtExplorerTest"_s);
        QTemporaryDir dir;
        {
            AppContext context({.cacheDir = dir.path(), .autoIndex = false});
            context.settings.pins = {u"/some/where"_s};
            context.settings.tabs = {dir.path(), u"/"_s};
            context.settings.activeTab = 1;
            context.settings.sortKey = qtx::SortKey::Size;
            context.settings.columns.date = 200;
            context.saveSettings();
            QVERIFY(context.shutdown());
        }
        AppContext context({.cacheDir = dir.path(), .autoIndex = false});
        QCOMPARE(context.settings.pins, QStringList(u"/some/where"_s));
        QCOMPARE(context.settings.sortKey, qtx::SortKey::Size);
        QCOMPARE(context.settings.columns.date, 200);
        auto *window = new MainWindow(context);
        window->restoreTabs();
        QCOMPARE(window->tabStrip().count(), 2);
        QCOMPARE(window->tabStrip().current(), 1);
        delete window;
        context.settings = {};
    }

    void indexGivesFolderSizes()
    {
        Shell s;
        QDir(s.root).mkpath(u"big"_s);
        writeFile(s.at(u"big/data"_s), 5000);
        writeFile(s.at(u"small"_s), 10);
        QVERIFY(s.open(s.root));
        QCOMPARE(s.window->view().snapshot().sizeOf(s.window->view().snapshot().view->rows[0]), qtx::kUnknownSize);
        // Only this folder, not the whole disk.
        s.context->index().open(toNative(s.root));
        QTRY_COMPARE(s.window->view().snapshot().sizeOf(s.window->view().snapshot().view->rows[0]), uint64_t(5000));
        QCOMPARE(s.window->view().snapshot().largest, uint64_t(5000));
    }

    void shutdownDoesNotWaitForADeadShare()
    {
        std::atomic<int> entered = 0;
        std::atomic<bool> release = false;
        QElapsedTimer timer;
        {
            Shell s(slowLister(&entered, &release));
            QDir(s.root).mkpath(u"slow"_s);
            QVERIFY(s.open(s.root));
            s.window->openPath(s.at(u"slow"_s));
            QTRY_COMPARE(entered.load(), 1);
            delete s.window;
            timer.start();
            QVERIFY(!s.context->shutdown()); // main() would end the process here
            QVERIFY(timer.elapsed() < 2500);
            release = true;
            QTest::qWait(100); // let the detached worker finish before its captures go
        }
    }
};

QTEST_MAIN(TestShell)
#include "tst_shell.moc"

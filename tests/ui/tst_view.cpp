#include "core/os.h"
#include "view/fileview.h"
#include "view/format.h"
#include "theme/icons.h"

#include <QDir>
#include <QAccessible>
#include <QLineEdit>
#include <QMimeData>
#include <QScrollBar>
#include <QSignalSpy>
#include <QtTest>

#include <set>

using namespace Qt::StringLiterals;

namespace {

qtx::ListingPtr listing(const std::vector<std::string> &names, size_t folders = 0)
{
    auto l = std::make_shared<qtx::DirListing>();
    l->path = qtx::normalizePath("/folder");
    for (size_t i = 0; i < names.size(); ++i) {
        qtx::Entry e{};
        e.nameOff = uint32_t(l->names.size());
        e.nameLen = uint16_t(names[i].size());
        e.attrs = i < folders ? qtx::kDir : 0;
        e.size = i < folders ? 0 : 1000 * (i + 1);
        e.mtimeMs = 1700000000000 + int64_t(i);
        e.fileId = std::hash<std::string>()(names[i]) | 1;
        l->entries.push_back(e);
        l->names += names[i];
    }
    l->complete = true;
    return l;
}

FolderSnapshot snapshot(const qtx::ListingPtr &l, const FolderSnapshot &before = {}, bool kept = false)
{
    return makeSnapshot(l, {.showHidden = true}, nullptr, before.view, kept, {});
}

std::vector<std::string> numbered(int n)
{
    std::vector<std::string> out;
    for (int i = 0; i < n; ++i)
        out.push_back("file " + std::to_string(i) + ".txt");
    return out;
}

} // namespace

class TestView : public QObject {
    Q_OBJECT
private Q_SLOTS:
    void initTestCase() { Theme::install(*qApp); }

    void rangesMatchASet()
    {
        IndexRanges ranges;
        std::set<int> model;
        quint32 seed = 7;
        const auto random = [&](int below) { seed = seed * 1103515245 + 12345; return int((seed >> 16) % quint32(below)); };
        for (int step = 0; step < 3000; ++step) {
            const int a = random(60), b = a + random(12);
            const bool add = random(2);
            add ? ranges.add(a, b) : ranges.remove(a, b);
            for (int i = a; i < b; ++i)
                add ? void(model.insert(i)) : void(model.erase(i));
            QCOMPARE(ranges.count(), int(model.size()));
            for (int i = 0; i < 72; ++i)
                QCOMPARE(ranges.contains(i), model.count(i) == 1);
            for (size_t i = 1; i < ranges.ranges().size(); ++i)
                QVERIFY(ranges.ranges()[i - 1].second < ranges.ranges()[i].first);
        }
    }

    void layouts()
    {
        std::vector<std::unique_ptr<Layout>> all;
        all.push_back(std::make_unique<RowLayout>(26));
        all.push_back(std::make_unique<TileLayout>(QSize(120, 144), 4, TileLayout::Scroll::Down));
        all.push_back(std::make_unique<TileLayout>(QSize(240, 24), 0, TileLayout::Scroll::Across));
        for (const auto &layout : all) {
            layout->setGeometry(137, {700, 500});
            const QRect content({}, layout->contentSize());
            for (int i = 0; i < 137; ++i) {
                const QRect r = layout->itemRect(i);
                QVERIFY(content.contains(r));
                QCOMPARE(layout->hit(r.center()), i);
                const auto [first, last] = layout->range(r);
                QVERIFY(first <= i && i < last);
            }
            for (const QRect area : {QRect(0, 0, 50, 50), QRect(130, 90, 300, 260), QRect(10, 480, 900, 700)}) {
                IndexRanges found;
                layout->collect(area, found);
                for (int i = 0; i < 137; ++i)
                    QCOMPARE(found.contains(i), layout->itemRect(i).intersects(area));
            }
            for (const auto key : {Qt::Key_Left, Qt::Key_Right, Qt::Key_Up, Qt::Key_Down, Qt::Key_PageUp, Qt::Key_PageDown, Qt::Key_Home, Qt::Key_End}) {
                for (int i = 0; i < 137; ++i) {
                    const int to = layout->step(i, key);
                    QVERIFY(to >= 0 && to < 137);
                }
            }
            QCOMPARE(layout->step(5, Qt::Key_End), 136);
            layout->setGeometry(0, {700, 500});
            QCOMPARE(layout->hit({5, 5}), -1);
            QCOMPARE(layout->range({0, 0, 700, 500}), std::pair(0, 0));
        }
    }

    void nativeTextRoundTrips()
    {
#ifdef Q_OS_WIN // names are UTF-16 there, and what may be odd is half a surrogate pair
        const std::string odd[] = {"bad\xED\xA0\x80name", "\xED\xB3\xBF"};
#else
        const std::string odd[] = {"bad\xFF\xC3name", "\xE9"};
#endif
        for (const std::string &text : {std::string("plain"), std::string("\xC3\xBC\xE5\x86\x99\xF0\x9F\x98\x80"), odd[0], odd[1]})
            QCOMPARE(toNative(toQString(text)), text);
        QCOMPARE(formatSize(0), u"0 bytes"_s);
        QCOMPARE(formatSize(1), u"1 byte"_s);
        QCOMPARE(formatSize(1536), QLocale().toString(1.5, 'f', 1) + u" KB"_s);
        QCOMPARE(extensionOf(u".bashrc"), QStringView());
        QCOMPARE(extensionOf(u"a.tar.gz").toString(), u"gz"_s);
    }

    void elidingKeepsTheExtension()
    {
        const QFontMetricsF fm(Theme::instance().font(TextStyle::Body));
        const QString name = u"A very long name that cannot possibly fit into this.jpeg"_s;
        const QString short_ = elideName(name, fm, 200);
        QVERIFY(short_.endsWith(u".jpeg"));
        QVERIFY(short_ != name);
        QVERIFY(fm.horizontalAdvance(short_) <= 201);
        QCOMPARE(elideName(u"a.txt"_s, fm, 200), u"a.txt"_s);
    }

    void keyboardSelection()
    {
        FileView view;
        view.resize(700, 400);
        view.showFolder(snapshot(listing(numbered(50))), true);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        view.setCurrent(0);
        QTest::keyClick(&view, Qt::Key_Down);
        QCOMPARE(view.current(), 1);
        QTest::keyClick(&view, Qt::Key_Down, Qt::ShiftModifier);
        QTest::keyClick(&view, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(view.selection().count(), 3);
        QTest::keyClick(&view, Qt::Key_Down, Qt::ControlModifier);
        QCOMPARE(view.current(), 4);
        QCOMPARE(view.selection().count(), 3);
        QTest::keyClick(&view, Qt::Key_Space, Qt::ControlModifier);
        QCOMPARE(view.selection().count(), 4);
        QTest::keyClick(&view, Qt::Key_End);
        QCOMPARE(view.current(), 49);
        QVERIFY(view.viewport()->rect().contains(view.viewRect(49)));
        view.selectAll();
        QCOMPARE(view.selection().count(), 50);
        QCOMPARE(view.selectedPaths().size(), 50);
        QTest::keyClick(&view, Qt::Key_Escape);
        QCOMPARE(view.selection().count(), 0);
    }

    void mouseSelectionAndMarquee()
    {
        FileView view;
        view.resize(900, 400);
        view.showFolder(snapshot(listing(numbered(8))), true);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        const auto at = [&](int i) { return view.viewRect(i).topLeft() + QPoint(50, 12); };
        QTest::mouseClick(view.viewport(), Qt::LeftButton, {}, at(1));
        QTest::mouseClick(view.viewport(), Qt::LeftButton, Qt::ShiftModifier, at(3));
        QCOMPARE(view.selection().count(), 3);
        QTest::mouseClick(view.viewport(), Qt::LeftButton, Qt::ControlModifier, at(2));
        QCOMPARE(view.selection().count(), 2);
        QTest::mouseClick(view.viewport(), Qt::LeftButton, {}, at(1)); // one of several: collapses on release
        QCOMPARE(view.selection().count(), 1);
        // From the empty space below, upwards over the last three rows.
        const QPoint from(600, 8 * 26 + 40), to(400, view.viewRect(5).center().y());
        QTest::mousePress(view.viewport(), Qt::LeftButton, {}, from);
        QTest::mouseMove(view.viewport(), to);
        QTest::mouseRelease(view.viewport(), Qt::LeftButton, {}, to);
        QCOMPARE(view.selection().count(), 3);
        QVERIFY(view.isSelected(5) && view.isSelected(7));
        QSignalSpy activated(&view, &VirtualView::activated);
        QTest::mouseDClick(view.viewport(), Qt::LeftButton, {}, at(2));
        QCOMPARE(activated.count(), 1);
    }

    void typeAhead()
    {
        FileView view;
        view.showFolder(snapshot(listing({"alpha", "beta", "Beta two", "gamma", "\xC3\x9C" "ber"})), true);
        QTest::keyClicks(&view, u"b"_s);
        QCOMPARE(view.nameAt(view.current()), u"beta"_s);
        QTest::keyClicks(&view, u"eta t"_s); // the space belongs to the name
        QCOMPARE(view.nameAt(view.current()), u"Beta two"_s);
        QTest::qWait(1050);
        QKeyEvent umlaut(QEvent::KeyPress, Qt::Key_Udiaeresis, {}, u"ü"_s);
        QApplication::sendEvent(&view, &umlaut);
        QCOMPARE(view.nameAt(view.current()), u"Über"_s);
    }

    void aChangedFolderKeepsItsState()
    {
        FileView view;
        view.resize(700, 300);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        const FolderSnapshot first = snapshot(listing(numbered(200)));
        view.showFolder(first, true);
        IndexRanges selection;
        selection.add(100, 103);
        view.setSelection(selection, 102);
        view.verticalScrollBar()->setValue(95 * 26 + 7);
        auto names = numbered(200);
        names.erase(names.begin() + 101);                 // one of the selected
        names.insert(names.begin(), {"aaa", "bbb", "ccc"}); // above the visible part
        view.showFolder(snapshot(listing(names), first), false);
        QCOMPARE(view.selection().count(), 2);
        QCOMPARE(view.nameAt(view.current()), u"file 102.txt"_s);
        QCOMPARE(view.verticalScrollBar()->value(), 98 * 26 + 7);
        // Everything selected, then shrunk.
        const FolderSnapshot second = view.snapshot();
        view.selectAll();
        view.showFolder(snapshot(listing(numbered(10)), second), false);
        QCOMPARE(view.selection().count(), 10);
    }

    void countCostsNothingPerItem()
    {
        FileView view;
        view.resize(1200, 800);
        view.show();
        const FolderSnapshot big = snapshot(listing(numbered(200000)));
        QElapsedTimer timer;
        timer.start();
        for (int i = 0; i < 100; ++i) {
            view.showFolder(big, true);
            view.selectAll();
        }
        QVERIFY2(timer.elapsed() < 400, qPrintable(QString::number(timer.elapsed())));
    }

    void rename()
    {
        FileView view;
        auto hooks = std::make_shared<FileHooks>();
        hooks->nameError = [](const QString &n) { return n.contains(u'/') ? u"Names can't contain /"_s : n.isEmpty() ? u"Enter a name."_s : QString(); };
        view.setHooks(hooks);
        view.resize(700, 300);
        view.show();
        view.showFolder(snapshot(listing({"dir.old", "photo.jpg", "zeta"}, 1)), true);
        QSignalSpy spy(&view, &FileView::renameRequested);
        view.beginRename(1);
        auto *edit = view.viewport()->findChild<QLineEdit *>();
        QVERIFY(edit);
        QCOMPARE(edit->selectedText(), u"photo"_s);
        edit->setText(u"a/b.jpg"_s);
        QTest::keyClick(edit, Qt::Key_Return);
        QCOMPARE(spy.count(), 0);
        QVERIFY(view.isRenaming());
        edit->setText(u"picture.jpg"_s);
        QTest::keyClick(edit, Qt::Key_Return);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy[0], (QVariantList{QDir::toNativeSeparators(u"/folder/photo.jpg"_s), u"picture.jpg"_s}));
        QVERIFY(!view.isRenaming());
        // The whole name of a folder is selected, and Esc gives up.
        view.beginRename(0);
        edit = view.viewport()->findChildren<QLineEdit *>().last();
        QCOMPARE(edit->selectedText(), u"dir.old"_s);
        QTest::keyClick(edit, Qt::Key_Escape);
        QVERIFY(!view.isRenaming());
        QCOMPARE(spy.count(), 1);
        view.showRenameError(QDir::toNativeSeparators(u"/folder/zeta"_s), u"A file with this name already exists."_s);
        QVERIFY(view.isRenaming());
        // A name that did not work is there to be corrected.
        view.beginRename(1);
        edit = view.viewport()->findChildren<QLineEdit *>().last();
        edit->setText(u"taken.jpg"_s);
        QTest::keyClick(edit, Qt::Key_Return);
        view.showRenameError(QDir::toNativeSeparators(u"/folder/photo.jpg"_s), u"A file with this name already exists."_s);
        edit = view.viewport()->findChildren<QLineEdit *>().last();
        QCOMPARE(edit->text(), u"taken.jpg"_s);
        QCOMPARE(edit->selectedText(), u"taken"_s);
        // The item goes away while it is edited.
        view.showFolder(snapshot(listing({"zeta"}), view.snapshot()), false);
        QVERIFY(!view.isRenaming());
    }

    void drops()
    {
        FileView view;
        view.resize(700, 300);
        view.setAcceptDrops(true);
        auto hooks = std::make_shared<FileHooks>();
        hooks->sameVolume = [](const QString &, const QString &) { return true; };
        view.setHooks(hooks);
        view.show();
        view.showFolder(snapshot(listing({"into", "file"}, 1)), true);
        QSignalSpy spy(&view, &FileView::dropRequested);
        QMimeData mime;
        mime.setUrls({QUrl::fromLocalFile(u"/elsewhere/x"_s)});
        const auto drop = [&](QPoint at, Qt::KeyboardModifiers modifiers) {
            QDragEnterEvent enter(at, Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton, modifiers);
            QApplication::sendEvent(view.viewport(), &enter);
            QDropEvent e(at, Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton, modifiers);
            QApplication::sendEvent(view.viewport(), &e);
            return e.dropAction();
        };
        // The move comes later and is ours: told of a plain move, the source deletes its files now.
        QCOMPARE(drop(view.viewRect(0).center(), {}), Qt::TargetMoveAction);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy[0][1].value<Qt::DropAction>(), Qt::MoveAction);
        QCOMPARE(spy[0][2].toString(), QDir::toNativeSeparators(u"/folder/into"_s));
        QCOMPARE(drop({300, 200}, Qt::ControlModifier), Qt::CopyAction);
        QCOMPARE(spy[1][1].value<Qt::DropAction>(), Qt::CopyAction);
        QCOMPARE(spy[1][2].toString(), QDir::toNativeSeparators(u"/folder"_s));
        // Into itself, and to where it already is.
        mime.setUrls({QUrl::fromLocalFile(u"/folder/into"_s)});
        drop(view.viewRect(0).center(), {});
        drop({300, 200}, {});
        QCOMPARE(spy.count(), 2);
    }

    void draggingReadsTheFilesOnce()
    {
        struct Counting : QMimeData {
            mutable int reads = 0;
            QVariant retrieveData(const QString &type, QMetaType as) const override
            {
                ++reads;
                return QMimeData::retrieveData(type, as);
            }
        } mime;
        mime.setUrls({QUrl::fromLocalFile(u"/elsewhere/x"_s), QUrl::fromLocalFile(u"/folder/into"_s)});
        FileView view;
        view.resize(700, 300);
        view.setAcceptDrops(true);
        view.show();
        view.showFolder(snapshot(listing({"into", "other", "file"}, 2)), true);
        QDragEnterEvent enter({300, 200}, Qt::CopyAction, &mime, Qt::LeftButton, {});
        QApplication::sendEvent(view.viewport(), &enter);
        const int reads = mime.reads;
        for (int i = 0; i < 20; ++i) {
            QDragMoveEvent move({300, 150 + i}, Qt::CopyAction, &mime, Qt::LeftButton, {});
            QApplication::sendEvent(view.viewport(), &move);
            QVERIFY(move.isAccepted());
        }
        QDragMoveEvent itself(view.viewRect(0).center(), Qt::CopyAction, &mime, Qt::LeftButton, {});
        QApplication::sendEvent(view.viewport(), &itself);
        QVERIFY(!itself.isAccepted());
        QDragMoveEvent other(view.viewRect(1).center(), Qt::CopyAction, &mime, Qt::LeftButton, {});
        QApplication::sendEvent(view.viewport(), &other);
        QVERIFY(other.isAccepted());
        QCOMPARE(mime.reads, reads);
    }

    void thumbnailsAreAskedForWhatIsVisible()
    {
        FileView view;
        auto hooks = std::make_shared<FileHooks>();
        QVector<ThumbnailRequest> wanted;
        QPixmap ready(40, 40);
        ready.fill(Qt::red);
        hooks->wantThumbnails = [&](const QVector<ThumbnailRequest> &w) { wanted = w; };
        hooks->thumbnail = [&](const ThumbnailRequest &r) { return r.path.endsWith(u"file 0.txt") ? &ready : nullptr; };
        view.setHooks(hooks);
        view.resize(700, 400);
        view.setMode(FileView::Mode::GridMedium);
        view.show();
        view.showFolder(snapshot(listing(numbered(5000))), true);
        QTRY_VERIFY(!wanted.isEmpty());
        QVERIFY(wanted.size() < 60);
        QCOMPARE(wanted[0].path, QDir::toNativeSeparators(u"/folder/file 0.txt"_s));
        QCOMPARE(wanted[0].px, 96);
        const QImage image = view.viewport()->grab().toImage();
        QCOMPARE(image.pixelColor(view.viewRect(0).center().x(), view.viewRect(0).y() + 54), QColor(Qt::red));
    }

    void accessibility()
    {
        QAccessible::setActive(true);
        FileView view;
        view.resize(700, 300);
        view.show();
        view.showFolder(snapshot(listing({"folder", "photo.jpg"}, 1)), true);
        QAccessibleInterface *list = QAccessible::queryAccessibleInterface(&view);
        QVERIFY(list);
        QCOMPARE(list->role(), QAccessible::List);
        QCOMPARE(list->childCount(), 2);
        view.setCurrent(1);
        QAccessibleInterface *item = list->child(1);
        QVERIFY(item->text(QAccessible::Name).startsWith(u"photo.jpg, JPG image, "));
        QVERIFY(item->state().selected);
        QVERIFY(!list->child(0)->state().selected);
        QCOMPARE(list->indexOfChild(item), 1);
        QCOMPARE(item->rect().size(), view.viewRect(1).size());
        view.showFolder(snapshot(listing({"only"})), true);
        QCOMPARE(list->childCount(), 1);
        QCOMPARE(list->child(0)->text(QAccessible::Name).left(4), u"only"_s);
        QAccessible::setActive(false);
    }

    void everyIconIsDrawn()
    {
        for (int g = 0; g < int(Glyph::None); ++g) {
            const QImage image = glyphPixmap(Glyph(g), Qt::black, 16, 1).toImage();
            int painted = 0;
            for (int y = 0; y < 16; ++y)
                for (int x = 0; x < 16; ++x)
                    painted += qAlpha(image.pixel(x, y)) > 40;
            QVERIFY2(painted > 5, qPrintable(QString::number(g)));
        }
    }
};

QTEST_MAIN(TestView)
#include "tst_view.moc"

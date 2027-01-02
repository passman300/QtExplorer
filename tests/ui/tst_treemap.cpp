#include "index/indexservice.h"
#include "view/format.h"
#include "treemap/treemapview.h"

#include <QAbstractButton>
#include <QAccessible>
#include <QDir>
#include <QPainter>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <optional>

using treemap::Tile;
using Node = qtx::IndexService::MapNode;

namespace {

Node node(std::string name, uint64_t bytes, uint32_t parent, bool dir = false, int64_t mtimeMs = 0)
{
    Node n{};
    n.name = std::move(name);
    n.bytes = bytes;
    n.attrs = dir ? qtx::kDir : 0;
    n.parent = parent;
    n.mtimeMs = mtimeMs;
    return n;
}

// Sizes as on a real disk: few large files, very many small ones.
std::vector<Node> bigTree(uint32_t folders, uint32_t filesEach)
{
    static const char *const kExts[] = {"png", "mp4", "mp3", "pdf", "zip", "cpp", "dll", "dat"};
    std::vector<Node> nodes{node("/data", 0, 0, true)};
    quint32 random = 7;
    const auto next = [&random] { return random = random * 1664525 + 1013904223; };
    for (uint32_t d = 0; d < folders; ++d) {
        const auto folder = uint32_t(nodes.size());
        nodes.push_back(node("folder " + std::to_string(d), 0, d % 5 ? 0 : d ? 1 : 0, true));
        for (uint32_t f = 0; f < filesEach; ++f) {
            const uint32_t r = next() >> 8;
            const uint64_t bytes = 200 + uint64_t(1e9 / (1 + (r % 1'000'003)));
            nodes.push_back(node("file " + std::to_string(f) + "." + kExts[r % 8], bytes, folder, false,
                                 1'700'000'000'000 + int64_t(r) * 5000));
        }
    }
    for (auto i = nodes.size(); i-- > 1;)
        nodes[nodes[i].parent].bytes += nodes[i].bytes;
    return nodes;
}

} // namespace

class TestTreemap : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;
    QString tree_;
    std::optional<qtx::Jobs> jobs_;
    std::optional<qtx::IndexService> index_;
    std::vector<qtx::VolumeState> states_;
    std::function<void(const qtx::VolumeState &)> onState_;

    void file(const QString &path, int bytes)
    {
        const QString full = tree_ + QLatin1Char('/') + path;
        QDir().mkpath(QFileInfo(full).path());
        QFile f(full);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QByteArray(bytes, 'x'));
    }
    static int tile(const TreemapView &view, const char *text)
    {
        for (size_t i = 0; i < view.frame()->tiles.size(); ++i) {
            if (view.tileText(int(i)).startsWith(QLatin1String(text)))
                return int(i);
        }
        return -1;
    }
    static QPoint centre(const TreemapView &view, int tile)
    {
        return view.frame()->tiles[size_t(tile)].header().center();
    }
    static bool mapReady(const TreemapView &view)
    {
        return view.frame() && view.stateText().isEmpty() && view.frame()->size == view.canvas().size();
    }

private Q_SLOTS:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        Theme::install(*qApp);
        Theme::instance().setMode(Theme::Mode::Light);
        tree_ = QDir::toNativeSeparators(QDir(dir_.path()).canonicalPath() + QStringLiteral("/tree"));
        file(QStringLiteral("video/film.mp4"), 900'000);
        file(QStringLiteral("video/clip.mov"), 300'000);
        file(QStringLiteral("docs/report.pdf"), 400'000);
        file(QStringLiteral("docs/old/notes.txt"), 200'000);
        file(QStringLiteral("backup.zip"), 500'000);
        for (int i = 0; i < 30; ++i)
            file(QStringLiteral("tiny%1.txt").arg(i), 1);
        QDir().mkpath(QDir::toNativeSeparators(tree_ + QStringLiteral("/empty")));
        jobs_.emplace([](qtx::Task t) { QMetaObject::invokeMethod(qApp, std::move(t), Qt::QueuedConnection); });
        index_.emplace(*jobs_, (dir_.path() + QStringLiteral("/cache")).toStdString(), [this](const qtx::VolumeState &s) {
            states_.push_back(s);
            if (onState_)
                onState_(s);
        });
    }
    void cleanup() { onState_ = nullptr; }
    void cleanupTestCase()
    {
        index_.reset();
        jobs_.reset();
    }

    void layoutCoversTheAreaWithoutOverlap()
    {
        const treemap::Data data(bigTree(40, 50));
        const QSize area(900, 600);
        const auto tiles = treemap::layout(data, area, {});
        QVERIFY(tiles.size() > 40);
        QImage seen(area, QImage::Format_Grayscale8);
        seen.fill(0);
        for (const Tile &t : tiles) {
            QVERIFY(QRect(QPoint(0, 0), area).contains(t.rect));
            if (t.kind == Tile::Container)
                continue;
            for (int y = t.rect.top(); y <= t.rect.bottom(); ++y) {
                for (int x = t.rect.left(); x <= t.rect.right(); ++x) {
                    QVERIFY(!seen.scanLine(y)[x]);
                    seen.scanLine(y)[x] = 1;
                }
            }
        }
        // In one folder the area follows the size.
        const auto area0 = [&](const char *name) {
            for (const Tile &t : tiles)
                if (data.nodes[t.node].name == name && t.kind != Tile::Merged)
                    return double(t.rect.width() + 1) * (t.rect.height() + 1) / double(t.bytes);
            return 0.0;
        };
        QVERIFY(qAbs(area0("folder 1") / area0("folder 2") - 1) < 0.15);
    }

    void smallItemsAreMerged()
    {
        std::vector<Node> nodes{node("/r", 1'000'100, 0, true), node("big", 1'000'000, 0)};
        for (int i = 0; i < 100; ++i)
            nodes.push_back(node("s" + std::to_string(i), 1, 0));
        // Large enough together to be seen, much too small one by one.
        nodes[1].bytes = 5'000;
        nodes[0].bytes = 5'100;
        const treemap::Data data(nodes);
        const auto tiles = treemap::layout(data, {400, 300}, {});
        QCOMPARE(tiles.size(), size_t(2));
        QCOMPARE(tiles[1].kind, Tile::Merged);
        QCOMPARE(treemap::mergedText(tiles[1]), QStringLiteral("100 small items"));
        QCOMPARE(tiles[1].bytes, uint64_t(100));
        // What the index left out has a size, but nobody counted it.
        nodes.resize(2);
        const auto cut = treemap::layout(treemap::Data(nodes), {400, 300}, {});
        QCOMPARE(cut.size(), size_t(2));
        QCOMPARE(treemap::mergedText(cut[1]), QStringLiteral("Small items"));
    }

    void oddInput()
    {
        QVERIFY(treemap::layout(treemap::Data({}), {100, 100}, {}).empty());
        QVERIFY(treemap::layout(treemap::Data({node("/r", 0, 0, true)}), {100, 100}, {}).empty());
        QVERIFY(treemap::layout(treemap::Data(bigTree(3, 3)), {0, 0}, {}).empty());
        treemap::layout(treemap::Data(bigTree(3, 3)), {1, 5}, {});
        // A parent that comes later would be a cycle.
        treemap::layout(treemap::Data({node("/r", 9, 0, true), node("a", 5, 2, true), node("b", 5, 1, true)}), {300, 300}, {});
        std::vector<Node> deep{node("/r", 100, 0, true)};
        for (uint32_t i = 0; i < 20'000; ++i)
            deep.push_back(node("d", 100, i, true));
        QVERIFY(treemap::layout(treemap::Data(deep), {3000, 3000}, {}).size() <= 65);
    }

    void measuringThenMap()
    {
        TreemapView view(*index_);
        view.resize(800, 600);
        QSignalSpy frames(&view, &TreemapView::frameChanged);
        view.setFolder(tree_);
        view.show();
        QTest::qWait(50);
        QCOMPARE(view.stateText(), QString()); // nothing is said during the first 150 ms
        QTRY_COMPARE(view.stateText(), QStringLiteral("Measuring tree…"));
        qtx::VolumeState scanning;
        scanning.root = tree_.toStdString();
        scanning.phase = qtx::VolumeState::Scanning;
        scanning.entries = 1234;
        view.setVolumeState(scanning);
        QCOMPARE(view.stateText(), QStringLiteral("Measuring tree… %L1 items").arg(1234));
        scanning.root += "2"; // some other folder that starts the same way
        scanning.entries = 9;
        view.setVolumeState(scanning);
        QCOMPARE(view.stateText(), QStringLiteral("Measuring tree… %L1 items").arg(1234));

        onState_ = [&view](const qtx::VolumeState &s) { view.setVolumeState(s); };
        index_->open(tree_.toStdString());
        QTRY_VERIFY(mapReady(view));
        QVERIFY(tile(view, qPrintable(QStringLiteral("film.mp4, ") + formatSize(900'000) + QStringLiteral(", Today "))) >= 0);
        QVERIFY(tile(view, "30 small items") >= 0 || tile(view, "tiny") < 0);
    }

    void emptyFolder()
    {
        TreemapView view(*index_);
        view.resize(400, 300);
        view.show();
        view.setFolder(QDir::toNativeSeparators(tree_ + QStringLiteral("/empty")));
        QTRY_COMPARE(view.stateText(), QStringLiteral("Nothing here takes up space."));
    }

    void notInTheIndex()
    {
        TreemapView view(*index_);
        view.resize(400, 300);
        view.show();
        view.setFolder(QDir::toNativeSeparators(tree_ + QStringLiteral("/nope")));
        QTRY_COMPARE(view.stateText(), QStringLiteral("Measuring nope…"));
        qtx::VolumeState failed;
        failed.root = tree_.toStdString();
        failed.phase = qtx::VolumeState::Failed;
        view.setVolumeState(failed);
        QTRY_COMPARE(view.stateText(), QStringLiteral("Couldn't measure nope."));
    }

    void mouseAndKeyboard()
    {
        TreemapView view(*index_);
        view.resize(900, 600);
        view.show();
        view.setFolder(tree_);
        QTRY_VERIFY(mapReady(view));
        QSignalSpy hovered(&view, &TreemapView::hovered), openFile(&view, &TreemapView::openFile),
            openFolder(&view, &TreemapView::openFolder), menu(&view, &TreemapView::contextMenuRequested),
            selected(&view, &TreemapView::selectionChanged);

        const int film = tile(view, "film.mp4"), docs = tile(view, "docs,"), zip = tile(view, "backup.zip");
        QVERIFY(film >= 0 && docs >= 0 && zip >= 0);
        QTest::mouseMove(&view, centre(view, film));
        QTRY_VERIFY(!hovered.isEmpty());
        QVERIFY(hovered.last()[0].toString().startsWith(QStringLiteral("film.mp4, ") + formatSize(900'000)));

        QTest::mouseClick(&view, Qt::LeftButton, {}, centre(view, zip));
        QCOMPARE(view.selectedPath(), QDir::toNativeSeparators(tree_ + QStringLiteral("/backup.zip")));
        QCOMPARE(selected.last()[0].toString(), view.selectedPath());
        QTest::mouseDClick(&view, Qt::LeftButton, {}, centre(view, film));
        QCOMPARE(openFile.last()[0].toString(), QDir::toNativeSeparators(tree_ + QStringLiteral("/video/film.mp4")));
        QTest::mouseDClick(&view, Qt::LeftButton, {}, centre(view, docs));
        QCOMPARE(openFolder.last()[0].toString(), QDir::toNativeSeparators(tree_ + QStringLiteral("/docs")));

        // From a folder's header the arrows lead into it, and to every item in the end.
        view.selectTile(-1);
        QTest::keyClick(&view, Qt::Key_Right);
        QCOMPARE(view.selectedPath(), QDir::toNativeSeparators(tree_ + QStringLiteral("/video/film.mp4"))); // the largest
        QSet<int> reached{view.selectedTile()};
        QVector<int> open{view.selectedTile()};
        while (!open.isEmpty()) {
            const int from = open.takeLast();
            for (const auto key : {Qt::Key_Left, Qt::Key_Right, Qt::Key_Up, Qt::Key_Down}) {
                view.selectTile(from);
                QTest::keyClick(&view, key);
                if (!reached.contains(view.selectedTile())) {
                    reached.insert(view.selectedTile());
                    open.push_back(view.selectedTile());
                }
            }
        }
        QCOMPARE(reached.size(), qsizetype(view.frame()->tiles.size()));

        view.selectTile(docs);
        openFolder.clear();
        QTest::keyClick(&view, Qt::Key_Return);
        QCOMPARE(openFolder.count(), 1);
        QContextMenuEvent event(QContextMenuEvent::Keyboard, QPoint(0, 0), QPoint(0, 0));
        QCoreApplication::sendEvent(&view, &event);
        QCOMPARE(menu.last()[1].toString(), QDir::toNativeSeparators(tree_ + QStringLiteral("/docs")));

        // Backspace and Alt+Left go on to the window.
        QWidget window;
        struct Keys : QObject {
            int count = 0;
            bool eventFilter(QObject *, QEvent *e) override { 
                if (e->type() == QEvent::KeyPress) {
                    const int key = static_cast<QKeyEvent *>(e)->key();
                    count += key == Qt::Key_Backspace || key == Qt::Key_Left;
                }
                return false;
            }
        } keys;
        view.setParent(&window);
        window.installEventFilter(&keys);
        window.show();
        QTest::keyClick(&view, Qt::Key_Backspace);
        QTest::keyClick(&view, Qt::Key_Left, Qt::AltModifier);
        view.setParent(nullptr);
        QCOMPARE(keys.count, 2);
    }

    void selectionSurvivesResizeSchemeAndRefresh()
    {
        TreemapView view(*index_);
        view.resize(900, 600);
        view.show();
        view.setFolder(tree_);
        QTRY_VERIFY(mapReady(view));
        view.selectTile(tile(view, "report.pdf"));
        const QString path = view.selectedPath();
        QVERIFY(path.endsWith(QDir::toNativeSeparators(QStringLiteral("/docs/report.pdf"))));
        view.resize(700, 500);
        QTRY_VERIFY(mapReady(view));
        QCOMPARE(view.selectedTile(), tile(view, "report.pdf"));
        const QImage before = view.frame()->image;
        QSignalSpy frames(&view, &TreemapView::frameChanged);
        const auto buttons = view.findChildren<QAbstractButton *>();
        QCOMPARE(buttons.size(), 4);
        buttons[3]->click();
        QCOMPARE(view.scheme(), TreemapView::Scheme::Depth);
        QVERIFY(frames.wait());
        QVERIFY(view.frame()->image != before);
        QCOMPARE(view.selectedTile(), tile(view, "report.pdf"));
        view.refresh();
        QVERIFY(frames.wait());
        QCOMPARE(view.selectedPath(), path);
        QCOMPARE(view.selectedTile(), tile(view, "report.pdf"));
        Theme::instance().setMode(Theme::Mode::Dark);
        QVERIFY(frames.wait());
        Theme::instance().setMode(Theme::Mode::Light);
        QVERIFY(frames.wait());
    }

    void accessibility()
    {
        TreemapView view(*index_);
        view.resize(900, 600);
        view.show();
        view.setFolder(tree_);
        QTRY_VERIFY(mapReady(view));
        QAccessibleInterface *map = QAccessible::queryAccessibleInterface(&view);
        QVERIFY(map);
        QCOMPARE(map->role(), QAccessible::List);
        QCOMPARE(map->text(QAccessible::Name), QStringLiteral("Map of ") + tree_);
        const int zip = tile(view, "backup.zip");
        QAccessibleInterface *item = map->child(zip);
        QVERIFY(item && item->isValid());
        QVERIFY(item->text(QAccessible::Name).startsWith(QStringLiteral("backup.zip, ") + formatSize(500'000)));
        QCOMPARE(item->parent(), map);
        QCOMPARE(map->indexOfChild(item), zip);
        QVERIFY(!item->state().selected);
        view.selectTile(zip);
        QVERIFY(item->state().selected);
        QCOMPARE(map->childCount(), int(view.frame()->tiles.size()) + 1); // and the legend
        QCOMPARE(map->child(map->childCount() - 1)->text(QAccessible::Name), QStringLiteral("Map colours"));
        for (auto *button : view.findChildren<QAbstractButton *>())
            QVERIFY(button->accessibleName().startsWith(QStringLiteral("Colour by ")));
    }

    void quickChangesAndDestruction()
    {
        for (int i = 0; i < 10; ++i) {
            TreemapView view(*index_);
            view.resize(500 + i, 400);
            view.show();
            view.setFolder(tree_);
            view.setFolder(QDir::toNativeSeparators(tree_ + QStringLiteral("/docs")));
            view.setScheme(TreemapView::Scheme(i % 4));
            QTest::qWait(i);
        }
    }

    void speed200k()
    {
        auto nodes = bigTree(2000, 100);
        const size_t count = nodes.size();
        QElapsedTimer t;
        t.start();
        const auto data = treemap::Data(std::move(nodes));
        const double link = double(t.nsecsElapsed()) / 1e6;
        t.start();
        const auto tiles = treemap::layout(data, {1200, 772}, {});
        const double layout = double(t.nsecsElapsed()) / 1e6;
        const auto style = treemap::Style::current(treemap::Scheme::Type, 1);
        t.start();
        const QImage image = treemap::render(data, tiles, {1200, 772}, style, {});
        const double render = double(t.nsecsElapsed()) / 1e6;
        QPixmap target(1200, 772);
        QPainter p(&target);
        t.start();
        p.drawImage(0, 0, image);
        qInfo("%zu entries, 1200x772: link %.1f ms, layout %.1f ms (%zu tiles), draw %.1f ms, paint event %.2f ms",
              count, link, layout, tiles.size(), render, double(t.nsecsElapsed()) / 1e6);
    }

    // The whole way on a real tree, if one is given: QTX_MAP_TREE=/folder
    void speedRealTree()
    {
        const QString big = qEnvironmentVariable("QTX_MAP_TREE");
        if (big.isEmpty())
            QSKIP("QTX_MAP_TREE is not set");
        bool ready = false;
        onState_ = [&](const qtx::VolumeState &s) {
            ready = ready || (s.root == big.toStdString() && s.phase == qtx::VolumeState::Ready);
            if (ready)
                qInfo("%llu entries indexed", static_cast<unsigned long long>(s.entries));
        };
        index_->open(big.toStdString());
        QTRY_VERIFY_WITH_TIMEOUT(ready, 30'000);
        QVector<double> times;
        for (int i = 0; i < 10; ++i) {
            TreemapView view(*index_);
            view.resize(1200, 800);
            view.show();
            QCoreApplication::processEvents();
            QElapsedTimer t;
            t.start();
            view.setFolder(big);
            while (!mapReady(view) && t.elapsed() < 10'000)
                QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents);
            view.repaint();
            times.push_back(double(t.nsecsElapsed()) / 1e6);
        }
        std::ranges::sort(times);
        qInfo("setFolder to painted map, 10 runs: median %.1f ms, worst %.1f ms", times[5], times[9]);
    }

    // QTX_SHOTS=/folder saves what the map looks like.
    void screenshots()
    {
        const QString out = qEnvironmentVariable("QTX_SHOTS");
        if (out.isEmpty())
            QSKIP("QTX_SHOTS is not set");
        QDir().mkpath(out);
        const QString shots = tree_ + QStringLiteral("-shots");
        static const char *const kExts[] = {"png", "mp4", "mp3", "pdf", "zip", "cpp", "dll", "dat", "jpg", "docx"};
        quint32 random = 3;
        for (int d = 0; d < 9; ++d) {
            for (int f = 0; f < 40 - d * 3; ++f) {
                random = random * 1664525 + 1013904223;
                const quint32 r = random >> 8;
                const QString path = QStringLiteral("%1/Project %2/%3Item %4.%5").arg(shots).arg(d)
                    .arg(f % 4 == 0 ? QStringLiteral("Assets/") : QString()).arg(f).arg(QLatin1String(kExts[r % 10]));
                QDir().mkpath(QFileInfo(path).path());
                QFile file(path);
                QVERIFY(file.open(QIODevice::WriteOnly));
                file.resize(qint64(4e9 / (1 + r % 997) / (d + 1)));
                file.setFileTime(QDateTime::currentDateTime().addDays(-int(r % 1600)), QFileDevice::FileModificationTime);
            }
        }
        TreemapView view(*index_);
        onState_ = [&view](const qtx::VolumeState &s) { view.setVolumeState(s); };
        view.resize(1000, 640);
        view.setFolder(shots);
        view.show();
        QTRY_VERIFY(!view.stateText().isEmpty());
        view.grab().save(out + QStringLiteral("/treemap-measuring.png"));
        index_->open(shots.toStdString());
        QTRY_VERIFY(mapReady(view));
        view.activateWindow();
        view.setFocus();
        const char *const names[] = {"type", "size", "age", "depth"};
        QSignalSpy frames(&view, &TreemapView::frameChanged);
        for (const auto mode : {Theme::Mode::Light, Theme::Mode::Dark}) {
            Theme::instance().setMode(mode);
            for (int s = 0; s < 4; ++s) {
                view.setScheme(TreemapView::Scheme(s));
                QTest::qWait(150);
                view.selectTile(tile(view, "Project 2"));
                QTest::mouseMove(&view, centre(view, tile(view, "Item 1")));
                QTest::qWait(20);
                view.grab().save(QStringLiteral("%1/treemap-%2-%3.png").arg(out, QLatin1String(names[s]),
                    mode == Theme::Mode::Dark ? QStringLiteral("dark") : QStringLiteral("light")));
            }
        }
        view.setFolder(QDir::toNativeSeparators(tree_ + QStringLiteral("/empty")));
        QTRY_VERIFY(!view.stateText().isEmpty());
        view.grab().save(out + QStringLiteral("/treemap-empty-dark.png"));
        Theme::instance().setMode(Theme::Mode::Light);
    }
};

QTEST_MAIN(TestTreemap)
#include "tst_treemap.moc"

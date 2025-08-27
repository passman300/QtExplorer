#include "fileindex.h"

#include <QtTest>

class TstFileIndex : public QObject
{
    Q_OBJECT
private slots:
    void resolvesParentsAndRollsUpSizes();
    void mergesChunksWithNameOffsets();
    void lookupAndPathRoundTrip();
    void selfParentedRootAndOrphans();
};

// root(5) -> a(10) -> f1(100 B), root -> f2(50 B)
static FileIndex sample()
{
    FileIndex idx;
    idx.add(5, 5, u"C:", FileIndex::Dir, 0, 0);
    idx.add(10, 5, u"a", FileIndex::Dir, 0, 0);
    idx.add(100, 10, u"f1.txt", 0, 100, 111);
    idx.add(101, 5, u"f2.bin", 0, 50, 222);
    idx.setRoot(QStringLiteral("C:/"), 5, true);
    idx.finalize();
    return idx;
}

void TstFileIndex::resolvesParentsAndRollsUpSizes()
{
    const FileIndex idx = sample();
    QCOMPARE(idx.size(), 4u);
    QCOMPARE(idx.root(), 0u);
    QCOMPARE(idx.parent(0), FileIndex::kNone); // self-parent is cleared
    QCOMPARE(idx.parent(2), 1u);
    QCOMPARE(idx.totalSize(0), qint64(150));
    QCOMPARE(idx.totalSize(1), qint64(100));
    QCOMPARE(idx.fileCount(0), 2u);
    QCOMPARE(idx.dirCount(0), 1u);
    QCOMPARE(idx.children(0).size(), 2u);
}

void TstFileIndex::mergesChunksWithNameOffsets()
{
    FileIndex a, b, all;
    a.add(5, 5, u"root", FileIndex::Dir, 0, 0);
    a.add(20, 5, u"one", 0, 1, 0);
    b.add(21, 5, u"two-longer-name", 0, 2, 0);
    all.append(a);
    all.append(b);
    all.setRoot(QStringLiteral("/r"), 5, true);
    all.finalize();
    QCOMPARE(all.name(1).toString(), QStringLiteral("one"));
    QCOMPARE(all.name(2).toString(), QStringLiteral("two-longer-name"));
    QCOMPARE(all.totalSize(0), qint64(3));
}

void TstFileIndex::lookupAndPathRoundTrip()
{
    const FileIndex idx = sample();
    const quint32 f1 = idx.lookup(QStringLiteral("C:/a/f1.txt"));
    QVERIFY(f1 != FileIndex::kNone);
    QCOMPARE(idx.node(f1).size, qint64(100));
    QCOMPARE(idx.pathOf(f1), QStringLiteral("C:/a/f1.txt"));
    QCOMPARE(idx.lookup(QStringLiteral("C:\\a")), 1u);
    QCOMPARE(idx.lookup(QStringLiteral("C:/")), 0u);
    QCOMPARE(idx.lookup(QStringLiteral("C:/missing")), FileIndex::kNone);
}

void TstFileIndex::selfParentedRootAndOrphans()
{
    FileIndex idx;
    idx.add(5, 5, u"root", FileIndex::Dir, 0, 0);
    idx.add(7, 999, u"orphan.txt", 0, 10, 0); // parent record missing
    idx.setRoot(QStringLiteral("/"), 5, true);
    idx.finalize();
    QCOMPARE(idx.parent(1), FileIndex::kNone);
    QCOMPARE(idx.totalSize(0), qint64(0)); // orphans are not counted under root
}

QTEST_APPLESS_MAIN(TstFileIndex)
#include "tst_fileindex.moc"

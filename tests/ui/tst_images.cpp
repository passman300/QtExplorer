#include "images/imagedecode.h"
#include "images/imagestore.h"
#include "theme/icons.h"
#include "images/safefile.h"
#include "core/types.h"
#include "theme/theme.h"

#include <QBuffer>
#include <QImageReader>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

namespace {

qtx::Poster poster()
{
    return [](qtx::Task t) { QMetaObject::invokeMethod(qApp, std::move(t), Qt::QueuedConnection); };
}

QImage picture(QSize size, QColor left = Qt::red, QColor right = Qt::blue)
{
    QImage image(size, QImage::Format_RGB32);
    image.fill(right);
    for (int y = 0; y < size.height(); ++y)
        for (int x = 0; x < size.width() / 2; ++x)
            image.setPixelColor(x, y, left);
    return image;
}

QByteArray encoded(const QImage &image, const char *format)
{
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, format);
    return bytes;
}

// A JPEG whose EXIF data says how it has to be turned.
QByteArray oriented(QByteArray jpeg, char orientation)
{
    const QByteArray tiff = QByteArray::fromHex("4d4d002a00000008" "0001" "011200030000000100") + orientation
                            + QByteArray::fromHex("0000" "00000000");
    const QByteArray body = QByteArray("Exif\0\0", 6) + tiff;
    QByteArray segment = QByteArray::fromHex("ffe1") + char((body.size() + 2) >> 8) + char(body.size() + 2) + body;
    return jpeg.insert(2, segment);
}

QByteArray hugePng(quint32 w, quint32 h) // only its header is real
{
    QByteArray png = encoded(picture({8, 8}), "PNG");
    qToBigEndian(w, png.data() + 16);
    qToBigEndian(h, png.data() + 20);
    // The checksum has to be right, or the header is rejected for that instead.
    quint32 crc = 0xFFFFFFFFu;
    for (int i = 12; i < 29; ++i) {
        crc ^= uchar(png[i]);
        for (int k = 0; k < 8; ++k)
            crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0);
    }
    qToBigEndian(~crc, png.data() + 29);
    return png;
}

DecodedImage decode(QByteArray bytes, QSize box)
{
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    return decodeImage(buffer, box, {});
}

} // namespace

class TestImages : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;

    QString write(const QString &name, const QByteArray &bytes)
    {
        QFile file(dir_.filePath(name));
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
            qFatal("cannot write test data");
        return file.fileName();
    }

private Q_SLOTS:
    void initTestCase()
    {
        Theme::install(*qApp);
        Theme::instance().setMode(Theme::Mode::Light);
    }

    void fitsTheBox()
    {
        const DecodedImage jpeg = decode(encoded(picture({1000, 400}), "JPG"), {96, 96});
        QCOMPARE(jpeg.image.size(), QSize(96, 38));
        QCOMPARE(jpeg.fullSize, QSize(1000, 400));
        QCOMPARE(decode(encoded(picture({20, 10}), "PNG"), {96, 96}).image.size(), QSize(20, 10));
        QCOMPARE(decode(encoded(picture({3000, 2}), "PNG"), {96, 96}).image.size(), QSize(96, 1));
        const DecodedImage svg = decode("<svg xmlns='http://www.w3.org/2000/svg' width='10' height='20'>"
                                        "<rect width='10' height='20' fill='lime'/></svg>", {96, 96});
        QVERIFY(svg.vector);
        QCOMPARE(svg.image.size(), QSize(48, 96));
        QCOMPARE(svg.image.pixelColor(20, 40), QColor(Qt::green));
    }

    void exifOrientation()
    {
        // 6: the camera was held upright, so the left of the stored image is its top.
        const DecodedImage d = decode(oriented(encoded(picture({400, 200}), "JPG"), 6), {300, 100});
        QCOMPARE(d.fullSize, QSize(200, 400));
        QCOMPARE(d.image.size(), QSize(50, 100));
        QVERIFY(d.image.pixelColor(25, 10).red() > 200);
        QVERIFY(d.image.pixelColor(25, 90).blue() > 200);
    }

    void damagedData()
    {
        const QByteArray png = encoded(picture({600, 600}), "PNG"), jpeg = encoded(picture({600, 600}), "JPG");
        for (const QByteArray &whole : {png, jpeg}) {
            for (qsizetype n = 0; n < whole.size(); n += qMax<qsizetype>(1, whole.size() / 40)) {
                const QImage image = decode(whole.left(n), {96, 96}).image; // may be partial, must not crash
                QVERIFY(image.isNull() || qMax(image.width(), image.height()) <= 96);
                QByteArray flipped = whole;
                flipped[n] = char(~flipped[n]);
                decode(flipped, {96, 96});
            }
        }
        QVERIFY(decode(png.left(png.size() / 2), {96, 96}).image.isNull());
        QVERIFY(decode("not an image at all", {96, 96}).image.isNull());
        QVERIFY(decode({}, {96, 96}).image.isNull());
    }

    void hugeDimensionsAreRefusedFromTheHeader()
    {
        QByteArray bomb = hugePng(60000, 60000);
        QBuffer buffer(&bomb);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        QCOMPARE(reader.size(), QSize(60000, 60000)); // the header itself is accepted
        buffer.seek(0);
        QElapsedTimer t;
        t.start();
        QVERIFY(decodeImage(buffer, {96, 96}, {}).image.isNull());
        QVERIFY2(t.elapsed() < 100, qPrintable(QString::number(t.elapsed())));
        QVERIFY(decode(hugePng(0x7FFFFFFF, 0x7FFFFFFF), {96, 96}).image.isNull());
        // A vector image may claim any size: only the box costs memory.
        QCOMPARE(decode("<svg xmlns='http://www.w3.org/2000/svg' width='900000' height='900000'/>", {64, 64})
                     .image.size(), QSize(64, 64));
    }

#ifdef Q_OS_UNIX
    void specialFilesNeverHang()
    {
        const QString fifo = dir_.filePath(QStringLiteral("pipe.jpg"));
        QCOMPARE(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
        QElapsedTimer t;
        t.start();
        SafeFile::Error error{};
        QVERIFY(!SafeFile::open(fifo, {}, &error));
        QCOMPARE(error, SafeFile::Error::NotAFile);
        QVERIFY(!SafeFile::open(QStringLiteral("/dev/zero"), {}, &error));
        QVERIFY(!SafeFile::open(dir_.path(), {}, &error));
        QVERIFY(!SafeFile::open(dir_.filePath(QStringLiteral("gone")), {}, &error));
        QCOMPARE(error, SafeFile::Error::Unreadable);
        QVERIFY(t.elapsed() < 100);
    }
#endif

    void cancelStopsReading()
    {
        const qtx::CancelToken token;
        const auto file = SafeFile::open(write(QStringLiteral("a.png"), encoded(picture({50, 50}), "PNG")), token);
        QVERIFY(file);
        QCOMPARE(file->peek(4).size(), 4);
        token.cancel();
        QVERIFY(decodeImage(*file, {96, 96}, token).image.isNull());
    }

    void storeDeliversVisibleFirst()
    {
        qtx::Jobs jobs(poster());
        ImageStore store(jobs);
        QVector<ImageKey> keys;
        const QByteArray png = encoded(picture({64, 64}), "PNG");
        for (int i = 0; i < 40; ++i)
            keys.push_back({write(QStringLiteral("s%1.png").arg(i), png), 1, 32, true});
        keys.push_back({write(QStringLiteral("bad.png"), png.left(60)), 1, 32, true});
        keys.push_back({dir_.filePath(QStringLiteral("missing.png")), 1, 32, true});

        QVector<ImageKey> order;
        QVector<qint64> times;
        QElapsedTimer clock;
        clock.start();
        connect(&store, &ImageStore::ready, this, [&](const QVector<ImageKey> &batch) {
            order += batch;
            times.push_back(clock.nsecsElapsed() / 1000);
        });
        QVERIFY(!store.find(keys[0]));
        store.want(keys);
        QTRY_VERIFY(store.idle() && order.size() == 40);
        for (int i = 0; i < 40; ++i) {
            const QPixmap *pixmap = store.find(keys[i]);
            QVERIFY(pixmap);
            QCOMPARE(pixmap->size(), QSize(32, 32));
            QVERIFY2(qAbs(order.indexOf(keys[i]) - i) <= 16, "far out of order");
        }
        for (qsizetype i = 1; i < times.size(); ++i)
            QVERIFY2(times[i] - times[i - 1] >= 14'000, qPrintable(QString::number(times[i] - times[i - 1])));
        for (int i : {40, 41}) {
            QVERIFY(store.failed(keys[i]));
            QVERIFY(!store.find(keys[i]));
        }
        // A changed file is a different key, so an old image is never shown for it.
        QVERIFY(!store.find({keys[0].path, 2, 32, true}));
    }

    void newQueueReplacesTheOld()
    {
        qtx::Jobs jobs(poster());
        ImageStore store(jobs);
        const QByteArray jpeg = encoded(picture({3000, 2000}), "JPG");
        QVector<ImageKey> first, second;
        for (int i = 0; i < 60; ++i)
            first.push_back({write(QStringLiteral("o%1.jpg").arg(i), jpeg), 1, 96, true});
        for (int i = 0; i < 8; ++i)
            second.push_back({write(QStringLiteral("n%1.jpg").arg(i), jpeg), 1, 96, true});
        QSet<ImageKey> seen;
        connect(&store, &ImageStore::ready, this, [&](const QVector<ImageKey> &batch) {
            for (const ImageKey &key : batch)
                seen.insert(key);
        });
        store.want(first);
        store.want(second);
        QTRY_VERIFY(store.idle());
        QTRY_COMPARE(seen.size(), 8);
        for (const ImageKey &key : std::as_const(second))
            QVERIFY(store.find(key));
        store.want({});
        QVERIFY(store.idle());
    }

    void memoryIsBounded()
    {
        qtx::Jobs jobs(poster());
        ImageStore store(jobs);
        const QByteArray png = encoded(picture({1024, 1024}), "PNG"); // 4 MB each when decoded
        QVector<ImageKey> keys;
        for (int i = 0; i < 24; ++i)
            keys.push_back({write(QStringLiteral("m%1.png").arg(i), png), 1, 1024, true});
        for (const ImageKey &key : std::as_const(keys)) { // like scrolling, one at a time
            store.want({key});
            QTRY_VERIFY(store.find(key));
        }
        QVERIFY2(store.bytes() <= 64 * 1024 * 1024, qPrintable(QString::number(store.bytes())));
        QVERIFY(!store.find(keys.front()));
        QVERIFY(store.find(keys.back()));
        // All that is visible at once stays, or the view would ask for it for ever.
        store.want(keys);
        QTRY_VERIFY(store.idle());
        for (const ImageKey &key : std::as_const(keys))
            QVERIFY(store.find(key));
    }

    void destroyedWhileDecoding()
    {
        qtx::Jobs jobs(poster());
        const QString path = write(QStringLiteral("late.jpg"), encoded(picture({4000, 3000}), "JPG"));
        for (int i = 0; i < 5; ++i) {
            ImageStore store(jobs);
            store.want({{path, i, 96, true}});
            QTest::qWait(i * 3);
        }
        QTest::qWait(50);
    }

    void typeIcons()
    {
        const auto typeIcon = [](QStringView ext, quint16 attrs) {
            const FileIcon icon = fileIcon(ext, attrs);
            return glyphPixmap(icon.glyph, tok(icon.color), 32, 1);
        };
        const QPixmap folder = typeIcon({}, qtx::kDir), jpg = typeIcon(u"JPG", 0);
        QCOMPARE(folder.size(), QSize(32, 32));
        QVERIFY(folder.toImage() != jpg.toImage());
        QVERIFY(jpg.toImage() != typeIcon(u"cpp", 0).toImage());
        QCOMPARE(typeIcon(u"jpg", 0).cacheKey(), jpg.cacheKey());
        Theme::instance().setMode(Theme::Mode::Dark);
        QVERIFY(typeIcon(u"jpg", 0).toImage() != jpg.toImage());
        Theme::instance().setMode(Theme::Mode::Light);
        QVERIFY(ImageStore::hasThumbnail(u"JPG"));
        QVERIFY(!ImageStore::hasThumbnail(u"txt"));
    }

    void speed200Thumbnails()
    {
        QImage photo(4000, 3000, QImage::Format_RGB32);
        quint32 noise = 1;
        for (int y = 0; y < photo.height(); ++y) {
            auto *line = reinterpret_cast<QRgb *>(photo.scanLine(y));
            for (int x = 0; x < photo.width(); ++x) {
                noise = noise * 1664525 + 1013904223;
                line[x] = qRgb(int(x / 16 + noise % 13), int(y / 12 + noise % 7), int((x ^ y) / 20));
            }
        }
        const QByteArray jpeg = encoded(photo, "JPG");
        QVector<ImageKey> keys;
        for (int i = 0; i < 200; ++i)
            keys.push_back({write(QStringLiteral("p%1.jpg").arg(i), jpeg), 1, 96, true});
        qtx::Jobs jobs(poster());
        ImageStore store(jobs);
        QElapsedTimer t;
        qint64 first = 0;
        connect(&store, &ImageStore::ready, this, [&] { first = first ? first : t.elapsed(); });
        t.start();
        store.want(keys);
        qint64 worst = 0;
        while (!store.idle() && t.elapsed() < 60'000) {
            QElapsedTimer turn;
            turn.start();
            QCoreApplication::processEvents(QEventLoop::AllEvents);
            worst = qMax(worst, turn.nsecsElapsed() / 1000);
            QThread::usleep(500);
        }
        QVERIFY(store.idle());
        qInfo("200 thumbnails of %lld KB, 12 MP JPEGs: first %lld ms, all %lld ms; longest UI turn %.2f ms",
              qint64(jpeg.size() / 1024), first, t.elapsed(), double(worst) / 1000);
    }
};

QTEST_MAIN(TestImages)
#include "tst_images.moc"

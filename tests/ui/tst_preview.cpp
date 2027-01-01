#include "core/types.h"
#include "preview/panels.h"
#include "preview/previewpane.h"
#include "preview/textdecode.h"
#include "theme/theme.h"

#include <QAbstractButton>
#include <QBuffer>
#include <QDir>
#include <QLabel>
#include <QLibraryInfo>
#include <QPainter>
#include <QPdfWriter>
#include <QPlainTextEdit>
#include <QProcess>
#include <QSignalSpy>
#include <QSlider>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include <optional>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#endif

using Kind = PreviewContent::Kind;

namespace {

// The longest time the event loop was away while this existed.
class StallMeter : public QObject {
public:
    StallMeter()
    {
        last_.start();
        startTimer(1, Qt::PreciseTimer);
    }
    double worstMs() const { return double(worst_) / 1e6; }

protected:
    void timerEvent(QTimerEvent *) override { worst_ = qMax(worst_, last_.nsecsElapsed()), last_.start(); }

private:
    QElapsedTimer last_;
    qint64 worst_ = 0;
};

// Two frames of 4 x 4, red then blue, 50 ms each.
QByteArray animatedGif()
{
    const auto frame = [](const char *color) {
        // A clear code (4) before every two pixels keeps the codes at 3 bits; 5 ends.
        QVector<int> codes;
        const int c = color[0] == 'r' ? 0 : 1;
        for (int i = 0; i < 16; ++i) {
            if (i % 2 == 0)
                codes << 4;
            codes << c;
        }
        codes << 5;
        QByteArray data;
        quint32 bits = 0;
        int have = 0;
        for (const int code : codes) {
            bits |= quint32(code) << have;
            for (have += 3; have >= 8; have -= 8, bits >>= 8)
                data += char(bits & 0xFF);
        }
        data += char(bits & 0xFF);
        return QByteArray::fromHex("21f90400050000002c000000000400040000" "02") + char(data.size()) + data + '\0';
    };
    return QByteArray("GIF89a") + QByteArray::fromHex("0400040091000" "0" "ff0000" "0000ff" "000000" "ffffff")
           + frame("r") + frame("b") + ';';
}

QByteArray wav(int seconds)
{
    const quint32 rate = 8000, bytes = rate * 2 * quint32(seconds);
    QByteArray w(44 + int(bytes), '\0');
    memcpy(w.data(), "RIFF", 4);
    qToLittleEndian(36 + bytes, w.data() + 4);
    memcpy(w.data() + 8, "WAVEfmt ", 8);
    qToLittleEndian(quint32(16), w.data() + 16);
    qToLittleEndian(quint16(1), w.data() + 20);
    qToLittleEndian(quint16(1), w.data() + 22);
    qToLittleEndian(rate, w.data() + 24);
    qToLittleEndian(rate * 2, w.data() + 28);
    qToLittleEndian(quint16(2), w.data() + 32);
    qToLittleEndian(quint16(16), w.data() + 34);
    memcpy(w.data() + 36, "data", 4);
    qToLittleEndian(bytes, w.data() + 40);
    return w;
}

} // namespace

class TestPreview : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;
    std::optional<qtx::Jobs> jobs_;
    std::optional<PreviewPane> pane_;
    std::optional<QSignalSpy> loaded_;

    PreviewPane::Item write(const QString &name, const QByteArray &bytes)
    {
        QFile file(dir_.filePath(name));
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
            qFatal("cannot write test data");
        return {file.fileName(), 0, quint64(bytes.size()), QDateTime::currentMSecsSinceEpoch()};
    }
    PreviewPane::Item photo(const QString &name, QSize size, const char *format = "JPG")
    {
        QImage image(size, QImage::Format_RGB32);
        QPainter p(&image);
        QLinearGradient g(0, 0, size.width(), size.height());
        g.setColorAt(0, QColor(0xF2C14E));
        g.setColorAt(0.5, QColor(0xD1495B));
        g.setColorAt(1, QColor(0x2E4057));
        p.fillRect(image.rect(), g);
        p.end();
        QByteArray bytes;
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, format);
        return write(name, bytes);
    }
    PreviewPane::Item pdf(const QString &name, int pages)
    {
        QByteArray bytes;
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::WriteOnly);
        {
            QPdfWriter writer(&buffer);
            QPainter p(&writer);
            for (int i = 0; i < pages; ++i) {
                if (i)
                    writer.newPage();
                p.setFont(QFont(p.font().family(), 28));
                p.drawText(600, 1200, QStringLiteral("Quarterly report, page %1").arg(i + 1));
                p.fillRect(600, 1800, 6000, 120, QColor(0x0B6655));
            }
        }
        return write(name, bytes);
    }
    bool preview(const PreviewPane::Item &item)
    {
        loaded_->clear();
        pane_->show({item});
        return !loaded_->isEmpty() || loaded_->wait(10'000);
    }
    QAbstractButton *button(const QString &text)
    {
        for (auto *b : pane_->findChildren<QAbstractButton *>())
            if (b->text() == text)
                return b;
        return nullptr;
    }

private Q_SLOTS:
    void initTestCase()
    {
        QCoreApplication::addLibraryPath(QCoreApplication::applicationDirPath() + QStringLiteral("/../../app"));
        // The only backend whose decoders do not depend on what else is installed.
        if (qEnvironmentVariableIsEmpty("QT_MEDIA_BACKEND"))
            qputenv("QT_MEDIA_BACKEND", "ffmpeg");
        Theme::install(*qApp);
        Theme::instance().setMode(Theme::Mode::Light);
    }
    void init()
    {
        jobs_.emplace([](qtx::Task t) { QMetaObject::invokeMethod(qApp, std::move(t), Qt::QueuedConnection); });
        pane_.emplace(*jobs_, nullptr);
        loaded_.emplace(&*pane_, &PreviewPane::loaded);
        pane_->resize(320, 560);
        pane_->show();
    }
    void cleanup()
    {
        loaded_.reset();
        pane_.reset();
        jobs_.reset();
    }

    void textDecoding()
    {
        const QString greek = QStringLiteral("αβγ line\nnext € ✓\n");
        QCOMPARE(*decodeText(greek.toUtf8(), false), greek);
        QCOMPARE(*decodeText("\xEF\xBB\xBF" + greek.toUtf8(), false), greek);
        const QByteArray le(reinterpret_cast<const char *>(greek.utf16()), greek.size() * 2);
        QCOMPARE(*decodeText("\xFF\xFE" + le, false), greek);
        const QString plain = QStringLiteral("plain UTF-16 without a mark\r\n");
        QByteArray bare(reinterpret_cast<const char *>(plain.utf16()), plain.size() * 2);
        QCOMPARE(*decodeText(bare, false), plain);
        for (qsizetype i = 0; i < bare.size(); i += 2)
            std::swap(bare[i], bare[i + 1]);
        QCOMPARE(*decodeText(bare, false), plain);
        QCOMPARE(*decodeText("caf\xE9 \x80 5 \x93quoted\x94", false), QStringLiteral("café € 5 “quoted”"));
        // Cut in the middle of a character: still UTF-8 if the file goes on.
        QCOMPARE(*decodeText(QStringLiteral("abc €").toUtf8().chopped(1), true), QStringLiteral("abc "));
        QCOMPARE(*decodeText({}, false), QString());
        QVERIFY(!decodeText(QByteArray("\x7F" "ELF\x02\x01\x01\0\0\0\0\0\x03\0\x3E\0", 16), false));
        QVERIFY(!decodeText(QByteArray(300, '\x01'), false));
        QByteArray noise;
        for (quint32 i = 0, r = 1; i < 4000; ++i)
            noise += char((r = r * 1664525 + 1013904223) >> 24);
        QVERIFY(!decodeText(noise, true));
    }

    void longLinesAreBroken()
    {
        const QString broken = breakLongLines(QStringLiteral("short\n") + QString(4500, u'x') + QStringLiteral("\nend"));
        QCOMPARE(broken, QStringLiteral("short\n") + QString(2000, u'x') + u'\n' + QString(2000, u'x') + u'\n'
                             + QString(500, u'x') + QStringLiteral("\nend"));
        QCOMPARE(breakLongLines(QStringLiteral("a\n\nb\n")), QStringLiteral("a\n\nb\n"));
    }

    void wordingWithoutAFile()
    {
        QCOMPARE(pane_->message(), QStringLiteral("Select a file to preview it."));
        QCOMPARE(pane_->detailsText(), QString());
        pane_->show({{QStringLiteral("/a"), 0, 1'000'000, 1}, {QStringLiteral("/b"), 0, 234'567, 1}, {QStringLiteral("/c"), qtx::kDir, UINT64_MAX, 1}});
        QTRY_VERIFY(pane_->message().startsWith(QStringLiteral("3 items, 1.2 MB")));
        pane_->show(QVector<PreviewPane::Item>{});
        QCOMPARE(pane_->message(), QStringLiteral("Select a file to preview it."));
    }

    void imageWithDetails()
    {
        QVERIFY(preview(photo(QStringLiteral("Holiday.jpg"), {2400, 1600})));
        QCOMPARE(pane_->kind(), Kind::Image);
        QVERIFY(pane_->findChild<ImageCanvas *>()->hasImage());
        const QString details = pane_->detailsText();
        for (const QString &part : {QStringLiteral("Holiday.jpg"), QStringLiteral("Type"), QStringLiteral("JPEG image"),
                                    QStringLiteral("Size"), QStringLiteral("Modified"), QStringLiteral("Today"),
                                    QStringLiteral("Dimensions"), QStringLiteral("2400 × 1600"), QStringLiteral("Location"), QDir::toNativeSeparators(dir_.path())})
            QVERIFY2(details.contains(part), qPrintable(part + QLatin1Char('|') + details));
    }

    void svgAndAnimation()
    {
        QVERIFY(preview(write(QStringLiteral("logo.svg"), "<svg xmlns='http://www.w3.org/2000/svg' width='10' height='10'>"
                                                          "<circle cx='5' cy='5' r='5' fill='#0B6655'/></svg>")));
        QCOMPARE(pane_->kind(), Kind::Image);
        auto *canvas = pane_->findChild<ImageCanvas *>();
        QCOMPARE(canvas->grab().toImage().pixelColor(canvas->rect().center()), QColor(0x0B6655)); // scaled up

        QVERIFY(preview(write(QStringLiteral("move.gif"), animatedGif())));
        QCOMPARE(pane_->kind(), Kind::Animation);
        QSet<QRgb> colours;
        for (int i = 0; i < 40 && colours.size() < 2; ++i) {
            colours.insert(canvas->grab().toImage().pixel(canvas->rect().center()));
            QTest::qWait(10);
        }
        QCOMPARE(colours, (QSet<QRgb>{qRgb(255, 0, 0), qRgb(0, 0, 255)}));
    }

    void text()
    {
        QVERIFY(preview(write(QStringLiteral("main.cpp"), "int main()\n{\n\treturn 0;\n}\n")));
        QCOMPARE(pane_->kind(), Kind::Text);
        auto *edit = pane_->findChild<QPlainTextEdit *>();
        QCOMPARE(edit->toPlainText(), QStringLiteral("int main()\n{\n\treturn 0;\n}\n"));
        QVERIFY(edit->isReadOnly());
        auto *footer = pane_->findChild<TextPanel *>()->findChild<QLabel *>();
        QCOMPARE(footer->text(), QStringLiteral("Showing the first 256 KB"));
        QVERIFY(!footer->isVisible());
        QVERIFY(preview(write(QStringLiteral("big.log"), QByteArray("0123456789abcde\n").repeated(20'000))));
        QCOMPARE(edit->toPlainText().size(), 256 * 1024);
        QVERIFY(footer->isVisible());
        QVERIFY(preview(write(QStringLiteral("empty-lines.txt"), QByteArray(60'000, '\n'))));
        QCOMPARE(footer->text(), QStringLiteral("Showing the first %L1 lines").arg(50'000));
        QVERIFY(preview(write(QStringLiteral("README"), "no extension")));
        QCOMPARE(pane_->kind(), Kind::Text);
    }

    void textDoesNotStallTheUi()
    {
        pane_->show();
        QVERIFY(preview(write(QStringLiteral("warm.txt"), "x")));
        for (const auto &[name, bytes] : {std::pair{QStringLiteral("one-line.json"), QByteArray(600'000, 'x')},
                                          std::pair{QStringLiteral("newlines.txt"), QByteArray(600'000, '\n')}}) {
            const auto item = write(name, bytes);
            StallMeter meter;
            QVERIFY(preview(item));
            QTest::qWait(50);
            const auto next = write(QStringLiteral("after.txt"), "x");
            QVERIFY(preview(next)); // letting go of the large one counts as well
            QTest::qWait(50);
            qInfo("%s: longest stall %.1f ms", qPrintable(name), meter.worstMs());
            QVERIFY(meter.worstMs() < 250); // the goal is 50; loose, because the machine is shared
        }
    }

    void withoutAPreview()
    {
        QVERIFY(preview(write(QStringLiteral("tool.exe"), QByteArray("MZ\x90\0\x03\0\0\0", 8).repeated(50))));
        QCOMPARE(pane_->message(), QStringLiteral("No preview for this type."));
        QVERIFY(preview(write(QStringLiteral("cut.png"), QByteArray::fromHex("89504e470d0a1a0a0000000d49484452"))));
        QCOMPARE(pane_->message(), QStringLiteral("This file couldn't be previewed."));
        QVERIFY(preview({dir_.filePath(QStringLiteral("gone.txt")), 0, 5, 1}));
        QCOMPARE(pane_->message(), QStringLiteral("This file couldn't be previewed."));
        QVERIFY(preview({dir_.path(), qtx::kDir, 0, QDateTime::currentMSecsSinceEpoch()}));
        QCOMPARE(pane_->kind(), Kind::Info);
        QVERIFY(pane_->detailsText().contains(QStringLiteral("Folder")));
        QVERIFY(!pane_->detailsText().contains(QStringLiteral("Size")));
        const auto cloud = photo(QStringLiteral("cloud.jpg"), {50, 50});
        QVERIFY(preview({cloud.path, qtx::kCloudOnly, cloud.size, cloud.mtimeMs}));
        QCOMPARE(pane_->kind(), Kind::OnlineOnly);
    }

#ifdef Q_OS_UNIX
    void specialAndUnreadableFilesDoNotHang()
    {
        for (const char *name : {"pipe.txt", "pipe.jpg", "pipe.mp3", "pipe.pdf", "pipe"}) {
            const QString path = dir_.filePath(QLatin1String(name));
            QCOMPARE(::mkfifo(QFile::encodeName(path).constData(), 0600), 0);
            StallMeter meter;
            QElapsedTimer t;
            t.start();
            QVERIFY(preview({path, 0, 0, 1}));
            QVERIFY(t.elapsed() < 2000);
            QCOMPARE(pane_->message(), QStringLiteral("No preview for this type."));
            QVERIFY(meter.worstMs() < 250);
        }
        auto secret = write(QStringLiteral("secret.txt"), "x");
        QVERIFY(QFile::setPermissions(secret.path, {}));
        if (::geteuid() == 0) // root may read everything; this opens, but reading it fails
            secret.path = QStringLiteral("/proc/self/mem");
        QVERIFY(preview(secret));
        QCOMPARE(pane_->message(), QStringLiteral("This file couldn't be previewed."));
    }
#endif

    void fastSelectionChanges()
    {
        QVector<PreviewPane::Item> items;
        for (int i = 0; i < 12; ++i)
            items.push_back(photo(QStringLiteral("fast%1.png").arg(i), {2500 + i, 2000}, "PNG"));
        StallMeter meter;
        // Faster than the settle time: nothing but the last one is loaded.
        loaded_->clear();
        for (const auto &item : std::as_const(items)) {
            pane_->show({item});
            QTest::qWait(5);
        }
        QTRY_COMPARE(loaded_->count(), 1);
        QCOMPARE(loaded_->first()[0].toString(), items.back().path);
        // Slower: each load starts and is overtaken while it decodes.
        loaded_->clear();
        for (int i = 0; i < 6; ++i) {
            pane_->show({items[i]});
            QTest::qWait(85);
        }
        QTRY_VERIFY(!pane_->isLoading());
        QCOMPARE(loaded_->last()[0].toString(), items[5].path);
        QVERIFY(pane_->detailsText().contains(QStringLiteral("2505 × 2000")));
        QTest::qWait(150);
        QCOMPARE(loaded_->last()[0].toString(), items[5].path); // and nothing old comes late
        qInfo("longest stall while changing the selection: %.1f ms", meter.worstMs());
        QVERIFY(meter.worstMs() < 250);
        pane_->show({items[0]}); // destroyed halfway by cleanup()
        QTest::qWait(90);
    }

    void hiddenPaneHoldsNothing()
    {
        QVERIFY(preview(photo(QStringLiteral("a.jpg"), {600, 400})));
        pane_->hide();
        QVERIFY(!pane_->findChild<ImageCanvas *>()->hasImage());
        loaded_->clear();
        pane_->show({photo(QStringLiteral("b.jpg"), {600, 400})});
        QTest::qWait(200);
        QCOMPARE(loaded_->count(), 0);
        pane_->show();
        QTRY_COMPARE(loaded_->count(), 1);
        QVERIFY(pane_->detailsText().contains(QStringLiteral("b.jpg")));
    }

    void enlarged()
    {
        QVERIFY(preview(photo(QStringLiteral("big.jpg"), {3000, 2000})));
        QSignalSpy close(&*pane_, &PreviewPane::closeEnlargedRequested), browse(&*pane_, &PreviewPane::browseRequested);
        QTest::keyClick(&*pane_, Qt::Key_Space);
        QCOMPARE(close.count(), 0);
        pane_->setEnlarged(true);
        pane_->resize(1000, 700);
        QVERIFY(loaded_->wait()); // decoded again, sharper
        auto *canvas = pane_->findChild<ImageCanvas *>();
        QVERIFY(canvas->width() == 1000);
        QCOMPARE(pane_->detailsText().trimmed(), QStringLiteral("big.jpg"));
        QTest::keyClick(&*pane_, Qt::Key_Down);
        QCOMPARE(browse.count(), 1);
        QCOMPARE(browse[0][0].value<Qt::Key>(), Qt::Key_Down);
        QTest::keyClick(&*pane_, Qt::Key_Space);
        QTest::keyClick(&*pane_, Qt::Key_Escape);
        QCOMPARE(close.count(), 2);
        QVERIFY(preview(write(QStringLiteral("t.txt"), "text")));
        QTest::keyClick(pane_->findChild<QPlainTextEdit *>(), Qt::Key_Space);
        QCOMPARE(close.count(), 3);
    }

    void pdfPages()
    {
        const auto item = pdf(QStringLiteral("report.pdf"), 12);
        StallMeter meter;
        QVERIFY(preview(item));
        if (pane_->kind() == Kind::NoPdf) {
            QCOMPARE(pane_->message(), QStringLiteral("PDF preview isn't included in this build."));
            QSKIP("built without Qt PDF");
        }
        QCOMPARE(pane_->kind(), Kind::Pdf);
        auto *panel = pane_->findChild<PdfPanel *>();
        QCOMPARE(panel->pageText(), QStringLiteral("Page 1 of 12"));
        QVERIFY(!button(QStringLiteral("Previous"))->isEnabled());
        button(QStringLiteral("Next"))->click();
        QCOMPARE(panel->pageText(), QStringLiteral("Page 2 of 12"));
        QVERIFY(button(QStringLiteral("Previous"))->isEnabled());
        button(QStringLiteral("Fit width"))->click();
        QTest::qWait(100);
        qInfo("first PDF: longest stall %.1f ms", meter.worstMs());
        QVERIFY(preview(pdf(QStringLiteral("other.pdf"), 1)));
        QCOMPARE(panel->pageText(), QStringLiteral("Page 1 of 1"));
        QVERIFY(!button(QStringLiteral("Next"))->isEnabled());
        QVERIFY(preview(write(QStringLiteral("bad.pdf"), "%PDF-1.4 and nothing else")));
        QCOMPARE(pane_->message(), QStringLiteral("This file couldn't be previewed."));
    }

    void audio()
    {
        const auto item = write(QStringLiteral("tone.wav"), wav(7));
        StallMeter meter;
        QVERIFY(preview(item));
        if (pane_->kind() == Kind::NoPlayer) {
            QCOMPARE(pane_->message(), QStringLiteral("Media preview isn't included in this build."));
            QSKIP("built without Qt Multimedia");
        }
        QCOMPARE(pane_->kind(), Kind::Audio);
        QTRY_VERIFY(pane_->detailsText().contains(QStringLiteral("0:07")));
        qInfo("first audio file: longest stall %.1f ms", meter.worstMs());
        auto *seek = pane_->findChild<QSlider *>();
        QCOMPARE(seek->maximum(), 7000);
        QTest::mouseClick(seek, Qt::LeftButton, {}, QPoint(seek->width() / 2, seek->height() / 2));
        QVERIFY(qAbs(seek->value() - 3500) < 300);
        QVERIFY(button(QStringLiteral("Play"))); // it never starts by itself
        QVERIFY(preview(write(QStringLiteral("bad.mp3"), "this is not music")));
        QTRY_COMPARE(pane_->message(), QStringLiteral("This file couldn't be previewed."));
    }

    // Each of Qt's media backends has its own idea of what a player needs before it loads a
    // file, and a process can only use one of them.
    void audioWithEveryBackend_data()
    {
        QTest::addColumn<QString>("backend");
        const QDir plugins(QLibraryInfo::path(QLibraryInfo::PluginsPath) + QStringLiteral("/multimedia"));
        for (const char *name : {"ffmpeg", "gstreamer", "windows", "darwin"}) {
            const QString backend = QString::fromLatin1(name);
            if (!plugins.entryList({QLatin1Char('*') + backend + QStringLiteral("mediaplugin*")}, QDir::Files).isEmpty())
                QTest::newRow(name) << backend;
        }
    }
    void audioWithEveryBackend()
    {
        if (QTest::currentDataTag() == nullptr)
            QSKIP("no media backend is installed");
        QFETCH(QString, backend);
        QProcess again;
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("QT_MEDIA_BACKEND"), backend);
        again.setProcessEnvironment(environment);
        again.setProcessChannelMode(QProcess::MergedChannels);
        again.start(QCoreApplication::applicationFilePath(), {QStringLiteral("audio")});
        QVERIFY(again.waitForFinished(60'000));
        QVERIFY2(again.exitStatus() == QProcess::NormalExit && again.exitCode() == 0, again.readAll().constData());
    }

    // QTX_SHOTS=/folder saves what each kind looks like. QTX_VIDEO names a video to use.
    void screenshots()
    {
        const QString out = qEnvironmentVariable("QTX_SHOTS");
        if (out.isEmpty())
            QSKIP("QTX_SHOTS is not set");
        QDir().mkpath(out);
        QVector<std::pair<QString, QVector<PreviewPane::Item>>> shots = {
            {QStringLiteral("none"), {}},
            {QStringLiteral("image"), {photo(QStringLiteral("A rather long photo name from the summer holiday 2026 (edited, final).jpg"), {2400, 1600})}},
            {QStringLiteral("svg"), {write(QStringLiteral("logo.svg"), "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='60'>"
                "<rect width='100' height='60' rx='8' fill='#0B6655'/><circle cx='50' cy='30' r='20' fill='#F6DD8B'/></svg>")}},
            {QStringLiteral("gif"), {write(QStringLiteral("move.gif"), animatedGif())}},
            {QStringLiteral("text"), {write(QStringLiteral("server.log"), QByteArray("2027-01-01 12:00:01 INFO  request served in 12 ms\n").repeated(6000))}},
            {QStringLiteral("audio"), {write(QStringLiteral("Morning song.wav"), wav(185))}},
            {QStringLiteral("pdf"), {pdf(QStringLiteral("report.pdf"), 12)}},
            {QStringLiteral("folder"), {{dir_.path(), qtx::kDir, 52'000'000, QDateTime::currentMSecsSinceEpoch()}}},
            {QStringLiteral("unsupported"), {write(QStringLiteral("tool.exe"), QByteArray(5000, '\0'))}},
            {QStringLiteral("failed"), {write(QStringLiteral("cut.png"), "nothing")}},
            {QStringLiteral("several"), {{QStringLiteral("/a"), 0, 1'200'000, 1}, {QStringLiteral("/b"), 0, 99'000, 1}}},
        };
        if (const QString video = qEnvironmentVariable("QTX_VIDEO"); !video.isEmpty())
            shots.push_back({QStringLiteral("video"), {{video, 0, quint64(QFileInfo(video).size()), QDateTime::currentMSecsSinceEpoch()}}});
        for (const auto mode : {Theme::Mode::Light, Theme::Mode::Dark}) {
            Theme::instance().setMode(mode);
            for (const auto &[name, items] : shots) {
                pane_->show(items);
                QTest::qWait(items.isEmpty() ? 20 : 900);
                const QPixmap shot = QGuiApplication::platformName() == QLatin1String("xcb")
                                         ? pane_->screen()->grabWindow(pane_->winId()) : pane_->grab();
                shot.save(QStringLiteral("%1/preview-%2-%3.png").arg(out, name,
                    mode == Theme::Mode::Dark ? QStringLiteral("dark") : QStringLiteral("light")));
            }
        }
        pane_->setEnlarged(true);
        pane_->resize(1000, 640);
        pane_->show({shots[1].second});
        QTest::qWait(900);
        pane_->grab().save(out + QStringLiteral("/preview-enlarged-dark.png"));
        Theme::instance().setMode(Theme::Mode::Light);
    }
};

QTEST_MAIN(TestPreview)
#include "tst_preview.moc"

#include "ops/clipboard.h"
#include "ops/conflictdialog.h"
#include "ops/opscontroller.h"
#include "ops/optext.h"
#include "ops/progressstrip.h"
#include "theme/theme.h"

#include <QPushButton>
#include <QClipboard>
#include <QMimeData>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>
#include <QtTest>

using namespace Qt::StringLiterals;

// The longest turn of the event loop while this existed. Counts the processor time of this
// thread where the system can tell it, so that other programs make no difference.
class TurnMeter : public QObject {
public:
    TurnMeter()
    {
        startTimer(0, Qt::PreciseTimer);
        last_ = now();
    }
    double worstMs()
    {
        look();
        return worst_;
    }

protected:
    void timerEvent(QTimerEvent *) override { look(); }

private:
    void look()
    {
        const double t = now();
        worst_ = qMax(worst_, t - last_);
        last_ = t;
    }
    static double now()
    {
#ifdef Q_OS_LINUX
        timespec t;
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
        return double(t.tv_sec) * 1e3 + double(t.tv_nsec) / 1e6;
#else
        static QElapsedTimer clock = [] { QElapsedTimer c; c.start(); return c; }();
        return double(clock.nsecsElapsed()) / 1e6;
#endif
    }
    double last_ = 0, worst_ = 0;
};

class TestOps : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> dir_;
    std::unique_ptr<QWidget> window_;
    OpsController *ops_ = nullptr;

    QString at(const QString &p) const { return QDir::toNativeSeparators(dir_->filePath(p)); }
    void write(const QString &p, const QByteArray &data)
    {
        QDir().mkpath(QFileInfo(at(p)).path());
        QFile f(at(p));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(data);
    }
    QByteArray read(const QString &p) const
    {
        QFile f(at(p));
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<missing>");
    }
    bool settled() { return QTest::qWaitFor([this] { return !ops_->busy(); }, 10000); }
    template <typename T = OpDialog>
    T *dialog()
    {
        T *found = nullptr;
        (void)QTest::qWaitFor([&] {
            for (T *d : window_->findChildren<T *>()) {
                if (d->isVisible())
                    found = d;
            }
            return found != nullptr;
        }, 5000);
        return found;
    }
    void press(QDialog *d, const char *name) { d->findChild<QPushButton *>(QLatin1String(name))->click(); }
    void shot(QWidget *w, const QString &name)
    {
        const QString out = qEnvironmentVariable("QTX_SHOTS");
        if (out.isEmpty())
            return;
        for (const auto mode : {Theme::Mode::Light, Theme::Mode::Dark}) {
            Theme::instance().setMode(mode);
            QTest::qWait(20);
            QImage image(w->size() * 2, QImage::Format_ARGB32);
            image.setDevicePixelRatio(2);
            w->render(&image);
            QVERIFY(image.save(out + u'/' + name + (mode == Theme::Mode::Dark ? u"-dark.png"_s : u"-light.png"_s)));
        }
    }

private Q_SLOTS:
    void initTestCase() { Theme::install(*qApp); }
    void init()
    {
        dir_ = std::make_unique<QTemporaryDir>();
        qputenv("XDG_DATA_HOME", at(u"xdg"_s).toUtf8());
        QDir().mkpath(at(u"xdg"_s));
        QDir().mkpath(at(u"Backup"_s));
        window_ = std::make_unique<QWidget>();
        window_->resize(900, 600);
        window_->show();
        ops_ = new OpsController(window_.get());
    }
    void cleanup() { window_.reset(); }

    void copyAndPaste()
    {
        write(u"a.txt"_s, "one");
        QSignalSpy finished(ops_, &OpsController::finished), message(ops_, &OpsController::message);
        ops_->copy({at(u"a.txt"_s)});
        QVERIFY(ops_->canPaste() && !ops_->isCut(at(u"a.txt"_s)));
        ops_->paste(at(u"Backup"_s));
        QCOMPARE(read(u"Backup/a.txt"_s), QByteArray("<missing>")); // nothing happens on the UI thread
        QVERIFY(settled());
        QCOMPARE(read(u"Backup/a.txt"_s), QByteArray("one"));
        QCOMPARE(finished.size(), 1);
        QCOMPARE(finished[0][1].toString(), at(u"Backup/a.txt"_s));
        QCOMPARE(message.size(), 1);
        QCOMPARE(message[0][0].toString(), u"Copied 1 item"_s);
        QVERIFY(message[0][1].toBool() && ops_->canUndo());
        ops_->undo();
        QVERIFY(settled());
        QVERIFY(!QFile::exists(at(u"Backup/a.txt"_s)));
        QCOMPARE(message.last()[0].toString(), u"Copy undone"_s);
        ops_->redo();
        QVERIFY(settled());
        QCOMPARE(read(u"Backup/a.txt"_s), QByteArray("one"));
        ops_->paste(dir_->path()); // beside the original: a duplicate
        QVERIFY(settled());
        QCOMPARE(read(u"a (2).txt"_s), QByteArray("one"));
    }

    void cutAndPaste()
    {
        write(u"a.txt"_s, "one");
        ops_->cut({at(u"a.txt"_s)});
        QVERIFY(ops_->isCut(at(u"a.txt"_s)));
        ops_->paste(at(u"Backup"_s));
        QVERIFY(settled());
        QCOMPARE(read(u"Backup/a.txt"_s), QByteArray("one"));
        QVERIFY(!QFile::exists(at(u"a.txt"_s)) && !ops_->canPaste() && !ops_->isCut(at(u"a.txt"_s)));
    }

    void pasteClearsOnlyItsOwnCut()
    {
        write(u"a"_s, "new");
        write(u"Backup/a"_s, "old");
        ops_->cut({at(u"a"_s)});
        ops_->paste(at(u"Backup"_s));
        auto *d = dialog<ConflictDialog>();
        QVERIFY(d);
        QGuiApplication::clipboard()->setText(u"copied while the question was open"_s);
        d->list()->setAll(qtx::Policy::Replace);
        press(d, "accept");
        QVERIFY(settled());
        QCOMPARE(read(u"Backup/a"_s), QByteArray("new"));
        QCOMPARE(QGuiApplication::clipboard()->text(), u"copied while the question was open"_s);

        write(u"b"_s, "1");
        write(u"c"_s, "2");
        write(u"Backup/b"_s, "old");
        ops_->cut({at(u"b"_s)});
        ops_->paste(at(u"Backup"_s));
        QVERIFY((d = dialog<ConflictDialog>()));
        ops_->cut({at(u"c"_s)}); // another cut, also of this program
        d->list()->setAll(qtx::Policy::Replace);
        press(d, "accept");
        QVERIFY(settled());
        QVERIFY(ops_->canPaste() && ops_->isCut(at(u"c"_s)));
        ops_->paste(at(u"Backup"_s));
        QVERIFY(settled());
        QCOMPARE(read(u"Backup/c"_s), QByteArray("2"));
        QVERIFY(!ops_->canPaste());
    }

    void undoSaysWhatItCannotRestore()
    {
        for (const QString &n : {u"a"_s, u"b"_s, u"c"_s}) {
            write(n, "new");
            if (n != u"c"_s)
                write(u"Backup/"_s + n, "old");
        }
        QSignalSpy message(ops_, &OpsController::message);
        ops_->copy({at(u"a"_s), at(u"b"_s), at(u"c"_s)});
        ops_->paste(at(u"Backup"_s));
        auto *d = dialog<ConflictDialog>();
        QVERIFY(d);
        d->list()->setAll(qtx::Policy::Replace);
        press(d, "accept");
        QVERIFY(settled());
        ops_->undo();
        QVERIFY(settled());
        QVERIFY(!QFile::exists(at(u"Backup/c"_s)));
        QCOMPARE(read(u"Backup/a"_s), QByteArray("new"));
        QCOMPARE(message.last()[0].toString(), u"Copy undone, but 2 replaced files can't be restored"_s);
    }

    void shutdownReportsItself()
    {
        QVERIFY(ops_->shutdown());
        QVERIFY(qtx::FileOps::allWorkersEnded());
    }

    void hugeSelectionsNeverStall()
    {
        constexpr int kCount = 100'000;
        QFontMetrics(window_->font()).height(); // loads the fonts, which the window did long ago
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
        constexpr double kLimitMs = 160;
#else
        constexpr double kLimitMs = 16;
#endif
        QStringList paths;
        for (int i = 0; i < kCount; ++i) {
            paths << at(u"many/a file with a name of common length "_s + QString::number(i) + u".txt"_s);
            if (i == 0)
                write(u"many/a file with a name of common length 0.txt"_s, {});
            else {
                QFile f(paths.back());
                QVERIFY(f.open(QIODevice::WriteOnly));
            }
        }
        const auto timed = [&](const char *what, const std::function<void()> &act, const std::function<bool()> &until) {
            TurnMeter meter;
            act();
            const bool ok = QTest::qWaitFor(until, 60'000);
            const double ms = meter.worstMs();
            qInfo("%s %d items: longest turn %.1f ms", what, kCount, ms);
            return ok && ms < kLimitMs;
        };
        const QClipboard *board = QGuiApplication::clipboard();
        const auto holds = [&](const char *word) {
            return board->mimeData() && board->mimeData()->data(u"x-special/gnome-copied-files"_s).startsWith(word);
        };
        QVERIFY(timed("copy", [&] { ops_->copy(paths); QVERIFY(ops_->canPaste()); }, [&] { return holds("copy"); }));
        QVERIFY(timed("cut", [&] { ops_->cut(paths); }, [&] { return holds("cut") && ops_->isCut(paths.back()); }));
        QVERIFY(ops_->canPaste() && ops_->isCut(paths.front()));
        QCOMPARE(clipboard::read(board->mimeData()).paths, paths);
        TurnMeter asked;
        for (int i = 0; i < 100; ++i)
            QVERIFY(ops_->canPaste());
        QVERIFY(asked.worstMs() < 1);

        // A cut that is not on the clipboard yet can be pasted all the same.
        write(u"one"_s, "1");
        ops_->copy({at(u"one"_s)});
        ops_->copy(paths);
        ops_->copy({at(u"one"_s)}); // and the last one wins
        QTest::qWait(600);
        QCOMPARE(clipboard::read(board->mimeData()).paths, QStringList{at(u"one"_s)});

        QSignalSpy message(ops_, &OpsController::message);
        ops_->cut(paths);
        QVERIFY(timed("cut and paste", [&] { ops_->paste(at(u"Backup"_s)); }, [&] { return !ops_->busy(); }));
        QVERIFY(QDir(at(u"many"_s)).isEmpty() && !ops_->canPaste());
        QVERIFY(timed("undo", [&] { ops_->undo(); }, [&] { return !ops_->busy(); }));
        QVERIFY(timed("recycle", [&] { ops_->recycle(paths); }, [&] { return !ops_->busy(); }));
        QCOMPARE(message.last()[0].toString(), u"Deleted 100,000 items"_s);
        QVERIFY(QDir(at(u"many"_s)).isEmpty());
        QVERIFY(timed("undo", [&] { ops_->undo(); }, [&] { return !ops_->busy(); }));
        QCOMPARE(QDir(at(u"many"_s)).count() - 2, qsizetype(kCount));
    }

    void clipboardFormats()
    {
#ifdef Q_OS_WIN
        const QStringList paths{u"C:\\tmp\\a b%#\u00e9.txt"_s, u"\\\\server\\share\\\u5199\u771f"_s};
#else
        const QStringList paths{u"/tmp/a b%#\u00e9.txt"_s, u"/tmp/"_s + QChar(0xDCFF)}; // the second: byte FF
#endif
        const std::unique_ptr<QMimeData> cut(clipboard::make(paths, clipboard::Intent::Cut));
        QCOMPARE(clipboard::read(cut.get()).paths, paths);
        QVERIFY(clipboard::read(cut.get()).cut);
        const std::unique_ptr<QMimeData> drag(ops_->mimeFor(paths));
        QCOMPARE(clipboard::read(drag.get()).paths, paths);
        QVERIFY(!clipboard::read(drag.get()).cut);
#ifndef Q_OS_WIN
        QCOMPARE(cut->data(u"x-special/gnome-copied-files"_s),
                 QByteArray("cut\nfile:///tmp/a%20b%25%23%C3%A9.txt\nfile:///tmp/%FF"));
        QCOMPARE(cut->data(u"application/x-kde-cutselection"_s), QByteArray("1"));
        QMimeData kde;
        kde.setUrls({QUrl(u"file:///tmp/x"_s), QUrl(u"https://example.org/y"_s)});
        kde.setData(u"application/x-kde-cutselection"_s, "1");
        QCOMPARE(clipboard::read(&kde).paths, QStringList{u"/tmp/x"_s});
        QVERIFY(clipboard::read(&kde).cut);
        QMimeData gnome;
        gnome.setData(u"x-special/gnome-copied-files"_s, "copy\nfile:///tmp/z");
        QCOMPARE(clipboard::read(&gnome).paths, QStringList{u"/tmp/z"_s});
#endif
    }

    void dropMovesAndCopies()
    {
        write(u"a"_s, "1");
        write(u"b"_s, "2");
        const std::unique_ptr<QMimeData> a(ops_->mimeFor({at(u"a"_s)})), b(ops_->mimeFor({at(u"b"_s)}));
        ops_->drop(a.get(), Qt::MoveAction, at(u"Backup"_s));
        ops_->drop(b.get(), Qt::CopyAction, at(u"Backup"_s));
        ops_->drop(b.get(), Qt::MoveAction, dir_->path()); // where it is already
        QVERIFY(settled());
        QCOMPARE(read(u"Backup/a"_s) + read(u"Backup/b"_s) + read(u"b"_s), QByteArray("122"));
        QVERIFY(!QFile::exists(at(u"a"_s)));
    }

    void conflictsAreAskedOnce()
    {
        for (const QString &n : {u"Budget 2027.xlsx"_s, u"notes.txt"_s, u"photos/summer.jpg"_s, u"mixed"_s, u"Annual report with a very long name that needs to be shortened.pdf"_s}) {
            write(u"src/"_s + n, QByteArray(n.size() * 90000, 'n'));
            if (n != u"mixed"_s)
                write(u"Backup/"_s + n, "old");
        }
        QDir().mkpath(at(u"Backup/mixed"_s));
        QFile old(at(u"Backup/notes.txt"_s));
        QVERIFY(old.open(QIODevice::ReadWrite));
        old.setFileTime(QDateTime::currentDateTime().addDays(-1), QFileDevice::FileModificationTime);
        old.close();
        QStringList sources;
        for (const QFileInfo &i : QDir(at(u"src"_s)).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot))
            sources << i.filePath();
        ops_->copy(sources);
        ops_->paste(at(u"Backup"_s));
        auto *d = dialog<ConflictDialog>();
        QVERIFY(d);
        QCOMPARE(d->windowTitle(), u"Backup already has 5 of these items"_s);
        QCOMPARE(d->width(), 520);
        QCOMPARE(d->list()->count(), 5);
        QCOMPARE(d->list()->policy(0), qtx::Policy::Skip);
        d->list()->setAll(qtx::Policy::Replace);
        QCOMPARE(d->list()->policy(2), qtx::Policy::Skip); // a file cannot replace the folder "mixed"
        QTest::keyClick(d->list(), Qt::Key_Right);
        d->list()->setPolicy(3, qtx::Policy::KeepBoth);
        shot(d, u"conflict"_s);
        d->list()->setAll(qtx::Policy::Skip);
        d->list()->setPolicy(3, qtx::Policy::KeepBoth);
        press(d, "accept");
        QVERIFY(QTest::qWaitFor([&] { return QFile::exists(at(u"Backup/notes (2).txt"_s)); }));
        QVERIFY(settled());
        QCOMPARE(read(u"Backup/notes.txt"_s), QByteArray("old"));
        QCOMPARE(read(u"Backup/Budget 2027.xlsx"_s), QByteArray("old"));
        ops_->paste(at(u"Backup"_s));
        QVERIFY((d = dialog<ConflictDialog>()));
        const int before = int(QDir(at(u"Backup"_s)).count());
        d->list()->setAll(qtx::Policy::Replace);
        press(d, "reject");
        QVERIFY(settled());
        QCOMPARE(int(QDir(at(u"Backup"_s)).count()), before);
        QCOMPARE(read(u"Backup/notes.txt"_s), QByteArray("old"));
    }

    void deleteAndUndo()
    {
        write(u"a"_s, "1");
        write(u"b"_s, "2");
        QSignalSpy message(ops_, &OpsController::message);
        ops_->recycle({at(u"a"_s), at(u"b"_s)});
        QVERIFY(settled());
        QCOMPARE(message.last()[0].toString(), u"Deleted 2 items"_s);
        QVERIFY(!QFile::exists(at(u"a"_s)));
        ops_->undo();
        QVERIFY(settled());
        QCOMPARE(read(u"a"_s) + read(u"b"_s), QByteArray("12"));

        ops_->deleteForever({at(u"a"_s)});
        OpDialog *d = dialog();
        QVERIFY(d);
        QCOMPARE(d->windowTitle(), u"Permanently delete a?"_s);
        QCOMPARE(d->focusWidget()->objectName(), u"reject"_s); // Enter must not delete
        shot(d, u"delete"_s);
        press(d, "reject");
        QVERIFY(QFile::exists(at(u"a"_s)));
        QTRY_VERIFY(!d || !window_->findChild<OpDialog *>());
        ops_->deleteForever({at(u"a"_s)});
        QVERIFY((d = dialog()));
        press(d, "accept");
        QVERIFY(settled());
        QVERIFY(!QFile::exists(at(u"a"_s)) && QFile::exists(at(u"b"_s)));
    }

    void noBinAsksBeforeDeleting()
    {
        write(u"xdg/Trash/files/x"_s, "1"); // what is in the bin cannot go there again
        QString path = at(u"xdg/Trash/files/x"_s);
#ifdef Q_OS_WIN // and a network share has no bin: C:\... through the administrator's share
        path = u"\\\\localhost\\"_s + path[0] + u'$' + path.mid(2);
        if (!QFile::exists(path) && !qEnvironmentVariableIsSet("QTX_REAL_WINDOWS"))
            QSKIP("needs an administrator, whom Windows gives the share C$");
        QVERIFY(QFile::exists(path));
#endif
        ops_->recycle({path});
        OpDialog *d = dialog();
        QVERIFY(d);
        QVERIFY(QFile::exists(at(u"xdg/Trash/files/x"_s)));
        QCOMPARE(d->windowTitle(), u"Permanently delete x?"_s);
        press(d, "accept");
        QVERIFY(settled());
        QVERIFY(!QFile::exists(at(u"xdg/Trash/files/x"_s)));
    }

    void newFolderTwice()
    {
        QSignalSpy finished(ops_, &OpsController::finished);
        ops_->newFolder(dir_->path());
        QVERIFY(settled());
        ops_->newFolder(dir_->path());
        QVERIFY(settled());
        QCOMPARE(finished[1][1].toString(), at(u"New folder (2)"_s));
        QVERIFY(QFileInfo(at(u"New folder (2)"_s)).isDir());
    }

    void renaming()
    {
        write(u"a.txt"_s, "1");
        write(u"b.txt"_s, "2");
        QDir().mkpath(at(u"v1.0"_s));
        QSignalSpy failed(ops_, &OpsController::renameFailed);
        ops_->rename(at(u"a.txt"_s), u""_s);
        QCOMPARE(failed.last()[1].toString(), u"Enter a name."_s);
        ops_->rename(at(u"a.txt"_s), u"b.txt"_s);
        QTRY_COMPARE(failed.size(), 2);
        QCOMPARE(failed.last()[1].toString(), u"A file with this name already exists."_s);
        QCOMPARE(read(u"b.txt"_s), QByteArray("2"));
        ops_->rename(at(u"v1.0"_s), u"v1.1"_s); // a folder has no extension
        QTRY_VERIFY(QFileInfo(at(u"v1.1"_s)).isDir());
        ops_->rename(at(u"a.txt"_s), u"c.md"_s);
        OpDialog *d = dialog();
        QVERIFY(d);
        QCOMPARE(d->windowTitle(), u"Change the extension from .txt to .md?"_s);
        press(d, "reject");
        QTRY_COMPARE(read(u"c.txt"_s), QByteArray("1"));
        QVERIFY(settled());
    }

    void failuresStayVisible()
    {
        write(u"d/x"_s, "1");
        QDir().mkpath(at(u"d/in"_s));
        QWidget *strip = ops_->progressStrip();
        QVERIFY(!strip->isVisible());
        const std::unique_ptr<QMimeData> mime(ops_->mimeFor({at(u"d"_s)}));
        ops_->drop(mime.get(), Qt::CopyAction, at(u"d/in"_s));
        QVERIFY(settled());
        QVERIFY(strip->isVisible());
        auto *row = strip->findChild<JobRow *>();
        QCOMPARE(row->title(), u"d couldn't be copied"_s);
        QCOMPARE(row->detail(), u"A folder can't go into itself"_s);
        Q_EMIT row->dismiss();
        QVERIFY(!strip->isVisible());
    }

    void quickJobsShowNoStrip()
    {
        write(u"a"_s, "1");
        ops_->recycle({at(u"a"_s)});
        QVERIFY(settled());
        QTest::qWait(450);
        QVERIFY(!ops_->progressStrip()->isVisible());
    }

    void stripWording()
    {
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
        qtx::OpProgress p{240, 1310, 1288490188, 4294967296, {}};
        QCOMPARE(optext::running(qtx::OpKind::Copy, p, u"Backup"_s, false), u"Copying 240 of 1,310 items to Backup"_s);
        qtx::OpResult r;
        r.done = 1310;
        QCOMPARE(optext::finished(r), u"Copied 1,310 items"_s);
        r.aborted = true;
        r.done = 240;
        QCOMPARE(optext::finished(r), u"Copy cancelled. 240 items were already copied."_s);
        r.problemCount = 4;
        QCOMPARE(optext::failed(r), u"4 items couldn't be copied"_s);

        ProgressStrip strip(window_.get());
        strip.resize(900, 52);
        JobRow *copying = strip.addJob(u"x"_s), *deleting = strip.addJob(u"y"_s), *failed = strip.addJob(u"z"_s);
        for (int i = 0; i < 9; ++i) { // a steady 310 MB/s
            p.bytesDone += 83886080;
            copying->setProgress(optext::running(qtx::OpKind::Copy, p, u"Backup"_s, false), p);
            QTest::qWait(260);
        }
        QVERIFY2(copying->detail().contains(u" left"_s), qPrintable(copying->detail()));
        QVERIFY(copying->detail().startsWith(u"1.9 GB of 4.0 GB, "_s));
        deleting->setProgress(optext::running(qtx::OpKind::Recycle, {7200, 20000, 0, 0, {}}, {}, false),
                              {7200, 20000, 0, 0, "/home/me/IMG_2042.jpg"});
        failed->setFailed(u"4 items couldn't be copied"_s, u"Access denied and others. See Details."_s, true);
        QCOMPARE(strip.height(), 3 * copying->height());
        shot(&strip, u"strip"_s);
    }
};

QTEST_MAIN(TestOps)
#include "tst_ops.moc"

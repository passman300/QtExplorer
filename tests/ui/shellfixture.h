#pragma once

#include "shell/folderpage.h"
#include "shell/mainwindow.h"
#include "theme/theme.h"

#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

inline void writeFile(const QString &path, int bytes)
{
    QFile file(path);
    QVERIFY2(file.open(QIODevice::WriteOnly), qPrintable(path));
    file.write(QByteArray(bytes, 'x'));
}

// A window over a temporary folder; nothing of the user's settings or index is touched.
struct Shell {
    explicit Shell(AppContext::Lister lister = {}) : Shell(AppContext::Options{.cacheDir = {}, .autoIndex = false, .persist = false, .lister = std::move(lister)}) {}
    // ownDrive: the temporary folder is the only drive, so that indexing it is quick.
    explicit Shell(AppContext::Options options, bool ownDrive = false)
    {
        if (options.cacheDir.isEmpty())
            options.cacheDir = dir.filePath(QStringLiteral("cache"));
        QDir(dir.path()).mkdir(QStringLiteral("root"));
        root = QDir::toNativeSeparators(QDir(dir.path()).canonicalPath() + QStringLiteral("/root"));
        if (ownDrive) {
            options.drives = [root = root.toStdString()] {
                platform::Drive drive;
                drive.root = root;
                return std::vector<platform::Drive>{drive};
            };
        }
        context = std::make_unique<AppContext>(options);
        window = new MainWindow(*context);
    }
    ~Shell() { delete window; }

    // Below root, spelled as the program does.
    QString at(const QString &relative) const { return QDir::toNativeSeparators(root + u'/' + relative); }

    bool open(const QString &path)
    {
        window->openPath(path);
        window->show();
        return settled(path);
    }
    bool settled(const QString &path) const
    {
        return QTest::qWaitFor([&] {
            auto &c = window->page().controller();
            return !c.isOpening() && c.path() == path && (window->page().showsState() || (window->view().folder() == path && window->view().snapshot().view->listing->complete));
        }, 5000);
    }

    QTemporaryDir dir;
    QString root;
    std::unique_ptr<AppContext> context;
    QPointer<MainWindow> window;
};

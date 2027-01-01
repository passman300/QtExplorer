#include "shell/application.h"

#include "integration/workspace.h"
#include "shell/addressbar.h"
#include "shell/mainwindow.h"
#include "theme/theme.h"

#include "ops/fileops.h"

#include <QApplication>
#include <QDir>

#include <cstdlib>

int runApplication(int argc, char **argv, std::function<void(MainWindow &)> ready)
{
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("QtExplorer"));
    QApplication::setApplicationName(QStringLiteral("QtExplorer"));
    QApplication::setApplicationVersion(QStringLiteral("2.0.0"));
    Theme::install(app);

    MainWindow::extend = &Workspace::attach;

    int result = 0;
    bool clean = true;
    {
        AppContext context({});
        Theme::instance().setMode(context.settings.theme);
        auto *window = new MainWindow(context); // deletes itself when it is closed
        if (!context.settings.geometry.isEmpty())
            window->restoreGeometry(context.settings.geometry);
        window->fitToScreen();
        if (ready)
            ready(*window);
        const QStringList arguments = QApplication::arguments();
        if (arguments.size() > 1)
            window->openPath(AddressBar::expand(arguments.at(1), QDir::currentPath()));
        else
            window->restoreTabs();
        window->show();
        // The window does not wait for the drives.
        QMetaObject::invokeMethod(&context, &AppContext::refreshDrives, Qt::QueuedConnection);
        result = QApplication::exec();
        for (QWidget *w : QApplication::topLevelWidgets()) { // after a session end, say
            if (qobject_cast<MainWindow *>(w))
                delete w;
        }
        clean = context.shutdown() && qtx::FileOps::allWorkersEnded();
        if (!clean)
            std::_Exit(result); // a worker hangs in the system and still uses the context
    }
    return result;
}

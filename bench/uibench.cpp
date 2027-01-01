// Measures what needs Qt. Started by qtx_bench; prints one sample per line.
//   paint DIR   frames while scrolling a 1200 x 800 window with every module: "<case> <ms>"
//   start DIR   the application itself: "painted" once the folder is on screen
#include "core/os.h"
#include "integration/workspace.h"
#include "shell/application.h"
#include "shell/folderpage.h"
#include "shell/mainwindow.h"
#include "theme/theme.h"
#include "view/fileview.h"
#include "view/format.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QScrollBar>
#include <QStandardPaths>
#include <QTimer>

#include <cstdio>
#include <cstring>

namespace {

int paint(QApplication &app, const QString &path)
{
    QApplication::setApplicationName(QStringLiteral("qtx_uibench"));
    Theme::install(app);
    AppContext context({.cacheDir = {}, .autoIndex = false, .persist = false});
    MainWindow::extend = &Workspace::attach;
    MainWindow window(context);
    window.setAttribute(Qt::WA_DeleteOnClose, false);
    window.resize(1200, 800);
    window.openPath(toQString(qtx::normalizePath(toNative(path))));
    window.show();
    QElapsedTimer waiting;
    waiting.start();
    while (!window.view().snapshot().view || !window.view().snapshot().view->listing->complete) {
        if (waiting.elapsed() > 30000)
            return 1;
        app.processEvents(QEventLoop::WaitForMoreEvents, 50);
    }
    FileView &view = window.view();
    const struct {
        const char *name;
        FileView::Mode mode;
        int step; // pixels per frame; 0 = a page, where no row is in any cache
    } kCases[] = {{"details-scroll", FileView::Mode::Details, 78}, {"details-page", FileView::Mode::Details, 0},
                  {"grid-scroll", FileView::Mode::GridMedium, 78}, {"grid-page", FileView::Mode::GridMedium, 0}};
    for (const auto &c : kCases) {
        view.setMode(c.mode);
        QScrollBar *bar = view.verticalScrollBar();
        bar->setValue(0);
        for (int i = 0; i < 20; ++i) // what the change started, such as thumbnails
            app.processEvents(QEventLoop::AllEvents, 5);
        for (int frame = 0; frame < 300; ++frame) {
            const int step = c.step ? c.step : bar->pageStep();
            QElapsedTimer timer;
            timer.start();
            bar->setValue(bar->value() + step);
            // Delivers the paint events and flushes, like a frame on screen.
            QApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest);
            app.processEvents(QEventLoop::ExcludeUserInputEvents);
            const double ms = double(timer.nsecsElapsed()) / 1e6;
            if (frame >= 5) // glyphs are rasterised once
                std::printf("%s %.4f\n", c.name, ms);
        }
    }
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc != 3)
        return 2;
#ifdef Q_OS_LINUX
    if (!std::strcmp(argv[1], "paint") || (qEnvironmentVariableIsEmpty("DISPLAY") && qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")))
        qputenv("QT_QPA_PLATFORM", "offscreen");
#endif
    if (!std::strcmp(argv[1], "paint")) {
        QApplication app(argc, argv);
        return paint(app, app.arguments().at(2));
    }
    if (std::strcmp(argv[1], "start"))
        return 2;
    QStandardPaths::setTestModeEnabled(true); // leave the user's settings and index alone
    char *arguments[] = {argv[0], argv[2], nullptr};
    return runApplication(2, arguments, [](MainWindow &window) {
        // The page exists after openPath, which comes later, and no folder is read before that.
        QTimer::singleShot(0, &window, [&window] {
            QObject::connect(&window.page(), &FolderPage::opened, &window, [&window](double) {
                std::puts("painted");
                std::fflush(stdout);
                window.close();
            });
        });
    });
}

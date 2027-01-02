// Measures what needs Qt. Started by qtx_bench; prints one sample per line.
//   paint DIR   frames while scrolling a 1200 x 800 window with every module: "<case> <ms>"
//   parts DIR   where the time of a grid page goes: medians of its steps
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
#include <QFontInfo>
#include <QImage>
#include <QPainter>
#include <QScrollBar>
#include <QStandardPaths>
#include <QStaticText>
#include <QTextLayout>
#include <QTimer>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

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

double median(std::vector<double> v)
{
    std::ranges::sort(v);
    return v.empty() ? 0 : v[v.size() / 2];
}

// With and without thumbnails, then the text work of the same names by itself.
int parts(QApplication &app, const QString &path)
{
    QApplication::setApplicationName(QStringLiteral("qtx_uibench"));
    Theme::install(app);
    AppContext context({.cacheDir = {}, .autoIndex = false, .persist = false});
    qtx::ViewPtr names;
    for (const bool thumbnails : {true, false}) {
        MainWindow::extend = thumbnails ? &Workspace::attach : nullptr;
        MainWindow window(context);
        window.setAttribute(Qt::WA_DeleteOnClose, false);
        window.resize(1200, 800);
        window.openPath(toQString(qtx::normalizePath(toNative(path))));
        window.show();
        while (!window.view().snapshot().view || !window.view().snapshot().view->listing->complete)
            app.processEvents(QEventLoop::WaitForMoreEvents, 50);
        FileView &view = window.view();
        names = view.snapshot().view;
        view.setMode(FileView::Mode::GridMedium);
        QScrollBar *bar = view.verticalScrollBar();
        std::vector<double> set, paint, events, cold, warm;
        const auto step = [&](std::vector<double> &into, const auto &body) {
            QElapsedTimer timer;
            timer.start();
            body();
            into.push_back(double(timer.nsecsElapsed()) / 1e6);
        };
        for (int frame = 0; frame < 300; ++frame) {
            step(set, [&] { bar->setValue(bar->value() + bar->pageStep()); });
            step(paint, [&] { QApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest); });
            step(events, [&] { app.processEvents(QEventLoop::ExcludeUserInputEvents); });
        }
        QImage image(view.viewport()->size() * view.devicePixelRatio(), QImage::Format_RGB32);
        image.setDevicePixelRatio(view.devicePixelRatio());
        for (int frame = 0; frame < 200; ++frame) { // the same without the way to the screen
            bar->setValue(bar->value() + bar->pageStep());
            step(cold, [&] { view.viewport()->render(&image); });
            step(warm, [&] { view.viewport()->render(&image); });
            app.processEvents(QEventLoop::ExcludeUserInputEvents);
        }
        std::printf("grid page %s thumbnails, %dx%d: scroll %.2f ms, paint and flush %.2f ms, other events %.2f ms; into an image: new names %.2f ms, known names %.2f ms\n",
                    thumbnails ? "with" : "without", image.width(), image.height(), median(set), median(paint), median(events), median(cold), median(warm));
    }
    const QFont &body = Theme::instance().font(TextStyle::Body);
    const QFontMetricsF fm(body);
    std::vector<double> width, wrap, text, draw;
    QImage image(1200, 800, QImage::Format_RGB32);
    QPainter painter(&image);
    for (uint32_t i = 0; i < 2000 && i < names->rows.size(); ++i) {
        const QString name = toQString(names->listing->name(names->rows[i]));
        const auto step = [&](std::vector<double> &into, const auto &work) {
            QElapsedTimer timer;
            timer.start();
            work();
            into.push_back(double(timer.nsecsElapsed()) / 1e3);
        };
        step(width, [&] { (void)fm.horizontalAdvance(name); });
        step(wrap, [&] {
            QTextLayout layout(name, body);
            layout.beginLayout();
            layout.createLine().setLineWidth(120);
            layout.endLayout();
        });
        QStaticText prepared;
        step(text, [&] {
            prepared.setTextFormat(Qt::PlainText);
            prepared.setPerformanceHint(QStaticText::AggressiveCaching);
            prepared.setText(name);
            prepared.prepare({}, body);
        });
        painter.setFont(body);
        step(draw, [&] { painter.drawStaticText(QPointF(10, 10), prepared); });
    }
    std::printf("per name: width %.1f us, wrap %.1f us, prepare %.1f us, draw %.1f us; font %s %.1f px\n", median(width), median(wrap), median(text),
                median(draw), qPrintable(QFontInfo(body).family()), body.pixelSize() > 0 ? double(body.pixelSize()) : body.pointSizeF());
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc != 3)
        return 2;
#ifdef Q_OS_LINUX
    if (std::strcmp(argv[1], "start") || (qEnvironmentVariableIsEmpty("DISPLAY") && qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")))
        qputenv("QT_QPA_PLATFORM", "offscreen");
#endif
    if (!std::strcmp(argv[1], "paint")) {
        QApplication app(argc, argv);
        return paint(app, app.arguments().at(2));
    }
    if (!std::strcmp(argv[1], "parts")) {
        QApplication app(argc, argv);
        return parts(app, app.arguments().at(2));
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

#include <QApplication>
#include "mainwindow.h"

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);  // This MUST come first!

    app.setApplicationName("QtExplorer");
    app.setApplicationVersion("1.0");

    // "--mft C:" is passed when we relaunch ourselves elevated for MFT indexing.
    QString mftDrive;
    const QStringList args = app.arguments();
    const int at = args.indexOf("--mft");
    if (at >= 0 && at + 1 < args.size())
        mftDrive = args.at(at + 1).left(2);

    MainWindow window(mftDrive);  // Only create widgets AFTER QApplication
    window.show();

    return app.exec();
}

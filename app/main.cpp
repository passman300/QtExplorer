#include "theme/theme.h"

#include <QApplication>

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("QtExplorer"));
    QApplication::setApplicationVersion(QStringLiteral("2.0.0"));
    Theme::install(app);
    return 0;
}

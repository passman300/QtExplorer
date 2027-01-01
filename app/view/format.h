#pragma once

#include <QDate>
#include <QFontMetricsF>
#include <QString>

#include <string>
#include <string_view>

class QUrl;

// Engine text (WTF-8) <-> QString. Lossless in both directions, also for Linux names that
// are not valid UTF-8.
QString toQString(std::string_view);
std::string toNative(const QString &);

QString fileNameOf(const QString &path);      // a root gives the root itself
QString parentOf(const QString &path);        // empty for a root
QString childOf(const QString &dir, const QString &name);
QStringView extensionOf(QStringView name);    // without the dot; empty for dot files

QString formatSize(quint64 bytes);            // 1.2 GB
QString formatDate(qint64 unixMs, QDate today = QDate::currentDate()); // Today 14:32, Yesterday 09:10, 3/14/2025
QString formatLength(qint64 ms);              // 3:07, 1:02:33
QString formatCount(quint64 n);               // 1,310
// The file that a file: URL names, spelled as the rest of the program does.
QString localPathOf(const QUrl &);
QString typeText(QStringView extension, quint16 attrs, bool mount = false); // mount: another drive appears here
QString plural(quint64 n, const char *one, const char *many); // "1 item", "1,310 items"

// Elides in the middle and keeps the extension readable.
QString elideName(const QString &name, const QFontMetricsF &, double width);

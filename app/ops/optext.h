#pragma once

#include "ops/fileops.h"

#include <QString>

#include <string>

// What file operations say, in one place, and the path conversions they share.
namespace optext {

// Names that are not valid UTF-8 survive the round trip.
QString fromEngine(std::string_view path);
std::string toEngine(const QString &path);

QString fileName(const QString &path);
QString number(quint64 n);              // 1,310 in the user's locale
QString items(quint64 n);               // "1 item", "1,310 items"
QString bytes(quint64 n);               // "1.2 GB"
QString date(qint64 ms);                // "Today 14:32", "Yesterday 09:10", then a short date
QString reason(const qtx::OpItem &item);

QString running(qtx::OpKind, const qtx::OpProgress &, const QString &dest, bool undoing);
QString finished(const qtx::OpResult &); // "Copied 1,310 items", or how far a cancelled one got
QString failed(const qtx::OpResult &);   // "4 items couldn't be copied"
QString undone(qtx::OpKind, bool redo);

} // namespace optext

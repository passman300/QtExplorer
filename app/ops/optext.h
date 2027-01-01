#pragma once

#include "ops/fileops.h"

#include <QString>

#include <string>

// What file operations say, in one place.
namespace optext {

QString items(quint64 n);               // "1 item", "1,310 items"
QString reason(const qtx::OpItem &item);

QString running(qtx::OpKind, const qtx::OpProgress &, const QString &dest, bool undoing);
QString finished(const qtx::OpResult &); // "Copied 1,310 items", or how far a cancelled one got
QString failed(const qtx::OpResult &);   // "4 items couldn't be copied"
QString undone(const qtx::OpResult &, bool redo); // names what an undo could not bring back

} // namespace optext

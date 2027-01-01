#pragma once

#include <QStringList>

class QMimeData;

// Files on the clipboard as File Explorer, GNOME and KDE understand them.
namespace clipboard {

struct Files {
    QStringList paths;
    bool cut = false;
};
enum class Intent : uint8_t { Copy, Cut, Drag };
QMimeData *make(const QStringList &paths, Intent);
Files read(const QMimeData *); // no disk access

} // namespace clipboard

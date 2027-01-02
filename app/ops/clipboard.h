#pragma once

#include <QByteArray>
#include <QStringList>
#include <QUrl>

class QMimeData;

// Files on the clipboard as File Explorer, GNOME and KDE understand them.
namespace clipboard {

struct Files {
    QStringList paths;
    bool cut = false;
    QByteArray mark; // tells one copy or cut of this program from every other
};
enum class Intent : uint8_t { Copy, Cut, Drag };
// Takes about 2 us for each path; any thread.
QMimeData *make(const QStringList &paths, Intent, const QByteArray &mark = {});
Files read(const QMimeData *); // no disk access
// By the formats alone, whatever the number of files.
bool hasFiles(const QMimeData *);
QByteArray markOf(const QMimeData *);
// The same for the clipboard itself. On Windows another program can have it open for a moment,
// just after every change, and then it looks empty.
bool holdsFiles();
Files read();

// A share in what make() built. Whoever lets go of it last frees it, which for 100,000 files
// must not be the clipboard on the UI thread.
struct Bulk {
    QByteArray list, gnome;
    QList<QUrl> urls;
};
Bulk bulkOf(const QMimeData *);

} // namespace clipboard

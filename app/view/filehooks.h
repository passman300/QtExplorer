#pragma once

#include <QPixmap>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

class QMimeData;

struct ThumbnailRequest {
    QString path;
    qint64 mtimeMs;
    quint64 size;
    quint16 attrs; // qtx::Attr bits
    int px;        // logical pixels of the square it has to fit
};

// What a FileView asks of other modules. Every function runs on the UI thread, must not
// block, and may be empty: then the feature is off.
struct FileHooks {
    std::function<QMimeData *(const QStringList &paths)> mimeFor;  // enables dragging out
    std::function<bool(const QString &path)> isCut;                // draws the item faded
    std::function<QString(const QString &name)> nameError;         // empty = acceptable
    std::function<bool(const QString &a, const QString &b)> sameVolume; // drop: move or copy by default

    // Only looks; null if it is not there yet. Called while painting.
    std::function<const QPixmap *(const ThumbnailRequest &)> thumbnail;
    // The files on screen, in reading order; replaces the previous request.
    std::function<void(const QVector<ThumbnailRequest> &)> wantThumbnails;
};

#pragma once

#include "core/jobs.h"

#include <QCache>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QPixmap>
#include <QSet>
#include <QTimer>
#include <QVector>

struct ImageKey {
    QString path;
    int64_t mtimeMs;
    int px;         // longest side, device pixels
    bool thumbnail; // false: the file's own icon (exe, ico, lnk)
    bool operator==(const ImageKey &) const = default;
};
size_t qHash(const ImageKey &, size_t seed = 0);

// Icons and thumbnails for the views. UI thread only, and no call blocks: files are read and
// decoded on workers, and ready() reports what has arrived. Recently used images are kept up
// to 64 MB, or more if the images wanted right now need more.
class ImageStore : public QObject {
    Q_OBJECT
public:
    explicit ImageStore(qtx::Jobs &, QObject *parent = nullptr);
    ~ImageStore() override;

    // Drawn from the extension alone (without its dot); px are device pixels.
    QPixmap typeIcon(QStringView ext, uint16_t attrs, int px);
    // Null until ready() has named the key, and for files that have no image. Valid until
    // control returns to the event loop.
    const QPixmap *find(const ImageKey &);
    // Replaces the whole queue: images that are no longer wanted are dropped, even halfway.
    void want(const QVector<ImageKey> &visibleFirst);
    // Whether asking for a thumbnail of such a file makes sense at all.
    static bool hasThumbnail(QStringView ext);
    // True if the file was tried and has no usable image. want() skips it until it changes.
    bool failed(const ImageKey &) const;

    qsizetype bytes() const { return cache_.totalCost(); }
    bool idle() const { return flying_.isEmpty() && next_ == pending_.size(); }

Q_SIGNALS:
    void ready(const QVector<ImageKey> &); // at most once per 16 ms

private:
    void pump();
    void start(const ImageKey &);
    void finished(const ImageKey &, const qtx::CancelToken &, QImage);
    void flush();

    qtx::Jobs &jobs_;
    qtx::CancelToken life_;
    QCache<ImageKey, QPixmap> cache_;
    QSet<ImageKey> failed_;
    QVector<ImageKey> pending_; // from next_ on
    qsizetype next_ = 0;
    QHash<ImageKey, qtx::CancelToken> flying_;
    int running_ = 0; // workers in use, also by cancelled jobs that have not returned yet
    QVector<ImageKey> arrived_;
    QTimer flushTimer_;
    QElapsedTimer sinceFlush_;
};

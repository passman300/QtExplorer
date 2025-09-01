#ifndef INDEXER_H
#define INDEXER_H

#include "fileindex.h"
#include "scancontrol.h"

#include <QFutureWatcher>
#include <QObject>
#include <QString>

#include <memory>

struct IndexStats {
    quint64 entries = 0;
    qint64 elapsedMs = 0;
    QString method; // "MFT", "Directory scan" or "Cache"
    QString note;   // e.g. why the MFT fast path was not used
    bool fromCache = false;
};
Q_DECLARE_METATYPE(IndexStats)

using FileIndexPtr = std::shared_ptr<const FileIndex>;
Q_DECLARE_METATYPE(FileIndexPtr)

// Orchestrates indexing of one root on a background thread:
//   1. show the cached index immediately (cacheLoaded),
//   2. rescan - NTFS MFT when asked for and possible, else the parallel
//      directory walker - and publish the fresh index (finished),
//   3. write the new index to the cache.
// All results arrive on the owner's thread through queued signals.
class Indexer : public QObject
{
    Q_OBJECT
public:
    explicit Indexer(QObject *parent = nullptr);
    ~Indexer() override;

    // 'root' is a directory or a drive root such as "C:/". With preferMft the
    // volume's MFT is used when the process may read it; otherwise the signal
    // mftUnavailable() explains why and the directory scanner takes over.
    void start(const QString &root, bool preferMft);
    void cancel();
    bool isRunning() const;

signals:
    void cacheLoaded(FileIndexPtr index, IndexStats stats);
    void progress(quint64 entriesSoFar);
    void finished(FileIndexPtr index, IndexStats stats);
    void mftUnavailable(QString reason, bool needsElevation);
    void failed(QString message);

private:
    struct Result {
        FileIndexPtr index;
        IndexStats stats;
        QString error;
    };
    Result run(const QString &root, bool preferMft);

    QFutureWatcher<Result> m_watcher;
    ScanControl m_control;
    quint64 m_generation = 0;
};

#endif // INDEXER_H

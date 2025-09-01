#include "indexer.h"

#include "dirscanner.h"
#include "elevation.h"
#include "metadatacache.h"
#include "mftscanner.h"

#include <QDir>
#include <QElapsedTimer>
#include <QtConcurrent>

namespace {

bool isDriveRoot(const QString &root)
{
    const QString r = QDir::fromNativeSeparators(root);
    return r.size() >= 2 && r[1] == QLatin1Char(':') && (r.size() == 2 || (r.size() == 3 && r[2] == QLatin1Char('/')));
}

} // namespace

Indexer::Indexer(QObject *parent)
    : QObject(parent)
{
    qRegisterMetaType<IndexStats>();
    qRegisterMetaType<FileIndexPtr>();

    // Progress is reported from worker threads; hop to our thread via a queued call.
    m_control.progress = [this](quint64 n) {
        QMetaObject::invokeMethod(this, [this, n] { emit progress(n); }, Qt::QueuedConnection);
    };
    connect(&m_watcher, &QFutureWatcher<Result>::finished, this, [this] {
        const Result r = m_watcher.result();
        if (!r.error.isEmpty())
            emit failed(r.error);
        else if (r.index)
            emit finished(r.index, r.stats);
    });
}

Indexer::~Indexer()
{
    cancel();
    m_watcher.waitForFinished();
}

bool Indexer::isRunning() const
{
    return m_watcher.isRunning();
}

void Indexer::cancel()
{
    m_control.cancel = true;
}

void Indexer::start(const QString &root, bool preferMft)
{
    if (m_watcher.isRunning()) {
        cancel();
        m_watcher.waitForFinished();
    }
    m_control.cancel = false;
    m_watcher.setFuture(QtConcurrent::run([this, root, preferMft] { return run(root, preferMft); }));
}

Indexer::Result Indexer::run(const QString &root, bool preferMft)
{
    Result res;
    const QString absRoot = QDir::cleanPath(QDir(root).absolutePath());

    // 1. Instant answer from the cache.
    {
        QElapsedTimer t;
        t.start();
        FileIndex cached;
        if (MetadataCache::load(absRoot, cached)) {
            IndexStats s;
            s.entries = cached.size();
            s.elapsedMs = t.elapsed();
            s.method = QStringLiteral("Cache");
            s.fromCache = true;
            emit cacheLoaded(std::make_shared<const FileIndex>(std::move(cached)), s);
        }
    }

    // 2. Fresh scan.
    QElapsedTimer timer;
    timer.start();
    auto index = std::make_shared<FileIndex>();
    IndexStats stats;

    bool done = false;
    if (preferMft && isDriveRoot(absRoot)) {
        const QString drive = absRoot.left(2);
        const MftProbe probe = probeMft(drive);
        if (probe.isNtfs && probe.canOpenRaw) {
            QString err;
            if (scanMft(drive, m_control, *index, err)) {
                stats.method = QStringLiteral("MFT");
                done = true;
            } else if (!m_control.cancel) {
                stats.note = err;
                emit mftUnavailable(err, false);
            }
        } else {
            stats.note = probe.reason;
            emit mftUnavailable(probe.reason, probe.isNtfs && !Elevation::isElevated());
        }
    } else if (preferMft) {
        stats.note = QStringLiteral("MFT scanning needs a whole NTFS drive (e.g. C:/)");
        emit mftUnavailable(stats.note, false);
    }

    if (!done && !m_control.cancel) {
        *index = scanDirectory(absRoot, m_control);
        stats.method = QStringLiteral("Directory scan");
    }

    if (m_control.cancel) {
        res.error = QStringLiteral("Indexing cancelled");
        return res;
    }

    stats.entries = index->size();
    stats.elapsedMs = timer.elapsed();

    // 3. Persist for next launch.
    MetadataCache::save(*index);

    res.index = index;
    res.stats = stats;
    return res;
}

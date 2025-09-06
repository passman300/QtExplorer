#ifndef CHUNKEDFILEMODEL_H
#define CHUNKEDFILEMODEL_H

#include "indexer.h" // FileIndexPtr

#include <QAbstractListModel>
#include <QFileIconProvider>
#include <QFutureWatcher>
#include <QHash>
#include <QIcon>

#include <memory>
#include <vector>

class ThumbnailCache;

// List model for one directory, fed from a FileIndex instead of the disk.
//
//  * Metadata (name, size, mtime) comes straight from the index, so data() never
//    touches the filesystem - the cause of QFileSystemModel's slow big folders.
//  * Rows are exposed in chunks (canFetchMore/fetchMore, kChunk at a time) so a
//    folder with 100k entries paints its first screen immediately.
//  * Sorting happens on a worker thread and is swapped in when done.
//  * setDirectory() first shows the cached data, then lists the real directory
//    in the background and only swaps the model when the listing differs.
class ChunkedFileModel : public QAbstractListModel
{
    Q_OBJECT
public:
    enum Roles {
        PathRole = Qt::UserRole + 1,
        SizeRole,
        ModifiedRole, // QDateTime
        IsDirRole,
        TypeRole,     // QString such as "PNG file"
        NodeRole,     // node index in the backing FileIndex
    };
    enum SortKey { SortName, SortSize, SortDate, SortType };

    static constexpr int kChunk = 2000;

    explicit ChunkedFileModel(QObject *parent = nullptr);
    ~ChunkedFileModel() override;

    // The big index (cache / MFT / full scan). May be null.
    void setIndex(FileIndexPtr index);
    FileIndexPtr fileIndex() const { return m_index; }

    // Show a directory. Uses the main index when it knows the path, then
    // verifies against a fresh shallow listing.
    void setDirectory(const QString &path);
    QString directory() const { return m_path; }
    // Re-list the current directory from disk (F5 / after file operations).
    void refresh();

    void setSort(SortKey key, Qt::SortOrder order);
    void setShowHidden(bool show);
    bool showHidden() const { return m_showHidden; }
    void setThumbnailsEnabled(bool on);

    int totalCount() const { return int(m_order.size()); }
    int fileCount() const { return m_files; }
    int folderCount() const { return m_folders; }
    QString pathAt(const QModelIndex &i) const;
    bool isDirAt(const QModelIndex &i) const;

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    bool canFetchMore(const QModelIndex &parent) const override;
    void fetchMore(const QModelIndex &parent) override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;

signals:
    void directoryLoaded(const QString &path, int total);

private:
    void startSort(FileIndexPtr idx, quint32 dir, bool fromDisk, quint64 signature);
    void startShallowListing(const QString &path);
    static quint64 signatureOf(const FileIndex &idx, quint32 dir);
    QIcon iconFor(quint32 node) const;

    FileIndexPtr m_index;   // the big index
    FileIndexPtr m_source;  // index currently backing the rows (big or shallow)
    quint32 m_dir = FileIndex::kNone;
    QString m_path;
    std::vector<quint32> m_order; // sorted child nodes of m_dir
    int m_loaded = 0;             // rows currently exposed
    int m_files = 0;
    int m_folders = 0;
    quint64 m_signature = 0;      // fingerprint of what is shown
    bool m_shownFromDisk = false;

    SortKey m_sortKey = SortName;
    Qt::SortOrder m_sortOrder = Qt::AscendingOrder;
    bool m_showHidden = false;
    bool m_thumbs = true;
    quint64 m_generation = 0; // invalidates in-flight sorts/listings

    mutable QFileIconProvider m_icons;
    mutable QHash<QString, QIcon> m_iconByExt;
    mutable QIcon m_folderIcon;
    std::shared_ptr<ThumbnailCache> m_thumbCache;
    mutable QHash<QString, bool> m_thumbPending;
};

#endif // CHUNKEDFILEMODEL_H

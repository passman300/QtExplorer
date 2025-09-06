#include "chunkedfilemodel.h"

#include "dirscanner.h"
#include "previewpanel.h" // PreviewPanel::loadThumbnail, ThumbnailCache

#include <QDateTime>
#include <QDir>
#include <QSet>
#include <QFileInfo>
#include <QLocale>
#include <QPainter>
#include <QPixmap>
#include <QPointer>
#include <QThreadPool>
#include <QTimer>
#include <QtConcurrent>

#include <algorithm>

namespace {

constexpr QSize kThumbBox(96, 96);

QThreadPool *thumbPool()
{
    static QThreadPool *pool = [] {
        auto *p = new QThreadPool;
        p->setMaxThreadCount(4);
        return p;
    }();
    return pool;
}

QString extensionOf(QStringView name)
{
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0 || dot == name.size() - 1)
        return {};
    return name.mid(dot + 1).toString().toLower();
}

bool isImageExt(const QString &e)
{
    static const QSet<QString> s = {QStringLiteral("png"), QStringLiteral("jpg"),
                                    QStringLiteral("jpeg"), QStringLiteral("bmp"),
                                    QStringLiteral("gif"), QStringLiteral("webp"),
                                    QStringLiteral("ico")};
    return s.contains(e);
}

// Same grouping the treemap uses, so list icons and treemap colours agree.
QColor colorForExt(const QString &e)
{
    static const QHash<QString, int> hue = {
        {"png", 150}, {"jpg", 150}, {"jpeg", 150}, {"gif", 150}, {"bmp", 150}, {"webp", 150},
        {"svg", 150}, {"ico", 150}, {"mp4", 280}, {"wmv", 280}, {"avi", 280}, {"mkv", 280},
        {"mov", 280}, {"webm", 280}, {"mp3", 330}, {"wav", 330}, {"flac", 330}, {"ogg", 330},
        {"m4a", 330}, {"aac", 330}, {"pdf", 5}, {"doc", 215}, {"docx", 215}, {"txt", 215},
        {"md", 215}, {"xls", 215}, {"xlsx", 215}, {"ppt", 215}, {"pptx", 215}, {"zip", 40},
        {"7z", 40}, {"rar", 40}, {"gz", 40}, {"tar", 40}, {"cpp", 190}, {"h", 190},
        {"c", 190}, {"py", 190}, {"js", 190}, {"ts", 190}, {"java", 190}, {"cs", 190},
        {"json", 190}, {"exe", 20}, {"dll", 20}, {"msi", 20}};
    const int h = hue.value(e, -1);
    return h < 0 ? QColor(120, 128, 140) : QColor::fromHsl(h, 150, 110);
}

} // namespace

struct SortResult {
    std::vector<quint32> order;
    int files = 0;
    int folders = 0;
    quint64 signature = 0;
};

ChunkedFileModel::ChunkedFileModel(QObject *parent)
    : QAbstractListModel(parent)
    , m_thumbCache(std::make_shared<ThumbnailCache>(1024))
{
}

ChunkedFileModel::~ChunkedFileModel() = default;

void ChunkedFileModel::setIndex(FileIndexPtr index)
{
    m_index = std::move(index);
    if (!m_path.isEmpty())
        setDirectory(m_path);
}

quint64 ChunkedFileModel::signatureOf(const FileIndex &idx, quint32 dir)
{
    // Order independent (sum of per-entry hashes) so the big index and a fresh
    // directory listing can be compared without sorting either.
    quint64 sig = 0;
    for (quint32 c : idx.children(dir)) {
        const FileIndex::Node &n = idx.node(c);
        quint64 h = 1469598103934665603ull;
        for (QChar ch : idx.name(c)) {
            h ^= ch.unicode();
            h *= 1099511628211ull;
        }
        h ^= quint64(n.size) * 0x9E3779B97F4A7C15ull;
        h ^= quint64(n.mtime / 1000) * 0xC2B2AE3D27D4EB4Full;
        h ^= n.isDir() ? 0x5555 : 0;
        sig += h * 0x165667B19E3779F9ull;
    }
    return sig;
}

void ChunkedFileModel::setDirectory(const QString &path)
{
    ++m_generation;
    m_path = QDir::cleanPath(QDir::fromNativeSeparators(path));
    if (m_path.size() == 2 && m_path[1] == QLatin1Char(':'))
        m_path += QLatin1Char('/');
    m_shownFromDisk = false;

    if (m_index) {
        const quint32 node = m_index->lookup(m_path);
        if (node != FileIndex::kNone && m_index->node(node).isDir())
            startSort(m_index, node, false, 0);
    }
    startShallowListing(m_path);
}

void ChunkedFileModel::refresh()
{
    if (m_path.isEmpty())
        return;
    ++m_generation;
    m_signature = ~m_signature; // force the next listing to be applied
    startShallowListing(m_path);
}

void ChunkedFileModel::startShallowListing(const QString &path)
{
    const quint64 gen = m_generation;
    auto *w = new QFutureWatcher<FileIndexPtr>(this);
    connect(w, &QFutureWatcher<FileIndexPtr>::finished, this, [this, w, gen] {
        FileIndexPtr idx = w->result();
        w->deleteLater();
        if (gen != m_generation || !idx || idx->empty() || idx->root() == FileIndex::kNone)
            return;
        const quint64 sig = signatureOf(*idx, idx->root());
        if (m_source && sig == m_signature)
            return; // what is shown already matches the disk
        startSort(idx, idx->root(), true, sig);
    });
    w->setFuture(QtConcurrent::run([path]() -> FileIndexPtr {
        ScanControl ctl;
        DirScanOptions o;
        o.recursive = false;
        return std::make_shared<const FileIndex>(scanDirectory(path, ctl, o));
    }));
}

void ChunkedFileModel::setSort(SortKey key, Qt::SortOrder order)
{
    m_sortKey = key;
    m_sortOrder = order;
    if (m_source && m_dir != FileIndex::kNone) {
        ++m_generation;
        startSort(m_source, m_dir, m_shownFromDisk, m_signature);
    }
}

void ChunkedFileModel::setShowHidden(bool show)
{
    if (m_showHidden == show)
        return;
    m_showHidden = show;
    if (m_source && m_dir != FileIndex::kNone) {
        ++m_generation;
        startSort(m_source, m_dir, m_shownFromDisk, m_signature);
    }
}

void ChunkedFileModel::setThumbnailsEnabled(bool on)
{
    m_thumbs = on;
}

void ChunkedFileModel::startSort(FileIndexPtr idx, quint32 dir, bool fromDisk, quint64 signature)
{
    const quint64 gen = m_generation;
    const SortKey key = m_sortKey;
    const Qt::SortOrder order = m_sortOrder;
    const bool hidden = m_showHidden;

    auto *w = new QFutureWatcher<SortResult>(this);
    connect(w, &QFutureWatcher<SortResult>::finished, this,
            [this, w, gen, idx, dir, fromDisk] {
                SortResult r = w->result();
                w->deleteLater();
                if (gen != m_generation)
                    return;
                if (!fromDisk && m_shownFromDisk)
                    return; // a live listing already won the race
                beginResetModel();
                m_source = idx;
                m_dir = dir;
                m_order = std::move(r.order);
                m_files = r.files;
                m_folders = r.folders;
                m_signature = r.signature;
                m_shownFromDisk = fromDisk;
                m_loaded = qMin<int>(kChunk, int(m_order.size()));
                endResetModel();
                emit directoryLoaded(m_path, int(m_order.size()));
            });
    w->setFuture(QtConcurrent::run([idx, dir, key, order, hidden, signature]() -> SortResult {
        SortResult r;
        r.signature = signature ? signature : signatureOf(*idx, dir);
        const auto range = idx->children(dir);
        r.order.reserve(range.size());
        for (quint32 c : range) {
            const FileIndex::Node &n = idx->node(c);
            if (!hidden && (n.flags & FileIndex::Hidden))
                continue;
            r.order.push_back(c);
            (n.isDir() ? r.folders : r.files)++;
        }
        const bool desc = order == Qt::DescendingOrder;
        auto byName = [&](quint32 a, quint32 b) {
            return idx->name(a).compare(idx->name(b), Qt::CaseInsensitive) < 0;
        };
        std::sort(r.order.begin(), r.order.end(), [&](quint32 a, quint32 b) {
            const FileIndex::Node &na = idx->node(a);
            const FileIndex::Node &nb = idx->node(b);
            if (na.isDir() != nb.isDir())
                return na.isDir(); // folders always first
            switch (key) {
            case SortSize:
                if (na.size != nb.size)
                    return desc ? na.size > nb.size : na.size < nb.size;
                break;
            case SortDate:
                if (na.mtime != nb.mtime)
                    return desc ? na.mtime > nb.mtime : na.mtime < nb.mtime;
                break;
            case SortType: {
                const QString ea = extensionOf(idx->name(a));
                const QString eb = extensionOf(idx->name(b));
                if (ea != eb)
                    return desc ? ea > eb : ea < eb;
                break;
            }
            case SortName:
                break;
            }
            if (key == SortName && desc)
                return byName(b, a);
            return byName(a, b);
        });
        return r;
    }));
}

int ChunkedFileModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_loaded;
}

bool ChunkedFileModel::canFetchMore(const QModelIndex &parent) const
{
    return !parent.isValid() && m_loaded < int(m_order.size());
}

void ChunkedFileModel::fetchMore(const QModelIndex &parent)
{
    if (parent.isValid())
        return;
    const int n = qMin<int>(kChunk, int(m_order.size()) - m_loaded);
    if (n <= 0)
        return;
    beginInsertRows({}, m_loaded, m_loaded + n - 1);
    m_loaded += n;
    endInsertRows();
}

Qt::ItemFlags ChunkedFileModel::flags(const QModelIndex &index) const
{
    if (!index.isValid())
        return Qt::NoItemFlags;
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled;
}

QString ChunkedFileModel::pathAt(const QModelIndex &i) const
{
    return i.isValid() && i.row() < m_loaded ? m_source->pathOf(m_order[size_t(i.row())]) : QString();
}

bool ChunkedFileModel::isDirAt(const QModelIndex &i) const
{
    return i.isValid() && i.row() < m_loaded && m_source->node(m_order[size_t(i.row())]).isDir();
}

QIcon ChunkedFileModel::iconFor(quint32 node) const
{
    const FileIndex::Node &n = m_source->node(node);
    if (n.isDir()) {
        if (m_folderIcon.isNull())
            m_folderIcon = m_icons.icon(QFileIconProvider::Folder);
        return m_folderIcon;
    }
    const QString ext = extensionOf(m_source->name(node));

    if (m_thumbs && isImageExt(ext)) {
        const QString path = m_source->pathOf(node);
        const QImage thumb = m_thumbCache->get(path, kThumbBox);
        if (!thumb.isNull())
            return QIcon(QPixmap::fromImage(thumb));
        if (!m_thumbPending.contains(path)) {
            m_thumbPending.insert(path, true);
            auto cache = m_thumbCache;
            QPointer<ChunkedFileModel> self(const_cast<ChunkedFileModel *>(this));
            (void)QtConcurrent::run(thumbPool(), [cache, self, path] {
                const QImage img = PreviewPanel::loadThumbnail(path, kThumbBox);
                if (!img.isNull())
                    cache->put(path, kThumbBox, img);
                if (!self)
                    return;
                QMetaObject::invokeMethod(self, [self, path, ok = !img.isNull()] {
                    if (!self)
                        return;
                    self->m_thumbPending.remove(path);
                    if (ok && self->m_loaded > 0) // coalesce: one repaint per burst
                        QTimer::singleShot(80, self, [self] {
                            if (self && self->m_loaded > 0)
                                emit self->dataChanged(self->index(0), self->index(self->m_loaded - 1),
                                                       {Qt::DecorationRole});
                        });
                }, Qt::QueuedConnection);
            });
        }
        // fall through to the badge icon until the thumbnail arrives
    }

    auto it = m_iconByExt.find(ext);
    if (it != m_iconByExt.end())
        return *it;
    QPixmap pm(48, 48);
    pm.fill(Qt::transparent);
    {
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(colorForExt(ext));
        p.drawRoundedRect(QRectF(7, 3, 34, 42), 4, 4);
        p.setPen(Qt::white);
        QFont f;
        f.setBold(true);
        f.setPixelSize(ext.size() > 3 ? 9 : 12);
        p.setFont(f);
        p.drawText(QRectF(7, 3, 34, 42), Qt::AlignCenter, ext.left(4).toUpper());
    }
    const QIcon icon(pm);
    m_iconByExt.insert(ext, icon);
    return icon;
}

QVariant ChunkedFileModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_loaded || !m_source)
        return {};
    const quint32 node = m_order[size_t(index.row())];
    const FileIndex::Node &n = m_source->node(node);

    switch (role) {
    case Qt::DisplayRole:
        return m_source->name(node).toString();
    case Qt::DecorationRole:
        return iconFor(node);
    case PathRole:
        return m_source->pathOf(node);
    case SizeRole:
        return n.isDir() ? m_source->totalSize(node) : n.size;
    case ModifiedRole:
        return n.mtime ? QVariant(QDateTime::fromMSecsSinceEpoch(n.mtime)) : QVariant();
    case IsDirRole:
        return n.isDir();
    case NodeRole:
        return node;
    case TypeRole: {
        if (n.isDir())
            return QStringLiteral("Folder");
        const QString e = extensionOf(m_source->name(node));
        return e.isEmpty() ? QStringLiteral("File") : e.toUpper() + QStringLiteral(" file");
    }
    case Qt::ToolTipRole: {
        QString tip = m_source->name(node).toString();
        if (!n.isDir())
            tip += QStringLiteral("\nSize: %1 bytes").arg(QLocale().toString(n.size));
        if (n.mtime)
            tip += QStringLiteral("\nModified: %1")
                       .arg(QLocale().toString(QDateTime::fromMSecsSinceEpoch(n.mtime), QLocale::ShortFormat));
        return tip;
    }
    default:
        return {};
    }
}

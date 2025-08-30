#include "metadatacache.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QStandardPaths>

#include <cstring>

namespace {

constexpr char kMagic[4] = {'Q', 'X', 'I', 'X'};
constexpr quint32 kVersion = 1;

struct Header {
    char magic[4];
    quint32 version;
    quint32 nodeSize; // sizeof(FileIndex::Node), guards against layout changes
    quint32 rootPathBytes;
    quint64 nodeCount;
    quint64 poolChars;
    quint64 rootId;
    quint8 rootIdValid;
    quint8 pad[7];
};

QString cacheDir()
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (dir.isEmpty())
        dir = QDir::tempPath() + QStringLiteral("/QtExplorer");
    return dir + QStringLiteral("/index");
}

QString normalizedRoot(const QString &root)
{
    QString r = QDir::fromNativeSeparators(root);
    while (r.size() > 1 && r.endsWith(QLatin1Char('/')) && !r.endsWith(QLatin1String(":/")))
        r.chop(1);
#ifdef Q_OS_WIN
    r = r.toLower();
#endif
    return r;
}

} // namespace

namespace MetadataCache {

QString cacheFilePath(const QString &rootPath)
{
    const QByteArray h = QCryptographicHash::hash(normalizedRoot(rootPath).toUtf8(),
                                                  QCryptographicHash::Sha1);
    return cacheDir() + QLatin1Char('/') + QString::fromLatin1(h.toHex().left(16))
           + QStringLiteral(".qxi");
}

bool save(const FileIndex &index)
{
    if (!index.isFinalized() || index.empty())
        return false;
    QDir().mkpath(cacheDir());
    QSaveFile f(cacheFilePath(index.rootPath()));
    if (!f.open(QIODevice::WriteOnly))
        return false;

    const QByteArray root = index.rootPath().toUtf8();
    Header h = {};
    std::memcpy(h.magic, kMagic, 4);
    h.version = kVersion;
    h.nodeSize = sizeof(FileIndex::Node);
    h.rootPathBytes = quint32(root.size());
    h.nodeCount = index.nodes().size();
    h.poolChars = index.pool().size();
    // finalize() needs the root's id to re-find it after loading.
    const quint32 r = index.root();
    h.rootIdValid = r != FileIndex::kNone;
    h.rootId = h.rootIdValid ? index.node(r).id : 0;

    const qint64 nodeBytes = qint64(index.nodes().size() * sizeof(FileIndex::Node));
    const qint64 poolBytes = qint64(index.pool().size() * sizeof(char16_t));
    bool ok = f.write(reinterpret_cast<const char *>(&h), sizeof(h)) == qint64(sizeof(h));
    ok = ok && f.write(root) == root.size();
    ok = ok && f.write(reinterpret_cast<const char *>(index.nodes().data()), nodeBytes) == nodeBytes;
    ok = ok && f.write(reinterpret_cast<const char *>(index.pool().data()), poolBytes) == poolBytes;
    if (!ok) {
        f.cancelWriting();
        return false;
    }
    return f.commit();
}

bool load(const QString &rootPath, FileIndex &out)
{
    QFile f(cacheFilePath(rootPath));
    if (!f.open(QIODevice::ReadOnly))
        return false;

    Header h;
    if (f.read(reinterpret_cast<char *>(&h), sizeof(h)) != qint64(sizeof(h)))
        return false;
    if (std::memcmp(h.magic, kMagic, 4) != 0 || h.version != kVersion
        || h.nodeSize != sizeof(FileIndex::Node) || h.nodeCount == 0
        || h.nodeCount > (1ull << 31) || h.poolChars > (1ull << 33))
        return false;

    const QByteArray root = f.read(h.rootPathBytes);
    if (root.size() != qint64(h.rootPathBytes))
        return false;

    std::vector<FileIndex::Node> nodes(size_t(h.nodeCount));
    const qint64 nodeBytes = qint64(nodes.size() * sizeof(FileIndex::Node));
    if (f.read(reinterpret_cast<char *>(nodes.data()), nodeBytes) != nodeBytes)
        return false;
    std::vector<char16_t> pool(size_t(h.poolChars));
    const qint64 poolBytes = qint64(pool.size() * sizeof(char16_t));
    if (f.read(reinterpret_cast<char *>(pool.data()), poolBytes) != poolBytes)
        return false;

    // Reject corrupt name offsets before anything dereferences them.
    for (const FileIndex::Node &n : nodes)
        if (quint64(n.nameOff) + n.nameLen > pool.size())
            return false;

    out = FileIndex::fromRaw(std::move(nodes), std::move(pool), QString::fromUtf8(root),
                             h.rootId, h.rootIdValid);
    return true;
}

qint64 ageSeconds(const QString &rootPath)
{
    const QFileInfo fi(cacheFilePath(rootPath));
    return fi.exists() ? fi.lastModified().secsTo(QDateTime::currentDateTime()) : -1;
}

void remove(const QString &rootPath)
{
    QFile::remove(cacheFilePath(rootPath));
}

void removeAll()
{
    QDir(cacheDir()).removeRecursively();
}

} // namespace MetadataCache

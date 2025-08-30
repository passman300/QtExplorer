#ifndef FILEINDEX_H
#define FILEINDEX_H

#include <QString>
#include <QStringView>
#include <QtGlobal>

#include <vector>

// Compact in-memory index of a file tree.
//
// Nodes live in one flat array and every name lives in a single shared UTF-16
// pool, so indexing a million files costs a few dozen MB and a handful of
// allocations instead of a million QString/QFileInfo objects.
//
// Lifecycle: scanners fill per-thread FileIndex chunks with raw ids (an NTFS
// file record number, or any unique id for directories), merge them with
// append(), then call finalize() once to resolve parents, build child lists and
// roll subtree sizes up. After finalize() the index is read-only and safe to
// share between threads.
class FileIndex
{
public:
    enum Flag : quint8 {
        Dir = 1,
        Hidden = 2,
        Reparse = 4, // symlink / junction: counted but never descended into
    };

    static constexpr quint32 kNone = 0xFFFFFFFFu;

    struct Node {
        quint64 id = 0;       // unique key within the index (FRN or scanner id)
        quint64 parentId = 0; // id of the parent directory
        qint64 size = 0;      // own size in bytes (0 for directories)
        qint64 mtime = 0;     // ms since epoch, 0 when unknown
        quint32 nameOff = 0;  // offset into the name pool
        quint16 nameLen = 0;
        quint8 flags = 0;
        bool isDir() const { return flags & Dir; }
    };

    FileIndex() = default;

    // ---- building ---------------------------------------------------------
    void reserve(size_t nodes, size_t nameChars);
    quint32 add(quint64 id, quint64 parentId, QStringView name, quint8 flags,
                qint64 size, qint64 mtime);
    quint32 add(quint64 id, quint64 parentId, const char16_t *name, int nameLen,
                quint8 flags, qint64 size, qint64 mtime);
    // Move all nodes of 'other' (same raw-id space) into this index.
    void append(const FileIndex &other);

    // Root of the tree: either the id of the root node, or (when no node has
    // that id) the first node without a resolvable parent becomes root.
    void setRoot(const QString &rootPath, quint64 rootId, bool rootIdValid);
    void finalize();
    bool isFinalized() const { return m_finalized; }

    // ---- reading ----------------------------------------------------------
    quint32 size() const { return quint32(m_nodes.size()); }
    bool empty() const { return m_nodes.empty(); }
    quint32 root() const { return m_root; }
    const QString &rootPath() const { return m_rootPath; }

    const Node &node(quint32 i) const { return m_nodes[i]; }
    QStringView name(quint32 i) const;
    quint32 parent(quint32 i) const { return m_parent[i]; }

    // Children of a directory as a contiguous range of node indexes.
    struct Range {
        const quint32 *b;
        const quint32 *e;
        const quint32 *begin() const { return b; }
        const quint32 *end() const { return e; }
        quint32 size() const { return quint32(e - b); }
    };
    Range children(quint32 i) const;

    // Sizes including the whole subtree (files report their own size).
    qint64 totalSize(quint32 i) const { return m_total[i]; }
    quint32 fileCount(quint32 i) const { return m_files[i]; }
    quint32 dirCount(quint32 i) const { return m_dirs[i]; }

    QString pathOf(quint32 i) const; // absolute path with '/' separators
    quint32 lookup(const QString &path) const; // kNone when not found

    // Raw access for the on-disk cache.
    const std::vector<Node> &nodes() const { return m_nodes; }
    const std::vector<char16_t> &pool() const { return m_pool; }
    // Pre-finalize patching (e.g. sizes that live in NTFS extension records).
    std::vector<Node> &mutableNodes() { return m_nodes; }
    static FileIndex fromRaw(std::vector<Node> nodes, std::vector<char16_t> pool,
                             QString rootPath, quint64 rootId, bool rootIdValid);

private:
    std::vector<Node> m_nodes;
    std::vector<char16_t> m_pool;

    // Filled by finalize()
    std::vector<quint32> m_parent;
    std::vector<quint32> m_childStart; // size()+1 entries (CSR layout)
    std::vector<quint32> m_childList;
    std::vector<qint64> m_total;
    std::vector<quint32> m_files;
    std::vector<quint32> m_dirs;
    QString m_rootPath;
    quint64 m_rootId = 0;
    bool m_rootIdValid = false;
    quint32 m_root = kNone;
    bool m_finalized = false;
};

#endif // FILEINDEX_H

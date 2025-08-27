#include "fileindex.h"

#include <QStringList>

#include <algorithm>
#include <unordered_map>

void FileIndex::reserve(size_t nodes, size_t nameChars)
{
    m_nodes.reserve(nodes);
    m_pool.reserve(nameChars);
}

quint32 FileIndex::add(quint64 id, quint64 parentId, const char16_t *name, int nameLen,
                       quint8 flags, qint64 size, qint64 mtime)
{
    Node n;
    n.id = id;
    n.parentId = parentId;
    n.size = size;
    n.mtime = mtime;
    n.nameOff = quint32(m_pool.size());
    n.nameLen = quint16(qMin(nameLen, 0xFFFF));
    n.flags = flags;
    m_pool.insert(m_pool.end(), name, name + n.nameLen);
    m_nodes.push_back(n);
    return quint32(m_nodes.size() - 1);
}

quint32 FileIndex::add(quint64 id, quint64 parentId, QStringView name, quint8 flags,
                       qint64 size, qint64 mtime)
{
    return add(id, parentId, reinterpret_cast<const char16_t *>(name.utf16()),
               int(name.size()), flags, size, mtime);
}

void FileIndex::append(const FileIndex &other)
{
    const quint32 shift = quint32(m_pool.size());
    const size_t base = m_nodes.size();
    m_nodes.insert(m_nodes.end(), other.m_nodes.begin(), other.m_nodes.end());
    for (size_t i = base; i < m_nodes.size(); ++i)
        m_nodes[i].nameOff += shift;
    m_pool.insert(m_pool.end(), other.m_pool.begin(), other.m_pool.end());
}

void FileIndex::setRoot(const QString &rootPath, quint64 rootId, bool rootIdValid)
{
    m_rootPath = rootPath;
    m_rootId = rootId;
    m_rootIdValid = rootIdValid;
}

QStringView FileIndex::name(quint32 i) const
{
    const Node &n = m_nodes[i];
    return QStringView(reinterpret_cast<const QChar *>(m_pool.data() + n.nameOff), n.nameLen);
}

FileIndex::Range FileIndex::children(quint32 i) const
{
    if (!m_finalized || i >= m_nodes.size())
        return {nullptr, nullptr};
    const quint32 *base = m_childList.data();
    return {base + m_childStart[i], base + m_childStart[i + 1]};
}

void FileIndex::finalize()
{
    const quint32 n = quint32(m_nodes.size());
    m_parent.assign(n, kNone);

    // --- resolve parent ids to indexes. Only directories can be parents. ---
    quint64 maxId = 0;
    quint32 dirs = 0;
    for (const Node &nd : m_nodes) {
        if (nd.isDir()) {
            maxId = std::max(maxId, nd.id);
            ++dirs;
        }
    }

    // NTFS record numbers are dense, so a flat lookup table is the fast path;
    // sparse ids (unlikely) fall back to a hash map.
    const bool dense = maxId < quint64(n) * 8 + 1024;
    std::vector<quint32> flat;
    std::unordered_map<quint64, quint32> sparse;
    if (dense) {
        flat.assign(size_t(maxId) + 1, kNone);
        for (quint32 i = 0; i < n; ++i)
            if (m_nodes[i].isDir())
                flat[size_t(m_nodes[i].id)] = i;
    } else {
        sparse.reserve(dirs);
        for (quint32 i = 0; i < n; ++i)
            if (m_nodes[i].isDir())
                sparse[m_nodes[i].id] = i;
    }
    auto find = [&](quint64 id) -> quint32 {
        if (dense)
            return id < flat.size() ? flat[size_t(id)] : kNone;
        auto it = sparse.find(id);
        return it == sparse.end() ? kNone : it->second;
    };

    m_root = kNone;
    if (m_rootIdValid)
        m_root = find(m_rootId);

    for (quint32 i = 0; i < n; ++i) {
        quint32 p = find(m_nodes[i].parentId);
        if (p == i) // the NTFS root lists itself as its own parent
            p = kNone;
        m_parent[i] = p;
        if (p == kNone && m_root == kNone)
            m_root = i; // fall back to the first parentless node
    }
    // The designated root never has a parent, even if its id was reused.
    if (m_root != kNone)
        m_parent[m_root] = kNone;

    // --- child lists in CSR layout (counting sort by parent) ---
    m_childStart.assign(size_t(n) + 2, 0);
    for (quint32 i = 0; i < n; ++i)
        if (m_parent[i] != kNone)
            ++m_childStart[m_parent[i] + 1];
    for (quint32 i = 0; i <= n; ++i)
        m_childStart[i + 1] += m_childStart[i];
    m_childList.assign(m_childStart[n], 0);
    {
        std::vector<quint32> cursor(m_childStart.begin(), m_childStart.begin() + n);
        for (quint32 i = 0; i < n; ++i)
            if (m_parent[i] != kNone)
                m_childList[cursor[m_parent[i]]++] = i;
    }
    m_childStart.resize(size_t(n) + 1);

    // --- subtree roll-up: BFS order from every parentless node, then fold
    //     the order backwards so children are always summed before parents ---
    m_total.assign(n, 0);
    m_files.assign(n, 0);
    m_dirs.assign(n, 0);
    std::vector<quint32> order;
    order.reserve(n);
    for (quint32 i = 0; i < n; ++i)
        if (m_parent[i] == kNone)
            order.push_back(i);
    for (size_t head = 0; head < order.size(); ++head) {
        const quint32 cur = order[head];
        for (quint32 k = m_childStart[cur]; k < m_childStart[cur + 1]; ++k)
            order.push_back(m_childList[k]);
    }
    for (size_t k = order.size(); k-- > 0;) {
        const quint32 i = order[k];
        const Node &nd = m_nodes[i];
        if (nd.isDir()) {
            // m_total/m_files/m_dirs already hold the sum of the children
        } else {
            m_total[i] += nd.size;
            m_files[i] = 1;
        }
        const quint32 p = m_parent[i];
        if (p != kNone) {
            m_total[p] += m_total[i];
            m_files[p] += m_files[i];
            m_dirs[p] += m_dirs[i] + (nd.isDir() ? 1 : 0);
        }
    }
    m_finalized = true;
}

QString FileIndex::pathOf(quint32 i) const
{
    if (i >= m_nodes.size())
        return {};
    QStringList parts;
    for (quint32 cur = i; cur != kNone && cur != m_root; cur = m_parent[cur])
        parts.prepend(name(cur).toString());
    QString base = m_rootPath;
    if (!base.isEmpty() && !base.endsWith(QLatin1Char('/')))
        base += QLatin1Char('/');
    return base + parts.join(QLatin1Char('/'));
}

quint32 FileIndex::lookup(const QString &path) const
{
    if (!m_finalized || m_root == kNone)
        return kNone;
    QString p = path;
    p.replace(QLatin1Char('\\'), QLatin1Char('/'));
    QString root = m_rootPath;
    root.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (root.size() > 1 && root.endsWith(QLatin1Char('/')))
        root.chop(1);
    if (!p.startsWith(root, Qt::CaseInsensitive))
        return kNone;
    p = p.mid(root.size());
    const QStringList parts = p.split(QLatin1Char('/'), Qt::SkipEmptyParts);

    quint32 cur = m_root;
    for (const QString &part : parts) {
        quint32 next = kNone;
        for (quint32 c : children(cur)) {
            if (name(c).compare(part,
#ifdef Q_OS_WIN
                                Qt::CaseInsensitive
#else
                                Qt::CaseSensitive
#endif
                                ) == 0) {
                next = c;
                break;
            }
        }
        if (next == kNone)
            return kNone;
        cur = next;
    }
    return cur;
}

FileIndex FileIndex::fromRaw(std::vector<Node> nodes, std::vector<char16_t> pool,
                             QString rootPath, quint64 rootId, bool rootIdValid)
{
    FileIndex idx;
    idx.m_nodes = std::move(nodes);
    idx.m_pool = std::move(pool);
    idx.setRoot(rootPath, rootId, rootIdValid);
    idx.finalize();
    return idx;
}

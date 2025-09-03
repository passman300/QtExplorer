#include "treemaplayout.h"
#include "fileindex.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr double kInset = 2.0;    // per-level padding inside a directory
constexpr double kHeader = 13.0;  // label strip on top of a large directory

struct Entry {
    quint32 idx;
    qint64 size;
    double area;
    bool other = false;
};

// worst aspect ratio of a row with total area s, min area rmin, max area rmax
double worstRatio(double s, double rmin, double rmax, double w)
{
    const double s2 = s * s, w2 = w * w;
    return std::max(w2 * rmax / s2, s2 / (w2 * rmin));
}

// Lays out entries (sorted by descending area) inside r.
void squarify(const std::vector<Entry> &e, QRectF r, std::vector<QRectF> &out)
{
    out.assign(e.size(), QRectF());
    size_t i = 0;
    while (i < e.size()) {
        const double w = std::min(r.width(), r.height());
        if (w <= 0.0) {
            for (; i < e.size(); ++i)
                out[i] = QRectF(r.x(), r.y(), 0, 0);
            break;
        }
        size_t j = i;
        double sum = 0.0;
        double best = 0.0;
        while (j < e.size()) {
            const double s = sum + e[j].area;
            const double ratio = worstRatio(s, e[j].area, e[i].area, w);
            if (j > i && ratio > best)
                break;
            sum = s;
            best = ratio;
            ++j;
        }
        // place row [i, j)
        if (r.width() >= r.height()) { // column on the left
            const double cw = sum / r.height();
            double y = r.y();
            for (size_t k = i; k < j; ++k) {
                const double h = e[k].area / cw;
                out[k] = QRectF(r.x(), y, cw, h);
                y += h;
            }
            r.setLeft(r.x() + cw);
        } else { // row on top
            const double rh = sum / r.width();
            double x = r.x();
            for (size_t k = i; k < j; ++k) {
                const double ww = e[k].area / rh;
                out[k] = QRectF(x, r.y(), ww, rh);
                x += ww;
            }
            r.setTop(r.y() + rh);
        }
        i = j;
    }
}

void layoutDir(const FileIndex &index, quint32 dir, QRectF rect, int depth,
               int maxDepth, double minArea, std::vector<TreemapItem> &out)
{
    if (rect.width() <= 0.0 || rect.height() <= 0.0)
        return;

    std::vector<Entry> entries;
    qint64 total = 0;
    for (quint32 c : index.children(dir)) {
        const qint64 s = index.totalSize(c);
        if (s <= 0)
            continue;
        entries.push_back({c, s, 0.0});
        total += s;
    }
    if (entries.empty() || total <= 0)
        return;

    std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        return a.size != b.size ? a.size > b.size : a.idx < b.idx;
    });

    const double totalArea = rect.width() * rect.height();
    for (Entry &e : entries)
        e.area = totalArea * double(e.size) / double(total);

    // Merge the small tail (entries are sorted, so it is a suffix).
    size_t keep = entries.size();
    while (keep > 0 && entries[keep - 1].area < minArea)
        --keep;
    qint64 otherSize = 0;
    for (size_t k = keep; k < entries.size(); ++k)
        otherSize += entries[k].size;
    const quint32 otherCount = quint32(entries.size() - keep);
    entries.resize(keep);
    if (otherCount > 0)
        entries.push_back({dir, otherSize, totalArea * double(otherSize) / double(total), true});
    // (the bucket may be larger than the last kept entry; keep order valid)
    if (otherCount > 0 && entries.size() >= 2) {
        size_t last = entries.size() - 1;
        while (last > 0 && entries[last].area > entries[last - 1].area) {
            std::swap(entries[last], entries[last - 1]);
            --last;
        }
    }

    std::vector<QRectF> rects;
    squarify(entries, rect, rects);

    for (size_t k = 0; k < entries.size(); ++k) {
        const bool isOther = entries[k].other;
        TreemapItem it;
        it.nodeIdx = entries[k].idx;
        it.rect = rects[k];
        it.depth = depth;
        it.isOther = isOther;
        it.size = entries[k].size;
        it.count = isOther ? otherCount : 1;

        const bool isDir = !isOther && index.node(it.nodeIdx).isDir();
        if (isDir && depth + 1 < maxDepth) {
            QRectF inner = it.rect.adjusted(kInset, kInset, -kInset, -kInset);
            if (inner.width() > 4 * kHeader && inner.height() > 3 * kHeader)
                inner.setTop(inner.top() + kHeader);
            if (inner.width() > 2.0 && inner.height() > 2.0
                && inner.width() * inner.height() >= minArea) {
                it.container = true;
                out.push_back(it);
                layoutDir(index, it.nodeIdx, inner, depth + 1, maxDepth, minArea, out);
                continue;
            }
        }
        out.push_back(it);
    }
}

} // namespace

std::vector<TreemapItem> computeTreemap(const FileIndex &index, quint32 rootIdx,
                                        QRectF bounds, int maxDepth, double minArea)
{
    std::vector<TreemapItem> out;
    if (!index.isFinalized() || rootIdx >= index.size() || maxDepth < 1)
        return out;
    layoutDir(index, rootIdx, bounds, 0, maxDepth, minArea, out);
    return out;
}

#ifndef TREEMAPLAYOUT_H
#define TREEMAPLAYOUT_H

#include <QRectF>
#include <QtGlobal>

#include <vector>

class FileIndex;

// One rectangle of a treemap. Parents are always emitted before their
// children, so iterating in reverse order finds the deepest item first.
struct TreemapItem {
    quint32 nodeIdx = 0;   // node shown; for 'other' items the parent directory
    QRectF rect;           // outer rectangle (including the dir's own inset area)
    int depth = 0;         // 0 = direct children of the root
    bool isOther = false;  // merged bucket of items smaller than minArea
    bool container = false; // directory whose children are laid out inside it
    qint64 size = 0;       // totalSize of the node, or summed size for 'other'
    quint32 count = 1;     // number of merged entries for 'other'
};

// Squarified treemap (Bruls, Huizing, van Wijk) of the children of rootIdx.
// Pure and deterministic. Zero-size entries are skipped; entries whose area
// would be below minArea are merged into one 'other' item per directory.
std::vector<TreemapItem> computeTreemap(const FileIndex &index, quint32 rootIdx,
                                        QRectF bounds, int maxDepth = 3,
                                        double minArea = 64.0);

#endif // TREEMAPLAYOUT_H

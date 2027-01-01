#pragma once

#include "core/jobs.h"
#include "index/indexservice.h"
#include "theme/theme.h"

#include <QFont>
#include <QImage>
#include <QRect>
#include <QString>

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

// Everything about the map that is worth a worker thread: layout and drawing. Nothing in
// here touches the theme, a widget or other shared state, and results never change once
// they have been handed over.
namespace treemap {

enum class Scheme : uint8_t { Type, Size, Age, Depth };

// The answer of IndexService::treemap with the children of each folder found.
struct Data {
    explicit Data(std::vector<qtx::IndexService::MapNode> nodes);
    std::vector<qtx::IndexService::MapNode> nodes;
    std::vector<uint32_t> childStart; // children of i: childStart[i] .. childStart[i + 1]
    std::vector<uint32_t> children;   // largest first
    std::string path(uint32_t node) const;
};
using DataPtr = std::shared_ptr<const Data>;

struct Tile {
    enum Kind : uint8_t {
        Item,      // a file, or a folder too small to show its contents
        Container, // a folder with its contents inside; rect includes them
        Merged,    // the smallest items of a folder; node is that folder
    };
    QRect rect;        // without the gaps around it
    uint32_t node = 0;
    uint32_t count = 0; // Merged: items, or 0 if the index left some out
    uint64_t bytes = 0;
    uint16_t depth = 0;
    Kind kind = Item;
    QRect header() const; // the clickable part of a container, otherwise the whole tile
};

inline constexpr int kHeader = 20;

// Squarified. Containers come before what is in them. Tiles are whole pixels and never overlap.
std::vector<Tile> layout(const Data &, QSize area, const qtx::CancelToken &);

struct Style { // a copy of the theme, taken on the UI thread
    std::array<QColor, size_t(Tok::Count)> colors;
    QFont font;
    bool dark = false;
    qreal dpr = 1;
    Scheme scheme = Scheme::Type;
    qint64 nowMs = 0;
    static Style current(Scheme, qreal dpr);
};
std::array<QColor, 5> sizeRamp(bool dark); // small to large
std::array<QColor, 5> ageRamp(bool dark);  // old to new
std::array<Tok, 5> depthTokens();
int ageStep(qint64 mtimeMs, qint64 nowMs); // 0 old .. 4 new

QString extensionOf(std::string_view name);
QString mergedText(const Tile &);

struct Frame {
    DataPtr data;
    std::vector<Tile> tiles;
    QSize size; // logical
    int levels = 0;
    QImage image;
};
using FramePtr = std::shared_ptr<const Frame>;
QImage render(const Data &, const std::vector<Tile> &, QSize size, const Style &, const qtx::CancelToken &);

} // namespace treemap

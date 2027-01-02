#include "treemap/treemapframe.h"

#include "core/os.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFontMetrics>
#include <QPainter>

#include "view/format.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace treemap {

namespace {

constexpr double kMinTileArea = 30;  // smaller ones are merged
constexpr int kMinTileSide = 3;
constexpr int kInset = 2;
constexpr int kMinContainerWidth = 64, kMinContainerHeight = 60;
constexpr int kMaxDepth = 64;

QString text(std::string_view s) { return QString::fromUtf8(s.data(), qsizetype(s.size())); }

class Layouter {
public:
    Layouter(const Data &data, const qtx::CancelToken &token) : data_(data), token_(token) {}

    void folder(uint32_t node, QRect r, int depth)
    {
        const uint32_t first = data_.childStart[node], last = data_.childStart[node + 1];
        uint64_t known = 0;
        for (uint32_t i = first; i < last; ++i)
            known += data_.nodes[data_.children[i]].bytes;
        // What the index left out because it was too small to matter.
        const uint64_t omitted = data_.nodes[node].bytes > known ? data_.nodes[node].bytes - known : 0;
        const double total = double(known) + double(omitted);
        if (total <= 0 || r.isEmpty())
            return;
        const double scale = double(r.width()) * r.height() / total;

        // Everything from the first child that is too small on becomes one tile.
        uint32_t end = first;
        uint64_t shown = 0;
        while (end < last && double(data_.nodes[data_.children[end]].bytes) * scale >= kMinTileArea)
            shown += data_.nodes[data_.children[end++]].bytes;
        const uint64_t rest = known - shown + omitted;

        struct Part {
            uint64_t bytes;
            uint32_t node, count;
            bool merged;
        };
        std::vector<Part> parts;
        parts.reserve(end - first + 1);
        for (uint32_t i = first; i < end; ++i)
            parts.push_back({data_.nodes[data_.children[i]].bytes, data_.children[i], 0, false});
        // A single left-over item keeps its own name.
        if (rest && last - end == 1 && !omitted)
            parts.push_back({rest, data_.children[end], 0, false});
        else if (rest)
            parts.push_back({rest, node, omitted ? 0 : last - end, true});
        // Keeps the squares square when many tiny files add up to a large tile.
        std::ranges::stable_sort(parts, std::greater<>(), &Part::bytes);

        // Squarify: fill the shorter side of what is left with a row for as long as that
        // makes its worst aspect ratio better.
        double left = double(r.x()), top = double(r.y()), width = r.width(), height = r.height();
        for (size_t i = 0; i < parts.size() && !token_.cancelled();) {
            const bool vertical = width >= height; // the row is a column at the left
            const double side = vertical ? height : width;
            if (side <= 0)
                break;
            double sum = 0, worst = INFINITY;
            size_t j = i;
            for (; j < parts.size(); ++j) {
                const double area = double(parts[j].bytes) * scale;
                const double s = sum + area, biggest = double(parts[i].bytes) * scale;
                const double w = std::max(side * side * biggest / (s * s), s * s / (side * side * area));
                if (w > worst)
                    break;
                worst = w;
                sum = s;
            }
            const double thickness = j == parts.size() ? (vertical ? width : height) : sum / side;
            double at = vertical ? top : left;
            for (size_t k = i; k < j; ++k) {
                const double length = double(parts[k].bytes) * scale / sum * side;
                // Rounding both edges the same way everywhere leaves no holes or overlaps.
                const QRectF f = vertical ? QRectF(left, at, thickness, length) : QRectF(at, top, length, thickness);
                const int x0 = int(std::lround(f.left())), y0 = int(std::lround(f.top()));
                const int x1 = std::min(int(std::lround(f.right())), r.x() + r.width());
                const int y1 = std::min(int(std::lround(f.bottom())), r.y() + r.height());
                place(parts[k].node, parts[k].bytes, parts[k].count, parts[k].merged,
                      QRect(x0, y0, x1 - x0, y1 - y0), depth);
                at += length;
            }
            (vertical ? left : top) += thickness;
            (vertical ? width : height) -= thickness;
            i = j;
        }
    }

    std::vector<Tile> tiles;

private:
    void place(uint32_t node, uint64_t bytes, uint32_t count, bool merged, QRect r, int depth)
    {
        if (r.width() < kMinTileSide || r.height() < kMinTileSide)
            return;
        Tile tile;
        tile.node = node;
        tile.count = count;
        tile.bytes = bytes;
        tile.depth = uint16_t(depth);
        const bool open = !merged && data_.childStart[node] != data_.childStart[node + 1]
                          && r.width() >= kMinContainerWidth && r.height() >= kMinContainerHeight
                          && depth < kMaxDepth;
        tile.kind = merged ? Tile::Merged : open ? Tile::Container : Tile::Item;
        tile.rect = r.adjusted(0, 0, -1, -1); // the gap to the next tile
        tiles.push_back(tile);
        if (open)
            folder(node, tile.rect.adjusted(kInset + 1, kHeader + kInset, -kInset, -kInset), depth + 1);
    }

    const Data &data_;
    const qtx::CancelToken &token_;
};

} // namespace

Data::Data(std::vector<qtx::IndexService::MapNode> list) : nodes(std::move(list))
{
    const auto count = uint32_t(nodes.size());
    childStart.assign(count + 2, 0);
    // Parents come first. A node that says otherwise could make a cycle; it is ignored.
    const auto valid = [this](uint32_t i) { return nodes[i].parent < i; };
    for (uint32_t i = 1; i < count; ++i) {
        if (valid(i))
            ++childStart[nodes[i].parent + 2];
    }
    for (uint32_t i = 2; i < count + 2; ++i)
        childStart[i] += childStart[i - 1];
    children.resize(childStart[count + 1]);
    for (uint32_t i = 1; i < count; ++i) {
        if (valid(i))
            children[childStart[nodes[i].parent + 1]++] = i;
    }
    childStart.pop_back();
    const auto larger = [this](uint32_t a, uint32_t b) { return nodes[a].bytes > nodes[b].bytes; };
    for (uint32_t i = 0; i < count; ++i) { // normally in order already
        const auto from = children.begin() + childStart[i], to = children.begin() + childStart[i + 1];
        if (!std::is_sorted(from, to, larger))
            std::stable_sort(from, to, larger);
    }
}

std::string Data::path(uint32_t node) const
{
    std::vector<uint32_t> chain;
    for (; node; node = nodes[node].parent)
        chain.push_back(node);
    std::string out = nodes.front().name;
    for (auto it = chain.rbegin(); it != chain.rend(); ++it)
        out = qtx::joinPath(out, nodes[*it].name);
    return out;
}

QRect Tile::header() const
{
    return kind == Container ? QRect(rect.x(), rect.y(), rect.width(), kHeader) : rect;
}

std::vector<Tile> layout(const Data &data, QSize area, const qtx::CancelToken &token)
{
    if (data.nodes.empty())
        return {};
    Layouter layouter(data, token);
    layouter.folder(0, QRect(QPoint(0, 0), area), 0);
    return std::move(layouter.tiles);
}

Style Style::current(Scheme scheme, qreal dpr)
{
    Style s;
    for (size_t i = 0; i < s.colors.size(); ++i)
        s.colors[i] = tok(Tok(i));
    s.font = Theme::instance().font(TextStyle::Small);
    s.dark = Theme::instance().isDark();
    s.dpr = dpr;
    s.scheme = scheme;
    s.nowMs = QDateTime::currentMSecsSinceEpoch();
    return s;
}

std::array<QColor, 5> sizeRamp(bool dark)
{
    if (dark)
        return {QColor(0x6F8F86), QColor(0x74A396), QColor(0x79B8A6), QColor(0x7FCDB7), QColor(0x8BE3CB)};
    return {QColor(0x4F7D72), QColor(0x3D7468), QColor(0x2C6659), QColor(0x1B5448), QColor(0x0B4338)};
}

std::array<QColor, 5> ageRamp(bool dark)
{
    if (dark)
        return {QColor(0xD9A24A), QColor(0xC3AC7C), QColor(0xABB5A8), QColor(0x95BACB), QColor(0x82BFEE)};
    return {QColor(0x8A5A12), QColor(0x776235), QColor(0x656A55), QColor(0x466B78), QColor(0x1F6492)};
}

std::array<Tok, 5> depthTokens() { return {Tok::Document, Tok::Code, Tok::Image, Tok::Audio, Tok::Program}; }

int ageStep(qint64 mtimeMs, qint64 nowMs)
{
    const qint64 days = (nowMs - mtimeMs) / 86'400'000;
    return days > 3 * 365 ? 0 : days > 365 ? 1 : days > 90 ? 2 : days > 30 ? 3 : 4;
}

QString extensionOf(std::string_view name)
{
    const size_t dot = name.rfind('.');
    return dot == std::string_view::npos || dot == 0 ? QString() : text(name.substr(dot + 1));
}

QString mergedText(const Tile &tile)
{
    return tile.count ? QCoreApplication::translate("TreemapView", "%L1 small items").arg(tile.count)
                      : QCoreApplication::translate("TreemapView", "Small items");
}

QImage render(const Data &data, const std::vector<Tile> &tiles, QSize size, const Style &style,
              const qtx::CancelToken &token)
{
    QImage image((QSizeF(size) * style.dpr).toSize(), QImage::Format_RGB32);
    if (image.isNull())
        return image;
    image.setDevicePixelRatio(style.dpr);
    const auto color = [&style](Tok t) { return style.colors[size_t(t)]; };
    image.fill(color(Tok::Surface));

    uint64_t smallest = UINT64_MAX, largest = 1;
    for (const Tile &t : tiles) {
        if (t.kind == Tile::Item) {
            smallest = std::min(smallest, t.bytes);
            largest = std::max(largest, t.bytes);
        }
    }
    const double low = std::log(double(std::max<uint64_t>(smallest == UINT64_MAX ? 1 : smallest, 1)));
    const double range = std::max(std::log(double(largest)) - low, 1e-9);
    const auto sizes = sizeRamp(style.dark), ages = ageRamp(style.dark);

    const auto fillFor = [&](const Tile &tile) -> QColor {
        if (tile.kind == Tile::Merged)
            return color(Tok::Other);
        const auto &node = data.nodes[tile.node];
        switch (style.scheme) {
        case Scheme::Type:
            return color(node.attrs & qtx::kDir ? Tok::Folder : typeToken(extensionOf(node.name)));
        case Scheme::Size: {
            const double at = (std::log(double(std::max<uint64_t>(tile.bytes, 1))) - low) / range;
            return sizes[size_t(std::clamp(int(at * 5), 0, 4))];
        }
        case Scheme::Age:
            return node.mtimeMs ? ages[size_t(ageStep(node.mtimeMs, style.nowMs))] : color(Tok::Other);
        case Scheme::Depth: return color(depthTokens()[tile.depth % 5]);
        }
        return color(Tok::Other);
    };

    QPainter p(&image);
    p.setFont(style.font);
    const QFontMetrics fm(style.font);
    const QColor label = style.dark ? QColor(0x101413) : QColor(Qt::white);
    for (size_t i = 0; i < tiles.size(); ++i) {
        if (i % 256 == 0 && token.cancelled())
            return {};
        const Tile &tile = tiles[i];
        const QRect &r = tile.rect;
        const auto name = [&] {
            return tile.kind == Tile::Merged ? mergedText(tile) : text(data.nodes[tile.node].name);
        };
        if (tile.kind == Tile::Container) {
            p.fillRect(r, color(Tok::Line));
            p.fillRect(r.adjusted(1, 1, -1, -1), color(Tok::Surface));
            QRect head = tile.header().adjusted(1, 1, -1, 0);
            p.fillRect(head, color(Tok::Chrome));
            head.adjust(5, 0, -5, 0);
            const QString bytes = formatSize(tile.bytes);
            const int bytesWidth = fm.horizontalAdvance(bytes);
            if (head.width() > bytesWidth + 48) {
                p.setPen(color(Tok::Text2));
                p.drawText(head, Qt::AlignRight | Qt::AlignVCenter, bytes);
                head.setRight(head.right() - bytesWidth - 8);
            }
            p.setPen(color(Tok::Text));
            p.drawText(head, Qt::AlignLeft | Qt::AlignVCenter, fm.elidedText(name(), Qt::ElideMiddle, head.width()));
            continue;
        }
        p.fillRect(r, fillFor(tile));
        if (r.width() < 48 || r.height() < 20)
            continue;
        p.setPen(label);
        const QRect inner = r.adjusted(7, 5, -7, -2);
        const QString line = fm.elidedText(name(), Qt::ElideMiddle, inner.width());
        if (r.height() < 2 * fm.height() + 7 || r.width() < 64 || r.height() < 36) {
            p.drawText(r.height() < 36 ? r.adjusted(7, 1, -7, -1) : inner, r.height() < 36 ? Qt::AlignLeft | Qt::AlignVCenter : Qt::AlignLeft | Qt::AlignTop, line);
            continue;
        }
        p.drawText(inner, Qt::AlignLeft | Qt::AlignTop, line);
        p.drawText(inner.adjusted(0, fm.height(), 0, 0), Qt::AlignLeft | Qt::AlignTop,
                   fm.elidedText(formatSize(tile.bytes), Qt::ElideRight, inner.width()));
    }
    return image;
}

} // namespace treemap

#include "theme/icons.h"

#include "core/types.h"

#include <QHash>
#include <QPainter>
#include <QPainterPath>

#include <cmath>

namespace {

// A few helpers keep the drawings below readable.
struct Pen {
    QPainter &p;
    QColor color;
    double scale; // pixels per grid unit

    void line(std::initializer_list<QPointF> points) const { p.drawPolyline(QPolygonF(QList<QPointF>(points))); }
    void closed(std::initializer_list<QPointF> points) const { p.drawPolygon(QPolygonF(QList<QPointF>(points))); }
    void rect(double x, double y, double w, double h, double r = 0) const { p.drawRoundedRect(QRectF(x, y, w, h), r, r); }
    void circle(double x, double y, double r) const { p.drawEllipse(QPointF(x, y), r, r); }
    void fill(const QPainterPath &path, QColor c) const { p.fillPath(path, c); }
    void solid(std::initializer_list<QPointF> points) const
    {
        QPainterPath path;
        path.addPolygon(QPolygonF(QList<QPointF>(points)));
        path.closeSubpath();
        p.fillPath(path, color);
    }
};

void page(const Pen &d)
{
    QPainterPath path;
    path.moveTo(3.5, 1.5);
    path.lineTo(9.5, 1.5);
    path.lineTo(12.5, 4.5);
    path.lineTo(12.5, 14.5);
    path.lineTo(3.5, 14.5);
    path.closeSubpath();
    QColor tint = d.color;
    tint.setAlpha(28);
    d.fill(path, tint);
    d.p.drawPath(path);
    d.line({{9.5, 1.5}, {9.5, 4.5}, {12.5, 4.5}});
}

void folder(const Pen &d)
{
    QPainterPath path;
    path.moveTo(1, 4);
    path.quadTo(1, 3, 2, 3);
    path.lineTo(5.6, 3);
    path.lineTo(7.1, 4.5);
    path.lineTo(14, 4.5);
    path.quadTo(15, 4.5, 15, 5.5);
    path.lineTo(15, 12);
    path.quadTo(15, 13, 14, 13);
    path.lineTo(2, 13);
    path.quadTo(1, 13, 1, 12);
    path.closeSubpath();
    d.fill(path, d.color);
    // The front edge, so that the shape still reads as a folder when it is large.
    if (d.scale >= 2) {
        QPainterPath front;
        front.addRoundedRect(QRectF(1, 6.1, 14, 6.9), 0.9, 0.9);
        d.fill(front, d.color.lightness() > 110 ? d.color.lighter(116) : d.color.lighter(128));
    }
}

void draw(const Pen &d, Glyph g)
{
    switch (g) {
    case Glyph::Back: d.line({{13, 8}, {3, 8}}); d.line({{7, 4}, {3, 8}, {7, 12}}); break;
    case Glyph::Forward: d.line({{3, 8}, {13, 8}}); d.line({{9, 4}, {13, 8}, {9, 12}}); break;
    case Glyph::Up: d.line({{8, 13}, {8, 3}}); d.line({{4, 7}, {8, 3}, {12, 7}}); break;
    case Glyph::Refresh:
    case Glyph::Scan:
        d.p.drawArc(QRectF(3, 3, 10, 10), 30 * 16, 285 * 16);
        d.line({{12.6, 2.6}, {12.6, 5.6}, {9.6, 5.6}});
        break;
    case Glyph::Home: d.line({{2, 8}, {8, 2.5}, {14, 8}}); d.line({{3.5, 7}, {3.5, 13.5}, {12.5, 13.5}, {12.5, 7}}); d.line({{6.5, 13.5}, {6.5, 9.5}, {9.5, 9.5}, {9.5, 13.5}}); break;
    case Glyph::Desktop: d.rect(1.5, 2.5, 13, 9, 1); d.line({{5.5, 14}, {10.5, 14}}); d.line({{8, 11.5}, {8, 14}}); break;
    case Glyph::Document: page(d); d.line({{5.5, 7.5}, {10.5, 7.5}}); d.line({{5.5, 9.5}, {10.5, 9.5}}); d.line({{5.5, 11.5}, {8.5, 11.5}}); break;
    case Glyph::Download: d.line({{8, 2.5}, {8, 10}}); d.line({{4.8, 7}, {8, 10.2}, {11.2, 7}}); d.line({{2.5, 11}, {2.5, 13.5}, {13.5, 13.5}, {13.5, 11}}); break;
    case Glyph::Picture: d.rect(1.5, 2.5, 13, 11, 1); d.line({{2, 11.5}, {6, 7.5}, {9, 10.5}, {11, 8.8}, {14, 11.5}}); d.circle(11, 5.5, 1); break;
    case Glyph::Music: d.line({{6, 12}, {6, 3.5}, {12.5, 2.5}, {12.5, 11}}); d.circle(4.5, 12, 1.5); d.circle(11, 11, 1.5); break;
    case Glyph::Film: d.rect(1.5, 3.5, 13, 9, 1); d.solid({{6.5, 5.8}, {10.5, 8}, {6.5, 10.2}}); break;
    case Glyph::Drive: d.rect(1.5, 4.5, 13, 7, 1); d.line({{4, 9.5}, {8, 9.5}}); d.circle(12, 9.5, 0.5); break;
    case Glyph::Network: d.rect(4.5, 1.5, 7, 5, 0.8); d.line({{8, 6.5}, {8, 11.5}}); d.line({{2, 11.5}, {14, 11.5}}); d.circle(8, 11.5, 1.5); break;
    case Glyph::Bin: d.line({{2.5, 4.5}, {13.5, 4.5}}); d.line({{6, 4.5}, {6, 2.5}, {10, 2.5}, {10, 4.5}}); d.line({{4, 4.5}, {4.6, 13.5}, {11.4, 13.5}, {12, 4.5}}); d.line({{6.8, 7}, {6.8, 11}}); d.line({{9.2, 7}, {9.2, 11}}); break;
    case Glyph::Pin: d.line({{5.5, 2.5}, {10.5, 2.5}}); d.line({{6.5, 2.5}, {6.2, 7}, {4, 9.5}, {12, 9.5}, {9.8, 7}, {9.5, 2.5}}); d.line({{8, 9.5}, {8, 14}}); break;
    case Glyph::ChevronRight: d.line({{6.5, 4.5}, {10, 8}, {6.5, 11.5}}); break;
    case Glyph::ChevronDown: d.line({{4.5, 6.5}, {8, 10}, {11.5, 6.5}}); break;
    case Glyph::Close: d.line({{4.5, 4.5}, {11.5, 11.5}}); d.line({{11.5, 4.5}, {4.5, 11.5}}); break;
    case Glyph::Plus: d.line({{8, 3.5}, {8, 12.5}}); d.line({{3.5, 8}, {12.5, 8}}); break;
    case Glyph::Ellipsis:
        for (const double x : {3.5, 8.0, 12.5}) {
            QPainterPath dot;
            dot.addEllipse(QPointF(x, 8), 1.1, 1.1);
            d.fill(dot, d.color);
        }
        break;
    case Glyph::Filter: d.line({{2.5, 4}, {13.5, 4}}); d.line({{4.5, 8}, {11.5, 8}}); d.line({{6.5, 12}, {9.5, 12}}); break;
    case Glyph::Search: d.circle(7, 7, 4.5); d.line({{10.3, 10.3}, {14, 14}}); break;
    case Glyph::Sort: d.line({{5, 3}, {5, 13}}); d.line({{2.5, 10.5}, {5, 13}, {7.5, 10.5}}); d.line({{11, 13}, {11, 3}}); d.line({{8.5, 5.5}, {11, 3}, {13.5, 5.5}}); break;
    case Glyph::View: d.rect(2.5, 2.5, 4.5, 4.5, 0.5); d.rect(9, 2.5, 4.5, 4.5, 0.5); d.rect(2.5, 9, 4.5, 4.5, 0.5); d.rect(9, 9, 4.5, 4.5, 0.5); break;
    case Glyph::Map: d.rect(1.5, 2.5, 13, 11, 0.5); d.line({{8.5, 2.5}, {8.5, 13.5}}); d.line({{8.5, 8.5}, {14.5, 8.5}}); d.line({{11.5, 8.5}, {11.5, 13.5}}); break;
    case Glyph::Preview: d.rect(1.5, 2.5, 13, 11, 0.5); d.line({{9.5, 2.5}, {9.5, 13.5}}); d.line({{11.2, 5.5}, {12.8, 5.5}}); d.line({{11.2, 7.5}, {12.8, 7.5}}); break;
    case Glyph::NewFolder: d.line({{8.5, 12.5}, {1.5, 12.5}, {1.5, 3.5}, {5.5, 3.5}, {7, 5}, {14.5, 5}, {14.5, 8}}); d.line({{12, 9.5}, {12, 14.5}}); d.line({{9.5, 12}, {14.5, 12}}); break;
    case Glyph::Cut: d.circle(4.5, 12, 1.8); d.circle(11.5, 12, 1.8); d.line({{5.5, 10.5}, {10.5, 2}}); d.line({{10.5, 10.5}, {5.5, 2}}); break;
    case Glyph::Copy: d.rect(5.5, 5.5, 8, 8.5, 0.8); d.line({{3.5, 10.5}, {2.5, 10.5}, {2.5, 2}, {10.5, 2}, {10.5, 3.5}}); break;
    case Glyph::Paste: d.rect(2.5, 3, 11, 11.5, 0.8); d.rect(5.5, 1.5, 5, 3, 0.5); d.line({{5.5, 8}, {10.5, 8}}); d.line({{5.5, 11}, {10.5, 11}}); break;
    case Glyph::Rename: d.closed({{3, 13}, {3.6, 10.2}, {10.8, 3}, {13, 5.2}, {5.8, 12.4}}); d.line({{9.2, 4.6}, {11.4, 6.8}}); break;
    case Glyph::Undo: d.line({{6, 3}, {3, 6}, {6, 9}}); d.p.drawArc(QRectF(5.5, 6, 7.5, 7), -90 * 16, 180 * 16); d.line({{3, 6}, {9.25, 6}}); d.line({{9.25, 13}, {6, 13}}); break;
    case Glyph::Check: d.line({{3, 8.5}, {6.5, 12}, {13, 4.5}}); break;
    case Glyph::Warning: d.closed({{8, 2}, {14.5, 13.5}, {1.5, 13.5}}); d.line({{8, 6.5}, {8, 9.5}}); d.line({{8, 11.6}, {8, 11.7}}); break;
    case Glyph::Folder: folder(d); break;
    case Glyph::File: page(d); break;
    case Glyph::ImageFile: page(d); d.solid({{5, 12}, {7.2, 8.2}, {8.6, 10.2}, {9.4, 9.2}, {11, 12}}); break;
    case Glyph::VideoFile: page(d); d.solid({{6.3, 7}, {10.6, 9.5}, {6.3, 12}}); break;
    case Glyph::AudioFile: page(d); d.line({{6.5, 8.5}, {6.5, 11.5}}); d.line({{9.5, 7}, {9.5, 11.5}}); break;
    case Glyph::DocumentFile: page(d); d.line({{5.5, 7.5}, {10.5, 7.5}}); d.line({{5.5, 9.7}, {10.5, 9.7}}); d.line({{5.5, 11.9}, {8.5, 11.9}}); break;
    case Glyph::ArchiveFile: page(d); d.line({{6, 3.2}, {7.4, 3.2}}); d.line({{7, 5.2}, {8.4, 5.2}}); d.line({{6, 7.2}, {7.4, 7.2}}); d.line({{7, 9.2}, {8.4, 9.2}}); d.line({{6, 11.2}, {7.4, 11.2}}); break;
    case Glyph::CodeFile: page(d); d.line({{6.8, 7.5}, {5.2, 9.5}, {6.8, 11.5}}); d.line({{9.2, 7.5}, {10.8, 9.5}, {9.2, 11.5}}); break;
    case Glyph::ProgramFile:
        d.rect(1.5, 2.5, 13, 11, 0.8);
        d.solid({{1.5, 2.5}, {14.5, 2.5}, {14.5, 5.5}, {1.5, 5.5}});
        break;
    case Glyph::LinkMark:
    case Glyph::LockMark: {
        QPainterPath plate;
        plate.addRoundedRect(QRectF(0.5, 0.5, 15, 15), 2, 2);
        d.fill(plate, tok(Tok::Surface));
        if (g == Glyph::LinkMark) {
            d.line({{4, 12}, {12, 4}});
            d.line({{6, 4}, {12, 4}, {12, 10}});
        } else {
            d.solid({{3.5, 7.5}, {12.5, 7.5}, {12.5, 13.5}, {3.5, 13.5}});
            d.p.drawArc(QRectF(5.5, 2.5, 5, 8), 0, 180 * 16);
        }
        break;
    }
    case Glyph::None: break;
    }
}

QHash<quint64, QPixmap> &cache()
{
    static QHash<quint64, QPixmap> pixmaps;
    static const auto clearing = QObject::connect(&Theme::instance(), &Theme::changed, [] { pixmaps.clear(); });
    Q_UNUSED(clearing)
    return pixmaps;
}

} // namespace

QPixmap glyphPixmap(Glyph g, QColor color, int px, qreal ratio)
{
    const quint64 key = quint64(color.rgba()) | quint64(g) << 32 | quint64(px & 0xFFF) << 40
        | quint64(std::lround(ratio * 32) & 0xFFF) << 52;
    auto &pixmaps = cache();
    if (const auto it = pixmaps.constFind(key); it != pixmaps.constEnd())
        return *it;

    const int device = qMax(1, int(std::ceil(px * ratio)));
    QPixmap pixmap(device, device);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    const double scale = device / 16.0;
    painter.scale(scale, scale);
    // Large icons get a stroke that grows more slowly than the icon itself. The marks are
    // drawn at half size and need a heavier one.
    const bool mark = g == Glyph::LinkMark || g == Glyph::LockMark;
    const double logical = px / 16.0;
    const double stroke = mark ? 2.2 : 1.25 * std::pow(qMax(1.0, logical), 0.55) / qMax(1.0, logical);
    painter.setPen(QPen(color, stroke, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    draw({painter, color, logical}, g);
    painter.end();
    pixmap.setDevicePixelRatio(ratio);
    pixmaps.insert(key, pixmap);
    return pixmap;
}

void paintGlyph(QPainter &p, const QRect &rect, Glyph g, QColor color, int px)
{
    if (g == Glyph::None)
        return;
    if (!px)
        px = qMin(rect.width(), rect.height());
    p.drawPixmap(rect.x() + (rect.width() - px) / 2, rect.y() + (rect.height() - px) / 2,
                 glyphPixmap(g, color, px, p.device()->devicePixelRatioF()));
}

FileIcon fileIcon(QStringView extension, quint16 attrs)
{
    if (attrs & qtx::kDir)
        return {Glyph::Folder, Tok::Folder};
    const Tok type = typeToken(extension);
    switch (type) {
    case Tok::Image: return {Glyph::ImageFile, type};
    case Tok::Video: return {Glyph::VideoFile, type};
    case Tok::Audio: return {Glyph::AudioFile, type};
    case Tok::Document: return {Glyph::DocumentFile, type};
    case Tok::Archive: return {Glyph::ArchiveFile, type};
    case Tok::Code: return {Glyph::CodeFile, type};
    case Tok::Program: return {Glyph::ProgramFile, type};
    default: return {Glyph::File, Tok::Other};
    }
}

#include "images/typeicon.h"

#include "core/types.h"

#include <QHash>
#include <QPainter>
#include <QPainterPath>

#include <cmath>

namespace {

struct IconKey {
    QRgb line, fill;
    int px;
    uint16_t overlays;
    Tok type;
    bool operator==(const IconKey &) const = default;
};
size_t qHash(const IconKey &k, size_t seed = 0)
{
    return qHashMulti(seed, k.line, k.fill, k.px, k.overlays, int(k.type));
}

void drawMark(QPainter &p, Tok type, const QColor &color, qreal stroke)
{
    p.setPen(QPen(color, stroke, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    const auto lines = [&p](std::initializer_list<QLineF> l) { p.drawLines(l.begin(), int(l.size())); };
    switch (type) {
    case Tok::Image:
        p.drawPolyline(QPolygonF{{4.8, 11.6}, {7, 8.2}, {8.6, 10.4}, {9.6, 9.2}, {11.2, 11.6}});
        break;
    case Tok::Video:
        p.setBrush(color);
        p.drawPolygon(QPolygonF{{6.6, 7.8}, {6.6, 11.6}, {10, 9.7}});
        break;
    case Tok::Audio: lines({{6.6, 7.8, 6.6, 11.8}, {9.4, 9.2, 9.4, 11.8}}); break;
    case Tok::Document: lines({{5.5, 7.5, 10.5, 7.5}, {5.5, 9.7, 10.5, 9.7}, {5.5, 11.9, 8.5, 11.9}}); break;
    case Tok::Archive: lines({{7.2, 6.4, 8.8, 6.4}, {7.2, 8.3, 8.8, 8.3}, {7.2, 10.2, 8.8, 10.2}, {7.2, 12, 8.8, 12}}); break;
    case Tok::Code:
        p.drawPolyline(QPolygonF{{6.9, 7.7}, {5, 9.7}, {6.9, 11.7}});
        p.drawPolyline(QPolygonF{{9.1, 7.7}, {11, 9.7}, {9.1, 11.7}});
        break;
    default: break;
    }
}

QPixmap draw(const IconKey &key)
{
    QPixmap pixmap(key.px, key.px);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    const qreal scale = key.px / 16.0;
    p.scale(scale, scale);
    // Large icons keep a light line instead of a scaled-up one.
    const qreal stroke = 1.25 * std::pow(qMax(1.0, scale), 0.6) / scale;
    const QColor line = QColor::fromRgba(key.line), fill = QColor::fromRgba(key.fill);

    if (key.type == Tok::Folder) {
        QPainterPath path(QPointF(1.5, 4));
        path.lineTo(1.5, 13);
        path.lineTo(14.5, 13);
        path.lineTo(14.5, 5);
        path.lineTo(7.8, 5);
        path.lineTo(6.3, 3);
        path.lineTo(1.5, 3);
        path.closeSubpath();
        p.setPen(QPen(fill, stroke * 0.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.fillPath(path, fill);
        p.drawPath(path);
    } else if (key.type == Tok::Program) {
        p.setPen(QPen(line, stroke, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawRect(QRectF(2.5, 3.5, 11, 10));
        p.setPen(Qt::NoPen);
        p.fillRect(QRectF(2.5, 3.5, 11, 2.8), fill);
    } else {
        p.setPen(QPen(line, stroke, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolygon(QPolygonF{{3.5, 1.5}, {9.5, 1.5}, {12.5, 4.5}, {12.5, 14.5}, {3.5, 14.5}});
        p.drawPolyline(QPolygonF{{9.5, 1.5}, {9.5, 4.5}, {12.5, 4.5}});
        drawMark(p, key.type, fill, stroke);
    }

    if (key.overlays) {
        p.setPen(Qt::NoPen);
        p.setBrush(tok(Tok::Surface));
        p.drawRect(QRectF(0, 8, 8, 8));
        p.setPen(QPen(line, 1.1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        if (key.overlays & qtx::kReparse) {
            p.drawLine(QLineF(2, 14, 6, 10));
            p.drawPolyline(QPolygonF{{3, 10}, {6, 10}, {6, 13}});
        } else {
            p.drawArc(QRectF(2.6, 9, 2.8, 4), 0, 180 * 16);
            p.fillRect(QRectF(1.6, 11.3, 4.8, 3.6), line);
        }
    }
    return pixmap;
}

} // namespace

QPixmap typeIconPixmap(Tok type, uint16_t attrs, int px)
{
    static QHash<IconKey, QPixmap> cache;
    const IconKey key{tok(Tok::Text2).rgba(), tok(type).rgba(), qBound(8, px, 1024),
                      uint16_t(attrs & (qtx::kReparse | qtx::kReadOnly)), type};
    const auto found = cache.constFind(key);
    if (found != cache.cend())
        return *found;
    if (cache.size() > 256) // many sizes and themes; cheap to draw again
        cache.clear();
    return *cache.insert(key, draw(key));
}

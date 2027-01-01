#include "view/columnheader.h"

#include "theme/icons.h"

#include <QMouseEvent>
#include <QPainter>

using qtx::SortKey;

namespace {
constexpr int kPad = 12, kMinName = 180, kMinColumn = 60, kEdge = 4;
}

Columns::Placed Columns::place(int width) const
{
    Placed p;
    int right = width - kPad;
    const bool withDate = width >= kPad + kMinName + date + size;
    const bool withType = withDate && width >= kPad + kMinName + date + type + size;
    const auto take = [&right](int w) {
        right -= w;
        return QRect(right, 0, w, 1);
    };
    p.size = take(size);
    if (withType)
        p.type = take(type);
    if (withDate)
        p.date = take(date);
    p.name = QRect(kPad, 0, qMax(0, right - kPad), 1);
    return p;
}

ColumnHeader::ColumnHeader(QWidget *parent) : QWidget(parent)
{
    setMouseTracking(true);
    setAttribute(Qt::WA_OpaquePaintEvent);
    connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
}

QSize ColumnHeader::sizeHint() const { return {200, Theme::instance().rowHeight(28)}; }

void ColumnHeader::setColumns(const Columns &c)
{
    columns_ = c;
    update();
}

void ColumnHeader::setSpec(const qtx::ViewSpec &spec)
{
    key_ = spec.key;
    descending_ = spec.descending;
    update();
}

QVector<ColumnHeader::Part> ColumnHeader::parts() const
{
    const Columns::Placed p = columns_.place(width());
    QVector<Part> out{{SortKey::Name, QStringLiteral("Name"), p.name, false}};
    if (!p.date.isNull())
        out.append({key_ == SortKey::Created ? SortKey::Created : SortKey::Modified,
                    key_ == SortKey::Created ? QStringLiteral("Date created") : QStringLiteral("Date modified"), p.date, false});
    if (!p.type.isNull())
        out.append({SortKey::Type, QStringLiteral("Type"), p.type, false});
    out.append({SortKey::Size, QStringLiteral("Size"), p.size, true});
    for (Part &part : out)
        part.rect = QRect(part.rect.x(), 0, part.rect.width(), height());
    return out;
}

int ColumnHeader::partAt(QPoint pos) const
{
    const auto all = parts();
    for (int i = 0; i < all.size(); ++i) {
        if (all[i].rect.contains(pos))
            return i;
    }
    return -1;
}

int ColumnHeader::edgeAt(QPoint pos) const
{
    const auto all = parts();
    for (int i = 1; i < all.size(); ++i) {
        if (qAbs(pos.x() - all[i].rect.left()) <= kEdge)
            return i;
    }
    return -1;
}

void ColumnHeader::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), tok(Tok::Surface));
    p.setFont(Theme::instance().font(TextStyle::Small));
    const auto all = parts();
    for (int i = 0; i < all.size(); ++i) {
        const Part &part = all[i];
        QRect cell = part.rect;
        if (i == 0)
            cell.setLeft(0);
        if (i == hover_)
            p.fillRect(cell.adjusted(i ? 1 : 0, 0, 0, -1), tok(Tok::Hover));
        if (i > 0) // where the edge can be dragged
            p.fillRect(cell.left(), 7, 1, height() - 15, tok(Tok::Line));
        const bool sorted = part.key == key_;
        const int text = p.fontMetrics().horizontalAdvance(part.label);
        const QRect inner = part.rect.adjusted(i ? 8 : 0, 0, 0, -1);
        const int x = part.right ? inner.right() + 1 - text : inner.left();
        p.setPen(tok(sorted ? Tok::Text : Tok::Text2));
        p.drawText(QRect(x, 0, qMin(text, inner.width()) + 1, height() - 1), Qt::AlignVCenter | Qt::AlignLeft, part.label);
        if (sorted) {
            const int cx = part.right ? x - 10 : x + text + 10, cy = height() / 2 - 1;
            const int d = descending_ ? 2 : -2;
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(QPen(tok(Tok::Accent), 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawPolyline(QPolygon({{cx - 4, cy - d}, {cx, cy + d}, {cx + 4, cy - d}}));
            p.setRenderHint(QPainter::Antialiasing, false);
        }
    }
    p.fillRect(0, height() - 1, width(), 1, tok(Tok::Line));
}

void ColumnHeader::mousePressEvent(QMouseEvent *e)
{
    if (e->button() != Qt::LeftButton)
        return e->ignore();
    const QPoint pos = e->position().toPoint();
    const int edge = edgeAt(pos);
    if (edge < 0) {
        pressed_ = partAt(pos);
        return;
    }
    resizing_ = edge;
    pressX_ = pos.x();
    startWidth_ = parts().at(edge).rect.width();
}

void ColumnHeader::mouseMoveEvent(QMouseEvent *e)
{
    const QPoint pos = e->position().toPoint();
    if (resizing_ >= 0) {
        // Only Name is elastic, so dragging an edge changes the column to its right.
        const auto all = parts();
        if (resizing_ >= all.size())
            return;
        const int width = qBound(kMinColumn, startWidth_ + pressX_ - pos.x(),
                                 all[resizing_].rect.width() + qMax(0, all[0].rect.width() - kMinName));
        int &target = all[resizing_].key == SortKey::Size ? columns_.size
            : all[resizing_].key == SortKey::Type         ? columns_.type
                                                          : columns_.date;
        if (target != width) {
            target = width;
            update();
            Q_EMIT columnsChanged(columns_);
        }
        return;
    }
    const bool edge = edgeAt(pos) >= 0;
    setCursor(edge ? Qt::SplitHCursor : Qt::ArrowCursor);
    const int hover = edge ? -1 : partAt(pos);
    if (hover != std::exchange(hover_, hover))
        update();
}

void ColumnHeader::mouseReleaseEvent(QMouseEvent *e)
{
    const int pressed = std::exchange(pressed_, -1);
    if (std::exchange(resizing_, -1) >= 0 || e->button() != Qt::LeftButton)
        return;
    if (const int part = partAt(e->position().toPoint()); part >= 0 && part == pressed)
        Q_EMIT sortRequested(parts().at(part).key);
}

void ColumnHeader::mouseDoubleClickEvent(QMouseEvent *e)
{
    const int edge = edgeAt(e->position().toPoint());
    if (edge >= 0)
        Q_EMIT fitRequested(parts().at(edge).key);
    else
        mousePressEvent(e); // a fast second click sorts the other way
}

void ColumnHeader::leaveEvent(QEvent *)
{
    hover_ = -1;
    update();
}

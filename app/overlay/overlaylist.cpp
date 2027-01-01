#include "overlay/overlaylist.h"

#include "shell/commands.h"
#include "view/format.h"

#include <QMouseEvent>
#include <QPainter>
#include <QTextLayout>

OverlayList::OverlayList(QWidget *parent) : VirtualView(parent)
{
    setFocusPolicy(Qt::NoFocus);
    setSelecting(Selecting::One);
    setLayoutStrategy(std::make_unique<RowLayout>(rowHeight()));
    connect(&Theme::instance(), &Theme::changed, this, [this] { setLayoutStrategy(std::make_unique<RowLayout>(rowHeight())); });
}

int OverlayList::rowHeight()
{
    const Theme &t = Theme::instance();
    return qMax(kRow, QFontMetrics(t.font(TextStyle::Body)).height() + QFontMetrics(t.font(TextStyle::Small)).height() + 4);
}

void OverlayList::setRows(QVector<Overlay::Row> rows)
{
    rows_ = std::move(rows);
    setCount(int(rows_.size()));
    viewport()->update();
}

void OverlayList::append(const QVector<Overlay::Row> &more)
{
    const int current = this->current();
    rows_ += more;
    setCount(int(rows_.size()));
    if (current >= 0)
        setCurrent(current);
    viewport()->update();
}

void OverlayList::setTerms(const QStringList &terms)
{
    if (terms == terms_)
        return;
    terms_ = terms;
    viewport()->update(); // the rows may stay the same
}

void OverlayList::selectFirst()
{
    for (int i = 0; i < count(); ++i) {
        if (!isHeading(i))
            return setCurrent(i);
    }
}

void OverlayList::move(Qt::Key key)
{
    if (!count())
        return;
    const int from = qMax(current(), 0);
    int to = qBound(0, layoutStrategy().step(from, key), count() - 1);
    const int by = key == Qt::Key_Up || key == Qt::Key_PageUp || key == Qt::Key_Home ? -1 : 1;
    while (to >= 0 && to < count() && isHeading(to))
        to += by;
    if (to < 0 || to >= count())
        return to < 0 ? scrollTo(0) : void(); // shows the first heading again
    setCurrent(to);
}

QString OverlayList::accessibleText(int index) const
{
    const Overlay::Row &row = rows_[index];
    return row.detail.isEmpty() ? row.text : row.text + QStringLiteral(", ") + row.detail;
}

void OverlayList::paintBackground(QPainter &p, const Cell &cell, const ItemState &s)
{
    if (isHeading(cell.index))
        return;
    if (s.selected) {
        p.fillRect(cell.rect, tok(Tok::Sel));
        p.fillRect(cell.rect.x(), cell.rect.y(), 3, cell.rect.height(), tok(Tok::Accent));
    } else if (s.hover) {
        p.fillRect(cell.rect, tok(Tok::Hover));
    }
}

void OverlayList::paintItem(QPainter &p, const Cell &cell, const ItemState &)
{
    const Overlay::Row &row = rows_[cell.index];
    const Theme &theme = Theme::instance();
    QRect r = cell.rect.adjusted(12, 0, -12, 0);
    if (row.kind == Overlay::Row::Heading) {
        p.setFont(theme.font(TextStyle::Label));
        p.setPen(tok(Tok::Text2));
        p.drawText(r.adjusted(0, 0, 0, -6), Qt::AlignLeft | Qt::AlignBottom, row.text);
        return;
    }
    const QFont &body = theme.font(TextStyle::Body), &small = theme.font(TextStyle::Small);
    const QFontMetrics fm(body), sm(small);
    const QRect icon(r.x(), r.y(), 16, r.height());
    r.setLeft(r.left() + 28);
    bool below = false; // the detail stands under the name
    switch (row.kind) {
    case Overlay::Row::File:
    case Overlay::Row::Folder: {
        const FileIcon look = fileIcon(extensionOf(row.text), row.attrs);
        paintGlyph(p, icon, look.glyph, tok(look.color), 16);
        below = !row.detail.isEmpty();
        break;
    }
    case Overlay::Row::Recent: paintGlyph(p, icon, Glyph::Search, tok(Tok::Text2), 16); break;
    default: paintGlyph(p, icon, Glyph(row.attrs), tok(Tok::Text2), 16);
    }

    int width = r.width();
    if (!below && !row.detail.isEmpty()) {
        p.setFont(small);
        p.setPen(tok(Tok::Text2));
        p.drawText(r, Qt::AlignRight | Qt::AlignVCenter, row.detail);
        width -= sm.horizontalAdvance(row.detail) + 16;
    }
    // The bold parts are a little wider, and the room for that is taken off first.
    const QString name = elideName(row.text, QFontMetricsF(body), width - 12);
    QVector<QTextLayout::FormatRange> marks;
    for (const QString &term : terms_) {
        for (qsizetype at = 0; (at = name.indexOf(term, at, Qt::CaseInsensitive)) >= 0; at += term.size()) {
            QTextCharFormat format;
            format.setBackground(tok(Tok::Match));
            format.setFontWeight(QFont::DemiBold);
            marks.append({int(at), int(term.size()), format});
        }
    }
    const int top = below ? r.y() + (r.height() - fm.height() - sm.height()) / 2 : r.y() + (r.height() - fm.height()) / 2;
    QTextLayout text(name, body);
    QTextOption option;
    option.setWrapMode(QTextOption::NoWrap);
    text.setTextOption(option);
    text.setFormats(marks);
    text.beginLayout();
    text.createLine();
    text.endLayout();
    p.setPen(tok(Tok::Text));
    text.draw(&p, QPointF(r.x(), top));
    if (below) {
        p.setFont(small);
        p.setPen(tok(Tok::Text2));
        p.drawText(QRect(r.x(), top + fm.height(), r.width(), sm.height()), Qt::AlignLeft | Qt::AlignVCenter,
                   sm.elidedText(row.detail, Qt::ElideMiddle, r.width()));
    }
}

// One click runs a row, as in a menu.
void OverlayList::mousePressEvent(QMouseEvent *e)
{
    pressed_ = e->button() == Qt::LeftButton ? indexAt(e->position().toPoint()) : -1;
    if (pressed_ >= 0 && !isHeading(pressed_))
        setCurrent(pressed_);
}

void OverlayList::mouseReleaseEvent(QMouseEvent *e)
{
    const int at = std::exchange(pressed_, -1);
    if (at >= 0 && e->button() == Qt::LeftButton && at == indexAt(e->position().toPoint()) && !isHeading(at))
        Q_EMIT activated(at, e->modifiers());
}

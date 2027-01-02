#include "view/layout.h"

#include <algorithm>

void RowLayout::setGeometry(int count, QSize viewport)
{
    count_ = count;
    viewport_ = viewport;
}

QSize RowLayout::contentSize() const { return {viewport_.width(), count_ * row_}; }
QRect RowLayout::itemRect(int index) const { return {0, index * row_, viewport_.width(), row_}; }

std::pair<int, int> RowLayout::range(const QRect &area) const
{
    const int first = std::clamp(area.top() / row_, 0, count_);
    return {first, std::clamp(area.bottom() / row_ + 1, first, count_)};
}

void RowLayout::collect(const QRect &area, IndexRanges &out) const
{
    if (area.bottom() < 0)
        return;
    const auto [first, last] = range(area);
    out.add(first, last);
}

int RowLayout::hit(QPoint p) const
{
    if (p.y() < 0 || p.x() < 0 || p.x() >= viewport_.width())
        return -1;
    const int index = p.y() / row_;
    return index < count_ ? index : -1;
}

int RowLayout::step(int index, Qt::Key key) const
{
    const int page = std::max(1, viewport_.height() / row_ - 1);
    switch (key) {
    case Qt::Key_Up: --index; break;
    case Qt::Key_Down: ++index; break;
    case Qt::Key_PageUp: index -= page; break;
    case Qt::Key_PageDown: index += page; break;
    case Qt::Key_Home: index = 0; break;
    case Qt::Key_End: index = count_ - 1; break;
    default: break;
    }
    return std::clamp(index, 0, std::max(0, count_ - 1));
}

void TileLayout::setGeometry(int count, QSize viewport)
{
    count_ = count;
    viewport_ = viewport;
    if (scroll_ == Scroll::Down) {
        perLine_ = std::max(1, (viewport.width() - gap_) / (tile_.width() + gap_));
        cell_ = std::max(tile_.width() + gap_, (viewport.width() - gap_) / perLine_);
    } else {
        perLine_ = std::max(1, (viewport.height() - gap_) / (tile_.height() + gap_));
        cell_ = tile_.width() + gap_;
    }
}

QSize TileLayout::contentSize() const
{
    const int length = lines() * linePitch() + gap_;
    return scroll_ == Scroll::Down ? QSize(viewport_.width(), length) : QSize(length, viewport_.height());
}

QRect TileLayout::itemRect(int index) const
{
    const int line = index / perLine_, at = index % perLine_;
    if (scroll_ == Scroll::Down)
        return {QPoint(gap_ + at * cell_ + (cell_ - gap_ - tile_.width()) / 2, gap_ + line * linePitch()), tile_};
    return {QPoint(gap_ + line * linePitch(), gap_ + at * (tile_.height() + gap_)), tile_};
}

std::pair<int, int> TileLayout::range(const QRect &area) const
{
    const bool down = scroll_ == Scroll::Down;
    const int from = down ? area.top() : area.left(), to = down ? area.bottom() : area.right();
    const int first = std::clamp((from - gap_) / linePitch(), 0, lines());
    const int last = std::clamp((to - gap_) / linePitch() + 1, first, lines());
    return {std::min(first * perLine_, count_), std::min(last * perLine_, count_)};
}

void TileLayout::collect(const QRect &area, IndexRanges &out) const
{
    const auto [begin, end] = range(area);
    if (begin == end)
        return;
    // Which places on a line are touched is the same for every line.
    int from = perLine_, to = 0;
    for (int at = 0; at < std::min(perLine_, count_); ++at) {
        const QRect r = itemRect(at);
        const bool touched = scroll_ == Scroll::Down ? r.left() <= area.right() && r.right() >= area.left()
                                                     : r.top() <= area.bottom() && r.bottom() >= area.top();
        if (touched) {
            from = std::min(from, at);
            to = at + 1;
        }
    }
    for (int line = begin / perLine_; line * perLine_ < end; ++line) {
        const int start = line * perLine_;
        if (start + from < count_ && from < to && itemRect(start + from).intersects(area))
            out.add(start + from, std::min(start + to, count_));
    }
}

int TileLayout::hit(QPoint p) const
{
    const auto [first, last] = range({p, QSize(1, 1)});
    for (int i = first; i < last; ++i) {
        if (itemRect(i).contains(p))
            return i;
    }
    return -1;
}

int TileLayout::pageLines() const
{
    const int length = scroll_ == Scroll::Down ? viewport_.height() : viewport_.width();
    return std::max(1, length / linePitch());
}

int TileLayout::step(int index, Qt::Key key) const
{
    const bool down = scroll_ == Scroll::Down;
    const int last = count_ - 1;
    const auto moveLine = [&](int by) {
        const int target = index + by * perLine_;
        if (target < 0)
            return by < -1 ? index % perLine_ : index;
        // From the line before an incomplete last one, go to the last item.
        if (target > last)
            return index / perLine_ < last / perLine_ ? last : index;
        return target;
    };
    switch (key) {
    case Qt::Key_Left: index = down ? index - 1 : moveLine(-1); break;
    case Qt::Key_Right: index = down ? index + 1 : moveLine(1); break;
    case Qt::Key_Up: index = down ? moveLine(-1) : index - 1; break;
    case Qt::Key_Down: index = down ? moveLine(1) : index + 1; break;
    case Qt::Key_PageUp: index = moveLine(-pageLines()); break;
    case Qt::Key_PageDown: index = moveLine(pageLines()); break;
    case Qt::Key_Home: index = 0; break;
    case Qt::Key_End: index = last; break;
    default: break;
    }
    return std::clamp(index, 0, std::max(0, last));
}

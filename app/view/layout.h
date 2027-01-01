#pragma once

#include "view/ranges.h"

#include <QRect>
#include <QSize>

#include <utility>

struct Cell {
    QRect rect; // viewport coordinates
    int index;
};

// Where items are. Integer maths only and O(1) per call, whatever the count.
class Layout {
public:
    virtual ~Layout() = default;
    virtual void setGeometry(int count, QSize viewport) = 0;
    virtual QSize contentSize() const = 0;
    virtual QRect itemRect(int index) const = 0;                // content coordinates
    virtual std::pair<int, int> range(const QRect &area) const = 0; // [first, last) that may touch it
    virtual void collect(const QRect &area, IndexRanges &out) const = 0; // exactly those that touch it
    virtual int hit(QPoint content) const = 0;                  // -1 = none
    virtual int step(int index, Qt::Key) const = 0;             // arrows, page, home, end
    virtual QSize scrollStep() const = 0;
    int count() const { return count_; }

protected:
    int count_ = 0;
    QSize viewport_;
};

class RowLayout : public Layout {
public:
    explicit RowLayout(int rowHeight) : row_(rowHeight) {}
    void setGeometry(int count, QSize viewport) override;
    QSize contentSize() const override;
    QRect itemRect(int index) const override;
    std::pair<int, int> range(const QRect &) const override;
    void collect(const QRect &, IndexRanges &) const override;
    int hit(QPoint) const override;
    int step(int index, Qt::Key) const override;
    QSize scrollStep() const override { return {0, row_}; }

private:
    int row_;
};

// Equal tiles. Down: rows that fill the width and scroll vertically. Across: columns that
// fill the height and scroll horizontally.
class TileLayout : public Layout {
public:
    enum class Scroll : uint8_t { Down, Across };
    TileLayout(QSize tile, int gap, Scroll scroll) : tile_(tile), gap_(gap), scroll_(scroll) {}
    void setGeometry(int count, QSize viewport) override;
    QSize contentSize() const override;
    QRect itemRect(int index) const override;
    std::pair<int, int> range(const QRect &) const override;
    void collect(const QRect &, IndexRanges &) const override;
    int hit(QPoint) const override;
    int step(int index, Qt::Key) const override;
    QSize scrollStep() const override { return {tile_.width() + gap_, tile_.height() / 2 + gap_}; }

private:
    // A line is a row (Down) or a column (Across); perLine_ items sit on each.
    int lines() const { return (count_ + perLine_ - 1) / perLine_; }
    int linePitch() const { return (scroll_ == Scroll::Down ? tile_.height() : tile_.width()) + gap_; }
    int pageLines() const;

    QSize tile_;
    int gap_;
    Scroll scroll_;
    int perLine_ = 1;
    int cell_ = 1; // width of a column with Down: the tiles spread over the spare width
};

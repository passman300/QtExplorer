#pragma once

#include "view/layout.h"
#include "view/ranges.h"

#include "theme/theme.h"

#include <QAbstractScrollArea>
#include <QAccessible>
#include <QBasicTimer>
#include <QElapsedTimer>

#include <memory>

// A scrolling view of `count` painted items that are not objects. Painting, scrolling and
// setCount cost the same for ten items and for a million.
class VirtualView : public QAbstractScrollArea {
    Q_OBJECT
public:
    enum class Selecting : uint8_t { Many, One };

    explicit VirtualView(QWidget *parent = nullptr);
    ~VirtualView() override;

    void setLayoutStrategy(std::unique_ptr<Layout>); // keeps the first visible item in place
    const Layout &layoutStrategy() const { return *layout_; }
    void setSelecting(Selecting s) { selecting_ = s; }

    void setCount(int count); // clears current and selection; O(1)
    int count() const { return layout_->count(); }

    int current() const { return current_; }
    // Shift extends the selection from the anchor, Ctrl moves without selecting.
    void setCurrent(int index, Qt::KeyboardModifiers = {});
    bool isSelected(int index) const { return selection_.contains(index); }
    const IndexRanges &selection() const { return selection_; }
    void setSelection(IndexRanges, int current);
    void selectAll();
    void clearSelection();

    void scrollTo(int index);
    QRect viewRect(int index) const; // viewport coordinates
    int indexAt(QPoint viewportPos) const;
    std::pair<int, int> visibleRange() const;
    void updateItem(int index); // repaints only that rect

    virtual QString accessibleText(int index) const = 0;
    virtual QAccessible::Role accessibleItemRole() const;

Q_SIGNALS:
    void activated(int index, Qt::KeyboardModifiers);
    void middleClicked(int index);
    void selectionChanged(); // selection or current
    void contextMenuRequested(QPoint global, int index); // -1 = background
    void visibleRangeChanged(int first, int last);

protected:
    struct ItemState {
        bool selected, current, hover, dropTarget;
    };
    // The background for the state is painted already.
    virtual void paintItem(QPainter &, const Cell &, const ItemState &) = 0;
    virtual void paintBackground(QPainter &, const Cell &, const ItemState &);
    // The next item at or after `from`, wrapping around, whose name starts with `typed`.
    virtual int findPrefix(const QString &typed, int from) const = 0;
    virtual bool startsDrag(int index, QPoint viewportPos) const; // otherwise it starts a marquee
    virtual void beginDrag(int index);
    virtual Tok background() const;

    void setDropTarget(int index);
    int dropTarget() const { return dropTarget_; }
    void autoScroll(QPoint viewportPos); // near an edge; call again on a timer
    bool isTypingAhead() const;

    void paintEvent(QPaintEvent *) override;
    void scrollContentsBy(int dx, int dy) override;
    void resizeEvent(QResizeEvent *) override;
    bool viewportEvent(QEvent *) override;
    bool event(QEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    void contextMenuEvent(QContextMenuEvent *) override;
    void focusInEvent(QFocusEvent *) override;
    void focusOutEvent(QFocusEvent *) override;
    void timerEvent(QTimerEvent *) override;

private:
    enum class Press : uint8_t { None, Item, Marquee };

    QPoint offset() const;
    void relayout(int keepFirst);
    void updateBars();
    void setHover(int index);
    void moveMarquee(QPoint viewportPos);
    QRect marqueeRect() const; // content coordinates
    void endMarquee();
    void selectionMoved(const IndexRanges &before, int oldCurrent);
    void typeAhead(const QString &text);

    std::unique_ptr<Layout> layout_;
    Selecting selecting_ = Selecting::Many;
    IndexRanges selection_, beforeMarquee_;
    int current_ = -1, anchor_ = -1, hover_ = -1, dropTarget_ = -1;
    Press press_ = Press::None;
    bool collapseOnRelease_ = false, showFocus_ = false, updatingBars_ = false;
    QPoint pressAt_, marqueeFrom_, lastMouse_; // pressAt_ and lastMouse_: viewport, marqueeFrom_: content
    QBasicTimer scrollTimer_;
    QString typed_;
    QElapsedTimer sinceTyped_;
    std::pair<int, int> lastRange_{-1, -1};
};

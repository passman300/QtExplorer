#include "view/virtualview.h"

#include "view/accessible.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QScrollBar>

namespace {
constexpr int kTypeAheadMs = 1000, kAutoScrollMs = 30, kAutoScrollEdge = 24;
}

VirtualView::VirtualView(QWidget *parent) : QAbstractScrollArea(parent), layout_(std::make_unique<RowLayout>(26))
{
    installVirtualViewAccessibility();
    setFrameShape(QFrame::NoFrame);
    setFocusPolicy(Qt::StrongFocus);
    viewport()->setMouseTracking(true);
    // Every pixel is painted here, so Qt need not clear the area first.
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent);
    viewport()->setAutoFillBackground(false);
    connect(&Theme::instance(), &Theme::changed, this, [this] { viewport()->update(); });
}

VirtualView::~VirtualView() = default;

QPoint VirtualView::offset() const { return {horizontalScrollBar()->value(), verticalScrollBar()->value()}; }

void VirtualView::setLayoutStrategy(std::unique_ptr<Layout> layout)
{
    const int first = visibleRange().first;
    layout->setGeometry(layout_->count(), viewport()->size());
    layout_ = std::move(layout);
    relayout(first);
}

void VirtualView::setCount(int count)
{
    const bool had = current_ >= 0 || !selection_.isEmpty();
    endMarquee();
    press_ = Press::None;
    selection_.clear();
    current_ = anchor_ = hover_ = dropTarget_ = -1;
    layout_->setGeometry(count, viewport()->size());
    updateBars();
    viewport()->update();
    virtualViewReset(this);
    if (had)
        Q_EMIT selectionChanged();
}

void VirtualView::relayout(int keepFirst)
{
    layout_->setGeometry(layout_->count(), viewport()->size());
    updateBars();
    if (keepFirst >= 0 && keepFirst < count()) {
        const QRect r = layout_->itemRect(keepFirst);
        if (!r.intersects({offset(), viewport()->size()})) {
            horizontalScrollBar()->setValue(r.left());
            verticalScrollBar()->setValue(r.top());
        }
    }
    viewport()->update();
}

void VirtualView::updateBars()
{
    // Showing a bar resizes the viewport, which comes back here through resizeEvent.
    updatingBars_ = true;
    for (int pass = 0; pass < 2; ++pass) {
        const QSize size = viewport()->size(), content = layout_->contentSize(), step = layout_->scrollStep();
        horizontalScrollBar()->setRange(0, qMax(0, content.width() - size.width()));
        horizontalScrollBar()->setPageStep(size.width());
        horizontalScrollBar()->setSingleStep(step.width());
        verticalScrollBar()->setRange(0, qMax(0, content.height() - size.height()));
        verticalScrollBar()->setPageStep(size.height());
        verticalScrollBar()->setSingleStep(step.height());
        if (viewport()->size() == size)
            break;
        layout_->setGeometry(layout_->count(), viewport()->size());
    }
    updatingBars_ = false;
}

std::pair<int, int> VirtualView::visibleRange() const { return layout_->range({offset(), viewport()->size()}); }
QRect VirtualView::viewRect(int index) const { return layout_->itemRect(index).translated(-offset()); }
int VirtualView::indexAt(QPoint pos) const { return layout_->hit(pos + offset()); }

void VirtualView::updateItem(int index)
{
    if (index >= 0 && index < count())
        viewport()->update(viewRect(index));
}

void VirtualView::setCurrent(int index, Qt::KeyboardModifiers modifiers)
{
    if (count() == 0)
        return;
    index = qBound(0, index, count() - 1);
    const IndexRanges before = selection_;
    const int oldCurrent = current_;
    current_ = index;
    if (selecting_ == Selecting::One) {
        selection_.clear();
        selection_.add(index, index + 1);
        anchor_ = index;
    } else if (modifiers & Qt::ShiftModifier) {
        if (anchor_ < 0)
            anchor_ = qMax(0, oldCurrent);
        if (!(modifiers & Qt::ControlModifier))
            selection_.clear();
        selection_.add(qMin(anchor_, index), qMax(anchor_, index) + 1);
    } else if (!(modifiers & Qt::ControlModifier)) {
        selection_.clear();
        selection_.add(index, index + 1);
        anchor_ = index;
    }
    scrollTo(index);
    selectionMoved(before, oldCurrent);
}

void VirtualView::setSelection(IndexRanges selection, int current)
{
    const IndexRanges before = std::exchange(selection_, std::move(selection));
    const int oldCurrent = std::exchange(current_, current < count() ? current : -1);
    anchor_ = current_;
    selectionMoved(before, oldCurrent);
}

void VirtualView::selectAll()
{
    if (selecting_ == Selecting::One || count() == 0)
        return;
    IndexRanges all;
    all.add(0, count());
    const int anchor = anchor_;
    setSelection(std::move(all), qMax(0, current_));
    anchor_ = anchor;
}

void VirtualView::clearSelection() { setSelection({}, current_); }

void VirtualView::selectionMoved(const IndexRanges &before, int oldCurrent)
{
    if (before == selection_ && oldCurrent == current_)
        return;
    const auto [first, last] = visibleRange();
    if (last - first <= 4) {
        viewport()->update();
    } else {
        for (int i = first; i < last; ++i) {
            if (i == current_ || i == oldCurrent || before.contains(i) != selection_.contains(i))
                updateItem(i);
        }
    }
    if (oldCurrent != current_ && current_ >= 0)
        virtualViewFocusMoved(this, current_);
    Q_EMIT selectionChanged();
}

void VirtualView::scrollTo(int index)
{
    if (index < 0 || index >= count())
        return;
    const QRect r = viewRect(index);
    const QSize size = viewport()->size();
    const auto move = [](QScrollBar *bar, int from, int to, int length) {
        if (from < 0 || to - from > length)
            bar->setValue(bar->value() + from);
        else if (to > length)
            bar->setValue(bar->value() + to - length);
    };
    move(verticalScrollBar(), r.top(), r.bottom() + 1, size.height());
    move(horizontalScrollBar(), r.left(), r.right() + 1, size.width());
}

Tok VirtualView::background() const { return Tok::Surface; }
QAccessible::Role VirtualView::accessibleItemRole() const { return QAccessible::ListItem; }
bool VirtualView::startsDrag(int, QPoint) const { return true; }
void VirtualView::beginDrag(int) {}

void VirtualView::paintBackground(QPainter &p, const Cell &cell, const ItemState &s)
{
    const QRect &r = cell.rect;
    const bool active = hasFocus() || viewport()->hasFocus();
    if (s.selected) {
        p.fillRect(r, tok(active ? Tok::Sel : Tok::SelInactive));
        p.fillRect(r.x(), r.y(), 3, r.height(), tok(active ? Tok::Accent : Tok::Control));
        if (s.hover) {
            p.setPen(tok(Tok::Control));
            p.setBrush(Qt::NoBrush);
            p.drawRect(r.adjusted(0, 0, -1, -1));
        }
    } else if (s.hover) {
        p.fillRect(r, tok(Tok::Hover));
    }
}

void VirtualView::paintEvent(QPaintEvent *event)
{
    QPainter p(viewport());
    const QRect dirty = event->rect();
    p.fillRect(dirty, tok(background()));
    const QPoint at = offset();
    const auto [first, last] = layout_->range(dirty.translated(at));
    const QRegion &region = event->region();
    const bool focus = showFocus_ && hasFocus();
    for (int i = first; i < last; ++i) {
        const Cell cell{layout_->itemRect(i).translated(-at), i};
        if (!region.intersects(cell.rect))
            continue;
        const ItemState state{selection_.contains(i), i == current_, i == hover_ && press_ != Press::Marquee, i == dropTarget_};
        paintBackground(p, cell, state);
        paintItem(p, cell, state);
        if ((state.current && focus) || state.dropTarget) {
            p.setPen(QPen(tok(state.dropTarget ? Tok::Accent : Tok::Focus), 2, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
            p.setBrush(Qt::NoBrush);
            p.drawRect(cell.rect.adjusted(1, 1, -1, -1));
        }
    }
    if (press_ == Press::Marquee) {
        const QRect m = marqueeRect().translated(-at);
        QColor fill = tok(Tok::Accent);
        fill.setAlphaF(0.12f);
        p.fillRect(m, fill);
        p.setPen(tok(Tok::Accent));
        p.setBrush(Qt::NoBrush);
        p.drawRect(m.adjusted(0, 0, -1, -1));
    }
    if (const auto range = visibleRange(); range != lastRange_) {
        lastRange_ = range;
        Q_EMIT visibleRangeChanged(range.first, range.second);
    }
}

void VirtualView::scrollContentsBy(int dx, int dy)
{
    if (press_ == Press::Marquee)
        viewport()->update();
    else
        viewport()->scroll(dx, dy); // also moves child widgets, such as the rename editor
}

void VirtualView::resizeEvent(QResizeEvent *)
{
    if (!updatingBars_)
        relayout(visibleRange().first);
}

void VirtualView::setHover(int index)
{
    if (index == hover_)
        return;
    updateItem(std::exchange(hover_, index));
    updateItem(hover_);
}

bool VirtualView::viewportEvent(QEvent *e)
{
    if (e->type() == QEvent::Leave)
        setHover(-1);
    return QAbstractScrollArea::viewportEvent(e);
}

bool VirtualView::event(QEvent *e)
{
    // Keys that belong to the list although a window shortcut uses them too.
    if (e->type() == QEvent::ShortcutOverride) {
        const auto *key = static_cast<QKeyEvent *>(e);
        if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter
            || (key->key() == Qt::Key_Space && !key->modifiers() && isTypingAhead())) {
            e->accept();
            return true;
        }
    }
    return QAbstractScrollArea::event(e);
}

void VirtualView::mousePressEvent(QMouseEvent *e)
{
    const QPoint pos = e->position().toPoint();
    const int index = indexAt(pos);
    showFocus_ = false;
    pressAt_ = lastMouse_ = pos;
    collapseOnRelease_ = false;
    if (e->button() == Qt::MiddleButton) {
        if (index >= 0)
            Q_EMIT middleClicked(index);
        return;
    }
    if (e->button() != Qt::LeftButton && e->button() != Qt::RightButton) {
        e->ignore(); // back and forward buttons belong to the window
        return;
    }
    const auto modifiers = e->modifiers();
    if (e->button() == Qt::RightButton) {
        if (index >= 0 && !isSelected(index))
            setCurrent(index);
        else if (index < 0)
            clearSelection();
        return;
    }
    if (index >= 0 && (isSelected(index) || startsDrag(index, pos))) {
        press_ = Press::Item;
        if (selecting_ == Selecting::Many && modifiers & Qt::ControlModifier && !(modifiers & Qt::ShiftModifier)) {
            IndexRanges changed = selection_;
            changed.toggle(index);
            setSelection(std::move(changed), index);
        } else if (isSelected(index) && !(modifiers & Qt::ShiftModifier)) {
            collapseOnRelease_ = true; // it may be the start of dragging the whole selection
            updateItem(std::exchange(current_, index));
        } else {
            setCurrent(index, modifiers);
        }
        return;
    }
    if (selecting_ == Selecting::One)
        return;
    // A click beside the name still selects the row; moving from there draws a marquee.
    if (index >= 0)
        setCurrent(index, modifiers);
    else if (!(modifiers & (Qt::ControlModifier | Qt::ShiftModifier)))
        clearSelection();
    press_ = Press::Marquee;
    marqueeFrom_ = pos + offset();
    beforeMarquee_ = modifiers & Qt::ControlModifier ? selection_ : IndexRanges();
}

QRect VirtualView::marqueeRect() const
{
    return QRect(marqueeFrom_, lastMouse_ + offset()).normalized();
}

void VirtualView::moveMarquee(QPoint pos)
{
    lastMouse_ = pos;
    if ((marqueeFrom_ - offset() - pos).manhattanLength() < QApplication::startDragDistance() && !scrollTimer_.isActive())
        return;
    IndexRanges touched = beforeMarquee_, inside;
    layout_->collect(marqueeRect(), inside);
    for (const auto &[begin, end] : inside.ranges())
        touched.add(begin, end);
    const int index = indexAt(pos);
    setSelection(std::move(touched), index >= 0 ? index : current_);
    viewport()->update();
    if (!scrollTimer_.isActive())
        scrollTimer_.start(kAutoScrollMs, this);
}

void VirtualView::endMarquee()
{
    if (press_ != Press::Marquee)
        return;
    press_ = Press::None;
    scrollTimer_.stop();
    beforeMarquee_.clear();
    viewport()->update();
}

void VirtualView::autoScroll(QPoint pos)
{
    const auto push = [](QScrollBar *bar, int at, int length) {
        if (at < kAutoScrollEdge)
            bar->setValue(bar->value() - (kAutoScrollEdge - at));
        else if (at > length - kAutoScrollEdge)
            bar->setValue(bar->value() + at - (length - kAutoScrollEdge));
    };
    push(verticalScrollBar(), pos.y(), viewport()->height());
    push(horizontalScrollBar(), pos.x(), viewport()->width());
}

void VirtualView::timerEvent(QTimerEvent *e)
{
    if (e->timerId() != scrollTimer_.timerId())
        return QAbstractScrollArea::timerEvent(e);
    if (press_ != Press::Marquee)
        return scrollTimer_.stop();
    const QPoint before = offset();
    if (!viewport()->rect().contains(lastMouse_))
        autoScroll(lastMouse_);
    if (offset() != before)
        moveMarquee(lastMouse_);
}

void VirtualView::mouseMoveEvent(QMouseEvent *e)
{
    const QPoint pos = e->position().toPoint();
    if (press_ == Press::Marquee)
        return moveMarquee(pos);
    if (press_ == Press::Item && e->buttons() & Qt::LeftButton) {
        if ((pos - pressAt_).manhattanLength() >= QApplication::startDragDistance()) {
            press_ = Press::None;
            collapseOnRelease_ = false;
            beginDrag(indexAt(pressAt_));
        }
        return;
    }
    setHover(indexAt(pos));
}

void VirtualView::mouseReleaseEvent(QMouseEvent *e)
{
    endMarquee();
    press_ = Press::None;
    if (std::exchange(collapseOnRelease_, false) && e->button() == Qt::LeftButton)
        setCurrent(indexAt(pressAt_));
    if (e->button() != Qt::LeftButton && e->button() != Qt::RightButton && e->button() != Qt::MiddleButton)
        e->ignore();
}

void VirtualView::mouseDoubleClickEvent(QMouseEvent *e)
{
    const int index = indexAt(e->position().toPoint());
    endMarquee();
    press_ = Press::None;
    collapseOnRelease_ = false;
    if (e->button() == Qt::LeftButton && index >= 0)
        Q_EMIT activated(index, e->modifiers() & ~Qt::ShiftModifier);
    else if (e->button() != Qt::LeftButton)
        mousePressEvent(e);
}

void VirtualView::wheelEvent(QWheelEvent *e)
{
    if (e->modifiers() & Qt::ControlModifier)
        return e->ignore(); // the window steps through view sizes
    // A view that only scrolls sideways follows an ordinary wheel too.
    const bool sideways = verticalScrollBar()->maximum() == 0 && horizontalScrollBar()->maximum() > 0
        && qAbs(e->angleDelta().y()) > qAbs(e->angleDelta().x());
    QApplication::sendEvent(sideways ? horizontalScrollBar() : qAbs(e->angleDelta().x()) > qAbs(e->angleDelta().y()) ? horizontalScrollBar() : verticalScrollBar(), e);
    setHover(indexAt(viewport()->mapFromGlobal(e->globalPosition().toPoint())));
}

void VirtualView::keyPressEvent(QKeyEvent *e)
{
    const auto key = Qt::Key(e->key());
    const auto modifiers = e->modifiers() & ~Qt::KeypadModifier;
    switch (key) {
    case Qt::Key_Up: case Qt::Key_Down: case Qt::Key_Left: case Qt::Key_Right:
    case Qt::Key_Home: case Qt::Key_End: case Qt::Key_PageUp: case Qt::Key_PageDown: {
        if (modifiers & Qt::AltModifier)
            return e->ignore();
        showFocus_ = true;
        if (count() == 0)
            return;
        const int from = current_;
        const int to = from < 0 ? (key == Qt::Key_End ? count() - 1 : 0) : layout_->step(from, key);
        setCurrent(to, modifiers);
        updateItem(to); // the focus outline may be new even if nothing moved
        return;
    }
    case Qt::Key_Return: case Qt::Key_Enter:
        if (current_ >= 0 && !(modifiers & Qt::AltModifier))
            Q_EMIT activated(current_, modifiers);
        else
            e->ignore();
        return;
    case Qt::Key_Space:
        if (modifiers == Qt::ControlModifier && current_ >= 0 && selecting_ == Selecting::Many) {
            IndexRanges changed = selection_;
            changed.toggle(current_);
            setSelection(std::move(changed), current_);
            return;
        }
        if (!isTypingAhead())
            return e->ignore();
        break;
    case Qt::Key_Escape:
        if (press_ == Press::Marquee) {
            const IndexRanges before = beforeMarquee_;
            endMarquee();
            setSelection(before, current_);
        } else if (!selection_.isEmpty() && selecting_ == Selecting::Many) {
            clearSelection();
        } else {
            e->ignore();
        }
        return;
    default: break;
    }
    const QString text = e->text();
    if (!text.isEmpty() && text.at(0).isPrint() && !(modifiers & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)))
        return typeAhead(text);
    e->ignore();
}

bool VirtualView::isTypingAhead() const
{
    return !typed_.isEmpty() && sinceTyped_.isValid() && sinceTyped_.elapsed() < kTypeAheadMs;
}

void VirtualView::typeAhead(const QString &text)
{
    if (!isTypingAhead())
        typed_.clear();
    typed_ += text;
    sinceTyped_.start();
    if (count() == 0)
        return;
    showFocus_ = true;
    // "aaa" steps through the names that start with "a", like in Explorer.
    const bool repeated = typed_.count(typed_.at(0)) == typed_.size();
    const int from = qMax(0, current_);
    int found = typed_.size() > 1 ? findPrefix(typed_, from) : -1;
    if (found < 0 && repeated)
        found = findPrefix(typed_.left(1), (from + (current_ >= 0 ? 1 : 0)) % count());
    if (found >= 0)
        setCurrent(found);
}

void VirtualView::contextMenuEvent(QContextMenuEvent *e)
{
    endMarquee();
    press_ = Press::None;
    if (e->reason() == QContextMenuEvent::Mouse) {
        Q_EMIT contextMenuRequested(e->globalPos(), indexAt(viewport()->mapFromGlobal(e->globalPos())));
        return;
    }
    const int index = selection_.isEmpty() ? -1 : current_;
    if (index >= 0)
        scrollTo(index);
    const QPoint at = index >= 0 ? viewRect(index).topLeft() + QPoint(24, layout_->itemRect(index).height()) : QPoint(24, 24);
    Q_EMIT contextMenuRequested(viewport()->mapToGlobal(at), index);
}

void VirtualView::focusInEvent(QFocusEvent *e)
{
    showFocus_ = e->reason() == Qt::TabFocusReason || e->reason() == Qt::BacktabFocusReason || e->reason() == Qt::ShortcutFocusReason;
    if (current_ < 0 && count() > 0 && showFocus_)
        setCurrent(0, Qt::ControlModifier);
    viewport()->update();
}

void VirtualView::focusOutEvent(QFocusEvent *) { viewport()->update(); }

void VirtualView::setDropTarget(int index)
{
    if (index == dropTarget_)
        return;
    updateItem(std::exchange(dropTarget_, index));
    updateItem(dropTarget_);
}

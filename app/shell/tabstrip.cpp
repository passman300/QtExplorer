#include "shell/tabstrip.h"

#include "shell/controls.h"

#include <QApplication>
#include <QKeyEvent>
#include <QPainter>

using namespace Qt::StringLiterals;

namespace {
constexpr int kMin = 72, kMax = 220, kHeight = 34, kPlus = 34, kClose = 20;
}

class TabStrip::Tab : public QAbstractButton {
public:
    explicit Tab(TabStrip *strip) : QAbstractButton(strip->rail_), strip_(strip)
    {
        setCheckable(true);
        setAttribute(Qt::WA_Hover);
        setMouseTracking(true);
        setFocusPolicy(Qt::TabFocus);
    }
    bool showsClose() const { return (isChecked() || underMouse()) && width() >= 60; }
    QRect closeRect() const { return {width() - kClose - 6, (height() - kClose) / 2, kClose, kClose}; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        const bool on = isChecked();
        p.fillRect(rect(), tok(on ? Tok::Surface : underMouse() ? Tok::Hover : Tok::Chrome));
        if (on)
            p.fillRect(0, 0, width(), 2, tok(Tok::Accent));
        p.fillRect(width() - 1, on ? 0 : 8, 1, on ? height() : height() - 16, tok(Tok::Line));
        if (!on)
            p.fillRect(0, height() - 1, width(), 1, tok(Tok::Line));
        p.setFont(Theme::instance().font(on ? TextStyle::Strong : TextStyle::Body));
        p.setPen(tok(on ? Tok::Text : Tok::Text2));
        const QRect at = rect().adjusted(12, 1, showsClose() ? -kClose - 8 : -10, 0);
        p.drawText(at, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine, p.fontMetrics().elidedText(text(), Qt::ElideRight, at.width()));
        if (showsClose()) {
            const QRect c = closeRect();
            if (closeHover_)
                p.fillRect(c, tok(on ? Tok::Hover : Tok::Sel));
            paintGlyph(p, c, Glyph::Close, tok(closeHover_ ? Tok::Text : Tok::Text2), 16);
        }
        if (hasFocus()) {
            p.setPen(QPen(tok(Tok::Focus), 2, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
            p.drawRect(rect().adjusted(1, 1, -1, -1));
        }
    }
    void mousePressEvent(QMouseEvent *e) override
    {
        onClose_ = e->button() == Qt::LeftButton && showsClose() && closeRect().contains(e->position().toPoint());
        pressX_ = e->position().toPoint().x();
        dragging_ = false;
        if (e->button() == Qt::LeftButton && !onClose_)
            Q_EMIT strip_->activated(int(strip_->tabs_.indexOf(this)));
    }
    void mouseMoveEvent(QMouseEvent *e) override
    {
        const QPoint pos = e->position().toPoint();
        if (const bool over = showsClose() && closeRect().contains(pos); over != std::exchange(closeHover_, over))
            update();
        if (!(e->buttons() & Qt::LeftButton) || onClose_)
            return;
        if (!dragging_ && qAbs(pos.x() - pressX_) < QApplication::startDragDistance())
            return;
        dragging_ = true;
        raise();
        strip_->dragged(this, mapToParent(pos).x() - pressX_);
    }
    void mouseReleaseEvent(QMouseEvent *e) override
    {
        const bool inside = rect().contains(e->position().toPoint());
        if (std::exchange(dragging_, false))
            strip_->place();
        else if (inside && (e->button() == Qt::MiddleButton || (onClose_ && closeRect().contains(e->position().toPoint()))))
            Q_EMIT strip_->closeRequested(int(strip_->tabs_.indexOf(this)));
        else if (e->button() == Qt::BackButton || e->button() == Qt::ForwardButton)
            e->ignore();
    }
    void mouseDoubleClickEvent(QMouseEvent *e) override { mousePressEvent(e); }
    void leaveEvent(QEvent *) override { closeHover_ = false; }
    void keyPressEvent(QKeyEvent *e) override
    {
        const int at = int(strip_->tabs_.indexOf(this));
        const int to = e->key() == Qt::Key_Left ? at - 1 : e->key() == Qt::Key_Right ? at + 1 : -1;
        if (to >= 0 && to < strip_->count()) {
            Q_EMIT strip_->activated(to);
            strip_->tabs_[to]->setFocus(Qt::TabFocusReason);
        } else if (e->key() == Qt::Key_Space || e->key() == Qt::Key_Return) {
            Q_EMIT strip_->activated(at);
        } else {
            e->ignore();
        }
    }

private:
    TabStrip *strip_;
    int pressX_ = 0;
    bool closeHover_ = false, onClose_ = false, dragging_ = false;
};

TabStrip::TabStrip(QWidget *parent) : QWidget(parent), rail_(new QWidget(this)), plus_(new FlatButton(Glyph::Plus, u"New tab"_s, this))
{
    setAccessibleName(u"Tabs"_s);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    plus_->setFill(Tok::Chrome);
    plus_->setToolTip(tipFor(u"New tab"_s, QKeySequence(Qt::CTRL | Qt::Key_T)));
    connect(plus_, &FlatButton::clicked, this, &TabStrip::newTabRequested);
    connect(&Theme::instance(), &Theme::changed, this, [this] { place(); update(); });
}

QSize TabStrip::sizeHint() const { return {300, Theme::instance().rowHeight(kHeight)}; }

void TabStrip::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), tok(Tok::Chrome));
    p.fillRect(0, height() - 1, width(), 1, tok(Tok::Line));
}

void TabStrip::resizeEvent(QResizeEvent *) { place(); }

void TabStrip::place()
{
    const int n = count(), room = qMax(0, width() - kPlus);
    if (n == 0)
        return;
    const int each = qBound(kMin, room / n, kMax);
    scroll_ = qBound(0, scroll_, qMax(0, n * each - room));
    rail_->setGeometry(0, 0, qMin(room, n * each), height());
    for (int i = 0; i < n; ++i) {
        tabs_[i]->setGeometry(i * each - scroll_, 0, each, height());
        tabs_[i]->show();
    }
    plus_->setGeometry(qMin(room, n * each - scroll_) + 3, (height() - plus_->sizeHint().height()) / 2, plus_->sizeHint().width(), plus_->sizeHint().height());
}

void TabStrip::insert(int at, const QString &title, const QString &tip)
{
    auto *tab = new Tab(this);
    tabs_.insert(at, tab);
    if (current_ >= at)
        ++current_;
    setTitle(at, title, tip);
    place();
}

void TabStrip::remove(int index)
{
    Tab *tab = tabs_.takeAt(index);
    tab->hide();
    tab->deleteLater(); // it may be the sender
    if (current_ > index || current_ == count())
        --current_;
    place();
}

void TabStrip::setCurrent(int index)
{
    current_ = index;
    for (int i = 0; i < count(); ++i)
        tabs_[i]->setChecked(i == index);
    const int each = tabs_[index]->width(), room = width() - kPlus;
    if (index * each < scroll_)
        scroll_ = index * each;
    else if ((index + 1) * each > scroll_ + room)
        scroll_ = (index + 1) * each - room;
    place();
}

void TabStrip::setTitle(int index, const QString &title, const QString &tip)
{
    Tab *tab = tabs_[index];
    tab->setText(title);
    tab->setAccessibleName(title);
    tab->setToolTip(tip);
    tab->update();
}

QWidget *TabStrip::currentTab() const { return current_ >= 0 ? tabs_[current_] : nullptr; }
QString TabStrip::title(int index) const { return tabs_[index]->text(); }

void TabStrip::dragged(Tab *tab, int x)
{
    const int each = tab->width(), from = int(tabs_.indexOf(tab));
    x = qBound(-scroll_, x, count() * each - scroll_ - each);
    const int to = qBound(0, (x + scroll_ + each / 2) / each, count() - 1);
    if (to != from) {
        tabs_.move(from, to);
        if (current_ == from)
            current_ = to;
        else if (from < current_ && to >= current_)
            --current_;
        else if (from > current_ && to <= current_)
            ++current_;
        Q_EMIT moved(from, to);
        place();
    }
    tab->move(x, 0);
}

void TabStrip::wheelEvent(QWheelEvent *e)
{
    const int delta = e->angleDelta().y() ? e->angleDelta().y() : e->angleDelta().x();
    scroll_ -= delta / 2;
    place();
}

void TabStrip::mouseDoubleClickEvent(QMouseEvent *e)
{
    if (e->button() == Qt::LeftButton)
        Q_EMIT newTabRequested();
}

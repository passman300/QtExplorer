#include "theme/controls.h"

#include <QKeyEvent>
#include <QPainter>
#include <QPushButton>

FlatButton::FlatButton(Glyph glyph, const QString &name, QWidget *parent) : QAbstractButton(parent), glyph_(glyph)
{
    setText(name);
    if (glyph != Glyph::None) {
        setAccessibleName(name);
        setToolTip(name);
    }
    setFocusPolicy(Qt::TabFocus);
    setAttribute(Qt::WA_Hover);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    label_ = glyph == Glyph::None;
    connect(&Theme::instance(), &Theme::changed, this, [this] { updateGeometry(); update(); });
}

void FlatButton::setLabelVisible(bool on)
{
    label_ = on || glyph_ == Glyph::None;
    updateGeometry();
    update();
}

void FlatButton::setDropDown(bool on)
{
    dropDown_ = on;
    updateGeometry();
}

void FlatButton::setStrong(bool on)
{
    strong_ = on;
    updateGeometry();
    update();
}

void FlatButton::setSmall(bool on)
{
    small_ = on;
    updateGeometry();
    update();
}

const QFont &FlatButton::textFont() const
{
    return Theme::instance().font(small_ ? TextStyle::Small : strong_ ? TextStyle::Strong : TextStyle::Body);
}

QSize FlatButton::sizeHint() const
{
    const Theme &theme = Theme::instance();
    const int height = theme.rowHeight(small_ ? 24 : 28);
    int width = label_ ? 8 : 6;
    if (glyph_ != Glyph::None)
        width += 16 + (label_ ? 6 : 6);
    if (label_)
        width += QFontMetrics(textFont()).horizontalAdvance(text()) + 9;
    if (dropDown_)
        width += 12;
    return {qMax(width, label_ ? 0 : height), height};
}

void FlatButton::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    const bool hover = isEnabled() && underMouse(), pressed = isDown(), on = isChecked();
    const QColor fill = tok(pressed || on ? Tok::Sel : hover ? (normal_ == Tok::Chrome ? Tok::Surface : Tok::Hover) : normal_);
    if (pressed || on || hover) {
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(fill);
        p.drawRoundedRect(rect(), 2, 2);
        p.setRenderHint(QPainter::Antialiasing, false);
    }
    if (on)
        p.fillRect(0, height() - 2, width(), 2, tok(Tok::Accent));
    const QColor ink = tok(!isEnabled() ? Tok::Disabled : hover || on || pressed ? Tok::Text : label_ ? Tok::Text : Tok::Text2);
    const int right = width() - (dropDown_ ? 16 : 0);
    int x = label_ ? 8 : 0;
    if (glyph_ != Glyph::None) {
        const QRect at = label_ ? QRect(x, 0, 16, height()) : QRect(0, 0, right, height());
        paintGlyph(p, at, glyph_, !isEnabled() ? tok(Tok::Disabled) : hover || on ? tok(Tok::Text) : tok(Tok::Text2), 16);
        x += 22;
    }
    if (label_) {
        p.setFont(textFont());
        p.setPen(ink);
        const QRect at = glyph_ == Glyph::None && !dropDown_ ? rect().adjusted(4, 0, -4, 0) : QRect(x, 0, right - x - 2, height());
        p.drawText(at, Qt::AlignVCenter | (glyph_ == Glyph::None ? Qt::AlignHCenter : Qt::AlignLeft) | Qt::TextSingleLine, p.fontMetrics().elidedText(text(), Qt::ElideMiddle, at.width() + 1));
    }
    if (dropDown_)
        paintGlyph(p, QRect(right - 2, 0, 12, height()), Glyph::ChevronDown, tok(isEnabled() ? Tok::Text2 : Tok::Disabled), 12);
    if (hasFocus() && showFocus_) {
        p.setPen(QPen(tok(Tok::Focus), 2, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        p.setBrush(Qt::NoBrush);
        p.drawRect(rect().adjusted(1, 1, -1, -1));
    }
}

bool FlatButton::event(QEvent *e)
{
    if (e->type() == QEvent::ShortcutOverride && static_cast<QKeyEvent *>(e)->key() == Qt::Key_Space) {
        e->accept(); // Space presses the button, whatever the window uses it for
        return true;
    }
    return QAbstractButton::event(e);
}

void FlatButton::focusInEvent(QFocusEvent *e)
{
    showFocus_ = e->reason() != Qt::MouseFocusReason && e->reason() != Qt::PopupFocusReason;
    QAbstractButton::focusInEvent(e);
}

void FlatButton::keyPressEvent(QKeyEvent *e)
{
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter)
        return click();
    if (e->key() != Qt::Key_Left && e->key() != Qt::Key_Right)
        return e->key() == Qt::Key_Up || e->key() == Qt::Key_Down ? e->ignore() : QAbstractButton::keyPressEvent(e);
    // The nearest button on that side with the same parent.
    const bool right = e->key() == Qt::Key_Right;
    FlatButton *best = nullptr;
    for (auto *b : parentWidget()->findChildren<FlatButton *>(Qt::FindDirectChildrenOnly)) {
        if (!b->isVisible() || !b->isEnabled() || b == this || (b->x() > x()) != right)
            continue;
        if (!best || qAbs(b->x() - x()) < qAbs(best->x() - x()))
            best = b;
    }
    if (best)
        best->setFocus(Qt::TabFocusReason);
}

Rule::Rule(Qt::Orientation o, QWidget *parent) : QWidget(parent)
{
    o == Qt::Horizontal ? setFixedHeight(1) : setFixedWidth(1);
    connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
}

void Rule::paintEvent(QPaintEvent *) { QPainter(this).fillRect(rect(), tok(Tok::Line)); }

QPushButton *framedButton(const QString &text, const char *kind, QWidget *parent)
{
    auto *b = new QPushButton(text, parent);
    b->setProperty("kind", QString::fromLatin1(kind));
    b->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    b->setAutoDefault(true); // Enter presses it, also outside a dialog
    return b;
}

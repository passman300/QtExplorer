#include "shell/controls.h"

#include "shell/commands.h"

#include <QKeyEvent>
#include <QPainter>

using namespace Qt::StringLiterals;

FlatButton::FlatButton(Glyph glyph, const QString &name, QWidget *parent) : QAbstractButton(parent), glyph_(glyph)
{
    setText(name);
    setAccessibleName(name);
    setToolTip(name);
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

QSize FlatButton::sizeHint() const
{
    const Theme &theme = Theme::instance();
    const int height = theme.rowHeight(28);
    int width = label_ ? 8 : 6;
    if (glyph_ != Glyph::None)
        width += 16 + (label_ ? 6 : 6);
    if (label_)
        width += QFontMetrics(theme.font(strong_ ? TextStyle::Strong : TextStyle::Body)).horizontalAdvance(text()) + 9;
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
        p.setFont(Theme::instance().font(strong_ ? TextStyle::Strong : TextStyle::Body));
        p.setPen(ink);
        const QRect at(x, 0, right - x - 2, height());
        p.drawText(at, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine, p.fontMetrics().elidedText(text(), Qt::ElideMiddle, at.width() + 1));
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

QString tipFor(const QString &text, const QKeySequence &key)
{
    return key.isEmpty() ? text : u"%1 (%2)"_s.arg(text, key.toString(QKeySequence::NativeText));
}

FlatButton *commandButton(const CommandRegistry &commands, const QString &id, QWidget *parent)
{
    const Command *command = commands.find(id);
    if (!command)
        return nullptr;
    auto *button = new FlatButton(command->glyph, command->text, parent);
    button->setToolTip(tipFor(command->text, command->key));
    button->setObjectName(id);
    const auto sync = [button, id, &commands] {
        const Command *now = commands.find(id);
        button->setEnabled(CommandRegistry::isEnabled(*now));
        if (now->checked) {
            button->setCheckable(true);
            button->setChecked(now->checked());
        }
    };
    sync();
    QObject::connect(&commands, &CommandRegistry::stateChanged, button, sync);
    QObject::connect(button, &QAbstractButton::clicked, button, [id, &commands, sync] {
        commands.run(id);
        sync(); // a click toggles a checkable button even if the command did not
    });
    return button;
}

Rule::Rule(Qt::Orientation o, QWidget *parent) : QWidget(parent)
{
    o == Qt::Horizontal ? setFixedHeight(1) : setFixedWidth(1);
    connect(&Theme::instance(), &Theme::changed, this, qOverload<>(&QWidget::update));
}

void Rule::paintEvent(QPaintEvent *) { QPainter(this).fillRect(rect(), tok(Tok::Line)); }

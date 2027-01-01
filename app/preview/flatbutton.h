#pragma once

#include "theme/theme.h"

#include <QAbstractButton>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QPainter>

// A flat text button with the design's states. Header only, because the media plugin uses it
// as well.
class FlatButton : public QAbstractButton {
public:
    explicit FlatButton(const QString &text, QWidget *parent = nullptr) : QAbstractButton(parent)
    {
        setText(text);
        setAttribute(Qt::WA_Hover);
        setFocusPolicy(Qt::StrongFocus);
        connect(&Theme::instance(), &Theme::changed, this, [this] {
            updateGeometry();
            update();
        });
    }
    QSize sizeHint() const override
    {
        const QFontMetrics fm(Theme::instance().font(TextStyle::Small));
        return {fm.horizontalAdvance(text()) + 16, qMax(24, fm.height() + 6)};
    }
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        const bool on = isEnabled() && (isDown() || isChecked());
        if (on)
            p.fillRect(rect(), tok(Tok::Sel));
        else if (isEnabled() && underMouse())
            p.fillRect(rect(), tok(Tok::Hover));
        if (isChecked())
            p.fillRect(0, height() - 2, width(), 2, tok(Tok::Accent));
        if (hasFocus() && keyboardFocus_) {
            p.setPen(QPen(tok(Tok::Focus), 2));
            p.drawRect(rect().adjusted(1, 1, -1, -1));
        }
        p.setFont(Theme::instance().font(TextStyle::Small));
        p.setPen(tok(!isEnabled() ? Tok::Disabled : on || underMouse() ? Tok::Text : Tok::Text2));
        p.drawText(rect(), Qt::AlignCenter, text());
    }
    void focusInEvent(QFocusEvent *event) override
    {
        keyboardFocus_ = event->reason() != Qt::MouseFocusReason;
        QAbstractButton::focusInEvent(event);
    }

private:
    bool keyboardFocus_ = false;
};

#pragma once

#include "theme/icons.h"

#include <QAbstractButton>
#include <QWidget>

class CommandRegistry;
class QMenu;

// A flat button with a glyph, a text or both. Left and Right move between neighbours.
class FlatButton : public QAbstractButton {
    Q_OBJECT
public:
    explicit FlatButton(Glyph, const QString &name, QWidget *parent = nullptr);

    void setLabelVisible(bool);
    void setDropDown(bool);  // a small chevron at the right
    void setStrong(bool on); // semibold text
    void setFill(Tok normal) { normal_ = normal; update(); }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    bool event(QEvent *) override;
    void focusInEvent(QFocusEvent *) override;

private:
    Glyph glyph_;
    bool label_ = false, dropDown_ = false, strong_ = false, showFocus_ = false;
    Tok normal_ = Tok::Surface;
};

// A FlatButton for a command: runs it, and follows its text, key and state.
FlatButton *commandButton(const CommandRegistry &, const QString &id, QWidget *parent);
QString tipFor(const QString &text, const QKeySequence &key);

// A 1 px line in the `line` colour.
class Rule : public QWidget {
public:
    explicit Rule(Qt::Orientation, QWidget *parent = nullptr);

protected:
    void paintEvent(QPaintEvent *) override;
};

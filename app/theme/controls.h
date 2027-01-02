#pragma once

#include "theme/icons.h"

#include <QAbstractButton>
#include <QWidget>

// A flat button with a glyph, a text or both. Left and Right move between neighbours.
class FlatButton : public QAbstractButton {
    Q_OBJECT
public:
    explicit FlatButton(Glyph, const QString &name, QWidget *parent = nullptr);

    void setLabelVisible(bool);
    void setDropDown(bool);  // a small chevron at the right
    void setStrong(bool on); // semibold text
    void setSmall(bool on);  // for secondary rows: small text, 24 px
    void setFill(Tok normal) { normal_ = normal; update(); }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    bool event(QEvent *) override;
    void focusInEvent(QFocusEvent *) override;

private:
    const QFont &textFont() const;

    Glyph glyph_;
    bool label_ = false, dropDown_ = false, strong_ = false, small_ = false, showFocus_ = false;
    Tok normal_ = Tok::Surface;
};

// A 1 px line in the `line` colour.
class Rule : public QWidget {
public:
    explicit Rule(Qt::Orientation, QWidget *parent = nullptr);

protected:
    void paintEvent(QPaintEvent *) override;
};

// A framed button. The style draws it by `kind`: empty, "primary" or "danger".
class QPushButton *framedButton(const QString &text, const char *kind, QWidget *parent);

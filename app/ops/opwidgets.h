#pragma once

#include <QAbstractButton>
#include <QDialog>

// Small parts in the design's look, shared by the dialogs and the strip of this folder.
class OpButton : public QAbstractButton {
    Q_OBJECT
public:
    enum class Kind : uint8_t { Plain, Primary, Danger };
    OpButton(const QString &text, Kind, QWidget *parent, int height = 30, int minWidth = 88);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent *) override;
    void enterEvent(QEnterEvent *) override { update(); }
    void leaveEvent(QEvent *) override { update(); }
    void focusInEvent(QFocusEvent *) override;
    void focusOutEvent(QFocusEvent *) override;
    void keyPressEvent(QKeyEvent *) override;

private:
    const Kind kind_;
    const int height_, minWidth_;
    bool showFocus_ = false;
};

// A question or a piece of news: bold title, text, at most two buttons.
class OpDialog : public QDialog {
    Q_OBJECT
public:
    OpDialog(QWidget *parent, const QString &title, const QString &text);
    // The dialog's result is accepted for `accept`. Focus starts on the safe one.
    void setButtons(const QString &accept, OpButton::Kind, const QString &reject);
    void addContent(QWidget *); // between the text and the buttons

protected:
    void paintEvent(QPaintEvent *) override;
    class QVBoxLayout *layout_;
};

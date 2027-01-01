#pragma once

#include <QDialog>

// A question or a piece of news: bold title, text, at most two buttons.
class OpDialog : public QDialog {
    Q_OBJECT
public:
    OpDialog(QWidget *parent, const QString &title, const QString &text);
    // kind as in framedButton(). The dialog's result is accepted for `accept`. Focus starts on the safe one.
    void setButtons(const QString &accept, const char *kind, const QString &reject);
    void addContent(QWidget *); // between the text and the buttons

protected:
    void paintEvent(QPaintEvent *) override;
    class QVBoxLayout *layout_;
};

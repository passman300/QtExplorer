#pragma once

#include <QBasicTimer>
#include <QTimer>
#include <QWidget>

#include <functional>

class FlatButton;
class QLabel;

// Left: what is selected. Middle: messages, for 6 s. Right: the index and the last timing.
class StatusBar : public QWidget {
    Q_OBJECT
public:
    explicit StatusBar(QWidget *parent = nullptr);
    void setSummary(const QString &);
    void setHint(const QString &);  // replaces the summary while not empty
    void setIndexState(const QString &);
    void setTiming(const QString &);
    void showMessage(const QString &text, const QString &action = {}, std::function<void()> run = {}, bool keep = false);
    void clearMessage();
    QString summary() const;
    QString message() const;
    QString timing() const;
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;

private:
    void restyle();
    QString summary_, hint_;
    QLabel *left_, *middle_, *index_, *timing_;
    FlatButton *action_;
    std::function<void()> run_;
    QTimer timer_;
};

// A 2 px bar that moves while something takes longer than it should.
class LoadingBar : public QWidget {
public:
    explicit LoadingBar(QWidget *parent = nullptr);
    void setRunning(bool);

protected:
    void paintEvent(QPaintEvent *) override;
    void timerEvent(QTimerEvent *) override;

private:
    QBasicTimer timer_;
    int step_ = 0;
};

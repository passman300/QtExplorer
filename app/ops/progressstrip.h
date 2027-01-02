#pragma once

#include "ops/fileops.h"

#include <QElapsedTimer>
#include <QScrollArea>

class QPushButton;
class QTimer;
class QVBoxLayout;

// One job: a line, a smaller line, a bar and its buttons.
class JobRow : public QWidget {
    Q_OBJECT
public:
    JobRow(const QString &title, QWidget *parent);
    void setProgress(const QString &title, const qtx::OpProgress &);
    void setFailed(const QString &title, const QString &detail, bool canRetry);
    bool failed() const { return failed_; }
    QString title() const { return title_; }
    QString detail() const { return detail_; }

Q_SIGNALS:
    void cancel();
    void details();
    void retry();
    void dismiss();

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override { placeButtons(); }

private:
    QPushButton *button(const QString &text, void (JobRow::*signal)());
    void placeButtons();
    void measure(const qtx::OpProgress &);

    QString title_, detail_;
    double fraction_ = -1; // below 0: not known yet, so no bar
    bool failed_ = false;
    std::vector<QPushButton *> buttons_;
    QElapsedTimer clock_;
    qint64 lastMs_ = 0;
    quint64 lastBytes_ = 0;
    double speed_ = 0; // bytes per second, smoothed
    int samples_ = 0;
};

// Hidden while idle. A job appears after 400 ms, so that quick ones never flash.
class ProgressStrip : public QScrollArea {
    Q_OBJECT
public:
    explicit ProgressStrip(QWidget *parent);
    JobRow *addJob(const QString &title); // the row stays hidden until it is due or has failed
    void removeJob(JobRow *);
    void showJob(JobRow *);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

private:
    void relayout();
    QVBoxLayout *rows_;
};

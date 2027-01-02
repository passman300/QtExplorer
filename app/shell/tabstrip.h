#pragma once

#include <QAbstractButton>
#include <QWidget>

class FlatButton;

// The row of tabs. Knows titles and order; the window owns the pages.
class TabStrip : public QWidget {
    Q_OBJECT
public:
    explicit TabStrip(QWidget *parent = nullptr);

    int count() const { return int(tabs_.size()); }
    int current() const { return current_; }
    void insert(int at, const QString &title, const QString &tip);
    void remove(int index);
    void setCurrent(int index);
    void setTitle(int index, const QString &title, const QString &tip);
    QString title(int index) const;
    QWidget *currentTab() const;
    QSize sizeHint() const override;

Q_SIGNALS:
    void activated(int index);
    void closeRequested(int index);
    void moved(int from, int to);
    void newTabRequested();

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;

private:
    class Tab;
    void place();
    void dragged(Tab *, int x);

    QVector<Tab *> tabs_;
    QWidget *rail_; // holds the tabs and cuts them off before the + button
    FlatButton *plus_;
    int current_ = -1, scroll_ = 0;
};

#pragma once

#include "listing/dirview.h"

#include <QWidget>

// Widths of the details columns. Name takes what is left.
struct Columns {
    int date = 140, type = 130, size = 96;

    struct Placed {
        QRect name, date, type, size; // null when dropped for lack of room; y and height unset
    };
    Placed place(int width) const;
};

class ColumnHeader : public QWidget {
    Q_OBJECT
public:
    explicit ColumnHeader(QWidget *parent);
    void setColumns(const Columns &);
    void setSpec(const qtx::ViewSpec &);
    QSize sizeHint() const override;

Q_SIGNALS:
    void sortRequested(qtx::SortKey);
    void columnsChanged(const Columns &);
    void fitRequested(qtx::SortKey column);

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
    void leaveEvent(QEvent *) override;

private:
    struct Part {
        qtx::SortKey key;
        QString label;
        QRect rect;
        bool right;
    };
    QVector<Part> parts() const;
    int partAt(QPoint) const;
    // The column whose left edge is under the pointer, or -1.
    int edgeAt(QPoint) const;

    Columns columns_;
    qtx::SortKey key_ = qtx::SortKey::Name;
    bool descending_ = false;
    int hover_ = -1, resizing_ = -1, pressed_ = -1, pressX_ = 0, startWidth_ = 0;
};

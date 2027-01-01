#pragma once

#include "ops/opwidgets.h"

#include "ops/fileops.h"

#include <QAbstractScrollArea>

#include <vector>

// The rows of the conflict dialog. Painted, so that ten thousand of them cost nothing.
class ConflictList : public QAbstractScrollArea {
    Q_OBJECT
public:
    ConflictList(std::vector<qtx::Collision>, const QString &destDir, QWidget *parent);
    qtx::Policy policy(int row) const { return policies_[size_t(row)]; }
    void setPolicy(int row, qtx::Policy);
    void setAll(qtx::Policy); // Replace leaves a row alone where it is impossible
    int count() const { return int(rows_.size()); }
    int rowHeight() const;
    QSize sizeHint() const override;
    std::vector<qtx::Choice> choices() const;

Q_SIGNALS:
    void changed();

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void leaveEvent(QEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    void focusInEvent(QFocusEvent *) override;
    void focusOutEvent(QFocusEvent *) override;

private:
    struct Hit {
        int row = -1, choice = -1;
        bool operator==(const Hit &) const = default;
    };
    Hit hit(QPoint) const;
    void setCurrent(int row);
    void describe();

    std::vector<qtx::Collision> rows_;
    std::vector<qtx::Policy> policies_;
    QString dest_;
    int current_ = 0;
    Hit hover_;
    bool showFocus_ = false;
};

class ConflictDialog : public OpDialog {
    Q_OBJECT
public:
    ConflictDialog(QWidget *parent, std::vector<qtx::Collision>, const QString &destDir);
    ConflictList *list() const { return list_; }

private:
    ConflictList *list_;
};

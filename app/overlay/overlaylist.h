#pragma once

#include "overlay/overlay.h"
#include "view/virtualview.h"

// The rows of the overlay. It never has the focus: the field passes the keys on.
class OverlayList : public VirtualView {
    Q_OBJECT
public:
    static constexpr int kRow = 36;
    explicit OverlayList(QWidget *parent);

    void setRows(QVector<Overlay::Row>);
    void append(const QVector<Overlay::Row> &);
    const QVector<Overlay::Row> &rows() const { return rows_; }
    void setTerms(const QStringList &);
    void move(Qt::Key); // skips headings
    void selectFirst();
    static int rowHeight();
    QString accessibleText(int index) const override;

protected:
    void paintItem(QPainter &, const Cell &, const ItemState &) override;
    void paintBackground(QPainter &, const Cell &, const ItemState &) override;
    int findPrefix(const QString &, int) const override { return -1; }
    Tok background() const override { return Tok::Raised; }
    void mousePressEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void contextMenuEvent(QContextMenuEvent *) override {}

private:
    bool isHeading(int index) const { return rows_[index].kind == Overlay::Row::Heading; }

    QVector<Overlay::Row> rows_;
    QStringList terms_;
    int pressed_ = -1;
};

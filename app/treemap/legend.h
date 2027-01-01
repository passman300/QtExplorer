#pragma once

#include "treemap/treemapview.h"

#include <array>

// "Colour by" with its four choices, and what the colours mean.
class TreemapLegend : public QWidget {
    Q_OBJECT
public:
    explicit TreemapLegend(TreemapView *);
    void sync();
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override; // the meanings go on more lines where they do not fit
    QSize sizeHint() const override { return {320, heightForWidth(320)}; }

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;

private:
    struct Entry {
        QColor color;
        QString text;
        bool before = false; // text stands before the swatch
        QRect rect{};
    };
    QVector<Entry> entries(int width, int *height) const;
    static int lineHeight();

    TreemapView *view_;
    std::array<class FlatButton *, 4> buttons_{};
};

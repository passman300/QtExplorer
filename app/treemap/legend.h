#pragma once

#include "treemap/treemapview.h"

#include <array>

// "Colour by" with its four choices, and what the colours mean.
class TreemapLegend : public QWidget {
    Q_OBJECT
public:
    explicit TreemapLegend(TreemapView *);
    void sync();
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *) override;

private:
    TreemapView *view_;
    std::array<class FlatButton *, 4> buttons_{};
};

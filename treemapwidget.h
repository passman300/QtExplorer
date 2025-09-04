#ifndef TREEMAPWIDGET_H
#define TREEMAPWIDGET_H

#include "fileindex.h"
#include "treemaplayout.h"

#include <QPixmap>
#include <QString>
#include <QWidget>

#include <memory>
#include <vector>

class TreemapWidget : public QWidget
{
    Q_OBJECT
public:
    enum ColorScheme { ByType, BySize, ByAge, ByDepth };
    Q_ENUM(ColorScheme)

    explicit TreemapWidget(QWidget *parent = nullptr);

    void setIndex(std::shared_ptr<const FileIndex> index);
    void setRootNode(quint32 node);
    quint32 rootNode() const { return m_root; }
    void setColorScheme(ColorScheme scheme);
    ColorScheme colorScheme() const { return m_scheme; }

    static QString humanSize(qint64 bytes);

    QSize sizeHint() const override { return {640, 400}; }
    QSize minimumSizeHint() const override { return {160, 100}; }

signals:
    void nodeActivated(quint32 node); // double-click on a file
    void nodeHovered(quint32 node);   // FileIndex::kNone when leaving
    void rootChanged(quint32 node);   // user drilled down / went up

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
    void leaveEvent(QEvent *) override;
    void keyPressEvent(QKeyEvent *) override;

private:
    enum Category { Images, Video, Audio, Documents, Archives, Code, Executables, Other, CategoryCount };

    void requestLayout();
    void renderPixmap();
    void goUp();
    int itemAt(const QPointF &p) const;
    QColor colorFor(const TreemapItem &it) const;
    QRectF treemapRect() const;
    QString describe(const TreemapItem &it) const;
    static Category categoryOf(QStringView name);
    static QColor categoryColor(int c);
    static const char *categoryName(int c);
    void drawLegend(QPainter &p, const QRectF &r) const;

    std::shared_ptr<const FileIndex> m_index;
    quint32 m_root = FileIndex::kNone;
    ColorScheme m_scheme = ByType;

    std::vector<TreemapItem> m_items;
    QPixmap m_pixmap;
    bool m_pixmapDirty = true;
    int m_hover = -1;
    quint64 m_generation = 0;
    bool m_busy = false;

    // value ranges for gradient schemes, computed per layout
    qint64 m_maxSize = 1;
    qint64 m_minTime = 0, m_maxTime = 0;
    int m_maxDepthSeen = 0;
};

#endif // TREEMAPWIDGET_H

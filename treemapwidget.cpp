#include "treemapwidget.h"

#include <QFontMetrics>
#include <QFutureWatcher>
#include <QKeyEvent>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QToolTip>
#include <QtConcurrent>

#include <algorithm>
#include <cmath>

namespace {
constexpr int kLegendHeight = 22;
constexpr int kMaxDepth = 3;

bool endsWithAny(QStringView ext, std::initializer_list<const char *> list)
{
    for (const char *s : list)
        if (ext.compare(QLatin1String(s), Qt::CaseInsensitive) == 0)
            return true;
    return false;
}
} // namespace

TreemapWidget::TreemapWidget(QWidget *parent)
    : QWidget(parent)
{
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setAutoFillBackground(false);
}

QString TreemapWidget::humanSize(qint64 bytes)
{
    if (bytes < 1024)
        return QString::number(bytes) + QStringLiteral(" B");
    static const char *units[] = {"KB", "MB", "GB", "TB", "PB"};
    double v = double(bytes);
    int u = -1;
    while (v >= 1024.0 && u < 4) {
        v /= 1024.0;
        ++u;
    }
    return QString::number(v, 'f', v >= 100 ? 0 : (v >= 10 ? 1 : 2)) + QLatin1Char(' ')
           + QLatin1String(units[u]);
}

void TreemapWidget::setIndex(std::shared_ptr<const FileIndex> index)
{
    m_index = std::move(index);
    m_root = (m_index && m_index->isFinalized()) ? m_index->root() : FileIndex::kNone;
    m_items.clear();
    m_hover = -1;
    requestLayout();
}

void TreemapWidget::setRootNode(quint32 node)
{
    if (!m_index || node >= m_index->size() || node == m_root)
        return;
    m_root = node;
    m_hover = -1;
    requestLayout();
}

void TreemapWidget::setColorScheme(ColorScheme scheme)
{
    if (scheme == m_scheme)
        return;
    m_scheme = scheme;
    m_pixmapDirty = true;
    update();
}

QRectF TreemapWidget::treemapRect() const
{
    return QRectF(0, 0, width(), std::max(0, height() - kLegendHeight));
}

void TreemapWidget::requestLayout()
{
    ++m_generation;
    m_pixmapDirty = true;
    if (!m_index || !m_index->isFinalized() || m_root == FileIndex::kNone) {
        m_items.clear();
        m_busy = false;
        update();
        return;
    }
    const QRectF bounds = treemapRect().adjusted(0, 0, 0, 0);
    if (bounds.width() < 2 || bounds.height() < 2) {
        m_items.clear();
        update();
        return;
    }

    m_busy = true;
    const quint64 gen = m_generation;
    auto index = m_index;
    const quint32 root = m_root;
    auto *watcher = new QFutureWatcher<std::vector<TreemapItem>>(this);
    connect(watcher, &QFutureWatcher<std::vector<TreemapItem>>::finished, this,
            [this, watcher, gen]() {
                if (gen == m_generation) {
                    m_items = watcher->result();
                    m_busy = false;
                    m_hover = -1;

                    // value ranges for the gradient schemes
                    m_maxSize = 1;
                    m_maxDepthSeen = 0;
                    qint64 tmin = std::numeric_limits<qint64>::max(), tmax = 0;
                    for (const TreemapItem &it : m_items) {
                        m_maxSize = std::max(m_maxSize, it.size);
                        m_maxDepthSeen = std::max(m_maxDepthSeen, it.depth);
                        if (!it.isOther) {
                            const qint64 t = m_index->node(it.nodeIdx).mtime;
                            if (t > 0) {
                                tmin = std::min(tmin, t);
                                tmax = std::max(tmax, t);
                            }
                        }
                    }
                    m_minTime = tmax ? tmin : 0;
                    m_maxTime = tmax;
                    m_pixmapDirty = true;
                    update();
                }
                watcher->deleteLater();
            });
    watcher->setFuture(QtConcurrent::run([index, root, bounds]() {
        return computeTreemap(*index, root, bounds, kMaxDepth, 64.0);
    }));
}

void TreemapWidget::resizeEvent(QResizeEvent *)
{
    requestLayout();
}

// ---- colors ------------------------------------------------------------

TreemapWidget::Category TreemapWidget::categoryOf(QStringView name)
{
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    if (dot < 0 || dot == name.size() - 1)
        return Other;
    const QStringView ext = name.mid(dot + 1);
    if (endsWithAny(ext, {"png", "jpg", "jpeg", "gif", "bmp", "webp", "tif", "tiff", "svg",
                          "ico", "heic", "raw", "psd"}))
        return Images;
    if (endsWithAny(ext, {"mp4", "mkv", "avi", "mov", "wmv", "flv", "webm", "m4v", "mpg", "mpeg"}))
        return Video;
    if (endsWithAny(ext, {"mp3", "wav", "flac", "ogg", "m4a", "aac", "wma", "opus"}))
        return Audio;
    if (endsWithAny(ext, {"pdf", "doc", "docx", "xls", "xlsx", "ppt", "pptx", "txt", "rtf",
                          "odt", "ods", "csv", "md", "epub"}))
        return Documents;
    if (endsWithAny(ext, {"zip", "rar", "7z", "tar", "gz", "bz2", "xz", "iso", "cab", "zst"}))
        return Archives;
    if (endsWithAny(ext, {"c", "cpp", "cc", "h", "hpp", "cs", "java", "py", "js", "ts", "rs",
                          "go", "html", "css", "json", "xml", "qml", "cmake", "php", "rb"}))
        return Code;
    if (endsWithAny(ext, {"exe", "dll", "msi", "sys", "bat", "cmd", "com", "lib", "so", "bin",
                          "o", "obj"}))
        return Executables;
    return Other;
}

QColor TreemapWidget::categoryColor(int c)
{
    static const int hues[CategoryCount] = {130, 0, 280, 215, 40, 175, 330, 0};
    if (c == Other)
        return QColor::fromHsl(0, 0, 140);
    return QColor::fromHsl(hues[c], 150, 135);
}

const char *TreemapWidget::categoryName(int c)
{
    static const char *names[CategoryCount] = {"Images", "Video",       "Audio", "Documents",
                                               "Archives", "Code", "Executables", "Other"};
    return names[c];
}

QColor TreemapWidget::colorFor(const TreemapItem &it) const
{
    if (it.isOther)
        return QColor::fromHsl(0, 0, 120);

    const FileIndex::Node &n = m_index->node(it.nodeIdx);
    switch (m_scheme) {
    case ByType:
        if (n.isDir())
            return QColor::fromHsl(210, 25, 110 + std::min(it.depth, 3) * 10);
        return categoryColor(categoryOf(m_index->name(it.nodeIdx)));
    case BySize: {
        const double t = std::log1p(double(it.size)) / std::log1p(double(m_maxSize));
        return QColor::fromHsl(int(240 - 240 * std::clamp(t, 0.0, 1.0)), 170, 130);
    }
    case ByAge: {
        if (n.mtime <= 0 || m_maxTime <= m_minTime)
            return QColor::fromHsl(0, 0, 130);
        const double t = double(n.mtime - m_minTime) / double(m_maxTime - m_minTime);
        return QColor::fromHsl(int(20 + 180 * std::clamp(t, 0.0, 1.0)), 160, 130);
    }
    case ByDepth:
        return QColor::fromHsl((210 + it.depth * 55) % 360, 140, 135);
    }
    return QColor(128, 128, 128);
}

// ---- painting ----------------------------------------------------------

void TreemapWidget::drawLegend(QPainter &p, const QRectF &r) const
{
    p.save();
    p.fillRect(r, palette().window());
    p.setPen(palette().color(QPalette::Mid));
    p.drawLine(r.topLeft(), r.topRight());
    p.setPen(palette().color(QPalette::WindowText));
    QFont f = font();
    f.setPointSizeF(std::max(7.0, f.pointSizeF() - 1));
    p.setFont(f);
    const QFontMetrics fm(f);
    const qreal cy = r.center().y();
    const int sw = 10;
    qreal x = r.left() + 8;

    auto swatch = [&](const QColor &c, const QString &label) {
        p.fillRect(QRectF(x, cy - sw / 2.0, sw, sw), c);
        p.setPen(palette().color(QPalette::Mid));
        p.drawRect(QRectF(x, cy - sw / 2.0, sw, sw));
        p.setPen(palette().color(QPalette::WindowText));
        x += sw + 4;
        p.drawText(QPointF(x, cy + fm.ascent() / 2.0 - 1), label);
        x += fm.horizontalAdvance(label) + 12;
    };
    auto gradient = [&](const QString &lo, const QString &hi, auto colorAt) {
        p.drawText(QPointF(x, cy + fm.ascent() / 2.0 - 1), lo);
        x += fm.horizontalAdvance(lo) + 6;
        const qreal gw = std::min<qreal>(160, std::max<qreal>(40, r.width() - x - fm.horizontalAdvance(hi) - 20));
        QLinearGradient g(x, 0, x + gw, 0);
        for (int i = 0; i <= 8; ++i)
            g.setColorAt(i / 8.0, colorAt(i / 8.0));
        p.fillRect(QRectF(x, cy - 5, gw, 10), g);
        x += gw + 6;
        p.drawText(QPointF(x, cy + fm.ascent() / 2.0 - 1), hi);
    };

    switch (m_scheme) {
    case ByType:
        for (int c = 0; c < CategoryCount; ++c)
            swatch(categoryColor(c), QLatin1String(categoryName(c)));
        break;
    case BySize:
        gradient(tr("small"), tr("large"), [](double t) { return QColor::fromHsl(int(240 - 240 * t), 170, 130); });
        break;
    case ByAge:
        gradient(tr("oldest"), tr("newest"), [](double t) { return QColor::fromHsl(int(20 + 180 * t), 160, 130); });
        break;
    case ByDepth:
        for (int d = 0; d <= std::max(m_maxDepthSeen, 0); ++d)
            swatch(QColor::fromHsl((210 + d * 55) % 360, 140, 135), tr("level %1").arg(d + 1));
        break;
    }
    p.restore();
}

void TreemapWidget::renderPixmap()
{
    const qreal dpr = devicePixelRatioF();
    m_pixmap = QPixmap(size() * dpr);
    m_pixmap.setDevicePixelRatio(dpr);
    m_pixmapDirty = false;

    QPainter p(&m_pixmap);
    p.setRenderHint(QPainter::TextAntialiasing);
    p.fillRect(rect(), palette().window());

    const QColor border = palette().color(QPalette::Window).darker(160);
    const QFontMetrics fm(font());

    if (m_items.empty() || !m_index) {
        p.setPen(palette().color(QPalette::WindowText));
        p.drawText(treemapRect(), Qt::AlignCenter,
                   m_busy ? tr("Laying out...") : tr("Nothing to show"));
    }

    for (const TreemapItem &it : m_items) {
        const QRectF r = it.rect;
        if (r.width() < 1 || r.height() < 1)
            continue;
        const QColor fill = colorFor(it);
        if (it.container) {
            p.setPen(Qt::NoPen);
            p.setBrush(fill.darker(150));
            p.drawRect(r);
        } else {
            p.setPen(QPen(border, 1));
            p.setBrush(fill);
            p.drawRect(r.adjusted(0.5, 0.5, -0.5, -0.5));
        }

        // label
        if (r.width() > 40 && r.height() > fm.height() + 4) {
            QString text = it.isOther ? tr("(%1 small items)").arg(it.count)
                                      : m_index->name(it.nodeIdx).toString();
            const QColor fg = fill.lightness() > 150 && !it.container ? Qt::black : Qt::white;
            p.setPen(it.container ? palette().color(QPalette::BrightText).lighter(100) : fg);
            if (it.container)
                p.setPen(Qt::white);
            const QRectF tr_ = r.adjusted(3, 1, -3, -1);
            p.drawText(tr_, Qt::AlignLeft | Qt::AlignTop | Qt::TextSingleLine,
                       fm.elidedText(text, Qt::ElideRight, int(tr_.width())));
            if (!it.container && r.height() > 2 * fm.height() + 6 && r.width() > 60) {
                p.setPen(fg);
                p.drawText(tr_.adjusted(0, fm.height(), 0, 0),
                           Qt::AlignLeft | Qt::AlignTop | Qt::TextSingleLine,
                           humanSize(it.size));
            }
        }
    }

    drawLegend(p, QRectF(0, height() - kLegendHeight, width(), kLegendHeight));
}

void TreemapWidget::paintEvent(QPaintEvent *)
{
    if (m_pixmapDirty || m_pixmap.size() != size() * devicePixelRatioF())
        renderPixmap();
    QPainter p(this);
    p.drawPixmap(0, 0, m_pixmap);
    if (m_hover >= 0 && m_hover < int(m_items.size())) {
        const QRectF r = m_items[m_hover].rect.adjusted(1, 1, -1, -1);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(palette().color(QPalette::Highlight), 2));
        p.drawRect(r);
        QColor tint = palette().color(QPalette::Highlight);
        tint.setAlpha(50);
        p.fillRect(r, tint);
    }
}

// ---- interaction -------------------------------------------------------

int TreemapWidget::itemAt(const QPointF &pt) const
{
    for (int i = int(m_items.size()) - 1; i >= 0; --i)
        if (m_items[i].rect.contains(pt))
            return i;
    return -1;
}

QString TreemapWidget::describe(const TreemapItem &it) const
{
    const qint64 rootTotal = std::max<qint64>(1, m_index->totalSize(m_root));
    const double pct = 100.0 * double(it.size) / double(rootTotal);
    const QString name = it.isOther ? tr("(%1 small items in %2)")
                                          .arg(it.count)
                                          .arg(m_index->name(it.nodeIdx).toString())
                                    : m_index->name(it.nodeIdx).toString();
    return tr("%1\n%2  (%3% of view)").arg(name, humanSize(it.size), QString::number(pct, 'f', pct < 10 ? 2 : 1));
}

void TreemapWidget::mouseMoveEvent(QMouseEvent *e)
{
    const int i = itemAt(e->position());
    if (i != m_hover) {
        m_hover = i;
        update();
        emit nodeHovered(i >= 0 ? m_items[i].nodeIdx : FileIndex::kNone);
    }
    if (i >= 0)
        QToolTip::showText(e->globalPosition().toPoint(), describe(m_items[i]), this);
    else
        QToolTip::hideText();
}

void TreemapWidget::leaveEvent(QEvent *)
{
    if (m_hover != -1) {
        m_hover = -1;
        update();
        emit nodeHovered(FileIndex::kNone);
    }
}

void TreemapWidget::goUp()
{
    if (!m_index || m_root == FileIndex::kNone || m_root == m_index->root())
        return;
    const quint32 p = m_index->parent(m_root);
    if (p == FileIndex::kNone)
        return;
    m_root = p;
    m_hover = -1;
    requestLayout();
    emit rootChanged(m_root);
}

void TreemapWidget::mousePressEvent(QMouseEvent *e)
{
    if (e->button() == Qt::RightButton || e->button() == Qt::BackButton)
        goUp();
    setFocus();
}

void TreemapWidget::mouseDoubleClickEvent(QMouseEvent *e)
{
    if (e->button() != Qt::LeftButton)
        return;
    const int i = itemAt(e->position());
    if (i < 0)
        return;
    const TreemapItem &it = m_items[i];
    if (it.isOther)
        return;
    if (m_index->node(it.nodeIdx).isDir()) {
        m_root = it.nodeIdx;
        m_hover = -1;
        requestLayout();
        emit rootChanged(m_root);
    } else {
        emit nodeActivated(it.nodeIdx);
    }
}

void TreemapWidget::keyPressEvent(QKeyEvent *e)
{
    if (e->key() == Qt::Key_Backspace)
        goUp();
    else
        QWidget::keyPressEvent(e);
}

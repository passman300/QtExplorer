#include "treemap/treemapview.h"

#include "core/os.h"
#include "view/format.h"
#include "treemap/legend.h"
#include "treemap/treemapaccessible.h"

#include <QAccessible>
#include <QDir>
#include <QLocale>
#include <QMouseEvent>
#include <QPainter>

#include <cmath>

using treemap::Tile;

namespace {

// More than the largest screen can show. Above it the smallest items are counted together.
constexpr uint32_t kMaxNodes = 250'000;
constexpr int kSlowMs = 150; // nothing is said about waiting before this

} // namespace

TreemapView::TreemapView(qtx::IndexService &index, QWidget *parent) : QWidget(parent), index_(index)
{
    installTreemapAccessibility();
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_OpaquePaintEvent);
    pool_.setMaxThreadCount(1);
    slow_.setSingleShot(true);
    slow_.setInterval(kSlowMs);
    connect(&slow_, &QTimer::timeout, this, [this] { setState(State::Measuring); });
    legend_ = new TreemapLegend(this);
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        placeLegend();
        rebuild(true);
        legend_->update();
        update();
    });
}

TreemapView::~TreemapView()
{
    query_.cancel();
    job_.cancel();
    pool_.waitForDone();
}

QRect TreemapView::canvas() const { return rect().adjusted(0, 0, 0, -legend_->height()); }

void TreemapView::setFolder(const QString &path)
{
    if (path == folder_)
        return;
    folder_ = path;
    setAccessibleName(tr("Map of %1").arg(path));
    measured_ = 0;
    phase_ = qtx::VolumeState::None;
    stale_ = true;
    selectedPath_.clear();
    selected_ = -1;
    setHover(-1);
    update();
    refresh();
}

void TreemapView::refresh()
{
    query_.cancel();
    due_ = !isVisible(); // no work for a map that nobody sees
    if (folder_.isEmpty() || due_)
        return;
    if (stale_ || !frame_)
        slow_.start();
    query_ = index_.treemap(toNative(folder_), kMaxNodes, [this](auto nodes) { answer(std::move(nodes)); });
}

void TreemapView::setVolumeState(const qtx::VolumeState &state)
{
    const std::string folder = qtx::normalizePath(toNative(folder_)), root = qtx::normalizePath(state.root);
    if (folder_.isEmpty() || root.empty() || folder.size() < root.size()
        || !qtx::sameFileName(std::string_view(folder).substr(0, root.size()), root)
        || (folder.size() > root.size() && !qtx::isSeparator(root.back()) && !qtx::isSeparator(folder[root.size()])))
        return;
    const auto before = std::exchange(phase_, state.phase);
    measured_ = state.phase == qtx::VolumeState::Scanning ? state.entries : 0;
    if (before != phase_ && phase_ != qtx::VolumeState::Scanning)
        refresh();
    else if (state_ == State::Measuring)
        update();
}

void TreemapView::answer(std::vector<qtx::IndexService::MapNode> nodes)
{
    indexed_ = !nodes.empty();
    if (!indexed_) {
        // Not in an index yet, or not any more. setVolumeState() or refresh() asks again.
        if (phase_ == qtx::VolumeState::Failed || phase_ == qtx::VolumeState::Ready)
            setState(State::Failed);
        else if (!frame_ || stale_) {
            if (!slow_.isActive())
                setState(State::Measuring);
        }
        return;
    }
    build(std::move(nodes), nullptr, false);
}

void TreemapView::rebuild(bool keepLayout)
{
    if (frame_ && !stale_ && !canvas().isEmpty())
        build({}, frame_, keepLayout);
}

void TreemapView::build(std::vector<qtx::IndexService::MapNode> nodes, treemap::FramePtr from, bool keepLayout)
{
    job_.cancel();
    job_ = {};
    const QSize size = canvas().size();
    if (size.isEmpty())
        return;
    const auto style = treemap::Style::current(treemap::Scheme(scheme_), devicePixelRatioF());
    pool_.start([this, token = job_, size, style, keepLayout, from = std::move(from),
                 nodes = std::make_shared<std::vector<qtx::IndexService::MapNode>>(std::move(nodes))]() mutable {
        if (token.cancelled())
            return;
        auto frame = std::make_shared<treemap::Frame>();
        frame->data = from ? from->data : std::make_shared<const treemap::Data>(std::move(*nodes));
        frame->size = keepLayout && from ? from->size : size;
        frame->tiles = keepLayout && from ? from->tiles : treemap::layout(*frame->data, size, token);
        for (const Tile &tile : frame->tiles)
            frame->levels = qMax(frame->levels, tile.depth + 1);
        frame->image = treemap::render(*frame->data, frame->tiles, frame->size, style, token);
        if (token.cancelled())
            return;
        // The destructor waits for this thread, so `this` is alive, and its pending calls
        // go with it.
        QMetaObject::invokeMethod(this, [this, token, done = treemap::FramePtr(std::move(frame))]() mutable {
            if (!token.cancelled())
                present(std::move(done));
        }, Qt::QueuedConnection);
    });
}

void TreemapView::present(treemap::FramePtr next)
{
    const bool sameData = frame_ && frame_->data == next->data;
    const uint32_t node = sameData && selected_ >= 0 ? frame_->tiles[size_t(selected_)].node
                          : selectedPath_.isEmpty() ? UINT32_MAX : findNode(*next->data, selectedPath_);
    retire(std::exchange(frame_, std::move(next)));
    stale_ = false;
    slow_.stop();
    hover_ = -1;
    selected_ = -1;
    for (size_t i = 0; node != UINT32_MAX && i < frame_->tiles.size(); ++i) {
        if (frame_->tiles[i].node == node && (frame_->tiles[i].kind == Tile::Merged) == selectedMerged_) {
            selected_ = int(i);
            break;
        }
    }
    state_ = frame_->data->nodes.front().bytes ? State::Map : State::Empty;
    if (frame_->size != canvas().size())
        rebuild(false); // resized meanwhile
    legend_->update();
    update();
    Q_EMIT frameChanged();
}

// Freeing a few hundred thousand names takes milliseconds, so it happens on the worker.
void TreemapView::retire(treemap::FramePtr frame)
{
    if (frame)
        pool_.start([f = std::move(frame)]() mutable { f.reset(); });
}

void TreemapView::setState(State state)
{
    slow_.stop();
    state_ = state;
    selected_ = hover_ = -1;
    retire(std::exchange(frame_, nullptr));
    update();
    Q_EMIT frameChanged();
}

void TreemapView::setScheme(Scheme scheme)
{
    if (scheme == scheme_)
        return;
    scheme_ = scheme;
    legend_->sync();
    placeLegend(); // the new meanings may take another number of lines
    rebuild(true);
    Q_EMIT schemeChanged();
}

QString TreemapView::stateText() const
{
    const QString name = QDir(folder_).dirName().isEmpty() ? QDir::toNativeSeparators(folder_) : QDir(folder_).dirName();
    switch (state_) {
    case State::Nothing:
    case State::Map: return {};
    case State::Measuring:
        return measured_ ? tr("Measuring %1… %L2 items").arg(name).arg(measured_) : tr("Measuring %1…").arg(name);
    case State::Empty: return tr("Nothing here takes up space.");
    case State::Failed: return tr("Couldn't measure %1.").arg(name);
    }
    return {};
}

// ---- tiles ---------------------------------------------------------------

int TreemapView::tileAt(QPoint pos) const
{
    if (!frame_ || state_ != State::Map || frame_->size != canvas().size())
        return -1;
    // What is inside a folder comes after it, so the last match is the innermost.
    for (size_t i = frame_->tiles.size(); i-- > 0;) {
        if (frame_->tiles[i].rect.contains(pos))
            return int(i);
    }
    return -1;
}

QString TreemapView::tilePath(int tile) const
{
    return tile < 0 ? QString() : toQString(frame_->data->path(frame_->tiles[size_t(tile)].node));
}

QString TreemapView::tileText(int index) const
{
    if (!frame_ || index < 0 || index >= int(frame_->tiles.size()))
        return {};
    const Tile &tile = frame_->tiles[size_t(index)];
    const auto &node = frame_->data->nodes[tile.node];
    const QString name = tile.kind == Tile::Merged ? treemap::mergedText(tile) : toQString(node.name);
    QString text = tr("%1, %2", "name, size").arg(name, formatSize(tile.bytes));
    if (tile.kind != Tile::Merged && node.mtimeMs)
        text += QStringLiteral(", ") + formatDate(node.mtimeMs);
    return text;
}

uint32_t TreemapView::findNode(const treemap::Data &map, const QString &path) const
{
    const std::string want = toNative(path), &root = map.nodes.front().name;
    if (want == root)
        return 0;
    if (!want.starts_with(root))
        return UINT32_MAX;
    std::string_view rest = std::string_view(want).substr(root.size());
    uint32_t at = 0;
    for (;;) {
        while (!rest.empty() && qtx::isSeparator(rest.front()))
            rest.remove_prefix(1);
        if (rest.empty())
            return at;
        size_t length = 0;
        while (length < rest.size() && !qtx::isSeparator(rest[length]))
            ++length;
        const std::string_view name = rest.substr(0, length);
        uint32_t next = UINT32_MAX;
        for (uint32_t i = map.childStart[at]; i < map.childStart[at + 1] && next == UINT32_MAX; ++i) {
            if (map.nodes[map.children[i]].name == name)
                next = map.children[i];
        }
        if (next == UINT32_MAX)
            return next;
        at = next;
        rest.remove_prefix(length);
    }
}

QString TreemapView::selectedPath() const { return selectedPath_; }

void TreemapView::selectTile(int tile)
{
    if (tile == selected_ || (tile >= 0 && (!frame_ || tile >= int(frame_->tiles.size()))))
        return;
    update(outline(selected_));
    selected_ = tile;
    selectedMerged_ = tile >= 0 && frame_->tiles[size_t(tile)].kind == Tile::Merged;
    selectedPath_ = tilePath(tile);
    update(outline(selected_));
    if (tile >= 0)
        Q_EMIT hovered(tileText(tile));
    Q_EMIT selectionChanged(selectedPath_);
#if QT_CONFIG(accessibility)
    if (QAccessible::isActive() && hasFocus() && tile >= 0) {
        QAccessibleEvent event(this, QAccessible::Focus);
        event.setChild(tile);
        QAccessible::updateAccessibility(&event);
    }
#endif
}

std::optional<TreemapView::Item> TreemapView::selectedItem() const
{
    if (state_ != State::Map || !frame_ || stale_ || selected_ < 0)
        return {};
    const Tile &tile = frame_->tiles[size_t(selected_)];
    if (tile.kind == Tile::Merged || tile.node == 0)
        return {};
    const auto &node = frame_->data->nodes[tile.node];
    return Item{tilePath(selected_), node.attrs, node.bytes, node.mtimeMs};
}

void TreemapView::selectPath(const QString &path)
{
    if (!stale_ && frame_) {
        const uint32_t node = findNode(*frame_->data, path);
        for (size_t i = 0; node != UINT32_MAX && i < frame_->tiles.size(); ++i) {
            if (frame_->tiles[i].node == node && frame_->tiles[i].kind != Tile::Merged)
                return selectTile(int(i));
        }
    }
    selectedPath_ = path;
    selectedMerged_ = false;
}

QRect TreemapView::outline(int tile) const
{
    return tile < 0 || !frame_ ? QRect() : frame_->tiles[size_t(tile)].rect.adjusted(-2, -2, 2, 2);
}

void TreemapView::setHover(int tile)
{
    if (tile == hover_)
        return;
    if (frame_) {
        update(outline(hover_));
        update(outline(tile));
    }
    hover_ = tile;
    Q_EMIT hovered(tileText(tile));
}

void TreemapView::open(int index)
{
    if (index < 0)
        return;
    const Tile &tile = frame_->tiles[size_t(index)];
    const bool folder = tile.kind != Tile::Item || frame_->data->nodes[tile.node].attrs & qtx::kDir;
    if (tile.node == 0)
        return; // the small items of the folder that is open already
    if (folder)
        Q_EMIT openFolder(tilePath(index));
    else
        Q_EMIT openFile(tilePath(index));
}

int TreemapView::nearest(int from, int key) const
{
    const auto &tiles = frame_->tiles;
    if (from < 0) { // start at the largest item
        int best = -1;
        for (size_t i = 0; i < tiles.size(); ++i) {
            if (best < 0 || (tiles[i].kind == Tile::Item && (tiles[size_t(best)].kind != Tile::Item || tiles[i].bytes > tiles[size_t(best)].bytes)))
                best = int(i);
        }
        return best;
    }
    const bool horizontal = key == Qt::Key_Left || key == Qt::Key_Right;
    const bool forward = key == Qt::Key_Right || key == Qt::Key_Down;
    const QRect at = tiles[size_t(from)].header();
    double bestScore = INFINITY;
    int best = from;
    for (size_t i = 0; i < tiles.size(); ++i) {
        if (int(i) == from)
            continue;
        const QRect r = tiles[i].header();
        const int gap = horizontal ? (forward ? r.left() - at.right() : at.left() - r.right())
                                   : (forward ? r.top() - at.bottom() : at.top() - r.bottom());
        if (gap <= 0)
            continue;
        // Distance across counts only as far as the two do not overlap, then as a tie break.
        const int across = horizontal ? qMax(0, qMax(r.top() - at.bottom(), at.top() - r.bottom()))
                                      : qMax(0, qMax(r.left() - at.right(), at.left() - r.right()));
        const int centre = horizontal ? qAbs(r.center().y() - at.center().y()) : qAbs(r.center().x() - at.center().x());
        const double score = gap + 3.0 * across + 0.01 * centre;
        if (score < bestScore) {
            bestScore = score;
            best = int(i);
        }
    }
    return best;
}

// ---- events --------------------------------------------------------------

void TreemapView::paintEvent(QPaintEvent *event)
{
    QPainter p(this);
    const QRect area = canvas();
    p.setClipRect(event->rect() & area);
    if (state_ != State::Map || !frame_) {
        p.fillRect(area, tok(Tok::Surface));
        p.setPen(tok(Tok::Text2));
        p.setFont(Theme::instance().font(TextStyle::Body));
        p.drawText(area.adjusted(24, 0, -24, 0), Qt::AlignCenter | Qt::TextWordWrap, stateText());
        return;
    }
    if (frame_->size != area.size()) { // until the new layout is ready, a few milliseconds
        p.drawImage(area, frame_->image);
        return;
    }
    p.drawImage(QPoint(0, 0), frame_->image);
    const auto frameRect = [&p](QRect r, int width, const QColor &color) {
        for (int i = 0; i < width; ++i) {
            p.setPen(color);
            p.drawRect(r.adjusted(i, i, -i - 1, -i - 1));
        }
    };
    if (selected_ >= 0) {
        const QRect r = frame_->tiles[size_t(selected_)].rect;
        frameRect(r, 1, tok(Tok::Surface));
        frameRect(r.adjusted(1, 1, -1, -1), 3, tok(hasFocus() ? Tok::Focus : Tok::Control));
        frameRect(r.adjusted(4, 4, -4, -4), 1, tok(Tok::Surface));
    }
    if (hover_ >= 0 && hover_ != selected_)
        frameRect(frame_->tiles[size_t(hover_)].rect, 2, tok(Tok::Text));
}

void TreemapView::placeLegend()
{
    const int height = legend_->heightForWidth(width());
    legend_->setGeometry(0, this->height() - height, width(), height);
}

void TreemapView::resizeEvent(QResizeEvent *)
{
    placeLegend();
    setHover(-1);
    rebuild(false);
}

void TreemapView::showEvent(QShowEvent *)
{
    if (due_)
        refresh();
}

bool TreemapView::event(QEvent *event)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    if (event->type() == QEvent::DevicePixelRatioChange)
        rebuild(true);
#else
    if (event->type() == QEvent::ScreenChangeInternal)
        rebuild(true);
#endif
    return QWidget::event(event);
}

void TreemapView::mouseMoveEvent(QMouseEvent *event) { setHover(tileAt(event->position().toPoint())); }

void TreemapView::leaveEvent(QEvent *) { setHover(-1); }

void TreemapView::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton || event->button() == Qt::RightButton)
        selectTile(tileAt(event->position().toPoint()));
    else
        QWidget::mousePressEvent(event); // the side buttons go back and forward
}

void TreemapView::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton)
        open(tileAt(event->position().toPoint()));
}

void TreemapView::contextMenuEvent(QContextMenuEvent *event)
{
    const bool key = event->reason() == QContextMenuEvent::Keyboard;
    const int tile = key ? selected_ : tileAt(event->pos());
    const QPoint at = key && tile >= 0 ? mapToGlobal(frame_->tiles[size_t(tile)].header().center()) : event->globalPos();
    Q_EMIT contextMenuRequested(at, tile >= 0 ? tilePath(tile) : folder_);
}

void TreemapView::keyPressEvent(QKeyEvent *event)
{
    const bool ready = frame_ && state_ == State::Map && !frame_->tiles.empty();
    switch (event->key()) {
    case Qt::Key_Left:
    case Qt::Key_Right:
    case Qt::Key_Up:
    case Qt::Key_Down:
        // With modifiers they belong to the window: Alt+Left is Back.
        if (ready && !(event->modifiers() & ~Qt::KeypadModifier)) {
            selectTile(nearest(selected_, event->key()));
            return;
        }
        break;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (ready && selected_ >= 0 && !(event->modifiers() & ~Qt::KeypadModifier)) {
            open(selected_);
            return;
        }
        break;
    case Qt::Key_Escape:
        if (selected_ >= 0) {
            selectTile(-1);
            return;
        }
        break;
    default: break;
    }
    QWidget::keyPressEvent(event); // Backspace and the rest are the window's
}

void TreemapView::focusInEvent(QFocusEvent *event)
{
    QWidget::focusInEvent(event);
    update(outline(selected_));
}

void TreemapView::focusOutEvent(QFocusEvent *event)
{
    QWidget::focusOutEvent(event);
    update(outline(selected_));
}

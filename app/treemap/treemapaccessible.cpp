#include "treemap/treemapaccessible.h"

#include "treemap/treemapview.h"

#include <QAccessible>
#include <QAccessibleWidget>
#include <QHash>
#include <QPointer>

#if QT_CONFIG(accessibility)

namespace {

class TileInterface : public QAccessibleInterface {
public:
    TileInterface(TreemapView *view, int tile) : view_(view), tile_(tile) {}
    bool isValid() const override
    {
        return view_ && view_->frame() && tile_ < int(view_->frame()->tiles.size());
    }
    QObject *object() const override { return nullptr; }
    QAccessibleInterface *childAt(int, int) const override { return nullptr; }
    QAccessibleInterface *parent() const override { return QAccessible::queryAccessibleInterface(view_); }
    QAccessibleInterface *child(int) const override { return nullptr; }
    int childCount() const override { return 0; }
    int indexOfChild(const QAccessibleInterface *) const override { return -1; }
    QString text(QAccessible::Text t) const override
    {
        return isValid() && t == QAccessible::Name ? view_->tileText(tile_) : QString();
    }
    void setText(QAccessible::Text, const QString &) override {}
    QRect rect() const override
    {
        if (!isValid())
            return {};
        const QRect r = view_->frame()->tiles[size_t(tile_)].rect;
        return {view_->mapToGlobal(r.topLeft()), r.size()};
    }
    QAccessible::Role role() const override { return QAccessible::ListItem; }
    QAccessible::State state() const override
    {
        QAccessible::State s;
        if (!isValid()) {
            s.invalid = true;
            return s;
        }
        s.selectable = s.focusable = true;
        s.selected = view_->selectedTile() == tile_;
        s.focused = s.selected && view_->hasFocus();
        return s;
    }
    int tile() const { return tile_; }

private:
    QPointer<TreemapView> view_;
    int tile_;
};

class MapInterface : public QAccessibleWidget {
public:
    explicit MapInterface(TreemapView *view) : QAccessibleWidget(view, QAccessible::List), view_(view)
    {
        QObject::connect(view, &TreemapView::frameChanged, &watcher_, [this] { forget(); });
    }
    ~MapInterface() override { forget(); }

    int tiles() const { return view_ && view_->frame() ? int(view_->frame()->tiles.size()) : 0; }
    int childCount() const override { return tiles() + QAccessibleWidget::childCount(); }
    QAccessibleInterface *child(int index) const override
    {
        if (index < 0)
            return nullptr;
        if (index >= tiles())
            return QAccessibleWidget::child(index - tiles());
        const auto known = ids_.constFind(index);
        if (known != ids_.cend())
            return QAccessible::accessibleInterface(*known);
        auto *tile = new TileInterface(view_, index);
        ids_.insert(index, QAccessible::registerAccessibleInterface(tile));
        return tile;
    }
    int indexOfChild(const QAccessibleInterface *other) const override
    {
        if (const auto *tile = dynamic_cast<const TileInterface *>(other))
            return tile->tile();
        const int widget = QAccessibleWidget::indexOfChild(other);
        return widget < 0 ? -1 : tiles() + widget;
    }
    QAccessibleInterface *focusChild() const override
    {
        if (view_ && view_->hasFocus() && view_->selectedTile() >= 0)
            return child(view_->selectedTile());
        return QAccessibleWidget::focusChild();
    }
    QString text(QAccessible::Text t) const override
    {
        if (t == QAccessible::Description && view_)
            return view_->stateText();
        return QAccessibleWidget::text(t);
    }

private:
    void forget()
    {
        for (const QAccessible::Id id : std::as_const(ids_))
            QAccessible::deleteAccessibleInterface(id);
        ids_.clear();
    }
    QPointer<TreemapView> view_;
    QObject watcher_;
    mutable QHash<int, QAccessible::Id> ids_;
};

QAccessibleInterface *factory(const QString &className, QObject *object)
{
    if (className != QLatin1String("TreemapView"))
        return nullptr;
    auto *view = qobject_cast<TreemapView *>(object);
    return view ? new MapInterface(view) : nullptr;
}

} // namespace

void installTreemapAccessibility()
{
    static const bool once = [] {
        QAccessible::installFactory(factory);
        return true;
    }();
    Q_UNUSED(once);
}

#else
void installTreemapAccessibility() {}
#endif

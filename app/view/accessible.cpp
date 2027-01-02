#include "view/accessible.h"

#include "view/virtualview.h"

#include <QAccessibleWidget>
#include <QHash>
#include <QPointer>

namespace {

class Item : public QAccessibleInterface, public QAccessibleActionInterface {
public:
    Item(VirtualView *view, int index) : view_(view), index_(index) {}

    bool isValid() const override { return view_ && index_ < view_->count(); }
    QObject *object() const override { return nullptr; }
    QWindow *window() const override { return view_ ? view_->window()->windowHandle() : nullptr; }
    QAccessibleInterface *parent() const override { return QAccessible::queryAccessibleInterface(view_.data()); }
    QAccessibleInterface *child(int) const override { return nullptr; }
    int childCount() const override { return 0; }
    int indexOfChild(const QAccessibleInterface *) const override { return -1; }
    QAccessibleInterface *childAt(int, int) const override { return nullptr; }
    void setText(QAccessible::Text, const QString &) override {}
    QAccessible::Role role() const override { return view_ ? view_->accessibleItemRole() : QAccessible::ListItem; }
    QString text(QAccessible::Text t) const override
    {
        return isValid() && t == QAccessible::Name ? view_->accessibleText(index_) : QString();
    }
    QRect rect() const override
    {
        if (!isValid())
            return {};
        const QRect r = view_->viewRect(index_);
        return {view_->viewport()->mapToGlobal(r.topLeft()), r.size()};
    }
    QAccessible::State state() const override
    {
        QAccessible::State s;
        if (!isValid()) {
            s.invalid = true;
            return s;
        }
        s.focusable = s.selectable = true;
        s.selected = view_->isSelected(index_);
        s.focused = view_->hasFocus() && view_->current() == index_;
        s.offscreen = !view_->viewRect(index_).intersects(view_->viewport()->rect());
        return s;
    }
    void *interface_cast(QAccessible::InterfaceType t) override
    {
        return t == QAccessible::ActionInterface ? static_cast<QAccessibleActionInterface *>(this) : nullptr;
    }
    QStringList actionNames() const override { return {pressAction(), setFocusAction()}; }
    void doAction(const QString &name) override
    {
        if (!isValid())
            return;
        view_->setCurrent(index_);
        if (name == pressAction())
            Q_EMIT view_->activated(index_, {});
    }
    QStringList keyBindingsForAction(const QString &) const override { return {}; }

private:
    QPointer<VirtualView> view_;
    int index_;
};

class List : public QAccessibleWidget {
public:
    explicit List(VirtualView *view) : QAccessibleWidget(view, QAccessible::List) {}
    ~List() override { reset(); }

    VirtualView *view() const { return static_cast<VirtualView *>(object()); }
    int childCount() const override { return view() ? view()->count() : 0; }
    QAccessibleInterface *child(int index) const override
    {
        if (index < 0 || index >= childCount())
            return nullptr;
        if (const auto it = ids_.constFind(index); it != ids_.constEnd())
            return QAccessible::accessibleInterface(*it);
        auto *item = new Item(view(), index);
        ids_.insert(index, QAccessible::registerAccessibleInterface(item));
        return item;
    }
    int indexOfChild(const QAccessibleInterface *child) const override
    {
        return ids_.key(QAccessible::uniqueId(const_cast<QAccessibleInterface *>(child)), -1);
    }
    QAccessibleInterface *childAt(int x, int y) const override
    {
        return child(view()->indexAt(view()->viewport()->mapFromGlobal(QPoint(x, y))));
    }
    QAccessibleInterface *focusChild() const override { return view()->hasFocus() ? child(view()->current()) : nullptr; }
    void reset()
    {
        for (const QAccessible::Id id : std::as_const(ids_))
            QAccessible::deleteAccessibleInterface(id);
        ids_.clear();
    }

private:
    mutable QHash<int, QAccessible::Id> ids_;
};

QAccessibleInterface *factory(const QString &className, QObject *object)
{
    if (className == QLatin1String("VirtualView"))
        return new List(static_cast<VirtualView *>(object));
    return nullptr;
}

} // namespace

void installVirtualViewAccessibility()
{
    static const bool done = (QAccessible::installFactory(factory), true);
    Q_UNUSED(done)
}

void virtualViewReset(VirtualView *view)
{
    if (!QAccessible::isActive())
        return;
    if (auto *list = dynamic_cast<List *>(QAccessible::queryAccessibleInterface(view)))
        list->reset();
    QAccessibleEvent event(view, QAccessible::ObjectReorder);
    QAccessible::updateAccessibility(&event);
}

void virtualViewFocusMoved(VirtualView *view, int index)
{
    if (!QAccessible::isActive() || !view->hasFocus())
        return;
    QAccessibleEvent event(view, QAccessible::Focus);
    event.setChild(index);
    QAccessible::updateAccessibility(&event);
}

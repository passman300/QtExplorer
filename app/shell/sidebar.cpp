#include "shell/sidebar.h"

#include "core/utf.h"
#include "theme/icons.h"
#include "view/fileview.h"
#include "view/format.h"

#include <QDropEvent>
#include <QFileInfo>
#include <QHelpEvent>
#include <QMimeData>
#include <QPainter>
#include <QPointer>
#include <QScrollBar>
#include <QToolTip>
#include <QUrl>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace {
constexpr int kIndent = 16, kLeft = 6, kChevron = 16;
constexpr int kLeastName = 120; // with arrow and icon
constexpr const char16_t *kHeadings[] = {u"Pinned", u"Drives", u"Network"};
}

Sidebar::Sidebar(AppContext &ctx, QWidget *parent) : VirtualView(parent), ctx_(ctx), hooks_(std::make_shared<FileHooks>())
{
    setObjectName(u"sidebar"_s);
    setAccessibleName(u"Folders"_s);
    setSelecting(Selecting::One);
    setAcceptDrops(true);
    setAutoFillBackground(true); // behind the scroll bar; the palette's window colour is `chrome`
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    showFiles_ = ctx.settings.sidebarFiles;
    showHidden_ = ctx.settings.showHidden;
    const auto layout = [this] { setLayoutStrategy(std::make_unique<RowLayout>(Theme::instance().rowHeight(28))); };
    layout();
    connect(&Theme::instance(), &Theme::changed, this, layout);
    connect(&ctx, &AppContext::drivesChanged, this, &Sidebar::flatten);
    connect(this, &VirtualView::selectionChanged, this, [this] {
        if (current() >= 0)
            kept_ = {pathAt(current()), rows_[size_t(current())].kind};
    });
    connect(this, &VirtualView::activated, this, &Sidebar::open);
    connect(this, &VirtualView::middleClicked, this, [this](int row) { open(row, Qt::ControlModifier); });
    connect(this, &VirtualView::contextMenuRequested, this, [this](QPoint at, int row) {
        if (row >= 0 && !pathAt(row).isEmpty())
            Q_EMIT menuRequested(at, pathAt(row));
    });
    flatten();
}

void Sidebar::flatten()
{
    const auto [keep, keepKind] = kept_; // the folders behind rows_ may be other ones by now
    const int scroll = verticalScrollBar()->value();
    rows_.clear();
    rows_.push_back({Kind::Heading, 0, 0});
    for (qsizetype i = 0; i < ctx_.places().size(); ++i)
        rows_.push_back({Kind::Place, 0, uint32_t(i)});
    for (qsizetype i = 0; i < ctx_.settings.pins.size(); ++i)
        rows_.push_back({Kind::Pin, 0, uint32_t(i)});
    for (const bool remote : {false, true}) {
        bool heading = false;
        for (qsizetype i = 0; i < ctx_.drives().size(); ++i) {
            if (ctx_.drives()[i].remote != remote)
                continue;
            if (!std::exchange(heading, true))
                rows_.push_back({Kind::Heading, 0, remote ? 2u : 1u});
            rows_.push_back({Kind::Drive, 0, uint32_t(i)});
            if (const auto it = drives_.find(ctx_.drives()[i].root); it != drives_.end())
                addBranch(*it->second, 1);
        }
    }
    if (platform::kWindows)
        rows_.push_back({Kind::Bin});
    setCount(int(rows_.size()));
    verticalScrollBar()->setValue(scroll);
    // The home folder can be a place and a folder in the tree: stay on the one that was current.
    const auto find = [this](const QString &path, auto fits) {
        const int first = path.isEmpty() ? -1 : rowOf(path);
        for (int i = first; i >= 0 && i < int(rows_.size()); ++i) {
            if (fits(rows_[size_t(i)].kind) && pathAt(i) == path)
                return i;
        }
        return first;
    };
    int row = find(keep, [&](Kind k) { return k == keepKind; });
    // It was deleted, or its parent was closed: stay on the nearest folder above it.
    for (QString up = parentOf(keep); row < 0 && keepKind == Kind::Child && !up.isEmpty(); up = parentOf(up))
        row = find(up, [](Kind k) { return k == Kind::Drive || k == Kind::Child; });
    if (row >= 0) {
        IndexRanges one;
        one.add(row, row + 1);
        setSelection(std::move(one), row);
    }
}

void Sidebar::addBranch(const Node &node, uint16_t depth)
{
    if (!node.view)
        return;
    const auto &listing = *node.listing;
    for (uint32_t i = 0; i < node.view->rows.size(); ++i) {
        const uint32_t row = node.view->rows[i];
        const bool folder = listing.entries[row].attrs & qtx::kDir;
        if (!folder && !showFiles_)
            break; // folders come first
        rows_.push_back({Kind::Child, depth, i, const_cast<Node *>(&node)});
        if (folder && !node.open.empty()) {
            if (const auto it = node.open.find(std::string(listing.name(row))); it != node.open.end())
                addBranch(*it->second, uint16_t(depth + 1));
        }
    }
}

QString Sidebar::pathAt(int row) const
{
    if (row < 0 || row >= int(rows_.size()))
        return {};
    const Row &r = rows_[size_t(row)];
    switch (r.kind) {
    case Kind::Place: return r.index < uint32_t(ctx_.places().size()) ? ctx_.places()[r.index].path : QString();
    case Kind::Pin: return ctx_.settings.pins.value(r.index);
    case Kind::Drive: return r.index < uint32_t(ctx_.drives().size()) ? toQString(ctx_.drives()[r.index].root) : QString();
    case Kind::Child: return childOf(r.node->path, labelAt(row));
    default: return {};
    }
}

QString Sidebar::labelAt(int row) const
{
    const Row &r = rows_[size_t(row)];
    switch (r.kind) {
    case Kind::Heading: return QString::fromUtf16(kHeadings[r.index]);
    case Kind::Place: return ctx_.places()[r.index].name;
    case Kind::Pin: return fileNameOf(ctx_.settings.pins.value(r.index));
    case Kind::Drive: {
        const platform::Drive &d = ctx_.drives()[r.index];
        QString root = toQString(d.root), label = toQString(d.label);
        if (root.endsWith(u'\\'))
            root.chop(1);
        if (!platform::kWindows)
            return label.isEmpty() ? root : label;
        return label.isEmpty() ? root : u"%1 (%2)"_s.arg(label, root);
    }
    case Kind::Child: return toQString(r.node->listing->name(r.node->view->rows[r.index]));
    case Kind::Bin: return u"Recycle Bin"_s;
    }
    return {};
}

quint16 Sidebar::attrsAt(int row) const
{
    const Row &r = rows_[size_t(row)];
    return r.kind == Kind::Child ? r.node->listing->entries[r.node->view->rows[r.index]].attrs : quint16(qtx::kDir);
}

bool Sidebar::isExpandable(int row) const
{
    const Kind kind = rows_[size_t(row)].kind;
    return kind == Kind::Drive || (kind == Kind::Child && attrsAt(row) & qtx::kDir);
}

Sidebar::Node *Sidebar::nodeAt(int row) const
{
    const Row &r = rows_[size_t(row)];
    if (r.kind == Kind::Drive) {
        const auto it = drives_.find(ctx_.drives()[r.index].root);
        return it == drives_.end() ? nullptr : it->second.get();
    }
    if (r.kind != Kind::Child)
        return nullptr;
    const auto it = r.node->open.find(std::string(r.node->listing->name(r.node->view->rows[r.index])));
    return it == r.node->open.end() ? nullptr : it->second.get();
}

bool Sidebar::isExpanded(int row) const { return nodeAt(row); }

void Sidebar::setExpanded(int row, bool on)
{
    if (!isExpandable(row) || on == isExpanded(row))
        return;
    const Row r = rows_[size_t(row)];
    auto &siblings = r.kind == Kind::Drive ? drives_ : r.node->open;
    const std::string key = r.kind == Kind::Drive ? ctx_.drives()[r.index].root : std::string(r.node->listing->name(r.node->view->rows[r.index]));
    if (!on) {
        siblings.erase(key); // closes what is open below it too
        flatten();
        return;
    }
    auto node = std::make_unique<Node>();
    node->path = pathAt(row);
    Node &added = *siblings.insert_or_assign(key, std::move(node)).first->second;
    updateItem(row);
    read(added);
}

// A node's token is cancelled when the node dies, so the callbacks may use the node.
void Sidebar::read(Node &node)
{
    ctx_.jobs().run(qtx::Lane::Io, node.token.renew(),
                    [this, n = &node, path = toNative(node.path), jobs = &ctx_.jobs(), lister = ctx_.lister(), hidden = showHidden_](const qtx::CancelToken &token) {
        lister(path, token, [&](qtx::ListEvent e) {
            if (!e.last)
                return;
            const qtx::ViewPtr view = qtx::buildView(e.listing, {.showHidden = hidden}, {}, token);
            if (view)
                jobs->post(token, [this, n, view] {
                    n->listing = view->listing;
                    n->view = view;
                    flatten();
                });
        });
    });
}

void Sidebar::build(Node &node, qtx::ListingPtr listing)
{
    ctx_.jobs().run(qtx::Lane::Cpu, node.token.renew(), [this, n = &node, listing = std::move(listing), jobs = &ctx_.jobs(), hidden = showHidden_](const qtx::CancelToken &token) {
        const qtx::ViewPtr view = qtx::buildView(listing, {.showHidden = hidden}, {}, token);
        if (view)
            jobs->post(token, [this, n, view] {
                n->listing = view->listing;
                n->view = view;
                flatten();
            });
    });
}

void Sidebar::rebuildAll(Node &node)
{
    if (node.listing)
        build(node, node.listing);
    else
        read(node);
    for (auto &[name, child] : node.open)
        rebuildAll(*child);
}

void Sidebar::setShowHidden(bool on)
{
    if (on == std::exchange(showHidden_, on))
        return;
    for (auto &[root, node] : drives_)
        rebuildAll(*node);
}

void Sidebar::setShowFiles(bool on)
{
    showFiles_ = on;
    flatten();
}

void Sidebar::folderRead(const qtx::ListingPtr &listing)
{
    const auto visit = [&](const auto &self, Node &node) -> void {
        const std::string path = toNative(node.path);
        if (path == listing->path) {
            if (node.listing != listing)
                build(node, listing);
        } else if (listing->path.starts_with(path)) {
            for (auto &[name, child] : node.open)
                self(self, *child);
        }
    };
    for (auto &[root, node] : drives_)
        visit(visit, *node);
}

int Sidebar::rowOf(const QString &path) const
{
    for (int i = 0; i < int(rows_.size()); ++i) {
        const Row &r = rows_[size_t(i)];
        // Comparing the parent first avoids building a path for every row.
        if (r.kind == Kind::Child && !path.startsWith(r.node->path))
            continue;
        if (r.kind != Kind::Heading && r.kind != Kind::Bin && pathAt(i) == path)
            return i;
    }
    return -1;
}

void Sidebar::setCurrentPath(const QString &path)
{
    currentPath_ = path;
    viewport()->update();
}

bool Sidebar::isPinned(const QString &path) const { return ctx_.settings.pins.contains(path); }

void Sidebar::pin(const QString &path)
{
    if (isPinned(path) || path.isEmpty())
        return;
    ctx_.settings.pins.append(path);
    ctx_.saveSettings();
    Q_EMIT ctx_.drivesChanged(); // every window's sidebar shows the same pins
}

void Sidebar::unpin(const QString &path)
{
    if (ctx_.settings.pins.removeAll(path)) {
        ctx_.saveSettings();
        Q_EMIT ctx_.drivesChanged();
    }
}

void Sidebar::open(int row, Qt::KeyboardModifiers modifiers)
{
    if (rows_[size_t(row)].kind == Kind::Bin) {
        ctx_.jobs().run(qtx::Lane::Shell, {}, [](const qtx::CancelToken &) { platform::openRecycleBin(); });
        return;
    }
    const QString path = pathAt(row);
    if (path.isEmpty())
        return;
    if (!(attrsAt(row) & qtx::kDir))
        Q_EMIT fileRequested(path);
    else if (modifiers & Qt::ControlModifier)
        Q_EMIT folderInTabRequested(path);
    else
        Q_EMIT folderRequested(path);
}

// ---- painting ----

QRect Sidebar::chevronRect(const QRect &cell, int row) const
{
    // However deep the tree is, some of the name stays in sight.
    return {cell.x() + kLeft + qMin(rows_[size_t(row)].depth * kIndent, qMax(0, cell.width() - kLeft - kLeastName)), cell.y(), kChevron, cell.height()};
}

void Sidebar::paintBackground(QPainter &p, const Cell &cell, const ItemState &s)
{
    const Row &r = rows_[size_t(cell.index)];
    if (r.kind == Kind::Heading)
        return;
    ItemState state = s;
    // "Selected" means: this is the folder on the right.
    state.selected = !currentPath_.isEmpty() && (r.kind != Kind::Child || currentPath_.startsWith(r.node->path)) && pathAt(cell.index) == currentPath_;
    VirtualView::paintBackground(p, cell, state);
}

void Sidebar::paintItem(QPainter &p, const Cell &cell, const ItemState &)
{
    const Row &r = rows_[size_t(cell.index)];
    const QRect &c = cell.rect;
    const Theme &theme = Theme::instance();
    const QString label = labelAt(cell.index);
    if (r.kind == Kind::Heading) {
        p.setFont(theme.font(TextStyle::Label));
        p.setPen(tok(Tok::Text2));
        p.drawText(c.adjusted(12, 6, -8, 0), Qt::AlignVCenter | Qt::AlignLeft, label);
        return;
    }
    if (isExpandable(cell.index))
        paintGlyph(p, chevronRect(c, cell.index), isExpanded(cell.index) ? Glyph::ChevronDown : Glyph::ChevronRight, tok(Tok::Text2), 12);

    Glyph glyph = Glyph::Folder;
    QColor color = tok(Tok::Folder);
    const quint16 attrs = attrsAt(cell.index);
    if (r.kind == Kind::Place)
        glyph = Glyph(ctx_.places()[r.index].glyph), color = tok(Tok::Text2);
    else if (r.kind == Kind::Drive)
        glyph = ctx_.drives()[r.index].remote ? Glyph::Network : Glyph::Drive, color = tok(Tok::Text2);
    else if (r.kind == Kind::Bin)
        glyph = Glyph::Bin, color = tok(Tok::Text2);
    else if (!(attrs & qtx::kDir)) {
        const FileIcon icon = fileIcon(extensionOf(label), attrs);
        glyph = icon.glyph;
        color = tok(icon.color);
    }
    const bool hidden = attrs & qtx::kHidden;
    const int x = chevronRect(c, cell.index).right() + 3;
    if (hidden)
        p.setOpacity(0.6);
    paintGlyph(p, {x, c.y(), 16, c.height()}, glyph, color, 16);
    p.setOpacity(1);

    int right = c.right() - 8;
    if (r.kind == Kind::Drive) {
        const platform::Drive &d = ctx_.drives()[r.index];
        const bool low = d.state == platform::Drive::Ready && d.total && d.free * 10 < d.total;
        const QString note = d.state == platform::Drive::Absent ? u"Not connected"_s
            : d.state != platform::Drive::Ready || !d.total     ? QString()
            : low                                               ? u"Low: %1 free"_s.arg(formatSize(d.free))
                                                                : u"%1 free"_s.arg(formatSize(d.free));
        p.setFont(theme.font(TextStyle::Small));
        int w = p.fontMetrics().horizontalAdvance(note);
        const int name = QFontMetrics(theme.font(TextStyle::Body)).horizontalAdvance(label);
        if (right - w - 8 - (x + 22) <= name)
            w = 0; // the name matters more; the line below still shows how full it is
        p.setPen(tok(low ? Tok::Danger : Tok::Text2));
        if (w) {
            p.drawText(QRect(right - w, c.y(), w + 1, c.height()), Qt::AlignVCenter, note);
            right -= w + 8;
        }
        if (d.state == platform::Drive::Ready && d.total) {
            const int from = x + 22, full = c.right() - 8 - from;
            p.fillRect(from, c.bottom() - 2, full, 2, tok(Tok::Line));
            p.fillRect(from, c.bottom() - 2, int(double(full) * double(d.total - d.free) / double(d.total)), 2, tok(low ? Tok::Danger : Tok::Measure));
        }
    }
    p.setFont(theme.font(TextStyle::Body));
    p.setPen(tok(hidden ? Tok::Text2 : Tok::Text));
    const QRect text(x + 22, c.y(), qMax(0, right - x - 22), c.height());
    p.drawText(text, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine, p.fontMetrics().elidedText(label, Qt::ElideRight, text.width()));
}

QString Sidebar::accessibleText(int row) const
{
    QString text = labelAt(row);
    if (isExpandable(row))
        text += isExpanded(row) ? u", expanded"_s : u", collapsed"_s;
    return text;
}

int Sidebar::findPrefix(const QString &typed, int from) const
{
    for (int n = 0; n < count(); ++n) {
        const int i = (from + n) % count();
        if (rows_[size_t(i)].kind != Kind::Heading && labelAt(i).startsWith(typed, Qt::CaseInsensitive))
            return i;
    }
    return -1;
}

// ---- input ----

void Sidebar::mousePressEvent(QMouseEvent *e)
{
    const QPoint pos = e->position().toPoint();
    const int row = indexAt(pos);
    pressedChevron_ = false;
    if (row >= 0 && rows_[size_t(row)].kind == Kind::Heading)
        return;
    if (e->button() == Qt::LeftButton && row >= 0 && isExpandable(row) && pos.x() <= chevronRect(viewRect(row), row).right()) {
        pressedChevron_ = true;
        setExpanded(row, !isExpanded(row));
        return;
    }
    VirtualView::mousePressEvent(e);
}

void Sidebar::mouseReleaseEvent(QMouseEvent *e)
{
    VirtualView::mouseReleaseEvent(e);
    const int row = indexAt(e->position().toPoint());
    if (e->button() == Qt::LeftButton && !std::exchange(pressedChevron_, false) && row >= 0 && row == current() && rows_[size_t(row)].kind != Kind::Heading)
        open(row, e->modifiers());
}

void Sidebar::mouseDoubleClickEvent(QMouseEvent *e)
{
    const int row = indexAt(e->position().toPoint());
    if (e->button() == Qt::LeftButton && row >= 0 && isExpandable(row))
        setExpanded(row, !isExpanded(row));
    pressedChevron_ = true; // the second release must not open it again
}

void Sidebar::keyPressEvent(QKeyEvent *e)
{
    const int row = current();
    if (row >= 0 && !(e->modifiers() & (Qt::AltModifier | Qt::ControlModifier))) {
        if (e->key() == Qt::Key_Right) {
            if (isExpandable(row) && !isExpanded(row))
                setExpanded(row, true);
            else if (isExpanded(row) && row + 1 < count() && rows_[size_t(row) + 1].depth > rows_[size_t(row)].depth)
                setCurrent(row + 1);
            return;
        }
        if (e->key() == Qt::Key_Left) {
            if (isExpanded(row))
                return setExpanded(row, false);
            for (int i = row - 1; i >= 0 && rows_[size_t(row)].depth > 0; --i) {
                if (rows_[size_t(i)].depth < rows_[size_t(row)].depth)
                    return setCurrent(i);
            }
            return;
        }
    }
    VirtualView::keyPressEvent(e);
    // Headings cannot be chosen.
    const bool up = e->key() == Qt::Key_Up || e->key() == Qt::Key_PageUp;
    if (const int at = current(); at >= 0 && rows_[size_t(at)].kind == Kind::Heading)
        setCurrent(up && at > 0 ? at - 1 : at + 1);
}

// With the keyboard one lands on a row: the last one, or the folder that is open.
void Sidebar::focusInEvent(QFocusEvent *e)
{
    if (current() < 0 && e->reason() != Qt::MouseFocusReason) {
        int row = currentPath_.isEmpty() ? -1 : rowOf(currentPath_);
        for (int i = 0; row < 0 && i < count(); ++i) {
            if (rows_[size_t(i)].kind != Kind::Heading)
                row = i;
        }
        if (row >= 0)
            setCurrent(row);
    }
    VirtualView::focusInEvent(e);
}

bool Sidebar::viewportEvent(QEvent *e)
{
    if (e->type() == QEvent::ToolTip) {
        const auto *help = static_cast<QHelpEvent *>(e);
        const int row = indexAt(help->pos());
        const QString path = pathAt(row);
        if (path.isEmpty())
            QToolTip::hideText();
        else
            QToolTip::showText(help->globalPos(), path.toHtmlEscaped(), viewport(), viewRect(row));
        return true;
    }
    return VirtualView::viewportEvent(e);
}

// Onto a folder: move or copy there, if the window has file operations. Onto the Pinned
// heading or the empty space: pin.
void Sidebar::updateDrag(QDropEvent *e)
{
    const int row = indexAt(e->position().toPoint());
    const bool pins = row < 0 || rows_[size_t(row)].kind == Kind::Heading;
    Qt::DropAction action = Qt::IgnoreAction;
    if (pins && !dragged_.isEmpty())
        action = e->possibleActions() & Qt::LinkAction ? Qt::LinkAction : Qt::CopyAction;
    else if (!pins && hooks_->mimeFor && attrsAt(row) & qtx::kDir)
        action = FileView::dropAction(*e, dragged_, pathAt(row), *hooks_);
    setDropTarget(action == Qt::IgnoreAction ? -1 : pins ? 0 : row);
    if (action == Qt::IgnoreAction)
        return e->ignore();
    QToolTip::showText(viewport()->mapToGlobal(e->position().toPoint()), pins ? u"Pin to sidebar"_s : FileView::dropText(action, pathAt(row)), viewport());
    e->setDropAction(action);
    e->accept();
}

void Sidebar::dragEnterEvent(QDragEnterEvent *e)
{
    dragged_ = DraggedFiles(*e->mimeData());
    updateDrag(e);
    if (!dragged_.isEmpty())
        e->accept();
}

void Sidebar::dragMoveEvent(QDragMoveEvent *e)
{
    autoScroll(e->position().toPoint());
    updateDrag(e);
}

void Sidebar::dragLeaveEvent(QDragLeaveEvent *)
{
    dragged_ = {};
    setDropTarget(-1);
}

void Sidebar::dropEvent(QDropEvent *e)
{
    updateDrag(e);
    dragged_ = {};
    const int target = dropTarget();
    setDropTarget(-1);
    QToolTip::hideText();
    if (target < 0 || !e->isAccepted())
        return;
    if (rows_[size_t(target)].kind != Kind::Heading) {
        const Qt::DropAction action = e->dropAction();
        if (action == Qt::MoveAction)
            e->setDropAction(Qt::TargetMoveAction); // the source must not delete what moves later
        Q_EMIT dropRequested(e->mimeData(), action, pathAt(target));
        return;
    }
    QStringList paths;
    for (const QUrl &url : e->mimeData()->urls())
        paths.append(localPathOf(url));
    e->setDropAction(Qt::CopyAction); // nothing leaves the source
    ctx_.jobs().run(qtx::Lane::Io, {}, [me = QPointer(this), paths, jobs = &ctx_.jobs()](const qtx::CancelToken &token) {
        QStringList folders;
        for (const QString &path : paths) {
            if (!path.isEmpty() && QFileInfo(path).isDir())
                folders.append(path);
        }
        jobs->post(token, [me, folders] {
            for (const QString &folder : folders) {
                if (me)
                    me->pin(folder);
            }
        });
    });
}

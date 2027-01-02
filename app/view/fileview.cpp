#include "view/fileview.h"

#include "core/os.h"
#include "core/utf.h"
#include "theme/icons.h"
#include "view/format.h"

#include <QDropEvent>
#include <QHelpEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMimeData>
#include <QPainter>
#include <QScrollBar>
#include <QTextLayout>
#include <QToolTip>
#include <QUrl>

#include <algorithm>

using namespace Qt::StringLiterals;
using qtx::SortKey;

namespace {

constexpr int kPad = 12, kIcon = 16, kGap = 8, kTextX = kPad + kIcon + kGap;
constexpr int kListWidth = 240, kMeasureMax = 80;
constexpr size_t kTextSlots = 1024; // more than fits on one screen

void prepare(QStaticText &target, const QString &text, const QFont &font)
{
    target.setTextFormat(Qt::PlainText);
    target.setPerformanceHint(QStaticText::AggressiveCaching);
    target.setText(text);
    target.prepare({}, font);
}

} // namespace

FileView::FileView(QWidget *parent) : VirtualView(parent), header_(new ColumnHeader(this)), hooks_(std::make_shared<FileHooks>()), text_(kTextSlots)
{
    setAccessibleName(u"Files"_s);
    connect(header_, &ColumnHeader::sortRequested, this, &FileView::sortRequested);
    connect(header_, &ColumnHeader::fitRequested, this, &FileView::fitColumn);
    connect(header_, &ColumnHeader::columnsChanged, this, [this](const Columns &c) {
        setColumns(c);
        Q_EMIT columnsChanged(c);
    });
    thumbnailTimer_.setSingleShot(true);
    thumbnailTimer_.setInterval(0);
    connect(&thumbnailTimer_, &QTimer::timeout, this, &FileView::requestThumbnails);
    connect(this, &VirtualView::visibleRangeChanged, &thumbnailTimer_, qOverload<>(&QTimer::start));
    connect(&Theme::instance(), &Theme::changed, this, &FileView::applyLayout);
    applyLayout();
}

int FileView::gridSize() const
{
    return mode_ == Mode::GridSmall ? 64 : mode_ == Mode::GridMedium ? 96 : mode_ == Mode::GridLarge ? 160 : 0;
}

void FileView::setMode(Mode mode)
{
    if (mode == mode_)
        return;
    closeEditor();
    mode_ = mode;
    applyLayout();
    if (current() >= 0)
        scrollTo(current());
    thumbnailTimer_.start();
}

void FileView::applyLayout()
{
    const Theme &theme = Theme::instance();
    forgetText();
    const bool details = mode_ == Mode::Details;
    setViewportMargins(0, details ? header_->sizeHint().height() : 0, 0, 0);
    header_->setVisible(details);
    if (details) {
        setLayoutStrategy(std::make_unique<RowLayout>(theme.rowHeight(26)));
    } else if (mode_ == Mode::List) {
        setLayoutStrategy(std::make_unique<TileLayout>(QSize(kListWidth, theme.rowHeight(24)), 0, TileLayout::Scroll::Across));
    } else {
        const int lines = QFontMetrics(theme.font(TextStyle::Body)).height() * 2;
        setLayoutStrategy(std::make_unique<TileLayout>(QSize(gridSize() + 24, gridSize() + qMax(48, lines + 14)), 4, TileLayout::Scroll::Down));
    }
}

void FileView::setColumns(const Columns &c)
{
    columns_ = c;
    header_->setColumns(c);
    viewport()->update();
}

void FileView::setHooks(std::shared_ptr<const FileHooks> hooks)
{
    hooks_ = std::move(hooks);
    viewport()->update();
}

void FileView::setMeasuring(bool on)
{
    if (on == std::exchange(measuring_, on))
        return;
    forgetText();
    viewport()->update();
}

void FileView::showFolder(const FolderSnapshot &next, bool newFolder)
{
    const FolderSnapshot before = std::exchange(shown_, next);
    const int total = int(next.view->rows.size());
    header_->setSpec(next.view->spec);
    forgetText();
    paintedPending_ = true;

    const bool mapped = !newFolder && next.moved && before.view && next.from == before.view;
    if (!mapped) {
        closeEditor();
        setCount(total);
        verticalScrollBar()->setValue(0);
        horizontalScrollBar()->setValue(0);
        thumbnailTimer_.start();
        return;
    }
    const auto moved = [&](int index) {
        if (index < 0 || size_t(index) >= next.moved->size())
            return -1;
        const uint32_t to = (*next.moved)[size_t(index)];
        return to == UINT32_MAX ? -1 : int(to);
    };
    // The first visible item that still exists stays where it is on screen.
    const auto [first, last] = visibleRange();
    int anchor = -1, anchorY = 0;
    for (int i = first; i < last && anchor < 0 && first > 0; ++i) {
        if ((anchor = moved(i)) >= 0)
            anchorY = viewRect(i).top();
    }
    IndexRanges selection;
    if (this->selection().count() > total / 16) {
        std::vector<bool> chosen(size_t(total), false);
        this->selection().forEach([&](int i) {
            if (const int to = moved(i); to >= 0)
                chosen[size_t(to)] = true;
        });
        for (int i = 0; i < total; ++i) {
            if (chosen[size_t(i)])
                selection.add(i, i + 1);
        }
    } else {
        std::vector<int> to;
        this->selection().forEach([&](int i) {
            if (const int t = moved(i); t >= 0)
                to.push_back(t);
        });
        std::ranges::sort(to);
        for (const int t : to)
            selection.add(t, t + 1);
    }
    int current = moved(this->current());
    if (current < 0 && this->current() >= 0) // it was deleted: stay in the neighbourhood
        current = qMin(this->current(), total - 1);
    const int editing = moved(editing_);
    const QSize scroll(horizontalScrollBar()->value(), verticalScrollBar()->value());
    setCount(total);
    if (mode_ == Mode::List)
        horizontalScrollBar()->setValue(scroll.width());
    else if (anchor >= 0)
        verticalScrollBar()->setValue(verticalScrollBar()->value() + viewRect(anchor).top() - anchorY);
    else
        verticalScrollBar()->setValue(scroll.height());
    setSelection(std::move(selection), current);
    if (editor_ && editing >= 0) {
        editing_ = editing;
        placeEditor();
    } else {
        closeEditor();
    }
    thumbnailTimer_.start();
}

void FileView::clear()
{
    closeEditor();
    shown_ = {};
    forgetText();
    setCount(0);
}

QString FileView::folder() const { return shown_.view ? toQString(shown_.view->listing->path) : QString(); }
QString FileView::nameAt(int index) const { return toQString(shown_.view->listing->name(rowAt(index))); }
QString FileView::pathAt(int index) const { return childOf(folder(), nameAt(index)); }
const qtx::Entry &FileView::entryAt(int index) const { return shown_.view->listing->entries[rowAt(index)]; }

QStringList FileView::selectedPaths() const
{
    QStringList out;
    out.reserve(selection().count());
    const QString prefix = childOf(folder(), u"x"_s).chopped(1);
    selection().forEach([&](int i) {
        const std::string_view name = shown_.view->listing->name(rowAt(i));
        QString path;
        path.reserve(prefix.size() + qsizetype(name.size()));
        path.append(prefix);
        // Most names are ASCII, and there may be 100,000 of them.
        if (std::ranges::all_of(name, [](char c) { return static_cast<unsigned char>(c) < 128; }))
            path.append(QLatin1String(name.data(), qsizetype(name.size())));
        else
            path.append(toQString(name));
        out.append(std::move(path));
    });
    return out;
}

int FileView::indexOfName(const QString &name) const
{
    if (!shown_.view)
        return -1;
    const std::string wanted = toNative(name);
    const auto &rows = shown_.view->rows;
    const auto it = std::ranges::find_if(rows, [&](uint32_t row) { return shown_.view->listing->name(row) == wanted; });
    return it == rows.end() ? -1 : int(it - rows.begin());
}

int FileView::findPrefix(const QString &typed, int from) const
{
    if (!shown_.view)
        return -1;
    const std::string prefix = qtx::foldCase(toNative(typed));
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; };
    const qtx::DirListing &listing = *shown_.view->listing;
    const int total = count();
    for (int n = 0; n < total; ++n) {
        const int i = (from + n) % total;
        const std::string_view name = listing.name(rowAt(i));
        if (name.empty())
            continue;
        // Folding is slow, and an ASCII first letter rules most names out without it.
        const bool ascii = uint8_t(name[0]) < 0x80;
        if (ascii != (uint8_t(prefix[0]) < 0x80) || (ascii && lower(name[0]) != prefix[0]))
            continue;
        if (qtx::foldCase(name.substr(0, prefix.size() * 2 + 4)).starts_with(prefix))
            return i;
    }
    return -1;
}

// ---- painting ----

void FileView::forgetText()
{
    for (RowText &t : text_)
        t.index = -1;
}

FileView::RowText &FileView::textFor(int index, int nameWidth)
{
    RowText &t = text_[size_t(index) % kTextSlots];
    if (t.index == index && t.nameWidth == nameWidth)
        return t;
    const QFont &body = Theme::instance().font(TextStyle::Body), &small = Theme::instance().font(TextStyle::Small);
    const QFontMetricsF fm(body);
    const QString name = nameAt(index);
    t.nameWidth = nameWidth;
    if (gridSize()) {
        // Two centred lines: break the first at a sensible place, elide the second.
        QString first = name, second;
        QTextLayout layout(name, body);
        QTextOption option;
        option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        layout.setTextOption(option);
        layout.beginLayout();
        QTextLine line = layout.createLine();
        line.setLineWidth(nameWidth);
        const int length = line.textLength();
        layout.endLayout();
        if (length < name.size()) {
            first = name.left(length).trimmed();
            second = elideName(name.mid(length), fm, nameWidth);
        }
        prepare(t.name, first, body);
        prepare(t.name2, second, body);
        t.index = index;
        return t;
    }
    prepare(t.name, elideName(name, fm, nameWidth), body);
    if (mode_ == Mode::Details && t.index != index) {
        const qtx::Entry &e = entryAt(index);
        prepare(t.date, formatDate(shown_.view->spec.key == SortKey::Created ? e.ctimeMs : e.mtimeMs, today_), small);
        prepare(t.type, typeText(extensionOf(name), e.attrs, shown_.isMount(rowAt(index))), small);
        const uint64_t size = shown_.sizeOf(rowAt(index));
        prepare(t.size, size != qtx::kUnknownSize ? formatSize(size) : measuring_ ? u"…"_s : QString(), small);
    }
    t.index = index;
    return t;
}

void FileView::paintEvent(QPaintEvent *event)
{
    if (const QDate today = QDate::currentDate(); today != today_) {
        today_ = today;
        forgetText();
    }
    VirtualView::paintEvent(event);
    if (paintedPending_) {
        paintedPending_ = false;
        QMetaObject::invokeMethod(this, &FileView::folderPainted, Qt::QueuedConnection);
    }
}

void FileView::paintIcon(QPainter &p, const QRect &r, int index, double opacity) const
{
    const qtx::Entry &e = entryAt(index);
    const int grid = gridSize();
    if (opacity < 1)
        p.setOpacity(opacity);
    const QPixmap *thumbnail = nullptr;
    if (grid && hooks_->thumbnail && !(e.attrs & qtx::kDir))
        thumbnail = hooks_->thumbnail({pathAt(index), e.mtimeMs, e.size, e.attrs, grid});
    if (thumbnail && !thumbnail->isNull()) {
        const QSizeF size = thumbnail->deviceIndependentSize().scaled(r.size(), Qt::KeepAspectRatio);
        const QSize fit = (size.width() < thumbnail->deviceIndependentSize().width() ? size : thumbnail->deviceIndependentSize()).toSize();
        const QRect at(r.center() - QPoint(fit.width() / 2, fit.height() / 2), fit);
        p.drawPixmap(at, *thumbnail);
    } else {
        const std::string_view name = shown_.view->listing->name(rowAt(index));
        const size_t dot = name.rfind('.');
        const QString extension = dot == std::string_view::npos || dot == 0 || name.size() - dot > 12 ? QString() : toQString(name.substr(dot + 1));
        const FileIcon icon = fileIcon(extension, e.attrs);
        paintGlyph(p, r, icon.glyph, tok(icon.color), grid ? grid * 5 / 8 : kIcon);
    }
    if (e.attrs & (qtx::kReparse | qtx::kReadOnly) && (e.attrs & qtx::kReparse || !(e.attrs & qtx::kDir))) {
        const int mark = grid ? 16 : 8;
        const QRect icon = grid ? QRect(r.center() - QPoint(grid * 5 / 16, grid * 5 / 16), QSize(grid * 5 / 8, grid * 5 / 8)) : r;
        paintGlyph(p, {icon.left() - (grid ? 0 : 2), icon.bottom() + 1 - mark, mark, mark},
                   e.attrs & qtx::kReparse ? Glyph::LinkMark : Glyph::LockMark, tok(Tok::Text2), mark);
    }
    if (opacity < 1)
        p.setOpacity(1);
}

void FileView::paintItem(QPainter &p, const Cell &cell, const ItemState &)
{
    if (!shown_.view || cell.index >= int(shown_.view->rows.size()))
        return;
    const QRect &r = cell.rect;
    const Theme &theme = Theme::instance();
    const qtx::Entry &e = entryAt(cell.index);
    const bool cut = hooks_->isCut && hooks_->isCut(pathAt(cell.index));
    const bool hidden = e.attrs & qtx::kHidden;
    const double opacity = cut ? 0.5 : hidden ? 0.6 : 1;
    const bool editing = editor_ && editing_ == cell.index;

    QFont body = theme.font(TextStyle::Body);
    if (cut)
        body.setItalic(true);
    p.setFont(body);
    p.setPen(tok(cut || hidden ? Tok::Text2 : Tok::Text));

    if (const int grid = gridSize()) {
        paintIcon(p, {r.x() + (r.width() - grid) / 2, r.y() + 6, grid, grid}, cell.index, opacity);
        if (editing)
            return;
        const int width = r.width() - 8;
        const RowText &t = textFor(cell.index, width);
        const auto line = [&](const QStaticText &text, int y) {
            p.drawStaticText(QPointF(r.x() + (r.width() - qMin(text.size().width(), double(width))) / 2, y), text);
        };
        const int y = r.y() + grid + 9;
        line(t.name, y);
        if (!t.name2.text().isEmpty())
            line(t.name2, y + QFontMetrics(theme.font(TextStyle::Body)).height());
        return;
    }

    const bool details = mode_ == Mode::Details;
    paintIcon(p, {r.x() + kPad, r.y() + (r.height() - kIcon) / 2, kIcon, kIcon}, cell.index, opacity);
    const int right = details ? columns_.place(r.width()).name.right() - 8 : r.width() - 8;
    const RowText &t = textFor(cell.index, right - kTextX);
    if (!editing)
        p.drawStaticText(QPointF(r.x() + kTextX, r.y() + int((r.height() - t.name.size().height()) / 2)), t.name);
    if (details)
        paintDetails(p, r, cell.index, t, cut || hidden);
}

void FileView::paintDetails(QPainter &p, const QRect &r, int index, const RowText &t, bool)
{
    const Columns::Placed at = columns_.place(r.width());
    p.setFont(Theme::instance().font(TextStyle::Small));
    p.setPen(tok(Tok::Text2));
    const int y = r.y() + int((r.height() - t.type.size().height()) / 2);
    const auto cell = [&](const QRect &column, const QStaticText &text) {
        if (column.isNull())
            return;
        const int room = column.width() - 12;
        if (text.size().width() > room) {
            p.drawText(QRect(column.left() + 8, r.y(), room, r.height()), Qt::AlignVCenter | Qt::AlignLeft,
                       p.fontMetrics().elidedText(text.text(), Qt::ElideRight, room));
        } else {
            p.drawStaticText(column.left() + 8, y, text);
        }
    };
    cell(at.date, t.date);
    cell(at.type, t.type);

    const uint64_t size = shown_.sizeOf(rowAt(index));
    if (size != qtx::kUnknownSize || measuring_)
        p.drawStaticText(QPointF(at.size.right() + 1 - t.size.size().width(), y), t.size);
    if (size != qtx::kUnknownSize && size > 0 && shown_.largest > 0) {
        const int most = qMin(kMeasureMax, at.size.width() - 8);
        const int width = int(double(most) * double(size) / double(shown_.largest) + 0.5);
        if (width >= 2) // less looks like dirt
            p.fillRect(at.size.right() + 1 - width, r.bottom() - 4, width, 2, tok(Tok::Measure));
    }
}

void FileView::requestThumbnails()
{
    if (!hooks_->wantThumbnails || !shown_.view)
        return;
    QVector<ThumbnailRequest> wanted;
    if (const int grid = gridSize()) {
        const auto [first, last] = visibleRange();
        for (int i = first; i < last; ++i) {
            const qtx::Entry &e = entryAt(i);
            if (!(e.attrs & qtx::kDir))
                wanted.append({pathAt(i), e.mtimeMs, e.size, e.attrs, grid});
        }
    }
    hooks_->wantThumbnails(wanted);
}

void FileView::fitColumn(SortKey key)
{
    if (!shown_.view)
        return;
    const QFontMetrics small(Theme::instance().font(TextStyle::Small));
    int width = small.horizontalAdvance(key == SortKey::Size ? u"Size"_s : key == SortKey::Type ? u"Type"_s : u"Date modified"_s) + 24;
    const auto [first, last] = visibleRange();
    for (int i = first; i < last; ++i) {
        const RowText &t = textFor(i, columns_.place(viewport()->width()).name.right() - 8 - kTextX);
        const QStaticText &text = key == SortKey::Size ? t.size : key == SortKey::Type ? t.type : t.date;
        width = qMax(width, int(text.size().width()) + 1);
    }
    (key == SortKey::Size ? columns_.size : key == SortKey::Type ? columns_.type : columns_.date) = width + 16;
    setColumns(columns_);
    Q_EMIT columnsChanged(columns_);
}

void FileView::resizeEvent(QResizeEvent *e)
{
    VirtualView::resizeEvent(e);
    header_->setGeometry(0, 0, viewport()->width(), header_->sizeHint().height());
    placeEditor();
}

bool FileView::viewportEvent(QEvent *e)
{
    if (e->type() == QEvent::ToolTip) {
        const auto *help = static_cast<QHelpEvent *>(e);
        const int index = indexAt(help->pos());
        if (index >= 0 && !editor_) {
            const QString name = nameAt(index);
            const RowText &t = text_[size_t(index) % kTextSlots];
            const bool whole = t.index == index && t.name.text().size() + t.name2.text().size() >= name.size() && !t.name.text().contains(u'…') && !t.name2.text().contains(u'…');
            if (!whole) {
                QToolTip::showText(help->globalPos(), name.toHtmlEscaped(), viewport(), viewRect(index));
                return true;
            }
        }
        QToolTip::hideText();
        return true;
    }
    return VirtualView::viewportEvent(e);
}

QString FileView::accessibleText(int index) const
{
    const QString name = nameAt(index);
    const qtx::Entry &e = entryAt(index);
    QStringList parts{name, typeText(extensionOf(name), e.attrs, shown_.isMount(rowAt(index)))};
    if (const uint64_t size = shown_.sizeOf(rowAt(index)); size != qtx::kUnknownSize)
        parts.append(formatSize(size));
    if (e.mtimeMs)
        parts.append(formatDate(e.mtimeMs, QDate::currentDate()));
    return parts.join(u", "_s);
}

// ---- rename ----

QRect FileView::nameRect(int index) const
{
    const QRect r = viewRect(index);
    const int height = QFontMetrics(Theme::instance().font(TextStyle::Body)).height() + 8;
    if (const int grid = gridSize())
        return {r.x(), r.y() + grid + 6, r.width(), height};
    const int right = mode_ == Mode::Details ? columns_.place(r.width()).name.right() : r.width() - 2;
    return {r.x() + kTextX - 6, r.y() + (r.height() - height) / 2, right - kTextX + 6, height};
}

void FileView::beginRename(int index)
{
    if (index < 0 || index >= count())
        return;
    setCurrent(index);
    openEditor(index, nameAt(index), {});
}

void FileView::openEditor(int index, const QString &text, const QString &error)
{
    closeEditor();
    editing_ = index;
    scrollTo(index);
    editor_ = new QLineEdit(text, viewport());
    editor_->setFont(Theme::instance().font(TextStyle::Body));
    editor_->setAccessibleName(u"New name"_s);
    editor_->setTextMargins(1, 0, 1, 0);
    editor_->installEventFilter(this);
    placeEditor();
    editor_->show();
    editor_->setFocus(Qt::OtherFocusReason);
    const bool isFolder = entryAt(index).attrs & qtx::kDir;
    const qsizetype extension = isFolder ? 0 : extensionOf(text).size();
    editor_->setSelection(0, int(extension ? text.size() - extension - 1 : text.size()));
    connect(editor_, &QLineEdit::textEdited, this, [this](const QString &now) {
        showEditorError(hooks_->nameError && !now.isEmpty() ? hooks_->nameError(now) : QString());
    });
    showEditorError(error);
    updateItem(index);
}

void FileView::placeEditor()
{
    if (!editor_)
        return;
    QRect r = nameRect(editing_);
    if (gridSize()) { // a tile is narrow, the editor may be wider
        const int width = qMin(viewport()->width() - 8, qMax(r.width(), 200));
        r = {qBound(4, r.center().x() - width / 2, viewport()->width() - width - 4), r.y(), width, r.height()};
    }
    editor_->setGeometry(r);
    if (editorError_ && editorError_->isVisible())
        showEditorError(editorError_->text());
}

void FileView::showEditorError(const QString &text)
{
    if (!editorError_) {
        editorError_ = new QLabel(viewport());
        editorError_->setTextFormat(Qt::PlainText);
        editorError_->setFont(Theme::instance().font(TextStyle::Small));
        editorError_->setAutoFillBackground(true);
        editorError_->setBackgroundRole(QPalette::Window); // not the viewport's, which would hide the colours below
        editorError_->setForegroundRole(QPalette::WindowText);
        editorError_->setMargin(5);
        editorError_->setFrameStyle(int(QFrame::Box) | int(QFrame::Plain)); // in the colour of the text
    }
    if (text.isEmpty() || !editor_)
        return editorError_->hide();
    QPalette colors = editorError_->palette();
    colors.setColor(QPalette::Window, tok(Tok::DangerBg));
    colors.setColor(QPalette::WindowText, tok(Tok::Danger));
    editorError_->setPalette(colors);
    editorError_->setText(text);
    editorError_->adjustSize();
    const QRect at = editor_->geometry();
    const int x = qBound(0, at.x(), qMax(0, viewport()->width() - editorError_->width()));
    const int below = at.bottom() + 1;
    editorError_->move(x, below + editorError_->height() > viewport()->height() ? at.top() - 1 - editorError_->height() : below);
    editorError_->show();
    editorError_->raise();
}

void FileView::closeEditor()
{
    if (!editor_)
        return;
    QLineEdit *editor = editor_;
    editor_ = nullptr;
    const bool focused = editor->hasFocus();
    editor->removeEventFilter(this);
    editor->hide();
    editor->deleteLater();
    if (editorError_)
        editorError_->hide();
    updateItem(std::exchange(editing_, -1));
    if (focused)
        setFocus(Qt::OtherFocusReason);
}

void FileView::commitRename()
{
    if (!editor_)
        return;
    const QString path = pathAt(editing_), before = nameAt(editing_), after = editor_->text();
    if (after == before)
        return closeEditor();
    if (hooks_->nameError) {
        if (const QString error = hooks_->nameError(after); !error.isEmpty())
            return showEditorError(error);
    }
    closeEditor();
    asked_ = {path, after};
    Q_EMIT renameRequested(path, after); // the receiver asks about a changed extension
}

void FileView::showRenameError(const QString &path, const QString &reason)
{
    if (parentOf(path) != folder())
        return;
    if (const int index = indexOfName(fileNameOf(path)); index >= 0) {
        setCurrent(index);
        openEditor(index, asked_.first == path ? asked_.second : nameAt(index), reason);
    }
}

bool FileView::eventFilter(QObject *watched, QEvent *e)
{
    if (watched == editor_) {
        if (e->type() == QEvent::ShortcutOverride && static_cast<QKeyEvent *>(e)->key() == Qt::Key_Escape) {
            e->accept();
            return true;
        }
        if (e->type() == QEvent::KeyPress) {
            const int key = static_cast<QKeyEvent *>(e)->key();
            if (key == Qt::Key_Escape) {
                closeEditor();
                return true;
            }
            if (key == Qt::Key_Return || key == Qt::Key_Enter) { // the list must not see it: it would open the item
                commitRename();
                return true;
            }
            if (key == Qt::Key_Tab || key == Qt::Key_Backtab) { // rename the next one
                const int next = editing_ + (key == Qt::Key_Tab ? 1 : -1);
                commitRename();
                if (!editor_ && next >= 0 && next < count())
                    beginRename(next);
                return true;
            }
        }
        if (e->type() == QEvent::FocusOut && static_cast<QFocusEvent *>(e)->reason() != Qt::PopupFocusReason) {
            // Leaving the field applies a valid name and drops an invalid one.
            const QString now = editor_->text();
            if (now.isEmpty() || (hooks_->nameError && !hooks_->nameError(now).isEmpty()))
                closeEditor();
            else
                QMetaObject::invokeMethod(this, &FileView::commitRename, Qt::QueuedConnection);
        }
    }
    return VirtualView::eventFilter(watched, e);
}

// ---- drag and drop ----

bool FileView::startsDrag(int index, QPoint pos) const
{
    if (gridSize())
        return true;
    // Beside the name, a drag draws a marquee.
    const QRect r = viewRect(index);
    const RowText &t = text_[size_t(index) % kTextSlots];
    const int width = t.index == index ? int(t.name.size().width()) : r.width() / 3;
    return pos.x() < r.x() + kTextX + width + 8;
}

void FileView::beginDrag(int index)
{
    if (!hooks_->mimeFor || index < 0)
        return;
    Q_EMIT dragRequested(isSelected(index) ? selectedPaths() : QStringList(pathAt(index)));
}

DraggedFiles::DraggedFiles(const QMimeData &mime)
{
    if (!mime.hasUrls())
        return;
    for (const QUrl &url : mime.urls()) {
        const QString path = localPathOf(url);
        if (path.isEmpty()) {
            foreign_ = true;
            continue;
        }
        if (first_.isEmpty())
            first_ = path;
        paths_.insert(path);
        parents_.insert(parentOf(path));
    }
}

bool DraggedFiles::canGoTo(const QString &dest, Qt::DropAction action) const
{
    if (foreign_ || (action == Qt::MoveAction && parents_.contains(dest)))
        return false;
    for (QString up = dest; !up.isEmpty(); up = parentOf(up)) {
        if (paths_.contains(up))
            return false;
    }
    return true;
}

Qt::DropAction FileView::dropAction(const QDropEvent &e, const DraggedFiles &files, const QString &dest, const FileHooks &hooks)
{
    if (files.isEmpty() || dest.isEmpty())
        return Qt::IgnoreAction;
    Qt::DropAction action = Qt::CopyAction;
    const auto modifiers = e.modifiers();
    if (modifiers & Qt::ShiftModifier)
        action = Qt::MoveAction;
    else if (!(modifiers & Qt::ControlModifier) && hooks.sameVolume)
        action = hooks.sameVolume(files.first(), dest) ? Qt::MoveAction : Qt::CopyAction;
    if (!(e.possibleActions() & action))
        action = e.possibleActions() & Qt::CopyAction ? Qt::CopyAction : Qt::IgnoreAction;
    return files.canGoTo(dest, action) ? action : Qt::IgnoreAction;
}

QString FileView::dropText(Qt::DropAction action, const QString &dest)
{
    return (action == Qt::MoveAction ? u"Move to %1"_s : u"Copy to %1"_s).arg(fileNameOf(dest));
}

QString FileView::dropFolder(QPoint pos) const
{
    const int index = indexAt(pos);
    return index >= 0 && entryAt(index).attrs & qtx::kDir ? pathAt(index) : folder();
}

void FileView::updateDrag(QDropEvent *e)
{
    const QPoint pos = e->position().toPoint();
    const QString dest = dropFolder(pos);
    const Qt::DropAction action = dropAction(*e, dragged_, dest, *hooks_);
    if (action == Qt::IgnoreAction) {
        endDrag();
        e->ignore();
        return;
    }
    e->setDropAction(action);
    e->accept();
    setDropTarget(dest == folder() ? -1 : indexAt(pos));
    if (!dropTag_) {
        dropTag_ = new QLabel(viewport());
        dropTag_->setTextFormat(Qt::PlainText);
        dropTag_->setAutoFillBackground(true);
        dropTag_->setBackgroundRole(QPalette::Window);
        dropTag_->setForegroundRole(QPalette::WindowText);
        dropTag_->setMargin(5);
        dropTag_->setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    QPalette colors = dropTag_->palette();
    colors.setColor(QPalette::Window, tok(Tok::Accent));
    colors.setColor(QPalette::WindowText, tok(Tok::OnAccent));
    dropTag_->setPalette(colors);
    dropTag_->setText(dropText(action, dest));
    dropTag_->adjustSize();
    // Below the picture that hangs at the pointer; where there is no room, above the pointer.
    QPoint at = pos + QPoint(kDragOffset, kDragOffset + kDragPicture + 4);
    if (at.y() + dropTag_->height() > viewport()->height())
        at.setY(pos.y() - dropTag_->height() - 6);
    dropTag_->move(qBound(0, at.x(), qMax(0, viewport()->width() - dropTag_->width())), at.y());
    dropTag_->show();
}

void FileView::endDrag()
{
    setDropTarget(-1);
    if (dropTag_)
        dropTag_->hide();
}

void FileView::dragEnterEvent(QDragEnterEvent *e)
{
    // Accept the enter itself, or no moves arrive; each move then decides for its place.
    dragged_ = DraggedFiles(*e->mimeData());
    updateDrag(e);
    if (!dragged_.isEmpty())
        e->accept();
}

void FileView::dragMoveEvent(QDragMoveEvent *e)
{
    autoScroll(e->position().toPoint());
    updateDrag(e);
}

void FileView::dragLeaveEvent(QDragLeaveEvent *)
{
    dragged_ = {};
    endDrag();
}

void FileView::dropEvent(QDropEvent *e)
{
    const QString dest = dropFolder(e->position().toPoint());
    const Qt::DropAction action = dropAction(*e, dragged_, dest, *hooks_);
    dragged_ = {};
    endDrag();
    if (action == Qt::IgnoreAction)
        return e->ignore();
    // The files move later, on a worker. After a plain move the source would delete them now.
    e->setDropAction(action == Qt::MoveAction ? Qt::TargetMoveAction : action);
    e->accept();
    Q_EMIT dropRequested(e->mimeData(), action, dest);
}

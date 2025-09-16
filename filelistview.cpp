#include "filelistview.h"
#include <QMouseEvent>
#include <QKeyEvent>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QContextMenuEvent>
#include <QMenu>
#include <QFileInfo>
#include <QDir>
#include <QMimeData>
#include <QUrl>
#include <QApplication>
#include <QStyledItemDelegate>
#include <QPainter>
#include <QDateTime>
#include <QFileIconProvider>
#include "chunkedfilemodel.h"

// Custom delegate: name on the first line, type / size / date on the second.
// Everything comes from model roles, so painting never touches the disk.
class FileItemDelegate : public QStyledItemDelegate {
public:
    explicit FileItemDelegate(QObject *parent = nullptr) : QStyledItemDelegate(parent) {}

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        painter->save();
        QRect rect = option.rect;
        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        opt.text = "";
        opt.icon = QIcon();
        opt.widget->style()->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

        QIcon icon = qvariant_cast<QIcon>(index.data(Qt::DecorationRole));
        QSize iconSize(32, 32);
        QRect iconRect(rect.left() + 4, rect.top() + (rect.height() - iconSize.height()) / 2,
                       iconSize.width(), iconSize.height());
        icon.paint(painter, iconRect, Qt::AlignCenter);

        int x = iconRect.right() + 8;
        int w = rect.width() - (x - rect.left()) - 8;
        QRect nameRect(x, rect.top() + 4, w, rect.height() / 2 - 4);
        QRect metaRect(x, rect.top() + rect.height() / 2, w, rect.height() / 2 - 6);

        QFont nameFont = option.font;
        nameFont.setBold(true);
        painter->setFont(nameFont);
        painter->setPen(option.palette.color(QPalette::Text));
        painter->drawText(nameRect, Qt::AlignLeft | Qt::AlignVCenter,
                          elideText(painter, index.data(Qt::DisplayRole).toString(), w));

        QFont metaFont = option.font;
        metaFont.setPointSize(metaFont.pointSize() - 1);
        painter->setFont(metaFont);
        painter->setPen(option.palette.color(QPalette::Mid));

        const bool isDir = index.data(ChunkedFileModel::IsDirRole).toBool();
        QStringList parts;
        parts << index.data(ChunkedFileModel::TypeRole).toString();
        if (!isDir)
            parts << humanReadableSize(index.data(ChunkedFileModel::SizeRole).toLongLong());
        const QDateTime mod = index.data(ChunkedFileModel::ModifiedRole).toDateTime();
        if (mod.isValid())
            parts << QLocale().toString(mod, QLocale::ShortFormat);
        painter->drawText(metaRect, Qt::AlignLeft | Qt::AlignVCenter,
                          elideText(painter, parts.join("  •  "), w));
        painter->restore();
    }

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        Q_UNUSED(index);
        return QSize(option.rect.width(), 48);
    }

private:
    static QString humanReadableSize(qint64 bytes) {
        if (bytes < 1024) return QString::number(bytes) + " B";
        static const char *sizes[] = {"KB", "MB", "GB", "TB"};
        double v = bytes / 1024.0;
        int i = 0;
        while (v >= 1024.0 && i < 3) { v /= 1024.0; ++i; }
        return QString::asprintf("%.1f %s", v, sizes[i]);
    }
    static QString elideText(QPainter *painter, const QString &text, int width) {
        return QFontMetrics(painter->font()).elidedText(text, Qt::ElideRight, width);
    }
};

FileListView::FileListView(QWidget *parent)
    : QListView(parent)
    , m_model(nullptr)
    , m_viewMode(IconView)
    , m_currentPath("")
{
    setupView();
}

void FileListView::setupView()
{
    // Basic setup
    setViewMode(QListView::IconMode);
    setResizeMode(QListView::Adjust);
    setGridSize(QSize(100, 100));
    setMovement(QListView::Static);
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setSelectionRectVisible(true);

    // Enable drag and drop
    setDragEnabled(true);
    setAcceptDrops(true);
    setDropIndicatorShown(true);
    setDragDropMode(QAbstractItemView::DragDrop);

    // Visual improvements
    setAlternatingRowColors(true);
    setUniformItemSizes(false);
    setWordWrap(true);

    // Context menu
    setContextMenuPolicy(Qt::CustomContextMenu);
}

void FileListView::setChunkedModel(ChunkedFileModel *model)
{
    if (m_model != model) {
        m_model = model;
        setModel(model);
        setItemDelegate(new FileItemDelegate(this));
    }
}

void FileListView::setCurrentDirectory(const QString &path)
{
    if (m_model && m_currentPath != path) {
        m_currentPath = path;
        m_model->setDirectory(path);
        emit directoryChanged(path);
    }
}

QString FileListView::currentDirectory() const
{
    return m_currentPath;
}

void FileListView::setCurrentViewMode(ViewMode mode)
{
    if (m_viewMode != mode) {
        m_viewMode = mode;
        updateViewMode();
    }
}

FileListView::ViewMode FileListView::currentViewMode() const
{
    return m_viewMode;
}

void FileListView::updateViewMode()
{
    switch (m_viewMode) {
    case IconView:
    setViewMode(QListView::IconMode);
    setGridSize(QSize(100, 100));
    setIconSize(QSize(64, 64));
    setUniformItemSizes(false);
    setFlow(QListView::LeftToRight);
    setSpacing(10);
        break;

    case ListView:
    setViewMode(QListView::ListMode);
    setGridSize(QSize());
    setIconSize(QSize(16, 16));
    setUniformItemSizes(true);
    setFlow(QListView::TopToBottom);
    setSpacing(4);
        break;

    case DetailView:
        // For detail view, we might need to switch to QTreeView
        // For now, use list mode with smaller items
    setViewMode(QListView::ListMode);
    setGridSize(QSize(200, 20));
    setIconSize(QSize(16, 16));
    setUniformItemSizes(true);
    setFlow(QListView::TopToBottom);
    setSpacing(2);
        break;
    }
}

QStringList FileListView::selectedFilePaths() const
{
    QStringList paths;
    if (!m_model) return paths;

    QModelIndexList selected = selectionModel()->selectedIndexes();
    for (const QModelIndex &index : selected) {
        paths << m_model->pathAt(index);
    }

    return paths;
}

bool FileListView::hasSelection() const
{
    return selectionModel() && selectionModel()->hasSelection();
}

void FileListView::navigateUp()
{
    if (m_currentPath.isEmpty()) return;

    QDir currentDir(m_currentPath);
    if (currentDir.cdUp()) {
        setCurrentDirectory(currentDir.absolutePath());
    }
}

void FileListView::navigateToPath(const QString &path)
{
    setCurrentDirectory(path);
}

void FileListView::refresh()
{
    if (m_model) {
        m_model->refresh();
    }
}

void FileListView::mouseDoubleClickEvent(QMouseEvent *event)
{
    QModelIndex index = indexAt(event->pos());
    // Opening is handled through activated() in MainWindow.
    QListView::mouseDoubleClickEvent(event);
}

void FileListView::keyPressEvent(QKeyEvent *event)
{
    switch (event->key()) {
    case Qt::Key_Return:
    case Qt::Key_Enter: {
        QModelIndex index = currentIndex();
        if (index.isValid())
            emit activated(index);
        break;
    }

    case Qt::Key_Backspace: {
        navigateUp();
        break;
    }

    case Qt::Key_F5: {
        refresh();
        break;
    }

    default:
        QListView::keyPressEvent(event);
    }
}

void FileListView::dragEnterEvent(QDragEnterEvent *event)
{
    if (event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    } else {
        event->ignore();
    }
}

void FileListView::dragMoveEvent(QDragMoveEvent *event)
{
    if (event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    } else {
        event->ignore();
    }
}

void FileListView::dropEvent(QDropEvent *event)
{
    if (event->mimeData()->hasUrls()) {
        // TODO: Implement file move/copy operations
        // For now, just accept the drop
        event->acceptProposedAction();
    }
}

void FileListView::contextMenuEvent(QContextMenuEvent *event)
{
    createContextMenu(event->pos());
}

void FileListView::createContextMenu(const QPoint &position)
{
    QModelIndex index = indexAt(position);

    QMenu contextMenu(this);

    if (index.isValid()) {
        // File/folder specific actions
        contextMenu.addAction("Open", [this, index]() {
            // TODO: Implement open action
        });

        contextMenu.addSeparator();

        contextMenu.addAction("Copy", [this]() {
            // TODO: Implement copy
        });

        contextMenu.addAction("Cut", [this]() {
            // TODO: Implement cut
        });

        contextMenu.addSeparator();

        contextMenu.addAction("Delete", [this]() {
            // TODO: Implement delete
        });

        contextMenu.addAction("Rename", [this]() {
            // TODO: Implement rename
        });

        contextMenu.addSeparator();

        contextMenu.addAction("Properties", [this, index]() {
            // TODO: Show properties dialog
        });
    } else {
        // Empty space actions
        contextMenu.addAction("New Folder", [this]() {
            // TODO: Implement new folder
        });

        contextMenu.addSeparator();

        contextMenu.addAction("Paste", [this]() {
            // TODO: Implement paste
        });

        contextMenu.addSeparator();

        contextMenu.addAction("Refresh", [this]() {
            refresh();
        });
    }

    contextMenu.exec(mapToGlobal(position));
}

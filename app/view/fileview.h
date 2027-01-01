#pragma once

#include "view/columnheader.h"
#include "view/filehooks.h"
#include "view/foldersnapshot.h"
#include "view/virtualview.h"

#include <QDate>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QSet>
#include <QStaticText>
#include <QTimer>

// The files of a drag, read once when it enters: there may be very many, and every mouse
// move asks about them.
class DraggedFiles {
public:
    DraggedFiles() = default;
    explicit DraggedFiles(const QMimeData &);
    bool isEmpty() const { return first_.isEmpty(); }
    const QString &first() const { return first_; }
    bool canGoTo(const QString &destDir, Qt::DropAction) const; // not into itself, nor to where it is

private:
    QString first_;
    QSet<QString> paths_, parents_;
    bool foreign_ = false; // something that is not a local file
};

// The contents of one folder as details, a list or a grid.
class FileView : public VirtualView {
    Q_OBJECT
public:
    enum class Mode : uint8_t { Details, List, GridSmall, GridMedium, GridLarge };

    explicit FileView(QWidget *parent = nullptr);

    Mode mode() const { return mode_; }
    void setMode(Mode);
    void setColumns(const Columns &);
    const Columns &columns() const { return columns_; }
    void setHooks(std::shared_ptr<const FileHooks>); // never null
    void setMeasuring(bool);                         // folders without a size show an ellipsis

    // A snapshot of the same folder keeps selection, current item and scroll position.
    void showFolder(const FolderSnapshot &, bool newFolder);
    void clear();
    const FolderSnapshot &snapshot() const { return shown_; }

    QString folder() const; // of what is shown, also while another folder is loading
    QString nameAt(int index) const;
    QString pathAt(int index) const;
    const qtx::Entry &entryAt(int index) const;
    QStringList selectedPaths() const;
    int indexOfName(const QString &) const; // -1 = not shown

    void beginRename(int index);
    bool isRenaming() const { return editor_; }
    // Opens the editor again with the name that did not work.
    void showRenameError(const QString &path, const QString &reason);
    void thumbnailsChanged() { viewport()->update(); }

    QString accessibleText(int index) const override;

    // Alt text for a drop: what happens and the folder it happens to. Shared with the sidebar.
    static Qt::DropAction dropAction(const QDropEvent &, const DraggedFiles &, const QString &destDir, const FileHooks &);
    static QString dropText(Qt::DropAction, const QString &destDir);
    static constexpr int kDragPicture = 32, kDragOffset = 12; // what hangs at the pointer, and how far from it

Q_SIGNALS:
    void sortRequested(qtx::SortKey);
    void columnsChanged(const Columns &);
    void renameRequested(const QString &path, const QString &newName);
    void dragRequested(const QStringList &paths);
    void dropRequested(const QMimeData *, Qt::DropAction, const QString &destDir); // needs setAcceptDrops(true)
    void folderPainted(); // once after each showFolder(), when its rows are on screen

protected:
    void paintItem(QPainter &, const Cell &, const ItemState &) override;
    void paintEvent(QPaintEvent *) override;
    int findPrefix(const QString &typed, int from) const override;
    bool startsDrag(int index, QPoint) const override;
    void beginDrag(int index) override;
    bool viewportEvent(QEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    bool eventFilter(QObject *, QEvent *) override;
    void dragEnterEvent(QDragEnterEvent *) override;
    void dragMoveEvent(QDragMoveEvent *) override;
    void dragLeaveEvent(QDragLeaveEvent *) override;
    void dropEvent(QDropEvent *) override;

private:
    struct RowText { // laid out text of one item, reused while it stays on screen
        int index = -1;
        int nameWidth = 0;
        QStaticText name, name2, date, type, size;
    };
    uint32_t rowAt(int index) const { return shown_.view->rows[size_t(index)]; }
    int gridSize() const;
    void applyLayout();
    void forgetText();
    RowText &textFor(int index, int nameWidth);
    void paintDetails(QPainter &, const QRect &, int index, const RowText &, bool faded);
    void paintIcon(QPainter &, const QRect &, int index, double opacity) const;
    void requestThumbnails();
    void fitColumn(qtx::SortKey);
    QRect nameRect(int index) const; // viewport coordinates
    void openEditor(int index, const QString &text, const QString &error);
    void commitRename();
    void closeEditor();
    void placeEditor();
    void showEditorError(const QString &);
    QString dropFolder(QPoint) const;
    void updateDrag(QDropEvent *);
    void endDrag();

    Mode mode_ = Mode::Details;
    Columns columns_;
    ColumnHeader *header_;
    std::shared_ptr<const FileHooks> hooks_;
    FolderSnapshot shown_;
    bool measuring_ = false, paintedPending_ = false;
    QDate today_;
    std::vector<RowText> text_;
    QTimer thumbnailTimer_;

    QPointer<QLineEdit> editor_;
    QLabel *editorError_ = nullptr, *dropTag_ = nullptr;
    std::pair<QString, QString> asked_; // path and new name of the last rename, in case it fails
    DraggedFiles dragged_;
    int editing_ = -1;
};

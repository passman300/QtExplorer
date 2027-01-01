#pragma once

#include "listing/dirview.h"
#include "shell/appcontext.h"
#include "shell/scoped.h"
#include "view/fileview.h"

#include <map>

// Pinned folders, drives with their folder trees, and network drives, as one flat list.
// Subfolders are read on a worker when their parent is opened.
class Sidebar : public VirtualView {
    Q_OBJECT
public:
    Sidebar(AppContext &, QWidget *parent = nullptr);

    void setHooks(std::shared_ptr<const FileHooks> hooks) { hooks_ = std::move(hooks); }
    void setCurrentPath(const QString &);
    void setShowHidden(bool);
    void setShowFiles(bool);
    // A folder that was read elsewhere: an open branch for it follows.
    void folderRead(const qtx::ListingPtr &);

    bool isPinned(const QString &path) const;
    void pin(const QString &path);
    void unpin(const QString &path);

    QString pathAt(int row) const; // empty for headings
    bool isExpandable(int row) const;
    bool isExpanded(int row) const;
    void setExpanded(int row, bool);
    int rowOf(const QString &path) const; // -1 = not shown
    QString accessibleText(int index) const override;
    QAccessible::Role accessibleItemRole() const override { return QAccessible::TreeItem; }

Q_SIGNALS:
    void folderRequested(const QString &path);
    void folderInTabRequested(const QString &path);
    void fileRequested(const QString &path);
    void menuRequested(QPoint global, const QString &path);
    void dropRequested(const QMimeData *, Qt::DropAction, const QString &destDir);

protected:
    void paintItem(QPainter &, const Cell &, const ItemState &) override;
    void paintBackground(QPainter &, const Cell &, const ItemState &) override;
    int findPrefix(const QString &typed, int from) const override;
    Tok background() const override { return Tok::Chrome; }
    void mousePressEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    bool viewportEvent(QEvent *) override;
    void dragEnterEvent(QDragEnterEvent *) override;
    void dragMoveEvent(QDragMoveEvent *) override;
    void dragLeaveEvent(QDragLeaveEvent *) override;
    void dropEvent(QDropEvent *) override;
    void focusInEvent(QFocusEvent *) override;

private:
    enum class Kind : uint8_t { Heading, Place, Pin, Drive, Child, Bin };
    struct Node { // an open folder
        QString path;
        qtx::ListingPtr listing;
        qtx::ViewPtr view; // null while it is being read
        std::map<std::string, std::unique_ptr<Node>> open;
        ScopedToken token;
    };
    struct Row {
        Kind kind;
        uint16_t depth = 0;
        uint32_t index = 0; // place, pin, drive, heading or position in node->view
        Node *node = nullptr; // Child: the folder it is in
    };
    void flatten();
    void addBranch(const Node &, uint16_t depth);
    Node *nodeAt(int row) const; // the open folder behind a row, or null
    void read(Node &);
    void build(Node &, qtx::ListingPtr);
    void rebuildAll(Node &);
    QString labelAt(int row) const;
    quint16 attrsAt(int row) const;
    void open(int row, Qt::KeyboardModifiers);
    QRect chevronRect(const QRect &cell, int row) const;
    void updateDrag(QDropEvent *);

    AppContext &ctx_;
    std::shared_ptr<const FileHooks> hooks_;
    std::vector<Row> rows_;
    std::map<std::string, std::unique_ptr<Node>> drives_; // open drives by root
    QString currentPath_;
    DraggedFiles dragged_;
    std::pair<QString, Kind> kept_{{}, Kind::Heading}; // the current row; the rows cannot tell once a folder has changed
    bool showHidden_ = false, showFiles_ = false, pressedChevron_ = false;
};

#pragma once

#include "shell/appcontext.h"
#include "shell/commands.h"
#include "view/filehooks.h"
#include "view/fileview.h"

#include <QMainWindow>

class AddressBar;
class FlatButton;
class FolderPage;
class LoadingBar;
class QHBoxLayout;
class QLineEdit;
class QMenu;
class QShortcut;
class QSplitter;
class QStackedWidget;
class QVBoxLayout;
class Sidebar;
class StatusBar;
class TabStrip;

struct FileItem {
    QString path;
    quint16 attrs; // qtx::Attr bits
    quint64 size;
    qint64 mtimeMs;
};

// The window. Other modules plug in through setFileHooks, the set...Widget functions,
// commands() and the signals; see `extend`.
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    // Called for every new window before it is filled. main() sets it to attach the modules.
    static std::function<void(MainWindow &)> extend;

    explicit MainWindow(AppContext &, QWidget *parent = nullptr);
    ~MainWindow() override;

    AppContext &context() { return ctx_; }
    CommandRegistry &commands() { return *commands_; }

    void openPath(const QString &path, const QString &select = {}); // in the current tab
    void openInNewTab(const QString &path, bool activate = false);
    void restoreTabs(); // of the last session, or the home folder

    // ---- what is shown ----
    FolderPage &page() const;
    FileView &view() const;
    QString currentFolder() const; // of the files on screen
    int selectionCount() const;
    QStringList selectedPaths() const;
    QVector<FileItem> selectedItems(int most) const; // the first `most`
    Sidebar &sidebar() const { return *sidebar_; }
    AddressBar &addressBar() const { return *address_; }
    QLineEdit &filterField() const { return *filter_; }
    TabStrip &tabStrip() const { return *tabs_; }
    StatusBar &status() const { return *status_; }

    // ---- places for other modules ----
    void setFileHooks(const FileHooks &);      // may be called again
    void setDropsEnabled(bool);                // connect dropRequested first
    void setPreviewWidget(QWidget *);          // adds the `preview` command
    void setMapWidget(QWidget *);              // adds the `map` command
    void addBottomStrip(QWidget *);            // above the status bar; the strip hides itself
    void showMessage(const QString &text, const QString &action = {}, std::function<void()> run = {});
    void setStatusHint(const QString &text);   // such as what is under the pointer in the map
    // Selects an item that exists or is about to; `rename` opens its editor.
    void reveal(const QString &path, bool rename = false);
    void renameFailed(const QString &path, const QString &reason);
    void showItemMenu(QPoint global, const QString &path); // for a path that is not in the list
    bool isMapShown() const;
    bool isPreviewShown() const;
    void thumbnailsChanged();

Q_SIGNALS:
    void selectionChanged();                    // coalesced; also after another folder opened
    void folderChanged(const QString &path);    // the tab went to another folder, or another tab is active
    void folderContentChanged();                // the files on screen were read again
    void mapVisibleChanged(bool);
    void previewVisibleChanged(bool);
    void renameRequested(const QString &path, const QString &newName);
    void dropRequested(const QMimeData *, Qt::DropAction, const QString &destDir);

protected:
    void closeEvent(QCloseEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void changeEvent(QEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void showEvent(QShowEvent *) override;
    bool focusNextPrevChild(bool next) override;

private:
    struct Closed {
        QString path;
        int index;
    };
    void buildUi();
    void registerCommands();
    void registerViewCommands();
    void showCommands();
    void bindShortcuts();
    void fillCommandRow();
    void syncCommandRow();
    FolderPage *addPage(int at, const QString &path, bool later);
    void setCurrentPage(int index);
    void closeTab(int index);
    void retitle();
    void connectPage(FolderPage *);
    FolderPage *pageAt(int index) const;

    void activateItem(int index, Qt::KeyboardModifiers);
    void openSelection(bool inTabs);
    void openFile(const QString &path);
    void openFiles(const QStringList &paths);
    void setMode(FileView::Mode);
    void stepMode(int by);
    void sortBy(qtx::SortKey);
    void setShowHidden(bool);
    void setSidebarShown(bool);
    bool sidebarShown() const;
    void layoutSidebar();
    void setPreviewShown(bool);
    void setMapShown(bool);
    void applyFilter(const QString &);
    void focusFilter();
    void moveRegion(bool next);
    void showShortcuts();

    void fillMenu(QMenu *, std::initializer_list<QAnyStringView> ids) const;
    QAction *addTo(QMenu *, const Command &) const;
    void showFileMenu(QPoint global, bool onItem);
    void fillSortMenu(QMenu *) const;
    void fillViewMenu(QMenu *) const;

    void selectionMoved();
    void updateSummary();
    void updateIndexState();
    void updateAddress();
    void syncSession();

    AppContext &ctx_;
    CommandRegistry *commands_;
    std::shared_ptr<FileHooks> hooks_ = std::make_shared<FileHooks>();
    bool drops_ = false;

    TabStrip *tabs_;
    QWidget *addressRow_, *commandRow_, *body_;
    QHBoxLayout *commandLayout_;
    AddressBar *address_;
    QLineEdit *filter_;
    FlatButton *filterButton_;
    LoadingBar *loading_;
    QSplitter *splitter_;
    Sidebar *sidebar_;
    QStackedWidget *content_, *pages_;
    QWidget *map_ = nullptr, *preview_ = nullptr;
    QVBoxLayout *strips_;
    StatusBar *status_;
    QVector<QShortcut *> shortcuts_;
    QVector<FlatButton *> rowButtons_;

    QVector<FolderPage *> order_; // pages in tab order
    QVector<Closed> closed_;
    bool sidebarOver_ = false, filterOpen_ = false, selectionPending_ = false;
};

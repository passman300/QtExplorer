#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QSplitter>
#include <QLineEdit>
#include <QLabel>
#include <QProgressBar>
#include <QMenuBar>
#include <QMenu>
#include <QToolBar>
#include <QAction>
#include <QActionGroup>
#include <QWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QString>

// Forward declarations for our custom classes
class FileSystemModel;
class DirectoryTreeView;
class FileListView;
class ChunkedFileModel;
class PreviewPanel;
class TreemapWidget;
class QTabWidget;
class Indexer;
struct IndexStats;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(const QString &mftDrive = QString(), QWidget *parent = nullptr);
    ~MainWindow();

private:
    // Setup methods
    void setupUI();
    void createMenus();
    void createToolBars();
    void createStatusBar();
    void setupComponents();
    void connectSignals();

    // Helper methods
    void navigateToPath(const QString &path);
    void updateStatus(const QString &message = QString());
    void updateAddressBar(const QString &path);
    void showTreemapForCurrentPath();
    void startIndexing(const QString &root, bool preferMft);

    // UI components - Main layout
    QSplitter *m_centralSplitter;
    QWidget *m_leftPanel;
    QWidget *m_rightPanel;

    // Custom views and models
    FileSystemModel *m_fileSystemModel;
    ChunkedFileModel *m_listModel;
    DirectoryTreeView *m_directoryTree;
    FileListView *m_fileList;
    PreviewPanel *m_preview;
    TreemapWidget *m_treemap;
    QTabWidget *m_tabs;

    // UI controls
    QLineEdit *m_addressBar;
    QLabel *m_statusLabel;
    QProgressBar *m_progressBar;

    // Menus and toolbars
    QMenu *m_fileMenu;
    QMenu *m_editMenu;
    QMenu *m_viewMenu;
    QMenu *m_indexMenu;
    QToolBar *m_mainToolBar;

    // Actions
    QAction *m_newFolderAction;
    QAction *m_copyAction;
    QAction *m_cutAction;
    QAction *m_pasteAction;
    QAction *m_deleteAction;
    QAction *m_renameAction;
    QAction *m_refreshAction;
    QAction *m_backAction;
    QAction *m_forwardAction;
    QAction *m_upAction;
    QAction *m_homeAction;
    QAction *m_iconViewAction;
    QAction *m_listViewAction;
    QAction *m_showHiddenAction;
    QAction *m_previewAction;

    // Application state
    QString m_currentPath;
    Indexer *m_indexer;
    QString m_indexRoot;

private slots:
    void onRescanTriggered();
    void onFastIndexTriggered();
    void onClearCacheTriggered();
    void onUpActionTriggered();
    void onNewFolderActionTriggered();
    void onRefreshActionTriggered();
};

#endif // MAINWINDOW_H

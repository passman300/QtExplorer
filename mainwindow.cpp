#include "mainwindow.h"
#include "filesystemmodel.h"
#include "directorytreeview.h"
#include "filelistview.h"
#include "indexer.h"
#include "previewpanel.h"
#include "treemapwidget.h"

#include <QTabWidget>
#include "chunkedfilemodel.h"
#include "elevation.h"
#include "metadatacache.h"

#include <QMessageBox>
#include <QTimer>

#include <QApplication>
#include <QStandardPaths>
#include <QDir>
#include <QStatusBar>
#include <QMenuBar>
#include <QDesktopServices>
#include <QUrl>

MainWindow::MainWindow(const QString &mftDrive, QWidget *parent)
    : QMainWindow(parent)
    , m_centralSplitter(nullptr)
    , m_leftPanel(nullptr)
    , m_rightPanel(nullptr)
    , m_fileSystemModel(nullptr)
    , m_listModel(nullptr)
    , m_directoryTree(nullptr)
    , m_fileList(nullptr)
    , m_preview(nullptr)
    , m_treemap(nullptr)
    , m_tabs(nullptr)
    , m_addressBar(nullptr)
    , m_statusLabel(nullptr)
    , m_progressBar(nullptr)
    , m_fileMenu(nullptr)
    , m_editMenu(nullptr)
    , m_viewMenu(nullptr)
    , m_indexMenu(nullptr)
    , m_mainToolBar(nullptr)
    , m_newFolderAction(nullptr)
    , m_copyAction(nullptr)
    , m_cutAction(nullptr)
    , m_pasteAction(nullptr)
    , m_deleteAction(nullptr)
    , m_renameAction(nullptr)
    , m_refreshAction(nullptr)
    , m_backAction(nullptr)
    , m_forwardAction(nullptr)
    , m_upAction(nullptr)
    , m_homeAction(nullptr)
    , m_iconViewAction(nullptr)
    , m_listViewAction(nullptr)
    , m_showHiddenAction(nullptr)
    , m_previewAction(nullptr)
    , m_currentPath("")
    , m_indexer(new Indexer(this))
{
    setupUI();
    createMenus();
    createToolBars();
    createStatusBar();
    setupComponents();
    connectSignals();

    // Set initial window properties
    setWindowTitle("Qt File Explorer");
    setMinimumSize(800, 600);
    resize(1200, 800);

    // Navigate to home directory initially
    navigateToPath(QStandardPaths::writableLocation(QStandardPaths::HomeLocation));

    // Launched elevated by 'Fast Index (MFT)': index that drive straight away.
    // Otherwise index the home folder; the cache makes repeat launches instant.
    if (!mftDrive.isEmpty())
        QTimer::singleShot(0, this, [this, mftDrive] { startIndexing(mftDrive + "/", true); });
    else
        QTimer::singleShot(0, this, [this] {
            startIndexing(QStandardPaths::writableLocation(QStandardPaths::HomeLocation), false);
        });
}

MainWindow::~MainWindow()
{
    // Qt handles cleanup of child widgets automatically
}

void MainWindow::setupUI()
{
    // Create central splitter
    m_centralSplitter = new QSplitter(Qt::Horizontal, this);
    setCentralWidget(m_centralSplitter);

    // Create left panel (directory tree)
    m_leftPanel = new QWidget();
    QVBoxLayout *leftLayout = new QVBoxLayout(m_leftPanel);
    leftLayout->setContentsMargins(5, 5, 5, 5);
    leftLayout->setSpacing(5);

    QLabel *treeLabel = new QLabel("Directories");
    treeLabel->setStyleSheet("font-weight: bold; padding: 5px;");
    leftLayout->addWidget(treeLabel);

    // Directory tree will be created in setupComponents()

    // Create right panel (file list)
    m_rightPanel = new QWidget();
    QVBoxLayout *rightLayout = new QVBoxLayout(m_rightPanel);
    rightLayout->setContentsMargins(5, 5, 5, 5);
    rightLayout->setSpacing(5);

    // Address bar
    QHBoxLayout *addressLayout = new QHBoxLayout();
    addressLayout->setSpacing(5);

    QLabel *addressLabel = new QLabel("Location:");
    m_addressBar = new QLineEdit();
    m_addressBar->setReadOnly(true);
    // m_addressBar->setStyleSheet("QLineEdit { background-color: #f8f8f8; }");

    addressLayout->addWidget(addressLabel);
    addressLayout->addWidget(m_addressBar);
    rightLayout->addLayout(addressLayout);

    // File list will be created in setupComponents()

    // Add panels to splitter
    m_centralSplitter->addWidget(m_leftPanel);
    m_centralSplitter->addWidget(m_rightPanel);

    m_preview = new PreviewPanel();
    m_preview->setMinimumWidth(240);
    m_centralSplitter->addWidget(m_preview);

    // Set splitter proportions (tree, list, preview)
    m_centralSplitter->setSizes(QList<int>{250, 600, 350});
    m_centralSplitter->setStretchFactor(0, 0);
    m_centralSplitter->setStretchFactor(1, 1);
    m_centralSplitter->setStretchFactor(2, 0);
}

void MainWindow::createMenus()
{
    // File Menu
    m_fileMenu = menuBar()->addMenu("&File");

    m_newFolderAction = m_fileMenu->addAction("&New Folder");
    m_newFolderAction->setShortcut(QKeySequence::New);
    m_newFolderAction->setStatusTip("Create a new folder");

    m_fileMenu->addSeparator();

    m_refreshAction = m_fileMenu->addAction("&Refresh");
    m_refreshAction->setShortcut(QKeySequence::Refresh);
    m_refreshAction->setStatusTip("Refresh current directory");

    m_fileMenu->addSeparator();

    QAction *exitAction = m_fileMenu->addAction("E&xit");
    exitAction->setShortcut(QKeySequence::Quit);
    exitAction->setStatusTip("Exit the application");

    // Edit Menu
    m_editMenu = menuBar()->addMenu("&Edit");

    m_copyAction = m_editMenu->addAction("&Copy");
    m_copyAction->setShortcut(QKeySequence::Copy);
    m_copyAction->setStatusTip("Copy selected items");

    m_cutAction = m_editMenu->addAction("Cu&t");
    m_cutAction->setShortcut(QKeySequence::Cut);
    m_cutAction->setStatusTip("Cut selected items");

    m_pasteAction = m_editMenu->addAction("&Paste");
    m_pasteAction->setShortcut(QKeySequence::Paste);
    m_pasteAction->setStatusTip("Paste items from clipboard");

    m_editMenu->addSeparator();

    m_deleteAction = m_editMenu->addAction("&Delete");
    m_deleteAction->setShortcut(QKeySequence::Delete);
    m_deleteAction->setStatusTip("Delete selected items");

    m_renameAction = m_editMenu->addAction("&Rename");
    m_renameAction->setShortcut(Qt::Key_F2);
    m_renameAction->setStatusTip("Rename selected item");

    // View Menu
    m_viewMenu = menuBar()->addMenu("&View");

    m_iconViewAction = m_viewMenu->addAction("&Icon View");
    m_iconViewAction->setCheckable(true);
    m_iconViewAction->setChecked(true);
    m_iconViewAction->setStatusTip("Show files as icons");

    m_listViewAction = m_viewMenu->addAction("&List View");
    m_listViewAction->setCheckable(true);
    m_listViewAction->setStatusTip("Show files as a list");

    // Create view mode group
    QActionGroup *viewModeGroup = new QActionGroup(this);
    viewModeGroup->addAction(m_iconViewAction);
    viewModeGroup->addAction(m_listViewAction);

    m_viewMenu->addSeparator();

    m_showHiddenAction = m_viewMenu->addAction("Show &Hidden Files");
    m_showHiddenAction->setCheckable(true);
    m_showHiddenAction->setStatusTip("Show hidden files and folders");

    m_previewAction = m_viewMenu->addAction("&Preview Pane");
    m_previewAction->setCheckable(true);
    m_previewAction->setChecked(true);
    m_previewAction->setShortcut(Qt::Key_F3);
    m_previewAction->setStatusTip("Preview the selected image, video, audio, SVG or PDF");

    // Treemap colours
    m_viewMenu->addSeparator();
    QMenu *colorMenu = m_viewMenu->addMenu("Treemap &Colours");
    QActionGroup *colorGroup = new QActionGroup(this);
    const struct { const char *label; TreemapWidget::ColorScheme scheme; } schemes[] = {
        {"By File &Type", TreemapWidget::ByType},
        {"By &Size", TreemapWidget::BySize},
        {"By &Age", TreemapWidget::ByAge},
        {"By &Depth", TreemapWidget::ByDepth},
    };
    for (const auto &sc : schemes) {
        QAction *a = colorMenu->addAction(sc.label);
        a->setCheckable(true);
        a->setChecked(sc.scheme == TreemapWidget::ByType);
        colorGroup->addAction(a);
        const TreemapWidget::ColorScheme scheme = sc.scheme;
        connect(a, &QAction::triggered, this, [this, scheme] {
            if (m_treemap) m_treemap->setColorScheme(scheme);
        });
    }

    // Index Menu
    m_indexMenu = menuBar()->addMenu("&Index");
    QAction *rescan = m_indexMenu->addAction("&Rescan Current Folder");
    rescan->setShortcut(Qt::CTRL | Qt::Key_R);
    connect(rescan, &QAction::triggered, this, &MainWindow::onRescanTriggered);
    QAction *fast = m_indexMenu->addAction("&Fast Index Drive (NTFS MFT)...");
    fast->setStatusTip("Read the NTFS Master File Table directly; needs administrator rights");
    connect(fast, &QAction::triggered, this, &MainWindow::onFastIndexTriggered);
    m_indexMenu->addSeparator();
    QAction *clear = m_indexMenu->addAction("&Clear Index Cache");
    connect(clear, &QAction::triggered, this, &MainWindow::onClearCacheTriggered);
}

void MainWindow::createToolBars()
{
    m_mainToolBar = addToolBar("Main");
    m_mainToolBar->setMovable(false);

    // Navigation buttons
    m_backAction = m_mainToolBar->addAction("◀ Back");
    m_backAction->setStatusTip("Go back to previous directory");

    m_forwardAction = m_mainToolBar->addAction("▶ Forward");
    m_forwardAction->setStatusTip("Go forward to next directory");

    m_upAction = m_mainToolBar->addAction("▲ Up");
    m_upAction->setStatusTip("Go to parent directory");

    m_mainToolBar->addSeparator();

    m_homeAction = m_mainToolBar->addAction("🏠 Home");
    m_homeAction->setStatusTip("Go to home directory");

    m_mainToolBar->addSeparator();

    // File operations
    m_mainToolBar->addAction(m_newFolderAction);
    m_mainToolBar->addAction(m_refreshAction);
}

void MainWindow::createStatusBar()
{
    m_statusLabel = new QLabel("Ready");
    statusBar()->addWidget(m_statusLabel);

    // Add a progress bar for future operations
    m_progressBar = new QProgressBar();
    m_progressBar->setVisible(false);
    m_progressBar->setMaximumWidth(200);
    statusBar()->addPermanentWidget(m_progressBar);
}

void MainWindow::setupComponents()
{
    // Create and setup file system model
    m_fileSystemModel = new FileSystemModel(this);

    // Create directory tree
    m_directoryTree = new DirectoryTreeView(m_leftPanel, false); // show files as well
    m_directoryTree->setFileSystemModel(m_fileSystemModel);
    m_directoryTree->setShowOnlyDirectories(false); // show files as well as folders

    // Add tree to left panel layout
    QVBoxLayout *leftLayout = qobject_cast<QVBoxLayout*>(m_leftPanel->layout());
    if (leftLayout) {
        leftLayout->addWidget(m_directoryTree);
    }

    // Create file list
    m_listModel = new ChunkedFileModel(this);
    m_fileList = new FileListView(m_rightPanel);
    m_fileList->setChunkedModel(m_listModel);
    m_fileList->setCurrentViewMode(FileListView::IconView);

    // Add file list to right panel layout
    QVBoxLayout *rightLayout = qobject_cast<QVBoxLayout*>(m_rightPanel->layout());
    // Files / Treemap tabs share the right panel
    m_treemap = new TreemapWidget();
    m_tabs = new QTabWidget(m_rightPanel);
    m_tabs->setDocumentMode(true);
    m_tabs->addTab(m_fileList, "Files");
    m_tabs->addTab(m_treemap, "Treemap");
    if (rightLayout) {
        rightLayout->addWidget(m_tabs);
    }
}

void MainWindow::connectSignals()
{
    // Note: Since we disabled MOC, these connections won't work yet
    // We'll enable them when we turn MOC back on

    // For now, we can connect to basic Qt signals that don't need MOC
    // Most custom signals will need MOC to be enabled

    // Connect basic widget signals (these work without MOC in our custom classes)
    // The custom signal-slot connections will be added when MOC is enabled

    connect(m_upAction, &QAction::triggered, this, &MainWindow::onUpActionTriggered);
    connect(m_newFolderAction, &QAction::triggered, this, &MainWindow::onNewFolderActionTriggered);
    connect(m_refreshAction, &QAction::triggered, this, &MainWindow::onRefreshActionTriggered);

    // Open files/folders from the directory tree
    if (m_directoryTree && m_fileSystemModel) {
        auto openFromIndex = [this](const QModelIndex &index) {
            if (!index.isValid() || !m_fileSystemModel) return;
            QFileInfo info = m_fileSystemModel->fileInfo(index);
            QString path = info.absoluteFilePath();
            if (info.isDir()) {
                navigateToPath(path);
            } else {
                QDesktopServices::openUrl(QUrl::fromLocalFile(path));
            }
        };

        connect(m_directoryTree, &QTreeView::doubleClicked, this, openFromIndex);
        connect(m_directoryTree, &QTreeView::activated, this, openFromIndex);
    }

    // Open files/folders from the file list (activated/double-click)
    if (m_fileList && m_listModel) {
        connect(m_fileList, &QListView::activated, this, [this](const QModelIndex &index) {
            if (!index.isValid()) return;
            const QString path = m_listModel->pathAt(index);
            if (m_listModel->isDirAt(index))
                navigateToPath(path);
            else
                QDesktopServices::openUrl(QUrl::fromLocalFile(path));
        });
        connect(m_listModel, &ChunkedFileModel::directoryLoaded, this, [this] { updateStatus(); });
    }

    // View mode actions
    if (m_iconViewAction && m_listViewAction && m_fileList) {
        connect(m_iconViewAction, &QAction::triggered, this, [this]() {
            if (m_fileList) m_fileList->setCurrentViewMode(FileListView::IconView);
        });

        connect(m_listViewAction, &QAction::triggered, this, [this]() {
            if (m_fileList) m_fileList->setCurrentViewMode(FileListView::ListView);
        });
    }

    // Preview follows the list selection; files only, folders show their info card
    if (m_fileList && m_listModel && m_preview) {
        connect(m_fileList->selectionModel(), &QItemSelectionModel::currentChanged, this,
                [this](const QModelIndex &current) {
                    if (current.isValid())
                        m_preview->showFile(m_listModel->pathAt(current));
                    else
                        m_preview->clear();
                });
        connect(m_listModel, &ChunkedFileModel::modelReset, m_preview, &PreviewPanel::clear);
        connect(m_previewAction, &QAction::toggled, m_preview, &QWidget::setVisible);
    }

    // Treemap: drilling into a folder navigates there; files open
    if (m_treemap) {
        connect(m_treemap, &TreemapWidget::rootChanged, this, [this](quint32 node) {
            const FileIndexPtr idx = m_listModel->fileIndex();
            if (idx && node != FileIndex::kNone)
                navigateToPath(idx->pathOf(node));
        });
        connect(m_treemap, &TreemapWidget::nodeActivated, this, [this](quint32 node) {
            const FileIndexPtr idx = m_listModel->fileIndex();
            if (idx)
                QDesktopServices::openUrl(QUrl::fromLocalFile(idx->pathOf(node)));
        });
        connect(m_treemap, &TreemapWidget::nodeHovered, this, [this](quint32 node) {
            const FileIndexPtr idx = m_listModel->fileIndex();
            if (idx && node != FileIndex::kNone)
                m_statusLabel->setText(QDir::toNativeSeparators(idx->pathOf(node)) + "  -  "
                                       + TreemapWidget::humanSize(idx->totalSize(node)));
        });
    }

    // Show hidden files toggle
    if (m_showHiddenAction && m_fileSystemModel) {
        connect(m_showHiddenAction, &QAction::toggled, this, [this](bool checked) {
            if (m_fileSystemModel) m_fileSystemModel->setShowHiddenFiles(checked);
            if (m_listModel) m_listModel->setShowHidden(checked);
        });
    }

    // Indexing progress and results
    connect(m_indexer, &Indexer::progress, this, [this](quint64 n) {
        updateStatus(QStringLiteral("Indexing %1 ... %2 entries").arg(m_indexRoot).arg(n));
    });
    connect(m_indexer, &Indexer::cacheLoaded, this, [this](FileIndexPtr idx, IndexStats s) {
        m_listModel->setIndex(idx);
        m_treemap->setIndex(idx);
        showTreemapForCurrentPath();
        updateStatus(QStringLiteral("Loaded %1 cached entries in %2 ms, refreshing...")
                         .arg(s.entries).arg(s.elapsedMs));
    });
    connect(m_indexer, &Indexer::finished, this, [this](FileIndexPtr idx, IndexStats s) {
        m_listModel->setIndex(idx);
        m_treemap->setIndex(idx);
        showTreemapForCurrentPath();
        updateStatus(QStringLiteral("Indexed %1 entries in %2 ms (%3)")
                         .arg(s.entries).arg(s.elapsedMs).arg(s.method));
    });
    connect(m_indexer, &Indexer::failed, this, [this](const QString &msg) { updateStatus(msg); });
    // End of connectSignals
}

void MainWindow::showTreemapForCurrentPath()
{
    // Point the treemap at the folder being browsed when the index knows it.
    const FileIndexPtr idx = m_listModel->fileIndex();
    if (!idx || m_currentPath.isEmpty())
        return;
    const quint32 node = idx->lookup(m_currentPath);
    if (node != FileIndex::kNone && idx->node(node).isDir())
        m_treemap->setRootNode(node);
}

void MainWindow::startIndexing(const QString &root, bool preferMft)
{
    m_indexRoot = QDir::toNativeSeparators(root);
    m_indexer->start(root, preferMft);
}

void MainWindow::navigateToPath(const QString &path)
{
    QDir dir(path);
    if (!dir.exists()) {
        return; // Can't show error without signal/slot
    }

    m_currentPath = QDir::toNativeSeparators(dir.absolutePath());
    updateAddressBar(m_currentPath);

    // Update both views
    if (m_directoryTree) {
        m_directoryTree->navigateToPath(m_currentPath);
    }

    if (m_fileList) {
        m_fileList->setCurrentDirectory(m_currentPath);
    }

    showTreemapForCurrentPath();
    updateStatus();
}

void MainWindow::updateStatus(const QString &message)
{
    if (!message.isEmpty()) {
        m_statusLabel->setText(message);
        return;
    }

    if (!m_fileSystemModel || m_currentPath.isEmpty()) {
        m_statusLabel->setText("Ready");
        return;
    }

    int fileCount = m_listModel ? m_listModel->fileCount() : 0;
    int dirCount = m_listModel ? m_listModel->folderCount() : 0;
    int totalItems = fileCount + dirCount;

    QString status = QString("%1 items (%2 folders, %3 files)")
                         .arg(totalItems)
                         .arg(dirCount)
                         .arg(fileCount);

    m_statusLabel->setText(status);
}

void MainWindow::updateAddressBar(const QString &path)
{
    if (m_addressBar) {
        m_addressBar->setText(path);
    }
}

void MainWindow::onUpActionTriggered()
{
    // Navigate to the parent directory
    QDir dir(m_currentPath);
    if (dir.cdUp()) {
        navigateToPath(dir.absolutePath());
    }
}

void MainWindow::onNewFolderActionTriggered()
{
    // Create a new folder in the current directory
    QString newFolderPath = QDir(m_currentPath).filePath("New Folder");
    if (QDir().mkdir(newFolderPath)) {
        updateStatus("Folder created: " + newFolderPath);
    } else {
        updateStatus("Failed to create folder.");
    }
}

void MainWindow::onRefreshActionTriggered()
{
    // Refresh the current directory view
    navigateToPath(m_currentPath);
    updateStatus("Directory refreshed.");
}

void MainWindow::onRescanTriggered()
{
    startIndexing(m_currentPath, false);
}

void MainWindow::onFastIndexTriggered()
{
    const QString drive = m_currentPath.left(2);
    if (drive.size() < 2 || drive[1] != QLatin1Char(':')) {
        updateStatus("Fast indexing needs a Windows drive path (e.g. C:).");
        return;
    }
    if (Elevation::isElevated()) {
        startIndexing(drive + "/", true);
        return;
    }
    const auto answer = QMessageBox::question(
        this, "Administrator rights needed",
        QString("Reading the NTFS Master File Table of %1 needs administrator rights.\n\n"
                "Restart Qt Explorer elevated to index the whole drive?").arg(drive));
    if (answer != QMessageBox::Yes)
        return;
    if (Elevation::relaunchElevated({"--mft", drive}))
        close();
    else
        updateStatus("Elevation was cancelled; using the regular scanner instead.");
}

void MainWindow::onClearCacheTriggered()
{
    MetadataCache::removeAll();
    updateStatus("Index cache cleared.");
}

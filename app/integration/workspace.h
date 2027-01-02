#pragma once

#include "index/indexservice.h"

#include <QObject>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QTimer>

struct FileItem;
class ImageStore;
class MainWindow;
class OpDialog;
class OpsController;
class Overlay;
class PreviewPane;
class TreemapView;

// Joins file operations, preview, map, thumbnails and the search overlay to one window. The
// modules do not know each other; everything that one has to tell another goes through here.
class Workspace : public QObject {
    Q_OBJECT
public:
    static void attach(MainWindow &); // for MainWindow::extend
    static Workspace *of(const MainWindow &);

    OpsController &ops() const { return *ops_; }
    PreviewPane &preview() const { return *preview_; }
    TreemapView &map() const { return *map_; }
    Overlay &overlay() const { return *overlay_; }

private:
    explicit Workspace(MainWindow &);
    void connectFiles();
    void connectOps();
    void connectPreview();
    void connectMap();
    void connectIndex();
    void registerCommands();

    // What a file command works on: the selection in the list, or the tile in the map.
    QVector<FileItem> targets(int most) const;
    QStringList targetPaths() const;
    bool hasTargets() const;
    QString folder() const; // where new files go; empty if there is none on screen

    void updatePreview();
    void moveInFiles(Qt::Key);
    void settled(const QStringList &paths, const QString &firstNew, const QStringList &folders, const QStringList &newNames);
    void showMapMenu(QPoint global, const QString &path);
    void followFolder(const QString &path);
    void askFastIndex();
    void askFastIndex(const std::string &root, bool helperProtected);
    bool mayClose();

    MainWindow &window_;
    OpsController *ops_;
    ImageStore *images_;
    PreviewPane *preview_;
    TreemapView *map_;
    Overlay *overlay_;
    QSet<QString> held_;      // an operation is taking these away: no preview for them
    bool holdAll_ = false;
    QString newFolderIn_;     // its name is edited as soon as it is there
    bool canPaste_ = false;
    bool closing_ = false;
    QPointer<OpDialog> closeQuestion_;
    QSet<std::string> fast_;  // volumes with a fast scan that this window announces
    QTimer mapTimer_, releaseTimer_;
};

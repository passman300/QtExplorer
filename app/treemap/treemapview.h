#pragma once

#include "index/indexservice.h"
#include "treemap/treemapframe.h"

#include <QThreadPool>
#include <QTimer>
#include <QWidget>

#include <optional>

class TreemapLegend;

// Shows where the space in a folder goes. It has no navigation of its own: opening a folder
// is a signal, and the owner answers with setFolder(). Layout and drawing happen on a worker,
// so painting is one blit.
class TreemapView : public QWidget {
    Q_OBJECT
public:
    explicit TreemapView(qtx::IndexService &, QWidget *parent = nullptr);
    ~TreemapView() override;

    enum class Scheme { Type, Size, Age, Depth };

    void setFolder(const QString &path);
    void refresh(); // ask the index again, for example after it has changed
    void setScheme(Scheme);
    Scheme scheme() const { return scheme_; }
    // Pass on every IndexService change: it feeds "Measuring…" and refreshes when a walk ends.
    void setVolumeState(const qtx::VolumeState &);

    QString folder() const { return folder_; }
    QString selectedPath() const;
    void selectPath(const QString &path); // now, or when the map that holds it arrives
    struct Item {
        QString path;
        uint16_t attrs;
        uint64_t size;
        qint64 mtimeMs;
    };
    // The one file or folder that is selected. Empty for small items counted together and
    // for the folder that the map is of.
    std::optional<Item> selectedItem() const;

    // For accessibility and tests.
    const treemap::Frame *frame() const { return frame_.get(); }
    int selectedTile() const { return selected_; }
    void selectTile(int tile);
    QString tileText(int tile) const; // "name, 1.2 GB, Today 14:32"
    QString stateText() const;        // what is shown instead of a map; empty if there is a map
    QRect canvas() const;
    QSize minimumSizeHint() const override { return {320, 200}; }

Q_SIGNALS:
    void openFolder(QString path);
    void openFile(QString path);
    void hovered(QString text); // for the status bar; empty when the pointer leaves
    void contextMenuRequested(QPoint global, QString path);
    void selectionChanged(QString path);
    void schemeChanged();
    void frameChanged(); // a new map or state is on screen

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void showEvent(QShowEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
    void contextMenuEvent(QContextMenuEvent *) override;
    void leaveEvent(QEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    void focusInEvent(QFocusEvent *) override;
    void focusOutEvent(QFocusEvent *) override;
    bool event(QEvent *) override;

private:
    enum class State : uint8_t { Nothing, Map, Measuring, Empty, Failed };
    void answer(std::vector<qtx::IndexService::MapNode>);
    void rebuild(bool keepLayout);
    void build(std::vector<qtx::IndexService::MapNode>, treemap::FramePtr from, bool keepLayout);
    void present(treemap::FramePtr);
    void placeLegend();
    void setState(State);
    void retire(treemap::FramePtr);
    int tileAt(QPoint) const;
    int nearest(int from, int key) const;
    void setHover(int tile);
    void open(int tile);
    QString tilePath(int tile) const;
    uint32_t findNode(const treemap::Data &, const QString &path) const;
    QRect outline(int tile) const;

    qtx::IndexService &index_;
    TreemapLegend *legend_;
    QString folder_, selectedPath_;
    Scheme scheme_ = Scheme::Type;
    State state_ = State::Nothing;
    bool indexed_ = false;  // the last answer was not empty
    quint64 measured_ = 0;  // items found by a walk in progress
    qtx::VolumeState::Phase phase_ = qtx::VolumeState::None;
    treemap::FramePtr frame_;
    bool due_ = false;      // asked for while hidden
    bool stale_ = false;    // frame_ belongs to an earlier folder
    int hover_ = -1, selected_ = -1;
    bool selectedMerged_ = false;
    qtx::CancelToken query_, job_;
    QTimer slow_;
    QThreadPool pool_; // one thread, so that a newer map never overtakes an older one
};

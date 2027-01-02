#pragma once

#include "listing/dirwatcher.h"
#include "shell/appcontext.h"
#include "shell/scoped.h"
#include "view/foldersnapshot.h"

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

// One tab: where it is, where it was, and the latest view of the folder. All file system
// work runs on workers. Leaving a folder cancels what was going on there.
class TabController : public QObject {
    Q_OBJECT
public:
    struct Place {
        QString path;
        QString current; // name of the item to select when coming back
        int scroll = 0;
    };
    enum class Loading : uint8_t { No, Yes, Long }; // after 150 ms, after 2 s

    TabController(AppContext &, qtx::ViewSpec, QObject *parent = nullptr);
    ~TabController() override;

    QString path() const; // where it is going, or is
    bool isOpening() const { return opening_; }
    const FolderSnapshot &snapshot() const { return shown_; }
    const qtx::ViewSpec &spec() const { return spec_; }
    bool isWatching() const { return watching_; }

    void navigate(const QString &path, const QString &select = {});
    void back();
    void forward();
    void up();
    void refresh(); // the same folder again, keeping what is shown until it is read
    void cancel();  // stop opening and stay where we were
    void goToNearest(); // the closest folder above path() that exists
    void setSpec(const qtx::ViewSpec &);
    void requestSizes(); // again, because the index knows more now

    bool canGoBack() const { return at_ > 0; }
    bool canGoForward() const { return at_ + 1 < history_.size(); }
    bool canGoUp() const;
    // Remembered for back and forward. Call before leaving.
    void rememberPlace(const QString &current, int scroll);

Q_SIGNALS:
    void started(const QString &path);
    // newFolder: the first rows of another folder, or of the same one after an error.
    void published(const FolderSnapshot &, bool newFolder, const TabController::Place &place);
    // status is set if some entries could not be read.
    void finished(const qtx::Status &status, double listedMs);
    void failed(const QString &path, const qtx::Status &);
    void loadingChanged(TabController::Loading);
    void historyChanged();

private:
    // Read by the listing worker each time it sorts a part of a folder.
    struct LiveSpec {
        std::mutex mutex;
        qtx::ViewSpec spec;
        quint64 number = 0;
    };
    void open(Place, qsizetype historyIndex); // -1 = a new entry after the current one
    void list(bool relist);
    void commit(); // the folder being opened becomes the current one
    void deliver(FolderSnapshot, quint64 specNumber, const qtx::Status &, bool last);
    void rebuild();
    void folderChanged();
    void stopLoading();
    void setLoading(Loading);
    void dropWatcher();
    void listingDone(const qtx::Status &);

    AppContext &ctx_;
    qtx::ViewSpec spec_;
    std::shared_ptr<LiveSpec> live_ = std::make_shared<LiveSpec>();

    QVector<Place> history_;
    qsizetype at_ = -1;
    Place target_;              // while opening
    qsizetype targetIndex_ = -1;
    bool opening_ = false, failed_ = false;

    FolderSnapshot shown_;
    qtx::ListingPtr listing_;   // the newest one, which shown_ may not reflect yet
    std::shared_ptr<const std::vector<uint64_t>> sizes_; // for listing_
    std::shared_ptr<const std::vector<uint32_t>> mounts_; // for listing_

    ScopedToken listToken_, buildToken_, sizesToken_, watchToken_, nearestToken_;
    std::shared_ptr<qtx::DirWatcher> watcher_;
    bool watching_ = false, listingNow_ = false, changedAgain_ = false;
    QElapsedTimer clock_;
    double lastListMs_ = 0;
    QTimer loadingTimer_, relistTimer_;
    Loading loading_ = Loading::No;
};

#pragma once

#include "core/jobs.h"
#include "index/indexservice.h"
#include "listing/dirlisting.h"
#include "shell/platform.h"
#include "shell/settings.h"

#include <QHash>
#include <QObject>
#include <QVector>

#include <memory>
#include <mutex>

// What all windows share. Made in main before the first window and destroyed after the last.
class AppContext : public QObject {
    Q_OBJECT
public:
    using Lister = std::function<void(std::string, const qtx::CancelToken &, const std::function<void(qtx::ListEvent)> &)>;
    struct Options {
        QString cacheDir;       // empty = the standard place
        bool autoIndex = true;  // index a local volume once one of its folders is opened
        bool persist = true;    // load and save settings
        std::shared_ptr<qtx::HelperLauncher> launcher = {}; // tests; empty = the platform's
        std::function<std::vector<platform::Drive>()> drives = {}; // tests; empty = the system's
        Lister lister = {};     // tests put slow or failing folders here; empty = the engine's
    };
    struct Place {
        QString name, path;
        int glyph;
    };

    explicit AppContext(Options, QObject *parent = nullptr);
    ~AppContext() override;

    qtx::Jobs &jobs() { return *jobs_; }
    qtx::IndexService &index() { return *index_; }
    const Lister &lister() const { return options_.lister; } // blocking; copy it into a worker

    Settings settings;
    void saveSettings(); // on a worker

    // Keeps an object (such as the ImageStore) until shutdown, but not longer than the Jobs.
    void own(std::shared_ptr<void> object) { owned_.push_back(std::move(object)); }

    const QVector<platform::Drive> &drives() const { return drives_; }
    const QVector<Place> &places() const { return places_; } // Home, Desktop, ... that exist
    void refreshDrives();

    QString volumeOf(const QString &path) const; // the drive that holds it; no system call
    const qtx::VolumeState *volumeState(const QString &path) const; // null = not indexed
    void ensureIndexed(const QString &path);

    // Saves, then stops all work. False: a worker is stuck, so the process must _Exit.
    bool shutdown();

Q_SIGNALS:
    void drivesChanged();
    void volumeChanged(const qtx::VolumeState &);

private:
    Options options_;
    std::unique_ptr<qtx::Jobs> jobs_;
    std::unique_ptr<qtx::IndexService> index_;
    std::vector<std::shared_ptr<void>> owned_;
    QVector<platform::Drive> drives_;
    QVector<Place> places_;
    QHash<QString, qtx::VolumeState> volumes_;
    qtx::CancelToken alive_, drivesToken_;
    struct Saver {
        std::mutex mutex;
        quint64 written = 0;
    };
    std::shared_ptr<Saver> saver_ = std::make_shared<Saver>();
    quint64 saves_ = 0;
    bool stopped_ = false, clean_ = true;
};

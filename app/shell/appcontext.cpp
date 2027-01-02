#include "shell/appcontext.h"

#include "core/os.h"
#include "theme/icons.h"
#include "view/format.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#include <chrono>

using namespace Qt::StringLiterals;

AppContext::AppContext(Options options, QObject *parent) : QObject(parent), options_(std::move(options))
{
    if (!options_.lister)
        options_.lister = qtx::listDirectory;
    if (options_.persist)
        settings = Settings::load();
    jobs_ = std::make_unique<qtx::Jobs>([](qtx::Task task) {
        QMetaObject::invokeMethod(QCoreApplication::instance(), std::move(task), Qt::QueuedConnection);
    });
    const QString cache = options_.cacheDir.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + u"/index"_s : options_.cacheDir;
    index_ = std::make_unique<qtx::IndexService>(*jobs_, qtx::normalizePath(toNative(cache)), [this](const qtx::VolumeState &state) {
        volumes_.insert(toQString(state.root), state);
        Q_EMIT volumeChanged(state);
    }, options_.launcher);
    places_ = {{u"Home"_s, QDir::homePath(), int(Glyph::Home)}};
    places_[0].path = toQString(qtx::normalizePath(toNative(places_[0].path)));
}

AppContext::~AppContext() { shutdown(); }

bool AppContext::shutdown()
{
    if (std::exchange(stopped_, true))
        return clean_;
    alive_.cancel();
    drivesToken_.cancel();
    if (options_.persist) {
        // A worker that is still writing an older copy holds the mutex until it is done.
        const std::lock_guard lock(saver_->mutex);
        saver_->written = UINT64_MAX;
        settings.save();
    }
    owned_.clear();
    index_.reset();
    clean_ = jobs_->shutdown(std::chrono::seconds(2));
    return clean_;
}

void AppContext::saveSettings()
{
    if (!options_.persist || stopped_)
        return;
    jobs_->run(qtx::Lane::Io, {}, [saver = saver_, copy = settings, number = ++saves_](const qtx::CancelToken &) {
        const std::lock_guard lock(saver->mutex);
        if (number <= saver->written)
            return; // a later copy was quicker
        copy.save();
        saver->written = number;
    });
}

void AppContext::refreshDrives()
{
    drivesToken_.cancel();
    drivesToken_ = {};
    jobs_->run(qtx::Lane::Io, drivesToken_, [this, jobs = jobs_.get(), list = options_.drives](const qtx::CancelToken &token) {
        QVector<Place> places{{u"Home"_s, toQString(qtx::normalizePath(toNative(QDir::homePath()))), int(Glyph::Home)}};
        const struct {
            const char *name;
            QStandardPaths::StandardLocation where;
            Glyph glyph;
        } kStandard[] = {{"Desktop", QStandardPaths::DesktopLocation, Glyph::Desktop},
                         {"Documents", QStandardPaths::DocumentsLocation, Glyph::Document},
                         {"Downloads", QStandardPaths::DownloadLocation, Glyph::Download},
                         {"Pictures", QStandardPaths::PicturesLocation, Glyph::Picture}};
        for (const auto &s : kStandard) {
            const QString path = toQString(qtx::normalizePath(toNative(QStandardPaths::writableLocation(s.where))));
            if (!path.isEmpty() && path != places[0].path && QFileInfo(path).isDir())
                places.append({QLatin1StringView(s.name), path, int(s.glyph)});
        }
        const std::vector<platform::Drive> found = list ? list() : platform::drives();
        jobs->post(token, [this, jobs, token, places, drives = QVector<platform::Drive>(found.begin(), found.end())]() mutable {
            places_ = places;
            // Keep what is known about a drive until the new answer arrives.
            for (platform::Drive &d : drives) {
                for (const platform::Drive &old : std::as_const(drives_)) {
                    if (old.root == d.root)
                        d = old;
                }
            }
            drives_ = drives;
            Q_EMIT drivesChanged();
            // One job each, so that a dead share delays only itself.
            for (const platform::Drive &drive : std::as_const(drives_)) {
                jobs->run(qtx::Lane::Io, token, [this, jobs, asked = drive](const qtx::CancelToken &t) {
                    platform::Drive now = asked;
                    platform::describe(now);
                    jobs->post(t, [this, now] {
                        for (platform::Drive &d : drives_) {
                            if (d.root == now.root)
                                d = now;
                        }
                        Q_EMIT drivesChanged();
                    });
                });
            }
        });
    });
}

QString AppContext::volumeOf(const QString &path) const
{
    const std::string native = toNative(path);
    size_t best = 0;
    std::string root;
    for (const platform::Drive &d : drives_) {
        const size_t n = d.root.size();
        if (n <= best || native.size() < n || !qtx::sameFileName(std::string_view(native).substr(0, n), d.root))
            continue;
        if (native.size() == n || qtx::isSeparator(d.root.back()) || qtx::isSeparator(native[n])) {
            best = n;
            root = d.root;
        }
    }
    return toQString(root);
}

const qtx::VolumeState *AppContext::volumeState(const QString &path) const
{
    const auto it = volumes_.constFind(volumeOf(path));
    return it == volumes_.constEnd() ? nullptr : &*it;
}

void AppContext::ensureIndexed(const QString &path)
{
    if (!options_.autoIndex || stopped_)
        return;
    const QString root = volumeOf(path);
    for (const platform::Drive &d : std::as_const(drives_)) {
        if (!d.remote && toQString(d.root) == root)
            index_->open(d.root); // no effect if it is open already
    }
}

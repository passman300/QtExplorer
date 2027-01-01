#include "images/imagestore.h"

#include "core/types.h"
#include "images/imagedecode.h"
#include "images/safefile.h"
#include "images/shellimage.h"
#include "images/typeicon.h"

#include <QThread>

#include <algorithm>

namespace {

constexpr qsizetype kCacheBytes = 64 * 1024 * 1024;
constexpr int kFlushMs = 16;

#ifdef Q_OS_WIN
constexpr qtx::Lane kLane = qtx::Lane::Shell;
int maxFlying() { return 3; }
#else
// Io and not Cpu: a file on a dead share holds its worker, and Cpu has few of them.
constexpr qtx::Lane kLane = qtx::Lane::Io;
int maxFlying() { return std::clamp(QThread::idealThreadCount(), 2, 8); }
#endif
// Cancelled jobs that hang in the OS keep a worker. This leaves workers for everyone else.
constexpr int kMaxRunning = 8;

QImage load(const ImageKey &key, const qtx::CancelToken &token)
{
#ifdef Q_OS_WIN
    ShellPixels pixels;
    bool cloudOnly = false;
    if (fetchShellImage(key.path.toStdWString(), key.px, key.thumbnail, pixels, cloudOnly)) {
        const QImage view(reinterpret_cast<const uchar *>(pixels.argb.data()), pixels.width, pixels.height,
                          QImage::Format_ARGB32_Premultiplied);
        return view.copy();
    }
    if (cloudOnly || !key.thumbnail)
        return {};
#endif
    const auto file = SafeFile::open(key.path, token);
    return file ? decodeImage(*file, QSize(key.px, key.px), token).image : QImage();
}

} // namespace

size_t qHash(const ImageKey &k, size_t seed)
{
    return qHashMulti(seed, k.path, k.mtimeMs, k.px, k.thumbnail);
}

ImageStore::ImageStore(qtx::Jobs &jobs, QObject *parent) : QObject(parent), jobs_(jobs), cache_(kCacheBytes)
{
    flushTimer_.setSingleShot(true);
    flushTimer_.setTimerType(Qt::PreciseTimer);
    connect(&flushTimer_, &QTimer::timeout, this, &ImageStore::flush);
}

ImageStore::~ImageStore()
{
    life_.cancel();
    for (const auto &token : std::as_const(flying_))
        token.cancel();
}

QPixmap ImageStore::typeIcon(QStringView ext, uint16_t attrs, int px)
{
    return typeIconPixmap(attrs & qtx::kDir ? Tok::Folder : typeToken(ext), attrs, px);
}

bool ImageStore::hasThumbnail(QStringView ext)
{
#ifdef Q_OS_WIN
    const Tok type = typeToken(ext);
    return type == Tok::Image || type == Tok::Video || type == Tok::Audio
           || ext.compare(QLatin1String("pdf"), Qt::CaseInsensitive) == 0 || canDecode(ext);
#else
    return canDecode(ext);
#endif
}

const QPixmap *ImageStore::find(const ImageKey &key) { return cache_.object(key); }

bool ImageStore::failed(const ImageKey &key) const { return failed_.contains(key); }

void ImageStore::want(const QVector<ImageKey> &visibleFirst)
{
    const QSet<ImageKey> wanted(visibleFirst.cbegin(), visibleFirst.cend());
    flying_.removeIf([&wanted](const std::pair<const ImageKey &, qtx::CancelToken &> &job) {
        if (wanted.contains(job.first))
            return false;
        job.second.cancel();
        return true;
    });

    // A screen full of large thumbnails may need more than the limit. Evicting one that is
    // visible would only make the view ask for it again.
    qsizetype needed = 0;
    pending_.clear();
    next_ = 0;
    for (const ImageKey &key : visibleFirst) {
        needed += qsizetype(key.px) * key.px * 4;
        if (!failed_.contains(key) && !flying_.contains(key) && !cache_.contains(key))
            pending_.push_back(key);
    }
    cache_.setMaxCost(qMax(kCacheBytes, needed + needed / 8));
    pump();
}

void ImageStore::pump()
{
    while (next_ < pending_.size() && flying_.size() < maxFlying() && running_ < kMaxRunning) {
        const ImageKey key = pending_[next_++];
        if (!flying_.contains(key)) // named twice
            start(key);
    }
}

void ImageStore::start(const ImageKey &key)
{
    const qtx::CancelToken token;
    flying_.insert(key, token);
    ++running_;
    // Under life_ and not under the job's own token: a job that is skipped would never
    // give its worker slot back.
    jobs_.run(kLane, life_, [this, jobs = &jobs_, life = life_, key, token](const qtx::CancelToken &) {
        QImage image = token.cancelled() ? QImage() : load(key, token);
        jobs->post(life, [this, key, token, image] { finished(key, token, image); });
    });
}

void ImageStore::finished(const ImageKey &key, const qtx::CancelToken &token, QImage image)
{
    --running_;
    if (!token.cancelled()) {
        flying_.remove(key);
        if (image.isNull()) {
            if (failed_.size() > 20'000)
                failed_.clear();
            failed_.insert(key);
        } else {
            const qsizetype cost = image.sizeInBytes();
            cache_.insert(key, new QPixmap(QPixmap::fromImage(std::move(image), Qt::NoFormatConversion)), cost);
            arrived_.push_back(key);
            if (!flushTimer_.isActive()) {
                const qint64 since = sinceFlush_.isValid() ? sinceFlush_.elapsed() : kFlushMs;
                flushTimer_.start(int(std::clamp<qint64>(kFlushMs - since, 0, kFlushMs)));
            }
        }
    }
    pump();
}

void ImageStore::flush()
{
    sinceFlush_.start();
    Q_EMIT ready(std::exchange(arrived_, {}));
}

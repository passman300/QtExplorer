#include "mediaplugin.h"

#include <QAudioOutput>
#include <QMediaMetaData>
#include <QMediaPlayer>
#include <QEvent>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <QVideoFrame>
#include <QVideoSink>
#include <QVideoWidget>

namespace {

class Player : public QObject, public MediaPlayer {
public:
    explicit Player(QWidget *parent) : surface_(new QVideoWidget(parent))
    {
        surface_->setAspectRatioMode(Qt::KeepAspectRatio);
        // While paused, nothing else makes the surface draw its frame again at a new size.
        surface_->installEventFilter(this);
        redraw_.setSingleShot(true);
        redraw_.setInterval(50);
        connect(&redraw_, &QTimer::timeout, this, [this] {
            if (surface_ && surface_->isVisible() && !std::exchange(settled_, true)) {
                // Its native window keeps the size it was made with until the next change.
                const QSize size = surface_->size();
                surface_->resize(size - QSize(0, 1));
                surface_->resize(size);
            }
            QVideoSink *sink = surface_ ? surface_->videoSink() : nullptr;
            if (sink && player_.playbackState() != QMediaPlayer::PlayingState && sink->videoFrame().isValid())
                sink->setVideoFrame(sink->videoFrame());
        });
        connect(&player_, &QMediaPlayer::playbackStateChanged, this, [this](QMediaPlayer::PlaybackState s) {
            if (onPlaying)
                onPlaying(s == QMediaPlayer::PlayingState);
        });
        connect(&player_, &QMediaPlayer::positionChanged, this, [this](qint64 ms) {
            if (onPosition)
                onPosition(ms);
        });
        connect(&player_, &QMediaPlayer::durationChanged, this, [this](qint64 ms) {
            if (onLength && ms > 0)
                onLength(ms);
        });
        connect(&player_, &QMediaPlayer::metaDataChanged, this, [this] { info(); });
        connect(&player_, &QMediaPlayer::mediaStatusChanged, this, [this](QMediaPlayer::MediaStatus s) {
            if (s == QMediaPlayer::InvalidMedia)
                fail();
            else if (s == QMediaPlayer::LoadedMedia && video_ && !wantPlay_)
                player_.pause(), redraw_.start(); // shows the first frame
        });
        connect(&player_, &QMediaPlayer::errorOccurred, this, [this](QMediaPlayer::Error e, const QString &) {
            if (e != QMediaPlayer::NoError)
                fail();
        });
    }
    ~Player() override
    {
        // The surface may be gone already, with the widget that holds it.
        disconnect(&player_, nullptr, this, nullptr);
        player_.stop();
        player_.setVideoOutput(static_cast<QVideoWidget *>(nullptr));
    }

    QWidget *surface() override { return surface_; }
    void open(const QString &path, bool video) override
    {
        video_ = video;
        wantPlay_ = false;
        failed_ = false;
        player_.setVideoOutput(video ? surface_.data() : nullptr);
        if (!video) // Qt 6.4 does not load a file when there is no output at all for it
            needSound();
        player_.setSource(QUrl::fromLocalFile(path));
    }
    void close() override
    {
        wantPlay_ = false;
        video_ = false;
        if (player_.source().isEmpty())
            return;
        player_.stop();
        player_.setSource(QUrl());
    }
    void play() override
    {
        wantPlay_ = true;
        needSound();
        player_.play();
    }
    void pause() override
    {
        wantPlay_ = false;
        player_.pause();
    }
    void seek(qint64 ms) override { player_.setPosition(ms); }
    void setVolume(double linear) override
    {
        volume_ = linear;
        if (audio_)
            audio_->setVolume(float(linear));
    }

    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::Resize || event->type() == QEvent::Show)
            redraw_.start();
        return false;
    }

private:
    void needSound() // finding the sound devices takes a while, so not for a mere look at a video
    {
        if (audio_)
            return;
        audio_ = new QAudioOutput(this);
        audio_->setVolume(float(volume_));
        player_.setAudioOutput(audio_);
    }
    void fail()
    {
        if (!std::exchange(failed_, true) && onFailed)
            onFailed();
    }
    void info()
    {
        const QMediaMetaData data = player_.metaData();
        QStringList lines;
        for (const auto key : {QMediaMetaData::Title, QMediaMetaData::ContributingArtist, QMediaMetaData::AlbumTitle})
            lines << data.stringValue(key);
        const int rate = data.value(QMediaMetaData::AudioBitRate).toInt();
        lines << (rate > 0 ? tr("%1 kbps").arg(rate / 1000) : QString());
        if (onInfo)
            onInfo(lines);
    }

    QPointer<QVideoWidget> surface_;
    QTimer redraw_;
    QMediaPlayer player_;
    QAudioOutput *audio_ = nullptr;
    double volume_ = 0.7;
    bool video_ = false, wantPlay_ = false, failed_ = false, settled_ = false;
};

} // namespace

std::unique_ptr<MediaPlayer> makePlayer(QWidget *parent) { return std::make_unique<Player>(parent); }

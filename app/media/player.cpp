#include "mediaplugin.h"

#include <QAudioOutput>
#include <QMediaMetaData>
#include <QMediaPlayer>
#include <QPointer>
#include <QUrl>
#include <QVideoWidget>

namespace {

class Player : public QObject, public MediaPlayer {
public:
    explicit Player(QWidget *parent) : surface_(new QVideoWidget(parent))
    {
        surface_->setAspectRatioMode(Qt::KeepAspectRatio);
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
                player_.pause(); // shows the first frame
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
        if (!audio_) { // finding the sound devices takes a while, so not for a mere look
            audio_ = new QAudioOutput(this);
            audio_->setVolume(float(volume_));
            player_.setAudioOutput(audio_);
        }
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

private:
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
    QMediaPlayer player_;
    QAudioOutput *audio_ = nullptr;
    double volume_ = 0.7;
    bool video_ = false, wantPlay_ = false, failed_ = false;
};

} // namespace

std::unique_ptr<MediaPlayer> makePlayer(QWidget *parent) { return std::make_unique<Player>(parent); }

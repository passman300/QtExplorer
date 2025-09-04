#include "previewpanel.h"

#include <QAudioOutput>
#include <QDateTime>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QLocale>
#include <QMediaMetaData>
#include <QMediaPlayer>
#include <QMimeDatabase>
#include <QMutexLocker>
#include <QPixmap>
#include <QPushButton>
#include <QSlider>
#include <QStackedWidget>
#include <QStringList>
#include <QStyle>
#include <QSvgRenderer>
#include <QSvgWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QVideoWidget>
#include <QtConcurrent/QtConcurrentRun>

#ifdef HAVE_QTPDF
#include <QPdfDocument>
#include <QPdfView>
#endif

namespace {

const QStringList kImageExt = {"png", "jpg", "jpeg", "gif", "bmp", "webp", "ico"};
const QStringList kVideoExt = {"mp4", "wmv", "avi", "mkv", "mov", "webm"};
const QStringList kAudioExt = {"mp3", "wav", "flac", "ogg", "m4a", "aac"};

QString humanSize(qint64 bytes)
{
    return QLocale().formattedDataSize(bytes);
}

QLabel *makeLabel(QWidget *parent, Qt::Alignment a = Qt::AlignCenter)
{
    auto *l = new QLabel(parent);
    l->setAlignment(a);
    l->setWordWrap(true);
    return l;
}

} // namespace

// ---------------------------------------------------------------- cache

ThumbnailCache::ThumbnailCache(int maxEntries) : m_cache(maxEntries) {}

QString ThumbnailCache::key(const QString &path, QSize box)
{
    return path + QLatin1Char('|') + QString::number(box.width()) + QLatin1Char('x')
           + QString::number(box.height());
}

QImage ThumbnailCache::get(const QString &path, QSize box) const
{
    QMutexLocker lock(&m_mutex);
    const QImage *img = m_cache.object(key(path, box));
    return img ? *img : QImage();
}

void ThumbnailCache::put(const QString &path, QSize box, const QImage &img)
{
    if (img.isNull())
        return;
    QMutexLocker lock(&m_mutex);
    m_cache.insert(key(path, box), new QImage(img), 1);
}

void ThumbnailCache::clear()
{
    QMutexLocker lock(&m_mutex);
    m_cache.clear();
}

// ---------------------------------------------------------------- panel

QImage PreviewPanel::loadThumbnail(const QString &path, QSize box)
{
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QSize sz = reader.size();
    if (sz.isValid() && box.isValid() && (sz.width() > box.width() || sz.height() > box.height()))
        reader.setScaledSize(sz.scaled(box, Qt::KeepAspectRatio));
    QImage img = reader.read();
    if (!img.isNull() && box.isValid()
        && (img.width() > box.width() || img.height() > box.height()))
        img = img.scaled(box, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return img;
}

PreviewPanel::PreviewPanel(QWidget *parent) : QWidget(parent)
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    m_stack = new QStackedWidget(this);
    root->addWidget(m_stack);

    // 0 empty
    auto *empty = makeLabel(this);
    empty->setText(tr("No selection"));
    empty->setEnabled(false);
    m_stack->addWidget(empty);

    // 1 image
    auto *imgPage = new QWidget(this);
    auto *il = new QVBoxLayout(imgPage);
    m_imageLabel = new QLabel(imgPage);
    m_imageLabel->setAlignment(Qt::AlignCenter);
    m_imageLabel->setMinimumSize(1, 1);
    m_imageLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    m_imageCaption = makeLabel(imgPage);
    il->addWidget(m_imageLabel, 1);
    il->addWidget(m_imageCaption);
    m_stack->addWidget(imgPage);

    m_imageWatcher = new QFutureWatcher<ImageResult>(this);
    connect(m_imageWatcher, &QFutureWatcherBase::finished, this, [this] {
        const ImageResult r = m_imageWatcher->result();
        if (r.request != m_request || r.path != m_appliedPath)
            return; // stale
        m_image = r.image;
        if (m_image.isNull()) {
            m_imageLabel->clear();
            m_imageCaption->setText(tr("Cannot decode image"));
            return;
        }
        m_imageCaption->setText(tr("%1 x %2 px  -  %3")
                                    .arg(r.originalSize.width())
                                    .arg(r.originalSize.height())
                                    .arg(humanSize(QFileInfo(r.path).size())));
        updateImagePixmap();
    });

    // 2 svg
    m_svg = new QSvgWidget(this);
    m_svg->renderer()->setAspectRatioMode(Qt::KeepAspectRatio);
    m_stack->addWidget(m_svg);

    // 3 media
    auto *mediaPage = new QWidget(this);
    auto *ml = new QVBoxLayout(mediaPage);
    m_video = new QVideoWidget(mediaPage);
    m_video->setAspectRatioMode(Qt::KeepAspectRatio);
    m_mediaIcon = makeLabel(mediaPage);
    m_mediaIcon->setPixmap(style()->standardIcon(QStyle::SP_MediaVolume).pixmap(64, 64));
    m_mediaInfo = makeLabel(mediaPage);
    ml->addWidget(m_video, 1);
    ml->addWidget(m_mediaIcon);
    ml->addWidget(m_mediaInfo);

    auto *ctl = new QHBoxLayout;
    m_playBtn = new QPushButton(style()->standardIcon(QStyle::SP_MediaPlay), QString(), mediaPage);
    m_playBtn->setToolTip(tr("Play/Pause"));
    m_seek = new QSlider(Qt::Horizontal, mediaPage);
    m_timeLabel = new QLabel(QStringLiteral("0:00 / 0:00"), mediaPage);
    m_volume = new QSlider(Qt::Horizontal, mediaPage);
    m_volume->setRange(0, 100);
    m_volume->setValue(70);
    m_volume->setMaximumWidth(80);
    m_volume->setToolTip(tr("Volume"));
    ctl->addWidget(m_playBtn);
    ctl->addWidget(m_seek, 1);
    ctl->addWidget(m_timeLabel);
    ctl->addWidget(m_volume);
    ml->addLayout(ctl);
    m_stack->addWidget(mediaPage);

    m_player = new QMediaPlayer(this);
    m_audioOut = new QAudioOutput(this);
    m_audioOut->setVolume(0.7f);
    m_player->setAudioOutput(m_audioOut);
    m_player->setVideoOutput(m_video);

    connect(m_playBtn, &QPushButton::clicked, this, [this] {
        if (m_player->playbackState() == QMediaPlayer::PlayingState)
            m_player->pause();
        else
            m_player->play();
    });
    connect(m_player, &QMediaPlayer::playbackStateChanged, this, [this](QMediaPlayer::PlaybackState s) {
        m_playBtn->setIcon(style()->standardIcon(s == QMediaPlayer::PlayingState ? QStyle::SP_MediaPause
                                                                                 : QStyle::SP_MediaPlay));
    });
    connect(m_player, &QMediaPlayer::durationChanged, this, [this](qint64 d) {
        m_seek->setRange(0, int(d));
        m_timeLabel->setText(formatTime(m_player->position()) + " / " + formatTime(d));
        updateMediaMeta();
    });
    connect(m_player, &QMediaPlayer::positionChanged, this, [this](qint64 p) {
        if (!m_seek->isSliderDown())
            m_seek->setValue(int(p));
        m_timeLabel->setText(formatTime(p) + " / " + formatTime(m_player->duration()));
    });
    connect(m_player, &QMediaPlayer::metaDataChanged, this, [this] { updateMediaMeta(); });
    connect(m_seek, &QSlider::sliderMoved, this, [this](int v) { m_player->setPosition(v); });
    connect(m_seek, &QSlider::actionTriggered, this, [this] {
        m_player->setPosition(m_seek->sliderPosition());
    });
    connect(m_volume, &QSlider::valueChanged, this, [this](int v) { m_audioOut->setVolume(v / 100.0f); });

    // 4 pdf
    m_pdfPage = new QWidget(this);
    auto *pl = new QVBoxLayout(m_pdfPage);
    m_pdfPlaceholder = makeLabel(m_pdfPage);
#ifdef HAVE_QTPDF
    m_pdfDoc = new QPdfDocument(this);
    m_pdfView = new QPdfView(m_pdfPage);
    m_pdfView->setDocument(m_pdfDoc);
    m_pdfView->setPageMode(QPdfView::PageMode::SinglePage);
    m_pdfView->setZoomMode(QPdfView::ZoomMode::FitToWidth);
    m_pdfPrev = new QPushButton(style()->standardIcon(QStyle::SP_ArrowLeft), QString(), m_pdfPage);
    m_pdfNext = new QPushButton(style()->standardIcon(QStyle::SP_ArrowRight), QString(), m_pdfPage);
    m_pdfPageLabel = new QLabel(m_pdfPage);
    m_pdfPageLabel->setAlignment(Qt::AlignCenter);
    auto *nav = new QHBoxLayout;
    nav->addWidget(m_pdfPrev);
    nav->addWidget(m_pdfPageLabel, 1);
    nav->addWidget(m_pdfNext);
    pl->addWidget(m_pdfView, 1);
    pl->addLayout(nav);
    m_pdfPlaceholder->hide();
    pl->addWidget(m_pdfPlaceholder);
    auto go = [this](int delta) {
        auto *nv = m_pdfView->pageNavigator();
        const int p = nv->currentPage() + delta;
        if (p >= 0 && p < m_pdfDoc->pageCount())
            nv->jump(p, QPointF(), nv->currentZoom());
    };
    connect(m_pdfPrev, &QPushButton::clicked, this, [go] { go(-1); });
    connect(m_pdfNext, &QPushButton::clicked, this, [go] { go(1); });
    connect(m_pdfView->pageNavigator(), &QPdfPageNavigator::currentPageChanged, this,
            [this] { updatePdfLabel(); });
    connect(m_pdfDoc, &QPdfDocument::statusChanged, this, [this] { updatePdfLabel(); });
#else
    m_pdfPlaceholder->setText(tr("<b>PDF preview</b><br>PDF preview needs the Qt PDF module "
                                 "(Qt6::Pdf / Qt6::PdfWidgets)."));
    pl->addWidget(m_pdfPlaceholder);
#endif
    m_stack->addWidget(m_pdfPage);

    // 5 info
    m_infoLabel = makeLabel(this, Qt::AlignTop | Qt::AlignLeft);
    m_infoLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_infoLabel->setMargin(12);
    m_stack->addWidget(m_infoLabel);
}

PreviewPanel::~PreviewPanel()
{
    if (m_player)
        m_player->stop();
    if (m_imageWatcher)
        m_imageWatcher->waitForFinished();
}

QString PreviewPanel::formatTime(qint64 ms)
{
    const qint64 s = ms / 1000;
    const qint64 h = s / 3600;
    const qint64 m = (s / 60) % 60;
    const qint64 sec = s % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3").arg(h).arg(m, 2, 10, QChar('0')).arg(sec, 2, 10, QChar('0'));
    return QStringLiteral("%1:%2").arg(m).arg(sec, 2, 10, QChar('0'));
}

void PreviewPanel::showFile(const QString &path)
{
    m_path = path;
    if (!isVisible())
        return; // applied on showEvent
    if (path == m_appliedPath)
        return;
    apply(path);
}

void PreviewPanel::clear()
{
    m_path.clear();
    releaseAll();
    m_appliedPath.clear();
    m_stack->setCurrentIndex(PageEmpty);
}

void PreviewPanel::showEvent(QShowEvent *e)
{
    QWidget::showEvent(e);
    if (m_path != m_appliedPath)
        apply(m_path);
}

void PreviewPanel::hideEvent(QHideEvent *e)
{
    QWidget::hideEvent(e);
    // Free heavy resources while hidden; remembered path is re-applied on show.
    releaseAll();
    m_appliedPath.clear();
}

void PreviewPanel::resizeEvent(QResizeEvent *e)
{
    QWidget::resizeEvent(e);
    if (m_stack->currentIndex() == PageImage)
        updateImagePixmap();
}

void PreviewPanel::releaseAll()
{
    ++m_request; // invalidate in-flight decodes
    m_player->stop();
    m_player->setSource(QUrl());
    m_image = QImage();
    m_imageLabel->clear();
    m_imageCaption->clear();
    m_svg->load(QByteArray());
#ifdef HAVE_QTPDF
    if (m_pdfDoc)
        m_pdfDoc->close();
#endif
}

void PreviewPanel::apply(const QString &path)
{
    releaseAll();
    m_appliedPath = path;
    if (path.isEmpty()) {
        m_stack->setCurrentIndex(PageEmpty);
        return;
    }
    const QFileInfo fi(path);
    if (!fi.exists() || fi.isDir()) {
        showInfo(path);
        return;
    }
    const QString ext = fi.suffix().toLower();
    const QString mime = QMimeDatabase().mimeTypeForFile(fi, QMimeDatabase::MatchExtension).name();

    if (kImageExt.contains(ext))
        showImage(path);
    else if (ext == "svg" || ext == "svgz" || mime == "image/svg+xml")
        showSvg(path);
    else if (kVideoExt.contains(ext))
        showMedia(path, true);
    else if (kAudioExt.contains(ext))
        showMedia(path, false);
    else if (ext == "pdf")
        showPdf(path);
    else
        showInfo(path);
}

void PreviewPanel::showImage(const QString &path)
{
    m_stack->setCurrentIndex(PageImage);
    m_imageCaption->setText(tr("Loading..."));
    const int req = m_request;
    const QSize target = (m_imageLabel->size().expandedTo(QSize(64, 64))) * 2;
    m_imageWatcher->setFuture(QtConcurrent::run([path, req, target]() {
        ImageResult r;
        r.request = req;
        r.path = path;
        QImageReader reader(path);
        reader.setAutoTransform(true);
        QSize sz = reader.size();
        r.originalSize = sz;
        if (sz.isValid() && (sz.width() > target.width() || sz.height() > target.height()))
            reader.setScaledSize(sz.scaled(target, Qt::KeepAspectRatio));
        r.image = reader.read();
        if (!sz.isValid())
            r.originalSize = r.image.size();
        return r;
    }));
}

void PreviewPanel::updateImagePixmap()
{
    if (m_image.isNull())
        return;
    const QSize s = m_imageLabel->size();
    if (s.width() < 2 || s.height() < 2)
        return;
    const qreal dpr = devicePixelRatioF();
    QPixmap pm = QPixmap::fromImage(
        m_image.scaled(s * dpr, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    pm.setDevicePixelRatio(dpr);
    m_imageLabel->setPixmap(pm);
}

void PreviewPanel::showSvg(const QString &path)
{
    m_svg->load(path);
    m_stack->setCurrentIndex(PageSvg);
}

void PreviewPanel::showMedia(const QString &path, bool video)
{
    m_video->setVisible(video);
    m_mediaIcon->setVisible(!video);
    m_mediaFallbackTitle = QFileInfo(path).completeBaseName();
    m_mediaInfo->setText(m_mediaFallbackTitle);
    m_mediaInfo->setVisible(!video);
    m_seek->setRange(0, 0);
    m_timeLabel->setText(QStringLiteral("0:00 / 0:00"));
    m_stack->setCurrentIndex(PageMedia);
    m_player->setSource(QUrl::fromLocalFile(path)); // does not autoplay
}

void PreviewPanel::updateMediaMeta()
{
    if (m_video->isVisible() || m_appliedPath.isEmpty())
        return;
    const QMediaMetaData md = m_player->metaData();
    QStringList lines;
    QString title = md.stringValue(QMediaMetaData::Title);
    lines << "<b>" + (title.isEmpty() ? m_mediaFallbackTitle : title).toHtmlEscaped() + "</b>";
    const QString artist = md.stringValue(QMediaMetaData::ContributingArtist);
    const QString album = md.stringValue(QMediaMetaData::AlbumTitle);
    if (!artist.isEmpty())
        lines << artist.toHtmlEscaped();
    if (!album.isEmpty())
        lines << album.toHtmlEscaped();
    if (m_player->duration() > 0)
        lines << tr("Duration: %1").arg(formatTime(m_player->duration()));
    const int br = md.value(QMediaMetaData::AudioBitRate).toInt();
    if (br > 0)
        lines << tr("Bitrate: %1 kbps").arg(br / 1000);
    m_mediaInfo->setTextFormat(Qt::RichText);
    m_mediaInfo->setText(lines.join("<br>"));
}

void PreviewPanel::showPdf(const QString &path)
{
#ifdef HAVE_QTPDF
    m_pdfDoc->load(path);
    updatePdfLabel();
#else
    Q_UNUSED(path);
#endif
    m_stack->setCurrentIndex(PagePdf);
}

void PreviewPanel::updatePdfLabel()
{
#ifdef HAVE_QTPDF
    if (!m_pdfDoc || !m_pdfPageLabel)
        return;
    const int count = m_pdfDoc->pageCount();
    const int cur = m_pdfView->pageNavigator()->currentPage();
    m_pdfPageLabel->setText(count > 0 ? tr("Page %1 / %2").arg(cur + 1).arg(count) : tr("-"));
    m_pdfPrev->setEnabled(cur > 0);
    m_pdfNext->setEnabled(cur + 1 < count);
#endif
}

void PreviewPanel::showInfo(const QString &path)
{
    const QFileInfo fi(path);
    QMimeDatabase db;
    const QString type = fi.isDir() ? tr("Folder") : db.mimeTypeForFile(fi).comment();
    QStringList l;
    l << "<h3>" + fi.fileName().toHtmlEscaped() + "</h3>";
    l << tr("<b>Type:</b> %1").arg(type.toHtmlEscaped());
    if (!fi.isDir())
        l << tr("<b>Size:</b> %1").arg(humanSize(fi.size()));
    l << tr("<b>Modified:</b> %1").arg(QLocale().toString(fi.lastModified(), QLocale::ShortFormat));
    l << tr("<b>Path:</b> %1").arg(fi.absoluteFilePath().toHtmlEscaped());
    m_infoLabel->setTextFormat(Qt::RichText);
    m_infoLabel->setText(l.join("<br>"));
    m_stack->setCurrentIndex(PageInfo);
}

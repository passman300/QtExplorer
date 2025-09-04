#ifndef PREVIEWPANEL_H
#define PREVIEWPANEL_H

#include <QCache>
#include <QImage>
#include <QMutex>
#include <QSize>
#include <QString>
#include <QWidget>

class QAudioOutput;
class QFileInfo;
class QLabel;
class QMediaPlayer;
class QPushButton;
class QSlider;
class QStackedWidget;
class QSvgWidget;
class QVideoWidget;
class QPdfDocument;
class QPdfView;
template <typename T> class QFutureWatcher;

// Small mutex-protected LRU cache of thumbnails keyed by path + box size.
class ThumbnailCache
{
public:
    explicit ThumbnailCache(int maxEntries = 512);
    QImage get(const QString &path, QSize box) const; // null image if absent
    void put(const QString &path, QSize box, const QImage &img);
    void clear();

private:
    static QString key(const QString &path, QSize box);
    mutable QMutex m_mutex;
    mutable QCache<QString, QImage> m_cache;
};

class PreviewPanel : public QWidget
{
    Q_OBJECT
public:
    explicit PreviewPanel(QWidget *parent = nullptr);
    ~PreviewPanel() override;

    void showFile(const QString &path);
    void clear();

    // Thread safe, QImageReader based; result fits inside box, EXIF-rotated.
    static QImage loadThumbnail(const QString &path, QSize box);

protected:
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;

private:
    enum Page { PageEmpty, PageImage, PageSvg, PageMedia, PagePdf, PageInfo };
    struct ImageResult {
        QImage image;
        QSize originalSize;
        int request = 0;
        QString path;
    };

    void apply(const QString &path);
    void releaseAll();
    void showImage(const QString &path);
    void showSvg(const QString &path);
    void showMedia(const QString &path, bool video);
    void showPdf(const QString &path);
    void showInfo(const QString &path);
    void updateImagePixmap();
    void updateMediaMeta();
    void updatePdfLabel();
    static QString formatTime(qint64 ms);

    QStackedWidget *m_stack;
    QString m_path;      // latest requested path
    QString m_appliedPath;
    int m_request = 0;

    // image page
    QLabel *m_imageLabel;
    QLabel *m_imageCaption;
    QImage m_image;
    QFutureWatcher<ImageResult> *m_imageWatcher = nullptr;

    // svg page
    QSvgWidget *m_svg;

    // media page
    QMediaPlayer *m_player;
    QAudioOutput *m_audioOut;
    QVideoWidget *m_video;
    QLabel *m_mediaIcon;
    QLabel *m_mediaInfo;
    QPushButton *m_playBtn;
    QSlider *m_seek;
    QLabel *m_timeLabel;
    QSlider *m_volume;
    QString m_mediaFallbackTitle;

    // pdf page
    QWidget *m_pdfPage;
    QLabel *m_pdfPlaceholder;
    QPushButton *m_pdfPrev = nullptr;
    QPushButton *m_pdfNext = nullptr;
    QLabel *m_pdfPageLabel = nullptr;
    QPdfDocument *m_pdfDoc = nullptr;
    QPdfView *m_pdfView = nullptr;

    // info page
    QLabel *m_infoLabel;
};

#endif // PREVIEWPANEL_H

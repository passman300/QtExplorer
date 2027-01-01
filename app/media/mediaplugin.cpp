#include "mediaplugin.h"

#include <QObject>

#ifdef QTX_HAVE_PLAYER
std::unique_ptr<MediaPlayer> makePlayer(QWidget *parent);
#endif
#ifdef QTX_HAVE_PDF
std::unique_ptr<PdfPages> makePages(QWidget *parent);
std::shared_ptr<PdfDocument> loadPdf(std::unique_ptr<QIODevice>);
#endif

class QtMediaPlugin : public QObject, public MediaPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID MediaPlugin_iid)
    Q_INTERFACES(MediaPlugin)
public:
#ifdef QTX_HAVE_PLAYER
    bool hasPlayer() const override { return true; }
    std::unique_ptr<MediaPlayer> createPlayer(QWidget *parent) override { return makePlayer(parent); }
#else
    bool hasPlayer() const override { return false; }
    std::unique_ptr<MediaPlayer> createPlayer(QWidget *) override { return nullptr; }
#endif
#ifdef QTX_HAVE_PDF
    bool hasPdf() const override { return true; }
    std::unique_ptr<PdfPages> createPages(QWidget *parent) override { return makePages(parent); }
    std::shared_ptr<PdfDocument> openPdf(std::unique_ptr<QIODevice> d) override { return loadPdf(std::move(d)); }
#else
    bool hasPdf() const override { return false; }
    std::unique_ptr<PdfPages> createPages(QWidget *) override { return nullptr; }
    std::shared_ptr<PdfDocument> openPdf(std::unique_ptr<QIODevice>) override { return nullptr; }
#endif
};

#include "mediaplugin.moc"

#include "preview/previewloader.h"

#include "core/types.h"
#include "images/imagedecode.h"
#include "images/safefile.h"
#include "preview/textdecode.h"
#include "theme/theme.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QFileInfo>
#include <QImageReader>
#include <QMimeDatabase>
#include <QPlainTextDocumentLayout>
#include <QPluginLoader>
#include <QTextDocument>
#include <QThread>
#include <QThreadPool>

#include <atomic>
#include <mutex>

namespace {

constexpr qint64 kTextBytes = 256 * 1024;
constexpr int kTextLines = 50'000; // a text widget visits every line on the UI thread
constexpr qint64 kAnimationBytes = 64 * 1024 * 1024;
constexpr qint64 kPdfInMemory = 64 * 1024 * 1024;
constexpr qint64 kSvgBytes = 32 * 1024 * 1024;

std::atomic<MediaPlugin *> g_plugin{nullptr};

// Loads Qt Multimedia and Qt PDF, which takes tens of milliseconds the first time. That is
// why it happens here and not on the UI thread.
MediaPlugin *loadMediaPlugin()
{
    static std::once_flag once;
    std::call_once(once, [] {
        // Found next to the program, or in a Qt plugin path. Never unloaded.
        QPluginLoader loader(QStringLiteral("qtxmedia"));
        QObject *root = loader.instance();
        if (!root)
            return;
        root->moveToThread(QCoreApplication::instance()->thread());
        g_plugin = qobject_cast<MediaPlugin *>(root);
    });
    return g_plugin;
}

// Some versions of the type list, like the one in Qt for Windows, spell the name out:
// "Joint Photographic Experts Group".
QString describe(const QMimeType &type)
{
    const QString name = type.name();
    const QString format = name.section(u'/', 1).section(u'+', 0, 0);
    if (name.startsWith(QLatin1String("image/")) && format.size() <= 5 && !format.contains(u'.') && !format.contains(u'-'))
        return QCoreApplication::translate("PreviewPane", "%1 image").arg(format.toUpper());
    return type.comment();
}

// Taking a long document apart costs as much as building it, so a worker does that too.
struct DeleteElsewhere {
    void operator()(QTextDocument *d) const
    {
        if (d->thread() != QThread::currentThread()) {
            d->deleteLater();
            return;
        }
        d->moveToThread(nullptr);
        QThreadPool::globalInstance()->start([d] { delete d; });
    }
};

// Types whose bytes are text, but not text that anyone wants to read.
bool isOpaqueText(const QString &ext)
{
    return ext == QLatin1String("rtf") || ext == QLatin1String("ps") || ext == QLatin1String("eps");
}

} // namespace

MediaPlugin *mediaPlugin() { return g_plugin; }

// ---- animation -------------------------------------------------------------

struct AnimationReader::Source {
    explicit Source(const QByteArray &data) : reader(&buffer)
    {
        buffer.setData(data);
        buffer.open(QIODevice::ReadOnly);
    }
    QBuffer buffer;
    QImageReader reader;
};

AnimationReader::AnimationReader(QByteArray data, QSize box) : data_(std::move(data)), box_(box) {}
AnimationReader::~AnimationReader() = default;

AnimationReader::Frame AnimationReader::next()
{
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!source_) {
            source_ = std::make_unique<Source>(data_);
            if (!acceptableImage(source_->reader))
                return {};
            any_ = false;
        }
        QImage image = source_->reader.read();
        if (!image.isNull()) {
            any_ = true;
            const int delay = source_->reader.nextImageDelay();
            if (image.width() > box_.width() || image.height() > box_.height())
                image = image.scaled(box_, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            // Browsers treat very short delays as a mistake in the file, too.
            return {paintable(std::move(image)), delay < 20 ? 100 : delay};
        }
        source_.reset();
        if (!any_)
            return {};
    }
    return {};
}

// ---- loading ---------------------------------------------------------------

PreviewContent loadPreview(const PreviewRequest &request, const qtx::CancelToken &token)
{
    using Kind = PreviewContent::Kind;
    PreviewContent out;
    const auto done = [&out](Kind kind) {
        out.kind = kind;
        return std::move(out);
    };
    if (request.attrs & qtx::kDir) {
        out.type = QCoreApplication::translate("PreviewPane", "Folder");
        return done(Kind::Info);
    }

    const QString ext = QFileInfo(request.path).suffix().toLower();
    const Tok group = typeToken(ext);
    const QMimeDatabase mimes;
    out.type = describe(mimes.mimeTypeForFile(request.path, QMimeDatabase::MatchExtension));
    if (request.attrs & qtx::kCloudOnly)
        return done(Kind::OnlineOnly);

    SafeFile::Error error = SafeFile::Error::None;
    std::unique_ptr<SafeFile> file = SafeFile::open(request.path, token, &error);
    if (!file)
        return done(error == SafeFile::Error::NotAFile ? Kind::Unsupported : Kind::Failed);

    const QByteArray head = file->peek(16);
    if (head.isEmpty() && (file->error() != QFileDevice::NoError || file->size() > 0))
        return done(Kind::Failed); // opened, but cannot be read

    if (group == Tok::Video || group == Tok::Audio) {
        const bool video = group == Tok::Video;
        if (head.isEmpty())
            return done(Kind::Failed);
        file.reset();
        MediaPlugin *plugin = loadMediaPlugin();
        return done(!plugin || !plugin->hasPlayer() ? Kind::NoPlayer : video ? Kind::Video : Kind::Audio);
    }

    if (ext == QLatin1String("pdf") || head.startsWith("%PDF-")) {
        MediaPlugin *plugin = loadMediaPlugin();
        if (!plugin || !plugin->hasPdf())
            return done(Kind::NoPdf);
        std::unique_ptr<QIODevice> device;
        if (file->size() <= kPdfInMemory) { // so that showing a page never waits for the disk
            auto buffer = std::make_unique<QBuffer>();
            buffer->setData(file->readAll());
            buffer->open(QIODevice::ReadOnly);
            device = std::move(buffer);
        } else {
            device = std::move(file);
        }
        if (token.cancelled())
            return out;
        out.pdf = plugin->openPdf(std::move(device));
        return done(out.pdf ? Kind::Pdf : Kind::Failed);
    }

    if (canDecode(ext)) {
        const bool svg = ext.startsWith(QLatin1String("svg"));
        if (svg && file->size() > kSvgBytes)
            return done(Kind::Failed);
        if (!svg && file->size() <= kAnimationBytes) {
            QImageReader probe(file.get());
            const bool animated = probe.supportsAnimation() && acceptableImage(probe) && probe.imageCount() != 1;
            const QSize size = animated ? probe.size() : QSize();
            file->seek(0);
            if (animated) {
                auto reader = std::make_shared<AnimationReader>(file->readAll(), request.box);
                AnimationReader::Frame first = reader->next();
                if (!first.image.isNull()) {
                    out.image = std::move(first.image);
                    out.dimensions = size;
                    out.animation = std::move(reader);
                    return done(Kind::Animation);
                }
                file->seek(0);
            }
        }
        DecodedImage decoded = decodeImage(*file, request.box, token);
        if (decoded.image.isNull())
            return done(Kind::Failed);
        out.image = std::move(decoded.image);
        out.dimensions = decoded.fullSize;
        out.vector = decoded.vector;
        return done(Kind::Image);
    }

    const QByteArray bytes = file->read(kTextBytes);
    if (token.cancelled())
        return out;
    const bool truncated = bytes.size() == kTextBytes && !file->atEnd();
    if (const QMimeType sniffed = mimes.mimeTypeForData(bytes.left(4096)); out.type.isEmpty() || ext.isEmpty())
        out.type = describe(sniffed);
    const std::optional<QString> text = isOpaqueText(ext) ? std::nullopt : decodeText(bytes, truncated);
    if (!text)
        return done(Kind::Unsupported);
    // Building the document is the slow part of showing text, so it is finished here.
    std::shared_ptr<QTextDocument> document(new QTextDocument, DeleteElsewhere());
    document->setUndoRedoEnabled(false);
    document->setDefaultFont(request.mono);
    document->setDocumentLayout(new QPlainTextDocumentLayout(document.get()));
    QString shown = breakLongLines(*text);
    qsizetype end = -1;
    for (int line = 0; line < kTextLines && (end = shown.indexOf(QLatin1Char('\n'), end + 1)) >= 0;)
        ++line;
    if (end >= 0 && end + 1 < shown.size()) {
        shown.truncate(end);
        out.textLines = kTextLines;
    }
    document->setDocumentMargin(12);
    document->setPlainText(shown);
    document->moveToThread(QCoreApplication::instance()->thread());
    out.text = std::move(document);
    out.textTruncated = truncated;
    return done(Kind::Text);
}

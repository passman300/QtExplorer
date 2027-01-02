#include "images/imagedecode.h"

#include "images/safesvg.h"

#include <QBuffer>
#include <QImageReader>
#include <QSet>

#include <mutex>

namespace {

constexpr int kAllocationLimitMb = 512;            // one decoded image, enforced by Qt itself
constexpr qint64 kMaxPixels = 100'000'000;         // decoded whole before scaling
constexpr qint64 kMaxJpegPixels = 600'000'000;     // scaled while decoding
constexpr qint64 kHeavyPixels = 16'000'000;        // decoded one at a time

bool isVector(const QByteArray &format) { return format.startsWith("svg"); }
bool scalesWhileDecoding(const QByteArray &format) { return format == "jpeg" || format == "jpg"; }

} // namespace

bool acceptableImage(QImageReader &reader)
{
    static std::once_flag once;
    std::call_once(once, [] { QImageReader::setAllocationLimit(kAllocationLimitMb); });
    const QByteArray format = reader.format();
    if (isVector(format))
        return false; // asking for its size already opens the files that it names
    const QSize size = reader.size();
    if (size.isEmpty())
        return false;
    return qint64(size.width()) * size.height()
           <= (scalesWhileDecoding(format) ? kMaxJpegPixels : kMaxPixels);
}

QImage paintable(QImage image)
{
    if (image.isNull())
        return image;
    const auto format = image.hasAlphaChannel() ? QImage::Format_ARGB32_Premultiplied : QImage::Format_RGB32;
    if (image.format() != format)
        image.convertTo(format);
    return image;
}

DecodedImage decodeImage(QIODevice &device, QSize box, const qtx::CancelToken &token)
{
    DecodedImage out;
    if (box.isEmpty())
        return out;
    QImageReader reader(&device);
    const QByteArray format = reader.format(); // told by the contents, whatever the name says
    out.vector = isVector(format);
    QBuffer svg;
    if (out.vector) {
        svg.setData(selfContainedSvg(device, token));
        svg.open(QIODevice::ReadOnly);
        reader.setDevice(&svg);
        reader.setFormat("svg");
    }
    // The size of a vector image costs nothing until it is drawn, and then the box counts.
    if (!(out.vector ? !reader.size().isEmpty() : acceptableImage(reader)) || token.cancelled())
        return {};

    const QSize stored = reader.size();
    reader.setAutoTransform(true);
    const bool turned = reader.transformation() & QImageIOHandler::TransformationRotate90;
    const QSize storedBox = turned ? box.transposed() : box;
    if (out.vector || stored.width() > storedBox.width() || stored.height() > storedBox.height()) {
        // A very long image would otherwise round to nothing.
        reader.setScaledSize(stored.scaled(storedBox, Qt::KeepAspectRatio).expandedTo(QSize(1, 1)));
        if (scalesWhileDecoding(format))
            reader.setQuality(49); // the faster transform; the result is scaled down anyway
    }

    // Large bitmaps take turns, so that a folder of them cannot exhaust memory.
    static std::timed_mutex heavy;
    std::unique_lock turn(heavy, std::defer_lock);
    if (!out.vector && !scalesWhileDecoding(format)
        && qint64(stored.width()) * stored.height() > kHeavyPixels) {
        while (!turn.try_lock_for(std::chrono::milliseconds(20))) {
            if (token.cancelled())
                return {};
        }
    }

    QImage image = reader.read();
    if (image.isNull() || token.cancelled())
        return {};
    if (image.width() > box.width() || image.height() > box.height()) // a decoder that ignored the size
        image = image.scaled(box, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    out.fullSize = turned ? stored.transposed() : stored;
    out.image = paintable(std::move(image));
    out.image.setDevicePixelRatio(1);
    return out;
}

bool canDecode(QStringView extension)
{
    static const QSet<QString> known = [] {
        QSet<QString> s;
        for (const QByteArray &f : QImageReader::supportedImageFormats())
            s.insert(QString::fromLatin1(f).toLower());
        s.remove(QStringLiteral("pdf")); // the PDF image plugin: shown by the PDF preview instead
        return s;
    }();
    return known.contains(extension.toString().toLower());
}

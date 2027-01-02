#pragma once

#include "core/jobs.h"

#include <QImage>
#include <QSize>

class QImageReader;
class QIODevice;

struct DecodedImage {
    QImage image;   // upright, at most as large as the box, RGB32 or premultiplied ARGB32
    QSize fullSize; // upright size in the file; for a vector image its natural size
    bool vector = false;
};

// Decodes to fit the box (device pixels); only vector images are enlarged. The declared size
// is checked from the header before any pixel memory is used. A null image means that the
// data is damaged, too large or of an unknown format. Blocking: never on the UI thread.
DecodedImage decodeImage(QIODevice &, QSize box, const qtx::CancelToken &);

// True for a bitmap whose declared size is known and within what this program is willing to
// decode. Never for an SVG, which only decodeImage() may open.
bool acceptableImage(QImageReader &);
// Ready for painting without a conversion on the UI thread.
QImage paintable(QImage);
// True if Qt has a decoder for files with this extension (without its dot, any case).
bool canDecode(QStringView extension);

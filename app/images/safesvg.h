#pragma once

#include "core/jobs.h"

#include <QByteArray>

class QIODevice;

// Qt's SVG renderer opens whatever file an SVG names: pictures, style sheets. This returns
// the document (which may be compressed, as in .svgz) as plain XML that can only refer to
// its own elements ("#id") and to bitmaps that it contains. Empty if it is damaged or too
// large. Blocking.
QByteArray selfContainedSvg(QIODevice &, const qtx::CancelToken &);

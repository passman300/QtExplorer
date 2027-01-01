#pragma once

#include "core/jobs.h"
#include "media/mediaplugin.h"

#include <QFont>
#include <QImage>
#include <QSize>
#include <QString>

#include <memory>

class QTextDocument;

// What one file turned into. Made on a worker, shown by PreviewPane.
struct PreviewContent {
    enum class Kind : uint8_t {
        Info,        // a folder: details only
        Image,
        Animation,
        Text,
        Video,
        Audio,
        Pdf,
        Unsupported, // "No preview for this type."
        Failed,      // "This file couldn't be previewed."
        NoPlayer,    // the media plugin or the Qt module is missing
        NoPdf,
        OnlineOnly,  // reading it would download it
    } kind = Kind::Info;
    QString type;     // "PNG image"
    QSize dimensions; // empty if unknown
    QImage image;
    bool vector = false;
    std::shared_ptr<class AnimationReader> animation;
    std::shared_ptr<QTextDocument> text;
    bool textTruncated = false; // after 256 KB
    int textLines = 0;          // or after this many lines, if not 0
    std::shared_ptr<PdfDocument> pdf;
};

// Decodes an animation frame by frame. One caller at a time, on any thread.
class AnimationReader {
public:
    AnimationReader(QByteArray data, QSize box);
    ~AnimationReader();
    struct Frame {
        QImage image;
        int delayMs = 0;
    };
    Frame next(); // starts again after the last frame; null if the data is damaged

private:
    const QByteArray data_;
    const QSize box_;
    struct Source;
    std::unique_ptr<Source> source_;
    bool any_ = false;
};

struct PreviewRequest {
    QString path;
    quint16 attrs = 0;
    QSize box;  // device pixels available for an image
    QFont mono; // for text
};

// Blocking; for a worker. Gives up early once the token is cancelled.
PreviewContent loadPreview(const PreviewRequest &, const qtx::CancelToken &);

// The plugin once a load has needed it, otherwise null. Any thread.
MediaPlugin *mediaPlugin();

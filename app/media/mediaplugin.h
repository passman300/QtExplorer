#pragma once

#include <QIODevice>
#include <QStringList>
#include <QtPlugin>

#include <functional>
#include <memory>

class QWidget;

// What the preview needs from Qt Multimedia and Qt PDF. They live in a plugin of their own,
// loaded at the first preview that needs them, so that starting the program never pays for
// them. The plugin has no controls and no theme: those belong to the application.

class MediaPlayer { // UI thread
public:
    virtual ~MediaPlayer() = default;
    virtual QWidget *surface() = 0; // for video; owned by the parent given to createPlayer()
    virtual void open(const QString &path, bool video) = 0; // never starts to play by itself
    virtual void close() = 0;                               // also lets go of the file
    virtual void play() = 0;
    virtual void pause() = 0;
    virtual void seek(qint64 ms) = 0;
    virtual void setVolume(double linear) = 0; // 0 .. 1

    std::function<void(bool)> onPlaying;
    std::function<void(qint64)> onPosition, onLength; // ms
    std::function<void(QStringList)> onInfo;          // title, artist, album, bit rate; what is known
    std::function<void()> onFailed;
};

class PdfDocument {
public:
    virtual ~PdfDocument() = default;
};

class PdfPages { // UI thread
public:
    virtual ~PdfPages() = default;
    virtual QWidget *widget() = 0; // owned by the parent given to createPages()
    virtual void setDocument(std::shared_ptr<PdfDocument>) = 0; // null closes
    virtual int page() const = 0;                               // from 0
    virtual int pageCount() const = 0;
    virtual void setPage(int) = 0;
    virtual void setFitWidth(bool) = 0; // otherwise the whole page fits

    std::function<void()> onPageChanged;
};

class MediaPlugin {
public:
    virtual ~MediaPlugin() = default;
    // Null if this build has no Qt Multimedia or no Qt PDF.
    virtual std::unique_ptr<MediaPlayer> createPlayer(QWidget *parent) = 0;
    virtual std::unique_ptr<PdfPages> createPages(QWidget *parent) = 0;
    virtual bool hasPlayer() const = 0;
    virtual bool hasPdf() const = 0;
    // Any thread, and slow. Null if the file is damaged or needs a password. The result may
    // be used and destroyed on the UI thread only, or on this one if it is never handed over.
    virtual std::shared_ptr<PdfDocument> openPdf(std::unique_ptr<QIODevice>) = 0;
};
#define MediaPlugin_iid "QtExplorer.MediaPlugin/1"
Q_DECLARE_INTERFACE(MediaPlugin, MediaPlugin_iid)

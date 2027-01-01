#pragma once

#include "core/jobs.h"
#include "preview/previewloader.h"
#include "theme/theme.h"

#include <QFrame>
#include <QPixmap>
#include <QTextEdit>
#include <QTimer>
#include <QWidget>

class FlatButton;
class QLabel;
class QPlainTextEdit;
class QSlider;

// The parts of PreviewPane, one for each kind of content.

// 2 px at the top while something loads for longer than 150 ms.
class BusyBar : public QWidget {
public:
    explicit BusyBar(QWidget *parent);
    void setBusy(bool);

protected:
    void paintEvent(QPaintEvent *) override;
    void timerEvent(QTimerEvent *) override;

private:
    int timer_ = 0, step_ = 0;
};

// An image, centred and never enlarged beyond its pixels. Plays animations by decoding one
// frame ahead on a worker.
class ImageCanvas : public QWidget {
    Q_OBJECT
public:
    ImageCanvas(qtx::Jobs &, QWidget *parent);
    ~ImageCanvas() override;
    void setImage(const QImage &, QSize fullSize, bool vector);
    void play(std::shared_ptr<AnimationReader>);
    void clear();
    bool hasImage() const { return !pixmap_.isNull(); }

protected:
    void paintEvent(QPaintEvent *) override;

private:
    void nextFrame();
    void decode();
    qtx::Jobs &jobs_;
    QPixmap pixmap_;
    QSize fullSize_;
    bool vector_ = false;
    std::shared_ptr<AnimationReader> animation_;
    qtx::CancelToken playing_;
    AnimationReader::Frame next_;
    bool decoding_ = false, due_ = false;
    QTimer timer_;
};

class TextPanel : public QWidget {
    Q_OBJECT
public:
    explicit TextPanel(QWidget *parent);
    ~TextPanel() override;
    void setDocument(std::shared_ptr<QTextDocument>, bool truncated, int lines);
    void clear();
    QPlainTextEdit *edit() const { return edit_; }

private:
    QPlainTextEdit *edit_;
    QLabel *footer_;
    std::shared_ptr<QTextDocument> document_, empty_;
};

class PlayerPanel : public QWidget {
    Q_OBJECT
public:
    PlayerPanel(MediaPlugin &, QWidget *parent);
    void open(const QString &path, bool video);
    void close();
    void togglePlay();

Q_SIGNALS:
    void lengthKnown(qint64 ms);
    void failed();

private:
    void updateTime();
    QLabel *info_, *icon_, *time_;
    QWidget *surface_;
    FlatButton *play_;
    QSlider *seek_, *volume_;
    QString fallbackTitle_;
    qint64 position_ = 0, length_ = 0;
    bool playing_ = false;
    std::unique_ptr<MediaPlayer> player_; // before the widgets go
};

class PdfPanel : public QWidget {
    Q_OBJECT
public:
    PdfPanel(MediaPlugin &, QWidget *parent);
    void setDocument(std::shared_ptr<PdfDocument>);
    void step(int pages);
    QString pageText() const;

private:
    void sync();
    QLabel *page_;
    FlatButton *previous_, *next_, *fitWidth_;
    std::unique_ptr<PdfPages> pages_;
};

// File name and facts, selectable, as tall as its text.
class DetailsText : public QTextEdit {
    Q_OBJECT
public:
    explicit DetailsText(QWidget *parent);
    void setDetails(const QString &name, const QVector<std::pair<QString, QString>> &rows);

protected:
    void resizeEvent(QResizeEvent *) override;
    void wheelEvent(QWheelEvent *) override;

private:
    void render();
    void fit();
    QString name_;
    QVector<std::pair<QString, QString>> rows_;
};

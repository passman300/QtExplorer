#pragma once

#include "core/jobs.h"
#include "preview/previewloader.h"

#include <QElapsedTimer>
#include <QTimer>
#include <QVector>
#include <QWidget>

class BusyBar;
class DetailsText;
class ImageCanvas;
class PdfPanel;
class PlayerPanel;
class QLabel;
class QStackedWidget;
class TextPanel;

// Shows what is selected. Everything about the file is found out on a worker, 80 ms after the
// selection has settled; a newer selection cancels the older one. While hidden it holds no
// file and no image, and loads the latest selection when it is shown again.
class PreviewPane : public QWidget {
    Q_OBJECT
public:
    struct Item {
        QString path;
        quint16 attrs = 0;
        quint64 size = 0;
        qint64 mtimeMs = 0;
        bool operator==(const Item &) const = default;
    };
    explicit PreviewPane(qtx::Jobs &, QWidget *parent = nullptr);
    ~PreviewPane() override;

    using QWidget::show;
    void show(const QVector<Item> &selection);
    void showSummary(qsizetype items, quint64 bytes); // of more than one
    // Also lets go of the file at once, which an operation on it needs on Windows.
    void clear();

    // Enlarged: the owner gives the pane the content area. It then shows little besides the
    // content, and reports the keys that browse and close.
    void setEnlarged(bool);
    bool isEnlarged() const { return enlarged_; }

    // For tests and the owner's status.
    PreviewContent::Kind kind() const { return kind_; }
    bool isLoading() const { return loading_ || settle_.isActive(); }
    QString message() const;
    QString detailsText() const;
    QSize sizeHint() const override { return {320, 480}; }
    QSize minimumSizeHint() const override { return {240, 200}; }

Q_SIGNALS:
    void loaded(QString path);          // its preview, or the reason for none, is on screen
    void closeEnlargedRequested();      // Space or Esc while enlarged
    void browseRequested(Qt::Key key);  // an arrow, Home, End or page key while enlarged

protected:
    void showEvent(QShowEvent *) override;
    void hideEvent(QHideEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    bool eventFilter(QObject *, QEvent *) override;
    void paintEvent(QPaintEvent *) override;

private:
    void load();
    void present(const Item &, PreviewContent);
    void presentSummary(qsizetype items, quint64 bytes);
    void showMessage(const QString &);
    void release(); // the content: image, document, player
    void updateDetails();
    void watchKeys(QWidget *);
    bool enlargedKey(QKeyEvent *, QObject *target);
    QSize imageBox() const;
    void sharpen(); // decode again after the pane has grown

    qtx::Jobs &jobs_;
    qtx::CancelToken life_, token_;
    int running_ = 0; // loads that have not returned, cancelled ones included
    QVector<Item> selection_;
    QTimer settle_, slow_, grown_;
    bool loading_ = false, enlarged_ = false;
    PreviewContent::Kind kind_ = PreviewContent::Kind::Info;
    bool shown_ = false; // the details belong to selection_
    QString type_, length_;
    QSize dimensions_, decodedFor_;
    bool vector_ = false;

    BusyBar *busy_;
    QStackedWidget *stack_;
    QLabel *message_;
    ImageCanvas *image_;
    TextPanel *text_ = nullptr; // these three are made when first needed
    PlayerPanel *player_ = nullptr;
    PdfPanel *pdf_ = nullptr;
    DetailsText *details_;
};

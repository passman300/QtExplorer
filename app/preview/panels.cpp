#include "preview/panels.h"

#include "theme/icons.h"
#include "theme/controls.h"
#include "view/format.h"

#include <QPainter>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextDocumentLayout>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QSlider>
#include <QStyle>
#include <QTextDocument>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <cmath>

namespace {

void setSmallText(QLabel *label)
{
    const auto apply = [label] {
        label->setFont(Theme::instance().font(TextStyle::Small));
        QPalette p = label->palette();
        p.setColor(QPalette::WindowText, tok(Tok::Text2));
        label->setPalette(p);
    };
    apply();
    QObject::connect(&Theme::instance(), &Theme::changed, label, apply);
}

// Flat, and jumps to where it is clicked instead of a page closer.
class ClickSlider : public QSlider {
public:
    explicit ClickSlider(QWidget *parent) : QSlider(Qt::Horizontal, parent)
    {
        setMinimumWidth(48);
        connect(&Theme::instance(), &Theme::changed, this, [this] { update(); });
    }
    QSize sizeHint() const override { return {84, 24}; }

protected:
    static constexpr int kHandle = 12;
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        const int y = height() / 2, span = width() - kHandle;
        const int x = QStyle::sliderPositionFromValue(minimum(), maximum(), sliderPosition(), span);
        p.fillRect(kHandle / 2, y - 2, span, 4, tok(Tok::Line));
        p.fillRect(kHandle / 2, y - 2, x, 4, tok(Tok::Accent));
        if (maximum() == minimum())
            return; // nothing to move through yet
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(hasFocus() ? QPen(tok(Tok::Focus), 2) : QPen(Qt::NoPen));
        p.setBrush(tok(hasFocus() ? Tok::Surface : Tok::Accent));
        p.drawEllipse(QRectF(x + 1, y - kHandle / 2 + 1, kHandle - 2, kHandle - 2));
    }
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton || maximum() == minimum())
            return;
        setSliderDown(true);
        mouseMoveEvent(event);
    }
    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!isSliderDown())
            return;
        setSliderPosition(QStyle::sliderValueFromPosition(minimum(), maximum(), int(event->position().x()) - kHandle / 2,
                                                          qMax(1, width() - kHandle)));
        triggerAction(SliderMove);
    }
    void mouseReleaseEvent(QMouseEvent *) override { setSliderDown(false); }
};

} // namespace

// ---- BusyBar -----------------------------------------------------------------

BusyBar::BusyBar(QWidget *parent) : QWidget(parent) { setFixedHeight(2); }

void BusyBar::setBusy(bool busy)
{
    if (busy && !timer_) {
        timer_ = startTimer(33);
    } else if (!busy && timer_) {
        killTimer(timer_);
        timer_ = 0;
    }
    update();
}

void BusyBar::paintEvent(QPaintEvent *)
{
    if (!timer_)
        return;
    const int part = qMax(24, width() / 4);
    QPainter(this).fillRect(step_ % (width() + part) - part, 0, part, 2, tok(Tok::Accent));
}

void BusyBar::timerEvent(QTimerEvent *)
{
    step_ += 8;
    update();
}

// ---- ImageCanvas -------------------------------------------------------------

ImageCanvas::ImageCanvas(qtx::Jobs &jobs, QWidget *parent) : QWidget(parent), jobs_(jobs)
{
    timer_.setSingleShot(true);
    timer_.setTimerType(Qt::PreciseTimer);
    connect(&timer_, &QTimer::timeout, this, &ImageCanvas::nextFrame);
    setAccessibleName(tr("Image preview"));
}

ImageCanvas::~ImageCanvas() { playing_.cancel(); }

void ImageCanvas::clear()
{
    playing_.cancel();
    timer_.stop();
    animation_.reset();
    next_ = {};
    decoding_ = due_ = false;
    pixmap_ = {};
    update();
}

void ImageCanvas::setImage(const QImage &image, QSize fullSize, bool vector)
{
    clear();
    pixmap_ = QPixmap::fromImage(image, Qt::NoFormatConversion);
    fullSize_ = fullSize;
    vector_ = vector;
}

void ImageCanvas::play(std::shared_ptr<AnimationReader> animation)
{
    animation_ = std::move(animation);
    playing_ = {};
    decode();
    timer_.start(100);
}

void ImageCanvas::decode()
{
    decoding_ = true;
    jobs_.run(qtx::Lane::Cpu, playing_, [this, jobs = &jobs_, reader = animation_](const qtx::CancelToken &token) {
        const AnimationReader::Frame frame = reader->next();
        jobs->post(token, [this, frame] {
            decoding_ = false;
            next_ = frame;
            if (due_)
                nextFrame();
        });
    });
}

void ImageCanvas::nextFrame()
{
    due_ = decoding_; // a slow frame is shown as soon as it is there
    if (decoding_ || next_.image.isNull())
        return;
    pixmap_ = QPixmap::fromImage(next_.image, Qt::NoFormatConversion);
    update();
    timer_.start(next_.delayMs);
    decode();
}

void ImageCanvas::paintEvent(QPaintEvent *)
{
    if (pixmap_.isNull())
        return;
    QPainter p(this);
    const qreal dpr = devicePixelRatioF();
    QSizeF size = QSizeF(pixmap_.size()) / dpr;
    const QSizeF limit = vector_ ? QSizeF(this->size()) : QSizeF(fullSize_) / dpr;
    const QSizeF room(qMin(limit.width(), qreal(width())), qMin(limit.height(), qreal(height())));
    const QSizeF fitted = size.scaled(room, Qt::KeepAspectRatio);
    if (std::abs(fitted.width() - size.width()) > 1 || std::abs(fitted.height() - size.height()) > 1) {
        size = fitted; // until it has been decoded again for the new size
        p.setRenderHint(QPainter::SmoothPixmapTransform);
    }
    const QPointF at(std::round((width() - size.width()) / 2 * dpr) / dpr,
                     std::round((height() - size.height()) / 2 * dpr) / dpr);
    p.drawPixmap(QRectF(at, size), pixmap_, QRectF(pixmap_.rect()));
}

// ---- TextPanel ---------------------------------------------------------------

TextPanel::TextPanel(QWidget *parent) : QWidget(parent)
{
    auto *column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    edit_ = new QPlainTextEdit(this);
    edit_->setReadOnly(true);
    edit_->setFrameShape(QFrame::NoFrame);
    edit_->setLineWrapMode(QPlainTextEdit::NoWrap);
    edit_->setAccessibleName(tr("Text preview"));
    edit_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    footer_ = new QLabel(tr("Showing the first 256 KB"), this);
    footer_->setContentsMargins(12, 4, 12, 4);
    setSmallText(footer_);
    column->addWidget(edit_, 1);
    column->addWidget(footer_);
    empty_ = std::make_shared<QTextDocument>();
    empty_->setDocumentLayout(new QPlainTextDocumentLayout(empty_.get()));
    document_ = empty_;
    edit_->setDocument(empty_.get());
}

// The editor has a cursor in the document, and a worker takes the document apart.
TextPanel::~TextPanel() { delete edit_; }

void TextPanel::setDocument(std::shared_ptr<QTextDocument> document, bool truncated, int lines)
{
    edit_->setDocument(document.get());
    edit_->setFont(document->defaultFont());
    edit_->setTabStopDistance(4 * QFontMetricsF(document->defaultFont()).horizontalAdvance(QLatin1Char(' ')));
    document_ = std::move(document);
    footer_->setText(lines ? tr("Showing the first %L1 lines").arg(lines) : tr("Showing the first 256 KB"));
    footer_->setVisible(truncated || lines);
}

void TextPanel::clear()
{
    edit_->setDocument(empty_.get());
    document_ = empty_;
}

// ---- PlayerPanel -------------------------------------------------------------

PlayerPanel::PlayerPanel(MediaPlugin &plugin, QWidget *parent) : QWidget(parent), player_(plugin.createPlayer(this))
{
    surface_ = player_->surface();
    surface_->setMinimumHeight(80);
    icon_ = new QLabel(this);
    icon_->setAlignment(Qt::AlignCenter);
    const auto setIcon = [this] {
        icon_->setPixmap(glyphPixmap(Glyph::AudioFile, tok(Tok::Audio), 64, devicePixelRatioF()));
    };
    setIcon();
    connect(&Theme::instance(), &Theme::changed, this, setIcon);
    info_ = new QLabel(this);
    info_->setAlignment(Qt::AlignCenter);
    info_->setWordWrap(true);
    info_->setTextFormat(Qt::PlainText);
    info_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    info_->setContentsMargins(12, 8, 12, 8);

    play_ = new FlatButton(Glyph::None, tr("Play"), this);
    play_->setSmall(true);
    play_->setFixedWidth(QFontMetrics(Theme::instance().font(TextStyle::Small))
                             .horizontalAdvance(tr("Pause")) + 20);
    seek_ = new ClickSlider(this);
    seek_->setAccessibleName(tr("Position"));
    seek_->setSingleStep(5000);
    seek_->setPageStep(30000);
    time_ = new QLabel(this);
    setSmallText(time_);
    volume_ = new ClickSlider(this);
    volume_->setRange(0, 100);
    volume_->setValue(70);
    volume_->setFixedWidth(64);
    volume_->setToolTip(tr("Volume"));
    volume_->setAccessibleName(tr("Volume"));

    auto *column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    column->addWidget(surface_, 1);
    column->addStretch(0);
    column->addWidget(icon_);
    column->addWidget(info_);
    column->addStretch(0);
    auto *row = new QHBoxLayout;
    row->setContentsMargins(8, 4, 12, 4);
    row->setSpacing(8);
    row->addWidget(play_);
    row->addWidget(seek_, 1);
    row->addWidget(time_);
    row->addWidget(volume_);
    column->addLayout(row);

    connect(play_, &QAbstractButton::clicked, this, &PlayerPanel::togglePlay);
    connect(seek_, &QSlider::actionTriggered, this, [this] { player_->seek(seek_->sliderPosition()); });
    connect(volume_, &QSlider::valueChanged, this, [this](int v) { player_->setVolume(v / 100.0); });
    player_->setVolume(0.7);
    player_->onPlaying = [this](bool on) {
        playing_ = on;
        play_->setText(on ? tr("Pause") : tr("Play"));
    };
    player_->onPosition = [this](qint64 ms) {
        position_ = ms;
        if (!seek_->isSliderDown())
            seek_->setValue(int(qMin<qint64>(ms, INT_MAX)));
        updateTime();
    };
    player_->onLength = [this](qint64 ms) {
        length_ = ms;
        seek_->setRange(0, int(qMin<qint64>(ms, INT_MAX)));
        updateTime();
        Q_EMIT lengthKnown(ms);
    };
    player_->onInfo = [this](QStringList lines) {
        if (lines.value(0).isEmpty())
            lines[0] = fallbackTitle_;
        lines.removeAll(QString());
        info_->setText(lines.join(QLatin1Char('\n')));
    };
    player_->onFailed = [this] { Q_EMIT failed(); };
}

void PlayerPanel::open(const QString &path, bool video)
{
    fallbackTitle_ = QFileInfo(path).completeBaseName();
    position_ = length_ = 0;
    seek_->setRange(0, 0);
    updateTime();
    info_->setText(fallbackTitle_);
    surface_->setVisible(video);
    icon_->setVisible(!video);
    info_->setVisible(!video);
    auto *column = static_cast<QVBoxLayout *>(layout());
    column->setStretch(1, video ? 0 : 1);
    column->setStretch(4, video ? 0 : 1);
    player_->open(path, video);
}

void PlayerPanel::close() { player_->close(); }

void PlayerPanel::togglePlay()
{
    if (playing_)
        player_->pause();
    else
        player_->play();
}

void PlayerPanel::updateTime()
{
    time_->setText(formatLength(position_) + QStringLiteral(" / ") + formatLength(length_));
}

// ---- PdfPanel ----------------------------------------------------------------

PdfPanel::PdfPanel(MediaPlugin &plugin, QWidget *parent) : QWidget(parent), pages_(plugin.createPages(this))
{
    previous_ = new FlatButton(Glyph::None, tr("Previous"), this);
    next_ = new FlatButton(Glyph::None, tr("Next"), this);
    fitWidth_ = new FlatButton(Glyph::None, tr("Fit width"), this);
    for (FlatButton *b : {previous_, next_, fitWidth_})
        b->setSmall(true);
    fitWidth_->setCheckable(true);
    fitWidth_->setChecked(true);
    page_ = new QLabel(this);
    page_->setAlignment(Qt::AlignCenter);
    setSmallText(page_);
    pages_->widget()->setAccessibleName(tr("PDF preview"));

    auto *column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    column->addWidget(pages_->widget(), 1);
    auto *row = new QHBoxLayout;
    row->setContentsMargins(8, 4, 8, 4);
    row->setSpacing(4);
    row->addWidget(previous_);
    row->addWidget(page_, 1);
    row->addWidget(next_);
    row->addWidget(fitWidth_);
    column->addLayout(row);

    connect(previous_, &QAbstractButton::clicked, this, [this] { step(-1); });
    connect(next_, &QAbstractButton::clicked, this, [this] { step(1); });
    connect(fitWidth_, &QAbstractButton::toggled, this, [this](bool on) { pages_->setFitWidth(on); });
    pages_->onPageChanged = [this] { sync(); };
}

void PdfPanel::setDocument(std::shared_ptr<PdfDocument> document) { pages_->setDocument(std::move(document)); }

void PdfPanel::step(int by) { pages_->setPage(pages_->page() + by); }

QString PdfPanel::pageText() const { return page_->text(); }

void PdfPanel::sync()
{
    const int page = pages_->page(), count = pages_->pageCount();
    page_->setText(count ? tr("Page %L1 of %L2").arg(page + 1).arg(count) : QString());
    previous_->setEnabled(page > 0);
    next_->setEnabled(page + 1 < count);
}

// ---- DetailsText -------------------------------------------------------------

DetailsText::DetailsText(QWidget *parent) : QTextEdit(parent)
{
    setReadOnly(true);
    setFrameShape(QFrame::NoFrame);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    setTabChangesFocus(true);
    setAccessibleName(tr("Details"));
    document()->setDocumentMargin(12);
    connect(&Theme::instance(), &Theme::changed, this, &DetailsText::render);
}

void DetailsText::setDetails(const QString &name, const QVector<std::pair<QString, QString>> &rows)
{
    if (name == name_ && rows == rows_)
        return;
    name_ = name;
    rows_ = rows;
    render();
}

void DetailsText::render()
{
    setFont(Theme::instance().font(TextStyle::Body));
    QString html = QStringLiteral("<p style='font-size:16px;font-weight:600;color:%1;margin:0'>%2</p>")
                       .arg(tok(Tok::Text).name(), name_.toHtmlEscaped());
    if (!rows_.isEmpty()) {
        html += QStringLiteral("<table cellspacing=0 cellpadding=0 width='100%' style='margin-top:8px'>");
        for (const auto &[label, value] : rows_)
            html += QStringLiteral("<tr><td width=88 style='font-size:12px;color:%1;padding-bottom:4px'>%2</td>"
                                   "<td style='color:%3;padding-bottom:4px'>%4</td></tr>")
                        .arg(tok(Tok::Text2).name(), label.toHtmlEscaped(), tok(Tok::Text).name(), value.toHtmlEscaped());
        html += QStringLiteral("</table>");
    }
    setHtml(html);
    fit();
}

void DetailsText::fit()
{
    document()->setTextWidth(viewport()->width());
    setFixedHeight(qMin(int(std::ceil(document()->size().height())), 360));
}

void DetailsText::resizeEvent(QResizeEvent *event)
{
    QTextEdit::resizeEvent(event);
    if (event->size().width() != event->oldSize().width())
        fit();
}

void DetailsText::wheelEvent(QWheelEvent *event) { event->ignore(); }

#include "preview/previewpane.h"

#include "core/types.h"
#include "theme/icons.h"
#include "theme/controls.h"
#include "view/format.h"
#include "preview/panels.h"

#include <QPainter>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QKeyEvent>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSlider>
#include <QStackedWidget>
#include <QVBoxLayout>

using Kind = PreviewContent::Kind;

namespace {
constexpr int kSettleMs = 80, kSlowMs = 150;
constexpr int kMaxRunning = 4; // loads that hang on a dead share must not use up the workers
}

PreviewPane::PreviewPane(qtx::Jobs &jobs, QWidget *parent) : QWidget(parent), jobs_(jobs)
{
    auto *column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    busy_ = new BusyBar(this);
    stack_ = new QStackedWidget(this);
    message_ = new QLabel(stack_);
    message_->setAlignment(Qt::AlignCenter);
    message_->setWordWrap(true);
    message_->setMargin(24);
    message_->setTextFormat(Qt::PlainText);
    image_ = new ImageCanvas(jobs, stack_);
    stack_->addWidget(message_);
    stack_->addWidget(image_);
    details_ = new DetailsText(this);
    column->addWidget(busy_);
    column->addWidget(stack_, 1);
    column->addWidget(details_);

    for (QTimer *t : {&settle_, &slow_, &grown_})
        t->setSingleShot(true);
    settle_.setInterval(kSettleMs);
    slow_.setInterval(kSlowMs);
    grown_.setInterval(150);
    connect(&settle_, &QTimer::timeout, this, &PreviewPane::load);
    connect(&grown_, &QTimer::timeout, this, &PreviewPane::sharpen);
    connect(&slow_, &QTimer::timeout, this, [this] { // the old content is not kept longer than this
        release();
        showMessage({});
        updateDetails();
        busy_->setBusy(true);
    });
    image_->installEventFilter(this);
    watchKeys(details_);

    const auto colours = [this] {
        QPalette p = message_->palette();
        p.setColor(QPalette::WindowText, tok(Tok::Text2));
        message_->setPalette(p);
        message_->setFont(Theme::instance().font(TextStyle::Body));
        update();
    };
    colours();
    connect(&Theme::instance(), &Theme::changed, this, colours);
    clear();
}

PreviewPane::~PreviewPane()
{
    life_.cancel();
    token_.cancel();
    // The panels use members of this class when they close.
    if (player_)
        player_->disconnect(this);
}

void PreviewPane::show(const QVector<Item> &selection)
{
    if (selection.isEmpty()) {
        clear();
        return;
    }
    if (selection == selection_)
        return;
    selection_ = selection;
    token_.cancel();
    loading_ = false;
    shown_ = false;
    grown_.stop();
    if (player_)
        player_->close(); // silence now, not in 80 ms
    if (isVisible()) {
        settle_.start(kSettleMs);
        slow_.start(kSettleMs + kSlowMs);
    }
}

void PreviewPane::clear()
{
    token_.cancel();
    settle_.stop();
    slow_.stop();
    grown_.stop();
    loading_ = false;
    busy_->setBusy(false);
    selection_.clear();
    release();
    kind_ = Kind::Info;
    showMessage(tr("Select a file to preview it."));
    updateDetails();
}

void PreviewPane::release()
{
    image_->clear();
    if (text_)
        text_->clear();
    if (player_)
        player_->close();
    if (pdf_)
        pdf_->setDocument(nullptr);
    type_.clear();
    length_.clear();
    dimensions_ = decodedFor_ = {};
}

QSize PreviewPane::imageBox() const
{
    const QSize room = stack_->size().expandedTo(QSize(64, 64));
    return (QSizeF(room) * devicePixelRatioF()).toSize();
}

void PreviewPane::load()
{
    if (selection_.isEmpty())
        return;
    if (selection_.size() > 1) {
        quint64 bytes = 0;
        for (const Item &item : std::as_const(selection_)) {
            if (item.size != UINT64_MAX) // a folder whose size is not known yet
                bytes += item.size;
        }
        presentSummary(selection_.size(), bytes);
        return;
    }
    if (running_ >= kMaxRunning) { // every one of them hangs; look again when one may be back
        settle_.start(500);
        return;
    }
    const Item item = selection_.front();
    PreviewRequest request;
    request.path = item.path;
    request.attrs = item.attrs;
    request.box = imageBox();
    request.mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    request.mono.setPixelSize(12);

    token_ = {};
    loading_ = true;
    ++running_;
    jobs_.run(qtx::Lane::Io, life_, [this, jobs = &jobs_, life = life_, token = token_, item, request](const qtx::CancelToken &) {
        auto content = std::make_shared<PreviewContent>();
        if (!token.cancelled())
            *content = loadPreview(request, token);
        jobs->post(life, [this, token, item, box = request.box, content] {
            --running_;
            if (token.cancelled())
                return;
            decodedFor_ = box;
            present(item, std::move(*content));
        });
    });
}

void PreviewPane::present(const Item &item, PreviewContent content)
{
    const QSize box = decodedFor_;
    loading_ = false;
    slow_.stop();
    busy_->setBusy(false);
    release();
    decodedFor_ = box;
    kind_ = content.kind;
    type_ = content.type;
    dimensions_ = content.dimensions;
    vector_ = content.vector;
    shown_ = true;

    switch (content.kind) {
    case Kind::Info: {
        showMessage({});
        const qreal dpr = devicePixelRatioF();
        message_->setPixmap(glyphPixmap(Glyph::Folder, tok(Tok::Folder), 64, dpr));
        break;
    }
    case Kind::Image:
    case Kind::Animation:
        image_->setImage(content.image, content.dimensions, content.vector);
        if (content.animation)
            image_->play(std::move(content.animation));
        stack_->setCurrentWidget(image_);
        break;
    case Kind::Text:
        if (!text_) {
            text_ = new TextPanel(stack_);
            stack_->addWidget(text_);
            watchKeys(text_->edit());
        }
        text_->setDocument(std::move(content.text), content.textTruncated, content.textLines);
        stack_->setCurrentWidget(text_);
        break;
    case Kind::Video:
    case Kind::Audio:
        if (!player_) {
            player_ = new PlayerPanel(*mediaPlugin(), stack_);
            stack_->addWidget(player_);
            for (QWidget *child : player_->findChildren<QWidget *>())
                watchKeys(child);
            connect(player_, &PlayerPanel::lengthKnown, this, [this](qint64 ms) {
                length_ = formatLength(ms);
                updateDetails();
            });
            connect(player_, &PlayerPanel::failed, this, [this] {
                if (kind_ != Kind::Video && kind_ != Kind::Audio)
                    return;
                kind_ = Kind::Failed;
                showMessage(tr("This file couldn't be previewed."));
                updateDetails();
            });
        }
        stack_->setCurrentWidget(player_);
        break;
    case Kind::Pdf:
        if (!pdf_) {
            pdf_ = new PdfPanel(*mediaPlugin(), stack_);
            stack_->addWidget(pdf_);
            for (QWidget *child : pdf_->findChildren<QWidget *>())
                watchKeys(child);
        }
        pdf_->setDocument(std::move(content.pdf));
        stack_->setCurrentWidget(pdf_);
        break;
    case Kind::Unsupported: showMessage(tr("No preview for this type.")); break;
    case Kind::Failed: showMessage(tr("This file couldn't be previewed.")); break;
    case Kind::NoPdf: showMessage(tr("PDF preview isn't included in this build.")); break;
    case Kind::NoPlayer: showMessage(tr("Media preview isn't included in this build.")); break;
    case Kind::OnlineOnly: showMessage(tr("This file is online only. Open it to download it.")); break;
    }
    updateDetails();
    if (content.kind == Kind::Video || content.kind == Kind::Audio) {
        // In its final place first: a paused video is not always drawn again for a new size.
        layout()->activate();
        player_->open(item.path, content.kind == Kind::Video);
    }
    Q_EMIT loaded(item.path);
}

void PreviewPane::showSummary(qsizetype items, quint64 bytes)
{
    clear();
    presentSummary(items, bytes);
}

void PreviewPane::presentSummary(qsizetype items, quint64 bytes)
{
    slow_.stop();
    busy_->setBusy(false);
    release();
    kind_ = Kind::Info;
    shown_ = true;
    showMessage(tr("%L1 items, %2").arg(items).arg(formatSize(bytes)));
    updateDetails();
    Q_EMIT loaded({});
}

void PreviewPane::showMessage(const QString &text)
{
    message_->setText(text);
    stack_->setCurrentWidget(message_);
}

QString PreviewPane::message() const
{
    return stack_->currentWidget() == message_ ? message_->text() : QString();
}

QString PreviewPane::detailsText() const { return details_->isHidden() ? QString() : details_->toPlainText(); }

void PreviewPane::updateDetails()
{
    details_->setVisible(selection_.size() == 1);
    update();
    if (selection_.size() != 1)
        return;
    const Item &item = selection_.front();
    const bool folder = item.attrs & qtx::kDir;
    const QString native = QDir::toNativeSeparators(item.path);
    const QString name = item.path.section(QLatin1Char('/'), -1, -1, QString::SectionSkipEmpty);
    QVector<std::pair<QString, QString>> rows;
    if (!enlarged_) {
        if (!type_.isEmpty())
            rows.push_back({tr("Type"), type_});
        // A folder without a known size gets no row instead of a wrong one.
        if (!folder || (item.size && item.size != UINT64_MAX))
            rows.push_back({tr("Size"), formatSize(item.size)});
        if (item.mtimeMs)
            rows.push_back({tr("Modified"), formatDate(item.mtimeMs)});
        if (!dimensions_.isEmpty())
            rows.push_back({tr("Dimensions"), tr("%1 × %2").arg(dimensions_.width()).arg(dimensions_.height())});
        // Its row is there from the start, so that nothing moves when it becomes known.
        if (!length_.isEmpty() || (shown_ && (kind_ == Kind::Video || kind_ == Kind::Audio)))
            rows.push_back({tr("Length"), length_.isEmpty() ? QStringLiteral("…") : length_});
        const qsizetype cut = qMax(native.lastIndexOf(QLatin1Char('/')), native.lastIndexOf(QLatin1Char('\\')));
        if (cut >= 0)
            rows.push_back({tr("Location"), native.left(qMax<qsizetype>(cut, 1))});
    }
    details_->setDetails(name.isEmpty() ? native : name, rows);
}

void PreviewPane::setEnlarged(bool on)
{
    if (on == enlarged_)
        return;
    enlarged_ = on;
    updateDetails();
    if (on)
        setFocus(Qt::OtherFocusReason);
}

void PreviewPane::sharpen()
{
    const QSize box = imageBox();
    if (kind_ != Kind::Image || loading_ || settle_.isActive() || selection_.size() != 1 || box == decodedFor_)
        return;
    const QSize had = dimensions_.scaled(decodedFor_, Qt::KeepAspectRatio);
    const QSize want = dimensions_.scaled(box, Qt::KeepAspectRatio);
    const bool whole = !vector_ && had.width() >= dimensions_.width(); // all its pixels are here
    if (want.width() > had.width() + 1 && !whole)
        load(); // what is shown stays until the sharper one is there
}

// ---- events --------------------------------------------------------------------

void PreviewPane::showEvent(QShowEvent *)
{
    if (!selection_.isEmpty() && !shown_)
        settle_.start(0);
}

void PreviewPane::hideEvent(QHideEvent *)
{
    token_.cancel();
    settle_.stop();
    slow_.stop();
    loading_ = false;
    busy_->setBusy(false);
    shown_ = false;
    release();
    showMessage(selection_.isEmpty() ? tr("Select a file to preview it.") : QString());
}

void PreviewPane::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), tok(Tok::Surface));
    if (!details_->isHidden())
        p.fillRect(0, details_->y() - 1, width(), 1, tok(Tok::Line));
}

void PreviewPane::watchKeys(QWidget *widget) { widget->installEventFilter(this); }

bool PreviewPane::enlargedKey(QKeyEvent *event, QObject *target)
{
    if (!enlarged_ || event->modifiers() & ~Qt::KeypadModifier)
        return false;
    const bool button = qobject_cast<QAbstractButton *>(target), slider = qobject_cast<QSlider *>(target);
    switch (event->key()) {
    case Qt::Key_Space:
        if (button)
            return false;
        [[fallthrough]];
    case Qt::Key_Escape: Q_EMIT closeEnlargedRequested(); return true;
    case Qt::Key_Left:
    case Qt::Key_Right:
    case Qt::Key_Up:
    case Qt::Key_Down:
    case Qt::Key_Home:
    case Qt::Key_End:
        if (slider)
            return false;
        Q_EMIT browseRequested(Qt::Key(event->key()));
        return true;
    default: return false; // page keys scroll a text or a PDF
    }
}

void PreviewPane::keyPressEvent(QKeyEvent *event)
{
    if (!enlargedKey(event, this))
        QWidget::keyPressEvent(event);
}

bool PreviewPane::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == image_ && event->type() == QEvent::Resize && kind_ == Kind::Image)
        grown_.start();
    if (event->type() == QEvent::KeyPress)
        return enlargedKey(static_cast<QKeyEvent *>(event), watched);
    return QWidget::eventFilter(watched, event);
}

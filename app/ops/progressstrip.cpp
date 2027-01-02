#include "ops/progressstrip.h"

#include "ops/opwidgets.h"
#include "view/format.h"
#include "ops/optext.h"
#include "theme/controls.h"

#include <QAccessible>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

using namespace Qt::StringLiterals;

namespace {
constexpr int kRow = 52, kPad = 12, kDelayMs = 400;

int rowHeight()
{
    const QFontMetrics body(Theme::instance().font(TextStyle::Body)), small(Theme::instance().font(TextStyle::Small));
    return qMax(kRow, 5 + body.height() + small.height() + 3 + 4 + 6);
}
} // namespace

JobRow::JobRow(const QString &title, QWidget *parent) : QWidget(parent), title_(title)
{
    setFixedHeight(rowHeight());
    setAccessibleName(title);
    buttons_.push_back(button(u"Cancel"_s, &JobRow::cancel));
    clock_.start();
    connect(&Theme::instance(), &Theme::changed, this, [this] { setFixedHeight(rowHeight()); update(); });
}

QPushButton *JobRow::button(const QString &text, void (JobRow::*signal)())
{
    auto *b = framedButton(text, "", this);
    connect(b, &QPushButton::clicked, this, signal);
    return b;
}

void JobRow::placeButtons()
{
    int x = width() - kPad;
    for (size_t i = buttons_.size(); i-- > 0;) {
        const QSize s = buttons_[i]->sizeHint();
        x -= s.width();
        buttons_[i]->setGeometry(x, (height() - s.height()) / 2, s.width(), s.height());
        x -= 8;
    }
}

void JobRow::measure(const qtx::OpProgress &p)
{
    const qint64 now = clock_.elapsed();
    if (now - lastMs_ < 250)
        return;
    const double current = double(p.bytesDone - qMin<quint64>(p.bytesDone, lastBytes_)) * 1000 / double(now - lastMs_);
    speed_ = samples_++ ? speed_ * 0.8 + current * 0.2 : current;
    lastMs_ = now;
    lastBytes_ = p.bytesDone;
}

void JobRow::setProgress(const QString &title, const qtx::OpProgress &p)
{
    title_ = title;
    setAccessibleName(title);
    measure(p);
    if (p.bytesTotal) {
        detail_ = formatSize(p.bytesDone) + u" of "_s + formatSize(p.bytesTotal);
        if (samples_ > 1)
            detail_ += u", "_s + formatSize(quint64(speed_)) + u"/s"_s;
        if (samples_ > 6 && speed_ > 0) { // stable enough to promise something
            const auto left = quint64(double(p.bytesTotal - qMin(p.bytesDone, p.bytesTotal)) / speed_) + 1;
            detail_ += u", about "_s
                + (left < 90 ? formatCount(left) + u" s"_s : formatCount((left + 30) / 60) + u" min"_s) + u" left"_s;
        }
        fraction_ = qMin(1.0, double(p.bytesDone) / double(p.bytesTotal));
    } else {
        detail_ = fileNameOf(toQString(p.current));
        fraction_ = p.total ? qMin(1.0, double(p.done) / double(p.total)) : -1;
    }
    update();
}

void JobRow::setFailed(const QString &title, const QString &detail, bool canRetry)
{
    failed_ = true;
    title_ = title;
    detail_ = detail;
    setAccessibleName(title + u". "_s + detail);
    qDeleteAll(buttons_);
    buttons_.clear();
    buttons_.push_back(button(u"Details"_s, &JobRow::details));
    if (canRetry)
        buttons_.push_back(button(u"Try again"_s, &JobRow::retry));
    buttons_.push_back(button(u"Dismiss"_s, &JobRow::dismiss));
    for (QPushButton *b : buttons_)
        b->show();
    placeButtons();
    update();
    QAccessibleEvent event(this, QAccessible::Alert);
    QAccessible::updateAccessibility(&event);
}

void JobRow::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), failed_ ? tok(Tok::DangerBg) : tok(Tok::Surface));
    p.fillRect(0, 0, width(), 1, tok(Tok::Line));
    int right = width() - kPad;
    for (const QPushButton *b : buttons_)
        right = qMin(right, b->x() - 12);
    const int w = right - kPad;
    const QFont &body = Theme::instance().font(failed_ ? TextStyle::Strong : TextStyle::Body);
    const QFont &small = Theme::instance().font(TextStyle::Small);
    const QFontMetrics fm(body), sm(small);
    int y = failed_ ? (height() - fm.height() - sm.height()) / 2 : 5;
    p.setFont(body);
    p.setPen(tok(failed_ ? Tok::Danger : Tok::Text));
    p.drawText(QRect(kPad, y, w, fm.height()), Qt::AlignVCenter, fm.elidedText(title_, Qt::ElideMiddle, w));
    y += fm.height();
    p.setFont(small);
    p.setPen(tok(failed_ ? Tok::Text : Tok::Text2));
    p.drawText(QRect(kPad, y, w, sm.height()), Qt::AlignVCenter, sm.elidedText(detail_, Qt::ElideMiddle, w));
    y += sm.height() + 3;
    if (!failed_ && fraction_ >= 0) {
        p.fillRect(kPad, y, w, 4, tok(Tok::Line));
        p.fillRect(kPad, y, int(w * fraction_), 4, tok(Tok::Accent));
    }
}

ProgressStrip::ProgressStrip(QWidget *parent) : QScrollArea(parent)
{
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setWidgetResizable(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName(tr("File operations"));
    auto *content = new QWidget(this);
    rows_ = new QVBoxLayout(content);
    rows_->setContentsMargins(0, 0, 0, 0);
    rows_->setSpacing(0);
    setWidget(content);
    hide();
}

JobRow *ProgressStrip::addJob(const QString &title)
{
    auto *row = new JobRow(title, widget());
    row->hide();
    rows_->addWidget(row);
    QTimer::singleShot(kDelayMs, row, [this, row] { showJob(row); });
    return row;
}

void ProgressStrip::showJob(JobRow *row)
{
    row->show();
    relayout();
}

void ProgressStrip::removeJob(JobRow *row)
{
    rows_->removeWidget(row);
    row->hide();
    row->deleteLater();
    relayout();
}

QSize ProgressStrip::sizeHint() const
{
    int shown = 0;
    for (int i = 0; i < rows_->count(); ++i)
        shown += !rows_->itemAt(i)->widget()->isHidden();
    return {400, qMin(3, shown) * rowHeight()};
}

void ProgressStrip::relayout()
{
    const int h = sizeHint().height();
    setFixedHeight(qMax(1, h));
    setVisible(h > 0);
}

#include "ops/opwidgets.h"

#include "theme/theme.h"

#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QVBoxLayout>

using namespace Qt::StringLiterals;

OpButton::OpButton(const QString &text, Kind kind, QWidget *parent, int height, int minWidth)
    : QAbstractButton(parent), kind_(kind), height_(height), minWidth_(minWidth)
{
    setText(text);
    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    connect(&Theme::instance(), &Theme::changed, this, [this] { updateGeometry(); update(); });
}

QSize OpButton::sizeHint() const
{
    const QFontMetrics fm(Theme::instance().font(TextStyle::Body));
    return {qMax(minWidth_, fm.horizontalAdvance(text()) + 24), qMax(height_, fm.height() + 8)};
}

void OpButton::focusInEvent(QFocusEvent *e)
{
    showFocus_ = e->reason() != Qt::MouseFocusReason;
    update();
}

void OpButton::focusOutEvent(QFocusEvent *)
{
    showFocus_ = false;
    update();
}

void OpButton::keyPressEvent(QKeyEvent *e)
{
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter)
        click();
    else
        QAbstractButton::keyPressEvent(e);
}

void OpButton::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QColor fill = Qt::transparent, text = tok(Tok::Text), border = tok(Tok::Control);
    if (kind_ == Kind::Primary) {
        fill = border = tok(Tok::Accent);
        text = tok(Tok::OnAccent);
    } else if (kind_ == Kind::Danger) {
        fill = border = tok(Tok::Danger);
        text = tok(Tok::Surface);
    } else if (isDown()) {
        fill = tok(Tok::Sel);
    } else if (underMouse() && isEnabled()) {
        fill = tok(Tok::Hover);
    }
    if (!isEnabled())
        text = tok(Tok::Disabled);
    p.setPen(border);
    p.setBrush(fill);
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 2, 2);
    if (kind_ != Kind::Plain && (underMouse() || isDown())) {
        p.setPen(Qt::NoPen);
        QColor shade = text;
        shade.setAlphaF(isDown() ? 0.2f : 0.1f);
        p.setBrush(shade);
        p.drawRoundedRect(rect(), 2, 2);
    }
    if (showFocus_) { // a gap keeps the ring visible on a filled button
        p.setBrush(Qt::NoBrush);
        if (kind_ != Kind::Plain) {
            p.setPen(QPen(tok(Tok::Raised), 1));
            p.drawRoundedRect(QRectF(rect()).adjusted(2.5, 2.5, -2.5, -2.5), 1, 1);
        }
        p.setPen(QPen(tok(Tok::Focus), 2));
        p.drawRoundedRect(QRectF(rect()).adjusted(1, 1, -1, -1), 2, 2);
    }
    p.setFont(Theme::instance().font(TextStyle::Body));
    p.setPen(text);
    p.drawText(rect(), Qt::AlignCenter, this->text());
}

OpDialog::OpDialog(QWidget *parent, const QString &title, const QString &text) : QDialog(parent)
{
    setWindowTitle(title);
    setWindowModality(Qt::WindowModal);
    setAttribute(Qt::WA_DeleteOnClose);
    layout_ = new QVBoxLayout(this);
    layout_->setContentsMargins(16, 16, 16, 16);
    layout_->setSpacing(8);
    layout_->setSizeConstraint(QLayout::SetFixedSize);
    const auto label = [&](const QString &s, TextStyle style) {
        auto *l = new QLabel(s, this);
        l->setTextFormat(Qt::PlainText); // file names are not markup
        l->setFont(Theme::instance().font(style));
        l->setWordWrap(true);
        l->setMinimumWidth(328);
        layout_->addWidget(l);
    };
    label(title, TextStyle::Strong);
    if (!text.isEmpty())
        label(text, TextStyle::Body);
}

void OpDialog::addContent(QWidget *w) { layout_->addWidget(w); }

void OpDialog::setButtons(const QString &accept, OpButton::Kind kind, const QString &reject)
{
    auto *row = new QHBoxLayout;
    row->setContentsMargins(0, 8, 0, 0);
    row->setSpacing(8);
    row->addStretch();
    auto *yes = new OpButton(accept, kind, this);
    yes->setObjectName(u"accept"_s);
    connect(yes, &OpButton::clicked, this, &QDialog::accept);
    row->addWidget(yes);
    if (!reject.isEmpty()) {
        auto *no = new OpButton(reject, OpButton::Kind::Plain, this);
        no->setObjectName(u"reject"_s);
        connect(no, &OpButton::clicked, this, &QDialog::reject);
        row->addWidget(no);
        if (kind != OpButton::Kind::Primary)
            no->setFocus(Qt::OtherFocusReason);
    }
    if (kind == OpButton::Kind::Primary)
        yes->setFocus(Qt::OtherFocusReason);
    layout_->addLayout(row);
}

void OpDialog::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), tok(Tok::Raised));
}

#include "ops/opwidgets.h"

#include "theme/controls.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>

using namespace Qt::StringLiterals;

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

void OpDialog::setButtons(const QString &accept, const char *kind, const QString &reject)
{
    const bool primary = qstrcmp(kind, "primary") == 0;
    auto *row = new QHBoxLayout;
    row->setContentsMargins(0, 8, 0, 0);
    row->setSpacing(8);
    row->addStretch();
    auto *yes = framedButton(accept, kind, this);
    yes->setObjectName(u"accept"_s);
    connect(yes, &QPushButton::clicked, this, &QDialog::accept);
    row->addWidget(yes);
    if (!reject.isEmpty()) {
        auto *no = framedButton(reject, "", this);
        no->setObjectName(u"reject"_s);
        connect(no, &QPushButton::clicked, this, &QDialog::reject);
        row->addWidget(no);
        if (!primary)
            no->setFocus(Qt::OtherFocusReason);
    }
    if (primary)
        yes->setFocus(Qt::OtherFocusReason);
    layout_->addLayout(row);
}

void OpDialog::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), tok(Tok::Raised));
}

#include "shell/statepanel.h"

#include "theme/theme.h"
#include "view/format.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>

#include <system_error>

using namespace Qt::StringLiterals;

StatePanel::StatePanel(QWidget *parent) : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    (new QVBoxLayout(this))->setContentsMargins(24, 24, 24, 24);
    connect(&Theme::instance(), &Theme::changed, this, &StatePanel::rebuild);
}

void StatePanel::paintEvent(QPaintEvent *) { QPainter(this).fillRect(rect(), tok(Tok::Surface)); }
void StatePanel::contextMenuEvent(QContextMenuEvent *e) { Q_EMIT contextMenuRequested(e->globalPos()); }

void StatePanel::setContent(const Content &content)
{
    content_ = content;
    rebuild();
}

void StatePanel::rebuild()
{
    const bool focused = box_ && box_->isAncestorOf(QApplication::focusWidget());
    if (focused)
        setFocus(Qt::OtherFocusReason);
    if (box_) { // the click that led here may still be running in one of its buttons
        box_->hide();
        box_->deleteLater();
    }
    box_ = new QWidget(this);
    auto *column = new QVBoxLayout(box_);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(8);
    const auto label = [&](const QString &text, TextStyle style, Tok color) {
        auto *l = new QLabel(text, box_);
        l->setTextFormat(Qt::PlainText);
        l->setFont(Theme::instance().font(style));
        l->setAlignment(Qt::AlignCenter);
        l->setWordWrap(true);
        QPalette p = l->palette();
        p.setColor(QPalette::WindowText, tok(color));
        l->setPalette(p);
        column->addWidget(l);
    };
    label(content_.title, TextStyle::Title, Tok::Text);
    if (!content_.body.isEmpty())
        label(content_.body, TextStyle::Body, Tok::Text2);
    if (!content_.actions.isEmpty()) {
        auto *row = new QHBoxLayout;
        row->setSpacing(8);
        row->setContentsMargins(0, 8, 0, 0);
        row->addStretch();
        for (const Action &action : std::as_const(content_.actions)) {
            auto *button = new QPushButton(action.text, box_);
            button->setAutoDefault(true);
            connect(button, &QPushButton::clicked, this, action.run);
            row->addWidget(button);
        }
        row->addStretch();
        column->addLayout(row);
    }
    auto *outer = static_cast<QVBoxLayout *>(layout());
    while (QLayoutItem *item = outer->takeAt(0))
        delete item;
    outer->addStretch(2);
    outer->addWidget(box_);
    outer->addStretch(3);
    box_->show();
    setAccessibleName(content_.title);
    setAccessibleDescription(content_.body);
}

namespace states {

static QString serverOf(const QString &path)
{
    if (path.startsWith(u"\\\\"))
        return path.section(u'\\', 2, 2);
    return fileNameOf(path);
}

QString titleFor(const QString &path, const qtx::Status &status)
{
    switch (status.err) {
    case qtx::Err::AccessDenied: return u"You don't have access to %1"_s.arg(fileNameOf(path));
    case qtx::Err::NotFound: return u"%1 isn't there any more"_s.arg(fileNameOf(path));
    case qtx::Err::Offline: return u"Can't reach %1"_s.arg(serverOf(path));
    default: return u"Couldn't open %1"_s.arg(fileNameOf(path));
    }
}

QString bodyFor(const qtx::Status &status)
{
    switch (status.err) {
    case qtx::Err::AccessDenied:
#ifdef Q_OS_WIN
        return u"Windows refused to open this folder with your account."_s;
#else
        return u"The system refused to open this folder with your account."_s;
#endif
    case qtx::Err::NotFound: return u"It may have been moved, renamed or deleted."_s;
    case qtx::Err::Offline: return u"Check the connection, then try again."_s;
    default: {
        if (!status.os)
            return {};
        QString message = QString::fromLocal8Bit(std::system_category().message(int(status.os))).trimmed();
        while (message.endsWith(u'.'))
            message.chop(1);
        return u"%1 (code %2)"_s.arg(message).arg(status.os);
    }
    }
}

} // namespace states

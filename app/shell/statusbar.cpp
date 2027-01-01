#include "shell/statusbar.h"

#include "shell/controls.h"

#include <QAccessible>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>

StatusBar::StatusBar(QWidget *parent) : QWidget(parent), left_(new QLabel(this)), middle_(new QLabel(this)), index_(new QLabel(this)),
    timing_(new QLabel(this)), action_(new FlatButton(Glyph::None, {}, this))
{
    setAccessibleName(QStringLiteral("Status"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *row = new QHBoxLayout(this);
    row->setContentsMargins(12, 1, 12, 0);
    row->setSpacing(16);
    for (QLabel *l : {left_, middle_, index_, timing_})
        l->setTextFormat(Qt::PlainText);
    row->addWidget(left_);
    row->addStretch(1);
    row->addWidget(middle_);
    row->addWidget(action_);
    row->addStretch(1);
    row->addWidget(index_);
    row->addWidget(timing_);
    action_->setFill(Tok::Chrome);
    action_->hide();
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &StatusBar::clearMessage);
    connect(action_, &FlatButton::clicked, this, [this] {
        const auto run = run_;
        clearMessage();
        if (run)
            run();
    });
    restyle();
    connect(&Theme::instance(), &Theme::changed, this, &StatusBar::restyle);
}

void StatusBar::restyle()
{
    for (QLabel *l : {left_, middle_, index_, timing_}) {
        l->setFont(Theme::instance().font(TextStyle::Small));
        QPalette p = l->palette();
        p.setColor(QPalette::WindowText, tok(l == middle_ ? Tok::Text : Tok::Text2));
        l->setPalette(p);
    }
    update();
}

QSize StatusBar::sizeHint() const { return {300, Theme::instance().rowHeight(24)}; }
void StatusBar::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), tok(Tok::Chrome));
    p.fillRect(0, 0, width(), 1, tok(Tok::Line));
}

void StatusBar::resizeEvent(QResizeEvent *)
{
    action_->setFixedHeight(height() - 1);
    index_->setVisible(width() >= 560);
}

void StatusBar::setSummary(const QString &text)
{
    summary_ = text;
    if (hint_.isEmpty())
        left_->setText(text);
}

void StatusBar::setHint(const QString &text)
{
    hint_ = text;
    left_->setText(text.isEmpty() ? summary_ : text);
}

void StatusBar::setIndexState(const QString &text) { index_->setText(text); }
void StatusBar::setTiming(const QString &text) { timing_->setText(text); }
QString StatusBar::summary() const { return left_->text(); }
QString StatusBar::message() const { return middle_->text(); }
QString StatusBar::timing() const { return timing_->text(); }

void StatusBar::showMessage(const QString &text, const QString &action, std::function<void()> run, bool keep)
{
    middle_->setText(text);
    action_->setText(action);
    action_->setAccessibleName(action);
    action_->setToolTip({});
    action_->setVisible(!action.isEmpty());
    action_->updateGeometry();
    run_ = std::move(run);
    keep ? timer_.stop() : timer_.start(6000);
    if (QAccessible::isActive()) {
        middle_->setAccessibleName(text);
        QAccessibleEvent event(middle_, QAccessible::Alert);
        QAccessible::updateAccessibility(&event);
    }
}

void StatusBar::clearMessage()
{
    timer_.stop();
    middle_->clear();
    action_->hide();
    run_ = {};
}

LoadingBar::LoadingBar(QWidget *parent) : QWidget(parent)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFixedHeight(2);
    hide();
}

void LoadingBar::setRunning(bool on)
{
    setVisible(on);
    if (on) {
        step_ = 0;
        raise();
        timer_.start(16, this);
    } else {
        timer_.stop();
    }
}

void LoadingBar::timerEvent(QTimerEvent *)
{
    step_ = (step_ + 1) % 100;
    update();
}

void LoadingBar::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    const int part = width() / 4;
    p.fillRect(rect(), tok(Tok::Line));
    p.fillRect((width() + part) * step_ / 100 - part, 0, part, height(), tok(Tok::Accent));
}

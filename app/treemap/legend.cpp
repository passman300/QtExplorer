#include "treemap/legend.h"

#include "theme/controls.h"

#include <QPainter>
#include <QHBoxLayout>
#include <QLabel>

namespace {
constexpr int kSwatch = 12, kSpace = 5;
}

TreemapLegend::TreemapLegend(TreemapView *view) : QWidget(view), view_(view)
{
    setAccessibleName(tr("Map colours"));
    auto *row = new QHBoxLayout(this);
    row->setContentsMargins(12, 1, 12, 0);
    row->setSpacing(4);
    auto *label = new QLabel(tr("Colour by"), this);
    const auto style = [label] {
        label->setFont(Theme::instance().font(TextStyle::Small));
        QPalette p = label->palette();
        p.setColor(QPalette::WindowText, tok(Tok::Text2));
        label->setPalette(p);
    };
    style();
    connect(&Theme::instance(), &Theme::changed, label, style);
    row->addWidget(label);
    const std::array names{tr("Type"), tr("Size"), tr("Age"), tr("Depth")};
    for (size_t i = 0; i < names.size(); ++i) {
        auto *button = new FlatButton(Glyph::None, names[i], this);
        button->setSmall(true);
        button->setCheckable(true);
        button->setAutoExclusive(true);
        button->setAccessibleName(tr("Colour by %1").arg(names[i]));
        connect(button, &QAbstractButton::clicked, view, [view, i] { view->setScheme(TreemapView::Scheme(i)); });
        row->addWidget(button);
        buttons_[i] = button;
    }
    row->addStretch(1);
    sync();
}

void TreemapLegend::sync()
{
    buttons_[size_t(view_->scheme())]->setChecked(true);
    update();
}

int TreemapLegend::lineHeight() { return qMax(28, QFontMetrics(Theme::instance().font(TextStyle::Small)).height() + 8); }

int TreemapLegend::heightForWidth(int width) const
{
    int height = 0;
    entries(width, &height);
    return height;
}

// The buttons stay on the first line.
void TreemapLegend::resizeEvent(QResizeEvent *) { layout()->setContentsMargins(12, 1, 12, qMax(0, height() - lineHeight())); }

QVector<TreemapLegend::Entry> TreemapLegend::entries(int width, int *height) const
{
    QVector<Entry> entries;
    int gap = 12;
    const bool dark = Theme::instance().isDark();
    switch (view_->scheme()) {
    case TreemapView::Scheme::Type: {
        const std::pair<Tok, QString> types[] = {
            {Tok::Folder, tr("Folders")}, {Tok::Image, tr("Images")}, {Tok::Video, tr("Video")},
            {Tok::Audio, tr("Audio")}, {Tok::Document, tr("Documents")}, {Tok::Archive, tr("Archives")},
            {Tok::Code, tr("Code")}, {Tok::Program, tr("Programs")}, {Tok::Other, tr("Other")}};
        for (const auto &[token, name] : types)
            entries.push_back({tok(token), name});
        break;
    }
    case TreemapView::Scheme::Size: {
        gap = 2;
        const auto ramp = treemap::sizeRamp(dark);
        for (size_t i = 0; i < ramp.size(); ++i)
            entries.push_back({ramp[i], i == 0 ? tr("Small") : i == 4 ? tr("Large") : QString(), i == 0});
        break;
    }
    case TreemapView::Scheme::Age: {
        const auto ramp = treemap::ageRamp(dark);
        const QString names[] = {tr("Over 3 years"), tr("Over 1 year"), tr("Over 3 months"),
                                 tr("Over 1 month"), tr("Newer")};
        for (size_t i = 0; i < ramp.size(); ++i)
            entries.push_back({ramp[i], names[i]});
        break;
    }
    case TreemapView::Scheme::Depth: {
        for (int i = 0; i < 5; ++i) // always all, or the height would change with the map above it
            entries.push_back({tok(treemap::depthTokens()[size_t(i)]), tr("Level %1").arg(i + 1)});
        break;
    }
    }

    const QFontMetrics fm(Theme::instance().font(TextStyle::Small));
    const auto widthOf = [&](const Entry &e) { return kSwatch + (e.text.isEmpty() ? 0 : kSpace + fm.horizontalAdvance(e.text)); };
    int total = -gap;
    for (const Entry &e : entries)
        total += widthOf(e) + gap;
    const int buttons = 12 + layout()->sizeHint().width() - 24;
    const int line = lineHeight(), to = width - 12;
    const bool beside = buttons + 20 + total <= to;
    int x = beside ? to - total : 12, y = beside ? 0 : line - 6;
    for (Entry &e : entries) {
        const int w = widthOf(e);
        if (x > 12 && x + w > to) {
            x = 12;
            y += line - 8;
        }
        e.rect = QRect(x, y, w, line);
        x += w + gap;
    }
    *height = y + line;
    return entries;
}

void TreemapLegend::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), tok(Tok::Chrome));
    p.fillRect(0, 0, width(), 1, tok(Tok::Line));
    p.setFont(Theme::instance().font(TextStyle::Small));
    p.setPen(tok(Tok::Text2));
    int height = 0;
    for (const Entry &e : entries(width(), &height)) {
        const QRect words = e.rect.adjusted(e.before ? 0 : kSwatch + kSpace, 1, 0, 0);
        p.drawText(words, Qt::AlignLeft | Qt::AlignVCenter, e.text);
        p.fillRect(e.before ? e.rect.right() + 1 - kSwatch : e.rect.x(), e.rect.y() + e.rect.height() / 2 + 1 - kSwatch / 2, kSwatch, kSwatch, e.color);
    }
}

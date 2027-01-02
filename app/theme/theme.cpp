#include "theme/theme.h"

#include "theme/style.h"

#include <QApplication>
#include <QEvent>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHash>
#include <QPalette>
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
#include <QStyleHints>
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

constexpr QRgb kLight[] = {
    0xE6EAE8, 0xFBFCFB, 0xFFFFFF, 0xEDF1EF, 0xCFE5DE, 0xDDE2E0, 0x17201D, 0x4D5955, 0x87928E,
    0xCDD4D1, 0x75817C, 0x0B6655, 0xFFFFFF, 0x0B6655, 0xF6DD8B, 0xA82A1E, 0xF8E3DF, 0x7A5200,
    0xF7EBCB, 0x9DB8AF, 0x966008, 0x2E7D4F, 0xB23A48, 0x8A4FA3, 0x2F6DA8, 0x75594A, 0x197A80,
    0xA14672, 0x6B7672};
constexpr QRgb kDark[] = {
    0x121614, 0x1A1F1D, 0x242A28, 0x252C29, 0x1F4A40, 0x323A37, 0xE8EDEB, 0xA9B4B0, 0x68736F,
    0x313936, 0x7C8984, 0x5CC4A9, 0x0C1F1A, 0x7FD9C1, 0x665312, 0xFF9A8C, 0x43211D, 0xEBC062,
    0x3B3017, 0x4C6B62, 0xE0A83C, 0x6CBF8A, 0xEE8A92, 0xC79ADB, 0x7FB2E5, 0xC9AB99, 0x62BFC4,
    0xE394B9, 0x9AA5A1};
static_assert(std::size(kLight) == size_t(Tok::Count) && std::size(kDark) == size_t(Tok::Count));

bool systemHighContrast()
{
#ifdef Q_OS_WIN
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0)
           && (hc.dwFlags & HCF_HIGHCONTRASTON);
#else
    return false;
#endif
}

QPalette g_systemPalette; // taken before ours replaces it

bool systemDark()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    const auto scheme = QGuiApplication::styleHints()->colorScheme();
    if (scheme != Qt::ColorScheme::Unknown)
        return scheme == Qt::ColorScheme::Dark;
#endif
    return g_systemPalette.color(QPalette::Window).lightness() < 128;
}

QColor systemColor(Tok t, const QPalette &p)
{
    switch (t) {
    case Tok::Chrome: return p.color(QPalette::Window);
    case Tok::Surface: case Tok::Raised: case Tok::Hover: case Tok::DangerBg: case Tok::WarnBg:
        return p.color(QPalette::Base);
    case Tok::Sel: case Tok::SelInactive: case Tok::Accent: case Tok::Focus: case Tok::Match:
        return p.color(QPalette::Highlight);
    case Tok::OnAccent: return p.color(QPalette::HighlightedText);
    case Tok::Disabled: return p.color(QPalette::Disabled, QPalette::Text);
    case Tok::Measure: return Qt::transparent;
    default: return p.color(QPalette::Text);
    }
}

// The design's sizes belong to the usual system font. A user who set a larger one gets all
// text larger by the same factor; rows follow through rowHeight().
double textScale(const QFont &system)
{
    const double size = system.pointSizeF() > 0 ? system.pointSizeF() : system.pixelSize() * 72 / 96.0;
#ifdef Q_OS_WIN
    const double scale = size / 9;
#else // desktops start with 9 to 11 pt
    const double scale = size < 9 ? size / 9 : size > 11 ? size / 11 : 1;
#endif
    return qBound(0.8, scale, 3.0);
}

} // namespace

Theme &Theme::instance()
{
    static Theme theme;
    return theme;
}

void Theme::install(QApplication &app)
{
    g_systemPalette = app.palette();
    QApplication::setStyle(createLedgerStyle());
    Theme &t = instance();
    t.refresh();
    app.installEventFilter(&t);
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    connect(app.styleHints(), &QStyleHints::colorSchemeChanged, &t, [&t] { t.refresh(); });
#endif
}

void Theme::setMode(Mode mode)
{
    if (mode == mode_)
        return;
    mode_ = mode;
    refresh();
}

int Theme::rowHeight(int designed) const
{
    return qMax(designed, QFontMetrics(font(TextStyle::Body)).height() + 8);
}

bool Theme::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == qApp && event->type() == QEvent::ApplicationFontChange)
        refresh();
    return false;
}

void Theme::refresh()
{
    highContrast_ = systemHighContrast();
    dark_ = mode_ == Mode::System ? systemDark() : mode_ == Mode::Dark;
    for (size_t i = 0; i < colors_.size(); ++i)
        colors_[i] = highContrast_ ? systemColor(Tok(i), g_systemPalette)
                                   : QColor(dark_ ? kDark[i] : kLight[i]);

    QFont base = QApplication::font();
#ifdef Q_OS_WIN
    base.setFamily(QStringLiteral("Segoe UI"));
#endif
    const double scale = textScale(base);
    const auto make = [&base, scale](int px, QFont::Weight weight) {
        QFont f = base;
        f.setPixelSize(qRound(px * scale));
        f.setWeight(weight);
        return f;
    };
    fonts_ = {make(13, QFont::Normal), make(13, QFont::DemiBold), make(12, QFont::Normal),
              make(12, QFont::DemiBold), make(16, QFont::DemiBold)};

    if (!highContrast_) {
        QPalette p;
        const auto set = [&](QPalette::ColorRole role, Tok t) { p.setColor(role, color(t)); };
        set(QPalette::Window, Tok::Chrome);
        set(QPalette::WindowText, Tok::Text);
        set(QPalette::Base, Tok::Surface);
        set(QPalette::AlternateBase, Tok::Hover);
        set(QPalette::Text, Tok::Text);
        set(QPalette::Button, Tok::Surface);
        set(QPalette::ButtonText, Tok::Text);
        set(QPalette::ToolTipBase, Tok::Raised);
        set(QPalette::ToolTipText, Tok::Text);
        set(QPalette::Highlight, Tok::Sel);
        set(QPalette::HighlightedText, Tok::Text);
        set(QPalette::PlaceholderText, Tok::Text2);
        set(QPalette::Link, Tok::Accent);
        set(QPalette::Mid, Tok::Control);
        for (const auto role : {QPalette::Text, QPalette::WindowText, QPalette::ButtonText})
            p.setColor(QPalette::Disabled, role, color(Tok::Disabled));
        QApplication::setPalette(p);
    } else {
        QApplication::setPalette(g_systemPalette);
    }
    Q_EMIT changed();
}

Tok typeToken(QStringView extension)
{
    static const QHash<QString, Tok> map = [] {
        QHash<QString, Tok> m;
        const auto add = [&m](Tok t, const char *list) {
            for (const QString &e : QString::fromLatin1(list).split(QLatin1Char(' ')))
                m.insert(e, t);
        };
        add(Tok::Image, "png jpg jpeg gif bmp webp tif tiff svg svgz ico heic raw psd avif");
        add(Tok::Video, "mp4 mkv avi mov wmv flv webm m4v mpg mpeg");
        add(Tok::Audio, "mp3 wav flac ogg m4a aac wma opus");
        add(Tok::Document, "pdf doc docx xls xlsx ppt pptx txt rtf odt ods csv md epub");
        add(Tok::Archive, "zip rar 7z tar gz bz2 xz iso cab zst");
        add(Tok::Code, "c cpp cc h hpp cs java py js ts rs go html css json xml qml cmake php rb sh ps1 v vhd");
        add(Tok::Program, "exe dll msi sys bat cmd com lib so bin o obj");
        return m;
    }();
    return map.value(extension.toString().toLower(), Tok::Other);
}

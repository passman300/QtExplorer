#pragma once

#include <QColor>
#include <QFont>
#include <QObject>
#include <QString>

#include <array>

class QApplication;

// Colour tokens from the design. Painting code asks for a token each time it paints, so a
// theme switch needs only a repaint.
enum class Tok : uint8_t {
    Chrome, Surface, Raised, Hover, Sel, SelInactive, Text, Text2, Disabled, Line, Control,
    Accent, OnAccent, Focus, Match, Danger, DangerBg, Warn, WarnBg, Measure,
    Folder, Image, Video, Audio, Document, Archive, Code, Program, Other,
    Count
};

enum class TextStyle : uint8_t { Body, Strong, Small, Label, Title };

class Theme : public QObject {
    Q_OBJECT
public:
    enum class Mode : uint8_t { System, Light, Dark };

    static void install(QApplication &app); // call once, before any widget is made
    static Theme &instance();

    Mode mode() const { return mode_; }
    void setMode(Mode);
    bool isDark() const { return dark_; }
    bool isHighContrast() const { return highContrast_; }

    QColor color(Tok t) const { return colors_[size_t(t)]; }
    const QFont &font(TextStyle s) const { return fonts_[size_t(s)]; }
    // max(designed, font height + 8), so that larger system text still fits.
    int rowHeight(int designed) const;

    bool eventFilter(QObject *, QEvent *) override;

Q_SIGNALS:
    void changed(); // colours or fonts

private:
    Theme() = default;
    void refresh();

    Mode mode_ = Mode::System;
    bool dark_ = false, highContrast_ = false;
    std::array<QColor, size_t(Tok::Count)> colors_;
    std::array<QFont, 5> fonts_;
};

inline QColor tok(Tok t) { return Theme::instance().color(t); }
// The type token for a file extension without its dot, in any letter case.
Tok typeToken(QStringView extension);

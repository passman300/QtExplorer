#include "theme/theme.h"

#include <QSignalSpy>
#include <QtTest>

#include <cmath>

class TestTheme : public QObject {
    Q_OBJECT
    static double luminance(QColor c)
    {
        const auto f = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
        return 0.2126 * f(c.redF()) + 0.7152 * f(c.greenF()) + 0.0722 * f(c.blueF());
    }
    static double contrast(Tok a, Tok b)
    {
        const double x = luminance(tok(a)), y = luminance(tok(b));
        return (qMax(x, y) + 0.05) / (qMin(x, y) + 0.05);
    }
private Q_SLOTS:
    void initTestCase() { Theme::install(*qApp); }
    void switchingEmitsOnce()
    {
        Theme::instance().setMode(Theme::Mode::Light);
        QSignalSpy spy(&Theme::instance(), &Theme::changed);
        Theme::instance().setMode(Theme::Mode::Dark);
        Theme::instance().setMode(Theme::Mode::Dark);
        QCOMPARE(spy.count(), 1);
        QVERIFY(Theme::instance().isDark());
    }
    void textIsReadable()
    {
        for (const auto mode : {Theme::Mode::Light, Theme::Mode::Dark}) {
            Theme::instance().setMode(mode);
            for (const Tok bg : {Tok::Chrome, Tok::Surface, Tok::Raised, Tok::Hover, Tok::Sel, Tok::SelInactive})
                for (const Tok fg : {Tok::Text, Tok::Text2})
                    QVERIFY2(contrast(fg, bg) >= 4.5, qPrintable(QString::number(contrast(fg, bg))));
            QVERIFY(contrast(Tok::OnAccent, Tok::Accent) >= 4.5);
            QVERIFY(contrast(Tok::Danger, Tok::DangerBg) >= 4.5);
        }
    }
    void textFollowsTheSystemFont()
    {
        const Theme &t = Theme::instance();
        const QFont before = QApplication::font();
        QFont f = before;
#ifdef Q_OS_WIN
        const double usual = 9;
#else
        const double usual = 11;
#endif
        f.setPointSizeF(usual);
        QApplication::setFont(f);
        QTRY_COMPARE(t.font(TextStyle::Body).pixelSize(), 13);
        const int row = t.rowHeight(26);
        f.setPointSizeF(usual * 1.5);
        QApplication::setFont(f);
        QTRY_COMPARE(t.font(TextStyle::Body).pixelSize(), 20);
        QCOMPARE(t.font(TextStyle::Title).pixelSize(), 24);
        QVERIFY(t.rowHeight(26) > row);
        QApplication::setFont(before);
    }
    void typesByExtension()
    {
        QCOMPARE(typeToken(u"PNG"), Tok::Image);
        QCOMPARE(typeToken(u""), Tok::Other);
    }
};

QTEST_MAIN(TestTheme)
#include "tst_theme.moc"

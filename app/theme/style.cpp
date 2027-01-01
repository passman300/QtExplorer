#include "theme/style.h"

#include "theme/icons.h"
#include "theme/theme.h"

#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QProxyStyle>
#include <QStyleFactory>
#include <QStyleOption>

namespace {

constexpr int kMenuIndent = 32, kMenuShortcutGap = 32, kScrollBar = 12;

void frame(QPainter *p, const QRect &r, QColor border, QColor fill, int radius, int width = 1)
{
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setPen(QPen(border, width));
    p->setBrush(fill);
    const double inset = width / 2.0;
    p->drawRoundedRect(QRectF(r).adjusted(inset, inset, -inset, -inset), radius, radius);
    p->restore();
}

class LedgerStyle : public QProxyStyle {
public:
    LedgerStyle() : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))) {}

    void drawPrimitive(PrimitiveElement e, const QStyleOption *o, QPainter *p, const QWidget *w) const override
    {
        switch (e) {
        case PE_PanelMenu:
        case PE_PanelTipLabel: {
            p->fillRect(o->rect, tok(Tok::Raised));
            p->setPen(tok(Tok::Control));
            p->drawRect(o->rect.adjusted(0, 0, -1, -1));
            return;
        }
        case PE_FrameMenu: return;
        case PE_PanelLineEdit: {
            const bool focus = o->state & State_HasFocus;
            const auto *f = qstyleoption_cast<const QStyleOptionFrame *>(o);
            if (f && f->lineWidth <= 0) {
                p->fillRect(o->rect, o->palette.base()); // it lies on someone else's surface
                return;
            }
            frame(p, o->rect, tok(focus ? Tok::Focus : Tok::Control), tok(Tok::Surface), 2, focus ? 2 : 1);
            return;
        }
        case PE_FrameFocusRect:
            if (o->state & State_KeyboardFocusChange || !w)
                frame(p, o->rect, tok(Tok::Focus), Qt::transparent, 0, 2);
            return;
        default: QProxyStyle::drawPrimitive(e, o, p, w);
        }
    }

    void drawControl(ControlElement e, const QStyleOption *o, QPainter *p, const QWidget *w) const override
    {
        if (e == CE_MenuItem) {
            if (const auto *item = qstyleoption_cast<const QStyleOptionMenuItem *>(o))
                return menuItem(*item, p);
        } else if (e == CE_MenuEmptyArea) {
            return;
        } else if (e == CE_PushButtonBevel) {
            return pushButton(o, p, w);
        } else if (e == CE_PushButtonLabel) {
            if (const auto *b = qstyleoption_cast<const QStyleOptionButton *>(o)) {
                p->setFont(Theme::instance().font(TextStyle::Body));
                p->setPen(buttonText(*b, w));
                p->drawText(b->rect, Qt::AlignCenter | Qt::TextShowMnemonic, b->text);
                return;
            }
        }
        QProxyStyle::drawControl(e, o, p, w);
    }

    void drawComplexControl(ComplexControl c, const QStyleOptionComplex *o, QPainter *p, const QWidget *w) const override
    {
        if (c != CC_ScrollBar)
            return QProxyStyle::drawComplexControl(c, o, p, w);
        const auto *bar = qstyleoption_cast<const QStyleOptionSlider *>(o);
        if (!bar || bar->minimum == bar->maximum)
            return;
        QRect thumb = subControlRect(c, o, SC_ScrollBarSlider, w);
        const bool active = (o->state & (State_MouseOver | State_Sunken));
        const int thin = active ? 3 : 4;
        thumb = bar->orientation == Qt::Vertical ? thumb.adjusted(thin, 1, -thin + 1, -1)
                                                 : thumb.adjusted(1, thin, -1, -thin + 1);
        QColor color = tok(active ? Tok::Text2 : Tok::Control);
        p->fillRect(thumb, color);
    }

    QRect subControlRect(ComplexControl c, const QStyleOptionComplex *o, SubControl s, const QWidget *w) const override
    {
        if (c != CC_ScrollBar)
            return QProxyStyle::subControlRect(c, o, s, w);
        // No arrow buttons: the whole length is the groove.
        const auto *bar = qstyleoption_cast<const QStyleOptionSlider *>(o);
        if (!bar)
            return {};
        const bool vertical = bar->orientation == Qt::Vertical;
        const int length = vertical ? bar->rect.height() : bar->rect.width();
        const qint64 range = qint64(bar->maximum) - bar->minimum;
        const int thumb = range <= 0 ? length
            : qBound(28, int(qint64(length) * bar->pageStep / (range + bar->pageStep)), length);
        const int at = sliderPositionFromValue(bar->minimum, bar->maximum, bar->sliderPosition, length - thumb, bar->upsideDown);
        const auto part = [&](int from, int size) {
            return vertical ? QRect(bar->rect.x(), bar->rect.y() + from, bar->rect.width(), size)
                            : QRect(bar->rect.x() + from, bar->rect.y(), size, bar->rect.height());
        };
        switch (s) {
        case SC_ScrollBarGroove: return bar->rect;
        case SC_ScrollBarSlider: return part(at, thumb);
        case SC_ScrollBarSubPage: return part(0, at);
        case SC_ScrollBarAddPage: return part(at + thumb, length - at - thumb);
        default: return {};
        }
    }

    QSize sizeFromContents(ContentsType t, const QStyleOption *o, const QSize &size, const QWidget *w) const override
    {
        if (t == CT_MenuItem) {
            const auto *item = qstyleoption_cast<const QStyleOptionMenuItem *>(o);
            if (item && item->menuItemType == QStyleOptionMenuItem::Separator)
                return {size.width(), 9};
            const QFontMetrics fm(Theme::instance().font(TextStyle::Body));
            const QStringList parts = item ? item->text.split(QLatin1Char('\t')) : QStringList();
            int width = kMenuIndent + 24;
            for (const QString &part : parts)
                width += fm.horizontalAdvance(part);
            if (parts.size() > 1)
                width += kMenuShortcutGap;
            return {qBound(200, width, 420), Theme::instance().rowHeight(28)};
        }
        if (t == CT_PushButton) {
            const auto *b = qstyleoption_cast<const QStyleOptionButton *>(o);
            const QFontMetrics fm(Theme::instance().font(TextStyle::Body));
            return {qMax(88, (b ? fm.horizontalAdvance(b->text) : size.width()) + 28), Theme::instance().rowHeight(30)};
        }
        return QProxyStyle::sizeFromContents(t, o, size, w);
    }

    int pixelMetric(PixelMetric m, const QStyleOption *o, const QWidget *w) const override
    {
        switch (m) {
        case PM_MenuPanelWidth: return 1;
        case PM_MenuHMargin: return 0;
        case PM_MenuVMargin: return 4;
        case PM_SubMenuOverlap: return 0;
        case PM_ScrollBarExtent: return kScrollBar;
        case PM_ScrollView_ScrollBarOverlap: return 0;
        case PM_ToolTipLabelFrameWidth: return 6;
        default: return QProxyStyle::pixelMetric(m, o, w);
        }
    }

    int styleHint(StyleHint h, const QStyleOption *o, const QWidget *w, QStyleHintReturn *r) const override
    {
        switch (h) {
        case SH_ToolTip_WakeUpDelay: return 500;
        
        case SH_ScrollView_FrameOnlyAroundContents: return 0;
        case SH_ScrollBar_LeftClickAbsolutePosition: return 0;
        case SH_Widget_Animate: case SH_Widget_Animation_Duration: return 0;
        default: return QProxyStyle::styleHint(h, o, w, r);
        }
    }

private:
    static QString kind(const QWidget *w) { return w ? w->property("kind").toString() : QString(); }

    static QColor buttonText(const QStyleOptionButton &b, const QWidget *w)
    {
        if (!(b.state & State_Enabled))
            return tok(Tok::Disabled);
        const QString k = kind(w);
        return tok(k == QLatin1String("primary") ? Tok::OnAccent : k == QLatin1String("danger") ? Tok::Surface : Tok::Text);
    }

    static void pushButton(const QStyleOption *o, QPainter *p, const QWidget *w)
    {
        const QString k = kind(w);
        const bool enabled = o->state & State_Enabled, down = o->state & State_Sunken,
                   hover = enabled && o->state & State_MouseOver, focus = o->state & State_HasFocus;
        QColor fill = tok(Tok::Surface), border = tok(enabled ? Tok::Control : Tok::Line);
        if (enabled && !k.isEmpty())
            fill = border = tok(k == QLatin1String("danger") ? Tok::Danger : Tok::Accent);
        else if (down)
            fill = tok(Tok::Sel);
        else if (hover)
            fill = tok(Tok::Hover);
        frame(p, o->rect, border, fill, 2);
        if (focus) {
            // On a filled button the ring sits inside, separated by the surface colour.
            if (!k.isEmpty())
                frame(p, o->rect.adjusted(2, 2, -2, -2), tok(Tok::Surface), Qt::transparent, 1, 1);
            else
                frame(p, o->rect, tok(Tok::Focus), Qt::transparent, 2, 2);
        }
    }

    static void menuItem(const QStyleOptionMenuItem &m, QPainter *p)
    {
        if (m.menuItemType == QStyleOptionMenuItem::Separator) {
            p->fillRect(QRect(m.rect.x() + 1, m.rect.center().y(), m.rect.width() - 2, 1), tok(Tok::Line));
            return;
        }
        const bool enabled = m.state & State_Enabled;
        if (enabled && m.state & State_Selected)
            p->fillRect(m.rect, tok(Tok::Hover));
        const QColor color = tok(enabled ? Tok::Text : Tok::Disabled);
        if (m.checked)
            paintGlyph(*p, QRect(m.rect.x() + 8, m.rect.y(), 16, m.rect.height()), Glyph::Check, tok(Tok::Accent), 16);
        p->setFont(Theme::instance().font(TextStyle::Body));
        p->setPen(color);
        const QRect text = m.rect.adjusted(kMenuIndent, 0, -12, 0);
        const qsizetype tab = m.text.indexOf(QLatin1Char('\t'));
        p->drawText(text, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextShowMnemonic | Qt::TextSingleLine, tab < 0 ? m.text : m.text.left(tab));
        if (tab >= 0) {
            p->setPen(tok(enabled ? Tok::Text2 : Tok::Disabled));
            p->drawText(text, Qt::AlignVCenter | Qt::AlignRight | Qt::TextSingleLine, m.text.mid(tab + 1));
        }
        if (m.menuItemType == QStyleOptionMenuItem::SubMenu)
            paintGlyph(*p, QRect(m.rect.right() - 20, m.rect.y(), 16, m.rect.height()), Glyph::ChevronRight, tok(Tok::Text2), 16);
    }
};

} // namespace

QStyle *createLedgerStyle() { return new LedgerStyle; }

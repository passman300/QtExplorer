#include "ops/conflictdialog.h"

#include "core/os.h"
#include "ops/optext.h"
#include "theme/theme.h"

#include <QAccessible>
#include <QKeyEvent>
#include <QPainter>
#include <QScrollBar>

using namespace Qt::StringLiterals;
using qtx::Policy;

namespace {

constexpr int kPad = 12, kChoiceHeight = 26;
constexpr Policy kPolicies[] = {Policy::Replace, Policy::Skip, Policy::KeepBoth};

QString policyText(Policy p)
{
    return p == Policy::Replace ? u"Replace"_s : p == Policy::Skip ? u"Skip"_s : u"Keep both"_s;
}

int choiceWidth(int choice)
{
    const QFontMetrics fm(Theme::instance().font(TextStyle::Small));
    return fm.horizontalAdvance(policyText(kPolicies[choice])) + 20;
}

// The three choices side by side, right-aligned at `right`.
QRect choiceRect(int choice, int right, int y)
{
    int x = right + 1;
    for (int i = 2; i >= choice; --i)
        x -= choiceWidth(i) - 1; // neighbours share a border
    return {x - 1, y, choiceWidth(choice), kChoiceHeight};
}

// chosen: 0-2, or -1 for none (rows differ).
void paintChoices(QPainter &p, int right, int y, int chosen, int hover, bool canReplace)
{
    p.setFont(Theme::instance().font(TextStyle::Small));
    for (int i = 0; i < 3; ++i) {
        const QRect r = choiceRect(i, right, y);
        const bool enabled = i != 0 || canReplace;
        p.fillRect(r, i == chosen ? tok(Tok::Sel) : i == hover && enabled ? tok(Tok::Hover) : tok(Tok::Raised));
        p.setPen(tok(Tok::Control));
        p.drawRect(r.adjusted(0, 0, -1, -1));
        if (i == chosen)
            p.fillRect(r.x() + 1, r.bottom() - 2, r.width() - 2, 2, tok(Tok::Accent));
        p.setPen(enabled ? tok(Tok::Text) : tok(Tok::Disabled));
        p.drawText(r, Qt::AlignCenter, policyText(kPolicies[i]));
    }
}

int choiceAt(QPoint pos, int right, int y)
{
    for (int i = 0; i < 3; ++i) {
        if (choiceRect(i, right, y).contains(pos))
            return i;
    }
    return -1;
}

int indexOf(Policy p) { return p == Policy::Replace ? 0 : p == Policy::Skip ? 1 : 2; }

// "All items" and its three choices.
class AllRow : public QWidget {
public:
    AllRow(ConflictList *list, QWidget *parent) : QWidget(parent), list_(list)
    {
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setAccessibleName(QObject::tr("Choice for all items"));
        setFixedHeight(40);
        QObject::connect(list, &ConflictList::changed, this, [this] { update(); });
    }

protected:
    int common() const
    {
        int chosen = list_->count() ? indexOf(list_->policy(0)) : -1;
        for (int i = 1; i < list_->count(); ++i) {
            if (indexOf(list_->policy(i)) != chosen)
                return -1;
        }
        return chosen;
    }
    int right() const { return list_->viewport()->width() - kPad; } // in line with the rows
    int top() const { return (height() - kChoiceHeight) / 2; }
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), tok(Tok::Chrome));
        p.setFont(Theme::instance().font(TextStyle::Strong));
        p.setPen(tok(Tok::Text));
        p.drawText(rect().adjusted(kPad, 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft,
                   list_->count() == 1 ? u"This item"_s : u"All items"_s);
        paintChoices(p, right(), top(), common(), hover_, true);
        if (hasFocus()) {
            p.setPen(QPen(tok(Tok::Focus), 2));
            p.drawRect(rect().adjusted(1, 1, -1, -1));
        }
    }
    void mouseMoveEvent(QMouseEvent *e) override
    {
        hover_ = choiceAt(e->pos(), right(), top());
        update();
    }
    void leaveEvent(QEvent *) override
    {
        hover_ = -1;
        update();
    }
    void mousePressEvent(QMouseEvent *e) override
    {
        if (const int c = choiceAt(e->pos(), right(), top()); c >= 0)
            list_->setAll(kPolicies[c]);
    }
    void keyPressEvent(QKeyEvent *e) override
    {
        const int step = e->key() == Qt::Key_Right ? 1 : e->key() == Qt::Key_Left ? -1 : 0;
        if (!step)
            return QWidget::keyPressEvent(e);
        const int now = common();
        list_->setAll(kPolicies[now < 0 ? 1 : qBound(0, now + step, 2)]);
    }

private:
    ConflictList *list_;
    int hover_ = -1;
};

} // namespace

ConflictList::ConflictList(std::vector<qtx::Collision> rows, const QString &destDir, QWidget *parent)
    : QAbstractScrollArea(parent), rows_(std::move(rows)), policies_(rows_.size(), Policy::Skip), dest_(destDir)
{
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFocusPolicy(Qt::StrongFocus);
    viewport()->setMouseTracking(true);
    verticalScrollBar()->setSingleStep(24);
    setAccessibleName(tr("Items that already exist"));
    describe();
}

int ConflictList::rowHeight() const
{
    const QFontMetrics small(Theme::instance().font(TextStyle::Small));
    return 8 + kChoiceHeight + 4 + 2 * (small.height() + 2) + 8;
}

QSize ConflictList::sizeHint() const
{
    return {488, qMin(4, int(rows_.size())) * rowHeight() + (rows_.size() > 4 ? rowHeight() / 2 : 0)};
}

std::vector<qtx::Choice> ConflictList::choices() const
{
    std::vector<qtx::Choice> out;
    out.reserve(rows_.size());
    for (size_t i = 0; i < rows_.size(); ++i)
        out.push_back({rows_[i].from, policies_[i]});
    return out;
}

void ConflictList::setPolicy(int row, Policy p)
{
    if (p == Policy::Replace && !rows_[size_t(row)].canReplace)
        return;
    policies_[size_t(row)] = p;
    viewport()->update();
    describe();
    Q_EMIT changed();
}

void ConflictList::setAll(Policy p)
{
    for (size_t i = 0; i < rows_.size(); ++i) {
        if (p != Policy::Replace || rows_[i].canReplace)
            policies_[i] = p;
    }
    viewport()->update();
    describe();
    Q_EMIT changed();
}

void ConflictList::resizeEvent(QResizeEvent *)
{
    verticalScrollBar()->setPageStep(viewport()->height());
    verticalScrollBar()->setRange(0, qMax(0, int(rows_.size()) * rowHeight() - viewport()->height()));
}

void ConflictList::paintEvent(QPaintEvent *e)
{
    QPainter p(viewport());
    p.fillRect(e->rect(), tok(Tok::Raised));
    const int h = rowHeight(), offset = verticalScrollBar()->value(), right = viewport()->width() - kPad;
    const QFont &body = Theme::instance().font(TextStyle::Body), &small = Theme::instance().font(TextStyle::Small);
    const QFontMetrics fm(body), sm(small);
    const int first = offset / h, last = qMin(int(rows_.size()) - 1, (offset + viewport()->height()) / h);
    const int labelWidth = qMax(sm.horizontalAdvance(u"Existing"_s), sm.horizontalAdvance(u"Incoming"_s)) + 12;
    const int sizeWidth = sm.horizontalAdvance(u"9,999 bytes"_s) + 12;
    const QString base = dest_.endsWith(u'/') || dest_.endsWith(u'\\') ? dest_ : dest_ + QChar(QLatin1Char(qtx::kSeparator));
    for (int i = first; i <= last; ++i) {
        const qtx::Collision &c = rows_[size_t(i)];
        const QRect r(0, i * h - offset, viewport()->width(), h);
        paintChoices(p, right, r.y() + 8, indexOf(policies_[size_t(i)]), hover_.row == i ? hover_.choice : -1, c.canReplace);
        QString name = optext::fromEngine(c.to);
        name = name.startsWith(base) ? name.mid(base.size()) : optext::fileName(name); // where in the folder
        p.setFont(body);
        p.setPen(tok(Tok::Text));
        const int nameWidth = choiceRect(0, right, 0).x() - kPad - 12;
        p.drawText(QRect(kPad, r.y() + 8, nameWidth, kChoiceHeight), Qt::AlignVCenter | Qt::AlignLeft,
                   fm.elidedText(name.replace(u'\n', u' '), Qt::ElideMiddle, nameWidth));
        p.setFont(small);
        int y = r.y() + 8 + kChoiceHeight + 4;
        const auto line = [&](const QString &label, const qtx::ItemInfo &item, const qtx::ItemInfo &other) {
            const int lh = sm.height() + 2;
            int x = kPad;
            p.setPen(tok(Tok::Text2));
            p.drawText(QRect(x, y, labelWidth, lh), Qt::AlignVCenter, label);
            x += labelWidth;
            p.setPen(tok(Tok::Text));
            p.drawText(QRect(x, y, sizeWidth, lh), Qt::AlignVCenter,
                       item.isDir ? u"Folder"_s : item.isLink ? u"Link"_s : optext::bytes(item.size));
            x += sizeWidth;
            const QString date = optext::date(item.mtimeMs);
            p.drawText(QRect(x, y, right - x, lh), Qt::AlignVCenter, date);
            x += sm.horizontalAdvance(date) + 12;
            QStringList marks;
            if (item.mtimeMs / 1000 > other.mtimeMs / 1000)
                marks.push_back(u"Newer"_s);
            if (!item.isDir && !other.isDir && item.size > other.size)
                marks.push_back(u"Larger"_s);
            p.setPen(tok(Tok::Accent));
            p.drawText(QRect(x, y, right - x, lh), Qt::AlignVCenter, marks.join(u", "_s));
            y += lh;
        };
        line(u"Existing"_s, c.existing, c.incoming);
        line(u"Incoming"_s, c.incoming, c.existing);
        p.fillRect(r.x(), r.bottom(), r.width(), 1, tok(Tok::Line));
        if (showFocus_ && i == current_) {
            p.setPen(QPen(tok(Tok::Focus), 2));
            p.drawRect(r.adjusted(1, 1, -1, -2));
        }
    }
}

ConflictList::Hit ConflictList::hit(QPoint pos) const
{
    const int y = pos.y() + verticalScrollBar()->value(), row = y / rowHeight();
    if (row < 0 || row >= int(rows_.size()))
        return {};
    return {row, choiceAt({pos.x(), y - row * rowHeight()}, viewport()->width() - kPad, 8)};
}

void ConflictList::mousePressEvent(QMouseEvent *e)
{
    const Hit h = hit(e->pos());
    if (h.row < 0)
        return;
    showFocus_ = false;
    setCurrent(h.row);
    if (h.choice >= 0)
        setPolicy(h.row, kPolicies[h.choice]);
}

void ConflictList::mouseMoveEvent(QMouseEvent *e)
{
    if (const Hit h = hit(e->pos()); h != hover_) {
        hover_ = h;
        viewport()->update();
    }
}

void ConflictList::leaveEvent(QEvent *)
{
    hover_ = {};
    viewport()->update();
}

void ConflictList::setCurrent(int row)
{
    current_ = qBound(0, row, int(rows_.size()) - 1);
    QScrollBar *bar = verticalScrollBar();
    const int top = current_ * rowHeight();
    bar->setValue(qBound(top + rowHeight() - viewport()->height(), bar->value(), top));
    viewport()->update();
    describe();
}

void ConflictList::keyPressEvent(QKeyEvent *e)
{
    const int page = qMax(1, viewport()->height() / rowHeight());
    showFocus_ = true;
    switch (e->key()) {
    case Qt::Key_Up: return setCurrent(current_ - 1);
    case Qt::Key_Down: return setCurrent(current_ + 1);
    case Qt::Key_PageUp: return setCurrent(current_ - page);
    case Qt::Key_PageDown: return setCurrent(current_ + page);
    case Qt::Key_Home: return setCurrent(0);
    case Qt::Key_End: return setCurrent(int(rows_.size()) - 1);
    case Qt::Key_Left:
    case Qt::Key_Right: {
        const int least = rows_[size_t(current_)].canReplace ? 0 : 1;
        const int now = indexOf(policies_[size_t(current_)]);
        return setPolicy(current_, kPolicies[qBound(least, now + (e->key() == Qt::Key_Right ? 1 : -1), 2)]);
    }
    default: QAbstractScrollArea::keyPressEvent(e);
    }
}

void ConflictList::focusInEvent(QFocusEvent *e)
{
    showFocus_ = e->reason() != Qt::MouseFocusReason;
    viewport()->update();
}

void ConflictList::focusOutEvent(QFocusEvent *)
{
    showFocus_ = false;
    viewport()->update();
}

// A screen reader hears the current row and its choice.
void ConflictList::describe()
{
    if (rows_.empty())
        return;
    const qtx::Collision &c = rows_[size_t(current_)];
    setAccessibleDescription(optext::fileName(optext::fromEngine(c.to)) + u": "_s
                             + policyText(policies_[size_t(current_)]) + u". Existing "_s
                             + optext::bytes(c.existing.size) + u", "_s + optext::date(c.existing.mtimeMs)
                             + u". Incoming "_s + optext::bytes(c.incoming.size) + u", "_s
                             + optext::date(c.incoming.mtimeMs));
    QAccessibleEvent event(this, QAccessible::DescriptionChanged);
    QAccessible::updateAccessibility(&event);
}

ConflictDialog::ConflictDialog(QWidget *parent, std::vector<qtx::Collision> rows, const QString &destDir)
    : OpDialog(parent, optext::fileName(destDir) + u" already has "_s + optext::number(rows.size()) + u" of these items"_s, {})
{
    setFixedWidth(520);
    list_ = new ConflictList(std::move(rows), destDir, this);
    auto *all = new AllRow(list_, this);
    addContent(all);
    addContent(list_);
    setButtons(u"Continue"_s, OpButton::Kind::Primary, u"Cancel"_s);
}

#include "shell/addressbar.h"

#include "core/os.h"
#include "core/utf.h"
#include "listing/dirview.h"
#include "shell/controls.h"
#include "view/format.h"

#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QRegularExpression>

using namespace Qt::StringLiterals;

namespace {

constexpr int kChevron = 16, kMaxSuggestions = 8, kMaxMenu = 300;

QPoint inWindow(const QWidget *w, QPoint p) { return w->mapTo(w->window(), p); }

// Names of the folders in `dir`, sorted. Blocking.
QStringList foldersIn(const AppContext::Lister &lister, const QString &dir, const std::string &prefix, bool hidden, int limit, const qtx::CancelToken &token)
{
    qtx::ListingPtr listing;
    lister(toNative(dir), token, [&](qtx::ListEvent e) { listing = std::move(e.listing); });
    QStringList out;
    if (!listing)
        return out;
    const qtx::ViewPtr view = qtx::buildView(listing, {.showHidden = hidden || prefix.starts_with('.')}, {}, token);
    if (!view)
        return out;
    for (const uint32_t row : view->rows) {
        if (!(listing->entries[row].attrs & qtx::kDir) || out.size() >= limit)
            break; // folders come first
        if (qtx::foldCase(listing->name(row)).starts_with(prefix))
            out.append(childOf(dir, toQString(listing->name(row))));
    }
    return out;
}

} // namespace

class AddressBar::Suggestions : public QWidget {
public:
    explicit Suggestions(AddressBar *bar) : QWidget(bar->window()), bar_(bar)
    {
        setMouseTracking(true);
        setAttribute(Qt::WA_OpaquePaintEvent);
    }
    void setItems(const QStringList &items)
    {
        items_ = items;
        current_ = -1;
        if (items.isEmpty())
            return hide();
        const QPoint at = inWindow(bar_, {0, bar_->height() - 2});
        setGeometry(at.x(), at.y(), bar_->width(), rowHeight() * int(items.size()) + 2);
        show();
        raise();
        update();
    }
    const QStringList &items() const { return items_; }
    QString current() const { return current_ >= 0 ? items_.at(current_) : QString(); }
    void clearCurrent()
    {
        current_ = -1;
        update();
    }
    void step(int by)
    {
        const int n = int(items_.size());
        current_ = current_ < 0 ? (by > 0 ? 0 : n - 1) : (current_ + by + n) % n;
        update();
    }

protected:
    static int rowHeight() { return Theme::instance().rowHeight(28); }
    int rowAt(QPoint p) const { return qBound(0, (p.y() - 1) / rowHeight(), int(items_.size()) - 1); }
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), tok(Tok::Raised));
        p.setFont(Theme::instance().font(TextStyle::Body));
        for (int i = 0; i < items_.size(); ++i) {
            const QRect r(1, 1 + i * rowHeight(), width() - 2, rowHeight());
            if (i == current_)
                p.fillRect(r, tok(Tok::Hover));
            paintGlyph(p, {r.x() + 8, r.y(), 16, r.height()}, Glyph::Folder, tok(Tok::Folder), 16);
            p.setPen(tok(Tok::Text));
            const QRect text = r.adjusted(32, 0, -8, 0);
            p.drawText(text, Qt::AlignVCenter | Qt::TextSingleLine, elideName(items_.at(i), QFontMetricsF(p.font()), text.width()));
        }
        p.setPen(tok(Tok::Control));
        p.drawRect(rect().adjusted(0, 0, -1, -1));
    }
    void mouseMoveEvent(QMouseEvent *e) override
    {
        if (const int row = rowAt(e->position().toPoint()); row != std::exchange(current_, row))
            update();
    }
    void mousePressEvent(QMouseEvent *e) override
    {
        const QString path = items_.at(rowAt(e->position().toPoint()));
        bar_->stopEditing();
        Q_EMIT bar_->folderRequested(path);
    }

private:
    AddressBar *bar_;
    QStringList items_;
    int current_ = -1;
};

AddressBar::AddressBar(AppContext &ctx, QWidget *parent) : QWidget(parent), ctx_(ctx),
    more_(new FlatButton(Glyph::Ellipsis, u"Folders above"_s, this)), field_(new QLineEdit(this))
{
    setAccessibleName(u"Address"_s);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setCursor(Qt::IBeamCursor);
    more_->setCursor(Qt::ArrowCursor);
    more_->hide();
    connect(more_, &FlatButton::clicked, this, &AddressBar::showHiddenCrumbs);
    field_->setAccessibleName(u"Path"_s);
    field_->setTextMargins(4, 0, 4, 0);
    field_->hide();
    field_->installEventFilter(this);
    connect(field_, &QLineEdit::returnPressed, this, &AddressBar::submit);
    connect(field_, &QLineEdit::textEdited, this, [this](const QString &text) {
        showError({});
        suggest(text);
    });
    const auto fonts = [this] { field_->setFont(Theme::instance().font(TextStyle::Body)); place(); };
    fonts();
    connect(&Theme::instance(), &Theme::changed, this, fonts);
}

QSize AddressBar::sizeHint() const { return {300, Theme::instance().rowHeight(28)}; }
bool AddressBar::isEditing() const { return !field_->isHidden(); }
QStringList AddressBar::suggestions() const { return list_ && list_->isVisible() ? list_->items() : QStringList(); }
QString AddressBar::error() const { return error_ && error_->isVisible() ? error_->text() : QString(); }

void AddressBar::setPath(const QString &path)
{
    if (path == path_)
        return;
    path_ = path;
    rebuild();
}

void AddressBar::rebuild()
{
    for (const Crumb &c : std::as_const(crumbs_)) {
        c.name->hide();
        c.name->deleteLater();
        c.chevron->hide();
        c.chevron->deleteLater();
    }
    crumbs_.clear();
    for (QString at = path_; !at.isEmpty(); at = parentOf(at)) {
        QString name = fileNameOf(at);
        if (name.size() > 1 && name.endsWith(u'\\'))
            name.chop(1); // C:
        auto *button = new FlatButton(Glyph::None, name, this);
        button->setStrong(at == path_);
        button->setToolTip(at);
        button->setCursor(Qt::ArrowCursor);
        connect(button, &FlatButton::clicked, this, [this, at] {
            if (QGuiApplication::keyboardModifiers() & Qt::ControlModifier)
                Q_EMIT folderInTabRequested(at);
            else
                Q_EMIT folderRequested(at);
        });
        auto *chevron = new FlatButton(Glyph::ChevronRight, u"Folders in %1"_s.arg(name), this);
        chevron->setCursor(Qt::ArrowCursor);
        connect(chevron, &FlatButton::clicked, this, [this, at, chevron] { showSubfolders(at, chevron); });
        crumbs_.prepend({at, button, chevron});
    }
    // Tab order and arrow keys follow the path.
    QWidget *before = more_;
    for (const Crumb &c : std::as_const(crumbs_)) {
        setTabOrder(before, c.name);
        setTabOrder(c.name, c.chevron);
        before = c.chevron;
    }
    place();
}

void AddressBar::resizeEvent(QResizeEvent *) { place(); }

void AddressBar::place()
{
    field_->setGeometry(rect());
    if (isEditing())
        return;
    const int h = height(), space = width() - 24; // some empty space stays clickable
    int used = 0;
    firstShown_ = crumbs_.size();
    for (qsizetype i = crumbs_.size() - 1; i >= 0; --i) {
        const int w = crumbs_[i].name->sizeHint().width() + kChevron;
        const int reserve = i > 0 ? more_->sizeHint().width() : 0;
        if (used + w + reserve > space && i < crumbs_.size() - 1)
            break;
        used += w;
        firstShown_ = i;
    }
    int x = 0;
    more_->setVisible(firstShown_ > 0);
    if (firstShown_ > 0) {
        more_->setGeometry(0, 0, more_->sizeHint().width(), h);
        x = more_->width();
    }
    for (qsizetype i = 0; i < crumbs_.size(); ++i) {
        const Crumb &c = crumbs_[i];
        const bool on = i >= firstShown_;
        c.name->setVisible(on);
        c.chevron->setVisible(on);
        if (!on)
            continue;
        const int w = qMin(c.name->sizeHint().width(), qMax(40, width() - x - kChevron));
        c.name->setGeometry(x, 0, w, h);
        c.chevron->setGeometry(x + w, 0, kChevron, h);
        x += w + kChevron;
    }
}

void AddressBar::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), tok(Tok::Surface));
}

void AddressBar::mousePressEvent(QMouseEvent *e)
{
    if (e->button() == Qt::LeftButton)
        edit();
    else
        e->ignore();
}

void AddressBar::edit()
{
    for (const Crumb &c : std::as_const(crumbs_)) {
        c.name->hide();
        c.chevron->hide();
    }
    more_->hide();
    field_->setText(path_);
    field_->setGeometry(rect());
    field_->show();
    field_->setFocus(Qt::ShortcutFocusReason);
    field_->selectAll();
}

void AddressBar::stopEditing()
{
    if (!isEditing())
        return;
    suggestToken_.cancel();
    submitToken_.cancel();
    const bool focused = field_->hasFocus(); // hiding it passes the focus on
    field_->hide();
    if (list_)
        list_->hide();
    showError({});
    place();
    Q_EMIT editingFinished(focused);
}

QString AddressBar::expand(QString text, const QString &base)
{
    text = text.trimmed();
    if (text.size() >= 2 && text.startsWith(u'"') && text.endsWith(u'"'))
        text = text.mid(1, text.size() - 2);
    if (text.isEmpty())
        return {};
    static const QRegularExpression variable(u"%([^%/\\\\]+)%"_s);
    qsizetype from = 0;
    for (QRegularExpressionMatch m; (m = variable.match(text, from)).hasMatch();) {
        const QByteArray name = m.captured(1).toLocal8Bit();
        const QString value = qEnvironmentVariable(name.constData());
        if (value.isEmpty()) {
            from = m.capturedEnd();
            continue;
        }
        text.replace(m.capturedStart(), m.capturedLength(), value);
        from = m.capturedStart() + value.size();
    }
    if (text == u"~" || text.startsWith(u"~/") || text.startsWith(u"~\\"))
        text.replace(0, 1, QDir::homePath());
#ifdef Q_OS_WIN
    if (text.size() == 2 && text[1] == u':')
        text += u'\\';
#endif
    // Joining does not resolve "..", so that is done on the text.
    if (QDir::isRelativePath(text))
        text = childOf(base, text);
    const bool unc = text.startsWith(u"\\\\") || text.startsWith(u"//");
    text = unc ? text : QDir::cleanPath(QDir::fromNativeSeparators(text));
    return toQString(qtx::normalizePath(toNative(text)));
}

void AddressBar::submit()
{
    if (list_ && list_->isVisible() && !list_->current().isEmpty()) {
        const QString path = list_->current();
        stopEditing();
        Q_EMIT folderRequested(path);
        return;
    }
    const QString path = expand(field_->text(), path_);
    if (path.isEmpty())
        return stopEditing();
    suggestToken_.cancel();
    if (list_)
        list_->hide();
    ctx_.jobs().run(qtx::Lane::Io, submitToken_.renew(), [this, jobs = &ctx_.jobs(), path](const qtx::CancelToken &token) {
        const QFileInfo info(path);
        const bool exists = info.exists(), file = exists && !info.isDir();
        jobs->post(token, [this, path, exists, file] {
            // A share that does not answer gets the folder's own message, with its button.
            if (!exists && !path.startsWith(u"\\\\"))
                return showError(u"No folder or file at this path."_s);
            stopEditing();
            if (file)
                Q_EMIT fileRequested(path);
            else
                Q_EMIT folderRequested(path);
        });
    });
}

void AddressBar::suggest(const QString &typed)
{
    if (list_)
        list_->clearCurrent(); // Enter now means the typed text
    const QString full = expand(typed, path_);
    const bool inside = typed.endsWith(u'/') || typed.endsWith(u'\\');
    const QString dir = inside ? full : parentOf(full);
    if (typed.trimmed().isEmpty() || dir.isEmpty()) {
        suggestToken_.cancel();
        if (list_)
            list_->hide();
        return;
    }
    const std::string prefix = inside ? std::string() : qtx::foldCase(toNative(fileNameOf(full)));
    ctx_.jobs().run(qtx::Lane::Io, suggestToken_.renew(), [=, this, jobs = &ctx_.jobs(), lister = ctx_.lister()](const qtx::CancelToken &token) {
        const QStringList found = foldersIn(lister, dir, prefix, false, kMaxSuggestions, token);
        jobs->post(token, [this, found] {
            if (!isEditing())
                return;
            if (!list_)
                list_ = new Suggestions(this);
            list_->setItems(found);
        });
    });
}

void AddressBar::complete(const QString &path)
{
    const QString text = path.endsWith(QLatin1Char(qtx::kSeparator)) ? path : path + QLatin1Char(qtx::kSeparator);
    field_->setText(text);
    suggest(text);
}

bool AddressBar::eventFilter(QObject *watched, QEvent *e)
{
    if (watched != field_)
        return QWidget::eventFilter(watched, e);
    if (e->type() == QEvent::ShortcutOverride && static_cast<QKeyEvent *>(e)->key() == Qt::Key_Escape) {
        e->accept();
        return true;
    }
    if (e->type() == QEvent::KeyPress) {
        const bool listed = list_ && list_->isVisible();
        switch (static_cast<QKeyEvent *>(e)->key()) {
        case Qt::Key_Escape: stopEditing(); return true;
        case Qt::Key_Down: case Qt::Key_Up:
            if (listed)
                list_->step(static_cast<QKeyEvent *>(e)->key() == Qt::Key_Down ? 1 : -1);
            return true;
        case Qt::Key_Tab: case Qt::Key_Backtab:
            if (listed) {
                complete(list_->current().isEmpty() ? list_->items().first() : list_->current());
                return true;
            }
            break;
        default: break;
        }
    } else if (e->type() == QEvent::FocusOut) {
        const auto reason = static_cast<QFocusEvent *>(e)->reason();
        if (reason != Qt::PopupFocusReason && reason != Qt::ActiveWindowFocusReason)
            QMetaObject::invokeMethod(this, [this] { if (!field_->hasFocus()) stopEditing(); }, Qt::QueuedConnection);
    }
    return QWidget::eventFilter(watched, e);
}

void AddressBar::showError(const QString &text)
{
    if (text.isEmpty()) {
        if (error_)
            error_->hide();
        return;
    }
    if (!error_) {
        error_ = new QLabel(window());
        error_->setTextFormat(Qt::PlainText);
        error_->setAutoFillBackground(true);
        error_->setMargin(6);
    }
    QPalette p = error_->palette();
    p.setColor(QPalette::Window, tok(Tok::DangerBg));
    p.setColor(QPalette::WindowText, tok(Tok::Danger));
    error_->setPalette(p);
    error_->setFont(Theme::instance().font(TextStyle::Small));
    error_->setText(text);
    error_->adjustSize();
    error_->move(inWindow(this, {0, height() + 2}));
    error_->show();
    error_->raise();
}

void AddressBar::showSubfolders(const QString &path, QWidget *below)
{
    ctx_.jobs().run(qtx::Lane::Io, menuToken_.renew(),
                    [=, this, jobs = &ctx_.jobs(), lister = ctx_.lister(), hidden = ctx_.settings.showHidden, anchor = QPointer(below)](const qtx::CancelToken &token) {
        const QStringList folders = foldersIn(lister, path, {}, hidden, kMaxMenu, token);
        jobs->post(token, [this, folders, anchor] {
            if (!anchor)
                return;
            auto *menu = new QMenu(this);
            menu->setAttribute(Qt::WA_DeleteOnClose);
            for (const QString &folder : folders)
                menu->addAction(fileNameOf(folder).replace(u'&', u"&&"_s), this, [this, folder] { Q_EMIT folderRequested(folder); });
            if (folders.isEmpty())
                menu->addAction(u"No folders"_s)->setEnabled(false);
            menu->popup(anchor->mapToGlobal(QPoint(0, anchor->height() + 2)));
        });
    });
}

void AddressBar::showHiddenCrumbs()
{
    auto *menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    for (qsizetype i = firstShown_ - 1; i >= 0; --i)
        menu->addAction(crumbs_[i].name->text().replace(u'&', u"&&"_s), this, [this, path = crumbs_[i].path] { Q_EMIT folderRequested(path); });
    menu->popup(more_->mapToGlobal(QPoint(0, more_->height() + 2)));
}

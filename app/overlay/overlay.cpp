#include "overlay/overlay.h"

#include "overlay/finder.h"
#include "overlay/overlaylist.h"
#include "shell/folderpage.h"
#include "shell/mainwindow.h"
#include "shell/sidebar.h"
#include "theme/controls.h"
#include "view/format.h"

#include <QAccessible>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>

using namespace Qt::StringLiterals;
using qtx::VolumeState;

namespace {

constexpr int kWidth = 720, kTop = 72, kRows = 12, kSlowMs = 150;
constexpr int kRecentSearches = 8, kRecentFolders = 30;
constexpr int kInsideWord = 100; // in rank(): at least one term starts inside a word
constexpr int kFoldersIdle = 5, kFoldersFound = 6;

QStringList termsOf(const QString &text) { return text.split(u' ', Qt::SkipEmptyParts); }

// Lower is better; -1 = no match. All terms have to occur.
int rank(const QString &text, const QStringList &terms)
{
    int sum = 0;
    for (const QString &term : terms) {
        const qsizetype at = text.indexOf(term, 0, Qt::CaseInsensitive);
        if (at < 0)
            return -1;
        sum += at == 0 ? 0 : text[at - 1].isLetterOrNumber() ? kInsideWord : 1;
    }
    return sum;
}

QString driveName(const QString &root) { return root.endsWith(u'\\') ? root.chopped(1) : root; }

} // namespace

class Overlay::Panel : public QWidget {
public:
    explicit Panel(QWidget *parent) : QWidget(parent) { setAttribute(Qt::WA_OpaquePaintEvent); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), tok(Tok::Raised));
        p.setPen(tok(Tok::Control));
        p.drawRect(rect().adjusted(0, 0, -1, -1));
    }
    void mousePressEvent(QMouseEvent *) override {} // outside of it, a click closes
};

Overlay::Overlay(MainWindow &window) : QWidget(window.centralWidget()), window_(window), panel_(new Panel(this))
{
    hide();
    finder_ = new Finder(window.context(), this);
    field_ = new QLineEdit(panel_);
    field_->setFrame(false);
    field_->installEventFilter(this);
    here_ = new FlatButton(Glyph::None, u"This folder"_s, panel_);
    all_ = new FlatButton(Glyph::None, u"Everywhere"_s, panel_);
    for (FlatButton *b : {here_, all_}) {
        b->setCheckable(true);
        b->setAutoExclusive(true);
        b->setSmall(true);
        b->setFill(Tok::Raised);
        b->setFocusPolicy(Qt::NoFocus); // Tab switches between them
        connect(b, &FlatButton::clicked, this, [this, b] { setEverywhere(b == all_); });
    }
    here_->setChecked(true);
    list_ = new OverlayList(panel_);
    list_->setFrameShape(QFrame::NoFrame);
    connect(list_, &VirtualView::activated, this, &Overlay::run);
    connect(list_, &VirtualView::selectionChanged, this, [this] {
        if (const int at = list_->current(); at >= 0) { // the focus stays in the field
            field_->setAccessibleDescription(list_->accessibleText(at));
            QAccessibleEvent event(field_, QAccessible::DescriptionChanged);
            QAccessible::updateAccessibility(&event);
        }
    });
    const auto label = [this] {
        auto *l = new QLabel(panel_);
        l->setTextFormat(Qt::PlainText);
        return l;
    };
    message_ = label();
    message_->setAlignment(Qt::AlignCenter);
    message_->setWordWrap(true);
    notice_ = label();
    notice_->setWordWrap(true);
    left_ = label();
    right_ = label();
    right_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    indexButton_ = framedButton(u"Index drives"_s, "", panel_);
    indexButton_->setFocusPolicy(Qt::ClickFocus);
    connect(indexButton_, &QPushButton::clicked, this, [this] {
        const QStringList drives = unindexedDrives();
        for (const QString &root : drives)
            window_.context().index().open(toNative(root));
        field_->setFocus();
    });
    slow_.setSingleShot(true);
    slow_.setInterval(kSlowMs);
    connect(&slow_, &QTimer::timeout, this, &Overlay::sync);

    restyle();
    connect(&Theme::instance(), &Theme::changed, this, &Overlay::restyle);
    connect(field_, &QLineEdit::textChanged, this, &Overlay::textChanged);
    connect(finder_, &Finder::changed, this, &Overlay::showHits);
    connect(&window.context(), &AppContext::volumeChanged, this, [this](const VolumeState &s) {
        if (!isOpen() || mode_ != Mode::Search)
            return;
        if (s.phase != VolumeState::Scanning && !query_.isEmpty()) {
            query_.clear(); // the index is another one now
            return textChanged();
        }
        sync();
    });
    connect(&window, &MainWindow::folderChanged, this, [this](const QString &path) {
        close();
        rememberFolder(path);
    });
    window.centralWidget()->installEventFilter(this);

    auto &commands = window.commands();
    commands.add({.id = QString(cmd::Search), .text = u"Search"_s, .key = QKeySequence(Qt::CTRL | Qt::Key_F), .more = {QKeySequence(Qt::CTRL | Qt::Key_E), QKeySequence(Qt::Key_F3)},
                  .run = [this] { open(Mode::Search); }, .glyph = Glyph::Search});
    commands.add({.id = QString(cmd::Palette), .text = u"Go to a folder or run a command"_s, .key = QKeySequence(Qt::CTRL | Qt::Key_K), .run = [this] { open(Mode::Palette); }});
}

// ---- looks ----

void Overlay::restyle()
{
    const Theme &t = Theme::instance();
    QFont big = t.font(TextStyle::Body);
    big.setPixelSize(QFontInfo(big).pixelSize() + 2);
    field_->setFont(big);
    QPalette p = field_->palette();
    p.setColor(QPalette::Base, tok(Tok::Raised));
    field_->setPalette(p);
    const auto paint = [&](QLabel *l, TextStyle style, Tok color) {
        l->setFont(t.font(style));
        QPalette palette = l->palette();
        palette.setColor(QPalette::WindowText, tok(color));
        l->setPalette(palette);
    };
    paint(message_, TextStyle::Body, Tok::Text2);
    paint(notice_, TextStyle::Small, Tok::Text2);
    paint(left_, TextStyle::Small, Tok::Text2);
    paint(right_, TextStyle::Small, Tok::Text2);
    place();
    update();
}

void Overlay::place()
{
    setGeometry(parentWidget()->rect());
    const int w = qMin(kWidth, width() - 48), pad = 12;
    const int input = Theme::instance().rowHeight(40), foot = Theme::instance().rowHeight(28);
    int right = w - pad;
    for (FlatButton *b : {all_, here_}) {
        b->setVisible(mode_ == Mode::Search);
        if (mode_ != Mode::Search)
            continue;
        const QSize s = b->sizeHint();
        right -= s.width();
        b->setGeometry(right, (input - s.height()) / 2, s.width(), s.height());
        right -= 2;
    }
    field_->setGeometry(pad - 4, 1, right - pad, input - 1);
    int y = input + 1; // a line stands above this
    const int top = kTop, most = qMax(OverlayList::rowHeight() * 3, height() - top - 24 - input - 2 * foot);
    const int rows = qMin(list_->count(), kRows) * OverlayList::rowHeight();
    list_->setVisible(rows > 0);
    message_->setVisible(rows == 0 && !message_->text().isEmpty());
    if (rows > 0) {
        list_->setGeometry(1, y, w - 2, qMin(rows, most));
        y = list_->geometry().bottom() + 1;
    } else if (!message_->text().isEmpty()) {
        message_->setGeometry(pad, y, w - 2 * pad, 96);
        y += 96;
    }
    const bool button = !indexButton_->isHidden();
    notice_->setVisible(!notice_->text().isEmpty());
    if (!notice_->text().isEmpty()) {
        const int room = w - 2 * pad - (button ? indexButton_->sizeHint().width() + pad : 0);
        const int h = qMax(notice_->heightForWidth(room) + 12, button ? indexButton_->sizeHint().height() + 12 : 0);
        notice_->setGeometry(pad, y, room, h);
        if (button)
            indexButton_->setGeometry(w - pad - indexButton_->sizeHint().width(), y + (h - indexButton_->sizeHint().height()) / 2,
                                      indexButton_->sizeHint().width(), indexButton_->sizeHint().height());
        y += h;
    }
    const bool footer = !left_->text().isEmpty() || !right_->text().isEmpty();
    left_->setVisible(footer);
    right_->setVisible(footer);
    if (footer) {
        const int hint = QFontMetrics(right_->font()).horizontalAdvance(right_->text());
        right_->setGeometry(w - pad - hint, y, hint, foot);
        left_->setGeometry(pad, y, qMax(0, w - 3 * pad - hint), foot);
        y += foot;
    }
    panel_->setGeometry((width() - w) / 2, top, w, y + 1);
}

void Overlay::paintEvent(QPaintEvent *e) { QPainter(this).fillRect(e->rect(), QColor(0, 0, 0, 51)); }

// ---- open and close ----

void Overlay::open(Mode mode)
{
    if (isOpen() && mode_ == mode)
        return field_->selectAll();
    if (!isOpen())
        focusBefore_ = window_.focusWidget();
    mode_ = mode;
    finder_->stop();
    query_.clear();
    indexFolders_.clear();
    foldersFor_.clear();
    const QString where = fileNameOf(window_.page().path());
    field_->setPlaceholderText(mode == Mode::Search ? u"Search %1"_s.arg(everywhere_ ? u"everywhere"_s : where) : u"Go to a folder or run a command"_s);
    field_->setAccessibleName(mode == Mode::Search ? u"Search"_s : field_->placeholderText());
    {
        const QSignalBlocker block(field_);
        field_->clear();
    }
    raise();
    show();
    textChanged();
    field_->setFocus(Qt::ShortcutFocusReason);
}

void Overlay::close()
{
    if (!isOpen())
        return;
    finder_->stop();
    folders_.cancel();
    slow_.stop();
    const bool focused = isAncestorOf(window_.focusWidget());
    if (focused && focusBefore_ && focusBefore_->isVisible())
        focusBefore_->setFocus();
    else if (focused)
        window_.page().focusTarget()->setFocus();
    hide();
}

void Overlay::mousePressEvent(QMouseEvent *) { close(); }

bool Overlay::eventFilter(QObject *watched, QEvent *e)
{
    if (watched == parentWidget()) {
        if (e->type() == QEvent::Resize && isOpen())
            place();
        return false;
    }
    if (watched != field_ || (e->type() != QEvent::ShortcutOverride && e->type() != QEvent::KeyPress))
        return QWidget::eventFilter(watched, e);
    auto *key = static_cast<QKeyEvent *>(e);
    if (e->type() == QEvent::KeyPress)
        return keyPressed(key);
    // The window's shortcuts stay quiet, or Ctrl+W would close the tab below. The two that
    // open this overlay still work.
    const QKeySequence pressed(key->keyCombination());
    for (const QAnyStringView id : {QAnyStringView(cmd::Search), QAnyStringView(cmd::Palette)}) {
        const Command *c = window_.commands().find(id);
        if (pressed == c->key || c->more.contains(pressed))
            return false;
    }
    e->accept();
    return true;
}

bool Overlay::keyPressed(QKeyEvent *e)
{
    switch (e->key()) {
    case Qt::Key_Escape: close(); return true;
    case Qt::Key_Up:
    case Qt::Key_Down:
    case Qt::Key_PageUp:
    case Qt::Key_PageDown: list_->move(Qt::Key(e->key())); return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (list_->current() >= 0)
            run(list_->current(), e->modifiers());
        return true;
    case Qt::Key_Tab:
    case Qt::Key_Backtab:
        if (mode_ == Mode::Search)
            setEverywhere(!everywhere_);
        return true;
    default: return false;
    }
}

// ---- content ----

QString Overlay::message() const { return message_->isHidden() ? QString() : message_->text(); }
QString Overlay::notice() const { return notice_->text(); }
QString Overlay::footer() const { return left_->text(); }
QString Overlay::scopeFolder() const { return window_.page().path(); }

void Overlay::setEverywhere(bool on)
{
    everywhere_ = on;
    (on ? all_ : here_)->setChecked(true);
    field_->setPlaceholderText(u"Search %1"_s.arg(on ? u"everywhere"_s : fileNameOf(scopeFolder())));
    query_.clear();
    textChanged();
}

void Overlay::textChanged()
{
    const QString text = field_->text().simplified();
    list_->setTerms(termsOf(text));
    if (mode_ == Mode::Palette)
        return showPalette();
    if (text == query_ && !text.isEmpty())
        return;
    query_ = text;
    if (text.isEmpty()) {
        finder_->stop();
        slow_.stop();
        return showRecent();
    }
    slow_.start();
    finder_->start(text, everywhere_ ? QString() : scopeFolder());
    sync(); // the old results stay until there are new ones
}

void Overlay::showRecent()
{
    QVector<Row> rows;
    for (const QString &text : std::as_const(window_.context().settings.searches))
        rows.append({Row::Recent, text, {}, text});
    if (!rows.isEmpty())
        rows.prepend({Row::Heading, u"Recent searches"_s, {}, {}});
    setRows(std::move(rows));
}

void Overlay::showHits(bool restarted)
{
    if (mode_ != Mode::Search)
        return;
    const auto &hits = finder_->hits();
    QVector<Row> rows;
    const size_t from = restarted ? 0 : size_t(list_->count());
    for (size_t i = from; i < hits.size(); ++i) {
        const QString path = toQString(hits[i].path);
        rows.append({hits[i].attrs & qtx::kDir ? Row::Folder : Row::File, toQString(std::string_view(hits[i].path).substr(hits[i].nameOff)),
                     parentOf(path), path, hits[i].attrs});
    }
    if (restarted)
        return setRows(std::move(rows), true);
    const bool none = list_->count() == 0;
    list_->append(rows);
    if (none)
        list_->selectFirst();
    sync();
}

void Overlay::showPalette()
{
    const QStringList terms = termsOf(field_->text());
    const Settings &settings = window_.context().settings;
    QVector<std::pair<int, Row>> folders, commands;
    QSet<QString> seen{window_.page().path()};
    const auto offer = [&](const QString &path, const QString &name) {
        const int r = rank(name, terms);
        if (r < 0 || seen.contains(path))
            return;
        seen.insert(path);
        const QString parent = parentOf(path);
        folders.append({r, {Row::Folder, name, parent.isEmpty() ? path : parent, path, qtx::kDir}});
    };
    for (const QString &path : settings.recent)
        offer(path, fileNameOf(path));
    for (const QString &path : settings.pins)
        offer(path, fileNameOf(path));
    for (const auto &place : window_.context().places())
        offer(place.path, place.name);
    if (!terms.isEmpty()) {
        for (const auto &drive : window_.context().drives())
            offer(toQString(drive.root), driveName(toQString(drive.root)));
        // The index adds to this in a moment. Until then its previous answer is shown as far as it still fits.
        for (const Row &row : std::as_const(indexFolders_))
            offer(row.target, row.text);
        if (const QString text = field_->text().simplified(); text != foldersFor_) {
            foldersFor_ = text;
            folders_ = window_.context().index().search({.text = toNative(text), .mustAttrs = qtx::kDir, .limit = 2 * kFoldersFound}, [this](qtx::SearchResult r) {
                indexFolders_.clear();
                for (const qtx::Hit &hit : r.hits)
                    indexFolders_.append({Row::Folder, toQString(std::string_view(hit.path).substr(hit.nameOff)), {}, toQString(hit.path), qtx::kDir});
                showPalette();
            });
        }
    }
    for (const Command &c : window_.commands().all()) {
        const int r = rank(c.text, terms);
        if (r >= 0 && c.id != cmd::Palette && CommandRegistry::isVisible(c) && CommandRegistry::isEnabled(c))
            commands.append({r, {Row::Command, c.text, keyText(c.key), c.id, quint16(c.glyph)}});
    }
    const auto better = [](const auto &a, const auto &b) { return a.first < b.first; };
    if (!terms.isEmpty()) {
        std::ranges::stable_sort(folders, better);
        std::ranges::stable_sort(commands, better);
    }
    QVector<Row> rows;
    const auto group = [&rows](const QString &title, const QVector<std::pair<int, Row>> &from, qsizetype most) {
        if (from.isEmpty())
            return;
        rows.append({Row::Heading, title, {}, {}});
        for (qsizetype i = 0; i < qMin(most, from.size()); ++i)
            rows.append(from[i].second);
    };
    if (terms.isEmpty()) {
        group(u"Folders"_s, folders, kFoldersIdle);
        group(u"Commands"_s, commands, commands.size());
    } else {
        // What was typed for a command finds it at the top, whatever folders are called. But
        // "old" does not mean "New folder".
        const auto inside = std::ranges::partition_point(commands, [](const auto &c) { return c.first < kInsideWord; });
        group(u"Commands"_s, {commands.begin(), inside}, commands.size());
        group(u"Folders"_s, folders, kFoldersFound);
        group(u"Other commands"_s, {inside, commands.end()}, commands.size());
    }
    setRows(std::move(rows));
}

void Overlay::setRows(QVector<Row> rows, bool keepCurrent)
{
    if (rows == list_->rows() && list_->current() >= 0)
        return sync(); // the same answer does not move the selection
    const QString chosen = keepCurrent && list_->current() > 0 ? list_->rows()[list_->current()].target : QString();
    list_->setRows(std::move(rows));
    list_->verticalScrollBar()->setValue(0);
    const auto same = std::ranges::find(list_->rows(), chosen, &Row::target);
    if (!chosen.isEmpty() && same != list_->rows().end())
        list_->setCurrent(int(same - list_->rows().begin()));
    else
        list_->selectFirst();
    sync();
}

QStringList Overlay::unindexedDrives() const
{
    QStringList out;
    const AppContext &ctx = window_.context();
    for (const auto &drive : ctx.drives()) {
        const QString root = toQString(drive.root);
        const VolumeState *s = ctx.volumeState(root);
        if (!drive.remote && (!s || (s->source == VolumeState::Nothing && s->phase != VolumeState::Scanning)))
            out.append(root);
    }
    return out;
}

void Overlay::sync()
{
    const AppContext &ctx = window_.context();
    QString message, notice, left, right;
    bool offerIndex = false;
    if (mode_ == Mode::Palette) {
        if (!list_->count())
            message = u"No folder or command matches \"%1\"."_s.arg(field_->text().simplified());
    } else {
        bool usable = !everywhere_, scanning = false;
        if (everywhere_) {
            for (const auto &drive : ctx.drives()) {
                const VolumeState *s = ctx.volumeState(toQString(drive.root));
                if (!s)
                    continue;
                usable = usable || s->source != VolumeState::Nothing;
                if (s->phase == VolumeState::Scanning && s->source == VolumeState::Nothing) {
                    scanning = true;
                    notice = u"Indexing %1… %2. Results may be incomplete."_s.arg(driveName(toQString(s->root)), plural(s->entries, "item", "items"));
                } else if (s->fastStatus.err == qtx::Err::ElevationDeclined && notice.isEmpty()) {
                    notice = u"Permission wasn't given, so only folders you can open will be indexed."_s;
                }
            }
            if (const QStringList missing = unindexedDrives(); !missing.isEmpty() && !scanning) {
                offerIndex = true;
                QStringList names;
                for (const QString &root : missing)
                    names.append(driveName(root));
                notice = usable ? u"Not in the index yet: %1"_s.arg(names.join(u", "_s)) : u"Everywhere needs an index of your drives."_s;
            }
        }
        if (!query_.isEmpty()) {
            const int shown = int(finder_->hits().size());
            if (finder_->isRunning()) {
                if (!slow_.isActive())
                    left = u"Searching… %1 found"_s.arg(formatCount(finder_->total()));
            } else if (finder_->total()) {
                left = u"%1 in %2 ms"_s.arg(plural(finder_->total(), "result", "results"),
                                            finder_->ms() < 0.05 ? u"under 0.1"_s : finder_->ms() < 10 ? QLocale().toString(finder_->ms(), 'f', 1) : formatCount(quint64(finder_->ms() + 0.5)));
                if (quint64(shown) < finder_->total())
                    left += u", the first %1 are shown"_s.arg(formatCount(quint64(shown)));
            } else if (!scanning && usable) {
                message = u"Nothing named \"%1\" in %2."_s.arg(query_, everywhere_ ? u"the index"_s : fileNameOf(scopeFolder()));
            }
            if (list_->count())
                right = u"Enter open   Ctrl+Enter show in folder"_s;
        }
    }
    message_->setText(message);
    notice_->setText(notice);
    left_->setText(left);
    right_->setText(right);
    indexButton_->setVisible(offerIndex);
    place();
    panel_->update();
}

// ---- running a row ----

void Overlay::run(int index, Qt::KeyboardModifiers modifiers)
{
    const Row row = list_->rows().value(index);
    if (row.kind == Row::Heading)
        return;
    if (row.kind == Row::Recent)
        return field_->setText(row.target);
    if (mode_ == Mode::Search)
        rememberSearch();
    close();
    if (row.kind == Row::Command) {
        window_.commands().run(row.target);
    } else if (modifiers & Qt::ControlModifier && mode_ == Mode::Search) {
        window_.setMapShown(false);
        window_.reveal(row.target);
    } else if (row.kind == Row::Folder) {
        modifiers & Qt::ControlModifier ? window_.openInNewTab(row.target) : window_.openPath(row.target);
    } else {
        window_.openFile(row.target);
    }
}

void Overlay::rememberSearch()
{
    QStringList &list = window_.context().settings.searches;
    list.removeAll(query_);
    list.prepend(query_);
    list.resize(qMin(list.size(), qsizetype(kRecentSearches)));
}

void Overlay::rememberFolder(const QString &path)
{
    QStringList &list = window_.context().settings.recent;
    list.removeAll(path);
    list.prepend(path);
    list.resize(qMin(list.size(), qsizetype(kRecentFolders)));
}

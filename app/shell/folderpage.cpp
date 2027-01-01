#include "shell/folderpage.h"

#include "view/format.h"

#include <QApplication>
#include <QLabel>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSet>
#include <QStackedLayout>
#include <QVBoxLayout>

using namespace Qt::StringLiterals;

namespace {
constexpr int kRevealMs = 5000; // afterwards a change is no longer the answer to the request
constexpr int kFewNames = 1000;
}

FolderPage::FolderPage(AppContext &ctx, const qtx::ViewSpec &spec, std::shared_ptr<const FileHooks> hooks, QWidget *parent)
    : QWidget(parent), ctx_(ctx), controller_(new TabController(ctx, spec, this)), view_(new FileView(this)), state_(new StatePanel(this)),
      strip_(new QLabel(this)), stack_(new QStackedLayout)
{
    auto *column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    const auto restyle = [this] {
        strip_->setFont(Theme::instance().font(TextStyle::Body));
        strip_->setFixedHeight(Theme::instance().rowHeight(28));
    };
    restyle();
    connect(&Theme::instance(), &Theme::changed, this, restyle);
    strip_->setContentsMargins(12, 0, 12, 0);
    strip_->setAutoFillBackground(true);
    strip_->hide();
    column->addWidget(strip_);
    column->addLayout(stack_, 1);
    stack_->addWidget(view_);
    stack_->addWidget(state_);
    view_->setHooks(std::move(hooks));
    setFocusProxy(view_);

    connect(controller_, &TabController::started, this, [this] {
        // What is shown still belongs to the old place.
        const int current = view_->current();
        if (view_->snapshot().view && !showsState())
            controller_->rememberPlace(current >= 0 && view_->isSelected(current) ? view_->nameAt(current) : QString(), view_->verticalScrollBar()->value());
        endReveal();
        openClock_.start();
        opening_ = true;
        complete_ = false;
        Q_EMIT titleChanged();
    });
    connect(controller_, &TabController::published, this, &FolderPage::publish);
    connect(controller_, &TabController::failed, this, &FolderPage::fail);
    connect(controller_, &TabController::finished, this, [this](const qtx::Status &status) {
        complete_ = true;
        lastMatch_ = matching_;
        if (revealed_ && !matching_)
            reveal_.clear(); // what is not here now was not meant to stay
        strip_->setVisible(!status);
        if (!status) {
            QPalette p = strip_->palette();
            p.setColor(QPalette::Window, tok(Tok::WarnBg));
            p.setColor(QPalette::WindowText, tok(Tok::Warn));
            strip_->setPalette(p);
            strip_->setText(u"Some items couldn't be read."_s);
        }
        updateState();
        if (opening_ && (showsState() || !view_->isVisible())) {
            opening_ = false;
            if (isVisible())
                Q_EMIT opened(double(openClock_.nsecsElapsed()) / 1e6);
        } else if (opening_) {
            view_->viewport()->update();
        }
    });
    connect(view_, &FileView::folderPainted, this, [this] {
        if (opening_ && complete_) {
            opening_ = false;
            Q_EMIT opened(double(openClock_.nsecsElapsed()) / 1e6);
        }
    });
    connect(view_, &FileView::selectionChanged, this, [this] {
        if (revealed_ && !selecting_)
            endReveal(); // the user has chosen something else
    });
    connect(state_, &StatePanel::contextMenuRequested, this, &FolderPage::backgroundMenuRequested);
}

void FolderPage::resizeEvent(QResizeEvent *) { strip_->raise(); }
bool FolderPage::showsState() const { return stack_->currentWidget() == state_; }
QWidget *FolderPage::focusTarget() const { return showsState() ? static_cast<QWidget *>(state_) : view_; }

void FolderPage::showWidget(QWidget *w)
{
    if (stack_->currentWidget() == w)
        return;
    const bool focused = stack_->currentWidget()->isAncestorOf(QApplication::focusWidget()) || stack_->currentWidget()->hasFocus();
    w->show(); // a hidden widget cannot take the focus
    stack_->setCurrentWidget(w);
    setFocusProxy(w);
    if (focused)
        w->setFocus(Qt::OtherFocusReason);
}

QString FolderPage::title() const
{
    return fileNameOf(path());
}

void FolderPage::activate()
{
    if (isPending())
        controller_->navigate(std::exchange(later_, QString()));
}

void FolderPage::setMeasuring(bool on) { view_->setMeasuring(on); }

void FolderPage::publish(const FolderSnapshot &snapshot, bool newFolder, const TabController::Place &place)
{
    {
        const QScopedValueRollback guard(selecting_, true);
        view_->showFolder(snapshot, newFolder);
    }
    if (newFolder) {
        complete_ = false;
        strip_->hide();
        if (!place.current.isEmpty()) {
            if (const int index = view_->indexOfName(place.current); index >= 0)
                view_->setCurrent(index);
            else
                reveal(place.current, false); // it is in a part that is not read yet
        } else if (view_->count() > 0) {
            view_->setCurrent(0, Qt::ControlModifier); // current, not selected
        }
        if (place.scroll > 0)
            view_->verticalScrollBar()->setValue(place.scroll);
    }
    tryReveal();
    updateState();
    Q_EMIT shown();
}

void FolderPage::updateState()
{
    const FolderSnapshot &s = view_->snapshot();
    if (!s.view)
        return; // a failure set the message already
    const auto setSpec = [this](auto change) {
        qtx::ViewSpec spec = controller_->spec();
        change(spec);
        controller_->setSpec(spec);
    };
    if (!s.view->rows.empty() || !s.view->listing->complete) {
        showWidget(view_);
        return;
    }
    StatePanel::Content content;
    if (s.view->listing->entries.empty()) {
        content = {u"This folder is empty"_s, u"Drop files here or press Ctrl+Shift+N to make a folder."_s, {}};
        if (!view_->acceptDrops()) // file operations are not there, so do not promise them
            content.body.clear();
    } else if (!s.view->spec.filter.empty()) {
        content = {u"Nothing here matches \"%1\""_s.arg(toQString(s.view->spec.filter)), {},
                   {{u"Clear filter"_s, [this] { Q_EMIT filterCleared(); }}}};
    } else {
        content = {u"Only hidden items here"_s, {}, {{u"Show hidden items"_s, [setSpec] { setSpec([](qtx::ViewSpec &spec) { spec.showHidden = true; }); }}}};
    }
    if (!showsState() || state_->content().title != content.title || state_->content().body != content.body)
        state_->setContent(content);
    showWidget(state_);
}

void FolderPage::fail(const QString &path, const qtx::Status &status)
{
    opening_ = false;
    view_->clear();
    strip_->hide();
    StatePanel::Content content{states::titleFor(path, status), states::bodyFor(status), {}};
    const StatePanel::Action back{u"Go back"_s, [this] { controller_->back(); }}, again{u"Try again"_s, [this] { controller_->refresh(); }};
    switch (status.err) {
    case qtx::Err::AccessDenied:
        if (controller_->canGoBack())
            content.actions.append(back);
        content.actions.append(again);
        break;
    case qtx::Err::NotFound:
        if (controller_->canGoUp())
            content.actions = {{u"Go to nearest folder"_s, [this] { controller_->goToNearest(); }}};
        break;
    case qtx::Err::Offline:
        content.actions.append(again);
        if (controller_->canGoBack())
            content.actions.append(back);
        break;
    default: content.actions.append(again);
    }
    state_->setContent(content);
    showWidget(state_);
    Q_EMIT shown();
}

void FolderPage::reveal(const QString &name, bool rename)
{
    reveal(QStringList(name));
    if (!reveal_.isEmpty())
        revealRename_ = rename;
    else if (rename)
        view_->beginRename(view_->current());
}

void FolderPage::reveal(const QStringList &names)
{
    reveal_ = names;
    revealRename_ = revealed_ = lastMatch_ = false;
    revealClock_.start();
    tryReveal();
}

namespace {

IndexRanges rowsOf(const QStringList &names, const qtx::DirView &view)
{
    QSet<std::string_view> wanted;
    std::vector<std::string> bytes;
    wanted.reserve(names.size());
    bytes.reserve(size_t(names.size()));
    for (const QString &name : names)
        wanted.insert(bytes.emplace_back(toNative(name)));
    IndexRanges found;
    for (int i = 0; i < int(view.rows.size()); ++i) {
        if (wanted.contains(view.listing->name(view.rows[size_t(i)])))
            found.add(i, i + 1);
    }
    return found;
}

} // namespace

void FolderPage::tryReveal()
{
    if (reveal_.isEmpty())
        return;
    if (revealClock_.elapsed() > kRevealMs)
        return endReveal();
    matchToken_.renew();
    matching_ = false;
    const int first = view_->indexOfName(reveal_.first());
    if (first < 0)
        return;
    {
        const QScopedValueRollback guard(selecting_, true);
        view_->setCurrent(first);
    }
    revealed_ = true;
    if (reveal_.size() == 1) {
        reveal_.clear();
        if (std::exchange(revealRename_, false))
            view_->beginRename(first);
        return;
    }
    const auto view = view_->snapshot().view;
    if (reveal_.size() <= kFewNames)
        return select(rowsOf(reveal_, *view), first);
    matching_ = true;
    auto &jobs = ctx_.jobs();
    jobs.run(qtx::Lane::Cpu, matchToken_.renew(), [this, names = reveal_, view, first, &jobs](const qtx::CancelToken &token) {
        jobs.post(token, [this, view, first, found = rowsOf(names, *view)] {
            matching_ = false; // another view has begun anew already
            select(found, first);
            if (lastMatch_)
                reveal_.clear();
        });
    });
}

void FolderPage::select(IndexRanges found, int first)
{
    const QScopedValueRollback guard(selecting_, true);
    const bool all = found.count() == int(reveal_.size());
    view_->setSelection(std::move(found), first);
    if (all) // otherwise the folder is still being read; see finished
        reveal_.clear();
}

void FolderPage::endReveal()
{
    matchToken_.renew();
    matching_ = false;
    reveal_.clear();
}

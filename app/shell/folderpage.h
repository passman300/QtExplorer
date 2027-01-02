#pragma once

#include "shell/scoped.h"
#include "shell/statepanel.h"
#include "shell/tabcontroller.h"
#include "view/fileview.h"

#include <QWidget>

class QLabel;
class QStackedLayout;

// The content of one tab: its controller, and either the files or a message about them.
class FolderPage : public QWidget {
    Q_OBJECT
public:
    FolderPage(AppContext &, const qtx::ViewSpec &, std::shared_ptr<const FileHooks>, QWidget *parent = nullptr);

    TabController &controller() { return *controller_; }
    FileView &view() { return *view_; }
    bool showsState() const;
    const StatePanel &state() const { return *state_; }
    QWidget *focusTarget() const;
    QString path() const { return isPending() ? later_ : controller_->path(); }
    QString title() const;

    void openLater(const QString &path) { later_ = path; } // on the first activate()
    void activate();
    bool isPending() const { return !later_.isEmpty(); }
    // Selects the item when it appears, now or after a change that is being read.
    void reveal(const QString &name, bool rename);
    void reveal(const QStringList &names); // all of them, the first is current
    void setMeasuring(bool);

Q_SIGNALS:
    void titleChanged();
    void shown();                       // other rows or another message
    void opened(double paintedMs);      // from the request until the whole folder was painted
    void backgroundMenuRequested(QPoint global);
    void filterCleared();

protected:
    void resizeEvent(QResizeEvent *) override;

private:
    void publish(const FolderSnapshot &, bool newFolder, const TabController::Place &);
    void fail(const QString &path, const qtx::Status &);
    void updateState();
    void tryReveal();
    void endReveal();
    void select(IndexRanges found, int first);
    void showWidget(QWidget *); // takes the focus along

    AppContext &ctx_;
    TabController *controller_;
    FileView *view_;
    StatePanel *state_;
    QLabel *strip_;
    QStackedLayout *stack_;
    QString later_;
    QStringList reveal_; // what is still to be selected, the current one first
    ScopedToken matchToken_; // looks for many names away from the UI thread
    bool matching_ = false, lastMatch_ = false; // nothing more will appear after the last
    bool revealRename_ = false, revealed_ = false, selecting_ = false;
    QElapsedTimer openClock_, revealClock_;
    bool opening_ = false, complete_ = false;
};

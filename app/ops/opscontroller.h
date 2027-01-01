#pragma once

#include "ops/clipboard.h"
#include "ops/fileops.h"

#include <QObject>
#include <QSet>
#include <QStringList>

#include <functional>
#include <memory>

class JobRow;
class ProgressStrip;
class QMimeData;
class QWidget;

// Everything the user can do to files: clipboard, drag and drop, questions, progress,
// messages, undo. UI thread only; nothing in here touches the disk, FileOps does.
class OpsController : public QObject {
    Q_OBJECT
public:
    explicit OpsController(QWidget *window);
    ~OpsController() override;

    void copy(const QStringList &paths);
    void cut(const QStringList &paths);
    bool canPaste() const { return canPaste_; } // only tells that there are files
    void paste(const QString &destDir);
    void drop(const QMimeData *, Qt::DropAction, const QString &destDir);
    QMimeData *mimeFor(const QStringList &paths) const; // for a drag; the caller owns it
    bool isCut(const QString &path) const { return cut_.contains(path); }

    void recycle(const QStringList &);
    void deleteForever(const QStringList &); // asks first
    void newFolder(const QString &dir);
    void rename(const QString &path, const QString &newName);
    static QString nameError(const QString &name); // empty = allowed

    bool canUndo() const;
    bool canRedo() const;
    void undo();
    void redo();
    bool busy() const { return running_ > 0; }
    // See FileOps::shutdown(). For good: nothing can be started afterwards.
    bool shutdown() { return ops_->shutdown(std::chrono::seconds(2)); }

    QWidget *progressStrip(); // hidden while idle

Q_SIGNALS:
    // Just before files are moved, renamed or deleted, so that others can let go of them.
    // Empty for undo and redo, which do not say what they will touch.
    void aboutToChange(const QStringList &paths);
    // `folders` are those of the paths. `newNames` are in the folder of the first new one,
    // which leads them.
    void finished(QStringList createdOrChangedPaths, QString firstNewPath, QStringList folders, QStringList newNames);
    void message(QString text, bool undoable);
    void stateChanged(); // canPaste, isCut, canUndo, canRedo, busy
    void renameFailed(QString path, QString reason);

private:
    struct Job;
    void put(const QStringList &paths, bool cut);
    template <typename T>
    void prepare(qsizetype items, std::function<T()> work, std::function<void(T &)> then);
    void transfer(qtx::OpKind, clipboard::Files, const QString &destDir, bool fromClipboard);
    void startPaths(qtx::OpKind, const QStringList &);
    void clipboardChanged();
    void forgetOwn();
    void clearCut(const Job &);
    void check(const std::shared_ptr<Job> &, qtx::OpRequest); // the same request as in the job
    void start(const std::shared_ptr<Job> &);
    void done(const std::shared_ptr<Job> &, qtx::OpResult);
    struct Summary;
    static Summary summarise(const qtx::OpResult &, bool undoing); // any thread
    void report(const std::shared_ptr<Job> &, qtx::OpResult &, const Summary &);
    void history(bool redo);
    void askPermanent(const std::vector<std::string> &paths, bool noBin);
    void fail(const std::shared_ptr<Job> &, const qtx::OpResult &);
    void startRename(const QString &path, const QString &newName);
    void end(const std::shared_ptr<Job> &);
    void *ownerHandle() const;

    QWidget *window_;
    ProgressStrip *strip_;
    QSet<QString> cut_;
    clipboard::Files own_; // what this window put on the clipboard, while it is there
    clipboard::Bulk bulk_; // and a share in what the clipboard has of it
    bool pending_ = false; // own_ is still being prepared for the clipboard
    bool putting_ = false;
    QByteArray lastMark_; // of what put() last handed over
    bool canPaste_ = false;
    quint64 clipboardTurn_ = 0; // counts its changes
    int running_ = 0;
    std::unique_ptr<qtx::FileOps> ops_;
};

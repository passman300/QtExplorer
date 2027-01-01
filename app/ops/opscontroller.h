#pragma once

#include "ops/fileops.h"

#include <QObject>
#include <QSet>
#include <QStringList>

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
    bool canPaste() const;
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

    QWidget *progressStrip(); // hidden while idle

Q_SIGNALS:
    // Just before files are moved, renamed or deleted, so that others can let go of them.
    // Empty for undo and redo, which do not say what they will touch.
    void aboutToChange(const QStringList &paths);
    void finished(QStringList createdOrChangedPaths, QString firstNewPath);
    void message(QString text, bool undoable);
    void stateChanged(); // canPaste, isCut, canUndo, canRedo, busy
    void renameFailed(QString path, QString reason);

private:
    struct Job;
    void put(const QStringList &paths, bool cut);
    void transfer(qtx::OpKind, const QStringList &sources, const QString &destDir, bool fromClipboard);
    void check(const std::shared_ptr<Job> &);
    void start(const std::shared_ptr<Job> &);
    void done(const std::shared_ptr<Job> &, qtx::OpResult);
    void history(bool redo);
    void askPermanent(const std::vector<std::string> &paths, bool noBin);
    void fail(const std::shared_ptr<Job> &, const qtx::OpResult &);
    void startRename(const QString &path, const QString &newName);
    void end(const std::shared_ptr<Job> &);
    void *ownerHandle() const;

    QWidget *window_;
    ProgressStrip *strip_;
    QSet<QString> cut_;
    bool putting_ = false;
    int running_ = 0;
    std::unique_ptr<qtx::FileOps> ops_;
};

#pragma once

#include "shell/appcontext.h"
#include "shell/scoped.h"

#include <QPointer>
#include <QWidget>

class FlatButton;
class QLabel;
class QLineEdit;

// The path as buttons, or as text while it is edited.
class AddressBar : public QWidget {
    Q_OBJECT
public:
    AddressBar(AppContext &, QWidget *parent = nullptr);
    void setPath(const QString &);
    QString path() const { return path_; }
    void edit(); // shows and selects the whole path
    bool isEditing() const;
    QLineEdit *field() const { return field_; }
    QStringList suggestions() const;
    QString error() const;
    QSize sizeHint() const override;

    // Quotes, %VARS%, ~ and forward slashes; relative to `base`. No system calls.
    static QString expand(QString text, const QString &base);

Q_SIGNALS:
    void folderRequested(const QString &path);
    void folderInTabRequested(const QString &path);
    void fileRequested(const QString &path);
    void editingFinished(bool hadFocus);

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    bool eventFilter(QObject *, QEvent *) override;

private:
    class Suggestions;
    void rebuild();
    void place();
    void stopEditing();
    void submit();
    void suggest(const QString &typed);
    void complete(const QString &path);
    void showError(const QString &);
    void showSubfolders(const QString &path, QWidget *below);
    void showHiddenCrumbs();

    struct Crumb {
        QString path;
        FlatButton *name, *chevron;
    };
    AppContext &ctx_;
    QString path_;
    QVector<Crumb> crumbs_;
    qsizetype firstShown_ = 0;
    FlatButton *more_;
    QLineEdit *field_;
    QPointer<Suggestions> list_;
    QPointer<QLabel> error_;
    ScopedToken suggestToken_, submitToken_, menuToken_;
};

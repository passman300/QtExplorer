#pragma once

#include "shell/scoped.h"

#include <QPointer>
#include <QTimer>
#include <QWidget>

class Finder;
class FlatButton;
class MainWindow;
class OverlayList;
class QLabel;
class QLineEdit;
class QPushButton;

// The search box (Ctrl+F) and the command palette (Ctrl+K): a field with a list below it,
// over the window. Adds both commands to the window.
class Overlay : public QWidget {
    Q_OBJECT
public:
    enum class Mode : uint8_t { Search, Palette };
    struct Row {
        enum Kind : uint8_t { Heading, File, Folder, Command, Recent } kind;
        QString text, detail; // detail: the folder, or a command's key
        QString target;       // path, command id or search text
        quint16 attrs = 0;
        bool operator==(const Row &) const = default;
    };

    explicit Overlay(MainWindow &);

    void open(Mode);
    void close(); // the focus goes back to where it was
    bool isOpen() const { return !isHidden(); }
    Mode mode() const { return mode_; }
    bool isEverywhere() const { return everywhere_; }
    void setEverywhere(bool);

    QLineEdit &field() const { return *field_; }
    OverlayList &list() const { return *list_; }
    Finder &finder() const { return *finder_; }
    QString message() const; // what is said instead of rows
    QString notice() const;  // about the index
    QString footer() const;

protected:
    bool eventFilter(QObject *, QEvent *) override;
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;

private:
    class Panel;
    void restyle();
    void place();
    bool keyPressed(class QKeyEvent *);
    void textChanged();
    void showRecent();
    void showHits(bool restarted);
    void showPalette();
    void setRows(QVector<Row>, bool keepCurrent = false);
    void sync(); // message, notice and footer
    void run(int row, Qt::KeyboardModifiers);
    void rememberSearch();
    void rememberFolder(const QString &path);
    QStringList unindexedDrives() const;
    QString scopeFolder() const;

    MainWindow &window_;
    Panel *panel_;
    QLineEdit *field_;
    FlatButton *here_, *all_;
    OverlayList *list_;
    QLabel *message_, *notice_, *left_, *right_;
    QPushButton *indexButton_;
    Finder *finder_;
    Mode mode_ = Mode::Search;
    bool everywhere_ = false;
    QString query_;              // what finder_ works on; empty = nothing
    QPointer<QWidget> focusBefore_;
    ScopedToken folders_;        // the palette's question to the index
    QString foldersFor_;
    QVector<Row> indexFolders_;  // its answer, for foldersFor_
    QTimer slow_;                // after this, a running search is worth mentioning
};

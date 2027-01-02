#pragma once

#include "core/types.h"

#include <QVector>
#include <QWidget>

#include <functional>

// What a folder shows instead of files: a title, a line of text and up to two buttons.
class StatePanel : public QWidget {
    Q_OBJECT
public:
    struct Action {
        QString text;
        std::function<void()> run;
    };
    struct Content {
        QString title, body;
        QVector<Action> actions;
    };
    explicit StatePanel(QWidget *parent = nullptr);
    void setContent(const Content &);
    const Content &content() const { return content_; }

Q_SIGNALS:
    void contextMenuRequested(QPoint global);

protected:
    void paintEvent(QPaintEvent *) override;
    void contextMenuEvent(QContextMenuEvent *) override;

private:
    void rebuild();

    Content content_;
    QWidget *box_ = nullptr;
};

namespace states {
QString titleFor(const QString &path, const qtx::Status &);
QString bodyFor(const qtx::Status &); // may be empty
}

#include "shell/commands.h"
#include "shell/mainwindow.h"
#include "view/format.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QLabel>
#include <QScrollArea>

using namespace Qt::StringLiterals;

void MainWindow::showShortcuts()
{
    auto *dialog = new QDialog(this);
    dialog->setObjectName(u"shortcutList"_s);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(u"Keyboard shortcuts"_s);
    dialog->resize(520, 560);

    auto *list = new QWidget;
    auto *grid = new QGridLayout(list);
    grid->setContentsMargins(16, 12, 16, 12);
    grid->setHorizontalSpacing(24);
    grid->setVerticalSpacing(8);
    const auto row = [&](const QString &what, const QString &keys) {
        const int at = grid->rowCount();
        auto *text = new QLabel(what), *key = new QLabel(keys);
        for (QLabel *l : {text, key}) {
            l->setTextFormat(Qt::PlainText);
            l->setFont(Theme::instance().font(TextStyle::Body));
        }
        QPalette p = key->palette();
        p.setColor(QPalette::WindowText, tok(Tok::Text2));
        key->setPalette(p);
        grid->addWidget(text, at, 0);
        grid->addWidget(key, at, 1);
    };
    for (const Command &c : commands_->all()) {
        QStringList keys;
        if (!c.key.isEmpty())
            keys.append(c.key.toString(QKeySequence::NativeText));
        for (const QKeySequence &k : c.more)
            keys.append(k.toString(QKeySequence::NativeText));
        if (!keys.isEmpty())
            row(c.text, keys.join(u", "_s));
    }
    // Keys that the lists handle themselves.
    row(u"Extend the selection"_s, u"Shift+arrows"_s);
    row(u"Move without selecting"_s, u"Ctrl+arrows"_s);
    row(u"Add or remove the current item"_s, u"Ctrl+Space"_s);
    row(u"Jump to a name"_s, u"Type its first letters"_s);
    row(u"Larger or smaller items"_s, u"Ctrl+wheel"_s);
    row(u"Context menu"_s, u"Shift+F10, Menu"_s);
    grid->setColumnStretch(0, 1);

    auto *area = new QScrollArea(dialog);
    area->setFrameShape(QFrame::NoFrame);
    area->setWidgetResizable(true);
    area->setWidget(list);
    area->setBackgroundRole(QPalette::Base);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    auto *column = new QVBoxLayout(dialog);
    column->setContentsMargins(0, 0, 0, 0);
    column->addWidget(area, 1);
    auto *bottom = new QVBoxLayout;
    bottom->setContentsMargins(16, 8, 16, 12);
    bottom->addWidget(buttons);
    column->addLayout(bottom);
    dialog->open();
}

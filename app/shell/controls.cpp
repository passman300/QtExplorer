#include "shell/controls.h"

#include "shell/commands.h"

using namespace Qt::StringLiterals;

QString tipFor(const QString &text, const QKeySequence &key)
{
    return key.isEmpty() ? text : u"%1 (%2)"_s.arg(text, keyText(key));
}

FlatButton *commandButton(const CommandRegistry &commands, const QString &id, QWidget *parent)
{
    const Command *command = commands.find(id);
    if (!command)
        return nullptr;
    auto *button = new FlatButton(command->glyph, command->text, parent);
    button->setToolTip(tipFor(command->text, command->key));
    button->setObjectName(id);
    const auto sync = [button, id, &commands] {
        const Command *now = commands.find(id);
        button->setEnabled(CommandRegistry::isEnabled(*now));
        if (now->checked) {
            button->setCheckable(true);
            button->setChecked(now->checked());
        }
    };
    sync();
    QObject::connect(&commands, &CommandRegistry::stateChanged, button, sync);
    QObject::connect(button, &QAbstractButton::clicked, button, [id, &commands, sync] {
        commands.run(id);
        sync(); // a click toggles a checkable button even if the command did not
    });
    return button;
}

#include "shell/commands.h"

#include <QMetaObject>

QString keyText(const QKeySequence &key)
{
    return key.toString(QKeySequence::NativeText).replace(QLatin1StringView("Return"), QLatin1StringView("Enter"));
}

void CommandRegistry::add(Command command)
{
    const auto it = byId_.constFind(command.id);
    if (it != byId_.constEnd()) {
        commands_[*it] = std::move(command);
    } else {
        byId_.insert(command.id, commands_.size());
        commands_.append(std::move(command));
    }
    announce(true);
}

const Command *CommandRegistry::find(QAnyStringView id) const
{
    const auto it = byId_.constFind(id.toString());
    return it == byId_.constEnd() ? nullptr : &commands_[*it];
}

bool CommandRegistry::run(QAnyStringView id) const
{
    const Command *command = find(id);
    if (!command || !isEnabled(*command))
        return false;
    const auto action = command->run; // it may register commands itself
    action();
    return true;
}

void CommandRegistry::refresh() { announce(false); }

void CommandRegistry::announce(bool added)
{
    added_ = added_ || added;
    if (std::exchange(pending_, true))
        return;
    QMetaObject::invokeMethod(this, [this] {
        pending_ = false;
        if (std::exchange(added_, false))
            Q_EMIT changed();
        Q_EMIT stateChanged();
    }, Qt::QueuedConnection);
}

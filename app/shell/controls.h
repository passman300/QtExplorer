#pragma once

#include "theme/controls.h"

class CommandRegistry;

// A FlatButton for a command: runs it, and follows its text, key and state.
FlatButton *commandButton(const CommandRegistry &, const QString &id, QWidget *parent);
QString tipFor(const QString &text, const QKeySequence &key);

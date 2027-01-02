#pragma once

class QStyle;

// Fusion with flat menus, fields, buttons, scroll bars and tool tips drawn from the tokens,
// so that dialogs and menus made from stock widgets match the custom-painted ones.
// Mark a QPushButton with setProperty("kind", "primary" or "danger") for the filled variants.
QStyle *createLedgerStyle();

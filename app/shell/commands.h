#pragma once

#include "theme/icons.h"

#include <QAnyStringView>
#include <QHash>
#include <QKeySequence>
#include <QObject>
#include <QString>
#include <QVector>

#include <functional>

// One thing the user can do. Menus, buttons, shortcuts, the palette and the F1 list all read
// it from the registry. Register a command only when it works.
struct Command {
    QString id, text;                 // text in the imperative, as in a menu
    QKeySequence key;                 // shown beside the text
    QVector<QKeySequence> more = {};  // alternatives
    std::function<void()> run;
    std::function<bool()> enabled = {}; // empty = always
    std::function<bool()> visible = {}; // in menus; empty = always
    std::function<bool()> checked = {}; // set for toggles and choices
    Glyph glyph = Glyph::None;          // for buttons
    bool keyIsLocal = false;            // the file list handles the key itself: show it, do not bind it
};

// Ids that the menus and the command row have places for, whoever registers them.
// The shell registers those marked with *.
namespace cmd {
inline constexpr QLatin1StringView
    Open{"open"} /* * */, OpenTab{"openTab"} /* * */, OpenWith{"openWith"} /* * Windows */,
    Cut{"cut"}, Copy{"copy"}, Paste{"paste"}, PasteInto{"pasteInto"}, CopyPath{"copyPath"} /* * */,
    Rename{"rename"}, Delete{"delete"}, DeleteForever{"deleteForever"}, NewFolder{"newFolder"},
    Undo{"undo"}, Redo{"redo"},
    Pin{"pin"} /* * */, Unpin{"unpin"} /* * */, ShowInMap{"showInMap"},
    Terminal{"terminal"} /* * */, Properties{"properties"} /* * Windows */,
    Map{"map"} /* * by setMapWidget */, Preview{"preview"} /* * by setPreviewWidget */,
    EnlargePreview{"enlargePreview"}, Search{"search"}, Palette{"palette"};
}

QString keyText(const QKeySequence &); // as shown to the user; empty for no key

class CommandRegistry : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;

    void add(Command); // replaces a command with the same id
    const QVector<Command> &all() const { return commands_; } // in registration order
    const Command *find(QAnyStringView id) const; // null = not there; do not keep the pointer

    static bool isEnabled(const Command &c) { return !c.enabled || c.enabled(); }
    static bool isVisible(const Command &c) { return !c.visible || c.visible(); }
    bool run(QAnyStringView id) const; // false if it is missing or disabled

    // Call when something changed that `enabled` or `checked` looks at. Cheap, coalesced.
    void refresh();

Q_SIGNALS:
    void changed();        // commands were added
    void stateChanged();   // enabled, visible or checked may differ

private:
    void announce(bool added);

    QVector<Command> commands_;
    QHash<QString, qsizetype> byId_;
    bool pending_ = false, added_ = false;
};

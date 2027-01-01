#include "ops/optext.h"

#include "view/format.h"


using namespace Qt::StringLiterals;
using qtx::OpKind;
using qtx::Why;

namespace optext {

QString items(quint64 n) { return plural(n, "item", "items"); }

QString reason(const qtx::OpItem &item)
{
    switch (item.why) {
    case Why::None:
    case Why::Skipped: return u"Skipped"_s;
    case Why::Cancelled: return u"Cancelled"_s;
    case Why::NotFound: return u"No longer there"_s;
    case Why::AccessDenied: return u"Access denied"_s;
    case Why::InUse: return u"In use by another program"_s;
    case Why::NoSpace: return u"Not enough space"_s;
    case Why::TooLarge: return u"Too large for the destination drive"_s;
    case Why::NameTooLong: return u"Name too long"_s;
    case Why::InvalidName: return u"Name not allowed here"_s;
    case Why::ReadOnly: return u"The drive is read-only"_s;
    case Why::Exists: return u"An item with this name already exists"_s;
    case Why::TypeMismatch: return u"A file and a folder can't replace each other"_s;
    case Why::SameFile: return u"Source and destination are the same"_s;
    case Why::IntoItself: return u"A folder can't go into itself"_s;
    case Why::IsRoot: return u"This is a whole drive"_s;
    case Why::NoTrash: return u"This location has no Recycle Bin"_s;
    case Why::Changed: return u"Changed in the meantime"_s;
    case Why::Offline: return u"Can't reach the drive"_s;
    case Why::Unsupported: return u"Not supported by this drive"_s;
    case Why::Io: break;
    }
    return item.status.os ? qt_error_string(int(item.status.os)) : u"The drive reported an error"_s;
}

namespace {

struct Words {
    QString doing, did, participle, noun;
};

Words words(OpKind kind)
{
    switch (kind) {
    case OpKind::Copy: return {u"Copying"_s, u"Copied"_s, u"copied"_s, u"Copy"_s};
    case OpKind::Move: return {u"Moving"_s, u"Moved"_s, u"moved"_s, u"Move"_s};
    case OpKind::Recycle:
    case OpKind::DeleteForever: return {u"Deleting"_s, u"Deleted"_s, u"deleted"_s, u"Delete"_s};
    case OpKind::Rename: return {u"Renaming"_s, u"Renamed"_s, u"renamed"_s, u"Rename"_s};
    case OpKind::NewFolder: return {u"Creating"_s, u"Created"_s, u"created"_s, u"New folder"_s};
    }
    return {};
}

} // namespace

QString running(OpKind kind, const qtx::OpProgress &p, const QString &dest, bool undoing)
{
    const Words w = words(kind);
    const QString count = p.total ? formatCount(p.done) + u" of "_s + items(p.total) : u"items"_s;
    if (undoing)
        return w.noun + u": undoing "_s + count;
    return w.doing + u' ' + count + (dest.isEmpty() ? QString() : u" to "_s + dest);
}

QString finished(const qtx::OpResult &r)
{
    const Words w = words(r.kind);
    if (r.aborted) {
        const QString text = w.noun + u" cancelled."_s;
        if (!r.done)
            return text;
        const QString were = r.done == 1 ? u" was already "_s : u" were already "_s;
        if (r.originalsKept)
            return text + u' ' + items(r.done) + were + u"copied. The originals are still in place."_s;
        return text + u' ' + items(r.done) + were + w.participle + u'.';
    }
    quint64 skipped = 0;
    for (const qtx::OpItem &i : r.items)
        skipped += i.why == Why::Skipped;
    if (!r.done)
        return skipped ? u"Skipped "_s + items(skipped) : u"Nothing to do"_s;
    return w.did + u' ' + items(r.done) + (skipped ? u", skipped "_s + formatCount(skipped) : QString());
}

QString failed(const qtx::OpResult &r)
{
    const QString who = r.problemCount == 1 && !r.problems.empty()
        ? fileNameOf(toQString(r.problems.front().from.empty() ? r.problems.front().to : r.problems.front().from))
        : items(r.problemCount);
    return who + u" couldn't be "_s + words(r.kind).participle;
}

QString undone(const qtx::OpResult &r, bool redo)
{
    const QString text = words(r.kind).noun + (redo ? u" redone"_s : u" undone"_s);
    if (redo || !r.replaced)
        return text;
    return text + u", but "_s + formatCount(r.replaced)
        + (r.replaced == 1 ? u" replaced file"_s : u" replaced files"_s) + u" can't be restored"_s;
}

} // namespace optext

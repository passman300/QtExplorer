#include "ops/optext.h"

#include "core/utf.h"

#include <QDateTime>
#include <QLocale>

using namespace Qt::StringLiterals;
using qtx::OpKind;
using qtx::Why;

namespace optext {

QString fromEngine(std::string_view path)
{
    const std::u16string text = qtx::toUtf16(path);
    return QString::fromUtf16(text.data(), qsizetype(text.size()));
}

std::string toEngine(const QString &path)
{
    const std::u16string text = path.toStdU16String();
#ifdef Q_OS_WIN
    return qtx::toWtf8(text);
#else
    std::string out; // decodeWtf8() turned each odd byte into 0xDC00 + byte
    size_t from = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] >= 0xDC80 && text[i] <= 0xDCFF && (i == 0 || (text[i - 1] & 0xFC00) != 0xD800)) {
            out += qtx::toWtf8(std::u16string_view(text).substr(from, i - from));
            out.push_back(char(text[i] & 0xFF));
            from = i + 1;
        }
    }
    return out += qtx::toWtf8(std::u16string_view(text).substr(from));
#endif
}

QString fileName(const QString &path)
{
#ifdef Q_OS_WIN
    const qsizetype slash = qMax(path.lastIndexOf(u'/'), path.lastIndexOf(u'\\'));
#else
    const qsizetype slash = path.lastIndexOf(u'/');
#endif
    return slash + 1 < path.size() ? path.mid(slash + 1) : path;
}

QString number(quint64 n) { return QLocale().toString(n); }
QString items(quint64 n) { return n == 1 ? u"1 item"_s : number(n) + u" items"_s; }

QString bytes(quint64 n)
{
    if (n < 1024)
        return n == 1 ? u"1 byte"_s : number(n) + u" bytes"_s;
    static constexpr const char16_t *kUnits[] = {u"KB", u"MB", u"GB", u"TB", u"PB"};
    double v = double(n) / 1024;
    int unit = 0;
    for (; v >= 999.5 && unit < 4; ++unit)
        v /= 1024;
    return QLocale().toString(v, 'f', v < 99.95 && unit > 0 ? 1 : 0) + u' ' + QString::fromUtf16(kUnits[unit]);
}

QString date(qint64 ms)
{
    const QDateTime t = QDateTime::fromMSecsSinceEpoch(ms);
    const qint64 days = t.date().daysTo(QDate::currentDate());
    if (days == 0)
        return u"Today "_s + t.toString(u"HH:mm"_s);
    if (days == 1)
        return u"Yesterday "_s + t.toString(u"HH:mm"_s);
    return QLocale().toString(t.date(), QLocale::ShortFormat);
}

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
    const QString count = p.total ? number(p.done) + u" of "_s + items(p.total) : u"items"_s;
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
    return w.did + u' ' + items(r.done) + (skipped ? u", skipped "_s + number(skipped) : QString());
}

QString failed(const qtx::OpResult &r)
{
    const QString who = r.problemCount == 1 && !r.problems.empty()
        ? fileName(fromEngine(r.problems.front().from.empty() ? r.problems.front().to : r.problems.front().from))
        : items(r.problemCount);
    return who + u" couldn't be "_s + words(r.kind).participle;
}

QString undone(OpKind kind, bool redo) { return words(kind).noun + (redo ? u" redone"_s : u" undone"_s); }

} // namespace optext

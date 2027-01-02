#include "view/format.h"

#include "core/os.h"
#include "core/utf.h"
#include "theme/theme.h"

#include <QDateTime>
#include <QHash>
#include <QLocale>
#include <QUrl>

using namespace Qt::StringLiterals;

QString toQString(std::string_view text)
{
    QString out = QString::fromUtf8(text.data(), qsizetype(text.size()));
    if (!out.contains(QChar::ReplacementCharacter))
        return out;
    const std::u16string exact = qtx::toUtf16(text);
    return QString::fromUtf16(exact.data(), qsizetype(exact.size()));
}

std::string toNative(const QString &text)
{
    const std::u16string_view units(reinterpret_cast<const char16_t *>(text.utf16()), size_t(text.size()));
#ifndef Q_OS_WIN
    // decodeWtf8 turns a stray byte b into 0xDC00 + b. Turn those back into the byte.
    const auto lone = [&](size_t i) {
        return units[i] >= 0xDC80 && units[i] <= 0xDCFF && (i == 0 || units[i - 1] < 0xD800 || units[i - 1] > 0xDBFF);
    };
    std::string out;
    size_t from = 0;
    for (size_t i = 0; i < units.size(); ++i) {
        if (!lone(i))
            continue;
        qtx::appendWtf8(out, units.substr(from, i - from));
        out.push_back(char(units[i] - 0xDC00));
        from = i + 1;
    }
    if (from > 0) {
        qtx::appendWtf8(out, units.substr(from));
        return out;
    }
#endif
    return qtx::toWtf8(units);
}

QString parentOf(const QString &path) { return toQString(qtx::parentPath(toNative(path))); }
QString childOf(const QString &dir, const QString &name) { return toQString(qtx::joinPath(toNative(dir), toNative(name))); }

QString fileNameOf(const QString &path)
{
    for (qsizetype i = path.size() - 1; i >= 0; --i) {
        if (path[i] == u'/' || path[i] == QLatin1Char(qtx::kSeparator))
            return i == path.size() - 1 ? path : path.mid(i + 1);
    }
    return path;
}

QStringView extensionOf(QStringView name)
{
    const qsizetype dot = name.lastIndexOf(u'.');
    return dot <= 0 ? QStringView() : name.mid(dot + 1);
}

QString formatSize(quint64 bytes)
{
    if (bytes < 1000)
        return bytes == 1 ? u"1 byte"_s : u"%1 bytes"_s.arg(bytes);
    static constexpr const char16_t *kUnits[] = {u"KB", u"MB", u"GB", u"TB", u"PB", u"EB"};
    double value = double(bytes) / 1024;
    int unit = 0;
    while (value >= 999.5 && unit < 5) {
        value /= 1024;
        ++unit;
    }
    const int decimals = value < 10 ? 1 : 0;
    return QLocale().toString(value, 'f', decimals) + u' ' + QString::fromUtf16(kUnits[unit]);
}

QString formatDate(qint64 ms, QDate today)
{
    if (ms == 0)
        return {};
    const QDateTime when = QDateTime::fromMSecsSinceEpoch(ms);
    const QLocale locale;
    const qint64 days = when.date().daysTo(today);
    if (days == 0)
        return u"Today "_s + when.time().toString(u"HH:mm");
    if (days == 1)
        return u"Yesterday "_s + when.time().toString(u"HH:mm");
    return locale.toString(when.date(), QLocale::ShortFormat);
}

QString formatLength(qint64 ms)
{
    const qint64 s = qMax<qint64>(ms, 0) / 1000;
    const auto two = [](qint64 v) { return QStringLiteral("%1").arg(v, 2, 10, QLatin1Char('0')); };
    return s >= 3600 ? QStringLiteral("%1:%2:%3").arg(s / 3600).arg(two(s / 60 % 60), two(s % 60))
                     : QStringLiteral("%1:%2").arg(s / 60).arg(two(s % 60));
}

QString formatCount(quint64 n) { return QLocale().toString(qulonglong(n)); }

QString plural(quint64 n, const char *one, const char *many)
{
    return formatCount(n) + u' ' + QLatin1StringView(n == 1 ? one : many);
}

QString localPathOf(const QUrl &url)
{
#ifdef Q_OS_WIN // Qt says C:/x
    return url.isLocalFile() ? toQString(qtx::normalizePath(toNative(url.toLocalFile()))) : QString();
#else
    return url.toLocalFile();
#endif
}

QString typeText(QStringView extension, quint16 attrs, bool mount)
{
    if (attrs & qtx::kDir)
        return mount ? u"Mounted folder"_s : attrs & qtx::kReparse ? u"Folder link"_s : u"Folder"_s;
    if (extension.isEmpty() || extension.size() > 10)
        return u"File"_s;
    static QHash<QString, QString> known;
    const QString key = extension.toString().toUpper();
    if (const auto it = known.constFind(key); it != known.constEnd())
        return *it;
    const char *noun = "file";
    switch (typeToken(key)) {
    case Tok::Image: noun = "image"; break;
    case Tok::Video: noun = "video"; break;
    case Tok::Audio: noun = "audio"; break;
    case Tok::Document: noun = "document"; break;
    case Tok::Archive: noun = "archive"; break;
    case Tok::Code: noun = "code"; break;
    case Tok::Program: noun = "program"; break;
    default: break;
    }
    if (known.size() > 2000) // a folder full of numbered extensions must not grow it forever
        known.clear();
    return *known.insert(key, key + u' ' + QLatin1StringView(noun));
}

QString elideName(const QString &name, const QFontMetricsF &fm, double width)
{
    // Most names fit, and a generous upper bound per character is much cheaper than shaping.
    if (double(name.size()) * fm.maxWidth() <= width || fm.horizontalAdvance(name) <= width)
        return name;
    const qsizetype extension = extensionOf(name).size();
    const qsizetype tail = extension > 0 && extension <= 8 ? extension + 4 : 5;
    if (name.size() > tail + 2) {
        const QString end = name.right(tail);
        const double left = width - fm.horizontalAdvance(end);
        if (left > width / 3)
            return fm.elidedText(name.left(name.size() - tail), Qt::ElideRight, left) + end;
    }
    return fm.elidedText(name, Qt::ElideMiddle, width);
}

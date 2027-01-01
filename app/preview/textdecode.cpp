#include "preview/textdecode.h"

#include <QStringDecoder>

#include <algorithm>
#include <array>

namespace {

QString decodeAs(QStringConverter::Encoding encoding, const QByteArray &bytes, bool *bad = nullptr)
{
    QStringDecoder decoder(encoding); // also skips a byte order mark
    QString text = decoder.decode(bytes);
    if (bad)
        *bad = decoder.hasError();
    return text;
}

// Control characters that text files do not contain. A few are tolerated (logs, captures).
bool looksBinary(const QString &text)
{
    qsizetype odd = 0;
    for (const QChar c : text) {
        const ushort u = c.unicode();
        if (u == 0)
            return true;
        odd += (u < 0x20 && u != '\t' && u != '\n' && u != '\r' && u != '\f' && u != 0x1B) || u == 0x7F || u == 0xFFFD;
    }
    return odd * 50 > text.size();
}

QString windows1252(const QByteArray &bytes)
{
    // 0x80 .. 0x9F; the rest is Latin-1. Undefined bytes become U+FFFD.
    static constexpr std::array<char16_t, 32> high = {
        0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
        0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD, 0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
        0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178};
    QString text = QString::fromLatin1(bytes);
    for (QChar &c : text) {
        if (c.unicode() >= 0x80 && c.unicode() < 0xA0)
            c = QChar(high[c.unicode() - 0x80u]);
    }
    return text;
}

} // namespace

std::optional<QString> decodeText(const QByteArray &bytes, bool truncated)
{
    const auto accept = [](QString text) -> std::optional<QString> {
        if (looksBinary(text))
            return std::nullopt;
        return text;
    };
    if (const auto marked = QStringConverter::encodingForData(bytes)) {
        const int unit = *marked == QStringConverter::Utf8 ? 1
                         : *marked == QStringConverter::Utf16LE || *marked == QStringConverter::Utf16BE ? 2 : 4;
        return accept(decodeAs(*marked, bytes.left(bytes.size() - bytes.size() % unit)));
    }

    if (!bytes.contains('\0')) {
        QByteArray whole = bytes;
        if (truncated) { // drop a last character that was cut in half
            qsizetype start = whole.size();
            while (start > 0 && whole.size() - start < 4 && (uchar(whole[start - 1]) & 0xC0) == 0x80)
                --start;
            if (start > 0 && uchar(whole[start - 1]) >= 0xC0)
                whole.truncate(start - 1);
        }
        bool bad = false;
        QString text = decodeAs(QStringConverter::Utf8, whole, &bad);
        return accept(bad ? windows1252(bytes) : std::move(text));
    }

    // UTF-16 without a mark: mostly Latin text has a zero in every other byte.
    const qsizetype pairs = qMin<qsizetype>(bytes.size() / 2, 4096);
    std::array<qsizetype, 2> zeros{};
    for (qsizetype i = 0; i < pairs * 2; ++i)
        zeros[size_t(i % 2)] += bytes[i] == 0;
    const QByteArray even = bytes.left(bytes.size() & ~qsizetype(1));
    if (pairs >= 2 && zeros[1] * 10 > pairs * 7 && zeros[0] * 20 < pairs)
        return accept(decodeAs(QStringConverter::Utf16LE, even));
    if (pairs >= 2 && zeros[0] * 10 > pairs * 7 && zeros[1] * 20 < pairs)
        return accept(decodeAs(QStringConverter::Utf16BE, even));
    return std::nullopt;
}

QString breakLongLines(const QString &text, int limit)
{
    QString out;
    qsizetype from = 0;
    while (from <= text.size()) {
        qsizetype end = text.indexOf(QLatin1Char('\n'), from);
        if (end < 0)
            end = text.size();
        if (end - from > limit) {
            if (out.isNull()) {
                out.reserve(text.size() + text.size() / limit + 1);
                out += QStringView(text).left(from);
            }
            while (end - from > limit) {
                // Not between the halves of a surrogate pair.
                const qsizetype take = text[from + limit - 1].isHighSurrogate() ? limit - 1 : limit;
                out += QStringView(text).mid(from, take);
                out += QLatin1Char('\n');
                from += take;
            }
        }
        if (!out.isNull())
            out += QStringView(text).mid(from, end - from + 1);
        from = end + 1;
    }
    return out.isNull() ? text : out;
}

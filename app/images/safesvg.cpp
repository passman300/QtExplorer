#include "images/safesvg.h"

#include <QIODevice>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <array>

namespace {

constexpr qsizetype kMaxBytes = 32 * 1024 * 1024; // in the file, and again once unpacked

// RFC 1951. Qt can only unpack data with a zlib header and checksum, which gzip lacks.
class Inflate {
public:
    Inflate(const uchar *data, qsizetype size, const qtx::CancelToken &token) : in_(data), size_(size), token_(token) {}

    bool run(QByteArray &out) // false: damaged or too large
    {
        for (bool last = false; !last;) {
            last = bits(1);
            switch (bits(2)) {
            case 0:
                if (!stored(out))
                    return false;
                break;
            case 1: {
                static const Codes lengths = [] {
                    std::array<uchar, 288> n;
                    for (int i = 0; i < 288; ++i)
                        n[size_t(i)] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                    return Codes(n.data(), 288);
                }();
                static const Codes distances = [] {
                    std::array<uchar, 30> n;
                    n.fill(5);
                    return Codes(n.data(), 30);
                }();
                if (!block(out, lengths, distances))
                    return false;
                break;
            }
            case 2:
                if (!dynamic(out))
                    return false;
                break;
            default:
                return false;
            }
        }
        return !over_;
    }

private:
    struct Codes { // canonical Huffman code: how many codes of each length, and their symbols
        Codes() = default;
        Codes(const uchar *lengths, int n)
        {
            for (int i = 0; i < n; ++i)
                ++count[lengths[i]];
            count[0] = 0;
            std::array<quint16, 16> at{};
            for (size_t k = 1; k < 15; ++k)
                at[k + 1] = quint16(at[k] + count[k]);
            for (int i = 0; i < n; ++i) {
                if (lengths[i])
                    symbol[at[lengths[i]]++] = quint16(i);
            }
        }
        std::array<quint16, 16> count{};
        std::array<quint16, 288> symbol{};
    };

    int bits(int n) // 0 after the end, which over_ records
    {
        while (have_ < n) {
            over_ |= at_ >= size_;
            hold_ |= quint32(at_ < size_ ? in_[at_] : 0) << have_;
            ++at_;
            have_ += 8;
        }
        const int value = int(hold_ & ((1u << n) - 1));
        hold_ >>= n;
        have_ -= n;
        return value;
    }

    int decode(const Codes &codes)
    {
        int code = 0, first = 0, index = 0;
        for (size_t length = 1; length <= 15; ++length) {
            code |= bits(1);
            const int count = codes.count[length];
            if (code - count < first)
                return codes.symbol[size_t(index + code - first)];
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        return -1;
    }

    bool stored(QByteArray &out)
    {
        hold_ = 0;
        have_ = 0; // never a whole byte
        const int n = bits(16), check = bits(16);
        if (over_ || n != (~check & 0xFFFF) || n > size_ - at_ || out.size() + n > kMaxBytes)
            return false;
        out.append(reinterpret_cast<const char *>(in_ + at_), n);
        at_ += n;
        return true;
    }

    bool dynamic(QByteArray &out)
    {
        const int literals = bits(5) + 257, distances = bits(5) + 1, used = bits(4) + 4;
        if (literals > 286 || distances > 30)
            return false;
        static constexpr uchar kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        std::array<uchar, 320> lengths{};
        for (int i = 0; i < used; ++i)
            lengths[kOrder[i]] = uchar(bits(3));
        const Codes meta(lengths.data(), 19);
        lengths.fill(0);
        for (int i = 0; i < literals + distances;) {
            const int symbol = decode(meta);
            if (symbol < 0 || over_)
                return false;
            if (symbol < 16) {
                lengths[size_t(i++)] = uchar(symbol);
                continue;
            }
            if (symbol == 16 && i == 0)
                return false;
            const uchar value = symbol == 16 ? lengths[size_t(i - 1)] : 0;
            const int repeat = symbol == 16 ? 3 + bits(2) : symbol == 17 ? 3 + bits(3) : 11 + bits(7);
            if (i + repeat > literals + distances)
                return false;
            for (int k = 0; k < repeat; ++k)
                lengths[size_t(i++)] = value;
        }
        return block(out, Codes(lengths.data(), literals), Codes(lengths.data() + literals, distances));
    }

    bool block(QByteArray &out, const Codes &literals, const Codes &distances)
    {
        static constexpr quint16 kLength[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static constexpr uchar kLengthBits[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static constexpr quint16 kDistance[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static constexpr uchar kDistanceBits[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        for (int round = 0;; ++round) {
            const int symbol = decode(literals);
            if (symbol == 256)
                return !over_;
            if (symbol < 0 || over_ || out.size() + 258 > kMaxBytes || (round % 65536 == 0 && token_.cancelled()))
                return false;
            if (symbol < 256) {
                out.append(char(symbol));
                continue;
            }
            if (symbol > 285)
                return false;
            const int length = kLength[symbol - 257] + bits(kLengthBits[symbol - 257]);
            const int code = decode(distances);
            if (code < 0 || code > 29)
                return false;
            const int distance = kDistance[code] + bits(kDistanceBits[code]);
            if (distance > out.size())
                return false;
            for (int k = 0; k < length; ++k)
                out.append(out.at(out.size() - distance));
        }
    }

    const uchar *in_;
    const qsizetype size_;
    const qtx::CancelToken &token_;
    qsizetype at_ = 0;
    quint32 hold_ = 0;
    int have_ = 0;
    bool over_ = false;
};

QByteArray gunzip(const QByteArray &data, const qtx::CancelToken &token)
{
    enum { Checksum = 2, Extra = 4, Name = 8, Comment = 16 };
    const auto byte = [&data](qsizetype i) { return i < data.size() ? uchar(data[i]) : uchar(0); };
    if (byte(2) != 8)
        return {};
    const int flags = byte(3);
    qsizetype at = 10;
    if (flags & Extra)
        at += 2 + byte(at) + (byte(at + 1) << 8);
    for (const int text : {Name, Comment}) {
        if (flags & text) {
            const qsizetype end = data.indexOf('\0', at);
            if (end < 0)
                return {};
            at = end + 1;
        }
    }
    if (flags & Checksum)
        at += 2;
    QByteArray out;
    if (at >= data.size()
        || !Inflate(reinterpret_cast<const uchar *>(data.constData()) + at, data.size() - at, token).run(out))
        return {};
    return out;
}

// Only bitmaps, told by their first bytes: a picture that is an SVG again could name files.
QString embeddedBitmap(const QString &href)
{
    const qsizetype comma = href.indexOf(u',');
    if (comma < 0 || !href.startsWith(QLatin1String("data:"), Qt::CaseInsensitive)
        || !href.left(comma).endsWith(QLatin1String(";base64"), Qt::CaseInsensitive))
        return {};
    const QByteArray data = QByteArray::fromBase64(QStringView(href).mid(comma + 1).toLatin1());
    const char *type = data.startsWith("\x89PNG")                                     ? "png"
        : data.startsWith("\xFF\xD8\xFF")                                             ? "jpeg"
        : data.startsWith("GIF8")                                                     ? "gif"
        : data.startsWith("BM")                                                       ? "bmp"
        : data.startsWith("RIFF") && data.size() > 12 && QByteArrayView(data).sliced(8).startsWith("WEBP") ? "webp"
                                                                                      : nullptr;
    // Written anew, so that Qt finds the same picture in it as was looked at here.
    return type ? QLatin1String("data:image/") + QLatin1String(type) + QLatin1String(";base64,")
                      + QString::fromLatin1(data.toBase64())
                : QString();
}

// Style rules or a single value, without anything that is fetched.
QString localStyle(QString css)
{
    if (css.contains(u'\\'))
        return {}; // could spell url() in a way that is not seen here
    for (qsizetype at = 0; (at = css.indexOf(QLatin1String("@import"), at, Qt::CaseInsensitive)) >= 0;) {
        const qsizetype end = css.indexOf(u';', at);
        css.remove(at, end < 0 ? css.size() - at : end - at + 1);
    }
    for (qsizetype at = 0; (at = css.indexOf(QLatin1String("url("), at, Qt::CaseInsensitive)) >= 0;) {
        const qsizetype end = css.indexOf(u')', at);
        QStringView target = QStringView(css).mid(at + 4, end < 0 ? -1 : end - at - 4).trimmed();
        if (target.startsWith(u'"') || target.startsWith(u'\''))
            target = target.mid(1).trimmed();
        if (target.startsWith(u'#'))
            at += 4;
        else
            css.replace(at, end < 0 ? css.size() - at : end - at + 1, QStringLiteral("none"));
    }
    return css;
}

QStringView localName(QStringView qualified) { return qualified.mid(qualified.lastIndexOf(u':') + 1); }

} // namespace

QByteArray selfContainedSvg(QIODevice &device, const qtx::CancelToken &token)
{
    QByteArray data = device.read(kMaxBytes + 1);
    if (data.size() > kMaxBytes)
        return {};
    if (data.startsWith("\x1f\x8b"))
        data = gunzip(data, token);

    // Without an entity resolver the reader opens nothing itself. It replaces the entities
    // that the document defines, up to a limit, so none are left in what is written here.
    QXmlStreamReader in(data);
    in.setNamespaceProcessing(false);
    QByteArray out;
    out.reserve(data.size() + data.size() / 8);
    QXmlStreamWriter writer(&out);
    bool inStyle = false;
    QString style;
    for (int round = 1; !in.atEnd(); ++round) {
        if (round % 4096 == 0 && token.cancelled())
            return {};
        switch (in.readNext()) {
        case QXmlStreamReader::StartElement: {
            const QString element = in.qualifiedName().toString();
            const bool image = localName(element) == QLatin1String("image");
            inStyle = localName(element) == QLatin1String("style");
            style.clear();
            writer.writeStartElement(element);
            for (const QXmlStreamAttribute &a : in.attributes()) {
                const QString name = a.qualifiedName().toString();
                const QStringView local = localName(name);
                QString value = a.value().toString();
                if (local.compare(QLatin1String("href"), Qt::CaseInsensitive) == 0
                    || local.compare(QLatin1String("src"), Qt::CaseInsensitive) == 0) {
                    value = value.trimmed();
                    if (image)
                        value = embeddedBitmap(value); // "#id" would be a file's name to Qt
                    else if (!value.startsWith(u'#'))
                        value.clear();
                    if (value.isEmpty())
                        continue;
                } else if (name == QLatin1String("xml:base")) {
                    continue;
                } else if (!name.startsWith(QLatin1String("xmlns"))) {
                    if (local == QLatin1String("style") || value.contains(QLatin1String("url"), Qt::CaseInsensitive))
                        value = localStyle(std::move(value));
                }
                writer.writeAttribute(name, value);
            }
            break;
        }
        case QXmlStreamReader::EndElement:
            if (inStyle)
                writer.writeCharacters(localStyle(std::move(style)));
            inStyle = false;
            style.clear();
            writer.writeEndElement();
            break;
        case QXmlStreamReader::Characters:
            if (inStyle)
                style += in.text();
            else
                writer.writeCharacters(in.text().toString());
            break;
        default: // document types, processing instructions, comments, unknown entities
            break;
        }
    }
    return in.hasError() ? QByteArray() : out;
}

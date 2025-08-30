#include "mftparser.h"

#include <cstring>

namespace {

constexpr quint32 kAttrStandardInfo = 0x10;
constexpr quint32 kAttrFileName = 0x30;
constexpr quint32 kAttrData = 0x80;
constexpr quint32 kAttrEnd = 0xFFFFFFFFu;

constexpr quint8 kNsPosix = 0;
constexpr quint8 kNsWin32 = 1;
constexpr quint8 kNsDos = 2;
constexpr quint8 kNsWin32AndDos = 3;

// Little-endian loads (memcpy keeps this alignment- and aliasing-safe).
template <typename T> T load(const quint8 *p)
{
    T v;
    std::memcpy(&v, p, sizeof(T));
    return v;
}

} // namespace

bool mftApplyFixups(quint8 *rec, quint32 recordSize)
{
    if (recordSize < 48 || std::memcmp(rec, "FILE", 4) != 0)
        return false;
    const quint16 usaOff = load<quint16>(rec + 4);
    const quint16 usaCount = load<quint16>(rec + 6);
    if (usaCount < 2 || usaOff + usaCount * 2u > recordSize)
        return false;
    const quint8 *usa = rec + usaOff;
    const quint16 usn = load<quint16>(usa);
    // The last two bytes of every 512-byte stripe were replaced by the USN.
    for (quint32 i = 1; i < usaCount; ++i) {
        const quint32 end = i * 512u;
        if (end > recordSize)
            return false;
        quint8 *tail = rec + end - 2;
        if (load<quint16>(tail) != usn)
            return false; // torn write
        std::memcpy(tail, usa + i * 2, 2);
    }
    return true;
}

bool mftParseRecord(quint8 *rec, quint32 recordSize, MftRecord &out)
{
    out = MftRecord();
    if (!mftApplyFixups(rec, recordSize))
        return false;

    const quint16 flags = load<quint16>(rec + 0x16);
    out.inUse = flags & 0x1;
    out.isDir = flags & 0x2;
    if (!out.inUse)
        return false;
    out.baseFrn = load<quint64>(rec + 0x20) & kMftFrnMask;

    quint32 off = load<quint16>(rec + 0x14);
    const quint32 used = qMin<quint32>(load<quint32>(rec + 0x18), recordSize);
    quint8 bestNs = 0xFF;

    while (off + 16 <= used) {
        const quint8 *a = rec + off;
        const quint32 type = load<quint32>(a);
        if (type == kAttrEnd)
            break;
        const quint32 len = load<quint32>(a + 4);
        if (len < 16 || off + len > used)
            break;
        const bool nonResident = a[8];
        const quint8 nameLength = a[9];

        if (!nonResident) {
            const quint32 valLen = load<quint32>(a + 0x10);
            const quint16 valOff = load<quint16>(a + 0x14);
            const quint8 *v = a + valOff;
            if (valOff + valLen <= len) {
                if (type == kAttrStandardInfo && valLen >= 0x24) {
                    out.mtime = mftFileTimeToMs(load<quint64>(v + 8));
                    out.fileAttrs = load<quint32>(v + 0x20);
                } else if (type == kAttrFileName && valLen >= 0x42) {
                    const quint8 nameLen = v[0x40];
                    const quint8 ns = v[0x41];
                    if (0x42u + nameLen * 2u <= valLen) {
                        // Prefer Win32 / POSIX names over the DOS 8.3 alias.
                        const int rank = (ns == kNsWin32 || ns == kNsWin32AndDos) ? 0
                                         : (ns == kNsPosix)                          ? 1
                                         : (ns == kNsDos)                            ? 3
                                                                                      : 2;
                        if (!out.hasName || rank < bestNs) {
                            bestNs = quint8(rank);
                            out.hasName = true;
                            out.parentFrn = load<quint64>(v) & kMftFrnMask;
                            out.name = reinterpret_cast<const char16_t *>(v + 0x42);
                            out.nameLen = nameLen;
                        }
                    }
                } else if (type == kAttrData && nameLength == 0) {
                    out.hasSize = true;
                    out.size = valLen;
                }
            }
        } else if (type == kAttrData && nameLength == 0 && len >= 0x40) {
            // Only the extent that starts at VCN 0 carries the real size.
            if (load<quint64>(a + 0x10) == 0) {
                out.hasSize = true;
                out.size = qint64(load<quint64>(a + 0x30));
            }
        }
        off += len;
    }
    return true;
}

std::vector<MftExtent> mftDecodeRuns(const quint8 *p, const quint8 *end)
{
    std::vector<MftExtent> runs;
    quint64 vcn = 0;
    qint64 lcn = 0;
    while (p < end && *p) {
        const unsigned lenBytes = *p & 0x0F;
        const unsigned offBytes = *p >> 4;
        ++p;
        if (lenBytes == 0 || lenBytes > 8 || offBytes > 8 || p + lenBytes + offBytes > end)
            break;
        quint64 length = 0;
        for (unsigned i = 0; i < lenBytes; ++i)
            length |= quint64(p[i]) << (8 * i);
        p += lenBytes;
        if (offBytes) { // offBytes == 0 means a sparse run: no clusters on disk
            qint64 delta = 0;
            for (unsigned i = 0; i < offBytes; ++i)
                delta |= qint64(p[i]) << (8 * i);
            if (p[offBytes - 1] & 0x80) // sign extend
                delta |= qint64(-1) << (8 * offBytes);
            lcn += delta;
            runs.push_back({vcn, quint64(lcn), length});
        }
        p += offBytes;
        vcn += length;
    }
    return runs;
}

bool mftReadDataRuns(const quint8 *rec, quint32 recordSize,
                     std::vector<MftExtent> &runs, quint64 &realSize)
{
    if (recordSize < 48 || std::memcmp(rec, "FILE", 4) != 0)
        return false;
    quint32 off = load<quint16>(rec + 0x14);
    const quint32 used = qMin<quint32>(load<quint32>(rec + 0x18), recordSize);
    while (off + 16 <= used) {
        const quint8 *a = rec + off;
        const quint32 type = load<quint32>(a);
        if (type == kAttrEnd)
            break;
        const quint32 len = load<quint32>(a + 4);
        if (len < 16 || off + len > used)
            break;
        if (type == kAttrData && a[8] /*non-resident*/ && a[9] == 0 && len >= 0x40) {
            const quint16 runOff = load<quint16>(a + 0x20);
            if (runOff >= len)
                return false;
            realSize = load<quint64>(a + 0x30);
            runs = mftDecodeRuns(a + runOff, a + len);
            return !runs.empty();
        }
        off += len;
    }
    return false;
}

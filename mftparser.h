#ifndef MFTPARSER_H
#define MFTPARSER_H

#include <QtGlobal>

#include <vector>

// Pure byte-level NTFS Master File Table record parsing. No OS calls here, so
// it can be fed a buffer read from a raw volume (see mftscanner.cpp) or a
// hand-built record.

// One contiguous piece of a non-resident attribute, in clusters.
struct MftExtent {
    quint64 vcn = 0;  // first virtual cluster of this extent
    quint64 lcn = 0;  // first logical (on-disk) cluster
    quint64 length = 0; // in clusters
};

struct MftRecord {
    bool inUse = false;
    bool isDir = false;
    quint64 baseFrn = 0;   // 0 for base records; otherwise the owning base record
    bool hasName = false;
    quint64 parentFrn = 0;
    const char16_t *name = nullptr; // points into the record buffer
    int nameLen = 0;
    bool hasSize = false;
    qint64 size = 0;       // real size of the unnamed $DATA stream
    qint64 mtime = 0;      // ms since the Unix epoch, 0 if unknown
    quint32 fileAttrs = 0; // Windows FILE_ATTRIBUTE_* bits
};

constexpr quint64 kMftFrnMask = 0x0000FFFFFFFFFFFFull;

// Undo the update-sequence-array protection in place. Returns false when the
// record is torn or not a FILE record.
bool mftApplyFixups(quint8 *rec, quint32 recordSize);

// Fixes up and parses one record. Returns false for records that are unusable
// (bad magic, torn, not in use).
bool mftParseRecord(quint8 *rec, quint32 recordSize, MftRecord &out);

// Decode an NTFS data-run list ("mapping pairs") into extents.
std::vector<MftExtent> mftDecodeRuns(const quint8 *p, const quint8 *end);

// Locate the unnamed non-resident $DATA attribute of a (fixed-up) record and
// return its runs; used on record 0 to find where the whole MFT lives.
// realSize receives the attribute's data size.
bool mftReadDataRuns(const quint8 *rec, quint32 recordSize,
                     std::vector<MftExtent> &runs, quint64 &realSize);

// FILETIME (100 ns since 1601) -> ms since 1970.
inline qint64 mftFileTimeToMs(quint64 ft)
{
    return ft < 116444736000000000ull ? 0 : qint64((ft - 116444736000000000ull) / 10000);
}

#endif // MFTPARSER_H

#include "mftscanner.h"
#include "mftparser.h"

#include <QThread>

#include <atomic>
#include <thread>
#include <vector>

#ifdef Q_OS_WIN
#include <windows.h>
#include <winioctl.h>
#include <malloc.h>

namespace {

constexpr quint32 kChunkBytes = 8u * 1024 * 1024; // multiple of any record/cluster size

QString driveLetter(const QString &drive)
{
    return drive.left(1).toUpper();
}

HANDLE openVolume(const QString &drive, DWORD extraFlags, DWORD *err)
{
    const std::wstring path = L"\\\\.\\" + driveLetter(drive).toStdWString() + L":";
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, extraFlags, nullptr);
    if (h == INVALID_HANDLE_VALUE && err)
        *err = GetLastError();
    return h;
}

// Read exactly 'bytes' at 'offset' (both sector aligned) into an aligned buffer.
bool readAt(HANDLE h, quint64 offset, void *buf, quint32 bytes)
{
    OVERLAPPED ov = {};
    ov.Offset = DWORD(offset & 0xFFFFFFFFu);
    ov.OffsetHigh = DWORD(offset >> 32);
    DWORD got = 0;
    if (!ReadFile(h, buf, bytes, &got, &ov))
        return false;
    return got == bytes;
}

struct Segment {
    quint64 diskOffset; // byte offset on the volume
    quint64 logicalOffset; // byte offset inside the MFT (decides record numbers)
    quint32 bytes;
};

struct AlignedBuf {
    void *p = nullptr;
    explicit AlignedBuf(size_t n) : p(_aligned_malloc(n, 4096)) {}
    ~AlignedBuf() { _aligned_free(p); }
    AlignedBuf(const AlignedBuf &) = delete;
    AlignedBuf &operator=(const AlignedBuf &) = delete;
};

} // namespace

MftProbe probeMft(const QString &drive)
{
    MftProbe r;
    if (drive.size() < 2 || drive[1] != QLatin1Char(':')) {
        r.reason = QStringLiteral("Not a drive letter path");
        return r;
    }
    const std::wstring root = driveLetter(drive).toStdWString() + L":\\";
    wchar_t fsName[32] = {};
    if (!GetVolumeInformationW(root.c_str(), nullptr, 0, nullptr, nullptr, nullptr, fsName, 32)) {
        r.reason = QStringLiteral("Cannot query the volume");
        return r;
    }
    r.isNtfs = QString::fromWCharArray(fsName).compare(QLatin1String("NTFS"), Qt::CaseInsensitive) == 0;
    if (!r.isNtfs) {
        r.reason = QStringLiteral("Volume is not NTFS");
        return r;
    }
    DWORD err = 0;
    HANDLE h = openVolume(drive, 0, &err);
    if (h == INVALID_HANDLE_VALUE) {
        r.reason = err == ERROR_ACCESS_DENIED
                       ? QStringLiteral("Administrator rights are required to read the MFT")
                       : QStringLiteral("Cannot open the volume (error %1)").arg(err);
        return r;
    }
    CloseHandle(h);
    r.canOpenRaw = true;
    return r;
}

bool scanMft(const QString &drive, ScanControl &control, FileIndex &out, QString &error)
{
    DWORD err = 0;
    HANDLE vol = openVolume(drive, FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN, &err);
    if (vol == INVALID_HANDLE_VALUE) {
        error = err == ERROR_ACCESS_DENIED
                    ? QStringLiteral("Administrator rights are required to read the MFT")
                    : QStringLiteral("Cannot open the volume (error %1)").arg(err);
        return false;
    }

    // --- volume geometry ---
    NTFS_VOLUME_DATA_BUFFER vd = {};
    DWORD ret = 0;
    if (!DeviceIoControl(vol, FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &vd, sizeof(vd), &ret,
                         nullptr)) {
        CloseHandle(vol);
        error = QStringLiteral("Not an NTFS volume");
        return false;
    }
    const quint32 sector = vd.BytesPerSector;
    const quint32 cluster = vd.BytesPerCluster;
    const quint32 recSize = vd.BytesPerFileRecordSegment;
    if (sector == 0 || cluster == 0 || recSize < 512 || recSize > 65536
        || kChunkBytes % recSize != 0 || kChunkBytes % cluster != 0) {
        CloseHandle(vol);
        error = QStringLiteral("Unsupported NTFS geometry");
        return false;
    }

    // --- record 0 ($MFT) tells us where the rest of the MFT lives ---
    const quint32 firstRead = (recSize + sector - 1) / sector * sector;
    std::vector<MftExtent> extents;
    quint64 mftBytes = 0;
    {
        AlignedBuf buf(firstRead);
        const quint64 off = quint64(vd.MftStartLcn.QuadPart) * cluster;
        if (!readAt(vol, off, buf.p, firstRead)
            || !mftApplyFixups(static_cast<quint8 *>(buf.p), recSize)
            || !mftReadDataRuns(static_cast<quint8 *>(buf.p), recSize, extents, mftBytes)) {
            CloseHandle(vol);
            error = QStringLiteral("Could not read the $MFT record");
            return false;
        }
    }
    mftBytes = qMin<quint64>(mftBytes, quint64(vd.MftValidDataLength.QuadPart));
    const quint64 totalRecords = mftBytes / recSize;

    // --- cut the MFT into big chunks ---
    std::vector<Segment> segments;
    for (const MftExtent &e : extents) {
        const quint64 logStart = e.vcn * cluster;
        const quint64 extBytes = e.length * cluster;
        for (quint64 pos = 0; pos < extBytes; pos += kChunkBytes) {
            if (logStart + pos >= mftBytes)
                break;
            quint64 n = qMin<quint64>(kChunkBytes, extBytes - pos);
            n = qMin<quint64>(n, mftBytes - (logStart + pos));
            n = (n + sector - 1) / sector * sector; // keep the raw read aligned
            segments.push_back({e.lcn * cluster + pos, logStart + pos, quint32(n)});
        }
    }

    // --- parallel read + parse ---
    const int nThreads = qBound(2, QThread::idealThreadCount(), 16);
    std::vector<FileIndex> parts;
    parts.resize(size_t(nThreads));
    struct SizeFix { quint64 base; qint64 size; };
    std::vector<std::vector<SizeFix>> fixes;
    fixes.resize(size_t(nThreads));
    std::atomic<size_t> next{0};
    std::atomic<quint64> parsed{0};
    std::atomic<bool> failed{false};

    auto work = [&](int t) {
        HANDLE h = openVolume(drive, FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            failed = true;
            return;
        }
        AlignedBuf buf(kChunkBytes);
        FileIndex &part = parts[size_t(t)];
        part.reserve(size_t(totalRecords / quint64(nThreads)) + 1024,
                     size_t(totalRecords / quint64(nThreads)) * 12 + 4096);
        MftRecord rec;
        for (;;) {
            if (control.cancel.load(std::memory_order_relaxed) || failed.load())
                break;
            const size_t si = next.fetch_add(1);
            if (si >= segments.size())
                break;
            const Segment &seg = segments[si];
            if (!readAt(h, seg.diskOffset, buf.p, seg.bytes)) {
                failed = true;
                break;
            }
            quint8 *base = static_cast<quint8 *>(buf.p);
            const quint32 count = seg.bytes / recSize;
            for (quint32 r = 0; r < count; ++r) {
                const quint64 frn = seg.logicalOffset / recSize + r;
                if (frn >= totalRecords)
                    break;
                if (!mftParseRecord(base + size_t(r) * recSize, recSize, rec))
                    continue;
                if (rec.baseFrn != 0) {
                    // Extension record: may hold the real $DATA size of its base file.
                    if (rec.hasSize)
                        fixes[size_t(t)].push_back({rec.baseFrn, rec.size});
                    continue;
                }
                if (!rec.hasName)
                    continue;
                if (frn < 16 && frn != 5)
                    continue; // $MFT, $LogFile, ... NTFS metadata files
                quint8 flags = 0;
                if (rec.isDir)
                    flags |= FileIndex::Dir;
                if (rec.fileAttrs & FILE_ATTRIBUTE_HIDDEN)
                    flags |= FileIndex::Hidden;
                if (rec.fileAttrs & FILE_ATTRIBUTE_REPARSE_POINT)
                    flags |= FileIndex::Reparse;
                part.add(frn, rec.parentFrn, rec.name, rec.nameLen, flags,
                         rec.isDir ? 0 : (rec.hasSize ? rec.size : 0), rec.mtime);
            }
            const quint64 total = parsed.fetch_add(count) + count;
            control.report(total);
        }
        CloseHandle(h);
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < nThreads; ++t)
        threads.emplace_back(work, t);
    for (std::thread &th : threads)
        th.join();
    CloseHandle(vol);

    if (failed) {
        error = QStringLiteral("Reading the MFT failed part-way through");
        return false;
    }

    // --- merge, patch sizes that lived in extension records, finalize ---
    FileIndex merged;
    size_t nodes = 0, chars = 0;
    for (const FileIndex &p : parts) {
        nodes += p.nodes().size();
        chars += p.pool().size();
    }
    merged.reserve(nodes, chars);
    for (const FileIndex &p : parts)
        merged.append(p);
    parts.clear();

    bool anyFix = false;
    for (const auto &f : fixes)
        anyFix = anyFix || !f.empty();
    if (anyFix) {
        std::vector<quint32> byFrn(size_t(totalRecords) + 1, FileIndex::kNone);
        std::vector<FileIndex::Node> &raw = merged.mutableNodes();
        for (quint32 i = 0; i < raw.size(); ++i)
            if (raw[i].id <= totalRecords)
                byFrn[size_t(raw[i].id)] = i;
        for (const auto &f : fixes)
            for (const SizeFix &s : f)
                if (s.base <= totalRecords && byFrn[size_t(s.base)] != FileIndex::kNone
                    && !raw[byFrn[size_t(s.base)]].isDir())
                    raw[byFrn[size_t(s.base)]].size = s.size;
    }

    merged.setRoot(driveLetter(drive) + QStringLiteral(":/"), 5, true);
    merged.finalize();
    out = std::move(merged);
    return !control.cancel.load();
}

#else // !Q_OS_WIN

MftProbe probeMft(const QString &)
{
    MftProbe r;
    r.reason = QStringLiteral("NTFS MFT scanning is only available on Windows");
    return r;
}

bool scanMft(const QString &, ScanControl &, FileIndex &, QString &error)
{
    error = QStringLiteral("NTFS MFT scanning is only available on Windows");
    return false;
}

#endif

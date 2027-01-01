#include "listing/dirreader.h"

#include "core/hash.h"
#include "core/os.h"
#include "core/utf.h"

#include <cstddef>
#include <cstring>

#include <windows.h>

namespace qtx {

namespace {

// NTFS returns no more than about 64 KB at once, and some SMB servers reject larger requests.
constexpr DWORD kBuffer = 64 * 1024;

// Not in every SDK header that mingw and MSVC ship.
constexpr DWORD kRecallOnOpen = 0x00040000;
constexpr DWORD kRecallOnDataAccess = 0x00400000;

int64_t fileTimeToMs(int64_t ticks)
{
    constexpr int64_t kUnixEpoch = 116444736000000000;
    return ticks <= 0 ? 0 : (ticks - kUnixEpoch) / 10000;
}

int64_t fileTimeToMs(const FILETIME &t)
{
    return fileTimeToMs(static_cast<int64_t>((uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime));
}

uint16_t toAttrs(DWORD a)
{
    uint16_t out = 0;
    if (a & FILE_ATTRIBUTE_DIRECTORY)
        out |= kDir;
    if (a & FILE_ATTRIBUTE_HIDDEN)
        out |= kHidden;
    if (a & FILE_ATTRIBUTE_SYSTEM)
        out |= kSystem;
    if (a & FILE_ATTRIBUTE_REPARSE_POINT)
        out |= kReparse;
    if (a & FILE_ATTRIBUTE_READONLY)
        out |= kReadOnly;
    if (a & (FILE_ATTRIBUTE_OFFLINE | kRecallOnOpen | kRecallOnDataAccess))
        out |= kCloudOnly;
    return out;
}

// OneDrive marks its folders as reparse points, but they are ordinary folders on
// the same volume. Only links and mount points lead somewhere else. An unknown tag
// counts as a link, which is the side that never recurses by mistake.
bool isLinkTag(DWORD tag)
{
    return tag == 0 || tag == IO_REPARSE_TAG_SYMLINK || tag == IO_REPARSE_TAG_MOUNT_POINT;
}

bool isDots(std::u16string_view name) { return name == u"." || name == u".."; }

} // namespace

struct DirReader::Impl {
    // Preferred: without the 8.3 names. NTFS collects those with extra lookups, which made
    // a listing seven times slower.
    static constexpr auto kFast = FileIdExtdDirectoryInfo;
    // Older file systems and servers know only this one, which includes 8.3 names.
    static constexpr auto kCompatible = FileIdBothDirectoryInfo;

    HANDLE dir = INVALID_HANDLE_VALUE;
    HANDLE find = INVALID_HANDLE_VALUE;
    WIN32_FIND_DATAW findData{};
    std::wstring pattern;
    FILE_INFO_BY_HANDLE_CLASS kind = kFast;
    bool oldSystem = false, remote = false, first = true, aheadValid = false;
    Status aheadStatus;
    std::unique_ptr<std::byte[]> current = std::make_unique_for_overwrite<std::byte[]>(kBuffer);
    std::unique_ptr<std::byte[]> ahead = std::make_unique_for_overwrite<std::byte[]>(kBuffer);
    std::string names;
    std::vector<size_t> nameEnds;

    ~Impl() { close(); }

    void close()
    {
        if (dir != INVALID_HANDLE_VALUE)
            CloseHandle(dir);
        if (find != INVALID_HANDLE_VALUE)
            FindClose(find);
        dir = find = INVALID_HANDLE_VALUE;
    }

    // False at the end of the directory or on failure, which sets `status`.
    bool read(std::byte *buffer, Status &status) const
    {
        if (GetFileInformationByHandleEx(dir, kind, buffer, kBuffer))
            return true;
        const DWORD error = GetLastError();
        status = error == ERROR_NO_MORE_FILES ? Status{} : osStatus(error);
        return false;
    }

    bool startFind(Status &status)
    {
        find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &findData, FindExSearchNameMatch,
                                nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (find != INVALID_HANDLE_VALUE)
            return true;
        const DWORD error = GetLastError();
        // The root of an empty drive has no "." entry, so nothing matches there.
        status = error == ERROR_FILE_NOT_FOUND ? Status{} : osStatus(error);
        return false;
    }

    void add(std::vector<RawDirEntry> &batch, std::u16string_view name, const RawDirEntry &e)
    {
        if (isDots(name))
            return;
        batch.push_back(e);
        appendWtf8(names, name);
        nameEnds.push_back(names.size());
    }

    bool readFirst(std::byte *buffer, Status &status)
    {
        kind = oldSystem ? MaximumFileInfoByHandleClass : kFast;
        if (read(buffer, status))
            return true;
        if (status) // an empty folder
            return false;
        kind = FileIdBothDirectoryRestartInfo; // whatever the refused request left behind
        status = {};
        const bool have = read(buffer, status);
        kind = kCompatible;
        return have;
    }

    static DWORD tagOf(const FILE_ID_EXTD_DIR_INFO &info) { return info.ReparsePointTag; }
    static DWORD tagOf(const FILE_ID_BOTH_DIR_INFO &info) { return info.EaSize; } // for reparse points
    static uint64_t idOf(const FILE_ID_BOTH_DIR_INFO &info) { return static_cast<uint64_t>(info.FileId.QuadPart); }
    static uint64_t idOf(const FILE_ID_EXTD_DIR_INFO &info)
    {
        uint64_t half[2];
        static_assert(sizeof half == sizeof info.FileId);
        std::memcpy(half, &info.FileId, sizeof half);
        return half[1] ? half[0] ^ mixBits(half[1]) : half[0]; // ReFS alone uses the upper half
    }

    template <typename Info>
    void parse(std::vector<RawDirEntry> &batch)
    {
        for (const std::byte *at = current.get();;) {
            Info info;
            std::memcpy(&info, at, offsetof(Info, FileName));
            RawDirEntry e;
            e.attrs = toAttrs(info.FileAttributes);
            if ((e.attrs & kReparse) && !isLinkTag(tagOf(info)))
                e.attrs &= static_cast<uint16_t>(~kReparse);
            if (!(e.attrs & kDir)) {
                e.size = static_cast<uint64_t>(info.EndOfFile.QuadPart);
                e.allocated = static_cast<uint64_t>(info.AllocationSize.QuadPart);
            }
            e.fileId = idOf(info);
            e.mtimeMs = fileTimeToMs(info.LastWriteTime.QuadPart);
            e.ctimeMs = fileTimeToMs(info.CreationTime.QuadPart);
            add(batch,
                {reinterpret_cast<const char16_t *>(at + offsetof(Info, FileName)),
                 info.FileNameLength / sizeof(char16_t)},
                e);
            if (!info.NextEntryOffset)
                return;
            at += info.NextEntryOffset;
        }
    }

    Status nextFind(std::vector<RawDirEntry> &batch, bool &end)
    {
        for (int i = 0; i < 4096; ++i) {
            RawDirEntry e;
            e.attrs = toAttrs(findData.dwFileAttributes);
            if ((e.attrs & kReparse) && !isLinkTag(findData.dwReserved0))
                e.attrs &= static_cast<uint16_t>(~kReparse);
            if (!(e.attrs & kDir)) {
                e.size = (uint64_t(findData.nFileSizeHigh) << 32) | findData.nFileSizeLow;
                e.allocated = e.size;
            }
            e.mtimeMs = fileTimeToMs(findData.ftLastWriteTime);
            e.ctimeMs = fileTimeToMs(findData.ftCreationTime);
            add(batch, reinterpret_cast<const char16_t *>(findData.cFileName), e);
            if (!FindNextFileW(find, &findData)) {
                const DWORD error = GetLastError();
                end = true;
                return error == ERROR_NO_MORE_FILES ? Status{} : osStatus(error);
            }
        }
        return {};
    }

    void resolveNames(std::vector<RawDirEntry> &batch) const
    {
        size_t begin = 0;
        for (size_t i = 0; i < batch.size(); ++i) {
            batch[i].name = std::string_view(names).substr(begin, nameEnds[i] - begin);
            begin = nameEnds[i];
        }
    }
};

// Directory queries already return every file's metadata, so no helpers are needed.
DirReader::DirReader(unsigned, bool oldSystem) : d_(std::make_unique<Impl>())
{
    d_->oldSystem = oldSystem;
}
DirReader::~DirReader() = default;

Status DirReader::open(const std::string &path)
{
    Impl &d = *d_;
    d.close();
    d.first = true;
    d.aheadValid = false;
    d.aheadStatus = {};
    const std::wstring wide = widePath(path);
    d.remote = wide.starts_with(L"\\\\?\\UNC\\");
    d.pattern = wide;
    if (d.pattern.empty() || d.pattern.back() != L'\\')
        d.pattern.push_back(L'\\');
    d.pattern.push_back(L'*');

    d.dir = CreateFileW(wide.c_str(), FILE_LIST_DIRECTORY | SYNCHRONIZE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (d.dir == INVALID_HANDLE_VALUE)
        return lastOsStatus();
    BY_HANDLE_FILE_INFORMATION info;
    if (GetFileInformationByHandle(d.dir, &info)
        && !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return osStatus(ERROR_DIRECTORY);
    return {};
}

Status DirReader::next(std::vector<RawDirEntry> &batch, bool &end)
{
    Impl &d = *d_;
    batch.clear();
    d.names.clear();
    d.nameEnds.clear();
    end = false;
    Status status;

    if (d.find == INVALID_HANDLE_VALUE) {
        bool have = false;
        if (d.aheadValid) {
            std::swap(d.current, d.ahead);
            have = true;
        } else {
            status = d.aheadStatus;
            have = status && (d.first ? d.readFirst(d.current.get(), status) : d.read(d.current.get(), status));
        }
        d.aheadValid = false;
        if (!have) {
            // Some redirectors do not implement this information class.
            const bool unsupported = d.first
                && (status.err == Err::Unsupported || status.os == ERROR_INVALID_PARAMETER
                    || status.os == ERROR_INVALID_LEVEL);
            d.first = false;
            status = unsupported ? Status{} : status;
            if (!unsupported || !d.startFind(status)) {
                end = true;
                return status;
            }
        } else {
            d.first = false;
            if (d.kind == Impl::kFast)
                d.parse<FILE_ID_EXTD_DIR_INFO>(batch);
            else
                d.parse<FILE_ID_BOTH_DIR_INFO>(batch);
            if (!d.remote) {
                d.aheadValid = d.read(d.ahead.get(), d.aheadStatus);
                if (!d.aheadValid) {
                    end = true;
                    status = d.aheadStatus;
                }
            }
            d.resolveNames(batch);
            return status;
        }
    }
    status = d.nextFind(batch, end);
    d.resolveNames(batch);
    return status;
}

} // namespace qtx

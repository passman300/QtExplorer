#include "ntfs/mftscan.h"

#include "core/os.h"

#include <windows.h>

#include <winioctl.h>

namespace qtx {

namespace {

// One overlapped handle, because reads on a synchronous one would queue up.
class Volume final : public VolumeSource {
public:
    explicit Volume(HANDLE handle) : handle_(handle) {}
    ~Volume() override { CloseHandle(handle_); }

    NtfsGeometry geometry() const override { return geometry_; }

    Status readGeometry()
    {
        NTFS_VOLUME_DATA_BUFFER v{};
        DWORD got = 0;
        OVERLAPPED io{};
        io.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!io.hEvent)
            return lastOsStatus();
        const BOOL ok = DeviceIoControl(handle_, FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &v, sizeof v,
                                        nullptr, &io);
        const Status status = finish(ok, io, got);
        CloseHandle(io.hEvent);
        if (!status)
            return status;
        if (got < sizeof v)
            return {Err::Unsupported, 0};
        geometry_.sectorBytes = v.BytesPerSector;
        geometry_.clusterBytes = v.BytesPerCluster;
        geometry_.recordBytes = v.BytesPerFileRecordSegment;
        geometry_.totalClusters = static_cast<uint64_t>(v.TotalClusters.QuadPart);
        geometry_.mftLcn = static_cast<uint64_t>(v.MftStartLcn.QuadPart);
        geometry_.mftValidBytes = static_cast<uint64_t>(v.MftValidDataLength.QuadPart);
        geometry_.serial = static_cast<uint64_t>(v.VolumeSerialNumber.QuadPart);
        return {};
    }

    Status read(uint64_t offset, std::span<std::byte> out) const override
    {
        OVERLAPPED io{};
        io.Offset = static_cast<DWORD>(offset);
        io.OffsetHigh = static_cast<DWORD>(offset >> 32);
        io.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!io.hEvent)
            return lastOsStatus();
        DWORD got = 0;
        const BOOL ok = ReadFile(handle_, out.data(), static_cast<DWORD>(out.size()), nullptr, &io);
        const Status status = finish(ok, io, got);
        CloseHandle(io.hEvent);
        if (status && got != out.size())
            return {Err::Io, 0};
        return status;
    }

private:
    Status finish(BOOL started, OVERLAPPED &io, DWORD &got) const
    {
        if (!started && GetLastError() != ERROR_IO_PENDING)
            return lastOsStatus();
        return GetOverlappedResult(handle_, &io, &got, TRUE) ? Status{} : lastOsStatus();
    }

    HANDLE handle_;
    NtfsGeometry geometry_;
};

} // namespace

std::unique_ptr<VolumeSource> openVolume(char driveLetter, Status &status)
{
    if (driveLetter < 'A' || driveLetter > 'Z') {
        status = {Err::NotFound, 0};
        return nullptr;
    }
    const wchar_t path[] = {L'\\', L'\\', L'.', L'\\', static_cast<wchar_t>(driveLetter), L':', 0};
    const HANDLE handle = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, FILE_FLAG_NO_BUFFERING | FILE_FLAG_OVERLAPPED, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        status = lastOsStatus();
        return nullptr;
    }
    auto volume = std::make_unique<Volume>(handle);
    status = volume->readGeometry();
    if (!status)
        return nullptr;
    return volume;
}

} // namespace qtx

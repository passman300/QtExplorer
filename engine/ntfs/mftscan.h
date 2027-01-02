#pragma once

#include "core/jobs.h"
#include "core/types.h"
#include "index/volumeindex.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>

namespace qtx {

struct NtfsGeometry {
    uint32_t sectorBytes = 512, clusterBytes = 4096, recordBytes = 1024;
    uint64_t totalClusters = 0;
    uint64_t mftLcn = 0;
    uint64_t mftValidBytes = 0; // what lies behind was never written
    uint64_t serial = 0;
};

// A volume that can be read. Tests put a synthetic image behind this.
class VolumeSource {
public:
    virtual ~VolumeSource() = default;
    virtual NtfsGeometry geometry() const = 0;
    // Called from several threads at once. Offset, size and buffer are sector aligned.
    virtual Status read(uint64_t offset, std::span<std::byte> out) const = 0;
};

// Opens a drive for reading only. Needs administrator rights. Null with a status on
// failure, and always Unsupported outside Windows.
std::unique_ptr<VolumeSource> openVolume(char driveLetter, Status &);

struct MftScanOptions {
    unsigned threads = 0;           // 0 = one per core, at most 8
    size_t chunkBytes = 4u << 20;   // per read; a power of two
};
struct MftScanStats {
    uint64_t records = 0, entries = 0;
    uint64_t torn = 0; // still being written after several attempts, so left out
};

unsigned mftScanThreads(const MftScanOptions &);
uint64_t mftRecordCount(const NtfsGeometry &);

// Reads and parses the whole MFT. emit(worker, entry) runs on the worker threads, one call
// at a time for each worker < mftScanThreads(). One entry per name: a file with hard links
// comes several times, and the root has an empty name. Builder accepts everything emitted.
// Seconds-old changes that NTFS has not written back yet are not seen.
Status scanMft(const VolumeSource &, const MftScanOptions &, const CancelToken &,
               const std::function<void(unsigned worker, const RawEntry &)> &emit,
               MftScanStats *stats = nullptr);

} // namespace qtx

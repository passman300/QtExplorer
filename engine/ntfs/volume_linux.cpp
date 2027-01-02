#include "ntfs/mftscan.h"

namespace qtx {

std::unique_ptr<VolumeSource> openVolume(char, Status &status)
{
    status = {Err::Unsupported, 0};
    return nullptr;
}

} // namespace qtx

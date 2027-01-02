#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

// Decoding of NTFS on-disk structures. Pure functions over untrusted bytes: nothing here
// reads outside the given span, whatever it contains.
namespace qtx {

inline constexpr uint64_t kMftRootRecord = 5;
inline constexpr uint64_t kMftFirstUserRecord = 16; // the ones before are NTFS's own, except the root

struct MftLink {
    uint64_t parentFrn;
    std::u16string_view name; // points into the record
};

struct MftRecord {
    uint64_t frn = 0;     // seq<<48|record
    uint64_t baseFrn = 0; // not 0: an extension record, which holds some attributes of that one
    bool isDir = false;
    bool hasList = false; // more attributes are in extension records
    bool hasInfo = false; // mtimeMs and winAttrs are valid
    bool hasSize = false;
    bool hasTag = false;
    bool torn = false; // parseMftRecord failed because the record was being written
    uint64_t size = 0, allocated = 0;
    int64_t mtimeMs = 0;
    uint32_t winAttrs = 0, reparseTag = 0;
    std::vector<MftLink> links; // every name of the file; DOS aliases are dropped
};

// Undoes the update sequence, which replaces the last two bytes of each 512-byte stripe.
// False, with the record unchanged, if the signature or a stripe is wrong (a torn write).
bool applyFixups(std::span<std::byte> rec);

// Applies the fixups in place. False for anything but a sound record that is in use.
// `rec` must be 2-byte aligned. Reusing `out` saves the allocation of its links.
bool parseMftRecord(std::span<std::byte> rec, uint64_t recordNo, MftRecord &out);

// The index attributes of a file. A reparse point only counts as a link if it is a
// symlink, a junction or has no known tag: the same rule as in the directory reader.
uint16_t mftAttrs(const MftRecord &);

struct MftExtent {
    static constexpr uint64_t kSparse = UINT64_MAX;
    uint64_t vcn, lcn, clusters; // lcn == kSparse: a hole
};
// Appends the runs of a mapping pairs array that begins at startVcn. False if malformed.
bool decodeRuns(std::span<const std::byte> bytes, uint64_t startVcn, std::vector<MftExtent> &out);

// Where the $DATA of a file is. For finding the MFT itself. `rec` has its fixups applied.
struct MftDataRuns {
    bool hasRuns = false; // unnamed, non-resident $DATA
    uint64_t startVcn = 0;
    uint64_t dataBytes = 0; // 0 unless startVcn is 0
    std::vector<MftExtent> runs;
    bool hasList = false;
    std::span<const std::byte> list;     // a resident $ATTRIBUTE_LIST, or
    std::vector<MftExtent> listRuns;     // where it is
    uint64_t listBytes = 0;
};
bool readDataRuns(std::span<const std::byte> rec, MftDataRuns &out);

struct MftListEntry {
    uint64_t startVcn, recordNo;
};
// The extents of the unnamed $DATA that an $ATTRIBUTE_LIST names, in its order.
bool readAttributeList(std::span<const std::byte> list, std::vector<MftListEntry> &out);

} // namespace qtx

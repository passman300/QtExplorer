#pragma once

#include "index/volumeindex_p.h"

#include <map>
#include <string>

namespace test {

struct Node {
    uint64_t size;
    int64_t mtimeMs;
    uint16_t attrs;
    bool operator==(const Node &) const = default;
};
std::ostream &operator<<(std::ostream &, const Node &);

// path -> node for everything live, without folder totals and alias marks.
std::map<std::string, Node> dump(const qtx::VolumeIndex &);
// Fails the running test if any structural invariant of the index is broken.
void checkInvariants(const qtx::VolumeIndex &);

} // namespace test

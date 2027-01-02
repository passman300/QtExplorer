#pragma once

#include "index/volumeindex.h"

#include <cstdint>
#include <random>
#include <string>

namespace bench {

// Same names for the same seed on every platform: no std distributions are used.
class NameSource {
public:
    explicit NameSource(uint64_t seed) : random_(seed) {}
    std::string file();
    std::string folder();
    uint64_t number(uint64_t below) { return random_() % below; }

private:
    std::mt19937_64 random_;
};

// Creates `folders` subfolders with filesEach files, or a flat folder if folders is 0.
bool makeTree(const std::string &dir, uint64_t folders, uint64_t filesEach);
// Returns a folder of that shape under the temp directory, creating it once.
std::string cachedTree(uint64_t folders, uint64_t filesEach);

// A synthetic volume of `entries` names, one folder for every 12 of them.
qtx::IndexPtr makeIndex(uint32_t entries);
inline constexpr uint64_t kIndexRoot = 1, kEntriesPerFolder = 12;
inline constexpr uint64_t folderId(uint32_t n) { return kIndexRoot + 1 + n * kEntriesPerFolder; }

} // namespace bench

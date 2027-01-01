#pragma once

#include "core/jobs.h"
#include "index/volumeindex.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace qtx {

struct Query {
    std::string text = {};  // space separated terms, all must match the name
    std::string under = {}; // optional folder; empty = all volumes
    uint16_t mustAttrs = 0, notAttrs = 0;
    std::vector<std::string> exts = {}; // without the dot; files only
    uint64_t minSize = 0, maxSize = UINT64_MAX;
    int64_t minMtimeMs = INT64_MIN, maxMtimeMs = INT64_MAX;
    uint32_t limit = 500;
};

struct Hit {
    std::string path;
    uint32_t nameOff; // where the name starts in path
    uint64_t size;
    int64_t mtimeMs;
    uint16_t attrs;
    int32_t score; // higher is better
};

struct SearchResult {
    std::vector<Hit> hits; // best first
    uint64_t total = 0;    // all matches, also those beyond the limit
    double ms = 0;
};

// Finds nothing for a query without any term or filter. Empty when cancelled.
SearchResult search(std::span<const IndexPtr>, const Query &, Jobs &, const CancelToken &);

} // namespace qtx

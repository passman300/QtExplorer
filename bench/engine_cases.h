#pragma once

#include "report.h"

#include <cstdint>
#include <string>

namespace bench {

struct Options {
    std::string path;      // an existing folder instead of the generated one
    uint64_t files = 0;    // 0 = the case's own default
    uint64_t folders = 2000;
    unsigned runs = 10;
};

uint64_t pageFaults(); // of this process so far; 0 where it is not counted

bool listCase(const Options &, Report &);
bool sortCase(const Options &, Report &);
bool scanCase(const Options &, Report &);
bool searchCase(const Options &, Report &);
bool applyCase(const Options &, Report &);
bool cacheCase(const Options &, Report &);
#ifdef _WIN32
bool floorCase(const Options &, Report &); // the cost of the system calls alone
bool mftCase(const Options &, Report &); // a real drive; shows the permission prompt
#endif

} // namespace bench

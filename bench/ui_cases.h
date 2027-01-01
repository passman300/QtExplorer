#pragma once

#include "engine_cases.h"

namespace bench {

// These run the qtx_uibench program beside qtx_bench, so that qtx_bench needs no Qt.
std::string ownPath(); // of this program

bool paintCase(const Options &, Report &);
bool startCase(const Options &, Report &);

} // namespace bench

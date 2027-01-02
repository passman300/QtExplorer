#pragma once

#include <cstddef>
#include <cstdint>

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#define QTX_SSE2 1
#else
#define QTX_SSE2 0
#endif

#pragma once

#include "core/types.h"

#include <chrono>
#include <cstddef>
#include <span>

namespace qtx {

// A byte stream to one peer: a named pipe, or memory in tests. Used by one thread at a
// time. Destroying it hangs up.
class Transport {
public:
    virtual ~Transport() = default;
    // Waits for at least one byte. Ok with got == 0: nothing came in time. HelperLost:
    // the peer is gone and everything it sent has been read.
    virtual Status read(std::span<std::byte> out, size_t &got, std::chrono::milliseconds timeout) = 0;
    // All of it, or a failure after which the stream is useless.
    virtual Status write(std::span<const std::byte> bytes, std::chrono::milliseconds timeout) = 0;
};

} // namespace qtx

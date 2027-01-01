#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

namespace qtx {

inline uint64_t mixBits(uint64_t x)
{
    x ^= x >> 32;
    x *= 0xd6e8feb86659fd93ULL;
    x ^= x >> 32;
    x *= 0xd6e8feb86659fd93ULL;
    return x ^ (x >> 32);
}

inline uint64_t hashBytes(std::string_view text)
{
    uint64_t h = 0x9E3779B97F4A7C15ULL ^ text.size();
    size_t i = 0;
    for (; i + 8 <= text.size(); i += 8) {
        uint64_t word;
        std::memcpy(&word, text.data() + i, 8);
        h = mixBits(h ^ word);
    }
    uint64_t tail = 0;
    if (i < text.size())
        std::memcpy(&tail, text.data() + i, text.size() - i);
    return mixBits(h ^ tail);
}

// Open addressing set of 32-bit values whose keys live elsewhere. Sized once.
class LookupTable {
public:
    static constexpr uint32_t kNone = UINT32_MAX;

    explicit LookupTable(size_t count) : slots_(std::bit_ceil(count * 2 + 1), Slot{0, kNone}) {}

    void insert(uint64_t hash, uint32_t value)
    {
        size_t i = hash & (slots_.size() - 1);
        while (slots_[i].value != kNone)
            i = (i + 1) & (slots_.size() - 1);
        slots_[i] = {static_cast<uint32_t>(hash >> 32), value};
    }

    // The first inserted value for which equal(value) holds, or kNone.
    template <typename Equal>
    uint32_t find(uint64_t hash, Equal equal) const
    {
        for (size_t i = hash & (slots_.size() - 1); slots_[i].value != kNone;
             i = (i + 1) & (slots_.size() - 1)) {
            if (slots_[i].tag == static_cast<uint32_t>(hash >> 32) && equal(slots_[i].value))
                return slots_[i].value;
        }
        return kNone;
    }

private:
    struct Slot {
        uint32_t tag, value;
    };
    std::vector<Slot> slots_;
};

} // namespace qtx

#include "frames.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace compare {

Cells makeCells(const uint8_t *bgra, int width, int height, int stride)
{
    Cells out;
    out.width = width / kCell;
    out.height = height / kCell;
    out.cell.reserve(size_t(out.width) * size_t(out.height));
    for (int cy = 0; cy < out.height; ++cy) {
        for (int cx = 0; cx < out.width; ++cx) {
            uint32_t hash = 2166136261u;
            uint8_t low[3] = {255, 255, 255}, high[3] = {0, 0, 0};
            for (int y = 0; y < kCell; ++y) {
                const uint8_t *p = bgra + (cy * kCell + y) * ptrdiff_t(stride) + cx * kCell * 4;
                for (int x = 0; x < kCell; ++x, p += 4) {
                    for (int c = 0; c < 3; ++c) {
                        low[c] = std::min(low[c], p[c]);
                        high[c] = std::max(high[c], p[c]);
                        hash = (hash ^ p[c]) * 16777619u;
                    }
                }
            }
            const bool drawn = high[0] - low[0] > 24 || high[1] - low[1] > 24 || high[2] - low[2] > 24;
            out.cell.push_back((hash & ~1u) | uint32_t(drawn));
        }
    }
    return out;
}

uint32_t changedPixels(const uint8_t *a, const uint8_t *b, int width, int height, int strideA, int strideB)
{
    uint32_t n = 0;
    for (int y = 0; y < height; ++y, a += strideA, b += strideB) {
        if (std::memcmp(a, b, size_t(width) * 4) == 0)
            continue;
        for (int x = 0; x < width * 4; x += 4)
            n += std::abs(a[x] - b[x]) > 8 || std::abs(a[x + 1] - b[x + 1]) > 8 || std::abs(a[x + 2] - b[x + 2]) > 8;
    }
    return n;
}

void SettleDetector::frame(double ms, uint32_t changed)
{
    if (changed < rule_.minPixels)
        return;
    last_ = std::max(last_, ms);
    settled_ = false;
}

void SettleDetector::tick(double ms, bool busy)
{
    if (busy)
        lastBusy_ = ms;
    if (last_ < 0 || settled_)
        return;
    if (ms - last_ >= rule_.quietMs && (lastBusy_ < 0 || ms - lastBusy_ >= rule_.quietMs)) {
        settled_ = true;
        stillBusy_ = false;
    } else if (ms - last_ >= rule_.busyMs) {
        settled_ = stillBusy_ = true;
    }
}

std::optional<double> firstContent(const std::vector<Frame> &frames, const Cells &empty)
{
    if (frames.empty() || !frames.back().cells.sameSize(empty))
        return {};
    const Cells &last = frames.back().cells;
    std::vector<size_t> files, plain;
    for (size_t i = 0; i < last.cell.size(); ++i) {
        if ((last.cell[i] & 1) && last.cell[i] != empty.cell[i])
            files.push_back(i);
        else if (!(last.cell[i] & 1) && last.cell[i] == empty.cell[i])
            plain.push_back(i);
    }
    if (files.size() < 20)
        return {};
    for (const Frame &f : frames) {
        if (!f.cells.sameSize(last))
            continue;
        // While Windows fades the window in, what lies behind shines through. The plain parts
        // have to have their final colour before anything in it counts.
        const auto there = std::ranges::count_if(plain, [&](size_t i) { return f.cells.cell[i] == last.cell[i]; });
        if (size_t(there) * 10 < plain.size() * 8)
            continue;
        const auto drawn = std::ranges::count_if(files, [&](size_t i) { return (f.cells.cell[i] & 1) && f.cells.cell[i] != empty.cell[i]; });
        if (size_t(drawn) * 5 >= files.size())
            return f.ms;
    }
    return {};
}

std::optional<double> mostlyDone(const std::vector<Frame> &frames)
{
    std::optional<double> at;
    for (size_t n = frames.size(); n-- > 0;) {
        const Cells &c = frames[n].cells, &last = frames.back().cells;
        if (!c.sameSize(last))
            break;
        size_t other = 0;
        for (size_t i = 0; i < c.cell.size(); ++i)
            other += c.cell[i] != last.cell[i];
        if (other * 50 > c.cell.size())
            break;
        at = frames[n].ms;
    }
    return at;
}

} // namespace compare

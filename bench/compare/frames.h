#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace compare {

// What is seen of a window: the picture is cut into cells of 8 x 8 pixels, counted from the
// window's own corner, and each cell becomes one number. Bit 0 says that the cell is not one
// plain colour, so that something is drawn there.
constexpr int kCell = 8;
struct Cells {
    int width = 0, height = 0; // in cells
    std::vector<uint32_t> cell;
    bool sameSize(const Cells &o) const { return width == o.width && height == o.height; }
};
Cells makeCells(const uint8_t *bgra, int width, int height, int stride);
// Pixels that differ visibly between two pictures of one size.
uint32_t changedPixels(const uint8_t *a, const uint8_t *b, int width, int height, int strideA, int strideB);

struct Frame {
    double ms = 0;        // since the start
    uint32_t changed = 0; // pixels
    Cells cells;
};

// Decides while frames arrive that an app has finished.
// It has when nothing visible happened for `quietMs` and the app is not computing either: a
// pause in which it still reads the folder is no end. An app that computes on and on without
// showing anything new, such as one that indexes the drive, counts as finished after `busyMs`.
class SettleDetector {
public:
    struct Rule {
        uint32_t minPixels = 120; // less is a blinking cursor
        double quietMs = 1500, busyMs = 8000;
    };
    explicit SettleDetector(Rule rule) : rule_(rule) {}
    void frame(double ms, uint32_t changedPixels);
    // Call regularly. `busy`: the app used a noticeable part of a processor since the last call.
    void tick(double ms, bool busy);
    bool settled() const { return settled_; }
    bool wasBusy() const { return settled_ && stillBusy_; }
    bool anything() const { return last_ >= 0; }
    double at() const { return last_; } // the last visible change

private:
    Rule rule_;
    double last_ = -1, lastBusy_ = -1;
    bool settled_ = false, stillBusy_ = false;
};

// When the files became visible: the first frame that has at least a fifth of what the
// finished window shows in addition to the same window with an empty folder. Empty if the
// sizes differ or the two hardly differ.
std::optional<double> firstContent(const std::vector<Frame> &frames, const Cells &emptyFolder);

// From when on at least 98 % of the cells stayed as they are at the end. Not held up by a
// counter in a corner, as the last change is. Empty without frames.
std::optional<double> mostlyDone(const std::vector<Frame> &frames);

} // namespace compare

#pragma once

#include <utility>
#include <vector>

// A set of positions stored as sorted, disjoint [begin, end) ranges. Selecting a million
// items costs the same as selecting one.
class IndexRanges {
public:
    using Range = std::pair<int, int>;

    bool contains(int index) const;
    int count() const { return count_; }
    bool isEmpty() const { return count_ == 0; }
    const std::vector<Range> &ranges() const { return ranges_; }

    void clear();
    void add(int begin, int end);
    void remove(int begin, int end);
    void toggle(int index) { contains(index) ? remove(index, index + 1) : add(index, index + 1); }

    template <typename F>
    void forEach(F &&f) const
    {
        for (const auto &[begin, end] : ranges_) {
            for (int i = begin; i < end; ++i)
                f(i);
        }
    }
    bool operator==(const IndexRanges &) const = default;

private:
    std::vector<Range> ranges_;
    int count_ = 0;
};

#include "view/ranges.h"

#include <algorithm>

bool IndexRanges::contains(int index) const
{
    const auto after = std::ranges::upper_bound(ranges_, index, {}, &Range::first);
    return after != ranges_.begin() && index < std::prev(after)->second;
}

void IndexRanges::clear()
{
    ranges_.clear();
    count_ = 0;
}

void IndexRanges::add(int begin, int end)
{
    if (begin >= end)
        return;
    if (ranges_.empty() || ranges_.back().second < begin) { // the usual case: in ascending order
        ranges_.emplace_back(begin, end);
        count_ += end - begin;
        return;
    }
    // Everything that touches the new range is merged into it.
    const auto first = std::ranges::lower_bound(ranges_, begin, {}, &Range::second);
    auto last = first;
    for (; last != ranges_.end() && last->first <= end; ++last) {
        begin = std::min(begin, last->first);
        end = std::max(end, last->second);
        count_ -= last->second - last->first;
    }
    count_ += end - begin;
    if (first == last) {
        ranges_.insert(first, {begin, end});
    } else {
        *first = {begin, end};
        ranges_.erase(first + 1, last);
    }
}

void IndexRanges::remove(int begin, int end)
{
    if (begin >= end)
        return;
    const auto first = std::ranges::upper_bound(ranges_, begin, {}, &Range::second);
    auto last = first;
    std::vector<Range> rest; // at most two pieces
    for (; last != ranges_.end() && last->first < end; ++last) {
        count_ -= last->second - last->first;
        if (last->first < begin)
            rest.emplace_back(last->first, begin);
        if (last->second > end)
            rest.emplace_back(end, last->second);
    }
    for (const Range &r : rest)
        count_ += r.second - r.first;
    ranges_.insert(ranges_.erase(first, last), rest.begin(), rest.end());
}

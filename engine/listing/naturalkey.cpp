#include "listing/dirview.h"

namespace qtx {

// Folded text with every digit run replaced by '0', its length and its digits
// without leading zeros, so that a plain byte comparison orders numbers by value.
// When that loses information (case, leading zeros) the original name follows a
// NUL, which keeps the order total and the keys of distinct names distinct.
void appendNaturalKey(std::string &out, std::string_view name)
{
    bool lossy = false;
    const size_t n = name.size();
    for (size_t i = 0; i < n;) {
        const auto c = static_cast<unsigned char>(name[i]);
        if (c >= '0' && c <= '9') {
            size_t end = i;
            while (end < n && name[end] >= '0' && name[end] <= '9')
                ++end;
            size_t begin = i;
            while (begin < end && name[begin] == '0')
                ++begin;
            lossy |= begin != i;
            out.push_back('0');
            size_t length = end - begin;
            for (; length >= 255; length -= 255)
                out.push_back('\xff');
            out.push_back(static_cast<char>(length));
            out.append(name, begin, end - begin);
            i = end;
        } else if (c < 0x80) {
            const bool upper = c >= 'A' && c <= 'Z';
            lossy |= upper;
            out.push_back(static_cast<char>(upper ? c + 32 : c));
            ++i;
        } else {
            size_t end = i;
            while (end < n && static_cast<unsigned char>(name[end]) >= 0x80)
                ++end;
            const std::string_view run = name.substr(i, end - i);
            const size_t start = out.size();
            appendFolded(out, run);
            lossy |= std::string_view(out).substr(start) != run;
            i = end;
        }
    }
    if (lossy) {
        out.push_back('\0');
        out.append(name);
    }
}

std::string naturalKey(std::string_view name)
{
    std::string out;
    out.reserve(name.size() * 2 + 8);
    appendNaturalKey(out, name);
    return out;
}

} // namespace qtx

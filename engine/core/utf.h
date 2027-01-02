#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace qtx {

// Decodes one code point at `pos` and advances it. Bytes that are not valid
// WTF-8 decode as 0xDC00 + byte, consuming one byte, so nothing is ever lost.
char32_t decodeWtf8(std::string_view text, size_t &pos);
void appendWtf8(std::string &out, char32_t cp);

void appendWtf8(std::string &out, std::u16string_view text);
std::string toWtf8(std::u16string_view text);
std::u16string toUtf16(std::string_view text);

// Simple 1:1 code point case fold. Non-ASCII letters never fold to ASCII, so an
// ASCII-only comparison of the original bytes finds the same matches.
std::string foldCase(std::string_view text);
void appendFolded(std::string &out, std::string_view text);

} // namespace qtx

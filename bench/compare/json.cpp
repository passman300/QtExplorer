#include "json.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace compare {

const Json *Json::get(const std::string &key) const
{
    const auto it = members.find(key);
    return it == members.end() ? nullptr : &it->second;
}
std::string Json::str(const std::string &key, std::string fallback) const
{
    const Json *v = get(key);
    return v && v->type == String ? v->text : fallback;
}
bool Json::isTrue(const std::string &key) const
{
    const Json *v = get(key);
    return v && v->type == Bool && v->flag;
}
std::vector<std::string> Json::list(const std::string &key) const
{
    std::vector<std::string> out;
    if (const Json *v = get(key); v && v->type == Array) {
        for (const Json &item : v->items) {
            if (item.type == String)
                out.push_back(item.text);
        }
    }
    return out;
}

namespace {

class Parser {
public:
    explicit Parser(std::string_view text) : s_(text) {}

    bool document(Json &out)
    {
        if (!value(out, 0))
            return false;
        space();
        return at_ == s_.size() || fail("something follows the end");
    }
    std::string error() const
    {
        return "line " + std::to_string(1 + std::count(s_.begin(), s_.begin() + std::ptrdiff_t(std::min(at_, s_.size())), '\n')) + ": " + error_;
    }

private:
    bool fail(const char *what)
    {
        if (error_.empty())
            error_ = what;
        return false;
    }
    void space()
    {
        for (; at_ < s_.size(); ++at_) {
            if (s_.substr(at_, 2) == "//")
                at_ = std::min(s_.find('\n', at_), s_.size() - 1);
            else if (std::string_view(" \t\r\n").find(s_[at_]) == std::string_view::npos)
                return;
        }
    }
    bool take(char c)
    {
        space();
        if (at_ < s_.size() && s_[at_] == c)
            return ++at_, true;
        return false;
    }
    bool word(std::string_view w) { return s_.substr(at_, w.size()) == w ? (at_ += w.size(), true) : false; }

    bool value(Json &out, int depth)
    {
        if (depth > 50)
            return fail("too deep");
        space();
        if (at_ >= s_.size())
            return fail("ends too early");
        if (s_[at_] == '"')
            return out.type = Json::String, string(out.text);
        if (take('{')) {
            out.type = Json::Object;
            if (take('}'))
                return true;
            do {
                std::string key;
                space();
                if (!string(key) || !(take(':') || fail("a colon is missing")) || !value(out.members[key], depth + 1))
                    return false;
            } while (take(','));
            return take('}') || fail("a comma or } is missing");
        }
        if (take('[')) {
            out.type = Json::Array;
            if (take(']'))
                return true;
            do {
                if (!value(out.items.emplace_back(), depth + 1))
                    return false;
            } while (take(','));
            return take(']') || fail("a comma or ] is missing");
        }
        if (word("true"))
            return out.type = Json::Bool, out.flag = true;
        if (word("false"))
            return out.type = Json::Bool, true;
        if (word("null"))
            return true;
        size_t end = at_;
        while (end < s_.size() && std::string_view("+-.eE0123456789").find(s_[end]) != std::string_view::npos)
            ++end;
        const std::string digits(s_.substr(at_, end - at_));
        char *stop = nullptr;
        out.number = std::strtod(digits.c_str(), &stop);
        if (digits.empty() || *stop)
            return fail("not a value");
        out.type = Json::Number;
        at_ = end;
        return true;
    }

    bool string(std::string &out)
    {
        if (at_ >= s_.size() || s_[at_] != '"')
            return fail("a text in quotes is missing");
        for (++at_; at_ < s_.size(); ++at_) {
            char c = s_[at_];
            if (c == '"')
                return ++at_, true;
            if (c == '\n')
                break;
            if (c == '\\') {
                if (++at_ >= s_.size())
                    break;
                c = s_[at_];
                if (c == 'u') {
                    unsigned code = 0;
                    const std::string hex(s_.substr(at_ + 1, 4));
                    if (hex.size() != 4 || std::sscanf(hex.c_str(), "%4x", &code) != 1)
                        return fail("bad \\u");
                    at_ += 4;
                    if (code < 0x80) {
                        out += char(code);
                    } else if (code < 0x800) {
                        out += char(0xC0 | code >> 6);
                        out += char(0x80 | (code & 63));
                    } else {
                        out += char(0xE0 | code >> 12);
                        out += char(0x80 | (code >> 6 & 63));
                        out += char(0x80 | (code & 63));
                    }
                    continue;
                }
                const size_t i = std::string_view("nrtbf\"\\/").find(c);
                if (i == std::string_view::npos)
                    return fail("unknown \\ in a text; write \\\\ in Windows paths");
                c = "\n\r\t\b\f\"\\/"[i];
            }
            out += c;
        }
        return fail("a text has no end");
    }

    std::string_view s_;
    size_t at_ = 0;
    std::string error_;
};

} // namespace

bool parseJson(std::string_view text, Json &out, std::string &error)
{
    if (text.starts_with("\xEF\xBB\xBF")) // Notepad
        text.remove_prefix(3);
    out = {};
    Parser p(text);
    if (p.document(out))
        return true;
    error = p.error();
    return false;
}

std::string quoted(std::string_view text)
{
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 32) {
            char buffer[8];
            std::snprintf(buffer, sizeof buffer, "\\u%04x", c);
            out += buffer;
        } else {
            out += c;
        }
    }
    return out + '"';
}

} // namespace compare

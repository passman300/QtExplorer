#pragma once

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace compare {

// As much JSON as the settings file and the results need.
struct Json {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool flag = false;
    double number = 0;
    std::string text;
    std::vector<Json> items;
    std::map<std::string, Json> members;

    const Json *get(const std::string &key) const;
    std::string str(const std::string &key, std::string fallback = {}) const;
    bool isTrue(const std::string &key) const;
    std::vector<std::string> list(const std::string &key) const; // strings only
};

// Comments from // to the end of the line are allowed. False sets `error`, with the line.
bool parseJson(std::string_view text, Json &out, std::string &error);
std::string quoted(std::string_view text); // as a JSON string

} // namespace compare

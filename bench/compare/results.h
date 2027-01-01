#pragma once

#include "json.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace compare {

struct App {
    std::string id, name, home, note;
    bool explorer = false;            // File Explorer lives in the process of the desktop
    std::string path;                 // given by hand
    std::vector<std::string> find;    // patterns with * and %VARIABLES%, or a bare program name
    std::vector<std::string> args;    // {folder} is replaced
    std::vector<std::string> quit;    // arguments that end a copy that stays in the background
};
// Reads apps.json. False with a sentence in `error` that says what to correct.
bool readApps(const std::string &text, std::vector<App> &out, std::string &error);

struct Step {
    int round = 0; // 0 is the first time in this session
    std::string app, test;
};
// Round 0 is the first start of each app, with the first test. Then `rounds` times every app
// with every test, in a new random order each time.
std::vector<Step> makePlan(const std::vector<std::string> &apps, const std::vector<std::string> &tests, int rounds, uint32_t seed);

struct Run {
    std::string app, test;
    int round = 0;
    std::map<std::string, double> values;
    std::string problem; // why this run does not count; its values are then not used
    std::string note;
};

struct Metric {
    const char *test, *key, *title, *unit, *explain;
};
const std::vector<Metric> &metrics(); // all of them; less is better in each

struct Summary {
    int count = 0;   // repeated runs that count
    double median = 0, low = 0, high = 0;
    bool hasFirst = false;
    double first = 0; // round 0, never part of the median
    int tried = 0;
    std::vector<std::string> problems; // one for each run that does not count
};
double median(std::vector<double> v);
Summary summarise(const std::vector<Run> &runs, const std::string &app, const std::string &test, const std::string &key);

struct Report {
    std::vector<std::pair<std::string, std::string>> machine; // label, value
    struct Entry {
        std::string id, name, version, path, sha256, state; // state: why it was not measured
    };
    std::vector<Entry> apps;
    std::vector<Run> runs;
    std::map<std::string, std::string> titles; // of tests
    std::vector<std::string> doubts;           // of this session
    struct Picture {
        std::string title, png;
    };
    std::vector<Picture> pictures;
};
// Who is ahead, or that the ranges overlap, or that nothing can be said.
std::string verdict(const Report &, const Metric &);
std::string asText(const Report &);
std::string asCsv(const Report &);
std::string asJson(const Report &);
std::string asHtml(const Report &);
std::string base64(const std::string &bytes);

} // namespace compare

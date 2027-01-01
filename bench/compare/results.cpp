#include "results.h"

#include <algorithm>
#include <cstdio>
#include <random>
#include <set>

namespace compare {

bool readApps(const std::string &text, std::vector<App> &out, std::string &error)
{
    Json root;
    if (!parseJson(text, root, error))
        return false;
    const Json *apps = root.get("apps");
    if (!apps || apps->type != Json::Array || apps->items.empty())
        return error = "there is no list \"apps\"", false;
    std::set<std::string> ids;
    for (const Json &j : apps->items) {
        App a;
        a.id = j.str("id");
        a.name = j.str("name", a.id);
        a.home = j.str("home");
        a.note = j.str("note");
        a.explorer = j.str("kind") == "explorer";
        a.path = j.str("path");
        a.find = j.list("find");
        a.args = j.list("args");
        a.quit = j.list("quit");
        if (a.id.empty() || !ids.insert(a.id).second)
            return error = "each app needs an \"id\" of its own", false;
        if (std::ranges::none_of(a.args, [](const std::string &s) { return s.find("{folder}") != std::string::npos; }))
            return error = a.id + ": \"args\" has to contain {folder}", false;
        out.push_back(std::move(a));
    }
    return true;
}

std::vector<Step> makePlan(const std::vector<std::string> &apps, const std::vector<std::string> &tests, int rounds, uint32_t seed)
{
    std::mt19937 random(seed);
    std::vector<Step> plan;
    for (int round = 0; round <= rounds; ++round) {
        std::vector<Step> steps;
        for (const std::string &test : tests) {
            if (round == 0 && test != tests.front())
                continue;
            for (const std::string &app : apps)
                steps.push_back({round, app, test});
        }
        for (size_t i = steps.size(); i > 1; --i) // std::shuffle differs between libraries
            std::swap(steps[i - 1], steps[random() % i]);
        plan.insert(plan.end(), steps.begin(), steps.end());
    }
    return plan;
}

const std::vector<Metric> &metrics()
{
    static const std::vector<Metric> all = {
        {"small", "window", "Start with a small folder: window", "ms", "From starting the program to its window on the screen."},
        {"small", "content", "Start with a small folder: files visible", "ms", "From starting the program to the first files."},
        {"small", "mostly", "Start with a small folder: 98 % finished", "ms", "From starting the program until 98 % of the window stayed as it is at the end. A counter in a corner does not hold this up."},
        {"small", "settled", "Start with a small folder: finished", "ms", "From starting the program to the last visible change."},
        {"medium", "content", "Start with a medium folder: files visible", "ms", "From starting the program to the first files."},
        {"medium", "mostly", "Start with a medium folder: 98 % finished", "ms", "From starting the program until 98 % of the window stayed as it is at the end. A counter in a corner does not hold this up."},
        {"medium", "settled", "Start with a medium folder: finished", "ms", "From starting the program to the last visible change."},
        {"large", "content", "Start with a large folder: files visible", "ms", "From starting the program to the first files."},
        {"large", "mostly", "Start with a large folder: 98 % finished", "ms", "From starting the program until 98 % of the window stayed as it is at the end. A counter in a corner does not hold this up."},
        {"large", "settled", "Start with a large folder: finished", "ms", "From starting the program to the last visible change."},
        {"running", "mostly", "Open a medium folder while the app is already open: 98 % finished", "ms", "From starting the program a second time until 98 % of the window stayed as it is at the end. A counter in a corner does not hold this up."},
        {"running", "settled", "Open a medium folder while the app is already open: finished", "ms", "From starting the program a second time to the last visible change. The fairest test against File Explorer, which always runs."},
        {"large", "memory", "Memory with the large folder open", "MB", "Private working set of all processes the app started. For File Explorer, whose process also runs the desktop, only the increase."},
        {"large", "cpu", "Processor time to open the large folder", "s", "Added up over all cores, until it counted as finished."},
        {"large", "idle", "Processor use when idle", "%", "Of one core, over the five seconds after it finished."},
        {"copy", "done", "Copy small files", "ms", "From Ctrl+V until every file is there with its full size."},
        {"delete", "done", "Delete files to the Recycle Bin", "ms", "From the Delete key until the folder is empty."},
    };
    return all;
}

double median(std::vector<double> v)
{
    if (v.empty())
        return 0;
    std::ranges::sort(v);
    return (v[(v.size() - 1) / 2] + v[v.size() / 2]) / 2;
}

Summary summarise(const std::vector<Run> &runs, const std::string &app, const std::string &test, const std::string &key)
{
    Summary s;
    std::vector<double> warm;
    for (const Run &r : runs) {
        if (r.app != app || r.test != test)
            continue;
        ++s.tried;
        if (!r.problem.empty()) {
            s.problems.push_back(r.problem);
            continue;
        }
        const auto v = r.values.find(key);
        if (v == r.values.end()) {
            s.problems.push_back("not measurable");
        } else if (r.round == 0) {
            s.hasFirst = true;
            s.first = v->second;
        } else {
            warm.push_back(v->second);
        }
    }
    if (!warm.empty()) {
        s.count = int(warm.size());
        s.median = median(warm);
        s.low = std::ranges::min(warm);
        s.high = std::ranges::max(warm);
    }
    return s;
}

namespace {

std::string number(double v, const std::string &unit)
{
    char buffer[64];
    std::snprintf(buffer, sizeof buffer, unit == "ms" || v >= 100 ? "%.0f" : v >= 10 ? "%.1f" : "%.2f", v);
    return buffer;
}

struct Line {
    const Report::Entry *app;
    Summary s;
};
// Best first; apps without a number at the end.
std::vector<Line> lines(const Report &r, const Metric &m)
{
    std::vector<Line> out;
    for (const Report::Entry &a : r.apps) {
        if (a.state.empty())
            out.push_back({&a, summarise(r.runs, a.id, m.test, m.key)});
    }
    std::erase_if(out, [](const Line &l) { return l.s.tried == 0; });
    std::ranges::stable_sort(out, [](const Line &a, const Line &b) {
        return a.s.count == 0 || b.s.count == 0 ? a.s.count > b.s.count : a.s.median < b.s.median;
    });
    return out;
}

std::string problemText(const Summary &s)
{
    std::map<std::string, int> counted;
    for (const std::string &p : s.problems)
        ++counted[p];
    std::string out;
    for (const auto &[text, n] : counted)
        out += (out.empty() ? "" : "; ") + std::to_string(n) + " of " + std::to_string(s.tried) + " runs: " + text;
    return out;
}

std::string titleOf(const Report &r, const Metric &m)
{
    const auto it = r.titles.find(m.test);
    return std::string(m.title) + (it == r.titles.end() ? "" : " (" + it->second + ")");
}

std::string escaped(const std::string &text)
{
    std::string out;
    for (const char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out += c;
        }
    }
    return out;
}

std::string csvField(const std::string &text)
{
    std::string out = "\"";
    for (const char c : text)
        out += c == '"' ? std::string("\"\"") : std::string(1, c);
    return out + '"';
}

} // namespace

std::string verdict(const Report &r, const Metric &m)
{
    std::vector<Line> all = lines(r, m);
    std::erase_if(all, [](const Line &l) { return l.s.count == 0; });
    if (all.size() < 2)
        return "Nothing to compare.";
    const Line &best = all[0], &next = all[1];
    if (best.s.count < 3 || next.s.count < 3)
        return "Too few runs to name a winner.";
    if (best.s.high >= next.s.low)
        return "No clear winner: the runs of " + best.app->name + " and " + next.app->name + " overlap.";
    return best.app->name + " is ahead, by " + number(next.s.median - best.s.median, m.unit) + " " + m.unit + " to " + next.app->name + ".";
}

std::string asText(const Report &r)
{
    std::string out;
    char buffer[256];
    for (const Metric &m : metrics()) {
        const std::vector<Line> all = lines(r, m);
        if (all.empty())
            continue;
        out += "\n" + titleOf(r, m) + ", " + m.unit + "\n";
        std::snprintf(buffer, sizeof buffer, "  %-24s %9s %9s %9s %9s %5s\n", "", "median", "lowest", "highest", "first", "runs");
        out += buffer;
        for (const Line &l : all) {
            const auto cell = [&](bool have, double v) { return have ? number(v, m.unit) : std::string("-"); };
            const bool have = l.s.count > 0;
            std::snprintf(buffer, sizeof buffer, "  %-24s %9s %9s %9s %9s %5d", l.app->name.c_str(), cell(have, l.s.median).c_str(),
                          cell(have, l.s.low).c_str(), cell(have, l.s.high).c_str(), cell(l.s.hasFirst, l.s.first).c_str(), l.s.count);
            out += buffer;
            out += (l.s.problems.empty() ? "" : "  " + problemText(l.s)) + "\n";
        }
        out += "  " + verdict(r, m) + "\n";
    }
    for (const Report::Entry &a : r.apps) {
        if (!a.state.empty())
            out += "\n" + a.name + " was not measured: " + a.state + "\n";
    }
    if (!r.doubts.empty())
        out += "\nWhat to keep in mind:\n";
    for (const std::string &d : r.doubts)
        out += "- " + d + "\n";
    return out;
}

std::string asCsv(const Report &r)
{
    std::string out = "app,test,round,metric,value,unit,problem,note\r\n";
    for (const Run &run : r.runs) {
        const std::string head = csvField(run.app) + "," + csvField(run.test) + "," + std::to_string(run.round) + ",";
        const std::string tail = "," + csvField(run.problem) + "," + csvField(run.note) + "\r\n";
        bool any = false;
        for (const Metric &m : metrics()) {
            const auto v = run.values.find(m.key);
            if (run.test != m.test || v == run.values.end())
                continue;
            char value[64];
            std::snprintf(value, sizeof value, "%.3f", v->second);
            out += head + csvField(m.key) + "," + value + "," + csvField(m.unit) + tail;
            any = true;
        }
        if (!any)
            out += head + "\"\",," + "\"\"" + tail;
    }
    return out;
}

std::string asJson(const Report &r)
{
    std::string out = "{\n\"machine\": {";
    const char *comma = "";
    for (const auto &[label, value] : r.machine) {
        out += comma + ("\n  " + quoted(label)) + ": " + quoted(value);
        comma = ",";
    }
    out += "\n},\n\"apps\": [";
    comma = "";
    for (const Report::Entry &a : r.apps) {
        out += comma + ("\n  {\"id\": " + quoted(a.id)) + ", \"name\": " + quoted(a.name) + ", \"version\": " + quoted(a.version)
            + ", \"path\": " + quoted(a.path) + ", \"sha256\": " + quoted(a.sha256) + ", \"notMeasured\": " + quoted(a.state) + "}";
        comma = ",";
    }
    out += "\n],\n\"runs\": [";
    comma = "";
    for (const Run &run : r.runs) {
        out += comma + ("\n  {\"app\": " + quoted(run.app)) + ", \"test\": " + quoted(run.test) + ", \"round\": " + std::to_string(run.round);
        for (const auto &[key, v] : run.values) {
            char value[64];
            std::snprintf(value, sizeof value, "%.3f", v);
            out += ", " + quoted(key) + ": " + value;
        }
        out += ", \"problem\": " + quoted(run.problem) + ", \"note\": " + quoted(run.note) + "}";
        comma = ",";
    }
    out += "\n],\n\"doubts\": [";
    comma = "";
    for (const std::string &d : r.doubts) {
        out += comma + ("\n  " + quoted(d));
        comma = ",";
    }
    return out + "\n]\n}\n";
}

std::string base64(const std::string &bytes)
{
    constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < bytes.size(); i += 3) {
        uint32_t v = 0;
        for (size_t k = 0; k < 3; ++k)
            v = v << 8 | (i + k < bytes.size() ? static_cast<unsigned char>(bytes[i + k]) : 0u);
        for (size_t k = 0; k < 4; ++k)
            out += i + k > bytes.size() ? '=' : kDigits[v >> (18 - 6 * k) & 63];
    }
    return out;
}

std::string asHtml(const Report &r)
{
    std::string out = R"(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>File manager comparison</title>
<style>
:root{--bg:#fff;--text:#1d1f23;--soft:#5b616b;--line:#dfe2e7;--bar:#7a93b8;--bad:#a3341f}
@media (prefers-color-scheme:dark){:root{--bg:#17191d;--text:#e6e8eb;--soft:#a3a9b3;--line:#33373e;--bar:#6c87b0;--bad:#f0907c}}
body{font:16px/1.5 "Segoe UI",system-ui,sans-serif;background:var(--bg);color:var(--text);max-width:960px;margin:0 auto;padding:32px 20px}
h1{font-size:28px;margin:0 0 8px}h2{font-size:22px;margin:48px 0 8px}h3{font-size:17px;margin:32px 0 0}
p{margin:4px 0 12px}.soft{color:var(--soft)}.bad{color:var(--bad)}
.scroll{overflow-x:auto}table{border-collapse:collapse;width:100%;font-variant-numeric:tabular-nums}
th,td{text-align:right;padding:6px 8px;border-bottom:1px solid var(--line);vertical-align:top}
th{font-weight:600;color:var(--soft)}th:first-child,td:first-child,.left{text-align:left}
td.bar{width:30%;min-width:120px}.bar div{background:var(--bar);height:14px;margin-top:5px;min-width:2px}
img{max-width:100%;border:1px solid var(--line)}figure{margin:0 0 24px}code{overflow-wrap:anywhere}
</style></head><body>
<h1>File manager comparison</h1>
<p>Every app was started and watched from outside in the same way. Less is better in every table. The median and the range come from the repeated runs; the first run of the session is listed by itself, because Windows had less of the app in memory then. It is not a cold start: nothing was cleared.</p>
)";
    for (const Metric &m : metrics()) {
        const std::vector<Line> all = lines(r, m);
        if (all.empty())
            continue;
        double most = 0;
        for (const Line &l : all)
            most = std::max(most, l.s.median);
        out += "<h3>" + escaped(titleOf(r, m)) + "</h3>\n<p class=\"soft\">" + escaped(m.explain) + "</p>\n<div class=\"scroll\"><table><tr><th>App</th><th class=\"left\"></th><th>Median, "
            + m.unit + "</th><th>Lowest to highest</th><th>First run</th><th>Runs</th></tr>\n";
        for (const Line &l : all) {
            const bool have = l.s.count > 0;
            out += "<tr><td>" + escaped(l.app->name);
            if (!l.s.problems.empty())
                out += "<br><span class=\"bad\">" + escaped(problemText(l.s)) + "</span>";
            out += "</td><td class=\"bar\">";
            if (have) {
                char width[32];
                std::snprintf(width, sizeof width, "%.1f", most > 0 ? 100 * l.s.median / most : 0);
                out += std::string("<div style=\"width:") + width + "%\"></div>";
            }
            out += "</td><td>" + (have ? number(l.s.median, m.unit) : "–") + "</td><td>"
                + (have ? number(l.s.low, m.unit) + " to " + number(l.s.high, m.unit) : "–") + "</td><td>"
                + (l.s.hasFirst ? number(l.s.first, m.unit) : "–") + "</td><td>" + std::to_string(l.s.count) + "</td></tr>\n";
        }
        out += "</table></div>\n<p>" + escaped(verdict(r, m)) + "</p>\n";
    }
    out += "<h2>What to keep in mind</h2>\n<ul>\n";
    for (const std::string &d : r.doubts)
        out += "<li>" + escaped(d) + "</li>\n";
    out += "</ul>\n<h2>Apps</h2>\n<div class=\"scroll\"><table><tr><th>App</th><th class=\"left\">Version</th><th class=\"left\">Program</th></tr>\n";
    for (const Report::Entry &a : r.apps) {
        out += "<tr><td>" + escaped(a.name) + "</td><td class=\"left\">" + escaped(a.version) + "</td><td class=\"left\">";
        if (a.state.empty())
            out += "<code>" + escaped(a.path) + "</code><br><span class=\"soft\">SHA-256 <code>" + escaped(a.sha256) + "</code></span>";
        else
            out += "<span class=\"bad\">Not measured: " + escaped(a.state) + "</span>";
        out += "</td></tr>\n";
    }
    out += "</table></div>\n<h2>Machine</h2>\n<div class=\"scroll\"><table>\n";
    for (const auto &[label, value] : r.machine)
        out += "<tr><td>" + escaped(label) + "</td><td class=\"left\">" + escaped(value) + "</td></tr>\n";
    out += "</table></div>\n";
    if (!r.pictures.empty())
        out += "<h2>What was on the screen</h2>\n<p>Each window when it counted as finished. Check that every app shows the right folder.</p>\n";
    for (const Report::Picture &p : r.pictures)
        out += "<figure><figcaption>" + escaped(p.title) + "</figcaption><img alt=\"" + escaped(p.title) + "\" src=\"data:image/png;base64," + base64(p.png) + "\"></figure>\n";
    return out + "</body></html>\n";
}

} // namespace compare

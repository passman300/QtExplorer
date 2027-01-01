// The parts of qtx_compare that need no desktop.
#include "frames.h"
#include "results.h"

#include <cstdio>
#include <fstream>
#include <iterator>

using namespace compare;

namespace {

int failures = 0;
#define CHECK(x) ((x) ? void() : (++failures, std::printf("line %d: %s\n", __LINE__, #x), void()))

bool has(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

// A white picture of 320 x 160 with a dark mark in each of the first `cells` cells.
Cells picture(int cells, uint8_t paper = 255, int width = 320)
{
    std::vector<uint8_t> p(size_t(width) * 160 * 4, paper);
    for (int i = 0; i < cells; ++i) {
        const int x = i % (width / 8) * 8 + 3, y = i / (width / 8) * 8 + 3;
        for (int c = 0; c < 3; ++c)
            p[size_t((y * width + x) * 4 + c)] = uint8_t(20 + i % 7);
    }
    return makeCells(p.data(), width, 160, width * 4);
}

void json()
{
    Json j;
    std::string error;
    CHECK(parseJson("\xEF\xBB\xBF// note\n{\"a\": [1, -2.5e1, true, null], \"b\": \"x\\\"\\\\\\u00e9\" } // end", j, error));
    CHECK(j.get("a") && j.get("a")->items.size() == 4 && j.get("a")->items[1].number == -25);
    CHECK(j.str("b") == "x\"\\\xC3\xA9");
    CHECK(!parseJson("{\n\"a\": 1\n\"b\": 2}", j, error) && has(error, "3"));
    CHECK(!parseJson("{\"a\": \"\\", j, error));
    CHECK(!parseJson("[1] 2", j, error));
    CHECK(!parseJson(std::string(100000, '['), j, error));
    CHECK(quoted("a\"\\\n\x01") == "\"a\\\"\\\\\\u000a\\u0001\"");
}

void config()
{
    std::vector<App> apps;
    std::string error;
    std::ifstream in(COMPARE_DIR "/apps.json", std::ios::binary);
    CHECK(readApps(std::string(std::istreambuf_iterator<char>(in), {}), apps, error));
    CHECK(apps.size() == 5 && apps[1].explorer);
    apps.clear();
    CHECK(!readApps("{}", apps, error) && has(error, "apps"));
    CHECK(!readApps(R"({"apps":[{"id":"a","args":["x"]}]})", apps, error) && has(error, "{folder}"));
    apps.clear();
    CHECK(!readApps(R"({"apps":[{"id":"a","args":["{folder}"]},{"id":"a","args":["{folder}"]}]})", apps, error));
}

void plan()
{
    const std::vector<Step> p = makePlan({"a", "b", "c"}, {"small", "copy"}, 4, 7);
    CHECK(p.size() == 3 + 4 * 6);
    std::map<std::string, int> seen;
    int order = 0;
    for (size_t i = 0; i < p.size(); ++i) {
        CHECK((i < 3) == (p[i].round == 0));
        CHECK(p[i].round > 0 || p[i].test == "small");
        CHECK(i == 0 || p[i].round >= p[i - 1].round);
        ++seen[p[i].app + p[i].test + std::to_string(p[i].round)];
        order += i >= 9 && p[i].app + p[i].test != p[i - 6].app + p[i - 6].test;
    }
    CHECK(seen.size() == p.size()); // each once per round
    CHECK(order > 0);               // the rounds are not in the same order
}

void pixels()
{
    std::vector<uint8_t> a(16 * 16 * 4, 100), b = a;
    CHECK(changedPixels(a.data(), b.data(), 16, 16, 64, 64) == 0);
    b[0] += 5; // noise
    b[4 * 17] += 50;
    CHECK(changedPixels(a.data(), b.data(), 16, 16, 64, 64) == 1);
    const Cells one = picture(1), none = picture(0);
    CHECK(one.width == 40 && one.height == 20);
    CHECK((one.cell[0] & 1) && !(none.cell[0] & 1) && one.cell[1] == none.cell[1]);
}

// Feeds changes at given times and a tick every 50 ms.
double settle(SettleDetector &d, const std::vector<std::pair<double, uint32_t>> &changes, double busyUntil, double &known)
{
    size_t n = 0;
    for (double ms = 0; ms < 60000; ms += 50) {
        for (; n < changes.size() && changes[n].first <= ms; ++n)
            d.frame(changes[n].first, changes[n].second);
        d.tick(ms, ms < busyUntil);
        if (d.settled())
            return known = ms, d.at();
    }
    return known = -1;
}

void settling()
{
    double known = 0;
    {
        SettleDetector d({});
        CHECK(settle(d, {{100, 50000}, {400, 9000}, {1300, 300}}, 0, known) == 1300 && known >= 2800 && known < 3000 && !d.wasBusy());
    }
    { // a blinking cursor changes nothing
        SettleDetector d({});
        std::vector<std::pair<double, uint32_t>> v{{100, 50000}};
        for (int i = 1; i < 100; ++i)
            v.push_back({100 + i * 500.0, 40});
        CHECK(settle(d, v, 0, known) == 100 && known < 1800);
    }
    { // a pause while the app still reads is not the end
        SettleDetector d({});
        CHECK(settle(d, {{100, 50000}, {4000, 50000}}, 4000, known) == 4000);
    }
    { // computing for ever without showing anything
        SettleDetector d({});
        CHECK(settle(d, {{100, 50000}}, 1e9, known) == 100 && known >= 8100 && d.wasBusy());
    }
    { // nothing shown at all never settles
        SettleDetector d({});
        CHECK(settle(d, {}, 0, known) == -1 && !d.anything());
    }
    { // changes all the time never settle
        SettleDetector d({});
        std::vector<std::pair<double, uint32_t>> v;
        for (int i = 0; i < 100; ++i)
            v.push_back({i * 700.0, 5000});
        CHECK(settle(d, v, 0, known) == -1);
    }
}

void content()
{
    const Cells empty = picture(10);
    const auto frames = [&](std::vector<std::pair<double, Cells>> v) {
        std::vector<Frame> out;
        for (auto &[ms, c] : v)
            out.push_back({ms, 1000, std::move(c)});
        return out;
    };
    CHECK(firstContent(frames({{50, picture(0, 30)}, {100, empty}, {200, picture(40)}, {300, picture(110)}, {400, picture(300)}}), empty) == 300.0);
    // While the window fades in, a desktop that shines through is no content.
    CHECK(firstContent(frames({{50, picture(300, 200)}, {400, picture(300)}}), empty) == 400.0);
    CHECK(!firstContent(frames({{50, empty}, {100, picture(15)}}), empty)); // no files came
    CHECK(!firstContent(frames({{50, picture(300, 255, 640)}}), empty));    // another window size
    CHECK(!firstContent({}, empty));

    // 800 cells, so 16 may differ: a counter that goes on does not count, a list that is
    // painted again does.
    CHECK(mostlyDone(frames({{50, empty}, {100, picture(300)}, {900, picture(305)}, {5000, picture(310)}})) == 100.0);
    CHECK(mostlyDone(frames({{100, picture(300)}, {200, empty}, {700, picture(300)}})) == 700.0);
    CHECK(mostlyDone(frames({{50, picture(300, 255, 640)}, {400, picture(300)}})) == 400.0);
    CHECK(!mostlyDone({}));
}

Report sample()
{
    Report r;
    r.apps = {{"a", "Alpha", "1", "C:\\a.exe", "00", ""}, {"b", "Beta <b>", "2", "C:\\b.exe", "11", ""}, {"c", "Gamma", "", "", "", "not installed"}};
    r.titles["copy"] = "10 files";
    r.doubts = {"A doubt & more"};
    const auto add = [&](const char *app, int round, double v, const char *problem = "") {
        Run run{app, "copy", round, {}, problem, {}};
        if (!*problem)
            run.values["done"] = v;
        r.runs.push_back(run);
    };
    add("a", 0, 900);
    for (const double v : {300, 310, 320})
        add("a", 1, v);
    for (const double v : {200, 210, 400})
        add("b", 1, v);
    add("b", 1, 0, "it asked: \"Sure?\", <now>");
    return r;
}

void report()
{
    CHECK(median({}) == 0 && median({3, 1, 2}) == 2 && median({4, 1, 2, 3}) == 2.5);
    Report r = sample();
    const Summary a = summarise(r.runs, "a", "copy", "done"), b = summarise(r.runs, "b", "copy", "done");
    CHECK(a.count == 3 && a.median == 310 && a.low == 300 && a.high == 320 && a.hasFirst && a.first == 900);
    CHECK(b.count == 3 && b.median == 210 && !b.hasFirst && b.tried == 4 && b.problems.size() == 1);
    CHECK(summarise(r.runs, "a", "copy", "other").problems.size() == 4); // a missing value is said

    const Metric *copy = nullptr;
    for (const Metric &m : metrics()) {
        if (std::string(m.test) == "copy")
            copy = &m;
    }
    CHECK(has(verdict(r, *copy), "No clear winner"));
    r.runs[6].values["done"] = 220;
    CHECK(verdict(r, *copy) == "Beta <b> is ahead, by 100 ms to Alpha.");
    r.runs[5].problem = "x";
    CHECK(has(verdict(r, *copy), "Too few"));

    r = sample();
    const std::string html = asHtml(r), text = asText(r), csv = asCsv(r), json = asJson(r);
    CHECK(html.find("Beta &lt;b&gt;") < html.find("<td>Alpha")); // the faster one first, whoever it is
    CHECK(!has(html, "<b>") && !has(html, "<now>") && has(html, "A doubt &amp; more"));
    CHECK(has(html, "1 of 4 runs: it asked") && has(html, "Not measured: not installed"));
    CHECK(!has(html, "http")); // needs nothing from the network
    CHECK(has(text, "1 of 4 runs: it asked") && has(text, "Gamma was not measured"));
    CHECK(has(csv, "\"it asked: \"\"Sure?\"\", <now>\""));
    Json j;
    std::string error;
    CHECK(parseJson(json, j, error) && j.get("runs")->items.size() == 8 && j.get("runs")->items[7].str("problem") == "it asked: \"Sure?\", <now>");

    CHECK(base64("").empty() && base64("f") == "Zg==" && base64("fo") == "Zm8=" && base64("foo") == "Zm9v" && base64("foob") == "Zm9vYg==");
}

} // namespace

int main(int argc, char **argv)
{
    json();
    config();
    plan();
    pixels();
    settling();
    content();
    report();
    if (argc > 1) // to look at it
        std::ofstream(argv[1], std::ios::binary) << asHtml(sample());
    std::printf("%d failures\n", failures);
    return failures != 0;
}

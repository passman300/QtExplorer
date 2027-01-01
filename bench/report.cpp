#include "report.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace bench {

namespace {

// Nearest rank, so that the p99 of a few samples is their maximum.
double percentile(const std::vector<double> &sorted, double p)
{
    const auto rank = static_cast<size_t>(std::ceil(p * static_cast<double>(sorted.size())));
    return sorted[std::clamp<size_t>(rank, 1, sorted.size()) - 1];
}

} // namespace

void Report::add(const std::string &name, std::vector<double> samples, double budget, Judge judge,
                 const char *unit)
{
    std::ranges::sort(samples);
    Row row{name, unit, samples.size(), percentile(samples, 0.5), percentile(samples, 0.95),
            percentile(samples, 0.99), budget * scale_, budget > 0 ? judge : Judge::None, true};
    if (row.judge != Judge::None)
        row.ok = (row.judge == Judge::P99 ? row.p99 : row.judge == Judge::P95 ? row.p95 : row.median) <= row.budget;
    rows_.push_back(row);
}

bool Report::finish()
{
    if (json_)
        std::printf("[");
    else
        std::printf("%-34s %5s %9s %9s %9s %9s\n", "", "runs", "median", "p95", "p99", "budget");
    bool ok = true;
    for (size_t i = 0; i < rows_.size(); ++i) {
        const Row &r = rows_[i];
        const char *judged = r.judge == Judge::None ? "none" : r.judge == Judge::P99 ? "p99" : r.judge == Judge::P95 ? "p95" : "median";
        ok = ok && r.ok;
        if (json_) {
            std::printf("%s\n  {\"name\": \"%s\", \"unit\": \"%s\", \"runs\": %zu, \"median\": %.3f, "
                        "\"p95\": %.3f, \"p99\": %.3f, \"budget\": %.3f, \"judged\": \"%s\", \"ok\": %s}",
                        i ? "," : "", r.name.c_str(), r.unit.c_str(), r.n, r.median, r.p95, r.p99, r.budget,
                        judged, r.ok ? "true" : "false");
        } else if (r.judge == Judge::None) {
            std::printf("%-34s %5zu %9.2f %9.2f %9.2f %9s %s\n", r.name.c_str(), r.n, r.median, r.p95, r.p99,
                        "-", r.unit.c_str());
        } else {
            std::printf("%-34s %5zu %9.2f %9.2f %9.2f %9.2f %s  %s (%s)\n", r.name.c_str(), r.n, r.median,
                        r.p95, r.p99, r.budget, r.unit.c_str(), r.ok ? "ok" : "OVER BUDGET", judged);
        }
    }
    if (json_)
        std::printf("\n]\n");
    return ok;
}

} // namespace bench

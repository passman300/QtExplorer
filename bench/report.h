#pragma once

#include <chrono>
#include <string>
#include <vector>

namespace bench {

enum class Judge { Median, P95, P99, None };

// Collects samples and compares one statistic with its budget.
class Report {
public:
    Report(bool json, double budgetScale) : json_(json), scale_(budgetScale) {}
    void add(const std::string &name, std::vector<double> samples, double budget = 0,
             Judge judge = Judge::Median, const char *unit = "ms");
    // Prints what is pending; false if anything was over budget.
    bool finish();

private:
    struct Row {
        std::string name, unit;
        size_t n;
        double median, p95, p99, budget;
        Judge judge;
        bool ok;
    };
    bool json_;
    double scale_;
    std::vector<Row> rows_;
};

class Timer {
public:
    double ms() const
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count();
    }

private:
    std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
};

} // namespace bench

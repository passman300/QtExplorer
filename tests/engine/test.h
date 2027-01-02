#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

// A test is TEST(suite, name) { CHECK(...); }. CHECK reports and continues,
// REQUIRE also leaves the test.
namespace test {

struct Case {
    const char *suite, *name;
    void (*run)();
};
std::vector<Case> &cases();
struct Register {
    Register(const char *suite, const char *name, void (*run)()) { cases().push_back({suite, name, run}); }
};
struct Abort {};

void fail(const char *file, int line, const std::string &what);
void skip(const std::string &why);
// Set by the CI workflow: a real NTFS volume and, for the MFT, an elevated token are there.
// Tests that need them fail then instead of being skipped.
bool realWindows();

template <typename T>
void show(std::ostream &out, const T &v)
{
    if constexpr (requires { out << v; })
        out << v;
    else if constexpr (std::is_enum_v<T>)
        out << static_cast<long long>(v);
    else
        out << "?";
}

template <typename A, typename B>
bool equal(const char *file, int line, const char *text, const A &a, const B &b)
{
    if (a == b)
        return true;
    std::ostringstream out;
    out << text << ": ";
    show(out, a);
    out << " != ";
    show(out, b);
    fail(file, line, out.str());
    return false;
}

class TempDir { // removed with everything in it
public:
    TempDir();
    ~TempDir();
    const std::string &path() const { return path_; }
    std::string operator/(std::string_view name) const;
    std::string file(std::string_view name, size_t bytes = 0) const;
    std::string dir(std::string_view name) const;

private:
    std::string path_;
};

void writeFile(const std::string &path, std::string_view content);
std::string readFile(const std::string &path);
void removeTree(const std::string &path);

// Polls until done() holds or the time is up.
bool waitFor(const std::function<bool()> &done, std::chrono::milliseconds limit = std::chrono::seconds(20));

} // namespace test

#define TEST(suite, name)                                                     \
    static void test_##suite##_##name();                                      \
    static const test::Register reg_##suite##_##name{#suite, #name, &test_##suite##_##name}; \
    static void test_##suite##_##name()

#define CHECK(condition) \
    ((condition) ? void() : test::fail(__FILE__, __LINE__, #condition))
#define CHECK_EQ(a, b) test::equal(__FILE__, __LINE__, #a " == " #b, a, b)
#define REQUIRE(condition)                                  \
    do {                                                    \
        if (!(condition)) {                                 \
            test::fail(__FILE__, __LINE__, #condition);     \
            throw test::Abort{};                            \
        }                                                   \
    } while (false)

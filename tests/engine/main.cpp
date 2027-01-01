#include "test.h"

#include "core/os.h"
#include "core/utf.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

namespace test {

namespace {

std::atomic<int> failures{0};
std::atomic<int> skipped{0};

} // namespace

std::vector<Case> &cases()
{
    static std::vector<Case> all;
    return all;
}

void fail(const char *file, int line, const std::string &what)
{
    ++failures;
    std::fprintf(stderr, "  %s:%d: %s\n", file, line, what.c_str());
    std::fflush(stderr); // mingw keeps it back, and then a timeout swallows it
}

void skip(const std::string &why)
{
    ++skipped;
    std::printf("  skipped: %s\n", why.c_str());
}

bool realWindows()
{
#ifdef _WIN32
    return std::getenv("QTX_REAL_WINDOWS") != nullptr;
#else
    return false;
#endif
}

TempDir::TempDir()
{
    static std::atomic<int> counter{0};
    std::random_device random;
    const auto base = std::filesystem::temp_directory_path().u16string();
    path_ = qtx::joinPath(qtx::normalizePath(qtx::toWtf8(base)),
                          "qtx-test-" + std::to_string(random()) + "-" + std::to_string(++counter));
    if (!qtx::makeDirs(path_))
        fail(__FILE__, __LINE__, "cannot create " + path_);
}

TempDir::~TempDir() { removeTree(path_); }

std::string TempDir::operator/(std::string_view name) const { return qtx::joinPath(path_, name); }

std::string TempDir::file(std::string_view name, size_t bytes) const
{
    const std::string path = *this / name;
    writeFile(path, std::string(bytes, 'x'));
    return path;
}

std::string TempDir::dir(std::string_view name) const
{
    const std::string path = *this / name;
    if (!qtx::makeDirs(path))
        fail(__FILE__, __LINE__, "cannot create " + path);
    return path;
}

void writeFile(const std::string &path, std::string_view content)
{
    std::FILE *f = qtx::openFile(path, "wb");
    if (!f) {
        fail(__FILE__, __LINE__, "cannot write " + path);
        return;
    }
    if (!content.empty())
        std::fwrite(content.data(), content.size(), 1, f);
    std::fclose(f);
}

std::string readFile(const std::string &path)
{
    std::string out;
    if (std::FILE *f = qtx::openFile(path, "rb")) {
        out.resize(static_cast<size_t>(qtx::fileSize(f)));
        if (!out.empty() && std::fread(out.data(), out.size(), 1, f) != 1)
            out.clear();
        std::fclose(f);
    }
    return out;
}

#ifdef _WIN32
// The libraries differ in what they make of read-only files, links and \\?\ paths.
void removeTree(const std::string &path)
{
    const std::wstring wide = qtx::widePath(path);
    const DWORD attrs = GetFileAttributesW(wide.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES)
        return;
    if (attrs & FILE_ATTRIBUTE_READONLY)
        SetFileAttributesW(wide.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        DeleteFileW(wide.c_str());
        return;
    }
    if (!(attrs & FILE_ATTRIBUTE_REPARSE_POINT)) { // never through a link
        WIN32_FIND_DATAW d;
        const HANDLE find = FindFirstFileW((wide + L"\\*").c_str(), &d);
        if (find != INVALID_HANDLE_VALUE) {
            std::vector<std::string> names;
            do
                names.push_back(qtx::toWtf8(reinterpret_cast<const char16_t *>(d.cFileName)));
            while (FindNextFileW(find, &d));
            FindClose(find);
            for (const std::string &name : names) {
                if (name != "." && name != "..")
                    removeTree(qtx::joinPath(path, name));
            }
        }
    }
    RemoveDirectoryW(wide.c_str());
}
#else
void removeTree(const std::string &path)
{
    std::error_code ignored;
    std::filesystem::remove_all(path, ignored);
}
#endif

bool waitFor(const std::function<bool()> &done, std::chrono::milliseconds limit)
{
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

} // namespace test

// Usage: qtx_engine_tests [suite | suite.name]...
int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0); // so that a timeout still shows how far it came
    int ran = 0, failed = 0;
    for (const test::Case &c : test::cases()) {
        const std::string full = std::string(c.suite) + "." + c.name;
        bool wanted = argc < 2;
        for (int i = 1; i < argc; ++i)
            wanted |= full == argv[i] || c.suite == std::string_view(argv[i]);
        if (!wanted)
            continue;
        ++ran;
        const int before = test::failures;
        const auto started = std::chrono::steady_clock::now();
        try {
            c.run();
        } catch (const test::Abort &) {
        } catch (const std::exception &e) {
            test::fail(full.c_str(), 0, std::string("exception: ") + e.what());
        }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started);
        const bool ok = test::failures == before;
        failed += !ok;
        std::printf("%s %s (%lld ms)\n", ok ? "ok  " : "FAIL", full.c_str(),
                    static_cast<long long>(ms.count()));
        std::fflush(stdout);
    }
    std::printf("%d tests, %d failed, %d skipped checks\n", ran, failed, test::skipped.load());
    return failed || !ran ? 1 : 0;
}

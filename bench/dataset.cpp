#include "dataset.h"

#include "core/os.h"
#include "core/utf.h"

#ifdef _WIN32
#include <windows.h>

#include <io.h>
#include <winioctl.h>
#endif

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <string_view>
#include <thread>
#include <vector>

namespace bench {

namespace {

constexpr std::string_view kWords[] = {
    "report",  "invoice", "holiday", "backup", "main",   "index",   "config", "readme",  "photo",
    "budget",  "draft",   "final",   "notes",  "meeting", "system", "driver", "kernel",  "texture",
    "sound",   "level",   "module",  "test",   "utils",  "service", "client", "server",  "widget",
    "layout",  "style",   "theme",   "icon",   "cache",  "log",     "crash",  "session", "profile",
    "archive", "project", "summary", "table",  "Übersicht", "résumé", "договор", "写真",
};
constexpr std::string_view kExtensions[] = {"txt", "jpg",  "png", "cpp", "h",   "dll", "json", "xml",
                                            "pdf", "docx", "mp4", "js",  "css", "zip", "exe",  "log"};

template <typename T, size_t N>
constexpr size_t countOf(const T (&)[N])
{
    return N;
}

} // namespace

std::string NameSource::file()
{
    char buffer[64];
    std::string name;
    switch (number(4)) {
    case 0:
        std::snprintf(buffer, sizeof buffer, "IMG_%04u%02u%02u_%06u", unsigned(2010 + number(16)),
                      unsigned(1 + number(12)), unsigned(1 + number(28)), unsigned(number(240000)));
        name = buffer;
        break;
    case 1:
        name = std::string(kWords[number(countOf(kWords))]) + " (" + std::to_string(number(5000)) + ")";
        break;
    default:
        name = std::string(kWords[number(countOf(kWords))]) + (number(2) ? "_" : "-")
            + std::string(kWords[number(countOf(kWords))]) + std::to_string(number(100000));
    }
    return name + "." + std::string(kExtensions[number(countOf(kExtensions))]);
}

std::string NameSource::folder()
{
    std::string name(kWords[number(countOf(kWords))]);
    if (number(2))
        name[0] = static_cast<char>(name[0] >= 'a' && name[0] <= 'z' ? name[0] - 32 : name[0]);
    return name + " " + std::to_string(number(1000));
}

bool makeTree(const std::string &dir, uint64_t folders, uint64_t filesEach)
{
    std::atomic<bool> ok{qtx::makeDirs(dir)};
    const auto fill = [&](const std::string &into, uint64_t seed) {
        NameSource names(seed);
        for (uint64_t i = 0; ok && i < filesEach; ++i) {
            // The number keeps names unique without giving them a common order.
            std::string name = names.file();
            name.insert(name.rfind('.'), " " + std::to_string(i));
            std::FILE *f = qtx::openFile(qtx::joinPath(into, name), "wb");
            if (!f) {
                ok = false;
                return;
            }
            // Sparse, so that sizes vary without writing gigabytes.
            if (const auto size = static_cast<long>(names.number(5000000)); size > 0) {
#ifdef _WIN32 // NTFS would fill the gap with real zeros
                DWORD none = 0;
                DeviceIoControl(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f))), FSCTL_SET_SPARSE, nullptr, 0,
                                nullptr, 0, &none, nullptr);
#endif
                std::fseek(f, size - 1, SEEK_SET);
                std::fputc(0, f);
            }
            std::fclose(f);
        }
    };
    if (folders == 0) {
        fill(dir, 1);
        return ok;
    }
    std::atomic<uint64_t> next{0};
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < std::max(1u, std::thread::hardware_concurrency()); ++t) {
        threads.emplace_back([&] {
            for (uint64_t i; ok && (i = next++) < folders;) {
                // Three levels, like real trees: group / folder / files.
                const std::string group = qtx::joinPath(dir, "group " + std::to_string(i / 50));
                const std::string folder = qtx::joinPath(group, "folder " + std::to_string(i));
                if (!qtx::makeDirs(folder))
                    ok = false;
                fill(folder, i + 2);
            }
        });
    }
    for (std::thread &t : threads)
        t.join();
    return ok;
}

std::string cachedTree(uint64_t folders, uint64_t filesEach)
{
    const std::string base = qtx::normalizePath(qtx::toWtf8(std::filesystem::temp_directory_path().u16string()));
    const std::string dir = qtx::joinPath(
        base, "qtx-bench-v1-" + std::to_string(folders) + "x" + std::to_string(filesEach));
    const std::string marker = dir + ".complete";
    if (std::FILE *f = qtx::openFile(marker, "rb")) {
        std::fclose(f);
        return dir;
    }
    std::fprintf(stderr, "creating %s (kept for later runs)\n", dir.c_str());
    if (!makeTree(dir, folders, filesEach))
        return {};
    if (std::FILE *f = qtx::openFile(marker, "wb"))
        std::fclose(f);
    return dir;
}

qtx::IndexPtr makeIndex(uint32_t entries)
{
    NameSource names(7);
    qtx::VolumeIndex::Builder builder("/bench", kIndexRoot, 4096);
    builder.add({kIndexRoot, kIndexRoot, 0, 0, 0, qtx::kDir, {}});
    // Each folder goes into a random earlier one, which gives depths like those of a
    // real drive (about 11 on average), and is followed by its own files.
    uint64_t folder = kIndexRoot;
    uint32_t folders = 0;
    for (uint64_t id = kIndexRoot + 1; id <= entries; ++id) {
        const int64_t mtimeMs = 1600000000000 + static_cast<int64_t>(names.number(100000000)) * 1000;
        if ((id - kIndexRoot - 1) % kEntriesPerFolder == 0) {
            const uint64_t parent = folders ? folderId(static_cast<uint32_t>(names.number(folders))) : kIndexRoot;
            folder = folderId(folders++);
            builder.add({folder, parent, 0, 0, mtimeMs, qtx::kDir, names.folder()});
        } else {
            const uint64_t size = names.number(2000000);
            builder.add({id, folder, size, size, mtimeMs, 0, names.file()});
        }
    }
    return builder.finish({1, 1});
}

} // namespace bench

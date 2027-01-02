#pragma once

#include "core/types.h"

#include <cstdio>
#include <string>
#include <string_view>

// The few operating system details that the rest of the engine shares.
namespace qtx {

#ifdef _WIN32
inline constexpr char kSeparator = '\\';
inline constexpr bool isSeparator(char c) { return c == '\\' || c == '/'; }
#else
inline constexpr char kSeparator = '/';
inline constexpr bool isSeparator(char c) { return c == '/'; }
#endif

Status osStatus(uint32_t code);
Status lastOsStatus();

// Native separators, no \\?\ prefix, no trailing separator except on a root.
std::string normalizePath(std::string_view path);
std::string joinPath(std::string_view dir, std::string_view name);
// The containing folder, or an empty string for a root.
std::string parentPath(std::string_view path);

// Names compare the way the platform's default file system compares them.
bool sameFileName(std::string_view a, std::string_view b);

struct VolumeInfo {
    uint64_t serial = 0;
    uint32_t clusterBytes = 4096; // large enough that the volume has fewer than 2^32 clusters
};
VolumeInfo volumeInfo(const std::string &path);

std::FILE *openFile(const std::string &path, const char *mode);
// Creates a file that only the current user can read, replacing any existing one.
std::FILE *createPrivateFile(const std::string &path);
int64_t fileSize(std::FILE *file); // -1 on failure
Status replaceFile(const std::string &from, const std::string &to);
void removeFile(const std::string &path);
bool makeDirs(const std::string &path);

int64_t nowMs();
// Lowers CPU and I/O priority of the calling thread for the rest of its life.
void enterBackgroundPriority();

#ifdef _WIN32
// Adds \\?\ (or \\?\UNC\) and returns a wide path for the W functions.
std::wstring widePath(std::string_view path);
#endif

} // namespace qtx

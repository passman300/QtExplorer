#pragma once

#include "core/types.h"

#include <cstdint>
#include <string>
#include <vector>

// Desktop services without Qt, so that the Windows half can be compiled on its own.
// Everything here may block: call it from a worker (Lane::Shell, except where noted).
namespace platform {

struct Drive {
    std::string root;  // "C:\" or a mount point
    std::string label; // may be empty
    uint64_t total = 0, free = 0;
    bool remote = false;
    enum : uint8_t { Unknown, Ready, Absent } state = Unknown;
};

#ifdef _WIN32
inline constexpr bool kWindows = true;
#else
inline constexpr bool kWindows = false;
#endif

bool isMountPoint(const std::string &path); // does not follow links, nor wait for what is mounted
std::vector<Drive> drives(); // fast: what exists, without asking the drives themselves
void describe(Drive &);      // label and space; waits for a dead share (Lane::Io)

qtx::Status openFile(const std::string &path); // with its default program
bool canOpenTerminal();
bool openTerminal(const std::string &folder);

// Windows only; elsewhere there is nothing to call, so no command is offered.
void openWith(const std::string &path);
void showProperties(const std::vector<std::string> &paths);
void openRecycleBin();

} // namespace platform

#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Windows shell icons and thumbnails. Free of Qt, so that it can be compiled and run apart
// from the application.
struct ShellPixels {
    int width = 0, height = 0;
    std::vector<uint32_t> argb; // premultiplied, top row first
};

// Blocking, for a COM STA thread (Lane::Shell). Files whose contents are only in the cloud
// are never downloaded: for those, only an image that Windows has cached is returned.
bool fetchShellImage(const std::wstring &path, int px, bool thumbnail, ShellPixels &out, bool &cloudOnly);

#include "images/shellimage.h"

#include <windows.h>

#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>

#ifndef FILE_ATTRIBUTE_RECALL_ON_OPEN
#define FILE_ATTRIBUTE_RECALL_ON_OPEN 0x00040000
#endif
#ifndef FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
#define FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS 0x00400000
#endif

bool fetchShellImage(const std::wstring &path, int px, bool thumbnail, ShellPixels &out, bool &cloudOnly)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    cloudOnly = attributes != INVALID_FILE_ATTRIBUTES
                && (attributes
                    & (FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN
                       | FILE_ATTRIBUTE_OFFLINE));
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return false;

    IShellItemImageFactory *factory = nullptr;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&factory))))
        return false;
    int flags = thumbnail ? SIIGBF_THUMBNAILONLY : SIIGBF_ICONONLY;
    if (cloudOnly)
        flags |= SIIGBF_INCACHEONLY;
    HBITMAP bitmap = nullptr;
    const HRESULT hr = factory->GetImage(SIZE{px, px}, static_cast<SIIGBF>(flags), &bitmap);
    factory->Release();
    if (FAILED(hr) || !bitmap)
        return false;

    BITMAP info{};
    bool ok = GetObjectW(bitmap, sizeof(info), &info) && info.bmWidth > 0 && info.bmHeight != 0
              && info.bmWidth <= 4096 && std::abs(info.bmHeight) <= 4096;
    if (ok) {
        out.width = info.bmWidth;
        out.height = std::abs(info.bmHeight);
        out.argb.resize(size_t(out.width) * size_t(out.height));
        BITMAPINFO want{};
        want.bmiHeader.biSize = sizeof(want.bmiHeader);
        want.bmiHeader.biWidth = out.width;
        want.bmiHeader.biHeight = -out.height; // top row first
        want.bmiHeader.biPlanes = 1;
        want.bmiHeader.biBitCount = 32;
        want.bmiHeader.biCompression = BI_RGB;
        const HDC dc = GetDC(nullptr);
        ok = GetDIBits(dc, bitmap, 0, UINT(out.height), out.argb.data(), &want, DIB_RGB_COLORS) == out.height;
        ReleaseDC(nullptr, dc);
    }
    DeleteObject(bitmap);
    if (!ok)
        return false;

    // Bitmaps without an alpha channel come back with zero alpha everywhere.
    const bool opaque = std::ranges::none_of(out.argb, [](uint32_t v) { return v >> 24; });
    for (uint32_t &v : out.argb) {
        if (opaque) {
            v |= 0xFF000000u;
            continue;
        }
        const uint32_t a = v >> 24;
        const auto clamp = [a](uint32_t c) { return std::min(c & 0xFF, a); }; // stay premultiplied
        v = a << 24 | clamp(v >> 16) << 16 | clamp(v >> 8) << 8 | clamp(v);
    }
    return true;
}

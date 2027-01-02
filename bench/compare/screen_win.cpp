#include "win.h"

#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <wincodec.h>

#include <algorithm>
#include <cstring>

namespace compare {

namespace {

class Duplication final : public Screen {
public:
    const char *name() const override { return "Desktop Duplication"; }

    bool open(std::string &why)
    {
        Com<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), factory.any())))
            return why = "no DXGI", false;
        Com<IDXGIAdapter1> adapter;
        for (UINT a = 0; SUCCEEDED(factory->EnumAdapters1(a, adapter.out())); ++a) {
            Com<IDXGIOutput> output;
            for (UINT o = 0; SUCCEEDED(adapter->EnumOutputs(o, output.out())); ++o) {
                DXGI_OUTPUT_DESC desc{};
                output->GetDesc(&desc);
                const RECT &r = desc.DesktopCoordinates;
                if (r.left != 0 || r.top != 0 || !desc.AttachedToDesktop)
                    continue;
                if (desc.Rotation > DXGI_MODE_ROTATION_IDENTITY)
                    return why = "the screen is turned", false;
                bounds_ = r;
                HRESULT hr = D3D11CreateDevice(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                               device_.out(), nullptr, context_.out());
                if (SUCCEEDED(hr))
                    hr = output->QueryInterface(__uuidof(IDXGIOutput1), output_.any());
                if (SUCCEEDED(hr))
                    hr = output_->DuplicateOutput(device_.get(), duplication_.out());
                if (FAILED(hr)) {
                    char text[64];
                    std::snprintf(text, sizeof text, "error 0x%08lx", static_cast<unsigned long>(hr));
                    return why = text, false;
                }
                // The first picture is the whole screen; without one there is nothing to grab.
                int64_t when = 0;
                const ULONGLONG until = GetTickCount64() + 1000;
                while (!latest_ && GetTickCount64() < until)
                    next(when);
                return latest_ ? true : (why = "it gave no picture", false);
            }
        }
        return why = "no main screen", false;
    }

    bool next(int64_t &when) override
    {
        if (!duplication_ && FAILED(output_->DuplicateOutput(device_.get(), duplication_.out()))) {
            Sleep(20); // the lock screen or a permission prompt is there
            return false;
        }
        DXGI_OUTDUPL_FRAME_INFO info{};
        Com<IDXGIResource> resource;
        const HRESULT hr = duplication_->AcquireNextFrame(3, &info, resource.out());
        if (hr == DXGI_ERROR_WAIT_TIMEOUT)
            return false;
        if (FAILED(hr)) { // for instance after a change of the screen's mode
            duplication_.reset();
            ++missed;
            return false;
        }
        Com<ID3D11Texture2D> texture;
        const bool image = info.LastPresentTime.QuadPart != 0 || !latest_;
        if (image && SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Texture2D), texture.any()))) {
            D3D11_TEXTURE2D_DESC desc;
            texture->GetDesc(&desc);
            if (latest_ && (desc.Width != desc_.Width || desc.Height != desc_.Height))
                latest_.reset();
            if (!latest_) {
                desc_ = desc;
                desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                desc.MiscFlags = desc.CPUAccessFlags = 0;
                desc.Usage = D3D11_USAGE_DEFAULT;
                device_->CreateTexture2D(&desc, nullptr, latest_.out());
            }
            if (latest_)
                context_->CopyResource(latest_.get(), texture.get());
            if (info.AccumulatedFrames > 1)
                missed += int(info.AccumulatedFrames) - 1;
        }
        duplication_->ReleaseFrame();
        when = info.LastPresentTime.QuadPart;
        return image && latest_ && when != 0;
    }

    bool grab(const RECT &want, Picture &out) override
    {
        RECT r;
        if (!latest_ || !IntersectRect(&r, &want, &bounds_))
            return false;
        const UINT w = UINT(r.right - r.left), h = UINT(r.bottom - r.top);
        if (!staging_ || w != UINT(stagingSize_.cx) || h != UINT(stagingSize_.cy)) {
            D3D11_TEXTURE2D_DESC desc = desc_;
            desc.Width = w;
            desc.Height = h;
            desc.MipLevels = desc.ArraySize = 1;
            desc.SampleDesc = {1, 0};
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = desc.MiscFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(device_->CreateTexture2D(&desc, nullptr, staging_.out())))
                return false;
            stagingSize_ = {LONG(w), LONG(h)};
        }
        const D3D11_BOX box{UINT(r.left), UINT(r.top), 0, UINT(r.right), UINT(r.bottom), 1};
        context_->CopySubresourceRegion(staging_.get(), 0, 0, 0, 0, latest_.get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE map;
        if (FAILED(context_->Map(staging_.get(), 0, D3D11_MAP_READ, 0, &map)))
            return false;
        out.width = int(w);
        out.height = int(h);
        out.pixels.resize(size_t(w) * h * 4);
        for (UINT y = 0; y < h; ++y)
            std::memcpy(out.pixels.data() + size_t(y) * w * 4, static_cast<const uint8_t *>(map.pData) + size_t(y) * map.RowPitch, size_t(w) * 4);
        context_->Unmap(staging_.get(), 0);
        return true;
    }

private:
    RECT bounds_{};
    D3D11_TEXTURE2D_DESC desc_{};
    SIZE stagingSize_{};
    Com<ID3D11Device> device_;
    Com<ID3D11DeviceContext> context_;
    Com<IDXGIOutput1> output_;
    Com<IDXGIOutputDuplication> duplication_;
    Com<ID3D11Texture2D> latest_, staging_;
};

// Looks after each composition of the desktop. Up to a frame less exact.
class Gdi final : public Screen {
public:
    ~Gdi() override
    {
        DeleteObject(bitmap_);
        DeleteDC(memory_);
        ReleaseDC(nullptr, screen_);
    }
    const char *name() const override { return "GDI"; }
    bool next(int64_t &when) override
    {
        if (FAILED(DwmFlush()))
            Sleep(8);
        when = ticks();
        return true;
    }
    bool grab(const RECT &want, Picture &out) override
    {
        const RECT bounds{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        RECT r;
        if (!IntersectRect(&r, &want, &bounds))
            return false;
        const int w = r.right - r.left, h = r.bottom - r.top;
        if (w != size_.cx || h != size_.cy) {
            BITMAPINFO info{};
            info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
            const HBITMAP made = CreateDIBSection(screen_, &info, DIB_RGB_COLORS, &bits_, nullptr, 0);
            if (!made)
                return false;
            SelectObject(memory_, made);
            DeleteObject(bitmap_);
            bitmap_ = made;
            size_ = {w, h};
        }
        if (!BitBlt(memory_, 0, 0, w, h, screen_, r.left, r.top, SRCCOPY))
            return false;
        GdiFlush();
        out.width = w;
        out.height = h;
        const auto *p = static_cast<const uint8_t *>(bits_);
        out.pixels.assign(p, p + size_t(w) * size_t(h) * 4);
        return true;
    }

private:
    HDC screen_ = GetDC(nullptr), memory_ = CreateCompatibleDC(nullptr);
    HBITMAP bitmap_ = nullptr;
    void *bits_ = nullptr;
    SIZE size_{};
};

} // namespace

std::unique_ptr<Screen> openScreen(bool gdi, std::string &why)
{
    if (!gdi) {
        auto d = std::make_unique<Duplication>();
        if (d->open(why))
            return d;
    }
    return std::make_unique<Gdi>();
}

std::string asPng(const Picture &picture, int divideBy)
{
    Com<IWICImagingFactory> factory;
    Com<IStream> stream;
    Com<IWICBitmap> bitmap;
    Com<IWICBitmapScaler> scaler;
    Com<IWICFormatConverter> converter;
    Com<IWICBitmapEncoder> encoder;
    Com<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    const UINT w = UINT(picture.width), h = UINT(picture.height), by = UINT(divideBy);
    if (!w || !h || FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory), factory.any()))
        || FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stream.out()))
        || FAILED(factory->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppBGR, w * 4, UINT(picture.pixels.size()),
                                                  const_cast<BYTE *>(picture.pixels.data()), bitmap.out()))
        || FAILED(factory->CreateBitmapScaler(scaler.out()))
        || FAILED(scaler->Initialize(bitmap.get(), w / by, h / by, WICBitmapInterpolationModeFant))
        || FAILED(factory->CreateFormatConverter(converter.out()))
        || FAILED(converter->Initialize(scaler.get(), format, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))
        || FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.out()))
        || FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache)) || FAILED(encoder->CreateNewFrame(frame.out(), nullptr))
        || FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(w / by, h / by)) || FAILED(frame->SetPixelFormat(&format))
        || FAILED(frame->WriteSource(converter.get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit()))
        return {};
    HGLOBAL memory = nullptr;
    STATSTG stat{};
    if (FAILED(GetHGlobalFromStream(stream.get(), &memory)) || FAILED(stream->Stat(&stat, STATFLAG_NONAME)))
        return {};
    const void *p = GlobalLock(memory);
    std::string out(static_cast<const char *>(p), size_t(stat.cbSize.QuadPart));
    GlobalUnlock(memory);
    return out;
}

double refreshHz()
{
    DWM_TIMING_INFO info{};
    info.cbSize = sizeof info;
    if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &info)) && info.rateRefresh.uiDenominator && info.rateRefresh.uiNumerator)
        return double(info.rateRefresh.uiNumerator) / info.rateRefresh.uiDenominator;
    return 60;
}

} // namespace compare

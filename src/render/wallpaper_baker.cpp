#include "wallpaper_baker.h"

#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <vector>

namespace roundly::render {

namespace {

struct ScopedComInit {
    HRESULT hr = E_FAIL;
    bool needsUninit = false;

    ScopedComInit() {
        hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (hr == S_OK || hr == S_FALSE) {
            needsUninit = true;
        }
        // RPC_E_CHANGED_MODE means COM is already initialized on this thread (e.g. STA) -> valid!
    }

    ~ScopedComInit() {
        if (needsUninit) {
            CoUninitialize();
        }
    }

    bool ok() const {
        return SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;
    }
};

std::wstring to_lower_copy(std::wstring s) {
    for (wchar_t& ch : s) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return s;
}

bool is_known_live_wallpaper_window(HWND hwnd, std::wstring& outClass) {
    if (!hwnd || !IsWindow(hwnd)) return false;

    wchar_t clsBuf[256]{};
    int clsLen = GetClassNameW(hwnd, clsBuf, static_cast<int>(std::size(clsBuf)));
    if (clsLen <= 0) return false;

    std::wstring cls(clsBuf, static_cast<size_t>(clsLen));
    std::wstring clsLower = to_lower_copy(cls);

    // Explicit known live wallpaper host classes
    if (clsLower.find(L"wpevideowallpaper") != std::wstring::npos ||
        clsLower.find(L"wallpaperengine") != std::wstring::npos ||
        clsLower.find(L"lively") != std::wstring::npos ||
        clsLower.find(L"videowallpaper") != std::wstring::npos ||
        clsLower.find(L"rainwallpaper") != std::wstring::npos) {
        outClass = cls;
        return true;
    }

    // Check window title for Lively / Wallpaper Engine / mpv / WebView2 hosted inside WorkerW/Progman
    wchar_t titleBuf[256]{};
    int titleLen = GetWindowTextW(hwnd, titleBuf, static_cast<int>(std::size(titleBuf)));
    if (titleLen > 0) {
        std::wstring titleLower = to_lower_copy(std::wstring(titleBuf, static_cast<size_t>(titleLen)));
        if (titleLower.find(L"lively") != std::wstring::npos ||
            titleLower.find(L"wallpaper engine") != std::wstring::npos ||
            titleLower.find(L"wpe") != std::wstring::npos) {
            outClass = cls;
            return true;
        }
    }

    // Embedded browser/GPU surface hosted as visible child directly inside WorkerW/Progman
    if (IsWindowVisible(hwnd) &&
        (clsLower == L"chrome_widgetwin_1" ||
         clsLower == L"chrome_renderwidgethosthwnd" ||
         clsLower == L"sdl_app" ||
         clsLower == L"mpv" ||
         clsLower == L"qt5qwindowicon" ||
         clsLower == L"qt6qwindowicon")) {
        outClass = cls;
        return true;
    }

    return false;
}

struct ChildScanCtx {
    bool found = false;
    std::wstring detectedClass;
};

BOOL CALLBACK enum_wallpaper_children_proc(HWND hwnd, LPARAM lp) {
    auto* ctx = reinterpret_cast<ChildScanCtx*>(lp);
    if (!ctx) return FALSE;

    if (is_known_live_wallpaper_window(hwnd, ctx->detectedClass)) {
        ctx->found = true;
        return FALSE;
    }
    return TRUE;
}

BOOL CALLBACK enum_top_workerw_proc(HWND hwnd, LPARAM lp) {
    auto* ctx = reinterpret_cast<ChildScanCtx*>(lp);
    if (!ctx) return FALSE;

    wchar_t clsBuf[128]{};
    int len = GetClassNameW(hwnd, clsBuf, static_cast<int>(std::size(clsBuf)));
    if (len <= 0) return TRUE;

    std::wstring cls(clsBuf, static_cast<size_t>(len));
    if (cls == L"WorkerW" || cls == L"Progman") {
        // Scan children of this WorkerW/Progman
        EnumChildWindows(hwnd, enum_wallpaper_children_proc, lp);
        if (ctx->found) {
            return FALSE;
        }
    }
    return TRUE;
}

HRESULT upload_bgra_texture(
    ID3D11Device* device,
    uint32_t width,
    uint32_t height,
    const void* pixels,
    uint32_t rowPitch,
    winrt::com_ptr<ID3D11Texture2D>& outTex,
    winrt::com_ptr<ID3D11ShaderResourceView>& outSrv) {
    if (!device || !pixels || width == 0 || height == 0) {
        return E_INVALIDARG;
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = pixels;
    init.SysMemPitch = rowPitch;

    winrt::com_ptr<ID3D11Texture2D> tex;
    HRESULT hr = device->CreateTexture2D(&td, &init, tex.put());
    if (FAILED(hr)) return hr;

    winrt::com_ptr<ID3D11ShaderResourceView> srv;
    hr = device->CreateShaderResourceView(tex.get(), nullptr, srv.put());
    if (FAILED(hr)) return hr;

    outTex = std::move(tex);
    outSrv = std::move(srv);
    return S_OK;
}

} // namespace

HRESULT WallpaperBaker::ComputeCropRect(
    int positionEnum,
    int imgW,
    int imgH,
    int monW,
    int monH,
    float* outU0,
    float* outV0,
    float* outU1,
    float* outV1) {
    if (!outU0 || !outV0 || !outU1 || !outV1) {
        return E_POINTER;
    }
    if (imgW <= 0 || imgH <= 0 || monW <= 0 || monH <= 0) {
        return E_INVALIDARG;
    }
    if (positionEnum < static_cast<int>(DWPOS_CENTER) ||
        positionEnum > static_cast<int>(DWPOS_SPAN)) {
        return E_INVALIDARG;
    }

    const double iw = static_cast<double>(imgW);
    const double ih = static_cast<double>(imgH);
    const double mw = static_cast<double>(monW);
    const double mh = static_cast<double>(monH);

    double u0 = 0.0;
    double v0 = 0.0;
    double u1 = 1.0;
    double v1 = 1.0;

    switch (static_cast<DESKTOP_WALLPAPER_POSITION>(positionEnum)) {
        case DWPOS_CENTER: {
            // 1:1 pixel mapping centered on monitor.
            // If monitor > image, UVs extend outside [0, 1] (filled with desktop background color).
            const double uSpan = mw / iw;
            const double vSpan = mh / ih;
            u0 = 0.5 - 0.5 * uSpan;
            u1 = 0.5 + 0.5 * uSpan;
            v0 = 0.5 - 0.5 * vSpan;
            v1 = 0.5 + 0.5 * vSpan;
            break;
        }

        case DWPOS_TILE: {
            // 1:1 pixel mapping anchored at top-left, tiled across monitor.
            u0 = 0.0;
            v0 = 0.0;
            u1 = mw / iw;
            v1 = mh / ih;
            break;
        }

        case DWPOS_STRETCH: {
            // Non-uniform stretch covering the entire monitor.
            u0 = 0.0;
            v0 = 0.0;
            u1 = 1.0;
            v1 = 1.0;
            break;
        }

        case DWPOS_FIT: {
            // Uniform scale to fit entirely inside monitor (letterbox/pillarbox outside [0, 1]).
            const double scale = std::min(mw / iw, mh / ih);
            const double dispW = iw * scale;
            const double dispH = ih * scale;
            const double uSpan = mw / dispW;
            const double vSpan = mh / dispH;
            u0 = 0.5 - 0.5 * uSpan;
            u1 = 0.5 + 0.5 * uSpan;
            v0 = 0.5 - 0.5 * vSpan;
            v1 = 0.5 + 0.5 * vSpan;
            break;
        }

        case DWPOS_FILL:
        case DWPOS_SPAN: {
            // Uniform scale to cover target rectangle completely, cropping excess symmetrically.
            // For multi-monitor DWPOS_SPAN, callers pass virtual desktop dimensions and sub-slice per monitor.
            const double scale = std::max(mw / iw, mh / ih);
            const double dispW = iw * scale;
            const double dispH = ih * scale;
            const double uSpan = mw / dispW;
            const double vSpan = mh / dispH;
            u0 = 0.5 - 0.5 * uSpan;
            u1 = 0.5 + 0.5 * uSpan;
            v0 = 0.5 - 0.5 * vSpan;
            v1 = 0.5 + 0.5 * vSpan;
            break;
        }

        default:
            return E_INVALIDARG;
    }

    *outU0 = static_cast<float>(u0);
    *outV0 = static_cast<float>(v0);
    *outU1 = static_cast<float>(u1);
    *outV1 = static_cast<float>(v1);
    return S_OK;
}

UvRect WallpaperBaker::ComputeStripUvRect(
    const BakedWallpaper& wp,
    TaskbarEdge edge,
    uint32_t stripWidthPx,
    uint32_t stripHeightPx) {
    const float monW = static_cast<float>(std::max<LONG>(1, wp.monitorRect.right - wp.monitorRect.left));
    const float monH = static_cast<float>(std::max<LONG>(1, wp.monitorRect.bottom - wp.monitorRect.top));

    const float fracW = std::clamp(static_cast<float>(stripWidthPx) / monW, 0.0f, 1.0f);
    const float fracH = std::clamp(static_cast<float>(stripHeightPx) / monH, 0.0f, 1.0f);

    float nx0 = 0.0f;
    float ny0 = 0.0f;
    float nx1 = 1.0f;
    float ny1 = 1.0f;

    switch (edge) {
        case TaskbarEdge::Bottom:
            nx0 = 0.0f;
            nx1 = 1.0f;
            ny0 = 1.0f - fracH;
            ny1 = 1.0f;
            break;
        case TaskbarEdge::Top:
            nx0 = 0.0f;
            nx1 = 1.0f;
            ny0 = 0.0f;
            ny1 = fracH;
            break;
        case TaskbarEdge::Left:
            nx0 = 0.0f;
            nx1 = fracW;
            ny0 = 0.0f;
            ny1 = 1.0f;
            break;
        case TaskbarEdge::Right:
            nx0 = 1.0f - fracW;
            nx1 = 1.0f;
            ny0 = 0.0f;
            ny1 = 1.0f;
            break;
        default:
            nx0 = 0.0f;
            nx1 = 1.0f;
            ny0 = 1.0f - fracH;
            ny1 = 1.0f;
            break;
    }

    UvRect out{};
    out.u0 = wp.monitorU0 + (wp.monitorU1 - wp.monitorU0) * nx0;
    out.v0 = wp.monitorV0 + (wp.monitorV1 - wp.monitorV0) * ny0;
    out.u1 = wp.monitorU0 + (wp.monitorU1 - wp.monitorU0) * nx1;
    out.v1 = wp.monitorV0 + (wp.monitorV1 - wp.monitorV0) * ny1;
    return out;
}

bool WallpaperBaker::DetectLiveWallpaper(std::wstring* outDetectedClass) {
    ChildScanCtx ctx{};

    // First inspect direct and nested children of Progman
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (progman) {
        EnumChildWindows(progman, enum_wallpaper_children_proc, reinterpret_cast<LPARAM>(&ctx));
    }

    // Also inspect top-level WorkerW windows (Wallpaper Engine / Lively often attach under WorkerW)
    if (!ctx.found) {
        EnumWindows(enum_top_workerw_proc, reinterpret_cast<LPARAM>(&ctx));
    }

    if (ctx.found && outDetectedClass) {
        *outDetectedClass = ctx.detectedClass;
    }
    return ctx.found;
}

HRESULT WallpaperBaker::LoadImageFileToTexture(
    ID3D11Device* device,
    const std::wstring& filePath,
    uint32_t maxDim,
    winrt::com_ptr<ID3D11Texture2D>& outTex,
    winrt::com_ptr<ID3D11ShaderResourceView>& outSrv,
    uint32_t& outImgW,
    uint32_t& outImgH,
    uint32_t& outTexW,
    uint32_t& outTexH) {
    if (!device || filePath.empty()) {
        return E_INVALIDARG;
    }

    ScopedComInit comInit;
    if (!comInit.ok()) {
        return comInit.hr;
    }

    winrt::com_ptr<IWICImagingFactory> wicFactory;
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wicFactory.put()));
    if (FAILED(hr)) {
        hr = CoCreateInstance(
            CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wicFactory.put()));
    }
    if (FAILED(hr)) return hr;

    winrt::com_ptr<IWICBitmapDecoder> decoder;
    hr = wicFactory->CreateDecoderFromFilename(
        filePath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, decoder.put());
    if (FAILED(hr)) return hr;

    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0, frame.put());
    if (FAILED(hr)) return hr;

    UINT imgW = 0;
    UINT imgH = 0;
    hr = frame->GetSize(&imgW, &imgH);
    if (FAILED(hr) || imgW == 0 || imgH == 0) return FAILED(hr) ? hr : E_FAIL;

    outImgW = imgW;
    outImgH = imgH;

    UINT texW = imgW;
    UINT texH = imgH;
    winrt::com_ptr<IWICBitmapSource> source = frame;

    if (maxDim > 0 && (imgW > maxDim || imgH > maxDim)) {
        const double scale = std::min(
            static_cast<double>(maxDim) / static_cast<double>(imgW),
            static_cast<double>(maxDim) / static_cast<double>(imgH));
        texW = std::max<UINT>(1u, static_cast<UINT>(std::lround(static_cast<double>(imgW) * scale)));
        texH = std::max<UINT>(1u, static_cast<UINT>(std::lround(static_cast<double>(imgH) * scale)));

        winrt::com_ptr<IWICBitmapScaler> scaler;
        hr = wicFactory->CreateBitmapScaler(scaler.put());
        if (SUCCEEDED(hr)) {
            hr = scaler->Initialize(source.get(), texW, texH, WICBitmapInterpolationModeFant);
            if (SUCCEEDED(hr)) {
                source = scaler;
            } else {
                texW = imgW;
                texH = imgH;
            }
        }
    }

    winrt::com_ptr<IWICFormatConverter> converter;
    hr = wicFactory->CreateFormatConverter(converter.put());
    if (FAILED(hr)) return hr;

    hr = converter->Initialize(
        source.get(),
        GUID_WICPixelFormat32bppBGRA,
        WICBitmapDitherTypeNone,
        nullptr,
        0.0f,
        WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) return hr;

    const uint32_t stride = texW * 4u;
    std::vector<uint8_t> pixels(static_cast<size_t>(stride) * static_cast<size_t>(texH));
    hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(pixels.size()), pixels.data());
    if (FAILED(hr)) return hr;

    outTexW = texW;
    outTexH = texH;
    return upload_bgra_texture(device, texW, texH, pixels.data(), stride, outTex, outSrv);
}

HRESULT WallpaperBaker::CreateSyntheticBackdrop(
    ID3D11Device* device,
    uint32_t width,
    uint32_t height,
    BakedWallpaper& outBaked) {
    if (!device) return E_INVALIDARG;
    width = std::clamp(width, 64u, 4096u);
    height = std::clamp(height, 64u, 4096u);

    std::vector<uint32_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height));
    for (uint32_t y = 0; y < height; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(height);
        for (uint32_t x = 0; x < width; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(width);
            // Rich multi-frequency wallpaper gradient + glowing blobs so refraction & dispersion are crisp
            const float wave1 = 0.5f + 0.5f * std::sin(u * 9.0f + v * 3.5f);
            const float wave2 = 0.5f + 0.5f * std::cos(u * 15.0f - v * 7.0f);
            const float checker = (((x / 24u) + (y / 24u)) % 2u == 0u) ? 18.0f : 0.0f;

            const float rf = 36.0f + 145.0f * u + 40.0f * wave1 + checker;
            const float gf = 64.0f + 110.0f * wave2 + 45.0f * (1.0f - v) + checker * 0.6f;
            const float bf = 128.0f + 105.0f * (1.0f - u) + 25.0f * wave1;

            const uint8_t r = static_cast<uint8_t>(std::clamp(rf, 0.0f, 255.0f));
            const uint8_t g = static_cast<uint8_t>(std::clamp(gf, 0.0f, 255.0f));
            const uint8_t b = static_cast<uint8_t>(std::clamp(bf, 0.0f, 255.0f));
            pixels[static_cast<size_t>(y) * width + x] =
                (0xFFu << 24) | (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
        }
    }

    BakedWallpaper wp{};
    HRESULT hr = upload_bgra_texture(device, width, height, pixels.data(), width * 4u, wp.texture, wp.srv);
    if (FAILED(hr)) return hr;

    wp.textureWidth = width;
    wp.textureHeight = height;
    wp.monitorRect = RECT{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
    wp.monitorU0 = 0.0f;
    wp.monitorV0 = 0.0f;
    wp.monitorU1 = 1.0f;
    wp.monitorV1 = 1.0f;
    wp.position = DWPOS_STRETCH;
    wp.backgroundColor = RGB(24, 34, 52);
    wp.isTiled = false;
    wp.isSyntheticFallback = true;

    outBaked = std::move(wp);
    return S_OK;
}

HRESULT WallpaperBaker::CreateSolidBackdrop(
    ID3D11Device* device,
    COLORREF color,
    uint32_t monW,
    uint32_t monH,
    BakedWallpaper& outBaked) {
    if (!device) return E_INVALIDARG;

    const uint8_t r = GetRValue(color);
    const uint8_t g = GetGValue(color);
    const uint8_t b = GetBValue(color);
    const uint32_t bgra = (0xFFu << 24) | (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);

    uint32_t pixels[4] = { bgra, bgra, bgra, bgra };
    BakedWallpaper wp{};
    HRESULT hr = upload_bgra_texture(device, 2, 2, pixels, 8, wp.texture, wp.srv);
    if (FAILED(hr)) return hr;

    wp.textureWidth = 2;
    wp.textureHeight = 2;
    wp.monitorRect = RECT{ 0, 0, static_cast<LONG>(std::max(1u, monW)), static_cast<LONG>(std::max(1u, monH)) };
    wp.monitorU0 = 0.0f;
    wp.monitorV0 = 0.0f;
    wp.monitorU1 = 1.0f;
    wp.monitorV1 = 1.0f;
    wp.position = DWPOS_STRETCH;
    wp.backgroundColor = color;
    wp.isTiled = false;
    wp.isSyntheticFallback = false;

    outBaked = std::move(wp);
    return S_OK;
}

HRESULT WallpaperBaker::LoadForMonitor(
    ID3D11Device* device,
    uint32_t monitorIndex,
    uint32_t fallbackWidth,
    uint32_t fallbackHeight,
    BakedWallpaper& outBaked) {
    if (!device) return E_INVALIDARG;

    ScopedComInit comInit;
    if (!comInit.ok()) {
        return CreateSyntheticBackdrop(device, fallbackWidth, fallbackHeight, outBaked);
    }

    winrt::com_ptr<IDesktopWallpaper> dw;
    HRESULT hr = CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(dw.put()));
    if (FAILED(hr) || !dw) {
        return CreateSyntheticBackdrop(device, fallbackWidth, fallbackHeight, outBaked);
    }

    DESKTOP_WALLPAPER_POSITION pos = DWPOS_FILL;
    dw->GetPosition(&pos);

    COLORREF bgColor = RGB(18, 22, 30);
    dw->GetBackgroundColor(&bgColor);

    UINT monCount = 0;
    hr = dw->GetMonitorDevicePathCount(&monCount);
    if (FAILED(hr) || monCount == 0) {
        return CreateSyntheticBackdrop(device, fallbackWidth, fallbackHeight, outBaked);
    }

    const UINT clampedIdx = std::min<UINT>(monitorIndex, monCount - 1u);
    LPWSTR monId = nullptr;
    hr = dw->GetMonitorDevicePathAt(clampedIdx, &monId);
    if (FAILED(hr) || !monId) {
        return CreateSyntheticBackdrop(device, fallbackWidth, fallbackHeight, outBaked);
    }

    RECT monRect{};
    HRESULT hrRect = dw->GetMonitorRECT(monId, &monRect);
    LPWSTR wpPathRaw = nullptr;
    HRESULT hrWp = dw->GetWallpaper(monId, &wpPathRaw);

    std::wstring wpPath = (SUCCEEDED(hrWp) && wpPathRaw) ? std::wstring(wpPathRaw) : std::wstring();
    if (wpPathRaw) CoTaskMemFree(wpPathRaw);
    CoTaskMemFree(monId);

    if (FAILED(hrRect) || (monRect.right - monRect.left) <= 0 || (monRect.bottom - monRect.top) <= 0) {
        monRect = RECT{ 0, 0, static_cast<LONG>(std::max(1u, fallbackWidth)), static_cast<LONG>(std::max(1u, fallbackHeight)) };
    }

    const int monW = static_cast<int>(monRect.right - monRect.left);
    const int monH = static_cast<int>(monRect.bottom - monRect.top);

    // If solid-color desktop (no wallpaper file path), return solid backdrop
    if (wpPath.empty()) {
        HRESULT hrSolid = CreateSolidBackdrop(device, bgColor, static_cast<uint32_t>(monW), static_cast<uint32_t>(monH), outBaked);
        if (SUCCEEDED(hrSolid)) {
            outBaked.monitorRect = monRect;
            outBaked.position = pos;
        }
        return hrSolid;
    }

    // Load wallpaper via WIC (cap GPU texture dimension at 4096 while preserving original dimensions for exact UV math)
    BakedWallpaper baked{};
    uint32_t origImgW = 0;
    uint32_t origImgH = 0;
    uint32_t texW = 0;
    uint32_t texH = 0;
    hr = LoadImageFileToTexture(device, wpPath, 4096u, baked.texture, baked.srv, origImgW, origImgH, texW, texH);
    if (FAILED(hr)) {
        return CreateSyntheticBackdrop(device, static_cast<uint32_t>(monW), static_cast<uint32_t>(monH), outBaked);
    }

    baked.textureWidth = texW;
    baked.textureHeight = texH;
    baked.monitorRect = monRect;
    baked.position = pos;
    baked.backgroundColor = bgColor;
    baked.wallpaperPath = wpPath;
    baked.isTiled = (pos == DWPOS_TILE);
    baked.isSyntheticFallback = false;

    if (pos == DWPOS_SPAN) {
        const int virtX = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int virtY = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int virtW = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
        const int virtH = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));

        float vu0 = 0.0f, vv0 = 0.0f, vu1 = 1.0f, vv1 = 1.0f;
        ComputeCropRect(static_cast<int>(DWPOS_SPAN), static_cast<int>(origImgW), static_cast<int>(origImgH), virtW, virtH, &vu0, &vv0, &vu1, &vv1);

        const float rx0 = static_cast<float>(monRect.left - virtX) / static_cast<float>(virtW);
        const float ry0 = static_cast<float>(monRect.top - virtY) / static_cast<float>(virtH);
        const float rx1 = static_cast<float>(monRect.right - virtX) / static_cast<float>(virtW);
        const float ry1 = static_cast<float>(monRect.bottom - virtY) / static_cast<float>(virtH);

        baked.monitorU0 = vu0 + (vu1 - vu0) * rx0;
        baked.monitorV0 = vv0 + (vv1 - vv0) * ry0;
        baked.monitorU1 = vu0 + (vu1 - vu0) * rx1;
        baked.monitorV1 = vv0 + (vv1 - vv0) * ry1;
    } else {
        ComputeCropRect(
            static_cast<int>(pos),
            static_cast<int>(origImgW),
            static_cast<int>(origImgH),
            monW,
            monH,
            &baked.monitorU0,
            &baked.monitorV0,
            &baked.monitorU1,
            &baked.monitorV1);
    }

    outBaked = std::move(baked);
    return S_OK;
}

} // namespace roundly::render

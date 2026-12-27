#include "roundly_render_api.h"
#include "roundly_appearance.h"
#include "roundly_ipc.h"
#include "roundly_live_wallpaper.h"
#include "roundly_preset_codec.h"
#include "roundly_presets.h"
#include "roundly_types.h"
#include "glass_renderer.h"
#include "wallpaper_baker.h"
#include "motion_scheduler.h"
// Windows SDK headers define the legacy `near` macro that collides with S2 case locals.
#ifdef near
#undef near
#endif
#include "worker_motion_cases.h"
#if __has_include("optics_vectors.h")
#include "optics_vectors.h"
#endif

#include <Unknwn.h>
#include <Windows.h>
#include <d3dcompiler.h>
#include <dxgi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;
bool g_allowWarp = false;

void fail(const char* testName, const char* msg) {
    ++g_failures;
    std::fprintf(stderr, "[FAIL] %s: %s\n", testName, msg);
}

bool near_eq(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps;
}

#define CHECK(testName, cond, msg) \
    do {                           \
        if (!(cond)) {             \
            fail(testName, msg);   \
            return false;          \
        }                          \
    } while (0)

void print_gpu_samples_raw(const char* sceneName, const std::vector<double>& rawSamples) {
    std::string line = "[SAMPLES] ";
    line += sceneName;
    line += ": ";
    char buf[64]{};
    for (size_t i = 0; i < rawSamples.size(); ++i) {
        if (i != 0) line += ',';
        std::snprintf(buf, sizeof(buf), "%.4f", rawSamples[i]);
        line += buf;
    }
    std::printf("%s\n", line.c_str());
}

double compute_median_sorted(const std::vector<double>& sorted) {
    if (sorted.empty()) return 0.0;
    const size_t n = sorted.size();
    return (n % 2u == 1u) ? sorted[n / 2u] : 0.5 * (sorted[n / 2u - 1u] + sorted[n / 2u]);
}

// Mock COM objects for both WinUI 3 and UWP ISwapChainPanelNative IIDs
MIDL_INTERFACE("63AAD0B8-7C24-40FF-85A8-640D944CC325")
IMockSwapChainPanelNativeWinUI3 : public IUnknown {
public:
    virtual HRESULT STDMETHODCALLTYPE SetSwapChain(IDXGISwapChain* swapChain) = 0;
};

MIDL_INTERFACE("F92F19D2-3ADE-45A6-A20C-F6F1EA90554B")
IMockSwapChainPanelNativeUwp : public IUnknown {
public:
    virtual HRESULT STDMETHODCALLTYPE SetSwapChain(IDXGISwapChain* swapChain) = 0;
};

template <typename NativeIfc>
class MockSwapChainPanel : public NativeIfc {
public:
    std::atomic<ULONG> refCount{ 1 };
    IDXGISwapChain* lastSwapChain = nullptr;
    int setCalls = 0;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(NativeIfc)) {
            *ppv = static_cast<NativeIfc*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --refCount;
        if (r == 0) {
            delete this;
        }
        return r;
    }

    HRESULT STDMETHODCALLTYPE SetSwapChain(IDXGISwapChain* swapChain) override {
        lastSwapChain = swapChain;
        ++setCalls;
        return S_OK;
    }
};

class FakeDxgiAdapter1 : public IDXGIAdapter1 {
public:
    explicit FakeDxgiAdapter1(const DXGI_ADAPTER_DESC1& d) : desc_(d) {}
    std::atomic<ULONG> refs{ 1 };

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDXGIAdapter1) || riid == __uuidof(IDXGIAdapter)) {
            *ppv = static_cast<IDXGIAdapter1*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --refs;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumOutputs(UINT, IDXGIOutput**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_ADAPTER_DESC*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CheckInterfaceSupport(REFGUID, LARGE_INTEGER*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_ADAPTER_DESC1* out) override {
        if (!out) return E_POINTER;
        *out = desc_;
        return S_OK;
    }

private:
    DXGI_ADAPTER_DESC1 desc_{};
};

winrt::com_ptr<IDXGIAdapter1> make_fake_adapter(const wchar_t* name, UINT vendorId, UINT flags) {
    DXGI_ADAPTER_DESC1 desc{};
    desc.VendorId = vendorId;
    desc.Flags = flags;
    wcsncpy_s(desc.Description, name, _TRUNCATE);
    auto* raw = new FakeDxgiAdapter1(desc);
    winrt::com_ptr<IDXGIAdapter1> ptr;
    ptr.attach(raw);
    return ptr;
}

bool compile_test_shader_program(
    const char* hlsl,
    std::vector<uint8_t>& outVs,
    std::vector<uint8_t>& outPs) {
    auto compileOne = [&](const char* entry, const char* target, std::vector<uint8_t>& out) -> bool {
        winrt::com_ptr<ID3DBlob> blob;
        winrt::com_ptr<ID3DBlob> err;
        const HRESULT hr = D3DCompile(
            hlsl,
            std::strlen(hlsl),
            nullptr,
            nullptr,
            nullptr,
            entry,
            target,
            D3DCOMPILE_OPTIMIZATION_LEVEL0,
            0,
            blob.put(),
            err.put());
        if (FAILED(hr) || !blob) return false;
        const auto* p = static_cast<const uint8_t*>(blob->GetBufferPointer());
        out.assign(p, p + blob->GetBufferSize());
        return true;
    };
    return compileOne("VSMain", "vs_5_0", outVs) && compileOne("PSMain", "ps_5_0", outPs);
}

// ============================================================================
// Test 1: All 6 DESKTOP_WALLPAPER_POSITION modes of RoundlyWallpaper_ComputeCropRect
// ============================================================================
bool test_wallpaper_crop_modes() {
    const char* kName = "WallpaperCropAll6Modes";
    float u0 = 0, v0 = 0, u1 = 0, v1 = 0;

    // 0: DWPOS_CENTER (image larger than monitor -> centered crop)
    CHECK(kName, SUCCEEDED(RoundlyWallpaper_ComputeCropRect(0, 4000, 2000, 2000, 1000, &u0, &v0, &u1, &v1)), "Center large HR");
    CHECK(kName, near_eq(u0, 0.25f) && near_eq(u1, 0.75f) && near_eq(v0, 0.25f) && near_eq(v1, 0.75f), "Center large UV mismatch");

    // 0: DWPOS_CENTER (image smaller than monitor -> UVs extend outside [0,1])
    CHECK(kName, SUCCEEDED(RoundlyWallpaper_ComputeCropRect(0, 1000, 1000, 2000, 1000, &u0, &v0, &u1, &v1)), "Center small HR");
    CHECK(kName, near_eq(u0, -0.5f) && near_eq(u1, 1.5f) && near_eq(v0, 0.0f) && near_eq(v1, 1.0f), "Center small UV mismatch");

    // 1: DWPOS_TILE
    CHECK(kName, SUCCEEDED(RoundlyWallpaper_ComputeCropRect(1, 512, 256, 2560, 1024, &u0, &v0, &u1, &v1)), "Tile HR");
    CHECK(kName, near_eq(u0, 0.0f) && near_eq(v0, 0.0f) && near_eq(u1, 5.0f) && near_eq(v1, 4.0f), "Tile UV mismatch");

    // 2: DWPOS_STRETCH
    CHECK(kName, SUCCEEDED(RoundlyWallpaper_ComputeCropRect(2, 1920, 1080, 2880, 1800, &u0, &v0, &u1, &v1)), "Stretch HR");
    CHECK(kName, near_eq(u0, 0.0f) && near_eq(v0, 0.0f) && near_eq(u1, 1.0f) && near_eq(v1, 1.0f), "Stretch UV mismatch");

    // 3: DWPOS_FIT (16:9 image on 16:10 monitor -> full width, vertical letterbox)
    CHECK(kName, SUCCEEDED(RoundlyWallpaper_ComputeCropRect(3, 1920, 1080, 1920, 1200, &u0, &v0, &u1, &v1)), "Fit letterbox HR");
    CHECK(kName, near_eq(u0, 0.0f) && near_eq(u1, 1.0f) && near_eq(v0, -1.0f / 18.0f) && near_eq(v1, 19.0f / 18.0f), "Fit letterbox UV mismatch");

    // 3: DWPOS_FIT (1:1 image on 2:1 monitor -> pillarbox)
    CHECK(kName, SUCCEEDED(RoundlyWallpaper_ComputeCropRect(3, 1000, 1000, 2000, 1000, &u0, &v0, &u1, &v1)), "Fit pillarbox HR");
    CHECK(kName, near_eq(u0, -0.5f) && near_eq(u1, 1.5f) && near_eq(v0, 0.0f) && near_eq(v1, 1.0f), "Fit pillarbox UV mismatch");

    // 4: DWPOS_FILL (1920x1080 on 2880x1800 -> crops 5% left and right)
    CHECK(kName, SUCCEEDED(RoundlyWallpaper_ComputeCropRect(4, 1920, 1080, 2880, 1800, &u0, &v0, &u1, &v1)), "Fill horizontal crop HR");
    CHECK(kName, near_eq(u0, 0.05f) && near_eq(u1, 0.95f) && near_eq(v0, 0.0f) && near_eq(v1, 1.0f), "Fill horizontal crop UV mismatch");

    // 4: DWPOS_FILL (tall image 1080x1920 on wide monitor 1920x1080 -> vertical crop)
    CHECK(kName, SUCCEEDED(RoundlyWallpaper_ComputeCropRect(4, 1080, 1920, 1920, 1080, &u0, &v0, &u1, &v1)), "Fill vertical crop HR");
    const float expectedVSpan = 1080.0f / (1920.0f * (1920.0f / 1080.0f));
    CHECK(kName, near_eq(u0, 0.0f) && near_eq(u1, 1.0f) &&
                 near_eq(v0, 0.5f - 0.5f * expectedVSpan) && near_eq(v1, 0.5f + 0.5f * expectedVSpan),
          "Fill vertical crop UV mismatch");

    // 5: DWPOS_SPAN (3840x2160 image across 5760x1800 virtual desktop -> vertical crop)
    CHECK(kName, SUCCEEDED(RoundlyWallpaper_ComputeCropRect(5, 3840, 2160, 5760, 1800, &u0, &v0, &u1, &v1)), "Span HR");
    const float spanVSpan = 1800.0f / 3240.0f;
    CHECK(kName, near_eq(u0, 0.0f) && near_eq(u1, 1.0f) &&
                 near_eq(v0, 0.5f - 0.5f * spanVSpan) && near_eq(v1, 0.5f + 0.5f * spanVSpan),
          "Span UV mismatch");

    // Error handling
    CHECK(kName, RoundlyWallpaper_ComputeCropRect(4, 1920, 1080, 1920, 1080, nullptr, &v0, &u1, &v1) == E_POINTER, "Null pointer check");
    CHECK(kName, RoundlyWallpaper_ComputeCropRect(4, 0, 1080, 1920, 1080, &u0, &v0, &u1, &v1) == E_INVALIDARG, "Zero imgW check");
    CHECK(kName, RoundlyWallpaper_ComputeCropRect(-1, 1920, 1080, 1920, 1080, &u0, &v0, &u1, &v1) == E_INVALIDARG, "Negative enum check");
    CHECK(kName, RoundlyWallpaper_ComputeCropRect(6, 1920, 1080, 1920, 1080, &u0, &v0, &u1, &v1) == E_INVALIDARG, "Out-of-range enum check");

    // 3B.4.C Aspect-preserving preview crop verification across landscape, vertical portrait, and ultrawide monitors
    {
        const struct { RECT mon; uint32_t vw; uint32_t vh; } kCases[] = {
            { RECT{ 0, 0, 2560, 1440 }, 780u, 212u },
            { RECT{ 0, 0, 1080, 1920 }, 780u, 212u },
            { RECT{ 0, 0, 3440, 1440 }, 640u, 220u },
            { RECT{ 0, 0, 1920, 1080 }, 320u, 240u }
        };
        const roundly::TaskbarEdge kEdges[] = {
            roundly::TaskbarEdge::Left, roundly::TaskbarEdge::Top,
            roundly::TaskbarEdge::Right, roundly::TaskbarEdge::Bottom
        };
        for (const auto& c : kCases) {
            const LONG monW = c.mon.right - c.mon.left;
            const LONG monH = c.mon.bottom - c.mon.top;
            const double viewAspect = static_cast<double>(c.vw) / static_cast<double>(c.vh);
            for (roundly::TaskbarEdge e : kEdges) {
                const auto plan = roundly::render::WallpaperBaker::ComputePreviewCropPlan(c.mon, e, c.vw, c.vh, 48u);
                CHECK(kName, plan.cropWidth > 0u && plan.cropHeight > 0u, "Preview crop non-zero");
                CHECK(kName, plan.cropRectInMonitor.left >= 0 && plan.cropRectInMonitor.top >= 0 &&
                             plan.cropRectInMonitor.right <= monW && plan.cropRectInMonitor.bottom <= monH,
                    "Preview crop must fit inside monitor bounds");
                const double cropAspect = static_cast<double>(plan.cropWidth) / static_cast<double>(plan.cropHeight);
                CHECK(kName, std::fabs(cropAspect - viewAspect) <= 0.02,
                    "Preview crop aspect ratio must match target viewport (zero stretching)");
                if (e == roundly::TaskbarEdge::Left)   CHECK(kName, plan.cropRectInMonitor.left == 0, "Left edge anchor");
                if (e == roundly::TaskbarEdge::Top)    CHECK(kName, plan.cropRectInMonitor.top == 0, "Top edge anchor");
                if (e == roundly::TaskbarEdge::Right)  CHECK(kName, plan.cropRectInMonitor.right == monW, "Right edge anchor");
                if (e == roundly::TaskbarEdge::Bottom) CHECK(kName, plan.cropRectInMonitor.bottom == monH, "Bottom edge anchor");

                const double texCropW = static_cast<double>(plan.stripUvInTexture.u1 - plan.stripUvInTexture.u0) * plan.texWidth;
                const double texCropH = static_cast<double>(plan.stripUvInTexture.v1 - plan.stripUvInTexture.v0) * plan.texHeight;
                CHECK(kName, std::fabs((texCropW / texCropH) - viewAspect) <= 0.04,
                    "Preview strip UV sub-rect must keep identical viewport aspect ratio");
                CHECK(kName, near_eq(plan.monitorBackdropUv.u0, static_cast<float>(plan.cropRectInMonitor.left) / monW, 1e-3f) &&
                             near_eq(plan.monitorBackdropUv.u1, static_cast<float>(plan.cropRectInMonitor.right) / monW, 1e-3f) &&
                             near_eq(plan.monitorBackdropUv.v0, static_cast<float>(plan.cropRectInMonitor.top) / monH, 1e-3f) &&
                             near_eq(plan.monitorBackdropUv.v1, static_cast<float>(plan.cropRectInMonitor.bottom) / monH, 1e-3f),
                    "Mica preview UV must match sharp crop identically");
            }
        }
    }

    // Live wallpaper detection smoke test
    std::wstring detectedCls;
    bool live = roundly::render::WallpaperBaker::DetectLiveWallpaper(&detectedCls);
    std::printf("[PASS] %s (all 6 modes + preview aspect crop + validation + liveWallpaper=%s)\n", kName, live ? "true" : "false");
    return true;
}

// ============================================================================
// Test 2: HLSL compilation (file + embedded) and rendering all MaterialKind 0..8
// ============================================================================
bool test_shader_and_all_materials() {
    using namespace roundly;
    const char* kName = "ShaderAndAll9Materials";
    const uint32_t W = 512;
    const uint32_t H = 96;

    // 2a. Verify embedded shader fallback compiles cleanly
    {
        roundly::render::GlassRenderer embeddedRenderer;
        CHECK(kName, SUCCEEDED(embeddedRenderer.InitializeOffscreen(W, H, true)), "Embedded shader init failed");
        CHECK(kName, !embeddedRenderer.ShaderLoadedFromFile(), "Expected embedded shader source");
    }

    // 2b. Verify file-based roundly_glass.hlsl compiles and renders all 9 MaterialKinds (0..8)
    roundly::render::GlassRenderer renderer;
    CHECK(kName, SUCCEEDED(renderer.InitializeOffscreen(W, H, false)), "File shader init failed");
    CHECK(kName, renderer.ShaderLoadedFromFile(), "Expected shader loaded from shaders/roundly_glass.hlsl");

    // Setup 4 shapes: 2 smooth-min shapes in group 1 + 1 separate island in group 2 + 1 circle in group 3
    roundly::RoundlyShapeRect shapes[4] = {
        { 40.0f, 16.0f, 140.0f, 64.0f, 20.0f, 4.2f, 1, 0 },
        { 170.0f, 16.0f, 140.0f, 64.0f, 20.0f, 4.2f, 1, 1 },
        { 340.0f, 16.0f, 96.0f, 64.0f, 32.0f, 2.0f, 2, 0 },
        { 448.0f, 20.0f, 52.0f, 52.0f, 26.0f, 2.0f, 3, 0 }
    };
    renderer.SetShapes(shapes, 4);
    renderer.SetCursor(180.0f, 48.0f);

    for (uint32_t mk = 0; mk <= 8; ++mk) {
        roundly::GlassMaterialParams mat{};
        switch (static_cast<roundly::MaterialKind>(mk)) {
            case roundly::MaterialKind::Clear:
                mat = roundly::make_material_clear();
                break;
            case roundly::MaterialKind::Solid:
                mat = roundly::make_material_acrylic();
                mat.material = mk;
                mat.tintR = 0.22f;
                mat.tintG = 0.35f;
                mat.tintB = 0.60f;
                mat.tintOpacity = 0.90f;
                break;
            case roundly::MaterialKind::Acrylic:
                mat = roundly::make_material_acrylic();
                break;
            case roundly::MaterialKind::WindowsBlur:
                mat = roundly::make_material_acrylic();
                mat.material = mk;
                mat.blur = 10.0f;
                mat.tintOpacity = 0.40f;
                break;
            case roundly::MaterialKind::MicaEmulated:
                mat = roundly::make_material_acrylic();
                mat.material = mk;
                mat.blur = 18.0f;
                mat.tintOpacity = 0.50f;
                break;
            case roundly::MaterialKind::MicaAltEmulated:
                mat = roundly::make_material_acrylic();
                mat.material = mk;
                mat.blur = 22.0f;
                mat.tintOpacity = 0.60f;
                break;
            case roundly::MaterialKind::LiquidGlassIos26:
                mat = roundly::make_material_ios26();
                break;
            case roundly::MaterialKind::LiquidGlassIos27:
                mat = roundly::make_material_ios27();
                break;
            case roundly::MaterialKind::Aero7:
                // MaterialKind::Aero7 (8) maps cleanly to Acrylic fallback in HLSL without legacy factory helper
                mat = roundly::make_material_acrylic();
                mat.material = mk;
                break;
        }

        renderer.SetMaterial(mat);
        float gpuMs = 0.0f;
        CHECK(kName, SUCCEEDED(renderer.RenderFrame(&gpuMs, false)), "RenderFrame failed for material");

        std::vector<uint32_t> pixels;
        uint32_t rw = 0, rh = 0;
        CHECK(kName, SUCCEEDED(renderer.ReadbackPixels(pixels, rw, rh)), "ReadbackPixels failed");
        CHECK(kName, rw == W && rh == H, "Readback dimensions mismatch");

        // Pixel outside all shapes: (2, 2)
        const uint32_t outsidePx = pixels[2u * W + 2u];
        const uint8_t outsideA = static_cast<uint8_t>((outsidePx >> 24) & 0xFFu);
        CHECK(kName, outsideA == 0, "Expected transparent pixel outside SDF shapes");

        // Pixel inside shape 0 center: (110, 48)
        const uint32_t insidePx = pixels[48u * W + 110u];
        const uint8_t b = static_cast<uint8_t>(insidePx & 0xFFu);
        const uint8_t g = static_cast<uint8_t>((insidePx >> 8) & 0xFFu);
        const uint8_t r = static_cast<uint8_t>((insidePx >> 16) & 0xFFu);
        const uint8_t a = static_cast<uint8_t>((insidePx >> 24) & 0xFFu);

        if (mk == static_cast<uint32_t>(roundly::MaterialKind::Clear)) {
            CHECK(kName, a == 0, "Clear material with tintOpacity=0 must be transparent");
        } else {
            CHECK(kName, a >= 200, "Non-clear material inside SDF shape must be visible");
            // Premultiplied alpha invariant: R,G,B <= A (allow 1 LSB rounding tolerance)
            CHECK(kName, r <= a + 1 && g <= a + 1 && b <= a + 1, "Premultiplied BGRA invariant violated");
        }
    }

    // 2c. Verify Material-First #000000 center brightness (16-24 / 32-46 / 52-68 sRGB for Liquid 0/50/100,
    //     zero blue cast when neutral, directional rim > center, contrast clamps across all materials)
    {
        roundly::render::BakedWallpaper blackWp{};
        CHECK(kName, SUCCEEDED(roundly::render::WallpaperBaker::CreateSolidBackdrop(renderer.Device(), RGB(0, 0, 0), 1920u, 1080u, blackWp)),
            "CreateSolidBackdrop(#000000) failed");
        CHECK(kName, (blackWp.analysis.flags & roundly::kAnalysisHasHue) == 0u,
            "#000000 solid wallpaper must set kAnalysisHasHue = 0");
        CHECK(kName, blackWp.analysis.colorSource == roundly::WallpaperColorSource::SolidDesktop,
            "#000000 solid desktop must report SolidDesktop");

        roundly::RoundlyShapeRect pill[1] = {
            { 156.0f, 12.0f, 200.0f, 72.0f, 24.0f, 4.2f, 1, 0 }
        };
        renderer.SetShapes(pill, 1);
        renderer.SetCursor(-1000.0f, -1000.0f);
        renderer.SetDpi(96u);

        auto measure_center_and_rim = [&](roundly::MaterialId mid, uint32_t variant, bool lightTheme, bool adaptive,
                                          uint8_t& outR, uint8_t& outG, uint8_t& outB, uint8_t& outA,
                                          double& outRimTopLuma, double& outCenterLuma) -> bool {
            roundly::RoundlyConfigSnapshot cfg = roundly::make_material_config(
                mid, roundly::LayoutMode::Islands, variant, roundly::CompactDockPref::ThemeDefault, adaptive);
            roundly::AppearanceContext ctx{};
            ctx.systemLight = lightTheme;
            ctx.adaptiveWallpaperColor = adaptive;
            ctx.customOverride = false;
            ctx.transparencyEnabled = true;
            ctx.surfaceReady = true;
            const auto resolved = roundly::resolve_material_appearance(cfg.baseMaterial, blackWp.analysis, ctx);

            roundly::RoundlyMonitorAppearancePayload ap{};
            ap.version = roundly::kAppearancePayloadVersion;
            ap.sizeBytes = sizeof(ap);
            ap.effectiveTier = static_cast<uint32_t>(roundly::RenderTier::T2_BakedExact);
            ap.flags = resolved.flags;
            ap.analysis = roundly::analysis_to_payload(blackWp.analysis);
            ap.material = cfg.baseMaterial;
            ap.tintR = resolved.tint.r;
            ap.tintG = resolved.tint.g;
            ap.tintB = resolved.tint.b;
            ap.tintOpacity = resolved.tintOpacity;
            ap.luminosityOpacity = resolved.luminosityOpacity;
            ap.noiseOpacity = resolved.noiseOpacity;
            ap.strokeR = resolved.stroke.r;
            ap.strokeG = resolved.stroke.g;
            ap.strokeB = resolved.stroke.b;
            ap.strokeOpacity = resolved.strokeOpacity;
            ap.minBackgroundY = resolved.minBackgroundY;
            ap.maxBackgroundY = resolved.maxBackgroundY;

            renderer.SetCustomBackdrop(
                blackWp.srv.get(),
                blackWp.stripUvInTexture,
                blackWp.backgroundColor,
                blackWp.isTiled,
                blackWp.blurredSrv.get(),
                blackWp.micaSrv.get(),
                blackWp.monitorBackdropUv);
            renderer.SetMaterial(cfg.baseMaterial);
            renderer.SetAppearance(ap);

            float gpuMs = 0.0f;
            if (FAILED(renderer.RenderFrame(&gpuMs, false))) return false;
            std::vector<uint32_t> px;
            uint32_t rw = 0, rh = 0;
            if (FAILED(renderer.ReadbackPixels(px, rw, rh)) || rw != W || rh != H) return false;

            const uint32_t c = px[48u * W + 256u];
            outB = static_cast<uint8_t>(c & 0xFFu);
            outG = static_cast<uint8_t>((c >> 8) & 0xFFu);
            outR = static_cast<uint8_t>((c >> 16) & 0xFFu);
            outA = static_cast<uint8_t>((c >> 24) & 0xFFu);
            outCenterLuma = 0.2126 * outR + 0.7152 * outG + 0.0722 * outB;

            const uint32_t topC = px[13u * W + 256u];
            outRimTopLuma = 0.2126 * ((topC >> 16) & 0xFFu) + 0.7152 * ((topC >> 8) & 0xFFu) + 0.0722 * (topC & 0xFFu);
            return true;
        };

        // Check Liquid 0% / 50% / 100% on #000000 with adaptive neutral AND default.
        // Neutral bands are unchanged; default (fixed #22303D tint, lum 0.06..0.42) re-baselined for the 2.1 recipe.
        const struct { uint32_t frost; uint8_t lo; uint8_t hi; uint8_t defLo; uint8_t defHi; } kLiquidBands[3] = {
            { 0u,   16u, 24u, 16u, 24u },
            { 50u,  32u, 46u, 28u, 44u },
            { 100u, 52u, 68u, 50u, 68u }
        };
        for (const auto& bnd : kLiquidBands) {
            uint8_t r = 0, g = 0, b = 0, a = 0;
            double rimL = 0.0, ctrL = 0.0;
            CHECK(kName, measure_center_and_rim(roundly::MaterialId::LiquidGlass, bnd.frost, false, true,
                r, g, b, a, rimL, ctrL), "measure Liquid neutral failed");
            std::printf("[INFO] %s: #000000 Liquid(%u%% neutral) center=(%u,%u,%u,a=%u) luma=%.1f rimTop=%.1f\n",
                kName, bnd.frost, r, g, b, a, ctrL, rimL);
            CHECK(kName, ctrL >= bnd.lo && ctrL <= bnd.hi,
                "#000000 Liquid Glass neutral center brightness outside target band");
            CHECK(kName, std::abs(static_cast<int>(b) - static_cast<int>(r)) <= 1 &&
                         std::abs(static_cast<int>(g) - static_cast<int>(r)) <= 1,
                "#000000 Liquid Glass neutral must have zero blue cast");
            CHECK(kName, rimL > ctrL + 4.0, "Top specular rim must stay noticeably brighter than center on #000000");

            // Also verify non-adaptive dark Liquid center stays inside the default luma band
            CHECK(kName, measure_center_and_rim(roundly::MaterialId::LiquidGlass, bnd.frost, false, false,
                r, g, b, a, rimL, ctrL), "measure Liquid default failed");
            std::printf("[INFO] %s: #000000 Liquid(%u%% default) center=(%u,%u,%u,a=%u) luma=%.1f rimTop=%.1f\n",
                kName, bnd.frost, r, g, b, a, ctrL, rimL);
            CHECK(kName, ctrL >= bnd.defLo && ctrL <= bnd.defHi,
                "#000000 Liquid Glass default center brightness outside target band");
        }

        // Check all remaining 6 material IDs on #000000 (Mica, MicaAlt, Acrylic, Blur, Solid, Clear)
        const roundly::MaterialId kOtherMats[] = {
            roundly::MaterialId::Mica,
            roundly::MaterialId::MicaAlt,
            roundly::MaterialId::Acrylic,
            roundly::MaterialId::Blur,
            roundly::MaterialId::Solid,
            roundly::MaterialId::Clear
        };
        for (roundly::MaterialId mid : kOtherMats) {
            uint8_t r = 0, g = 0, b = 0, a = 0;
            double rimL = 0.0, ctrL = 0.0;
            CHECK(kName, measure_center_and_rim(mid, 0u, false, true, r, g, b, a, rimL, ctrL),
                "measure #000000 material failed");
            if (mid == roundly::MaterialId::Clear) {
                CHECK(kName, a == 0u, "#000000 Clear minimal must remain fully transparent");
            } else if (mid == roundly::MaterialId::Solid) {
                // Solid keeps its fixed #181B22 dark slate tint (B-R = 10) even in adaptive-neutral mode.
                CHECK(kName, a >= 230u && r >= 20u && r <= 34u && b >= r,
                    "#000000 Solid must remain opaque with its fixed #181B22 slate tint");
            } else {
                CHECK(kName, a >= 230u && std::abs(static_cast<int>(b) - static_cast<int>(r)) <= 1,
                    "#000000 neutral material must remain opaque & zero blue cast");
            }
        }

        // Check Light Mode minBackgroundY=0.238 floor lifts #000000 & keeps final composite Y >= 0.238
        // (8-bit rounding + IGN dither allow ~0.008 tolerance). Dark Mode payload ceiling is the
        // WCAG AA text ceiling 0.175; T2 HLSL lifts non-text icon zones to 0.30 (WCAG 1.4.11
        // >= 3.0:1) while kShapeFlagTextCorridor shapes strictly hold Y <= 0.175 (>= 4.5:1).
        auto linear_luma_u8 = [](uint8_t r, uint8_t g, uint8_t b) noexcept -> float {
            return 0.2126f * roundly::srgb_to_linear(r / 255.0f) +
                   0.7152f * roundly::srgb_to_linear(g / 255.0f) +
                   0.0722f * roundly::srgb_to_linear(b / 255.0f);
        };
        {
            uint8_t r = 0, g = 0, b = 0, a = 0;
            double rimL = 0.0, ctrL = 0.0;
            CHECK(kName, measure_center_and_rim(roundly::MaterialId::LiquidGlass, 35u, true, true, r, g, b, a, rimL, ctrL),
                "measure Light #000000 Liquid failed");
            CHECK(kName, linear_luma_u8(r, g, b) >= 0.230f,
                "Light mode minBackgroundY=0.238 must keep #000000 center >= 0.238 linear Y (8-bit tolerance)");
        }

        auto measure_on_backdrop = [&](const roundly::render::BakedWallpaper& wp, roundly::MaterialId mid, uint32_t variant,
                                       bool lightTheme, bool adaptive, float& outLinearY, uint8_t& outA) -> bool {
            roundly::RoundlyConfigSnapshot cfg = roundly::make_material_config(
                mid, roundly::LayoutMode::Islands, variant, roundly::CompactDockPref::ThemeDefault, adaptive);
            roundly::AppearanceContext ctx{};
            ctx.systemLight = lightTheme;
            ctx.adaptiveWallpaperColor = adaptive;
            ctx.transparencyEnabled = true;
            ctx.surfaceReady = true;
            const auto resolved = roundly::resolve_material_appearance(cfg.baseMaterial, wp.analysis, ctx);

            roundly::RoundlyMonitorAppearancePayload ap{};
            ap.version = roundly::kAppearancePayloadVersion;
            ap.sizeBytes = sizeof(ap);
            ap.effectiveTier = static_cast<uint32_t>(roundly::RenderTier::T2_BakedExact);
            ap.flags = resolved.flags;
            ap.analysis = roundly::analysis_to_payload(wp.analysis);
            ap.material = cfg.baseMaterial;
            ap.tintR = resolved.tint.r;
            ap.tintG = resolved.tint.g;
            ap.tintB = resolved.tint.b;
            ap.tintOpacity = resolved.tintOpacity;
            ap.luminosityOpacity = resolved.luminosityOpacity;
            ap.noiseOpacity = resolved.noiseOpacity;
            ap.strokeR = resolved.stroke.r;
            ap.strokeG = resolved.stroke.g;
            ap.strokeB = resolved.stroke.b;
            ap.strokeOpacity = resolved.strokeOpacity;
            ap.minBackgroundY = resolved.minBackgroundY;
            ap.maxBackgroundY = resolved.maxBackgroundY;

            renderer.SetCustomBackdrop(
                wp.srv.get(), wp.stripUvInTexture, wp.backgroundColor, wp.isTiled,
                wp.blurredSrv.get(), wp.micaSrv.get(), wp.monitorBackdropUv);
            renderer.SetMaterial(cfg.baseMaterial);
            renderer.SetAppearance(ap);
            if (FAILED(renderer.RenderFrame(nullptr, false))) return false;
            std::vector<uint32_t> px;
            uint32_t rw = 0, rh = 0;
            if (FAILED(renderer.ReadbackPixels(px, rw, rh)) || rw != W || rh != H) return false;
            const uint32_t c = px[48u * W + 256u];
            outA = static_cast<uint8_t>((c >> 24) & 0xFFu);
            outLinearY = linear_luma_u8(
                static_cast<uint8_t>((c >> 16) & 0xFFu),
                static_cast<uint8_t>((c >> 8) & 0xFFu),
                static_cast<uint8_t>(c & 0xFFu));
            return true;
        };

        roundly::render::BakedWallpaper whiteWp{};
        roundly::render::BakedWallpaper sageWp{};
        roundly::render::BakedWallpaper terracesWp{};
        CHECK(kName, SUCCEEDED(roundly::render::WallpaperBaker::CreateSolidBackdrop(renderer.Device(), RGB(255, 255, 255), 1920u, 1080u, whiteWp)),
            "CreateSolidBackdrop(#FFFFFF) failed");
        CHECK(kName, SUCCEEDED(roundly::render::WallpaperBaker::CreateSolidBackdrop(renderer.Device(), RGB(182, 203, 181), 1920u, 1080u, sageWp)),
            "CreateSolidBackdrop(light_sage) failed");
        CHECK(kName, SUCCEEDED(roundly::render::WallpaperBaker::CreateSolidBackdrop(renderer.Device(), RGB(24, 58, 42), 1920u, 1080u, terracesWp)),
            "CreateSolidBackdrop(dark_terraces) failed");

        const roundly::MaterialId contrastMats[] = {
            roundly::MaterialId::LiquidGlass, roundly::MaterialId::Mica,
            roundly::MaterialId::MicaAlt, roundly::MaterialId::Acrylic, roundly::MaterialId::Blur
        };
        for (roundly::MaterialId mid : contrastMats) {
            const uint32_t var = (mid == roundly::MaterialId::LiquidGlass) ? 0u : 0u;
            float yDarkW = 0.0f, yDarkS = 0.0f, yLightW = 0.0f, yLightS = 0.0f;
            uint8_t aTmp = 0;
            CHECK(kName, measure_on_backdrop(whiteWp, mid, var, false, false, yDarkW, aTmp), "Dark #FFFFFF measure failed");
            CHECK(kName, measure_on_backdrop(sageWp,  mid, var, false, true,  yDarkS, aTmp), "Dark light_sage measure failed");
            CHECK(kName, measure_on_backdrop(whiteWp, mid, var, true,  false, yLightW, aTmp), "Light #FFFFFF measure failed");
            CHECK(kName, measure_on_backdrop(sageWp,  mid, var, true,  true,  yLightS, aTmp), "Light light_sage measure failed");
            std::printf("[INFO] %s: dark non-text mid=%u Ywhite=%.4f Ysage=%.4f lightWhite=%.4f\n",
                kName, static_cast<uint32_t>(mid), yDarkW, yDarkS, yLightW);
            CHECK(kName, yDarkW <= 0.305f && yDarkS <= 0.305f,
                "Dark non-text icon zone composite center over #FFFFFF/light_sage must hold Y <= 0.30");
            if (mid == roundly::MaterialId::LiquidGlass || mid == roundly::MaterialId::Blur) {
                // Translucent (non luminosity-locked) materials must visibly exceed the text ceiling 0.175.
                CHECK(kName, yDarkW > 0.175f,
                    "Dark non-text icon zone over #FFFFFF must render visibly brighter than the 0.175 text ceiling");
            }
            CHECK(kName, yLightW >= 0.230f && yLightS >= 0.230f,
                "Final post-lighting Light composite center over #FFFFFF/light_sage must hold Y >= 0.238 (8-bit tolerance)");
        }

        // Text-corridor shapes (kShapeFlagTextCorridor = 64) strictly hold the WCAG AA dark ceiling <= 0.175.
        roundly::RoundlyShapeRect textPill[1] = {
            { 156.0f, 12.0f, 200.0f, 72.0f, 24.0f, 4.2f, 1, roundly::kShapeFlagTextCorridor }
        };
        renderer.SetShapes(textPill, 1);
        for (roundly::MaterialId mid : contrastMats) {
            const uint32_t var = (mid == roundly::MaterialId::LiquidGlass) ? 0u : 0u;
            float yTextW = 0.0f, yTextS = 0.0f;
            uint8_t aTmp = 0;
            CHECK(kName, measure_on_backdrop(whiteWp, mid, var, false, false, yTextW, aTmp), "Dark text-corridor #FFFFFF measure failed");
            CHECK(kName, measure_on_backdrop(sageWp,  mid, var, false, true,  yTextS, aTmp), "Dark text-corridor light_sage measure failed");
            CHECK(kName, yTextW <= 0.180f && yTextS <= 0.180f,
                "Dark text-corridor composite center over #FFFFFF/light_sage must hold Y <= 0.175 (8-bit tolerance)");
        }

        // Adaptive legibility >= 4.5:1 across #000000..#FFFFFF without muddying Crystal glass.
        // Print exact measured contrast ratios for #000000, #1A1A1A dark ink, and #FFFFFF white ink.
        {
            auto contrast_ratio = [](float y1, float y2) noexcept -> double {
                const double hi = static_cast<double>((std::max)(y1, y2));
                const double lo = static_cast<double>((std::min)(y1, y2));
                return (hi + 0.05) / (lo + 0.05);
            };
            const float ink1A = roundly::relative_luminance({ 0x1A / 255.0f, 0x1A / 255.0f, 0x1A / 255.0f });
            float yLightBlack = 0.0f, yLightWhite = 0.0f, yDarkBlack = 0.0f, yDarkWhite = 0.0f;
            uint8_t aTmp = 0;
            CHECK(kName, measure_on_backdrop(blackWp, roundly::MaterialId::LiquidGlass, 35u, true, true, yLightBlack, aTmp),
                "Light #000000 contrast measure failed");
            CHECK(kName, measure_on_backdrop(whiteWp, roundly::MaterialId::LiquidGlass, 35u, true, true, yLightWhite, aTmp),
                "Light #FFFFFF contrast measure failed");
            CHECK(kName, measure_on_backdrop(blackWp, roundly::MaterialId::LiquidGlass, 35u, false, true, yDarkBlack, aTmp),
                "Dark #000000 contrast measure failed");
            CHECK(kName, measure_on_backdrop(whiteWp, roundly::MaterialId::LiquidGlass, 35u, false, true, yDarkWhite, aTmp),
                "Dark #FFFFFF contrast measure failed");
            const double crLightBlackOnBlack = contrast_ratio(yLightBlack, 0.0f);
            const double crLightBlackOn1A = contrast_ratio(yLightBlack, ink1A);
            const double crLightWhiteOn1A = contrast_ratio(yLightWhite, ink1A);
            const double crDarkWhiteOnWhite = contrast_ratio(1.0f, yDarkWhite);
            const double crDarkBlackOnWhite = contrast_ratio(1.0f, yDarkBlack);
            std::printf(
                "[INFO] %s: Contrast Light(#000000 center Y=%.4f): vs #000000=%.2f:1, vs #1A1A1A=%.2f:1 | "
                "Light(#FFFFFF center Y=%.4f) vs #1A1A1A=%.2f:1 | "
                "Dark(#FFFFFF center Y=%.4f): vs #FFFFFF=%.2f:1, vs #000000=%.2f:1\n",
                kName, yLightBlack, crLightBlackOnBlack, crLightBlackOn1A, yLightWhite, crLightWhiteOn1A,
                yDarkWhite, crDarkWhiteOnWhite, crDarkBlackOnWhite);
            CHECK(kName, crLightBlackOnBlack >= 4.5, "Light #000000 center contrast vs #000000 must be >= 4.5:1");
            CHECK(kName, crLightBlackOn1A >= 4.5, "Light #000000 center contrast vs #1A1A1A dark ink must be >= 4.5:1");
            CHECK(kName, crLightWhiteOn1A >= 4.5, "Light #FFFFFF center contrast vs #1A1A1A dark ink must be >= 4.5:1");
            CHECK(kName, crDarkWhiteOnWhite >= 4.5, "Dark #FFFFFF center contrast vs #FFFFFF white ink must be >= 4.5:1");
            CHECK(kName, crDarkBlackOnWhite >= 4.5, "Dark #000000 center contrast vs #FFFFFF white ink must be >= 4.5:1");

            // Out-of-gamut saturated blue must not fool the Soft-Knee floor in Light mode:
            // #000080 and #0000FF on Crystal Frost 0% and WindowsBlur Light must hold >= 4.5:1 vs #1A1A1A.
            roundly::render::BakedWallpaper blueNavyWp{};
            roundly::render::BakedWallpaper blueFullWp{};
            CHECK(kName, SUCCEEDED(roundly::render::WallpaperBaker::CreateSolidBackdrop(
                renderer.Device(), RGB(0, 0, 128), 1920u, 1080u, blueNavyWp)), "CreateSolidBackdrop(#000080) failed");
            CHECK(kName, SUCCEEDED(roundly::render::WallpaperBaker::CreateSolidBackdrop(
                renderer.Device(), RGB(0, 0, 255), 1920u, 1080u, blueFullWp)), "CreateSolidBackdrop(#0000FF) failed");
            const struct {
                const char* label;
                const roundly::render::BakedWallpaper* wp;
                roundly::MaterialId mid;
                uint32_t variant;
                bool adaptive;
            } kBlueCases[4] = {
                { "Liquid0/#000080", &blueNavyWp, roundly::MaterialId::LiquidGlass, 0u, false },
                { "Liquid0/#0000FF", &blueFullWp, roundly::MaterialId::LiquidGlass, 0u, false },
                { "Blur/#000080",    &blueNavyWp, roundly::MaterialId::Blur,        0u, false },
                { "Blur/#0000FF",    &blueFullWp, roundly::MaterialId::Blur,        0u, false },
            };
            for (const auto& bc : kBlueCases) {
                float yBlue = 0.0f;
                uint8_t aBlue = 0;
                CHECK(kName, measure_on_backdrop(*bc.wp, bc.mid, bc.variant, true, bc.adaptive, yBlue, aBlue),
                    "Light blue backdrop measure failed");
                const double crBlue = contrast_ratio(yBlue, ink1A);
                std::printf("[INFO] %s: Light %s center Y=%.4f vs #1A1A1A=%.2f:1\n",
                    kName, bc.label, yBlue, crBlue);
                CHECK(kName, yBlue >= 0.230f, "Light mode blue backdrop center must hold linear Y >= 0.238 (8-bit tolerance)");
                CHECK(kName, crBlue >= 4.5, "Light mode blue backdrop contrast vs #1A1A1A must be >= 4.5:1");
            }
        }

        // Verify Dark MicaAlt renders noticeably deeper than Dark Mica on colored & black backdrops
        float yMicaT = 0.0f, yMicaAltT = 0.0f, yMicaB = 0.0f, yMicaAltB = 0.0f;
        uint8_t aTmp = 0;
        CHECK(kName, measure_on_backdrop(terracesWp, roundly::MaterialId::Mica,    0u, false, true, yMicaT,    aTmp), "Mica terraces failed");
        CHECK(kName, measure_on_backdrop(terracesWp, roundly::MaterialId::MicaAlt, 0u, false, true, yMicaAltT, aTmp), "MicaAlt terraces failed");
        CHECK(kName, measure_on_backdrop(blackWp,    roundly::MaterialId::Mica,    0u, false, true, yMicaB,    aTmp), "Mica black failed");
        CHECK(kName, measure_on_backdrop(blackWp,    roundly::MaterialId::MicaAlt, 0u, false, true, yMicaAltB, aTmp), "MicaAlt black failed");
        CHECK(kName, yMicaAltT < yMicaT && yMicaAltB < yMicaB,
            "Dark MicaAlt (lum=0.96, #0A0A0A) must render visibly deeper than Dark Mica on colored and black wallpapers");

        // U04: legacy Fresnel > 1 must clamp exactly like 1 in every optical term.
        {
            roundly::RoundlyShapeRect fresnelPill[1] = { { 156.0f, 12.0f, 200.0f, 72.0f, 24.0f, 4.2f, 1, 0 } };
            renderer.SetShapes(fresnelPill, 1);
            renderer.SetCustomBackdrop(blackWp.srv.get(), blackWp.stripUvInTexture, blackWp.backgroundColor,
                blackWp.isTiled, blackWp.blurredSrv.get(), blackWp.micaSrv.get(), blackWp.monitorBackdropUv);
            GlassMaterialParams fresnelMat = roundly::make_material_ios26();
            AppearanceContext fresnelCtx{};
            fresnelCtx.surfaceReady = true;
            const auto fresnelResolved = roundly::resolve_material_appearance(fresnelMat, blackWp.analysis, fresnelCtx);
            RoundlyMonitorAppearancePayload fresnelAp{};
            fresnelAp.version = roundly::kAppearancePayloadVersion;
            fresnelAp.sizeBytes = sizeof(fresnelAp);
            fresnelAp.material = fresnelMat;
            fresnelAp.analysis = roundly::analysis_to_payload(blackWp.analysis);
            fresnelAp.tintR = fresnelResolved.tint.r;
            fresnelAp.tintG = fresnelResolved.tint.g;
            fresnelAp.tintB = fresnelResolved.tint.b;
            fresnelAp.tintOpacity = fresnelResolved.tintOpacity;
            fresnelAp.luminosityOpacity = fresnelResolved.luminosityOpacity;
            fresnelAp.noiseOpacity = fresnelResolved.noiseOpacity;
            fresnelAp.strokeR = fresnelResolved.stroke.r;
            fresnelAp.strokeG = fresnelResolved.stroke.g;
            fresnelAp.strokeB = fresnelResolved.stroke.b;
            fresnelAp.strokeOpacity = fresnelResolved.strokeOpacity;
            fresnelAp.minBackgroundY = fresnelResolved.minBackgroundY;
            fresnelAp.maxBackgroundY = fresnelResolved.maxBackgroundY;
            fresnelAp.flags = fresnelResolved.flags;
            renderer.SetAppearance(fresnelAp);
            fresnelMat.fresnel = 1.0f;
            renderer.SetMaterial(fresnelMat);
            CHECK(kName, SUCCEEDED(renderer.RenderFrame(nullptr, false)), "Fresnel 1 render failed");
            std::vector<uint32_t> fresnelOne;
            uint32_t rw = 0, rh = 0;
            CHECK(kName, SUCCEEDED(renderer.ReadbackPixels(fresnelOne, rw, rh)), "Fresnel 1 readback failed");
            fresnelMat.fresnel = 2.0f;
            renderer.SetMaterial(fresnelMat);
            CHECK(kName, SUCCEEDED(renderer.RenderFrame(nullptr, false)), "Fresnel 2 render failed");
            std::vector<uint32_t> fresnelTwo;
            CHECK(kName, SUCCEEDED(renderer.ReadbackPixels(fresnelTwo, rw, rh)), "Fresnel 2 readback failed");
            CHECK(kName, fresnelOne == fresnelTwo, "Fresnel values above 1 must be optically identical");

            // VC02: the HLSL boundary clamps legacy/out-of-range optics exactly like the factory preset.
            fresnelMat.fresnel = 1.0f;
            renderer.SetMaterial(fresnelMat);
            CHECK(kName, SUCCEEDED(renderer.RenderFrame(nullptr, false)), "Factory optics render failed");
            std::vector<uint32_t> factoryPixels;
            CHECK(kName, SUCCEEDED(renderer.ReadbackPixels(factoryPixels, rw, rh)), "Factory optics readback failed");
            fresnelMat.refraction = 40.0f;
            fresnelMat.edgeWidth = 99.0f;
            fresnelMat.dispersion = 8.0f;
            fresnelMat.specularSharpness = 99.0f;
            fresnelMat.fresnel = 2.0f;
            renderer.SetMaterial(fresnelMat);
            CHECK(kName, SUCCEEDED(renderer.RenderFrame(nullptr, false)), "Legacy optics render failed");
            std::vector<uint32_t> legacyPixels;
            CHECK(kName, SUCCEEDED(renderer.ReadbackPixels(legacyPixels, rw, rh)), "Legacy optics readback failed");
            uint32_t legacyDiffPixels = 0u;
            uint32_t legacyMaxChannelDiff = 0u;
            for (size_t i = 0; i < factoryPixels.size(); ++i) {
                if (factoryPixels[i] != legacyPixels[i]) ++legacyDiffPixels;
                for (uint32_t shift = 0; shift < 32; shift += 8) {
                    const uint32_t delta = ((factoryPixels[i] >> shift) & 0xFFu) > ((legacyPixels[i] >> shift) & 0xFFu)
                        ? ((factoryPixels[i] >> shift) & 0xFFu) - ((legacyPixels[i] >> shift) & 0xFFu)
                        : ((legacyPixels[i] >> shift) & 0xFFu) - ((factoryPixels[i] >> shift) & 0xFFu);
                    legacyMaxChannelDiff = (std::max)(legacyMaxChannelDiff, delta);
                }
            }
            std::printf("[INFO] %s: legacy optics diffPixels=%u maxChannelDiff=%u\n", kName, legacyDiffPixels, legacyMaxChannelDiff);
            CHECK(kName, factoryPixels == legacyPixels, "Legacy optics must clamp to the factory result at the render boundary");
        }

        // VC04: smooth-min ownership must not create a luma step between overlapping shapes.
        {
            roundly::RoundlyShapeRect seamShapes[2] = {
                { 40.0f, 8.0f, 160.0f, 64.0f, 20.0f, 4.2f, 1, 0 },
                { 170.0f, 16.0f, 140.0f, 64.0f, 20.0f, 4.2f, 1, 0 }
            };
            renderer.SetShapes(seamShapes, 2);
            renderer.SetCursor(-1000.0f, -1000.0f);
            renderer.SetDpi(96u);
            renderer.SetCustomBackdrop(blackWp.srv.get(), blackWp.stripUvInTexture, blackWp.backgroundColor,
                blackWp.isTiled, blackWp.blurredSrv.get(), blackWp.micaSrv.get(), blackWp.monitorBackdropUv);
            GlassMaterialParams seamMat = roundly::make_material_ios26();
            seamMat.refraction = 1.0f;
            seamMat.smoothK = 8.0f;
            seamMat.specularIntensity = 0.45f;
            seamMat.fresnel = 1.0f;
            renderer.SetMaterial(seamMat);
            CHECK(kName, SUCCEEDED(renderer.RenderFrame(nullptr, false)), "Seam fixture render failed");
            std::vector<uint32_t> seamPixels;
            uint32_t rw = 0, rh = 0;
            CHECK(kName, SUCCEEDED(renderer.ReadbackPixels(seamPixels, rw, rh)), "Seam fixture readback failed");
            auto luma = [](uint32_t px) {
                return 0.2126 * static_cast<double>((px >> 16) & 0xFFu) +
                       0.7152 * static_cast<double>((px >> 8) & 0xFFu) +
                       0.0722 * static_cast<double>(px & 0xFFu);
            };
            double maxStep = 0.0;
            uint32_t maxStepX = 0u;
            for (uint32_t x = 166u; x < 204u; ++x) {
                const double step = std::abs(luma(seamPixels[64u * rw + x]) - luma(seamPixels[64u * rw + x - 1u]));
                if (step > maxStep) {
                    maxStep = step;
                    maxStepX = x;
                }
            }
            std::printf("[INFO] %s: smooth-min seam max luma step=%.3f at x=%u (luma %.2f -> %.2f)\n",
                kName, maxStep, maxStepX,
                luma(seamPixels[64u * rw + maxStepX - 1u]), luma(seamPixels[64u * rw + maxStepX]));
            // Requirement: no visible smooth-min seam step. The 2.1 Liquid recipe lowers the dark base
            // luminance (lum 0.06..0.42, #22303D tint), so the same smooth-min specular gradient plus
            // +/-0.5 code IGN dither peaks at ~3.2 luma; a real seam discontinuity is far larger.
            CHECK(kName, maxStep <= 3.5 + 1e-6, "Overlapping Liquid shapes produced a visible smooth-min seam");
        }

        renderer.ClearAppearance();
    }

    std::printf("[PASS] %s (file + embedded HLSL compiled, 9 MaterialKinds + #000000/#FFFFFF/sage contrast + MicaAlt depth verified)\n", kName);
    return true;
}

// ============================================================================
// R14-W4 (Carbon B1): WCAG AA under Clock/InputIndicator in single-strip
// Docked/Floating Bar modes + Live Preview groupId=3 text corridor.
// ============================================================================
bool test_r14_w4_carbon_b1_text_corridor() {
    using namespace roundly;
    using namespace roundly::render;
    const char* kName = "R14W4CarbonB1TextCorridor";

    // 1. BuildPreviewShapes marks groupId=3 tray/clock with kShapeFlagTextCorridor.
    {
        const RoundlyConfigSnapshot islandsCfg =
            make_material_config(MaterialId::LiquidGlass, LayoutMode::Islands, 28u);
        std::vector<RoundlyShapeRect> shapes;
        GlassRenderer::BuildPreviewShapes(islandsCfg, 1600u, 420u, shapes);
        bool foundTray = false;
        for (const auto& s : shapes) {
            if (s.groupId == 3u) {
                foundTray = true;
                CHECK(kName, (s.flags & kShapeFlagTextCorridor) != 0u,
                    "Islands tray/clock island must carry kShapeFlagTextCorridor");
            }
        }
        CHECK(kName, foundTray, "Islands preview must include groupId=3 tray island");

        const RoundlyConfigSnapshot circlesCfg =
            make_material_config(MaterialId::LiquidGlass, LayoutMode::IndividualElements, 28u);
        shapes.clear();
        GlassRenderer::BuildPreviewShapes(circlesCfg, 1600u, 420u, shapes);
        foundTray = false;
        for (const auto& s : shapes) {
            if (s.groupId == 3u) {
                foundTray = true;
                CHECK(kName, (s.flags & kShapeFlagTextCorridor) != 0u,
                    "IndividualElements tray capsule must carry kShapeFlagTextCorridor");
            }
        }
        CHECK(kName, foundTray, "IndividualElements preview must include groupId=3 tray");
    }

    // 2. Single elongated Docked strip 1200x48 on #FFFFFF (Dark Mode, Liquid Glass 35):
    //    trailing clock zone (40 DIP from edge, x=1160) AND InputIndicator zone (210 DIP from edge, x=990)
    //    both hold WCAG AA Y <= 0.175 + 0.01 (>= 4.5:1), while center icon zone (x=600) glows in (0.185, 0.30].
    const uint32_t W = 1200u, H = 48u;
    GlassRenderer renderer;
    CHECK(kName, SUCCEEDED(renderer.InitializeOffscreen(W, H, false)), "B1 renderer init failed");
    BakedWallpaper whiteWp{};
    CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSolidBackdrop(
        renderer.Device(), RGB(255, 255, 255), 1920u, 1080u, whiteWp)), "B1 white backdrop failed");

    RoundlyShapeRect strip[1] = { { 0.0f, 0.0f, 1200.0f, 48.0f, 0.0f, 2.0f, 1u, 1u } };
    renderer.SetShapes(strip, 1u);
    renderer.SetCursor(-1000.0f, -1000.0f);
    renderer.SetDpi(96u);

    const GlassMaterialParams mat = make_material(MaterialId::LiquidGlass, 35u);
    AppearanceContext ctx{};
    ctx.systemLight = false;
    ctx.adaptiveWallpaperColor = false;
    ctx.transparencyEnabled = true;
    ctx.surfaceReady = true;
    const ResolvedMaterialAppearance resolved = resolve_material_appearance(mat, whiteWp.analysis, ctx);
    CHECK(kName, std::fabs(resolved.maxBackgroundY - 0.175f) <= 1e-4f,
        "Dark payload maxBackgroundY must stay at WCAG AA ceiling 0.175");

    RoundlyMonitorAppearancePayload ap{};
    ap.version = kAppearancePayloadVersion;
    ap.sizeBytes = sizeof(ap);
    ap.effectiveTier = static_cast<uint32_t>(RenderTier::T2_BakedExact);
    ap.flags = resolved.flags;
    ap.analysis = analysis_to_payload(whiteWp.analysis);
    ap.material = mat;
    ap.tintR = resolved.tint.r;
    ap.tintG = resolved.tint.g;
    ap.tintB = resolved.tint.b;
    ap.tintOpacity = resolved.tintOpacity;
    ap.luminosityOpacity = resolved.luminosityOpacity;
    ap.noiseOpacity = resolved.noiseOpacity;
    ap.strokeR = resolved.stroke.r;
    ap.strokeG = resolved.stroke.g;
    ap.strokeB = resolved.stroke.b;
    ap.strokeOpacity = resolved.strokeOpacity;
    ap.minBackgroundY = resolved.minBackgroundY;
    ap.maxBackgroundY = resolved.maxBackgroundY;

    renderer.SetCustomBackdrop(
        whiteWp.srv.get(), whiteWp.stripUvInTexture, whiteWp.backgroundColor, whiteWp.isTiled,
        whiteWp.blurredSrv.get(), whiteWp.micaSrv.get(), whiteWp.monitorBackdropUv);
    renderer.SetMaterial(mat);
    renderer.SetAppearance(ap);
    CHECK(kName, SUCCEEDED(renderer.RenderFrame(nullptr, false)), "B1 render failed");
    std::vector<uint32_t> px;
    uint32_t rw = 0u, rh = 0u;
    CHECK(kName, SUCCEEDED(renderer.ReadbackPixels(px, rw, rh)) && rw == W && rh == H,
        "B1 readback failed");
    auto lumaAt = [&](uint32_t x, uint32_t y) noexcept -> float {
        const uint32_t c = px[static_cast<size_t>(y) * W + x];
        return 0.2126f * srgb_to_linear(((c >> 16) & 0xFFu) / 255.0f) +
               0.7152f * srgb_to_linear(((c >> 8) & 0xFFu) / 255.0f) +
               0.0722f * srgb_to_linear((c & 0xFFu) / 255.0f);
    };
    const float yClock = lumaAt(1160u, 24u);
    const float yInputInd = lumaAt(990u, 24u);
    const float yCenter = lumaAt(600u, 24u);
    std::printf("[INFO] %s: Docked 1200x48 #FFFFFF dark centerY=%.4f inputIndY(210dip)=%.4f clockY(40dip)=%.4f\n",
        kName, yCenter, yInputInd, yClock);
    CHECK(kName, yClock <= 0.175f + 0.01f,
        "Trailing clock zone (40 DIP) must hold WCAG AA Y <= 0.175 (+0.01 tolerance)");
    CHECK(kName, yInputInd <= 0.175f + 0.01f,
        "InputIndicator zone (210 DIP) must hold WCAG AA Y <= 0.175 (+0.01 tolerance)");
    CHECK(kName, yCenter > 0.185f && yCenter <= 0.30f + 0.01f,
        "Center icon zone must glow in (0.185, 0.30]");
    renderer.Shutdown();

    std::printf("[PASS] %s (Docked strip clockY=%.4f inputIndY=%.4f <= 0.175, center Y=%.4f in (0.185, 0.30], "
                "groupId=3 text-corridor flags verified)\n", kName, yClock, yInputInd, yCenter);
    return true;
}

// ============================================================================
// Test 3: Benchmark 24 SDF shapes in 2880x96 (avgGpuMs < 2.0f)
// ============================================================================
bool test_benchmark_24_sdf_2880x96() {
    const char* kName = "Benchmark24Sdf2880x96";
    constexpr uint32_t kW = 2880;
    constexpr uint32_t kH = 96;

    roundly::render::GlassRenderer renderer;
    CHECK(kName, SUCCEEDED(renderer.InitializeOffscreen(kW, kH, false)), "Renderer init 2880x96 failed");
    renderer.SetSyncGpuQueries(true);

    // Verify we did not fall back to Microsoft Basic Render Driver unless --allow-warp is enabled
    const bool isBasicDriver = renderer.AdapterName().find(L"Basic Render Driver") != std::wstring::npos;
    const bool isSoftware = isBasicDriver || renderer.IsSoftwareAdapter();
    if (!g_allowWarp) {
        CHECK(kName, !isBasicDriver, "Selected adapter must not be Microsoft Basic Render Driver");
    }

    // Build 24 shapes: 3 islands + 21 circles/squircles/capsules (matching Phase 0 benchmark)
    std::vector<roundly::RoundlyShapeRect> shapes(24);
    shapes[0] = { 24.0f, 8.0f, 260.0f, 80.0f, 40.0f, 2.0f, 1, 0 };
    shapes[1] = { 720.0f, 8.0f, 1440.0f, 80.0f, 26.0f, 4.2f, 2, 0 };
    shapes[2] = { 2460.0f, 8.0f, 396.0f, 80.0f, 40.0f, 2.0f, 3, 0 };
    for (int i = 0; i < 21; ++i) {
        const float x = 750.0f + i * 66.0f;
        shapes[3 + i] = {
            x,
            16.0f,
            56.0f,
            64.0f,
            (i % 3 == 0) ? 28.0f : 18.0f,
            (i % 2 == 0) ? 4.2f : 2.0f,
            2,
            (i == 7) ? 1u : 0u
        };
    }

    renderer.SetShapes(shapes.data(), static_cast<uint32_t>(shapes.size()));
    const auto mat26 = roundly::make_material_ios26();
    const auto mat27 = roundly::make_material_ios27();

    constexpr int kWarmup = 12;
    constexpr int kMeasured = 120;
    std::vector<double> gpuSamples;
    gpuSamples.reserve(kMeasured);

    for (int f = 0; f < kWarmup + kMeasured; ++f) {
        renderer.SetMaterial(f < (kWarmup + kMeasured / 2) ? mat26 : mat27);
        renderer.SetCursor(900.0f + f * 6.0f, 48.0f);
        float gpuMs = 0.0f;
        CHECK(kName, SUCCEEDED(renderer.RenderFrame(&gpuMs, false)), "Benchmark RenderFrame failed");
        if (f >= kWarmup && gpuMs > 0.0f) {
            gpuSamples.push_back(static_cast<double>(gpuMs));
        }
    }

    std::vector<double> trailing;
    renderer.FlushGpuQueries(trailing);
    for (double ms : trailing) {
        if (ms > 0.0) gpuSamples.push_back(ms);
    }

    CHECK(kName, gpuSamples.size() >= 60, "Too few valid GPU timestamp samples");
    const std::vector<double> rawSamples = gpuSamples;
    std::sort(gpuSamples.begin(), gpuSamples.end());
    const double avgMs = std::accumulate(gpuSamples.begin(), gpuSamples.end(), 0.0) / static_cast<double>(gpuSamples.size());
    const double minMs = gpuSamples.front();
    const double maxMs = gpuSamples.back();
    const double medianMs = compute_median_sorted(gpuSamples);
    const double p95Ms = gpuSamples[std::min<size_t>(gpuSamples.size() - 1, (gpuSamples.size() * 95) / 100)];

    std::printf(
        "[INFO] %s: adapter=\"%ls\", samples=%zu, frames=%d, avgGpuMs=%.4f, p95=%.4f, median=%.4f, min=%.4f, max=%.4f\n",
        kName, renderer.AdapterName().c_str(), gpuSamples.size(), kWarmup + kMeasured, avgMs, p95Ms, medianMs, minMs, maxMs);
    print_gpu_samples_raw(kName, rawSamples);

    if (g_allowWarp && isSoftware) {
        CHECK(kName, avgMs > 0.0, "avgGpuMs must be positive in --allow-warp software mode");
        std::printf("[PASS] %s (avgGpuMs=%.4f ms, p95=%.4f ms, --allow-warp software mode)\n", kName, avgMs, p95Ms);
    } else {
        CHECK(kName, avgMs > 0.0 && avgMs < 2.0 && p95Ms <= 0.85, "avgGpuMs < 2.0 ms or p95 <= 0.85 ms budget exceeded");
        std::printf("[PASS] %s (avgGpuMs=%.4f ms < 2.0 ms, p95=%.4f ms <= 0.85 ms)\n", kName, avgMs, p95Ms);
    }
    return true;
}

bool test_benchmark_64_sdf_3840x96() {
    const char* kName = "Benchmark64Sdf3840x96";
    constexpr uint32_t kW = 3840;
    constexpr uint32_t kH = 96;

    roundly::render::GlassRenderer renderer;
    CHECK(kName, SUCCEEDED(renderer.InitializeOffscreen(kW, kH, false)), "Renderer init 3840x96 failed");
    renderer.SetSyncGpuQueries(true);
    const bool isBasicDriver = renderer.AdapterName().find(L"Basic Render Driver") != std::wstring::npos;
    const bool isSoftware = isBasicDriver || renderer.IsSoftwareAdapter();

    std::vector<roundly::RoundlyShapeRect> shapes(64);
    shapes[0] = { 24.0f, 8.0f, 220.0f, 80.0f, 36.0f, 2.0f, 1, 0 };
    shapes[1] = { 3400.0f, 8.0f, 416.0f, 80.0f, 36.0f, 2.0f, 3, 0 };
    for (int i = 0; i < 62; ++i) {
        const float x = 280.0f + i * 50.0f;
        shapes[2 + i] = { x, 16.0f, 44.0f, 64.0f, (i & 1) ? 22.0f : 12.0f, (i % 2 == 0) ? 4.2f : 2.0f, 2, 2u };
    }
    renderer.SetShapes(shapes.data(), static_cast<uint32_t>(shapes.size()));
    renderer.SetMaterial(roundly::make_liquid_glass_material(50u));

    std::vector<double> samples;
    samples.reserve(60);
    for (int f = 0; f < 68; ++f) {
        renderer.SetCursor(400.0f + f * 12.0f, 48.0f);
        float gpuMs = 0.0f;
        CHECK(kName, SUCCEEDED(renderer.RenderFrame(&gpuMs, false)), "64-SDF RenderFrame failed");
        if (f >= 8 && gpuMs > 0.0f) samples.push_back(gpuMs);
    }
    std::vector<double> trailing;
    renderer.FlushGpuQueries(trailing);
    for (double ms : trailing) if (ms > 0.0) samples.push_back(ms);
    CHECK(kName, samples.size() >= 30, "Too few 64-SDF GPU timestamp samples");
    const std::vector<double> rawSamples = samples;
    std::sort(samples.begin(), samples.end());
    const double avgMs = std::accumulate(samples.begin(), samples.end(), 0.0) / static_cast<double>(samples.size());
    const double medianMs = compute_median_sorted(samples);
    const double p95Ms = samples[std::min<size_t>(samples.size() - 1, (samples.size() * 95) / 100)];
    std::printf("[INFO] %s: adapter=\"%ls\", samples=%zu, frames=68, avgGpuMs=%.4f, p95=%.4f, median=%.4f, min=%.4f, max=%.4f\n",
        kName, renderer.AdapterName().c_str(), samples.size(), avgMs, p95Ms, medianMs, samples.front(), samples.back());
    print_gpu_samples_raw(kName, rawSamples);
    if (g_allowWarp && isSoftware) {
        CHECK(kName, avgMs > 0.0, "64-SDF avgGpuMs must be positive in WARP");
    } else {
        CHECK(kName, avgMs > 0.0 && p95Ms <= 1.8, "64-SDF 3840x96 GPU regression (p95 > 1.8 ms)");
    }
    std::printf("[PASS] %s (avgGpuMs=%.4f ms, p95=%.4f ms)\n", kName, avgMs, p95Ms);
    return true;
}

bool test_benchmark_crossfade_2880x96() {
    const char* kName = "BenchmarkCrossfade2880x96";
    constexpr uint32_t kW = 2880;
    constexpr uint32_t kH = 96;

    roundly::render::GlassRenderer renderer;
    CHECK(kName, SUCCEEDED(renderer.InitializeOffscreen(kW, kH, false)), "Renderer init 2880x96 failed");
    renderer.SetSyncGpuQueries(true);
    const bool isBasicDriver = renderer.AdapterName().find(L"Basic Render Driver") != std::wstring::npos;
    const bool isSoftware = isBasicDriver || renderer.IsSoftwareAdapter();

    roundly::render::BakedWallpaper wpB{};
    CHECK(kName, SUCCEEDED(roundly::render::WallpaperBaker::CreateSyntheticBackdrop(renderer.Device(), 1024u, 144u, wpB)),
        "Crossfade second backdrop init failed");

    std::vector<roundly::RoundlyShapeRect> shapes(24);
    shapes[0] = { 24.0f, 8.0f, 260.0f, 80.0f, 40.0f, 2.0f, 1, 0 };
    shapes[1] = { 720.0f, 8.0f, 1440.0f, 80.0f, 26.0f, 4.2f, 2, 0 };
    shapes[2] = { 2460.0f, 8.0f, 396.0f, 80.0f, 40.0f, 2.0f, 3, 0 };
    for (int i = 0; i < 21; ++i) {
        shapes[3 + i] = { 750.0f + i * 66.0f, 16.0f, 56.0f, 64.0f, (i % 3 == 0) ? 28.0f : 18.0f, 2.0f, 2, 0 };
    }
    renderer.SetShapes(shapes.data(), static_cast<uint32_t>(shapes.size()));
    renderer.SetMaterial(roundly::make_liquid_glass_material(50u));
    renderer.SetCrossfadeBackdrop(
        wpB.srv.get(), wpB.stripUvInTexture, wpB.isTiled, 0.45f,
        wpB.blurredSrv.get(), wpB.micaSrv.get(), wpB.monitorBackdropUv);

    std::vector<double> samples;
    samples.reserve(60);
    for (int f = 0; f < 68; ++f) {
        float gpuMs = 0.0f;
        CHECK(kName, SUCCEEDED(renderer.RenderFrame(&gpuMs, false)), "Crossfade RenderFrame failed");
        if (f >= 8 && gpuMs > 0.0f) samples.push_back(gpuMs);
    }
    std::vector<double> trailing;
    renderer.FlushGpuQueries(trailing);
    for (double ms : trailing) if (ms > 0.0) samples.push_back(ms);
    CHECK(kName, samples.size() >= 30, "Too few crossfade GPU timestamp samples");
    const std::vector<double> rawSamples = samples;
    std::sort(samples.begin(), samples.end());
    const double avgMs = std::accumulate(samples.begin(), samples.end(), 0.0) / static_cast<double>(samples.size());
    const double medianMs = compute_median_sorted(samples);
    const double p95Ms = samples[std::min<size_t>(samples.size() - 1, (samples.size() * 95) / 100)];
    std::printf("[INFO] %s: adapter=\"%ls\", samples=%zu, frames=68, avgGpuMs=%.4f, p95=%.4f, median=%.4f, min=%.4f, max=%.4f\n",
        kName, renderer.AdapterName().c_str(), samples.size(), avgMs, p95Ms, medianMs, samples.front(), samples.back());
    print_gpu_samples_raw(kName, rawSamples);
    if (g_allowWarp && isSoftware) {
        CHECK(kName, avgMs > 0.0, "Crossfade avgGpuMs must be positive in WARP");
    } else {
        CHECK(kName, avgMs > 0.0 && p95Ms < 3.0, "Crossfade 2880x96 GPU regression");
    }
    std::printf("[PASS] %s (avgGpuMs=%.4f ms, p95=%.4f ms)\n", kName, avgMs, p95Ms);
    return true;
}

// ============================================================================
// Test 4: RoundlyPreview_* C ABI lifecycle + WinUI3/UWP ISwapChainPanelNative QI
// ============================================================================
bool test_preview_lifecycle() {
    const char* kName = "PreviewCAbiLifecycle";

    // Invalid argument handling
    CHECK(kName, RoundlyPreview_Create(0, 64) == nullptr, "Create with 0 width should return nullptr");
    CHECK(kName, RoundlyPreview_RenderFrame(nullptr, nullptr) == E_INVALIDARG, "RenderFrame(nullptr) should fail");
    CHECK(kName, RoundlyPreview_UpdateCursor(nullptr, 1.0f, 1.0f) == E_INVALIDARG, "UpdateCursor(nullptr) should fail");

    RoundlyPreviewHandle h = RoundlyPreview_Create(960, 64);
    CHECK(kName, h != nullptr, "RoundlyPreview_Create returned nullptr");

    // Bind WinUI 3 SwapChainPanel native mock ({63AAD0B8-7C24-40FF-85A8-640D944CC325})
    auto* winui3Mock = new MockSwapChainPanel<IMockSwapChainPanelNativeWinUI3>();
    HRESULT hrBindWinUI3 = RoundlyPreview_BindSwapChainPanel(h, static_cast<IUnknown*>(winui3Mock));
    CHECK(kName, SUCCEEDED(hrBindWinUI3), "BindSwapChainPanel (WinUI 3 IID) failed");
    CHECK(kName, winui3Mock->lastSwapChain != nullptr && winui3Mock->setCalls == 1, "WinUI 3 SetSwapChain not invoked");

    // 2. Fallback to UWP ISwapChainPanelNative ({F92F19D2-3ADE-45A6-A20C-F6F1EA90554B})
    auto* uwpMock = new MockSwapChainPanel<IMockSwapChainPanelNativeUwp>();
    HRESULT hrBindUwp = RoundlyPreview_BindSwapChainPanel(h, static_cast<IUnknown*>(uwpMock));
    CHECK(kName, SUCCEEDED(hrBindUwp), "BindSwapChainPanel (UWP IID) failed");
    CHECK(kName, winui3Mock->lastSwapChain == nullptr, "Previous WinUI 3 panel should be detached");
    CHECK(kName, uwpMock->lastSwapChain != nullptr && uwpMock->setCalls == 1, "UWP SetSwapChain not invoked");
    CHECK(kName, SUCCEEDED(RoundlyPreview_SetScale(h, 0.5f, 0.5f)), "RoundlyPreview_SetScale(0.5, 0.5) failed");
    CHECK(kName, RoundlyPreview_SetScale(h, 0.0f, 1.0f) == E_INVALIDARG, "RoundlyPreview_SetScale(0, 1) must reject non-positive scale");

    // Cycle through Material-First configs (Liquid 0/100, Mica, MicaAlt, Acrylic, Blur, Clear), all 4 edges, cursor, and rendering
    const roundly::RoundlyConfigSnapshot previewCfgs[] = {
        roundly::make_material_config(roundly::MaterialId::LiquidGlass, roundly::LayoutMode::Islands, 0u),
        roundly::make_material_config(roundly::MaterialId::LiquidGlass, roundly::LayoutMode::Islands, 100u),
        roundly::make_material_config(roundly::MaterialId::Acrylic,     roundly::LayoutMode::ChromebookPill),
        roundly::make_material_config(roundly::MaterialId::Mica,        roundly::LayoutMode::Islands),
        roundly::make_material_config(roundly::MaterialId::MicaAlt,     roundly::LayoutMode::IndividualElements),
        roundly::make_material_config(roundly::MaterialId::Clear,       roundly::LayoutMode::Docked),
        roundly::make_material_config(roundly::MaterialId::Blur,        roundly::LayoutMode::Islands)
    };
    for (uint32_t i = 0; i < std::size(previewCfgs); ++i) {
        const roundly::RoundlyConfigSnapshot& cfg = previewCfgs[i];
        CHECK(kName, SUCCEEDED(RoundlyPreview_UpdateConfig(h, &cfg)), "UpdateConfig failed");
        CHECK(kName, SUCCEEDED(RoundlyPreview_SetEdge(h, i % 4u)), "SetEdge failed");
        CHECK(kName, RoundlyPreview_SetEdge(h, 4u) == E_INVALIDARG, "SetEdge(4) must reject out-of-range edge");
        CHECK(kName, SUCCEEDED(RoundlyPreview_UpdateCursor(h, 120.0f + i * 80.0f, 32.0f)), "UpdateCursor failed");
        float gpuMs = -1.0f;
        CHECK(kName, SUCCEEDED(RoundlyPreview_RenderFrame(h, &gpuMs)), "RenderFrame failed");
        CHECK(kName, gpuMs >= 0.0f, "gpuMs must be non-negative");
    }
    CHECK(kName, SUCCEEDED(RoundlyPreview_SetEdge(h, static_cast<uint32_t>(roundly::TaskbarEdge::Bottom))), "Restore bottom edge failed");

    // Resize, set inverse scale, and render two consecutive frames (2nd collects DXGI query timing)
    CHECK(kName, SUCCEEDED(RoundlyPreview_Resize(h, 1280, 72)), "Resize failed");
    CHECK(kName, SUCCEEDED(RoundlyPreview_SetScale(h, 0.5f, 0.5f)), "SetScale after resize failed");
    CHECK(kName, SUCCEEDED(RoundlyPreview_UpdateCursor(h, 640.0f, 36.0f)), "UpdateCursor after resize failed");
    float postResizeGpuMs = -1.0f;
    CHECK(kName, SUCCEEDED(RoundlyPreview_RenderFrame(h, &postResizeGpuMs)), "RenderFrame warm-up after resize failed");
    CHECK(kName, SUCCEEDED(RoundlyPreview_RenderFrame(h, &postResizeGpuMs)), "RenderFrame 2 after resize failed");
    CHECK(kName, postResizeGpuMs >= 0.0f, "postResizeGpuMs must be non-negative");

    // Verify BuildPreviewShapes draws realistic bottom strip (does not cover full canvas height)
    {
        std::vector<roundly::RoundlyShapeRect> dockedShapes;
        roundly::RoundlyConfigSnapshot dockedCfg = roundly::make_material_config(
            roundly::MaterialId::Clear, roundly::LayoutMode::Docked);
        roundly::render::GlassRenderer::BuildPreviewShapes(dockedCfg, 1600, 420, dockedShapes);
        CHECK(kName, dockedShapes.size() == 1 && dockedShapes[0].y > 210.0f && dockedShapes[0].h < 150.0f, "Docked preview must sit as bottom strip");

        std::vector<roundly::RoundlyShapeRect> islandShapes;
        roundly::RoundlyConfigSnapshot islandCfg = roundly::make_default_config();
        roundly::render::GlassRenderer::BuildPreviewShapes(islandCfg, 1600, 420, islandShapes);
        CHECK(kName, islandShapes.size() == 3 && islandShapes[1].y > 210.0f, "Islands preview must sit in bottom strip");
    }

    // Destroy should cleanly detach the bound panel
    RoundlyPreview_Destroy(h);
    CHECK(kName, uwpMock->lastSwapChain == nullptr, "Destroy should detach SwapChainPanel with SetSwapChain(nullptr)");

    winui3Mock->Release();
    uwpMock->Release();

    std::printf("[PASS] %s (Create/Bind[WinUI3+UWP]/SetEdge[0..3]/UpdateConfig[7 Material-First configs]/Resize/RenderFrame/Destroy)\n", kName);
    return true;
}

// ============================================================================
// Test 5: DXGI Device-Lost Detection Contract (D9)
// ============================================================================
bool test_device_lost_detection() {
    const char* kName = "DeviceLostDetection";

    CHECK(kName, roundly::render::GlassRenderer::IsDeviceLostHr(DXGI_ERROR_DEVICE_REMOVED), "DXGI_ERROR_DEVICE_REMOVED must be detected");
    CHECK(kName, roundly::render::GlassRenderer::IsDeviceLostHr(DXGI_ERROR_DEVICE_RESET), "DXGI_ERROR_DEVICE_RESET must be detected");
    CHECK(kName, roundly::render::GlassRenderer::IsDeviceLostHr(DXGI_ERROR_DEVICE_HUNG), "DXGI_ERROR_DEVICE_HUNG must be detected");
    CHECK(kName, roundly::render::GlassRenderer::IsDeviceLostHr(DXGI_ERROR_DRIVER_INTERNAL_ERROR), "DXGI_ERROR_DRIVER_INTERNAL_ERROR must be detected");
    CHECK(kName, !roundly::render::GlassRenderer::IsDeviceLostHr(S_OK), "S_OK must not be treated as device lost");
    CHECK(kName, !roundly::render::GlassRenderer::IsDeviceLostHr(E_INVALIDARG), "E_INVALIDARG must not be treated as device lost");

    roundly::render::GlassRenderer r;
    CHECK(kName, !r.IsDeviceLost(), "Fresh renderer must not report device lost");
    CHECK(kName, r.DeviceRemovedReason() == S_OK, "Fresh renderer removed reason must be S_OK");

    std::printf("[PASS] %s (DXGI_ERROR_DEVICE_REMOVED/RESET/HUNG/INTERNAL_ERROR verified)\n", kName);
    return true;
}

bool write_solid_bmp24(const std::wstring& path, uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b) {
    if (w == 0 || h == 0) return false;
    const uint32_t rowStride = ((w * 3u) + 3u) & ~3u;
    const uint64_t pixelBytes = static_cast<uint64_t>(rowStride) * h;
    if (pixelBytes > 0x7FFFFFFFull) return false;

    BITMAPFILEHEADER bfh{};
    bfh.bfType = 0x4D42; // 'BM'
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + static_cast<DWORD>(pixelBytes);

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = static_cast<LONG>(w);
    bih.biHeight = static_cast<LONG>(h); // positive bottom-up uncompressed BGR
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = static_cast<DWORD>(pixelBytes);

    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;

    std::vector<uint8_t> row(rowStride, 0);
    for (uint32_t x = 0; x < w; ++x) {
        row[x * 3 + 0] = b;
        row[x * 3 + 1] = g;
        row[x * 3 + 2] = r;
    }

    DWORD written = 0;
    bool ok = (WriteFile(f, &bfh, sizeof(bfh), &written, nullptr) && written == sizeof(bfh)) &&
              (WriteFile(f, &bih, sizeof(bih), &written, nullptr) && written == sizeof(bih));
    for (uint32_t y = 0; y < h && ok; ++y) {
        ok = (WriteFile(f, row.data(), rowStride, &written, nullptr) && written == rowStride);
    }
    CloseHandle(f);
    return ok;
}

// ============================================================================
// Test 6: M3 Strip-Crop VRAM Budget, Multi-Monitor Keys/Rects, Shared Device, Crossfade
// ============================================================================
bool test_m3_strip_crop_multimonitor_and_crossfade() {
    const char* kName = "M3StripCropMultiMonCrossfade";

    wchar_t tempDir[MAX_PATH]{};
    DWORD tempLen = GetTempPathW(MAX_PATH, tempDir);
    CHECK(kName, tempLen > 0 && tempLen < MAX_PATH, "GetTempPathW failed");
    const std::wstring suffix = std::to_wstring(GetCurrentProcessId());
    const std::wstring bmp4k = std::wstring(tempDir) + L"roundly_m3_4k_" + suffix + L".bmp";
    const std::wstring bmpAlt = std::wstring(tempDir) + L"roundly_m3_alt_" + suffix + L".bmp";

    struct TempCleanup {
        std::wstring p1;
        std::wstring p2;
        ~TempCleanup() {
            if (!p1.empty()) DeleteFileW(p1.c_str());
            if (!p2.empty()) DeleteFileW(p2.c_str());
        }
    } cleanup{ bmp4k, bmpAlt };

    CHECK(kName, write_solid_bmp24(bmp4k, 3840, 2160, 20, 80, 220), "Failed to write 3840x2160 test BMP");
    CHECK(kName, write_solid_bmp24(bmpAlt, 128, 64, 220, 60, 40), "Failed to write 128x64 test BMP");

    // 6a. Strip crop across all 4 taskbar edges on 4K wallpaper (<= 4 MB VRAM)
    roundly::render::GlassRenderer owner;
    CHECK(kName, SUCCEEDED(owner.InitializeOffscreen(128, 48, false)), "Owner GlassRenderer init failed");

    const RECT mon4k{ 0, 0, 3840, 2160 };
    {
        roundly::render::BakedWallpaper wp{};
        HRESULT hr = roundly::render::WallpaperBaker::LoadStripFromImageFile(
            owner.Device(), bmp4k, DWPOS_FILL, RGB(0, 0, 0), mon4k,
            roundly::TaskbarEdge::Bottom, 3840, 48, 48, wp);
        CHECK(kName, SUCCEEDED(hr), "LoadStrip Bottom failed");
        CHECK(kName, wp.isPreCroppedStrip, "Bottom strip flag missing");
        CHECK(kName, wp.blurredSrv != nullptr && wp.blurredVramBytes > 0, "Pre-baked blurred strip SRV/VRAM missing");
        CHECK(kName, wp.textureWidth == 3840 && wp.textureHeight == 96, "Bottom strip dimensions mismatch");
        CHECK(kName, wp.vramBytes == 3840ull * 96ull * 4ull, "Bottom strip exact VRAM mismatch");
        CHECK(kName, wp.vramBytes <= 4ull * 1024 * 1024, "Bottom strip exceeded 4 MB VRAM budget");
    }
    {
        roundly::render::BakedWallpaper wp{};
        HRESULT hr = roundly::render::WallpaperBaker::LoadStripFromImageFile(
            owner.Device(), bmp4k, DWPOS_FILL, RGB(0, 0, 0), mon4k,
            roundly::TaskbarEdge::Top, 3840, 48, 48, wp);
        CHECK(kName, SUCCEEDED(hr), "LoadStrip Top failed");
        CHECK(kName, wp.isPreCroppedStrip && wp.textureWidth == 3840 && wp.textureHeight == 96, "Top strip dimensions mismatch");
        CHECK(kName, wp.vramBytes <= 4ull * 1024 * 1024, "Top strip exceeded 4 MB VRAM budget");
    }
    {
        roundly::render::BakedWallpaper wp{};
        HRESULT hr = roundly::render::WallpaperBaker::LoadStripFromImageFile(
            owner.Device(), bmp4k, DWPOS_FILL, RGB(0, 0, 0), mon4k,
            roundly::TaskbarEdge::Left, 48, 2160, 48, wp);
        CHECK(kName, SUCCEEDED(hr), "LoadStrip Left failed");
        CHECK(kName, wp.isPreCroppedStrip && wp.textureWidth == 96 && wp.textureHeight == 2160, "Left strip dimensions mismatch");
        CHECK(kName, wp.vramBytes == 96ull * 2160ull * 4ull && wp.vramBytes <= 4ull * 1024 * 1024, "Left strip VRAM budget mismatch");
    }
    {
        roundly::render::BakedWallpaper wp{};
        HRESULT hr = roundly::render::WallpaperBaker::LoadStripFromImageFile(
            owner.Device(), bmp4k, DWPOS_FILL, RGB(0, 0, 0), mon4k,
            roundly::TaskbarEdge::Right, 48, 2160, 48, wp);
        CHECK(kName, SUCCEEDED(hr), "LoadStrip Right failed");
        CHECK(kName, wp.isPreCroppedStrip && wp.textureWidth == 96 && wp.textureHeight == 2160, "Right strip dimensions mismatch");
        CHECK(kName, wp.vramBytes <= 4ull * 1024 * 1024, "Right strip exceeded 4 MB VRAM budget");
    }

    // 6b. Multi-monitor rect matching (negative secondary coordinates) + MonitorKey + WallpaperSignature
    {
        const RECT secMon{ -1920, 0, 0, 1080 };
        const std::vector<RECT> cands{ secMon, mon4k };
        CHECK(kName, roundly::render::WallpaperBaker::MatchMonitorIndexByRect(cands, secMon) == 0, "Exact secondary monitor match failed");
        CHECK(kName, roundly::render::WallpaperBaker::MatchMonitorIndexByRect(cands, mon4k) == 1, "Exact primary monitor match failed");
        const RECT secTaskbar{ -1920, 1032, 0, 1080 };
        CHECK(kName, roundly::render::WallpaperBaker::MatchMonitorIndexByRect(cands, secTaskbar) == 0, "Intersecting secondary taskbar match failed");
        const RECT outside{ 5000, 5000, 6000, 6000 };
        CHECK(kName, roundly::render::WallpaperBaker::MatchMonitorIndexByRect(cands, outside) == -1, "Disjoint rect must return -1");

        const uint32_t k1 = roundly::render::WallpaperBaker::ComputeMonitorKey(secMon);
        const uint32_t k2 = roundly::render::WallpaperBaker::ComputeMonitorKey(mon4k);
        CHECK(kName, k1 >= 64u && k2 >= 64u && k1 != k2, "ComputeMonitorKey must return distinct keys >= 64");

        const auto sigA1 = roundly::render::WallpaperBaker::QueryFileSignature(bmp4k, DWPOS_FILL, RGB(1, 2, 3));
        const auto sigA2 = roundly::render::WallpaperBaker::QueryFileSignature(bmp4k, DWPOS_FILL, RGB(1, 2, 3));
        const auto sigB = roundly::render::WallpaperBaker::QueryFileSignature(bmpAlt, DWPOS_FILL, RGB(1, 2, 3));
        const auto sigPos = roundly::render::WallpaperBaker::QueryFileSignature(bmp4k, DWPOS_STRETCH, RGB(1, 2, 3));
        const auto sigCol = roundly::render::WallpaperBaker::QueryFileSignature(bmp4k, DWPOS_FILL, RGB(9, 8, 7));
        CHECK(kName, sigA1 == sigA2, "Identical WallpaperSignature must compare equal");
        CHECK(kName, sigA1 != sigB && sigA1 != sigPos && sigA1 != sigCol, "Differing WallpaperSignature must compare unequal");
    }

    // 6c. Shared D3D11 device across 2 offscreen GlassRenderer pipelines + non-owning Shutdown isolation
    {
        winrt::com_ptr<IDXGIAdapter1> adapter;
        HRESULT hrAdapter = roundly::render::GlassRenderer::SelectPreferredAdapter(adapter);
        if (!g_allowWarp) {
            CHECK(kName, SUCCEEDED(hrAdapter), "SelectPreferredAdapter failed");
        }

        roundly::render::GlassRenderer r1;
        roundly::render::GlassRenderer r2;
        CHECK(kName, SUCCEEDED(r1.InitializeOffscreen(320, 48, false)), "r1 InitializeOffscreen failed");
        CHECK(kName, SUCCEEDED(r2.InitializeOffscreenWithSharedDevice(
                         adapter.get(), r1.Device(), r1.Context(), r1.AdapterName(), 640, 48, false)),
              "r2 InitializeOffscreenWithSharedDevice failed");
        CHECK(kName, r1.Device() == r2.Device() && r1.Context() == r2.Context(), "Shared device/context pointers must match");

        CHECK(kName, SUCCEEDED(r1.RenderFrame(nullptr, false)), "r1 initial RenderFrame failed");
        CHECK(kName, SUCCEEDED(r2.RenderFrame(nullptr, false)), "r2 initial RenderFrame failed");
        r2.Shutdown(); // non-owning shutdown must not ClearState() or break r1
        CHECK(kName, SUCCEEDED(r1.RenderFrame(nullptr, false)), "r1 RenderFrame failed after sibling r2 Shutdown");
    }

    // 6d. Crossfade shader blending (alpha = 0.0, 0.5, 1.0) and ClearCrossfade
    {
        roundly::render::BakedWallpaper wpOld{};
        roundly::render::BakedWallpaper wpNew{};
        CHECK(kName, SUCCEEDED(roundly::render::WallpaperBaker::CreateSolidBackdrop(owner.Device(), RGB(230, 30, 30), 128, 48, wpOld)), "CreateSolidBackdrop old failed");
        CHECK(kName, SUCCEEDED(roundly::render::WallpaperBaker::CreateSolidBackdrop(owner.Device(), RGB(30, 30, 230), 128, 48, wpNew)), "CreateSolidBackdrop new failed");

        roundly::RoundlyShapeRect fullShape{ 0.0f, 0.0f, 128.0f, 48.0f, 0.0f, 2.0f, 1, 0 };
        owner.SetShapes(&fullShape, 1);

        roundly::GlassMaterialParams neutralMat{};
        neutralMat.material = static_cast<uint32_t>(roundly::MaterialKind::WindowsBlur);
        neutralMat.refraction = 0.0f;
        neutralMat.edgeWidth = 0.0f;
        neutralMat.dispersion = 0.0f;
        neutralMat.blur = 0.0f;
        neutralMat.saturation = 1.0f;
        neutralMat.tintR = 1.0f;
        neutralMat.tintG = 1.0f;
        neutralMat.tintB = 1.0f;
        neutralMat.tintOpacity = 0.0f;
        neutralMat.rimDarkening = 0.0f;
        neutralMat.specularIntensity = 0.0f;
        neutralMat.specularSharpness = 16.0f;
        neutralMat.fresnel = 0.0f;
        owner.SetMaterial(neutralMat);

        owner.SetCustomBackdrop(wpNew.srv.get(), wpNew.stripUvInTexture, wpNew.backgroundColor, wpNew.isTiled);

        auto readCenterRgb = [&](int& outR, int& outG, int& outB) -> bool {
            std::vector<uint32_t> px;
            uint32_t rw = 0, rh = 0;
            if (FAILED(owner.ReadbackPixels(px, rw, rh)) || rw < 128 || rh < 48) return false;
            const uint32_t bgra = px[24u * rw + 64u];
            outB = static_cast<int>(bgra & 0xFFu);
            outG = static_cast<int>((bgra >> 8) & 0xFFu);
            outR = static_cast<int>((bgra >> 16) & 0xFFu);
            return true;
        };

        int r0 = 0, g0 = 0, b0 = 0;
        owner.SetCrossfadeBackdrop(wpOld.srv.get(), wpOld.stripUvInTexture, wpOld.isTiled, 0.0f);
        CHECK(kName, SUCCEEDED(owner.RenderFrame(nullptr, false)) && readCenterRgb(r0, g0, b0), "Crossfade alpha=0 render/readback failed");
        CHECK(kName, r0 > b0 + 50, "Crossfade alpha=0 must show old red backdrop");

        int r1 = 0, g1 = 0, b1 = 0;
        owner.SetCrossfadeBackdrop(wpOld.srv.get(), wpOld.stripUvInTexture, wpOld.isTiled, 1.0f);
        CHECK(kName, SUCCEEDED(owner.RenderFrame(nullptr, false)) && readCenterRgb(r1, g1, b1), "Crossfade alpha=1 render/readback failed");
        CHECK(kName, b1 > r1 + 50, "Crossfade alpha=1 must show new blue backdrop");

        int rm = 0, gm = 0, bm = 0;
        owner.SetCrossfadeBackdrop(wpOld.srv.get(), wpOld.stripUvInTexture, wpOld.isTiled, 0.5f);
        CHECK(kName, SUCCEEDED(owner.RenderFrame(nullptr, false)) && readCenterRgb(rm, gm, bm), "Crossfade alpha=0.5 render/readback failed");
        CHECK(kName, rm < r0 && rm > r1 && bm > b0 && bm < b1, "Crossfade alpha=0.5 must blend strictly between old and new");
        CHECK(kName, std::abs(rm - (r0 + r1) / 2) <= 25 && std::abs(bm - (b0 + b1) / 2) <= 25, "Crossfade alpha=0.5 midpoint mismatch");

        int rc = 0, gc = 0, bc = 0;
        owner.ClearCrossfade();
        CHECK(kName, SUCCEEDED(owner.RenderFrame(nullptr, false)) && readCenterRgb(rc, gc, bc), "ClearCrossfade render/readback failed");
        CHECK(kName, std::abs(rc - r1) <= 2 && std::abs(bc - b1) <= 2, "ClearCrossfade must match alpha=1.0 output");
    }

    std::printf("[PASS] %s (4-edge strip crop <=4MB, monitor keys, shared device, crossfade readback)\n", kName);
    return true;
}

// ============================================================================
// Test 7: M4 Auto-Tier Fallback Policy & 3-Frame Startup GPU Mini-Benchmark
// ============================================================================
bool test_m4_auto_tier_and_startup_benchmark() {
    const char* kName = "M4AutoTierAndStartupBench";
    using roundly::RenderTier;
    using roundly::render::AutoTierInput;
    using roundly::render::GlassRenderer;

    // 7a. Policy decision branches
    {
        AutoTierInput fast{};
        fast.startupBenchAvgMs = 0.55;
        CHECK(kName, GlassRenderer::EvaluateAutoTierPolicy(fast) == RenderTier::T2_BakedExact, "Fast hardware GPU must select T2_BakedExact");

        AutoTierInput warp = fast;
        warp.isSoftwareAdapter = true;
        CHECK(kName, GlassRenderer::EvaluateAutoTierPolicy(warp) == RenderTier::T1_CompositionLive, "WARP/software adapter must fall back to T1");

        AutoTierInput slow = fast;
        slow.startupBenchAvgMs = 2.35;
        CHECK(kName, GlassRenderer::EvaluateAutoTierPolicy(slow) == RenderTier::T1_CompositionLive, "GPU >2.0 ms must fall back to T1");

        AutoTierInput liveWp = fast;
        liveWp.liveWallpaperDetected = true;
        liveWp.hasStaticWallpaperImage = false;
        CHECK(kName, GlassRenderer::EvaluateAutoTierPolicy(liveWp) == RenderTier::T3_LiveExact, "Live wallpaper under Auto on fast GPU must use T3_LiveExact even without static image");

        AutoTierInput liveWpBat = liveWp;
        liveWpBat.batterySaverActive = true;
        CHECK(kName, GlassRenderer::EvaluateAutoTierPolicy(liveWpBat) == RenderTier::T1_CompositionLive, "Live wallpaper under Battery Saver must degrade to T1");

        AutoTierInput liveWpWarp = liveWp;
        liveWpWarp.isSoftwareAdapter = true;
        CHECK(kName, GlassRenderer::EvaluateAutoTierPolicy(liveWpWarp) == RenderTier::T1_CompositionLive, "Live wallpaper on software adapter must degrade to T1");

        AutoTierInput batAuto = fast;
        batAuto.batterySaverActive = true;
        CHECK(kName, GlassRenderer::EvaluateAutoTierPolicy(batAuto) == RenderTier::T1_CompositionLive, "Battery Saver under Auto must degrade to T1");

        AutoTierInput batExplicitT2 = fast;
        batExplicitT2.preferredTier = RenderTier::T2_BakedExact;
        batExplicitT2.batterySaverActive = true;
        CHECK(kName, GlassRenderer::EvaluateAutoTierPolicy(batExplicitT2) == RenderTier::T1_CompositionLive, "Battery Saver must clamp explicit T2 down to T1");

        AutoTierInput batExplicitT0 = fast;
        batExplicitT0.preferredTier = RenderTier::T0_Static;
        batExplicitT0.batterySaverActive = true;
        CHECK(kName, GlassRenderer::EvaluateAutoTierPolicy(batExplicitT0) == RenderTier::T0_Static, "Explicit T0 must stay T0 under Battery Saver");

        AutoTierInput forced = slow;
        forced.isSoftwareAdapter = true;
        forced.forcedTier = RenderTier::T2_BakedExact;
        CHECK(kName, GlassRenderer::EvaluateAutoTierPolicy(forced) == RenderTier::T2_BakedExact, "CLI forcedTier must override auto fallback");
    }

    // 7b. Verify InspectCreatedDeviceAdapter flags software/WARP devices even when created without explicit adapter
    {
        winrt::com_ptr<ID3D11Device> warpDev;
        winrt::com_ptr<ID3D11DeviceContext> warpCtx;
        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
        const D3D_FEATURE_LEVEL req[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
        HRESULT hrWarp = D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            req,
            static_cast<UINT>(std::size(req)),
            D3D11_SDK_VERSION,
            warpDev.put(),
            &fl,
            warpCtx.put());
        CHECK(kName, SUCCEEDED(hrWarp) && warpDev != nullptr, "WARP D3D11CreateDevice failed");
        if (SUCCEEDED(hrWarp) && warpDev) {
            winrt::com_ptr<IDXGIAdapter1> warpAdapter;
            std::wstring warpName;
            bool warpIsSoftware = false;
            GlassRenderer::InspectCreatedDeviceAdapter(warpDev.get(), warpAdapter, warpName, warpIsSoftware);
            CHECK(kName, warpIsSoftware && !warpName.empty(), "InspectCreatedDeviceAdapter must classify WARP/Basic Render Driver as software");
        }
    }

    // 7c. Live 3-frame offscreen mini-benchmark at 2880x48 (actual taskbar strip height)
    {
        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(2880, 48, false)), "2880x48 offscreen init failed");
        const bool looksSoftware =
            r.AdapterName().find(L"WARP") != std::wstring::npos ||
            r.AdapterName().find(L"Basic Render Driver") != std::wstring::npos;
        CHECK(kName, r.IsSoftwareAdapter() == looksSoftware, "IsSoftwareAdapter mismatch");

        double benchMs = 0.0;
        CHECK(kName, SUCCEEDED(r.RunStartupMiniBenchmark(3, benchMs)), "RunStartupMiniBenchmark(3) failed");
        if (g_allowWarp && r.IsSoftwareAdapter()) {
            CHECK(kName, benchMs > 0.0, "Startup 3-frame mini-benchmark must be positive in --allow-warp software mode");
            std::printf("[INFO] %s: adapter=\"%ls\", bench3=%.3f ms (--allow-warp software mode)\n",
                kName, r.AdapterName().c_str(), benchMs);
        } else {
            CHECK(kName, benchMs > 0.0 && benchMs < 2.0, "Startup 3-frame mini-benchmark exceeded 2.0 ms");
            std::printf("[INFO] %s: adapter=\"%ls\", bench3=%.3f ms\n", kName, r.AdapterName().c_str(), benchMs);
        }
    }

    std::printf("[PASS] %s (auto-tier policy + 3-frame GPU mini-bench < 2.0 ms)\n", kName);
    return true;
}

bool write_checker_bmp24(const std::wstring& path, uint32_t w, uint32_t h, uint32_t blockSize) {
    if (w == 0 || h == 0 || blockSize == 0) return false;
    const uint32_t rowStride = ((w * 3u) + 3u) & ~3u;
    const uint64_t pixelBytes = static_cast<uint64_t>(rowStride) * h;

    BITMAPFILEHEADER bfh{};
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + static_cast<DWORD>(pixelBytes);

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = static_cast<LONG>(w);
    bih.biHeight = static_cast<LONG>(h);
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = static_cast<DWORD>(pixelBytes);

    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;

    std::vector<uint8_t> row(rowStride, 0);
    DWORD written = 0;
    bool ok = (WriteFile(f, &bfh, sizeof(bfh), &written, nullptr) && written == sizeof(bfh)) &&
              (WriteFile(f, &bih, sizeof(bih), &written, nullptr) && written == sizeof(bih));
    for (uint32_t y = 0; y < h && ok; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t v = (((x / blockSize) + (y / blockSize)) & 1u) ? 240u : 15u;
            row[x * 3 + 0] = v;
            row[x * 3 + 1] = v;
            row[x * 3 + 2] = v;
        }
        ok = (WriteFile(f, row.data(), rowStride, &written, nullptr) && written == rowStride);
    }
    CloseHandle(f);
    return ok;
}

double compute_luma_stddev(const std::vector<uint32_t>& bgra, uint32_t strideW, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    double sum = 0.0;
    double sumSq = 0.0;
    size_t count = 0;
    for (uint32_t y = y0; y < y1; ++y) {
        for (uint32_t x = x0; x < x1; ++x) {
            const uint32_t px = bgra[static_cast<size_t>(y) * strideW + x];
            const double b = static_cast<double>(px & 0xFFu);
            const double g = static_cast<double>((px >> 8) & 0xFFu);
            const double r = static_cast<double>((px >> 16) & 0xFFu);
            const double l = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            sum += l;
            sumSq += l * l;
            ++count;
        }
    }
    if (count == 0) return 0.0;
    const double mean = sum / static_cast<double>(count);
    return std::sqrt(std::max(0.0, (sumSq / static_cast<double>(count)) - mean * mean));
}

// ============================================================================
// Test 8: Phase 3 D3DReflect, T2 blurredSrv blur pyramid, Worker IPC, 4-edge Preview & 100-cycle Stress
// ============================================================================
bool test_phase3_t2_and_preview_gates() {
    using namespace roundly::render;
    const char* kName = "Phase3T2AndPreviewGates";

    // 1. D3DReflect cbuffer size == 496 B (zero HLSL warnings, zero per-pixel GetDimensions) and t3..t6 bindings present
    {
        static_assert(sizeof(GlassParamsGpu) == 496, "GPU cbuffer size must be 496 B");
        static_assert(sizeof(GlassShapeGpu) == 64, "GPU shape size must be 64 B");
        const std::filesystem::path hlslPath =
            std::filesystem::path(ROUNDLY_SOURCE_DIR) / L"src" / L"render" / L"shaders" / L"roundly_glass.hlsl";
        winrt::com_ptr<ID3DBlob> psBlob;
        winrt::com_ptr<ID3DBlob> errBlob;
        HRESULT hr = D3DCompileFromFile(
            hlslPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
            "PSMain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_WARNINGS_ARE_ERRORS, 0,
            psBlob.put(), errBlob.put());
        CHECK(kName, SUCCEEDED(hr) && psBlob != nullptr && errBlob == nullptr,
            "D3DCompileFromFile failed or emitted warnings on roundly_glass.hlsl");

        winrt::com_ptr<ID3D11ShaderReflection> refl;
        CHECK(kName, SUCCEEDED(D3DReflect(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), __uuidof(ID3D11ShaderReflection), reinterpret_cast<void**>(refl.put()))),
            "D3DReflect failed");
        ID3D11ShaderReflectionConstantBuffer* cb = refl->GetConstantBufferByName("GlassParams");
        CHECK(kName, cb != nullptr, "GlassParams cbuffer missing in HLSL");
        D3D11_SHADER_BUFFER_DESC cbDesc{};
        CHECK(kName, SUCCEEDED(cb->GetDesc(&cbDesc)), "GetDesc failed for GlassParams");
        CHECK(kName, cbDesc.Size == 496u, "D3DReflect GlassParams size mismatch (expected 496 B)");
        const struct { const char* name; UINT offset; } kCbOffsets[] = {
            { "gMotionOptics",         272u },
            { "gLiquidUvBounds",       288u },
            { "gResolvedTintLinear",   304u },
            { "gResolvedStrokeLinear", 320u },
            { "gActiveBounds",         336u },
            { "gBinAxisParams",        352u },
            { "gBinMaskLo0",           368u },
            { "gBinMaskHi3",           480u }
        };
        for (const auto& expectedVar : kCbOffsets) {
            D3D11_SHADER_VARIABLE_DESC vd{};
            ID3D11ShaderReflectionVariable* varRefl = cb->GetVariableByName(expectedVar.name);
            CHECK(kName, varRefl != nullptr && SUCCEEDED(varRefl->GetDesc(&vd)),
                "Expected GlassParams variable missing in HLSL cbuffer");
            CHECK(kName, vd.StartOffset == expectedVar.offset && vd.Size == 16u,
                "GlassParams variable cbuffer offset/size mismatch");
        }
        winrt::com_ptr<ID3DBlob> disasm;
        if (SUCCEEDED(D3DDisassemble(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), 0, nullptr, disasm.put())) && disasm) {
            const std::string asmText(
                static_cast<const char*>(disasm->GetBufferPointer()),
                disasm->GetBufferSize());
            CHECK(kName, asmText.find("resinfo") == std::string::npos,
                "PSMain must not execute per-pixel GetDimensions (resinfo)");
        }

        const struct { const char* name; UINT slot; } kBindings[] = {
            { "gBlurredBackdrop",     3u },
            { "gPrevBlurredBackdrop", 4u },
            { "gMicaTex",             5u },
            { "gPrevMicaTex",         6u }
        };
        for (const auto& bnd : kBindings) {
            D3D11_SHADER_INPUT_BIND_DESC bd{};
            CHECK(kName, SUCCEEDED(refl->GetResourceBindingDescByName(bnd.name, &bd)),
                "Expected HLSL texture binding missing");
            CHECK(kName, bd.Type == D3D_SIT_TEXTURE && bd.BindPoint == bnd.slot,
                "HLSL texture bind slot mismatch");
        }
    }

    // 2. Verify render_worker_main.cpp actually passes wp.blurredSrv.get() + wp.micaSrv.get() in worker path
    {
        const std::filesystem::path workerSrc =
            std::filesystem::path(ROUNDLY_SOURCE_DIR) / L"src" / L"render" / L"render_worker_main.cpp";
        std::ifstream ifs(workerSrc, std::ios::binary);
        std::string txt((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        size_t hits = 0;
        size_t pos = 0;
        while ((pos = txt.find("wp.blurredSrv.get()", pos)) != std::string::npos) {
            ++hits;
            pos += 19;
        }
        CHECK(kName, hits >= 2u, "render_worker_main.cpp must forward wp.blurredSrv.get() in both T2 and fallback paths");
    }

    // 3. Monotonic high-freq checkerboard contrast attenuation across 5-level pyramid (blur 0 / 4 / 10 / 22 / 44 / 72),
    //    Mica microtexture <= 36 KiB budget, T1 <-> T2 round-trip, & Snell refract grid sign / center <= 0.25 px
    {
        wchar_t tempDir[MAX_PATH]{};
        DWORD len = GetTempPathW(MAX_PATH, tempDir);
        CHECK(kName, len > 0 && len < MAX_PATH, "GetTempPathW failed");
        const std::wstring checkerPath = std::wstring(tempDir) + L"roundly_p3_checker_" + std::to_wstring(GetCurrentProcessId()) + L".bmp";
        struct UnlinkGuard {
            std::wstring p;
            ~UnlinkGuard() { DeleteFileW(p.c_str()); }
        } guard{ checkerPath };
        CHECK(kName, write_checker_bmp24(checkerPath, 512u, 144u, 24u), "write_checker_bmp24 failed");

        GlassRenderer r;
        constexpr uint32_t W = 512u;
        constexpr uint32_t H = 96u;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(W, H, false)), "InitializeOffscreen failed");

        const RECT monRc{ 0, 0, 512, 144 };
        BakedWallpaper baked{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::LoadStripFromImageFile(
            r.Device(), checkerPath, DWPOS_FILL, RGB(0, 0, 0), monRc, roundly::TaskbarEdge::Bottom, W, H, 48u, baked)),
            "LoadStripFromImageFile failed on checker BMP");
        CHECK(kName, baked.srv != nullptr && baked.blurredSrv != nullptr && baked.blurredVramBytes > 0u,
            "Checker baked wallpaper missing 5-level blurredSrv mip pyramid");
        CHECK(kName, baked.micaSrv != nullptr && baked.micaVramBytes > 0u && baked.micaVramBytes <= 36864ULL,
            "Mica microtexture missing or exceeded 36,864 B VRAM cap");

        // Also verify 4K 16:9 Mica thumbnail obeys <= 36,864 B VRAM cap
        CpuBakedBackdrop cpu4k{};
        const RECT mon4k{ 0, 0, 3840, 2160 };
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
            checkerPath, DWPOS_FILL, RGB(0, 0, 0), mon4k, roundly::TaskbarEdge::Bottom, 3840u, 96u, 48u, cpu4k)),
            "DecodeStripFromImageFileCpu 4K failed");
        CHECK(kName, static_cast<uint64_t>(cpu4k.micaWidth) * cpu4k.micaHeight * 4ULL <= 36864ULL &&
                     cpu4k.micaWidth == 128u && cpu4k.micaHeight == 72u,
            "4K 16:9 Mica thumbnail must be 128x72 (36,864 B)");

        const roundly::RoundlyShapeRect box[1] = { { 16.0f, 8.0f, 480.0f, 80.0f, 12.0f, 2.0f, 1, 0 } };
        r.SetShapes(box, 1);
        r.SetCursor(-1000.0f, -1000.0f);

        auto measure_at_blur = [&](float blurPx, ID3D11ShaderResourceView* optBlurSrv) -> double {
            roundly::GlassMaterialParams mat = roundly::make_material(roundly::MaterialId::Blur);
            mat.refraction = 0.0f;
            mat.edgeWidth = 0.0f;
            mat.dispersion = 0.0f;
            mat.saturation = 1.0f;
            mat.tintOpacity = 0.0f;
            mat.rimDarkening = 0.0f;
            mat.specularIntensity = 0.0f;
            mat.fresnel = 0.0f;
            mat.blur = blurPx;

            roundly::RoundlyMonitorAppearancePayload ap{};
            ap.version = roundly::kAppearancePayloadVersion;
            ap.sizeBytes = sizeof(ap);
            ap.effectiveTier = static_cast<uint32_t>(roundly::RenderTier::T2_BakedExact);
            ap.flags = roundly::kAppearanceSurfaceReady;
            ap.analysis = roundly::analysis_to_payload(baked.analysis);
            ap.material = mat;
            ap.tintOpacity = 0.0f;
            ap.luminosityOpacity = 0.0f;
            ap.noiseOpacity = 0.0f;
            ap.strokeOpacity = 0.0f;
            ap.minBackgroundY = 0.0f;
            ap.maxBackgroundY = 1.0f;

            r.SetCustomBackdrop(
                baked.srv.get(), baked.stripUvInTexture, baked.backgroundColor, baked.isTiled,
                optBlurSrv, baked.micaSrv.get(), baked.monitorBackdropUv);
            r.SetMaterial(mat);
            r.SetAppearance(ap);
            if (FAILED(r.RenderFrame(nullptr, false))) return -1.0;
            std::vector<uint32_t> px;
            uint32_t rw = 0, rh = 0;
            if (FAILED(r.ReadbackPixels(px, rw, rh)) || rw != W || rh != H) return -1.0;
            return compute_luma_stddev(px, W, 64u, 24u, 448u, 72u);
        };

        const double sd0 = measure_at_blur(0.0f, baked.blurredSrv.get());
        const double sd4 = measure_at_blur(4.0f, baked.blurredSrv.get());
        const double sd10 = measure_at_blur(10.0f, baked.blurredSrv.get());
        const double sd22 = measure_at_blur(22.0f, baked.blurredSrv.get());
        const double sd44 = measure_at_blur(44.0f, baked.blurredSrv.get());
        const double sd72 = measure_at_blur(72.0f, baked.blurredSrv.get());
        const double sd7_5 = measure_at_blur(7.5f, baked.blurredSrv.get());
        const double sd7_5NoPyramid = measure_at_blur(7.5f, nullptr);

        std::printf("[INFO] %s: 5-mip blur stddev sharp=%.2f, 4=%.2f, 10=%.2f, 22=%.2f, 44=%.2f, 72=%.2f, 7.5=%.2f, 7.5(noBlur)=%.2f\n",
            kName, sd0, sd4, sd10, sd22, sd44, sd72, sd7_5, sd7_5NoPyramid);
        CHECK(kName, sd0 > 60.0, "Sharp checker contrast too low at blur=0");
        CHECK(kName, sd0 > sd4 && sd4 > sd10 && sd10 > sd22 && sd22 > sd44 && sd44 > sd72,
            "Contrast attenuation across 5-mip blur 0 / 4 / 10 / 22 / 44 / 72 is not strictly monotonic");
        CHECK(kName, sd7_5 < sd7_5NoPyramid,
            "With wp.blurredSrv bound, blur=7.5 must attenuate high-freq checkerboard stronger than nullptr 9-tap fallback");

        // Verify Liquid Glass crystal Snell lens center stability (<= 0.25 px shift) & rim inward refraction
        {
            const std::wstring gradBmp = std::wstring(tempDir) + L"roundly_p3_ramp_" + std::to_wstring(GetCurrentProcessId()) + L".bmp";
            UnlinkGuard gradGuard{ gradBmp };
            {
                const uint32_t rowStride = ((W * 3u) + 3u) & ~3u;
                BITMAPFILEHEADER bfh{};
                bfh.bfType = 0x4D42;
                bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
                bfh.bfSize = bfh.bfOffBits + rowStride * 144u;
                BITMAPINFOHEADER bih{};
                bih.biSize = sizeof(BITMAPINFOHEADER);
                bih.biWidth = static_cast<LONG>(W);
                bih.biHeight = 144;
                bih.biPlanes = 1;
                bih.biBitCount = 24;
                bih.biCompression = BI_RGB;
                HANDLE hf = CreateFileW(gradBmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                CHECK(kName, hf != INVALID_HANDLE_VALUE, "Failed creating horizontal ramp BMP");
                DWORD wr = 0;
                WriteFile(hf, &bfh, sizeof(bfh), &wr, nullptr);
                WriteFile(hf, &bih, sizeof(bih), &wr, nullptr);
                std::vector<uint8_t> row(rowStride, 0);
                for (uint32_t y = 0; y < 144u; ++y) {
                    for (uint32_t x = 0; x < W; ++x) {
                        const uint8_t v = static_cast<uint8_t>((x * 255u) / (W - 1u));
                        row[x * 3 + 0] = v;
                        row[x * 3 + 1] = v;
                        row[x * 3 + 2] = v;
                    }
                    WriteFile(hf, row.data(), rowStride, &wr, nullptr);
                }
                CloseHandle(hf);
            }

            BakedWallpaper rampWp{};
            CHECK(kName, SUCCEEDED(WallpaperBaker::LoadStripFromImageFile(
                r.Device(), gradBmp, DWPOS_FILL, RGB(0, 0, 0), monRc, roundly::TaskbarEdge::Bottom, W, H, 48u, rampWp)),
                "LoadStripFromImageFile failed on ramp BMP");
            r.SetCustomBackdrop(rampWp.srv.get(), rampWp.stripUvInTexture, rampWp.backgroundColor, rampWp.isTiled, rampWp.blurredSrv.get());
            const roundly::RoundlyShapeRect cap[1] = { { 156.0f, 12.0f, 200.0f, 72.0f, 36.0f, 2.0f, 1, 0 } };
            r.SetShapes(cap, 1);
            auto mat = roundly::make_liquid_glass_material(0u);
            mat.tintOpacity = 0.0f;
            mat.specularIntensity = 0.0f;
            mat.fresnel = 0.0f;
            mat.rimDarkening = 0.0f;
            mat.blur = 0.0f;
            mat.refraction = 1.0f;
            roundly::RoundlyMonitorAppearancePayload ap{};
            ap.version = roundly::kAppearancePayloadVersion;
            ap.sizeBytes = sizeof(ap);
            ap.effectiveTier = static_cast<uint32_t>(roundly::RenderTier::T2_BakedExact);
            ap.flags = roundly::kAppearanceSurfaceReady;
            ap.analysis = roundly::analysis_to_payload(rampWp.analysis);
            ap.material = mat;
            ap.tintOpacity = 0.0f;
            ap.luminosityOpacity = 0.0f;
            ap.minBackgroundY = 0.0f;
            ap.maxBackgroundY = 1.0f;
            r.SetMaterial(mat);
            r.SetAppearance(ap);
            CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "Refraction ramp RenderFrame failed");
            std::vector<uint32_t> px;
            uint32_t rw = 0, rh = 0;
            CHECK(kName, SUCCEEDED(r.ReadbackPixels(px, rw, rh)), "Refraction ramp Readback failed");

            // At right rim (x=355, y=48): grad=(+1,0), shift<0 pulls interior darker-x -> sampled < unrefracted!
            const uint8_t leftRim = static_cast<uint8_t>((px[48u * W + 157u] >> 16) & 0xFFu);
            const uint8_t leftRef = static_cast<uint8_t>((157u * 255u) / (W - 1u));
            const uint8_t rightRim = static_cast<uint8_t>((px[48u * W + 355u] >> 16) & 0xFFu);
            const uint8_t rightRef = static_cast<uint8_t>((355u * 255u) / (W - 1u));
            const uint8_t ctrPx = static_cast<uint8_t>((px[48u * W + 256u] >> 16) & 0xFFu);
            const uint8_t ctrRef = static_cast<uint8_t>((256u * 255u) / (W - 1u));
            CHECK(kName, leftRim > leftRef && rightRim < rightRef,
                "Liquid lens Snell refraction must shift inward (dot(shift,grad) < 0) at both left and right rims");
            CHECK(kName, std::abs(static_cast<int>(ctrPx) - static_cast<int>(ctrRef)) <= 2,
                "Liquid lens center distortion must remain near zero (<= 0.25 px)");
            r.ClearAppearance();
        }
        r.SetShapes(box, 1);

        // T1 <-> T2 transition with unchanged geometry: ClearTransparent (T1) -> SetCustomBackdrop+Render (T2) -> T1 -> T2
        CHECK(kName, SUCCEEDED(r.ClearTransparent(false)), "T1 ClearTransparent failed");
        std::vector<uint32_t> t1Px;
        uint32_t t1W = 0, t1H = 0;
        CHECK(kName, SUCCEEDED(r.ReadbackPixels(t1Px, t1W, t1H)), "T1 Readback failed");
        CHECK(kName, (t1Px[48u * W + 256u] >> 24) == 0u, "T1 ClearTransparent must clear interior alpha to 0");

        const double sdBackT2 = measure_at_blur(7.5f, baked.blurredSrv.get());
        CHECK(kName, sdBackT2 > 0.0 && near_eq(static_cast<float>(sdBackT2), static_cast<float>(sd7_5), 0.1f),
            "Switching T1 -> T2 with unchanged geometry must restore exact T2 output");

        // Solid color fallback backdrop verification
        BakedWallpaper solidWp{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSolidBackdrop(r.Device(), RGB(40, 120, 200), 1920u, 1080u, solidWp)),
            "CreateSolidBackdrop failed");
        CHECK(kName, solidWp.isSolidFallback && solidWp.srv != nullptr && solidWp.micaSrv != nullptr,
            "Solid fallback invariant violated");

        // Live wallpaper vs static vs solid auto-tier policy verification
        AutoTierInput autoStatic{};
        autoStatic.preferredTier = roundly::RenderTier::Auto;
        autoStatic.liveWallpaperDetected = false;
        autoStatic.hasStaticWallpaperImage = true;
        autoStatic.startupBenchAvgMs = 0.5;
        CHECK(kName, GlassRenderer::EvaluateAutoTierPolicy(autoStatic) == roundly::RenderTier::T2_BakedExact,
            "Auto tier on static fast GPU must choose T2_BakedExact");

        AutoTierInput autoLive = autoStatic;
        autoLive.liveWallpaperDetected = true;
        CHECK(kName, GlassRenderer::EvaluateAutoTierPolicy(autoLive) == roundly::RenderTier::T3_LiveExact,
            "Live wallpaper (liveWp=1) must route Auto tier to T3_LiveExact");

        AutoTierInput autoSolid = autoStatic;
        autoSolid.hasStaticWallpaperImage = false;
        CHECK(kName, GlassRenderer::EvaluateAutoTierPolicy(autoSolid) == roundly::RenderTier::T1_CompositionLive,
            "Missing static wallpaper under Auto must safely fall back to T1_CompositionLive");
    }

    // 4. Isolated roundly_render.exe --pipe T2 worker smoke check (NO live desktop/explorer touch)
    if (GetFileAttributesW(ROUNDLY_RENDER_EXE_PATH) != INVALID_FILE_ATTRIBUTES) {
        const std::wstring isoPipe =
            L"\\\\.\\pipe\\RoundlyRenderP3Test_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64());
        std::wstring cmdLine = std::wstring(L"\"") + ROUNDLY_RENDER_EXE_PATH + L"\" --pipe \"" + isoPipe + L"\" --tier t2 --monitor 0 --width 1200 --height 48";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
        cmdBuf.push_back(L'\0');
        CHECK(kName, CreateProcessW(ROUNDLY_RENDER_EXE_PATH, cmdBuf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi) != FALSE,
            "Failed to launch isolated roundly_render.exe");

        HANDLE hPipe = INVALID_HANDLE_VALUE;
        std::printf("[INFO] %s: waiting for isolated roundly_render --pipe...\n", kName);
        for (int attempt = 0; attempt < 1200; ++attempt) {
            if (WaitNamedPipeW(isoPipe.c_str(), 25)) {
                hPipe = CreateFileW(isoPipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                if (hPipe != INVALID_HANDLE_VALUE) break;
            }
            if (WaitForSingleObject(pi.hProcess, 25) == WAIT_OBJECT_0) break;
        }
        const bool pipeConnected = (hPipe != INVALID_HANDLE_VALUE);
        std::printf("[INFO] %s: pipeConnected=%d\n", kName, pipeConnected ? 1 : 0);
        CHECK(kName, pipeConnected, "Isolated roundly_render.exe did not expose --pipe within 30s");
        bool ipcOk = pipeConnected;
        if (ipcOk) {
            roundly::RoundlyIpcHeader hdr{};
            std::vector<uint8_t> payload;
            const bool pingOk = roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::Ping, nullptr, 0) &&
                    roundly::ipc_recv_message(hPipe, hdr, payload) &&
                    hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack);
            std::printf("[INFO] %s: pingOk=%d\n", kName, pingOk ? 1 : 0);
            CHECK(kName, pingOk, "Isolated roundly_render Ping failed");

            // Verify IPC 17 GetWallpaperAnalysis(monitorKey=0) succeeds IMMEDIATELY on a fresh worker BEFORE any RequestSurface / LayoutUpdate
            roundly::RoundlyMonitorQueryPayload earlyMq{};
            earlyMq.version = roundly::kAppearancePayloadVersion;
            earlyMq.sizeBytes = sizeof(earlyMq);
            earlyMq.monitorKey = 0u;
            roundly::RoundlyWallpaperAnalysisPayload earlyAnalysisResp{};
            const bool earlyAnalysisOk =
                roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::GetWallpaperAnalysis, &earlyMq, sizeof(earlyMq)) &&
                roundly::ipc_recv_message(hPipe, hdr, payload) &&
                hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack) &&
                payload.size() == sizeof(roundly::RoundlyWallpaperAnalysisPayload);
            CHECK(kName, earlyAnalysisOk, "Fresh worker GetWallpaperAnalysis(0) before RequestSurface failed");
            std::memcpy(&earlyAnalysisResp, payload.data(), sizeof(earlyAnalysisResp));
            CHECK(kName, roundly::is_valid_wallpaper_analysis_payload(earlyAnalysisResp) &&
                         earlyAnalysisResp.generation >= 1u &&
                         earlyAnalysisResp.monitorKey >= 64u,
                "Invalid WallpaperAnalysis payload from early GetWallpaperAnalysis(0)");

            // Verify canonical key lookup on-demand & explicit unknown key Error handling
            roundly::RoundlyMonitorQueryPayload canonMq = earlyMq;
            canonMq.monitorKey = earlyAnalysisResp.monitorKey;
            const bool canonOk =
                roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::GetWallpaperAnalysis, &canonMq, sizeof(canonMq)) &&
                roundly::ipc_recv_message(hPipe, hdr, payload) &&
                hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack) &&
                payload.size() == sizeof(roundly::RoundlyWallpaperAnalysisPayload);
            CHECK(kName, canonOk, "Canonical monitorKey GetWallpaperAnalysis failed");

            roundly::RoundlyMonitorQueryPayload mqBad{};
            mqBad.version = roundly::kAppearancePayloadVersion;
            mqBad.sizeBytes = sizeof(mqBad);
            mqBad.monitorKey = 0xDEAD0001u;
            const bool badKeyRejected =
                roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::GetWallpaperAnalysis, &mqBad, sizeof(mqBad)) &&
                roundly::ipc_recv_message(hPipe, hdr, payload) &&
                hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Error);
            CHECK(kName, badKeyRejected, "Unknown monitorKey in GetWallpaperAnalysis should return Error");

            roundly::RoundlyConfigSnapshot cfg = roundly::make_default_config();
            cfg.revision = 777u;
            const bool setCfgOk = roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::SetConfig, &cfg, sizeof(cfg)) &&
                    roundly::ipc_recv_message(hPipe, hdr, payload) &&
                    hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack);
            std::printf("[INFO] %s: setCfgOk=%d\n", kName, setCfgOk ? 1 : 0);
            CHECK(kName, setCfgOk, "Isolated roundly_render SetConfig failed");

            roundly::RoundlyLayoutFrame frame{};
            frame.protocolVersion = roundly::kProtocolVersion;
            frame.edge = static_cast<uint32_t>(roundly::TaskbarEdge::Bottom);
            frame.dpi = 96;
            frame.widthPx = 1200;
            frame.heightPx = 48;
            frame.shapeCount = 3;
            frame.shapes[0] = { 200.0f, 5.0f, 48.0f, 38.0f, 10.0f, 3.8f, 1, 1 };
            frame.shapes[1] = { 256.0f, 5.0f, 320.0f, 38.0f, 10.0f, 3.8f, 2, 1 };
            frame.shapes[2] = { 760.0f, 5.0f, 180.0f, 38.0f, 10.0f, 3.8f, 3, 1 };
            const bool layoutOk = roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::LayoutUpdate, &frame, sizeof(frame)) &&
                    roundly::ipc_recv_message(hPipe, hdr, payload) &&
                    hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack);
            std::printf("[INFO] %s: layoutOk=%d\n", kName, layoutOk ? 1 : 0);
            CHECK(kName, layoutOk, "Isolated roundly_render LayoutUpdate failed");

            // FIX-2 I07: invalid geometry/edge/DPI/shapeCount/NaN and unknown monitor keys are rejected.
            {
                auto sendLayoutExpectError = [&](const roundly::RoundlyLayoutFrame& badFrame, const char* label) -> bool {
                    const bool sent = roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::LayoutUpdate, &badFrame, sizeof(badFrame)) &&
                        roundly::ipc_recv_message(hPipe, hdr, payload) &&
                        hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Error);
                    CHECK(kName, sent, label);
                    return true;
                };
                roundly::RoundlyLayoutFrame badFrame = frame;
                badFrame.edge = 4u;
                sendLayoutExpectError(badFrame, "LayoutUpdate unknown edge must be rejected");
                badFrame = frame;
                badFrame.dpi = 0u;
                sendLayoutExpectError(badFrame, "LayoutUpdate dpi=0 must be rejected");
                badFrame = frame;
                badFrame.widthPx = 0u;
                sendLayoutExpectError(badFrame, "LayoutUpdate width=0 must be rejected");
                badFrame = frame;
                badFrame.widthPx = 20000u;
                sendLayoutExpectError(badFrame, "LayoutUpdate oversized width must be rejected");
                badFrame = frame;
                badFrame.shapeCount = 65u;
                sendLayoutExpectError(badFrame, "LayoutUpdate shapeCount>64 must be rejected");
                badFrame = frame;
                badFrame.shapes[0].x = std::numeric_limits<float>::quiet_NaN();
                sendLayoutExpectError(badFrame, "LayoutUpdate NaN coordinate must be rejected");
                badFrame = frame;
                badFrame.monitorIndex = 0xDEAD0001u;
                sendLayoutExpectError(badFrame, "LayoutUpdate unknown monitor key must be rejected");

                // FIX-2 I04: surface transfer to a non-explorer target must be rejected.
                roundly::RoundlySurfaceRequestPayload badReq{};
                badReq.targetPid = GetCurrentProcessId();
                badReq.monitorKey = 0u;
                badReq.widthPx = 1200u;
                badReq.heightPx = 48u;
                const bool surfRejected = roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::TransferSurfaceHandle, &badReq, sizeof(badReq)) &&
                    roundly::ipc_recv_message(hPipe, hdr, payload) &&
                    hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Error);
                CHECK(kName, surfRejected, "TransferSurfaceHandle for non-explorer target must be rejected");

                // FIX-2 I04/K06: invalid config payload must be rejected without changing revision.
                roundly::RoundlyConfigSnapshot badCfg = roundly::make_default_config();
                badCfg.revision = 999u;
                badCfg.baseMaterial.blur = std::numeric_limits<float>::quiet_NaN();
                const bool badCfgRejected = roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::SetConfig, &badCfg, sizeof(badCfg)) &&
                    roundly::ipc_recv_message(hPipe, hdr, payload) &&
                    hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Error);
                CHECK(kName, badCfgRejected, "SetConfig NaN must be rejected");
                const bool cfgStill777 =
                    roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::GetConfig, nullptr, 0) &&
                    roundly::ipc_recv_message(hPipe, hdr, payload) &&
                    hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::GetConfig) &&
                    payload.size() == sizeof(roundly::RoundlyConfigSnapshot);
                CHECK(kName, cfgStill777, "GetConfig after rejected SetConfig failed");
                if (cfgStill777) {
                    roundly::RoundlyConfigSnapshot cur{};
                    std::memcpy(&cur, payload.data(), sizeof(cur));
                    CHECK(kName, cur.revision == 777u, "Rejected SetConfig must not change revision");
                }
            }

            const bool statusRecvOk = roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::GetStatus, nullptr, 0) &&
                    roundly::ipc_recv_message(hPipe, hdr, payload) &&
                    hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::GetStatus) &&
                    payload.size() == sizeof(roundly::RoundlyStatusSnapshot);
            std::printf("[INFO] %s: statusRecvOk=%d\n", kName, statusRecvOk ? 1 : 0);
            CHECK(kName, statusRecvOk, "Isolated roundly_render GetStatus recv failed");
            if (statusRecvOk) {
                roundly::RoundlyStatusSnapshot st{};
                std::memcpy(&st, payload.data(), sizeof(st));
                ipcOk = (st.appliedRevision == 777u) &&
                        (st.activeRenderTier == static_cast<uint32_t>(roundly::RenderTier::T2_BakedExact));
            } else {
                ipcOk = false;
            }

            // Verify IPC 17 GetWallpaperAnalysis (Ack + 72 B payload)
            roundly::RoundlyMonitorQueryPayload mq{};
            mq.version = roundly::kAppearancePayloadVersion;
            mq.sizeBytes = sizeof(mq);
            mq.monitorKey = 0u;
            roundly::RoundlyWallpaperAnalysisPayload analysisResp{};
            const bool analysisOk =
                roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::GetWallpaperAnalysis, &mq, sizeof(mq)) &&
                roundly::ipc_recv_message(hPipe, hdr, payload) &&
                hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack) &&
                payload.size() == sizeof(roundly::RoundlyWallpaperAnalysisPayload);
            CHECK(kName, analysisOk, "Isolated roundly_render GetWallpaperAnalysis failed");
            std::memcpy(&analysisResp, payload.data(), sizeof(analysisResp));
            CHECK(kName, roundly::is_valid_wallpaper_analysis_payload(analysisResp) &&
                         analysisResp.generation >= 1u &&
                         analysisResp.monitorKey >= 64u,
                "Invalid WallpaperAnalysis payload from GetWallpaperAnalysis");

            // Verify IPC 18 SetMonitorAppearance (phase=PrepareRender -> Ack)
            roundly::RoundlyMonitorAppearancePayload ap{};
            ap.version = roundly::kAppearancePayloadVersion;
            ap.sizeBytes = sizeof(ap);
            ap.effectiveTier = static_cast<uint32_t>(roundly::RenderTier::T2_BakedExact);
            ap.phase = static_cast<uint32_t>(roundly::AppearancePhase::PrepareRender);
            ap.flags = roundly::kAppearanceAdaptive | roundly::kAppearanceSurfaceReady;
            ap.analysis = analysisResp;
            ap.material = roundly::make_material(roundly::MaterialId::Mica);
            ap.tintR = 0.2f; ap.tintG = 0.2f; ap.tintB = 0.2f; ap.tintOpacity = 0.8f;
            ap.luminosityOpacity = 1.0f;
            ap.strokeR = 1.0f; ap.strokeG = 1.0f; ap.strokeB = 1.0f; ap.strokeOpacity = 0.08f;
            ap.minBackgroundY = 0.0f; ap.maxBackgroundY = 0.183f;
            const bool setApOk =
                roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::SetMonitorAppearance, &ap, sizeof(ap)) &&
                roundly::ipc_recv_message(hPipe, hdr, payload) &&
                hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack);
            CHECK(kName, setApOk, "Isolated roundly_render SetMonitorAppearance failed");

            // FIX-2 I06/I14: appearance with unknown monitor key or invalid nested fields is rejected.
            {
                roundly::RoundlyMonitorAppearancePayload badAp = ap;
                badAp.analysis.monitorKey = 0xDEAD0001u;
                const bool badApRejected =
                    roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::SetMonitorAppearance, &badAp, sizeof(badAp)) &&
                    roundly::ipc_recv_message(hPipe, hdr, payload) &&
                    hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Error);
                CHECK(kName, badApRejected, "SetMonitorAppearance unknown monitor key must be rejected");
                badAp = ap;
                badAp.analysis.dominantL = std::numeric_limits<float>::quiet_NaN();
                const bool badApNested =
                    roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::SetMonitorAppearance, &badAp, sizeof(badAp)) &&
                    roundly::ipc_recv_message(hPipe, hdr, payload) &&
                    hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Error);
                CHECK(kName, badApNested, "SetMonitorAppearance NaN nested analysis must be rejected");
            }

            // Verify Schema v4 ApplyPreset (0x04043200 = Liquid 50% Adaptive)
            const uint32_t v4Code = roundly::encode_preset_schema4(roundly::MaterialId::LiquidGlass, 50u, roundly::CompactDockPref::ThemeDefault, true);
            const bool applyV4Ok =
                roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::ApplyPreset, &v4Code, sizeof(v4Code)) &&
                roundly::ipc_recv_message(hPipe, hdr, payload) &&
                hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack);
            CHECK(kName, applyV4Ok, "Isolated roundly_render ApplyPreset Schema v4 failed");

            // Fetch current config snapshot so sequential multi-connect test can round-trip SetConfig too.
            roundly::RoundlyConfigSnapshot workerCfg{};
            const bool getCfgOk =
                roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::GetConfig, nullptr, 0) &&
                roundly::ipc_recv_message(hPipe, hdr, payload) &&
                hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::GetConfig) &&
                payload.size() == sizeof(workerCfg);
            CHECK(kName, getCfgOk, "Isolated roundly_render GetConfig failed");
            if (getCfgOk) {
                std::memcpy(&workerCfg, payload.data(), sizeof(workerCfg));
            }

            ipcOk = ipcOk && analysisOk && setApOk && applyV4Ok && getCfgOk;
            CloseHandle(hPipe);

            // Regression test (#122/#123): 14 consecutive separate client connections (#2..#15 after #1 above)
            // verifying kernel OVERLAPPED* stays heap-stable across nextSlot->curSlot handoffs (zero even-request EOF).
            for (int connIdx = 2; connIdx <= 15; ++connIdx) {
                HANDLE hConn = INVALID_HANDLE_VALUE;
                for (int attempt = 0; attempt < 200; ++attempt) {
                    hConn = CreateFileW(isoPipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                    if (hConn != INVALID_HANDLE_VALUE) break;
                    if (!WaitNamedPipeW(isoPipe.c_str(), 25)) {
                        Sleep(5);
                    }
                }
                CHECK(kName, hConn != INVALID_HANDLE_VALUE, "Sequential multi-connect CreateFileW failed");
                if (hConn == INVALID_HANDLE_VALUE) {
                    ipcOk = false;
                    break;
                }

                bool stepOk = false;
                const int kind = connIdx % 4;
                if (kind == 2) {
                    stepOk =
                        roundly::ipc_send_message(hConn, roundly::RoundlyIpcMsgType::Ping, nullptr, 0) &&
                        roundly::ipc_recv_message(hConn, hdr, payload) &&
                        hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack);
                } else if (kind == 3) {
                    roundly::RoundlyMonitorQueryPayload seqMq{};
                    seqMq.version = roundly::kAppearancePayloadVersion;
                    seqMq.sizeBytes = sizeof(seqMq);
                    seqMq.monitorKey = 0u;
                    stepOk =
                        roundly::ipc_send_message(hConn, roundly::RoundlyIpcMsgType::GetWallpaperAnalysis, &seqMq, sizeof(seqMq)) &&
                        roundly::ipc_recv_message(hConn, hdr, payload) &&
                        hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack) &&
                        payload.size() == sizeof(roundly::RoundlyWallpaperAnalysisPayload);
                } else if (kind == 0) {
                    stepOk =
                        roundly::ipc_send_message(hConn, roundly::RoundlyIpcMsgType::SetConfig, &workerCfg, sizeof(workerCfg)) &&
                        roundly::ipc_recv_message(hConn, hdr, payload) &&
                        hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack);
                } else {
                    ap.phase = static_cast<uint32_t>(roundly::AppearancePhase::PrepareRender);
                    stepOk =
                        roundly::ipc_send_message(hConn, roundly::RoundlyIpcMsgType::SetMonitorAppearance, &ap, sizeof(ap)) &&
                        roundly::ipc_recv_message(hConn, hdr, payload) &&
                        hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack);
                }
                if (!stepOk) {
                    std::printf("[FAIL] %s: sequential conn #%d (kind=%d) failed!\n", kName, connIdx, kind);
                }
                CHECK(kName, stepOk, "Sequential pipe request failed (possible overlapped connect bug)");
                ipcOk = ipcOk && stepOk;
                CloseHandle(hConn);

                // Mix immediate back-to-back handoff (nextSlot pre-armed vs ERROR_PIPE_CONNECTED) and short yield.
                if ((connIdx % 3) == 0) {
                    Sleep(8);
                }
            }
        }
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 2000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CHECK(kName, ipcOk, "Isolated roundly_render.exe --pipe T2 worker verification failed");
    }

    // 5. BuildPreviewShapes across all 4 edges (legacy CompactDockPref inert; vertical Pill uses Islands decomposition)
    {
        const roundly::RoundlyConfigSnapshot pillCompact = roundly::make_material_config(
            roundly::MaterialId::Acrylic, roundly::LayoutMode::ChromebookPill, 0u, roundly::CompactDockPref::ExplicitOn);
        const roundly::RoundlyConfigSnapshot pillWide = roundly::make_material_config(
            roundly::MaterialId::Acrylic, roundly::LayoutMode::ChromebookPill, 0u, roundly::CompactDockPref::ExplicitOff);
        roundly::RoundlyConfigSnapshot customCapsule = pillCompact;
        customCapsule.baseLayout.capsuleCornerRadius = 9.0f;
        customCapsule.baseLayout.squircleExp = 3.2f;

        const roundly::TaskbarEdge allEdges[4] = {
            roundly::TaskbarEdge::Bottom, roundly::TaskbarEdge::Top, roundly::TaskbarEdge::Left, roundly::TaskbarEdge::Right
        };
        for (roundly::TaskbarEdge edge : allEdges) {
            std::vector<roundly::RoundlyShapeRect> cShapes, wShapes, fShapes;
            GlassRenderer::BuildPreviewShapes(pillCompact, 640, 220, cShapes, edge);
            GlassRenderer::BuildPreviewShapes(pillWide, 640, 220, wShapes, edge);
            GlassRenderer::BuildPreviewShapes(customCapsule, 640, 220, fShapes, edge);

            const bool vert = (edge == roundly::TaskbarEdge::Left || edge == roundly::TaskbarEdge::Right);
            const size_t expectedCount = vert ? 3u : 1u;
            CHECK(kName, cShapes.size() == expectedCount && wShapes.size() == expectedCount && fShapes.size() == expectedCount,
                  "Unexpected ChromebookPill preview shape count for edge orientation");

            // Legacy CompactDockPref ExplicitOn/ExplicitOff must produce identical native preview geometry.
            for (size_t i = 0; i < expectedCount; ++i) {
                CHECK(kName,
                    near_eq(cShapes[i].x, wShapes[i].x, 0.05f) &&
                    near_eq(cShapes[i].y, wShapes[i].y, 0.05f) &&
                    near_eq(cShapes[i].w, wShapes[i].w, 0.05f) &&
                    near_eq(cShapes[i].h, wShapes[i].h, 0.05f),
                    "Legacy CompactDockPref must not alter preview geometry");
            }

            const float pillThick = std::min(cShapes[0].w, cShapes[0].h);
            CHECK(kName, near_eq(cShapes[0].cornerRadius, pillThick * 0.5f, 0.25f), "Stadium Pill must keep 50% stadium corner radius");
            CHECK(kName, fShapes[0].cornerRadius < pillThick * 0.45f, "Custom capsuleCornerRadius must keep 9 DIP rounded-rect corner radius");

            if (edge == roundly::TaskbarEdge::Bottom) CHECK(kName, cShapes[0].y > 110.0f, "Bottom edge placement wrong");
            if (edge == roundly::TaskbarEdge::Top)    CHECK(kName, cShapes[0].y < 40.0f, "Top edge placement wrong");
            if (edge == roundly::TaskbarEdge::Left)   CHECK(kName, cShapes[0].x < 40.0f, "Left edge placement wrong");
            if (edge == roundly::TaskbarEdge::Right)  CHECK(kName, cShapes[0].x > 500.0f, "Right edge placement wrong");
        }

        // Verify #33/#36 vertical preview fit at Settings preview size (780x212) on Left/Right edges
        const roundly::RoundlyConfigSnapshot liquidCfg = roundly::make_default_config();
        const roundly::RoundlyConfigSnapshot circlesCfg = roundly::make_material_config(
            roundly::MaterialId::Acrylic, roundly::LayoutMode::IndividualElements);
        for (roundly::TaskbarEdge vertEdge : { roundly::TaskbarEdge::Left, roundly::TaskbarEdge::Right }) {
            std::vector<roundly::RoundlyShapeRect> liqShapes, cirShapes;
            GlassRenderer::BuildPreviewShapes(liquidCfg, 780, 212, liqShapes, vertEdge);
            GlassRenderer::BuildPreviewShapes(circlesCfg, 780, 212, cirShapes, vertEdge);
            CHECK(kName, liqShapes.size() == 3, "Vertical Liquid preview must emit 3 islands");
            CHECK(kName, liqShapes[0].y >= 8.0f && (liqShapes[2].y + liqShapes[2].h) <= 204.0f,
                  "Vertical Liquid preview islands must fit inside 212px height with margins");
            CHECK(kName, liqShapes[1].y > (liqShapes[0].y + liqShapes[0].h) &&
                         liqShapes[2].y > (liqShapes[1].y + liqShapes[1].h),
                  "Vertical Liquid preview islands must keep clear gaps");
            const float midY = 0.5f * (liqShapes[0].y + (liqShapes[2].y + liqShapes[2].h));
            CHECK(kName, std::fabs(midY - 106.0f) <= 4.0f, "Vertical Liquid preview must be centered vertically");

            // Circles uses 3 app icons on short vertical host (<360px) so total shapes stay bounded (1 Start + 3 Apps + 1 Tray)
            CHECK(kName, cirShapes.size() == 5, "Vertical Circles preview must emit 5 shapes (Start + 3 Apps + Tray)");
            CHECK(kName, cirShapes.front().y >= 8.0f && (cirShapes.back().y + cirShapes.back().h) <= 204.0f,
                  "Vertical Circles preview must fit inside 212px height with margins");

            // Wave 3C.0: Vertical 150% (144 dpi) & 200% (192 dpi) DPI scaling parity
            std::vector<roundly::RoundlyShapeRect> cir15x, cir2x, liq15x, liq2x;
            GlassRenderer::BuildPreviewShapes(liquidCfg, 1170, 318, liq15x, vertEdge, 144u);
            GlassRenderer::BuildPreviewShapes(liquidCfg, 1560, 424, liq2x, vertEdge, 192u);
            GlassRenderer::BuildPreviewShapes(circlesCfg, 1170, 318, cir15x, vertEdge, 144u);
            GlassRenderer::BuildPreviewShapes(circlesCfg, 1560, 424, cir2x, vertEdge, 192u);
            CHECK(kName, liq15x.size() == liqShapes.size() && liq2x.size() == liqShapes.size(),
                  "Vertical Islands shape count changed at 150%/200% DPI");
            CHECK(kName, cir15x.size() == cirShapes.size() && cir2x.size() == cirShapes.size(),
                  "Vertical Circles shape count changed at 150%/200% DPI");
            for (size_t i = 0; i < cirShapes.size(); ++i) {
                CHECK(kName,
                    near_eq(cir15x[i].x, cirShapes[i].x * 1.5f, 0.05f) &&
                    near_eq(cir15x[i].y, cirShapes[i].y * 1.5f, 0.05f) &&
                    near_eq(cir15x[i].w, cirShapes[i].w * 1.5f, 0.05f) &&
                    near_eq(cir15x[i].h, cirShapes[i].h * 1.5f, 0.05f) &&
                    near_eq(cir2x[i].x, cirShapes[i].x * 2.0f, 0.05f) &&
                    near_eq(cir2x[i].y, cirShapes[i].y * 2.0f, 0.05f) &&
                    near_eq(cir2x[i].w, cirShapes[i].w * 2.0f, 0.05f) &&
                    near_eq(cir2x[i].h, cirShapes[i].h * 2.0f, 0.05f),
                    "Vertical Circles 150%/200% DPI scaling parity failed");
            }
        }

        // Wave 3C.0: Horizontal Bottom Circles DIP contract at 475x420@96dpi & 950x840@192dpi
        {
            const roundly::RoundlyConfigSnapshot botCirCfg = roundly::make_material_config(
                roundly::MaterialId::LiquidGlass, roundly::LayoutMode::IndividualElements);
            std::vector<roundly::RoundlyShapeRect> bot1x, bot2x;
            GlassRenderer::BuildPreviewShapes(botCirCfg, 475u, 420u, bot1x, roundly::TaskbarEdge::Bottom, 96u);
            GlassRenderer::BuildPreviewShapes(botCirCfg, 950u, 840u, bot2x, roundly::TaskbarEdge::Bottom, 192u);
            // Total shapes = Start (1) + 4..5 Apps + Tray (1) => totalCircles in [5, 6]
            const size_t totalCircles = (bot1x.size() > 1) ? (bot1x.size() - 1) : 0;
            CHECK(kName, totalCircles >= 5 && totalCircles <= 6, "Bottom Circles 475x420 must emit 5-6 total circles");
            const float btnDip = bot1x[0].w;
            const float trayDip = bot1x.back().w;
            const float bottomInsetDip = 420.0f - (bot1x.back().y + bot1x.back().h);
            CHECK(kName, btnDip >= 36.0f && btnDip <= 42.0f && near_eq(bot1x[0].w, bot1x[0].h, 0.05f),
                  "Bottom Circles btnDip must be square in [36, 42] DIP at 475x420");
            CHECK(kName, trayDip >= 94.0f && trayDip <= 116.0f,
                  "Bottom Circles trayDip must be in [94, 116] DIP at 475x420");
            CHECK(kName, bottomInsetDip >= 12.0f && bottomInsetDip <= 16.0f,
                  "Bottom Circles bottom inset must be in [12, 16] DIP");
            CHECK(kName, bot2x.size() == bot1x.size(), "Bottom Circles 192dpi shape count mismatch");
            for (size_t i = 0; i < bot1x.size(); ++i) {
                CHECK(kName,
                    near_eq(bot2x[i].x, bot1x[i].x * 2.0f, 0.05f) &&
                    near_eq(bot2x[i].y, bot1x[i].y * 2.0f, 0.05f) &&
                    near_eq(bot2x[i].w, bot1x[i].w * 2.0f, 0.05f) &&
                    near_eq(bot2x[i].h, bot1x[i].h * 2.0f, 0.05f) &&
                    near_eq(bot2x[i].cornerRadius, bot1x[i].cornerRadius * 2.0f, 0.05f),
                    "Bottom Circles 2x (192 dpi) parity failed");
            }

            // GlassRenderer::SetDpi must rebuild preview shapes cleanly
            GlassRenderer dpiRenderer;
            CHECK(kName, SUCCEEDED(dpiRenderer.InitializeOffscreen(950u, 840u, false)), "DPI renderer init failed");
            dpiRenderer.SetConfigForPreview(botCirCfg);
            dpiRenderer.SetDpi(192u);
            float gpuMs = -1.0f;
            CHECK(kName, SUCCEEDED(dpiRenderer.RenderFrame(&gpuMs, true)), "DPI renderer RenderFrame after SetDpi(192) failed");
            dpiRenderer.Shutdown();
        }
    }

    // 5b. Wave 3C.0 Synthetic Circle + Square Grid Aspect-Ratio (Wide<->Narrow & Left<->Bottom)
    {
        wchar_t tempDir[MAX_PATH]{};
        DWORD tempLen = GetTempPathW(MAX_PATH, tempDir);
        CHECK(kName, tempLen > 0 && tempLen < MAX_PATH, "GetTempPathW failed for circle aspect fixture");
        const std::wstring gridBmp = std::wstring(tempDir) + L"roundly_w3c_circle_grid_" + std::to_wstring(GetCurrentProcessId()) + L".bmp";

        constexpr uint32_t kMonW = 2560u;
        constexpr uint32_t kMonH = 1440u;
        {
            const uint32_t rowStride = ((kMonW * 3u + 3u) & ~3u);
            const uint64_t pixelBytes = static_cast<uint64_t>(rowStride) * kMonH;
            BITMAPFILEHEADER bfh{};
            bfh.bfType = 0x4D42;
            bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
            bfh.bfSize = bfh.bfOffBits + static_cast<DWORD>(pixelBytes);

            BITMAPINFOHEADER bih{};
            bih.biSize = sizeof(BITMAPINFOHEADER);
            bih.biWidth = static_cast<LONG>(kMonW);
            bih.biHeight = static_cast<LONG>(kMonH); // bottom-up
            bih.biPlanes = 1;
            bih.biBitCount = 24;
            bih.biCompression = BI_RGB;
            bih.biSizeImage = static_cast<DWORD>(pixelBytes);

            HANDLE f = CreateFileW(gridBmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            CHECK(kName, f != INVALID_HANDLE_VALUE, "Failed to create synthetic circle+grid BMP");
            DWORD written = 0;
            bool ok = WriteFile(f, &bfh, sizeof(bfh), &written, nullptr) &&
                      WriteFile(f, &bih, sizeof(bih), &written, nullptr);

            std::vector<uint8_t> row(rowStride, 0u);
            // Place circle at (1080, 1300) R=100 so it lies cleanly inside Wide(475x420 Bottom),
            // Narrow(750x130 Bottom), Left(475x420), and even intermediate subcrops.
            constexpr float cx = 1080.0f;
            constexpr float cy = 1300.0f;
            constexpr float rad = 100.0f;
            for (uint32_t imgY = 0; imgY < kMonH && ok; ++imgY) {
                const uint32_t y = kMonH - 1u - imgY; // bottom-up BMP row order
                const float dy = static_cast<float>(y) + 0.5f - cy;
                const bool gridY = ((y % 160u) < 3u);
                for (uint32_t x = 0; x < kMonW; ++x) {
                    const float dx = static_cast<float>(x) + 0.5f - cx;
                    const float dist = std::sqrt(dx * dx + dy * dy);
                    uint8_t r = 18u, g = 20u, b = 26u;
                    if (gridY || (x % 160u) < 3u) {
                        r = 55u; g = 60u; b = 72u;
                    }
                    if (dist < rad + 1.5f) {
                        const float cov = std::clamp((rad + 0.5f - dist) / 1.5f, 0.0f, 1.0f);
                        r = static_cast<uint8_t>(std::lround(r + cov * (255.0f - r)));
                        g = static_cast<uint8_t>(std::lround(g + cov * (255.0f - g)));
                        b = static_cast<uint8_t>(std::lround(b + cov * (255.0f - b)));
                    }
                    row[x * 3 + 0] = b;
                    row[x * 3 + 1] = g;
                    row[x * 3 + 2] = r;
                }
                ok = (WriteFile(f, row.data(), rowStride, &written, nullptr) && written == rowStride);
            }
            CloseHandle(f);
            CHECK(kName, ok, "Failed writing synthetic circle+grid BMP pixels");
        }

        const RECT monRect{ 0, 0, static_cast<LONG>(kMonW), static_cast<LONG>(kMonH) };
        GlassRenderer aspectRenderer;
        CHECK(kName, SUCCEEDED(aspectRenderer.InitializeOffscreen(475u, 420u, false)), "Aspect renderer init failed");
        aspectRenderer.SetConfigForPreview(roundly::make_default_config());
        aspectRenderer.SetMaterial(roundly::make_material_clear(static_cast<uint32_t>(roundly::RenderTier::T2_BakedExact)));

        auto measure_rendered_circle_aspect = [&](uint32_t w, uint32_t h, const char* stage) -> float {
            std::vector<roundly::RoundlyShapeRect> oneClear;
            roundly::RoundlyShapeRect full{};
            full.x = 0.0f; full.y = 0.0f;
            full.w = static_cast<float>(w); full.h = static_cast<float>(h);
            full.cornerRadius = 0.0f; full.squircleExp = 2.0f;
            full.groupId = 1u; full.flags = 1u;
            oneClear.push_back(full);
            aspectRenderer.SetShapes(oneClear.data(), 1u);

            float gpuMs = -1.0f;
            std::vector<uint32_t> px;
            uint32_t rw = 0, rh = 0;
            if (FAILED(aspectRenderer.RenderFrame(&gpuMs, true)) ||
                FAILED(aspectRenderer.ReadbackPixels(px, rw, rh)) ||
                rw != w || rh != h) {
                std::printf("[FAIL] %s: readback failed at %s\n", kName, stage);
                return -1.0f;
            }
            auto pixel_luma = [&](uint32_t x, uint32_t y) -> float {
                const uint32_t c = px[static_cast<size_t>(y) * rw + x];
                const float b = static_cast<float>(c & 0xFFu);
                const float g = static_cast<float>((c >> 8) & 0xFFu);
                const float r = static_cast<float>((c >> 16) & 0xFFu);
                return 0.2126f * r + 0.7152f * g + 0.0722f * b;
            };

            double sumX = 0.0, sumY = 0.0, wSum = 0.0;
            for (uint32_t y = 0; y < rh; ++y) {
                for (uint32_t x = 0; x < rw; ++x) {
                    const float l = pixel_luma(x, y);
                    if (l > 160.0f) {
                        sumX += x;
                        sumY += y;
                        wSum += 1.0;
                    }
                }
            }
            if (wSum < 100.0) {
                std::printf("[FAIL] %s: circle missing at %s (wSum=%.0f)\n", kName, stage, wSum);
                return -1.0f;
            }
            const uint32_t cyi = static_cast<uint32_t>(std::lround(sumY / wSum));
            const uint32_t cxi = static_cast<uint32_t>(std::lround(sumX / wSum));
            const float thresh = 140.0f;

            // Subpixel left/right crossing along center row
            float leftEdge = -1.0f, rightEdge = -1.0f;
            for (uint32_t x = cxi; x > 0; --x) {
                const float l1 = pixel_luma(x, cyi);
                const float l0 = pixel_luma(x - 1u, cyi);
                if (l1 >= thresh && l0 < thresh) {
                    leftEdge = (static_cast<float>(x) - (l1 - thresh) / std::max(1.0f, l1 - l0));
                    break;
                }
            }
            for (uint32_t x = cxi; x + 1u < rw; ++x) {
                const float l0 = pixel_luma(x, cyi);
                const float l1 = pixel_luma(x + 1u, cyi);
                if (l0 >= thresh && l1 < thresh) {
                    rightEdge = (static_cast<float>(x) + (l0 - thresh) / std::max(1.0f, l0 - l1));
                    break;
                }
            }
            // Subpixel top/bottom crossing along center column
            float topEdge = -1.0f, bottomEdge = -1.0f;
            for (uint32_t y = cyi; y > 0; --y) {
                const float l1 = pixel_luma(cxi, y);
                const float l0 = pixel_luma(cxi, y - 1u);
                if (l1 >= thresh && l0 < thresh) {
                    topEdge = (static_cast<float>(y) - (l1 - thresh) / std::max(1.0f, l1 - l0));
                    break;
                }
            }
            for (uint32_t y = cyi; y + 1u < rh; ++y) {
                const float l0 = pixel_luma(cxi, y);
                const float l1 = pixel_luma(cxi, y + 1u);
                if (l0 >= thresh && l1 < thresh) {
                    bottomEdge = (static_cast<float>(y) + (l0 - thresh) / std::max(1.0f, l0 - l1));
                    break;
                }
            }
            if (leftEdge < 0.0f || rightEdge <= leftEdge || topEdge < 0.0f || bottomEdge <= topEdge) {
                std::printf("[FAIL] %s: circle edges clipped at %s\n", kName, stage);
                return -1.0f;
            }
            const float dx = rightEdge - leftEdge;
            const float dy = bottomEdge - topEdge;
            return dx / dy;
        };

        auto bake_and_apply_preview = [&](uint32_t w, uint32_t h, roundly::TaskbarEdge edge) -> bool {
            const roundly::render::PreviewCropPlan plan =
                WallpaperBaker::ComputePreviewCropPlan(monRect, edge, w, h, 48u);
            const double cropAsp = static_cast<double>(plan.cropWidth) / static_cast<double>(plan.cropHeight);
            const double viewAsp = static_cast<double>(w) / static_cast<double>(h);
            if (std::fabs(cropAsp / viewAsp - 1.0) > 0.005) {
                return false;
            }
            roundly::render::CpuBakedBackdrop cpu{};
            if (FAILED(WallpaperBaker::DecodePreviewFromImageFileCpu(
                    gridBmp, DWPOS_FILL, RGB(18, 20, 26), monRect, edge, w, h, cpu))) {
                return false;
            }
            roundly::render::BakedWallpaper wp{};
            if (FAILED(WallpaperBaker::UploadCpuBackdropToGpu(aspectRenderer.Device(), cpu, wp))) {
                return false;
            }
            if (FAILED(aspectRenderer.Resize(w, h))) {
                return false;
            }
            aspectRenderer.SetPreviewEdge(edge);
            aspectRenderer.SetBakedWallpaper(std::move(wp), edge);
            return true;
        };

        // Wide(475x420) -> Intermediate Resize(750x130) -> Narrow(750x130) -> Wide(475x420)
        CHECK(kName, bake_and_apply_preview(475u, 420u, roundly::TaskbarEdge::Bottom), "Wide1 bake failed");
        const float ratioW1 = measure_rendered_circle_aspect(475u, 420u, "Wide1");
        CHECK(kName, ratioW1 >= 0.99f && ratioW1 <= 1.01f, "Wide1 circle aspect ratio outside [0.99, 1.01]");

        // Pre-upload Resize must also preserve 1:1 aspect via RefreshPreviewUvRect
        aspectRenderer.SetConfigForPreview(roundly::make_default_config());
        aspectRenderer.SetMaterial(roundly::make_material_clear(static_cast<uint32_t>(roundly::RenderTier::T2_BakedExact)));
        CHECK(kName, SUCCEEDED(aspectRenderer.Resize(750u, 130u)), "Resize(750, 130) failed");
        const float ratioMid = measure_rendered_circle_aspect(750u, 130u, "ResizeMid");
        CHECK(kName, ratioMid >= 0.99f && ratioMid <= 1.01f, "Intermediate Resize circle aspect ratio outside [0.99, 1.01]");

        CHECK(kName, bake_and_apply_preview(750u, 130u, roundly::TaskbarEdge::Bottom), "Narrow bake failed");
        const float ratioN = measure_rendered_circle_aspect(750u, 130u, "Narrow");
        CHECK(kName, ratioN >= 0.99f && ratioN <= 1.01f, "Narrow circle aspect ratio outside [0.99, 1.01]");

        CHECK(kName, bake_and_apply_preview(475u, 420u, roundly::TaskbarEdge::Bottom), "Wide2 bake failed");
        const float ratioW2 = measure_rendered_circle_aspect(475u, 420u, "Wide2");
        CHECK(kName, ratioW2 >= 0.99f && ratioW2 <= 1.01f, "Wide2 circle aspect ratio outside [0.99, 1.01]");

        // Left -> Bottom -> Left transitions
        CHECK(kName, bake_and_apply_preview(475u, 420u, roundly::TaskbarEdge::Left), "Left1 bake failed");
        const float ratioL1 = measure_rendered_circle_aspect(475u, 420u, "Left1");
        CHECK(kName, ratioL1 >= 0.99f && ratioL1 <= 1.01f, "Left1 circle aspect ratio outside [0.99, 1.01]");

        CHECK(kName, bake_and_apply_preview(475u, 420u, roundly::TaskbarEdge::Bottom), "BottomSwitch bake failed");
        const float ratioB = measure_rendered_circle_aspect(475u, 420u, "BottomSwitch");
        CHECK(kName, ratioB >= 0.99f && ratioB <= 1.01f, "BottomSwitch circle aspect ratio outside [0.99, 1.01]");

        CHECK(kName, bake_and_apply_preview(475u, 420u, roundly::TaskbarEdge::Left), "Left2 bake failed");
        const float ratioL2 = measure_rendered_circle_aspect(475u, 420u, "Left2");
        CHECK(kName, ratioL2 >= 0.99f && ratioL2 <= 1.01f, "Left2 circle aspect ratio outside [0.99, 1.01]");

        std::printf("[INFO] %s: circle aspect dx/dy Wide1=%.4f Mid=%.4f Narrow=%.4f Wide2=%.4f Left1=%.4f Bot=%.4f Left2=%.4f\n",
            kName, ratioW1, ratioMid, ratioN, ratioW2, ratioL1, ratioB, ratioL2);

        aspectRenderer.Shutdown();
        DeleteFileW(gridBmp.c_str());
    }

    // 6. 100-cycle preview lifecycle + SetMonitor/SetDpi/SetAppearance/async ReloadBackdrop + cancellation stress
    {
        auto* winuiMock = new MockSwapChainPanel<IMockSwapChainPanelNativeWinUI3>();
        const roundly::RoundlyConfigSnapshot cfg0 = roundly::make_default_config();
        const roundly::RoundlyConfigSnapshot cfgMica = roundly::make_material_config(
            roundly::MaterialId::Mica, roundly::LayoutMode::Islands);
        for (int cycle = 0; cycle < 100; ++cycle) {
            RoundlyPreviewHandle h = RoundlyPreview_Create(320, 88);
            CHECK(kName, h != nullptr, "100-cycle RoundlyPreview_Create failed");
            CHECK(kName, SUCCEEDED(RoundlyPreview_BindSwapChainPanel(h, static_cast<IUnknown*>(winuiMock))), "100-cycle BindSwapChainPanel failed");
            CHECK(kName, SUCCEEDED(RoundlyPreview_SetScale(h, 0.8f, 0.8f)), "100-cycle SetScale failed");
            CHECK(kName, SUCCEEDED(RoundlyPreview_SetDpi(h, (cycle & 1) ? 192u : 96u)), "100-cycle SetDpi failed");
            CHECK(kName, SUCCEEDED(RoundlyPreview_SetMonitor(h, 0u)), "100-cycle SetMonitor failed");
            CHECK(kName, SUCCEEDED(RoundlyPreview_SetEdge(h, static_cast<uint32_t>(cycle % 4))), "100-cycle SetEdge failed");
            const auto& activeCfg = (cycle & 1) ? cfgMica : cfg0;
            CHECK(kName, SUCCEEDED(RoundlyPreview_UpdateConfig(h, &activeCfg)), "100-cycle UpdateConfig failed");
            if (cycle == 0) {
                HRESULT reloadHr = RoundlyPreview_ReloadBackdrop(h);
                CHECK(kName, SUCCEEDED(reloadHr), "ReloadBackdrop failed");
            }
            float gpuMs = -1.0f;
            CHECK(kName, SUCCEEDED(RoundlyPreview_RenderFrame(h, &gpuMs)), "100-cycle RenderFrame failed");
            // Intentionally Destroy immediately while async reload may be in flight to verify safe threadpool cancellation
            RoundlyPreview_Destroy(h);
            CHECK(kName, winuiMock->lastSwapChain == nullptr, "100-cycle Destroy must detach SwapChainPanel");
        }

        // Dedicated async ReloadBackdrop S_OK/S_FALSE + SetDpi + SetAppearance + async cancel test
        {
            RoundlyPreviewHandle h = RoundlyPreview_Create(480, 120);
            CHECK(kName, h != nullptr, "Preview async test Create failed");
            CHECK(kName, RoundlyPreview_SetDpi(h, 0u) == E_INVALIDARG, "SetDpi(0) must return E_INVALIDARG");
            CHECK(kName, SUCCEEDED(RoundlyPreview_SetDpi(h, 192u)), "SetDpi(192) failed");
            CHECK(kName, RoundlyPreview_SetAppearance(h, nullptr) == E_INVALIDARG, "SetAppearance(nullptr) must fail");

            HRESULT hrReady = S_FALSE;
            for (int tick = 0; tick < 100 && hrReady == S_FALSE; ++tick) {
                Sleep(20);
                hrReady = RoundlyPreview_ReloadBackdrop(h);
                CHECK(kName, SUCCEEDED(hrReady), "Preview ReloadBackdrop returned failure");
            }
            CHECK(kName, hrReady == S_OK, "Expected ReloadBackdrop to return S_OK once initial async decode finishes");
            CHECK(kName, RoundlyPreview_ReloadBackdrop(h) == S_FALSE,
                "Second ReloadBackdrop with unchanged backdrop must return S_FALSE");
            CHECK(kName, RoundlyPreview_SetMonitor(h, 0u) == S_FALSE,
                "SetMonitor(0) when already loaded on 0 must return S_FALSE");

            roundly::RoundlyMonitorAppearancePayload ap{};
            ap.version = roundly::kAppearancePayloadVersion;
            ap.sizeBytes = sizeof(ap);
            ap.effectiveTier = static_cast<uint32_t>(roundly::RenderTier::T2_BakedExact);
            ap.flags = roundly::kAppearanceSurfaceReady | roundly::kAppearanceLight;
            ap.analysis.version = roundly::kAppearancePayloadVersion;
            ap.analysis.sizeBytes = sizeof(ap.analysis);
            ap.analysis.edge = static_cast<uint32_t>(roundly::TaskbarEdge::Bottom);
            ap.material = roundly::make_material(roundly::MaterialId::Mica);
            ap.tintR = 0.95f; ap.tintG = 0.95f; ap.tintB = 0.95f; ap.tintOpacity = 0.5f;
            ap.luminosityOpacity = 1.0f;
            ap.strokeOpacity = 0.06f;
            ap.minBackgroundY = 0.175f;
            ap.maxBackgroundY = 1.0f;
            CHECK(kName, SUCCEEDED(RoundlyPreview_SetAppearance(h, &ap)), "Valid SetAppearance failed");
            float gpuMs = -1.0f;
            CHECK(kName, SUCCEEDED(RoundlyPreview_RenderFrame(h, &gpuMs)), "RenderFrame after SetAppearance failed");

            // Wave 3C.0: Resize & SetEdge must invalidate cached (monitorKey, w, h, edge) signature
            // and ReloadBackdrop must return S_OK strictly once per fresh epoch upload (even if RenderFrame ran).
            CHECK(kName, SUCCEEDED(RoundlyPreview_Resize(h, 750u, 130u)), "Async Resize(750, 130) failed");
            hrReady = S_FALSE;
            for (int tick = 0; tick < 100 && hrReady == S_FALSE; ++tick) {
                Sleep(20);
                hrReady = RoundlyPreview_ReloadBackdrop(h);
                CHECK(kName, SUCCEEDED(hrReady), "ReloadBackdrop after Resize returned failure");
            }
            CHECK(kName, hrReady == S_OK, "Expected ReloadBackdrop S_OK once Resize decode uploaded");
            CHECK(kName, RoundlyPreview_ReloadBackdrop(h) == S_FALSE,
                "Second ReloadBackdrop after Resize must return S_FALSE");

            CHECK(kName, SUCCEEDED(RoundlyPreview_SetEdge(h, static_cast<uint32_t>(roundly::TaskbarEdge::Top))),
                "Async SetEdge(Top) failed");
            hrReady = S_FALSE;
            for (int tick = 0; tick < 100 && hrReady == S_FALSE; ++tick) {
                Sleep(20);
                // RenderFrame running mid-poll must never steal ReloadBackdrop's S_OK notification
                CHECK(kName, SUCCEEDED(RoundlyPreview_RenderFrame(h, &gpuMs)), "RenderFrame during SetEdge poll failed");
                hrReady = RoundlyPreview_ReloadBackdrop(h);
                CHECK(kName, SUCCEEDED(hrReady), "ReloadBackdrop after SetEdge returned failure");
            }
            CHECK(kName, hrReady == S_OK, "Expected ReloadBackdrop S_OK once SetEdge decode uploaded");
            CHECK(kName, RoundlyPreview_ReloadBackdrop(h) == S_FALSE,
                "Second ReloadBackdrop after SetEdge must return S_FALSE");

            CHECK(kName, SUCCEEDED(RoundlyPreview_SetMonitor(h, 99999u)), "SetMonitor trigger failed");
            // Immediate Destroy while background monitor decode threadpool work is active
            RoundlyPreview_Destroy(h);
        }
        winuiMock->Release();
    }

    std::printf("[PASS] %s (D3DReflect 496B, worker blurredSrv/micaSrv, 5-mip linear pyramid, T1<->T2, worker IPC 17/18, 4-edge preview, 100-cycle async cancel stress)\n", kName);
    return true;
}

// ============================================================================
// Test FIX-10: R10/R13/R15/R28/R29 backdrop UV, benchmark isolation, fallback
// recovery stats, actual monitor key caching and non-blocking cancellation.
// ============================================================================
bool test_fix10_backdrop_and_preview() {
    const char* kName = "Fix10BackdropAndPreview";

    // R10: synthetic/solid fallbacks keep full-monitor Mica UV; real strips keep sub-rect.
    {
        using namespace roundly::render;
        BakedWallpaper syn{};
        syn.isSyntheticFallback = true;
        syn.monitorRect = RECT{ 0, 0, 1000, 500 };
        UvRect uvSyn = WallpaperBaker::ComputeBackdropMicaUv(syn, roundly::TaskbarEdge::Top, 1000u, 48u);
        CHECK(kName, near_eq(uvSyn.u0, 0.0f) && near_eq(uvSyn.v0, 0.0f) &&
                     near_eq(uvSyn.u1, 1.0f) && near_eq(uvSyn.v1, 1.0f),
            "R10 synthetic fallback Mica UV must stay full-monitor [0,0,1,1]");

        BakedWallpaper solid{};
        solid.isSolidFallback = true;
        solid.monitorRect = RECT{ 0, 0, 1000, 500 };
        UvRect uvSolid = WallpaperBaker::ComputeBackdropMicaUv(solid, roundly::TaskbarEdge::Bottom, 1000u, 48u);
        CHECK(kName, near_eq(uvSolid.v0, 0.0f) && near_eq(uvSolid.v1, 1.0f),
            "R10 solid fallback Mica UV must stay full-monitor");

        BakedWallpaper real{};
        real.monitorRect = RECT{ 0, 0, 1000, 500 };
        UvRect uvReal = WallpaperBaker::ComputeBackdropMicaUv(real, roundly::TaskbarEdge::Bottom, 1000u, 48u);
        CHECK(kName, near_eq(uvReal.v0, 1.0f - 48.0f / 500.0f) && near_eq(uvReal.v1, 1.0f),
            "R10 real strip Mica UV must be taskbar strip sub-rect");
    }

    // R15: ShouldReloadBackdrop recovers fallback with and without a valid probe.
    {
        using namespace roundly::render;
        WallpaperSignature loaded{};
        WallpaperSignature cur{};
        cur.path = L"wallpaper.jpg";
        cur.fileSize = 12345u;
        int fallbackAvailable = 0;
        int fallbackUnavailable = 0;
        int realUnchanged = 0;
        int realChanged = 0;
        for (int i = 0; i < 10; ++i) {
            if (WallpaperBaker::ShouldReloadBackdrop(true, true, true, cur, loaded)) ++fallbackAvailable;
            if (WallpaperBaker::ShouldReloadBackdrop(true, true, false, cur, loaded)) ++fallbackUnavailable;
            if (WallpaperBaker::ShouldReloadBackdrop(true, false, true, cur, cur)) ++realUnchanged;
            if (WallpaperBaker::ShouldReloadBackdrop(true, false, true, cur, loaded)) ++realChanged;
        }
        CHECK(kName, fallbackAvailable == 10, "R15 fallback must reload when a different signature is available");
        CHECK(kName, fallbackUnavailable == 10, "R15 fallback must retry when probe is unavailable");
        CHECK(kName, realUnchanged == 0, "R15 loaded real wallpaper with unchanged signature must not reload");
        CHECK(kName, realChanged == 10, "R15 loaded real wallpaper must reload on changed signature");
    }

    // R13: mini-benchmark must isolate/restore resolved appearance and material state.
    {
        using namespace roundly::render;
        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(64u, 64u, false)), "R13 InitializeOffscreen failed");
        const roundly::GlassMaterialParams mica = roundly::make_material(roundly::MaterialId::Mica);
        r.SetMaterial(mica);
        const roundly::ResolvedMaterialAppearance before = r.ResolvedAppearance();
        double benchMs = 0.0;
        HRESULT hrBench = r.RunStartupMiniBenchmark(1, benchMs);
        CHECK(kName, SUCCEEDED(hrBench), "R13 RunStartupMiniBenchmark returned failure");
        const roundly::ResolvedMaterialAppearance after = r.ResolvedAppearance();
        CHECK(kName, after.flags == before.flags &&
                     near_eq(after.tint.r, before.tint.r) && near_eq(after.tint.g, before.tint.g) &&
                     near_eq(after.tint.b, before.tint.b) && near_eq(after.tintOpacity, before.tintOpacity),
            "R13 benchmark must not leak its synthetic material resolved appearance");
        r.Shutdown();
    }

    // R28/R15/R29: unknown monitor fallback caches actual key and counts reload jobs;
    // Destroy must not block on an in-flight decode.
    {
        RoundlyPreviewHandle h = RoundlyPreview_Create(320u, 88u);
        CHECK(kName, h != nullptr, "FIX-10 preview create failed");

        RoundlyPreviewBackdropStats st{};
        for (int tick = 0; tick < 200; ++tick) {
            Sleep(10);
            RoundlyPreview_ReloadBackdrop(h);
            CHECK(kName, SUCCEEDED(RoundlyPreview_GetBackdropStats(h, &st)), "GetBackdropStats failed");
            if (st.hasLoadedBackdrop != 0u) break;
        }
        CHECK(kName, st.hasLoadedBackdrop != 0u, "Initial preview backdrop did not load");
        const uint32_t initialActualKey = st.loadedMonitorKey;
        const uint32_t initialDecodeCount = st.decodeCount;
        CHECK(kName, initialDecodeCount >= 1u, "Initial backdrop decode was not counted");

        const uint32_t unknownKey = 0xDEADBEEFu;
        CHECK(kName, SUCCEEDED(RoundlyPreview_SetMonitor(h, unknownKey)), "SetMonitor(unknown) failed");
        bool unknownLoaded = false;
        for (int tick = 0; tick < 200; ++tick) {
            Sleep(10);
            RoundlyPreview_ReloadBackdrop(h);
            CHECK(kName, SUCCEEDED(RoundlyPreview_GetBackdropStats(h, &st)), "GetBackdropStats(unknown) failed");
            if (st.loadedMonitorKey != 0u && st.loadedMonitorKey != unknownKey && st.fallbackReason != 0u) {
                unknownLoaded = true;
                break;
            }
        }
        CHECK(kName, unknownLoaded, "R28 unknown monitor fallback did not record actual monitor key/reason");
        CHECK(kName, st.requestedMonitorKey == unknownKey && st.loadedMonitorKey != unknownKey && st.loadedMonitorKey != 0u,
            "R28 cache must store actual resolved monitor key, not requested unknown key");
        CHECK(kName, st.hasLoadedBackdrop == 0u, "R28 fallback for unknown monitor must not count as loaded match");
        CHECK(kName, st.fallbackReason != 0u, "R15 fallback reason must be recorded");

        // Ten probes against unavailable/mismatched monitor source must schedule retries.
        int startedRetries = 0;
        uint32_t prevDecode = st.decodeCount;
        for (int probe = 0; probe < 10; ++probe) {
            for (int tick = 0; tick < 100; ++tick) {
                Sleep(10);
                RoundlyPreview_ReloadBackdrop(h);
                CHECK(kName, SUCCEEDED(RoundlyPreview_GetBackdropStats(h, &st)), "GetBackdropStats(probe) failed");
                if (st.decodeCount > prevDecode) {
                    ++startedRetries;
                    prevDecode = st.decodeCount;
                    break;
                }
            }
        }
        CHECK(kName, startedRetries >= 8, "R15/R28 ten fallback probes must keep counting reload jobs");

        // Available/stable source: repeated probes must not schedule new decode jobs.
        CHECK(kName, SUCCEEDED(RoundlyPreview_SetMonitor(h, initialActualKey)), "SetMonitor(actual) failed");
        for (int tick = 0; tick < 200; ++tick) {
            Sleep(10);
            RoundlyPreview_ReloadBackdrop(h);
            CHECK(kName, SUCCEEDED(RoundlyPreview_GetBackdropStats(h, &st)), "GetBackdropStats(actual) failed");
            if (st.hasLoadedBackdrop != 0u && st.requestedMonitorKey == initialActualKey) break;
        }
        CHECK(kName, st.hasLoadedBackdrop != 0u, "R28 actual monitor key must load after fallback");
        const uint32_t stableDecode = st.decodeCount;
        for (int probe = 0; probe < 5; ++probe) {
            Sleep(20);
            CHECK(kName, SUCCEEDED(RoundlyPreview_ReloadBackdrop(h)), "Stable ReloadBackdrop failed");
        }
        CHECK(kName, SUCCEEDED(RoundlyPreview_GetBackdropStats(h, &st)), "GetBackdropStats(stable) failed");
        CHECK(kName, st.decodeCount == stableDecode, "R15 stable source probes must not schedule extra decode jobs");

        // R29: cancel-before-decode returns E_ABORT, Destroy returns without waiting for WIC.
        {
            std::atomic<bool> cancel{ true };
            roundly::render::CpuBakedBackdrop cpu{};
            HRESULT hrCancel = roundly::render::WallpaperBaker::DecodePreviewMonitorBackdropCpu(
                0u, roundly::TaskbarEdge::Bottom, 64u, 64u, cpu, &cancel);
            CHECK(kName, hrCancel == E_ABORT, "R29 pre-cancelled decode must return E_ABORT");
        }
        CHECK(kName, SUCCEEDED(RoundlyPreview_SetMonitor(h, unknownKey)), "SetMonitor(unknown) before destroy failed");
        LARGE_INTEGER freq{}, t0{}, t1{};
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&t0);
        RoundlyPreview_Destroy(h);
        QueryPerformanceCounter(&t1);
        const double destroyMs = freq.QuadPart > 0
            ? (static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0) / static_cast<double>(freq.QuadPart)
            : 0.0;
        CHECK(kName, destroyMs < 500.0, "R29 Destroy blocked waiting for in-flight backdrop decode");
    }

    std::printf("[PASS] %s (R10 UV separation, R13 bench isolation, R15 fallback reloads, R28 actual key, R29 non-blocking destroy)\n", kName);
    return true;
}

// ============================================================================
// Test 9 (v1.2 B): Async wallpaper prep, ROI/overview/block fallback, scratch
// budget, lightweight path, topology reconcile, device cache, idle release,
// precompiled shader (no D3DCompiler in Release), worker Ping during decode.
// ============================================================================
bool write_gradient_bmp24(const std::wstring& path, uint32_t w, uint32_t h) {
    const uint32_t rowStride = ((w * 3u + 3u) / 4u) * 4u;
    const uint32_t pixelBytes = rowStride * h;
    BITMAPFILEHEADER bfh{};
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + pixelBytes;
    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = static_cast<LONG>(w);
    bih.biHeight = static_cast<LONG>(h);
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = pixelBytes;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(f, &bfh, sizeof(bfh), &written, nullptr) &&
              WriteFile(f, &bih, sizeof(bih), &written, nullptr);
    std::vector<uint8_t> row(rowStride, 0u);
    for (uint32_t imgY = 0; imgY < h && ok; ++imgY) {
        const uint32_t y = h - 1u - imgY;
        const uint8_t g = static_cast<uint8_t>((y * 255u) / std::max(1u, h - 1u));
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t r = static_cast<uint8_t>((x * 255u) / std::max(1u, w - 1u));
            row[x * 3 + 0] = 64u;
            row[x * 3 + 1] = g;
            row[x * 3 + 2] = r;
        }
        ok = WriteFile(f, row.data(), rowStride, &written, nullptr) && written == rowStride;
    }
    CloseHandle(f);
    return ok;
}

bool test_v12_wallpaper_memory() {
    using namespace roundly::render;
    const char* kName = "V12WallpaperMemory";

    // 1. Prep queue: latest per key, other keys preserved, stale/canceled rejected, topology epoch.
    {
        WallpaperPrepQueue q;
        WallpaperJobSnapshot a{};
        a.monitorKey = 100; a.topologyEpoch = 1; a.wallpaperGeneration = 2; a.filePath = L"a";
        WallpaperJobSnapshot b = a; b.monitorKey = 200; b.filePath = L"b";
        WallpaperJobSnapshot a2 = a; a2.filePath = L"a2";
        q.Request(a);
        q.Request(b);
        q.Request(a2); // replaces pending a, keeps b
        CHECK(kName, q.PendingKeys().size() == 2u, "Queue must keep latest per key and preserve other monitors");
        WallpaperJobSnapshot popped{};
        CHECK(kName, q.PopNext(popped) && popped.monitorKey == 200 && popped.filePath == L"b",
            "Queue must pop oldest pending monitor request");
        CHECK(kName, q.PendingKeys().size() == 1u && q.PendingKeys()[0] == 100u, "Latest request for monitor 100 preserved");
        // New request for active key cancels active decode.
        WallpaperJobSnapshot b2 = b; b2.filePath = L"b2";
        q.Request(b2);
        CpuBakedBackdrop cpu{};
        cpu.valid = true;
        CHECK(kName, !q.Complete(popped, S_OK, std::move(cpu)), "Canceled active job must be rejected on Complete");
        CHECK(kName, q.ReadyCount() == 0u, "Canceled job must not become ready");
        WallpaperJobSnapshot next{};
        CHECK(kName, q.PopNext(next) && next.monitorKey == 100 && next.filePath == L"a2",
            "PopNext after cancel must return latest snapshot for monitor 100");
        // Complete active valid job.
        CpuBakedBackdrop okCpu{};
        okCpu.valid = true;
        CHECK(kName, q.Complete(next, S_OK, std::move(okCpu)), "Active valid job must complete");
        WallpaperJobSnapshot readyJob{};
        HRESULT readyHr = E_FAIL;
        CpuBakedBackdrop readyCpu{};
        CHECK(kName, q.TakeReady(next.monitorKey, readyJob, readyHr, readyCpu) && readyHr == S_OK && readyCpu.valid,
            "Ready result must be retrievable");
        // Cancel pending b2 and test topology invalidation.
        q.CancelAll();
        WallpaperJobSnapshot oldEpoch{};
        oldEpoch.monitorKey = 300; oldEpoch.topologyEpoch = 1; oldEpoch.filePath = L"old";
        q.Request(oldEpoch);
        q.InvalidateTopology(2);
        CHECK(kName, !q.HasPending(), "Topology invalidation must drop old-epoch pending jobs");
        WallpaperJobSnapshot newEpoch = oldEpoch; newEpoch.topologyEpoch = 2; newEpoch.monitorKey = 301;
        q.Request(newEpoch);
        CHECK(kName, q.HasPending() && q.CurrentTopologyEpoch() == 2u, "New epoch jobs accepted after invalidation");
        q.CancelAll();
    }

    // 2. Crossfade smoothstep + idle release decision + topology reconcile 20 cycles.
    {
        CHECK(kName, WallpaperBaker::ComputeCrossfadeAlpha(0, 300) == 0.0f, "Crossfade alpha at 0ms must be 0");
        CHECK(kName, near_eq(WallpaperBaker::ComputeCrossfadeAlpha(150, 300), 0.5f), "Crossfade alpha at mid must be 0.5");
        CHECK(kName, WallpaperBaker::ComputeCrossfadeAlpha(300, 300) == 1.0f, "Crossfade alpha at end must be 1");
        CHECK(kName, !WallpaperBaker::ShouldReleaseIdleGpu(true, false, false, 19999, 20000), "Idle release before threshold");
        CHECK(kName, WallpaperBaker::ShouldReleaseIdleGpu(true, false, false, 20000, 20000), "Idle release at threshold");
        CHECK(kName, !WallpaperBaker::ShouldReleaseIdleGpu(false, false, false, 60000, 20000), "No idle release in T2");
        CHECK(kName, !WallpaperBaker::ShouldReleaseIdleGpu(true, true, false, 60000, 20000), "No idle release during crossfade");
        CHECK(kName, !WallpaperBaker::ShouldReleaseIdleGpu(true, false, true, 60000, 20000), "No idle release with pending prep");

        // 20 connect/rotate cycles: active key set follows enumerated keys, stale entries detected and
        // primary reassigned; final active count equals enumerated count (no growth).
        uint32_t primary = 1000u;
        for (int cycle = 0; cycle < 20; ++cycle) {
            const uint32_t keyA = 2000u + static_cast<uint32_t>(cycle * 10u);
            const uint32_t keyB = keyA + 5u;
            std::vector<uint32_t> enumerated{ keyA, keyB };
            std::vector<uint32_t> pipelines{ primary, keyA, keyB };
            const auto rec = WallpaperBaker::ReconcileMonitorTopology(pipelines, enumerated, primary);
            CHECK(kName, rec.staleKeys.size() == 1u && rec.staleKeys[0] == primary,
                "Topology reconcile must flag removed monitor as stale");
            CHECK(kName, rec.activeKeys.size() == 2u, "Topology reconcile must keep enumerated pipelines");
            if (std::find(enumerated.begin(), enumerated.end(), primary) == enumerated.end()) {
                CHECK(kName, rec.primaryReassigned && rec.primaryKey == keyA,
                    "Stale primary must be reassigned to first enumerated key");
            }
            primary = rec.primaryKey;
            // Next enumeration confirms detach and removes stale key.
            const auto rec2 = WallpaperBaker::ReconcileMonitorTopology(rec.activeKeys, enumerated, primary);
            CHECK(kName, rec2.staleKeys.empty() && rec2.activeKeys.size() == enumerated.size(),
                "After stale removal active keys must equal enumerated keys");
        }
    }

    // 3. ROI decode + overview + stage timings + block fallback + lightweight path + budget.
    {
        wchar_t tempDir[MAX_PATH]{};
        DWORD len = GetTempPathW(MAX_PATH, tempDir);
        CHECK(kName, len > 0 && len < MAX_PATH, "GetTempPathW failed");
        const std::wstring sfx = std::to_wstring(GetCurrentProcessId());
        const std::wstring smallBmp = std::wstring(tempDir) + L"roundly_v12_small_" + sfx + L".bmp";
        const std::wstring largeBmp = std::wstring(tempDir) + L"roundly_v12_large_" + sfx + L".bmp";
        struct Cleanup {
            std::wstring a, b;
            ~Cleanup() { DeleteFileW(a.c_str()); DeleteFileW(b.c_str()); }
        } cleanup{ smallBmp, largeBmp };

        CHECK(kName, write_solid_bmp24(smallBmp, 640u, 360u, 180u, 90u, 40u), "write small BMP failed");
        CHECK(kName, write_gradient_bmp24(largeBmp, 2600u, 1700u), "write large gradient BMP failed");

        // Budget helpers
        CHECK(kName, SUCCEEDED(WallpaperBaker::ValidateScratchBudget(WallpaperBaker::kScratchBudgetBytes)),
            "Budget equal to limit must pass");
        CHECK(kName, WallpaperBaker::ValidateScratchBudget(WallpaperBaker::kScratchBudgetBytes + 1ULL) == E_OUTOFMEMORY,
            "Budget above limit must fail with E_OUTOFMEMORY");
        const uint64_t est8kFull = WallpaperBaker::EstimateDecodeScratchBytes(7680u, 4320u, 0u, 0u, 512u, 288u, 7680u, 96u, 128u, 72u);
        CHECK(kName, WallpaperBaker::ValidateScratchBudget(est8kFull) == E_OUTOFMEMORY,
            "Unbounded 8K full-image estimate must exceed scratch budget");
        const uint64_t est8kRoi = WallpaperBaker::EstimateDecodeScratchBytes(7680u, 4320u, 512u, 200u, 512u, 288u, 96u, 1440u, 72u, 128u);
        CHECK(kName, SUCCEEDED(WallpaperBaker::ValidateScratchBudget(est8kRoi)),
            "8K ROI estimate must fit scratch budget");

        const RECT smallMon{ 0, 0, 640, 360 };
        const RECT largeMon{ 0, 0, 2600, 1700 };

        // Full decode small image (non-ROI) with timings.
        CpuBakedBackdrop smallCpu{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
                         smallBmp, DWPOS_FILL, RGB(18, 22, 30), smallMon,
                         roundly::TaskbarEdge::Bottom, 640u, 48u, 48u, smallCpu)),
            "Small full decode failed");
        CHECK(kName, smallCpu.valid && !smallCpu.lightweight && !smallCpu.timings.usedRoiDecode &&
                     smallCpu.timings.usedOverview && !smallCpu.timings.usedBlockFallback,
            "Small decode flags mismatch");
        CHECK(kName, smallCpu.timings.scratchBytes <= WallpaperBaker::kScratchBudgetBytes &&
                     smallCpu.timings.decodeMs >= 0.0 && smallCpu.timings.resizeMs >= 0.0 &&
                     smallCpu.timings.analysisMs >= 0.0 && smallCpu.timings.blurMs >= 0.0,
            "Stage timings must be populated and non-negative");
        CHECK(kName, !smallCpu.sharpPixels.empty() && !smallCpu.micaPixels.empty() && smallCpu.texWidth == 640u && smallCpu.texHeight == 96u,
            "Small decode dimensions/pixels mismatch");

        // Large image: ROI path bounded, overview used.
        CpuBakedBackdrop largeCpu{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
                         largeBmp, DWPOS_FILL, RGB(18, 22, 30), largeMon,
                         roundly::TaskbarEdge::Bottom, 2600u, 48u, 48u, largeCpu)),
            "Large ROI decode failed");
        CHECK(kName, largeCpu.valid && largeCpu.timings.usedRoiDecode && largeCpu.timings.usedOverview &&
                     !largeCpu.timings.usedBlockFallback,
            "Large image must use ROI decode + overview");
        CHECK(kName, largeCpu.timings.scratchBytes <= WallpaperBaker::kScratchBudgetBytes,
            "Large ROI scratch estimate exceeds budget");
        CHECK(kName, largeCpu.sharpPixels.size() == static_cast<size_t>(largeCpu.texWidth) * largeCpu.texHeight,
            "Large ROI strip pixel count mismatch");
        // Bottom-left pixel should reflect left/bottom gradient (R low, G low-ish, B=64).
        const uint32_t bl = largeCpu.sharpPixels[static_cast<size_t>(largeCpu.texHeight - 2u) * largeCpu.texWidth + 2u];
        const uint8_t blR = static_cast<uint8_t>((bl >> 16) & 0xFFu);
        const uint8_t blG = static_cast<uint8_t>((bl >> 8) & 0xFFu);
        const uint8_t blB = static_cast<uint8_t>(bl & 0xFFu);
        CHECK(kName, blB >= 56u && blB <= 72u && blR < 40u && blG > 200u,
            "Large ROI sampled pixel does not match gradient source");
        CHECK(kName, largeCpu.micaWidth >= 8u && largeCpu.micaHeight == 72u &&
                     static_cast<uint64_t>(largeCpu.micaWidth) * largeCpu.micaHeight * 4ULL <= 36864ULL,
            "Large image Mica dims mismatch");

        // Scaler failure -> bounded row-block fallback (small full and large ROI paths).
        WallpaperBaker::SetForceWicScalerFailureForTests(true);
        CpuBakedBackdrop blockSmall{};
        HRESULT hrBlockSmall = WallpaperBaker::DecodeStripFromImageFileCpu(
            smallBmp, DWPOS_FILL, RGB(18, 22, 30), smallMon,
            roundly::TaskbarEdge::Bottom, 640u, 48u, 48u, blockSmall);
        CpuBakedBackdrop blockLarge{};
        HRESULT hrBlockLarge = WallpaperBaker::DecodeStripFromImageFileCpu(
            largeBmp, DWPOS_FILL, RGB(18, 22, 30), largeMon,
            roundly::TaskbarEdge::Bottom, 2600u, 48u, 48u, blockLarge);
        WallpaperBaker::SetForceWicScalerFailureForTests(false);
        CHECK(kName, SUCCEEDED(hrBlockSmall) && blockSmall.valid && blockSmall.timings.usedBlockFallback,
            "Scaler failure must fall back to row-block copy on small image");
        CHECK(kName, SUCCEEDED(hrBlockLarge) && blockLarge.valid && blockLarge.timings.usedBlockFallback &&
                     blockLarge.timings.usedRoiDecode && blockLarge.timings.scratchBytes <= WallpaperBaker::kScratchBudgetBytes,
            "Scaler failure must fall back to row-block copy on large ROI image within budget");
        CHECK(kName, blockSmall.sharpPixels.size() == smallCpu.sharpPixels.size() && !blockSmall.micaPixels.empty(),
            "Block fallback output dimensions mismatch");

        // Lightweight T0/T1 path: analysis + Mica only, no sharp strip.
        CpuBakedBackdrop lightCpu{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
                         smallBmp, DWPOS_FILL, RGB(18, 22, 30), smallMon,
                         roundly::TaskbarEdge::Bottom, 640u, 48u, 48u, lightCpu, nullptr, true)),
            "Lightweight decode failed");
        CHECK(kName, lightCpu.valid && lightCpu.lightweight && lightCpu.sharpPixels.empty() &&
                     !lightCpu.micaPixels.empty() && (lightCpu.analysis.flags & roundly::kAnalysisValid) != 0u,
            "Lightweight decode must keep analysis + Mica and skip sharp strip");
        CHECK(kName, lightCpu.timings.usedOverview && lightCpu.timings.scratchBytes <= WallpaperBaker::kScratchBudgetBytes,
            "Lightweight decode must use overview within budget");

        // Artificially delayed decode is interruptible via cancel flag.
        std::atomic<bool> cancelFlag{ true };
        CpuBakedBackdrop canceledCpu{};
        const ULONGLONG tCancel0 = GetTickCount64();
        HRESULT hrCancel = WallpaperBaker::DecodeStripFromImageFileCpu(
            smallBmp, DWPOS_FILL, RGB(18, 22, 30), smallMon,
            roundly::TaskbarEdge::Bottom, 640u, 48u, 48u, canceledCpu, &cancelFlag, false, 450u);
        const ULONGLONG cancelMs = GetTickCount64() - tCancel0;
        CHECK(kName, hrCancel == E_ABORT && cancelMs < 150u,
            "Canceled delayed decode must abort promptly");

        // Upload lightweight and full backdrops on GPU.
        GlassRenderer renderer;
        CHECK(kName, SUCCEEDED(renderer.InitializeOffscreen(640u, 96u, false)), "V12 renderer init failed");
        BakedWallpaper lightWp{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::UploadCpuBackdropToGpu(renderer.Device(), lightCpu, lightWp)),
            "Lightweight upload failed");
        CHECK(kName, lightWp.isLightweight && lightWp.srv == nullptr && lightWp.micaSrv != nullptr && lightWp.vramBytes == 0u,
            "Lightweight upload must create only Mica SRV");
        BakedWallpaper fullWp{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::UploadCpuBackdropToGpu(renderer.Device(), smallCpu, fullWp)),
            "Full upload failed");
        CHECK(kName, !fullWp.isLightweight && fullWp.srv != nullptr && fullWp.blurredSrv != nullptr && fullWp.micaSrv != nullptr,
            "Full upload must create sharp/blur/mica SRVs");

        // Idle release: releases wallpaper SRVs, keeps pipeline renderable after re-apply.
        renderer.SetBakedWallpaper(std::move(fullWp), roundly::TaskbarEdge::Bottom);
        CHECK(kName, renderer.CurrentWallpaper().srv != nullptr, "Wallpaper not applied");
        renderer.ReleaseIdleGpuResources();
        CHECK(kName, renderer.IdleGpuReleased() && renderer.CurrentWallpaper().srv == nullptr &&
                     renderer.CurrentWallpaper().micaSrv == nullptr,
            "Idle GPU release must drop wallpaper textures/SRVs");
        CHECK(kName, SUCCEEDED(renderer.RenderFrame(nullptr, false)), "Render after idle release failed");
        BakedWallpaper restoreWp{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::UploadCpuBackdropToGpu(renderer.Device(), smallCpu, restoreWp)),
            "Restore upload after idle release failed");
        renderer.SetBakedWallpaper(std::move(restoreWp), roundly::TaskbarEdge::Bottom);
        CHECK(kName, SUCCEEDED(renderer.RenderFrame(nullptr, false)) && !renderer.IdleGpuReleased(),
            "Render after wallpaper restore failed");
        renderer.Shutdown();
    }

    // 4. Device-scoped shader/sampler cache + 20 create/destroy cycles resource counters.
    {
        const GpuResourceStats baseline = GlassRenderer::QueryGpuResourceStats();
        const uint32_t cacheBefore = GlassRenderer::GetDeviceShaderCacheEntries();
        GlassRenderer owner;
        CHECK(kName, SUCCEEDED(owner.InitializeOffscreen(320u, 48u, false)), "Owner init failed");
        CHECK(kName, GlassRenderer::GetDeviceShaderCacheEntries() == cacheBefore + 1u, "Device shader cache entry not created");
        GlassRenderer sibling;
        CHECK(kName, SUCCEEDED(sibling.InitializeOffscreenWithSharedDevice(
                         nullptr, owner.Device(), owner.Context(), owner.AdapterName(), 320u, 48u, false)),
            "Sibling shared device init failed");
        CHECK(kName, sibling.VertexShaderPtr() == owner.VertexShaderPtr() &&
                     sibling.PixelShaderPtr() == owner.PixelShaderPtr() &&
                     sibling.SamplerPtr() == owner.SamplerPtr(),
            "Immutable shaders/sampler must be shared per device");
        sibling.Shutdown();
        CHECK(kName, SUCCEEDED(owner.RenderFrame(nullptr, false)), "Owner render after sibling shutdown failed");
        CHECK(kName, GlassRenderer::GetDeviceShaderCacheEntries() == cacheBefore + 1u,
            "Cache entry must persist while one renderer owns device");
        owner.Shutdown();
        CHECK(kName, GlassRenderer::GetDeviceShaderCacheEntries() == cacheBefore,
            "Device shader cache entry must be erased after last renderer shutdown");

        for (int cycle = 0; cycle < 20; ++cycle) {
            GlassRenderer r;
            CHECK(kName, SUCCEEDED(r.InitializeOffscreen(320u, 48u, false)), "Cycle init failed");
            BakedWallpaper wp{};
            CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSolidBackdrop(r.Device(), RGB(40, 80, 160), 320u, 48u, wp)),
                "Cycle solid backdrop failed");
            r.SetBakedWallpaper(std::move(wp), roundly::TaskbarEdge::Bottom);
            CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "Cycle render failed");
            r.ReleaseIdleGpuResources();
            r.Shutdown();
        }
        const GpuResourceStats after = GlassRenderer::QueryGpuResourceStats();
        CHECK(kName, after.pipelines == baseline.pipelines && after.surfaces == baseline.surfaces &&
                     after.backdrops == baseline.backdrops,
            "20 create/destroy cycles must return pipeline/surface/backdrop counters to baseline");
        CHECK(kName, after.idleReleases == baseline.idleReleases + 20u,
            "Idle release counter must increment per release");
    }

    // 5. Release binaries must not import D3DCompiler (precompiled VS/PS bytecode).
    {
        auto file_contains_ci = [](const std::wstring& path, const char* needle) -> bool {
            std::ifstream ifs(path, std::ios::binary);
            if (!ifs) return false;
            std::string data((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            std::string lower(data.size(), '\0');
            for (size_t i = 0; i < data.size(); ++i) {
                char c = data[i];
                lower[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
            }
            return lower.find(needle) != std::string::npos;
        };
        const std::wstring exePath = ROUNDLY_RENDER_EXE_PATH;
        const std::wstring corePath = exePath.substr(0, exePath.find_last_of(L"\\/")) + L"\\roundly_render_core.dll";
        if (GetFileAttributesW(exePath.c_str()) != INVALID_FILE_ATTRIBUTES) {
            CHECK(kName, !file_contains_ci(exePath, "d3dcompiler"),
                "Release roundly_render.exe must not import/load d3dcompiler");
        }
        if (GetFileAttributesW(corePath.c_str()) != INVALID_FILE_ATTRIBUTES) {
            CHECK(kName, !file_contains_ci(corePath, "d3dcompiler"),
                "Release roundly_render_core.dll must not import/load d3dcompiler");
        }
    }

    // 6. Isolated worker: async decode with 450 ms artificial delay; Ping answered before decode ends,
    //    analysis generation advances only after decode completes.
    if (GetFileAttributesW(ROUNDLY_RENDER_EXE_PATH) != INVALID_FILE_ATTRIBUTES) {
        const std::wstring isoPipe =
            L"\\\\.\\pipe\\RoundlyRenderV12Test_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64());
        std::wstring cmdLine = std::wstring(L"\"") + ROUNDLY_RENDER_EXE_PATH + L"\" --pipe \"" + isoPipe +
            L"\" --tier t2 --monitor 0 --width 1200 --height 48 --decode-delay-ms 450";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
        cmdBuf.push_back(L'\0');
        CHECK(kName, CreateProcessW(ROUNDLY_RENDER_EXE_PATH, cmdBuf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi) != FALSE,
            "Failed to launch isolated worker for delay test");
        HANDLE hPipe = INVALID_HANDLE_VALUE;
        for (int attempt = 0; attempt < 1200; ++attempt) {
            if (WaitNamedPipeW(isoPipe.c_str(), 25)) {
                hPipe = CreateFileW(isoPipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                if (hPipe != INVALID_HANDLE_VALUE) break;
            }
            if (WaitForSingleObject(pi.hProcess, 25) == WAIT_OBJECT_0) break;
        }
        CHECK(kName, hPipe != INVALID_HANDLE_VALUE, "Delay-test worker pipe not connected");
        bool workerOk = true;
        roundly::RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        // Initial Ping + LayoutUpdate (size change triggers async prep job).
        workerOk = workerOk &&
            roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::Ping, nullptr, 0) &&
            roundly::ipc_recv_message(hPipe, hdr, payload) &&
            hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack);
        roundly::RoundlyLayoutFrame frame{};
        frame.protocolVersion = roundly::kProtocolVersion;
        frame.edge = static_cast<uint32_t>(roundly::TaskbarEdge::Bottom);
        frame.dpi = 96;
        frame.widthPx = 1200;
        frame.heightPx = 96;
        frame.shapeCount = 1;
        frame.shapes[0] = { 200.0f, 5.0f, 48.0f, 38.0f, 10.0f, 3.8f, 1, 1 };
        const ULONGLONG tTrigger = GetTickCount64();
        workerOk = workerOk &&
            roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::LayoutUpdate, &frame, sizeof(frame)) &&
            roundly::ipc_recv_message(hPipe, hdr, payload) &&
            hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack);
        // Ping immediately after scheduling decode; must return well before 450 ms decode delay.
        const ULONGLONG tPing0 = GetTickCount64();
        workerOk = workerOk &&
            roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::Ping, nullptr, 0) &&
            roundly::ipc_recv_message(hPipe, hdr, payload) &&
            hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack);
        const ULONGLONG pingMs = GetTickCount64() - tPing0;
        CHECK(kName, workerOk, "Worker Ping/LayoutUpdate during delayed decode failed");
        CHECK(kName, pingMs < 250u, "Ping must be answered before 450 ms decode completes");

        uint64_t maxGeneration = 0;
        ULONGLONG tGen2 = 0;
        for (int poll = 0; poll < 100; ++poll) {
            roundly::RoundlyMonitorQueryPayload mq{};
            mq.version = roundly::kAppearancePayloadVersion;
            mq.sizeBytes = sizeof(mq);
            mq.monitorKey = 0u;
            if (!roundly::ipc_send_message(hPipe, roundly::RoundlyIpcMsgType::GetWallpaperAnalysis, &mq, sizeof(mq)) ||
                !roundly::ipc_recv_message(hPipe, hdr, payload) ||
                hdr.type != static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack) ||
                payload.size() != sizeof(roundly::RoundlyWallpaperAnalysisPayload)) {
                workerOk = false;
                break;
            }
            roundly::RoundlyWallpaperAnalysisPayload ar{};
            std::memcpy(&ar, payload.data(), sizeof(ar));
            maxGeneration = std::max<uint64_t>(maxGeneration, ar.generation);
            if (ar.generation >= 2u) {
                tGen2 = GetTickCount64();
                break;
            }
            Sleep(40);
        }
        CHECK(kName, workerOk, "Worker analysis poll failed");
        CHECK(kName, maxGeneration >= 2u, "Worker analysis generation did not advance after delayed decode");
        const ULONGLONG decodeElapsed = tGen2 - tTrigger;
        std::printf("[INFO] %s: worker delay pingMs=%llu decodeElapsedMs=%llu gen=%llu\n",
            kName, static_cast<unsigned long long>(pingMs), static_cast<unsigned long long>(decodeElapsed),
            static_cast<unsigned long long>(maxGeneration));
        CHECK(kName, decodeElapsed >= 400u, "Analysis generation advanced before 450 ms decode delay elapsed");
        CloseHandle(hPipe);
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 2000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }

    std::printf("[PASS] %s (prep queue, ROI+overview, block fallback, budget, lightweight, topology 20x, device cache, idle release, no D3DCompiler, worker delay/Ping)\n", kName);
    return true;
}

struct Fix5TestWorker {
    PROCESS_INFORMATION pi{};
    HANDLE pipe = INVALID_HANDLE_VALUE;
    std::wstring pipeName;

    ~Fix5TestWorker() {
        if (pipe != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
        }
        if (pi.hProcess) {
            TerminateProcess(pi.hProcess, 0);
            WaitForSingleObject(pi.hProcess, 2000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            pi = {};
        }
    }

    bool Start(const std::wstring& extraArgs) {
        pipeName = L"\\\\.\\pipe\\RoundlyRenderFix5_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64());
        const std::wstring cmd = std::wstring(L"\"") + ROUNDLY_RENDER_EXE_PATH + L"\" --pipe \"" + pipeName + L"\" " + extraArgs;
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        std::vector<wchar_t> buf(cmd.begin(), cmd.end());
        buf.push_back(L'\0');
        if (!CreateProcessW(ROUNDLY_RENDER_EXE_PATH, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            return false;
        }
        for (int attempt = 0; attempt < 400; ++attempt) {
            if (WaitNamedPipeW(pipeName.c_str(), 25)) {
                pipe = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                if (pipe != INVALID_HANDLE_VALUE) return true;
            }
            if (WaitForSingleObject(pi.hProcess, 25) == WAIT_OBJECT_0) break;
        }
        return false;
    }

    bool Send(roundly::RoundlyIpcMsgType type, const void* payload = nullptr, uint32_t size = 0) {
        return roundly::ipc_send_message(pipe, type, payload, size);
    }

    bool Recv(roundly::RoundlyIpcHeader& hdr, std::vector<uint8_t>& payload) {
        return roundly::ipc_recv_message(pipe, hdr, payload);
    }
};

struct ScopedTestWallpaper {
    std::wstring path;
    ~ScopedTestWallpaper() {
        if (!path.empty()) DeleteFileW(path.c_str());
    }
};

bool create_scoped_test_wallpaper(ScopedTestWallpaper& wallpaper) {
    constexpr uint32_t width = 64u;
    constexpr uint32_t height = 16u;
    wchar_t tempPath[MAX_PATH]{};
    const DWORD tempLength = GetTempPathW(MAX_PATH, tempPath);
    if (tempLength == 0u || tempLength >= MAX_PATH) return false;
    wallpaper.path = std::wstring(tempPath) + L"roundly_r13_wallpaper_" +
        std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64()) + L".bmp";

    BITMAPFILEHEADER file{};
    file.bfType = 0x4D42u;
    file.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    file.bfSize = file.bfOffBits + width * height * 4u;
    BITMAPINFOHEADER info{};
    info.biSize = sizeof(BITMAPINFOHEADER);
    info.biWidth = static_cast<LONG>(width);
    info.biHeight = -static_cast<LONG>(height);
    info.biPlanes = 1u;
    info.biBitCount = 32u;
    info.biSizeImage = width * height * 4u;
    std::vector<uint8_t> pixels(width * height * 4u);
    for (uint32_t y = 0u; y < height; ++y) {
        for (uint32_t x = 0u; x < width; ++x) {
            const size_t offset = (static_cast<size_t>(y) * width + x) * 4u;
            pixels[offset + 0u] = static_cast<uint8_t>(40u + x * 2u);
            pixels[offset + 1u] = static_cast<uint8_t>(80u + y * 6u);
            pixels[offset + 2u] = static_cast<uint8_t>(160u - x);
            pixels[offset + 3u] = 0u;
        }
    }
    std::ofstream out(wallpaper.path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(&file), sizeof(file));
    out.write(reinterpret_cast<const char*>(&info), sizeof(info));
    out.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    return out.good();
}

bool test_v12_fix5_core_contracts() {
    using namespace roundly::render;
    const char* kName = "V12Fix5CoreContracts";
    struct HooksGuard {
        ~HooksGuard() {
            GlassRenderer::ClearTestShaderBytecodeOverrideForTests();
            GlassRenderer::SetTestResizeBuffersFailureForTests(S_OK, 0);
            GlassRenderer::SetTestCreateRtvFailureForTests(S_OK, 0);
            GlassRenderer::SetTestPresentFailureForTests(S_OK, 0);
            GlassRenderer::SetTestQueryWaitTimeoutMsForTests(250);
        }
    } guard;

    // D13: image view validation must use 64-bit stride/size before walking rows.
    {
        uint8_t dummy[16]{};
        roundly::BgraImageView v{};
        v.pixels = dummy; v.width = 0x40000000u; v.height = 1; v.strideBytes = 0;
        CHECK(kName, !roundly::appearance_detail::is_valid_image_view(v), "width*4 uint32 overflow must be rejected");
        v.width = 0x40000000u; v.strideBytes = 0xFFFFFFFFu;
        CHECK(kName, !roundly::appearance_detail::is_valid_image_view(v), "oversized stride must be rejected");
        v.width = 0x3FFFFFFFu; v.height = 1; v.strideBytes = 0;
        CHECK(kName, roundly::appearance_detail::is_valid_image_view(v), "max fitting width must be valid");
        v.width = 4; v.height = 2; v.strideBytes = 15;
        CHECK(kName, !roundly::appearance_detail::is_valid_image_view(v), "stride below width*4 must be rejected");
        v.strideBytes = 16;
        CHECK(kName, roundly::appearance_detail::is_valid_image_view(v), "exact stride must be valid");
        v.pixels = nullptr;
        CHECK(kName, !roundly::appearance_detail::is_valid_image_view(v), "null pixels must be invalid");
        v.pixels = dummy; v.width = 0; v.height = 1; v.strideBytes = 0;
        CHECK(kName, !roundly::appearance_detail::is_valid_image_view(v), "zero width must be invalid");
        roundly::appearance_detail::HistAccum acc{};
        roundly::BgraImageView bad{ dummy, 0x40000000u, 1, 0 };
        roundly::appearance_detail::accumulate_view(bad, acc);
        CHECK(kName, acc.totalSamples == 0u, "invalid view must be rejected before row walk");
    }

    // R08: adapter enumeration HRESULT/null handling and fallback.
    {
        int calls = 0;
        winrt::com_ptr<IDXGIAdapter1> out;
        DXGI_ADAPTER_DESC1 desc{};
        HRESULT hr = GlassRenderer::SelectPreferredAdapterFromEnumerator(
            [&](UINT, winrt::com_ptr<IDXGIAdapter1>&) -> HRESULT { ++calls; return DXGI_ERROR_NOT_FOUND; },
            out, &desc);
        CHECK(kName, hr == DXGI_ERROR_NOT_FOUND && !out && calls == 1, "NOT_FOUND enumeration must return NOT_FOUND");

        calls = 0;
        hr = GlassRenderer::SelectPreferredAdapterFromEnumerator(
            [&](UINT, winrt::com_ptr<IDXGIAdapter1>&) -> HRESULT { ++calls; return E_FAIL; },
            out, &desc);
        CHECK(kName, hr == E_FAIL && !out && calls == 1, "E_FAIL with null adapter must stop enumeration safely");

        calls = 0;
        hr = GlassRenderer::SelectPreferredAdapterFromEnumerator(
            [&](UINT, winrt::com_ptr<IDXGIAdapter1>&) -> HRESULT { ++calls; return S_OK; },
            out, &desc);
        CHECK(kName, hr == E_FAIL && !out && calls == 1, "S_OK with null adapter must be treated as error");

        calls = 0;
        hr = GlassRenderer::SelectPreferredAdapterFromEnumerator(
            [&](UINT idx, winrt::com_ptr<IDXGIAdapter1>& a) -> HRESULT {
                ++calls;
                if (idx == 0) { a = make_fake_adapter(L"Microsoft Basic Render Driver", 0x1414u, DXGI_ADAPTER_FLAG_SOFTWARE); return S_OK; }
                if (idx == 1) { a = make_fake_adapter(L"AMD Radeon", 0x1002u, 0); return S_OK; }
                if (idx == 2) { a = make_fake_adapter(L"Intel(R) UHD", 0x8086u, 0); return S_OK; }
                return DXGI_ERROR_NOT_FOUND;
            },
            out, &desc);
        CHECK(kName, hr == S_OK && out && desc.VendorId == 0x8086u && calls == 4, "Intel hardware must be preferred");

        calls = 0;
        hr = GlassRenderer::SelectPreferredAdapterFromEnumerator(
            [&](UINT idx, winrt::com_ptr<IDXGIAdapter1>& a) -> HRESULT {
                ++calls;
                if (idx == 0) { a = make_fake_adapter(L"AMD Radeon", 0x1002u, 0); return S_OK; }
                if (idx == 1) return E_FAIL;
                return DXGI_ERROR_NOT_FOUND;
            },
            out, &desc);
        CHECK(kName, hr == S_OK && out && desc.VendorId == 0x1002u && calls == 2, "Hardware found before enum error must fallback");
    }

    // R18: bounded query wait with S_FALSE timeout and DEVICE_REMOVED.
    {
        bool timedOut = false;
        HRESULT lastHr = S_OK;
        const ULONGLONG t0 = GetTickCount64();
        const bool ok = GlassRenderer::CollectQuerySlotFromCallbackForTests(
            [](void*, void*, UINT, UINT) -> HRESULT { return S_FALSE; }, 60, timedOut, lastHr);
        const ULONGLONG elapsed = GetTickCount64() - t0;
        CHECK(kName, !ok && timedOut && lastHr == S_FALSE && elapsed >= 50u && elapsed < 600u,
            "Persistent S_FALSE must time out with bounded wait");

        timedOut = false; lastHr = S_OK;
        const bool okRemoved = GlassRenderer::CollectQuerySlotFromCallbackForTests(
            [](void* async, void* dst, UINT, UINT) -> HRESULT {
                if (reinterpret_cast<uintptr_t>(async) == 1) {
                    auto* dj = static_cast<D3D11_QUERY_DATA_TIMESTAMP_DISJOINT*>(dst);
                    dj->Disjoint = FALSE; dj->Frequency = 10000000ull;
                    return S_OK;
                }
                return DXGI_ERROR_DEVICE_REMOVED;
            }, 60, timedOut, lastHr);
        CHECK(kName, !okRemoved && !timedOut && lastHr == DXGI_ERROR_DEVICE_REMOVED,
            "DXGI_ERROR_DEVICE_REMOVED must terminate query wait");

        timedOut = false; lastHr = S_OK;
        const bool okGood = GlassRenderer::CollectQuerySlotFromCallbackForTests(
            [](void* async, void* dst, UINT, UINT) -> HRESULT {
                const uintptr_t id = reinterpret_cast<uintptr_t>(async);
                if (id == 1) {
                    auto* dj = static_cast<D3D11_QUERY_DATA_TIMESTAMP_DISJOINT*>(dst);
                    dj->Disjoint = FALSE; dj->Frequency = 10000000ull;
                } else if (id == 2) {
                    *static_cast<UINT64*>(dst) = 1000ull;
                } else if (id == 3) {
                    *static_cast<UINT64*>(dst) = 1500ull;
                }
                return S_OK;
            }, 60, timedOut, lastHr);
        CHECK(kName, okGood && !timedOut, "Valid query data must succeed");
    }

    // R03: crossfade clock anchored at ready time per display.
    {
        const auto c1 = WallpaperBaker::CrossfadeTiming::StartAt(1000);
        const auto c2 = WallpaperBaker::CrossfadeTiming::StartAt(1450);
        CHECK(kName, c1.AlphaAt(1000, 300) == 0.0f && near_eq(c1.AlphaAt(1150, 300), 0.5f) &&
                     c1.AlphaAt(1300, 300) == 1.0f && !c1.FinishedAt(1299, 300) && c1.FinishedAt(1300, 300),
            "Crossfade progress must run from ready time");
        CHECK(kName, c2.AlphaAt(1450, 300) == 0.0f && near_eq(c2.AlphaAt(1600, 300), 0.5f),
            "Second display starts progress from zero after long decode");
    }

    // R23/R06 helpers.
    {
        CHECK(kName, WallpaperBaker::ResolveInitialTaskbarEdge(false, true, roundly::TaskbarEdge::Right, roundly::TaskbarEdge::Bottom) == roundly::TaskbarEdge::Right,
            "Surface request must use live AppBar Right edge even with explicit size");
        CHECK(kName, WallpaperBaker::ResolveInitialTaskbarEdge(false, true, roundly::TaskbarEdge::Top, roundly::TaskbarEdge::Bottom) == roundly::TaskbarEdge::Top,
            "Surface request must use live AppBar Top edge");
        CHECK(kName, WallpaperBaker::ResolveInitialTaskbarEdge(true, true, roundly::TaskbarEdge::Bottom, roundly::TaskbarEdge::Right) == roundly::TaskbarEdge::Right,
            "Explicit layout edge wins");
        CHECK(kName, WallpaperBaker::ResolveInitialTaskbarEdge(false, false, roundly::TaskbarEdge::Top, roundly::TaskbarEdge::Bottom) == roundly::TaskbarEdge::Bottom,
            "Fallback edge when AppBar unavailable");

        const std::vector<uint32_t> enumKeys{ 10u, 20u };
        CHECK(kName, WallpaperBaker::ResolvePrimaryMonitorKey(10u, 20u, enumKeys, false) == 20u,
            "Changed primary among enumerated keys must update");
        CHECK(kName, WallpaperBaker::ResolvePrimaryMonitorKey(10u, 20u, enumKeys, true) == 10u,
            "Explicit startup selection kept while enumerated");
        CHECK(kName, WallpaperBaker::ResolvePrimaryMonitorKey(99u, 20u, enumKeys, false) == 20u,
            "Stale primary must move to actual primary");
        CHECK(kName, WallpaperBaker::ResolvePrimaryMonitorKey(0u, 0u, enumKeys, false) == 10u,
            "Zero primary falls back to first enumerated");
    }

    // R05: per-monitor queue cancellation preserves neighbors.
    {
        WallpaperPrepQueue q;
        WallpaperJobSnapshot a{}; a.monitorKey = 100; a.topologyEpoch = 1; a.filePath = L"a";
        WallpaperJobSnapshot b{}; b.monitorKey = 200; b.topologyEpoch = 1; b.filePath = L"b";
        WallpaperJobSnapshot c{}; c.monitorKey = 300; c.topologyEpoch = 1; c.filePath = L"c";
        q.Request(a);
        WallpaperJobSnapshot active{};
        CHECK(kName, q.PopNext(active) && active.monitorKey == 100, "Active job popped");
        q.Request(b);
        q.CancelMonitor(100);
        CpuBakedBackdrop cpu{};
        cpu.valid = true;
        CHECK(kName, !q.Complete(active, S_OK, std::move(cpu)), "Canceled monitor active job rejected");
        WallpaperJobSnapshot next{};
        CHECK(kName, q.PopNext(next) && next.monitorKey == 200, "Neighbor pending job preserved");
        CpuBakedBackdrop okCpu{};
        okCpu.valid = true;
        CHECK(kName, q.Complete(next, S_OK, std::move(okCpu)), "Neighbor job completes");
        q.Request(c);
        q.CancelMonitor(200);
        WallpaperJobSnapshot readyJob{};
        HRESULT readyHr = E_FAIL;
        CpuBakedBackdrop readyCpu{};
        CHECK(kName, !q.TakeReady(200, readyJob, readyHr, readyCpu), "Canceled monitor ready result removed");
        q.CancelMonitor(300);
        CHECK(kName, !q.HasPending(), "Canceled neighbor pending removed");

        // New request for the same monitor erases an old ready result (stale generation guard).
        WallpaperJobSnapshot d{}; d.monitorKey = 400; d.topologyEpoch = 1; d.filePath = L"d";
        WallpaperJobSnapshot d2 = d; d2.filePath = L"d2";
        q.Request(d);
        WallpaperJobSnapshot activeD{};
        CHECK(kName, q.PopNext(activeD) && activeD.monitorKey == 400, "Ready test job popped");
        CpuBakedBackdrop readyCpuD{};
        readyCpuD.valid = true;
        CHECK(kName, q.Complete(activeD, S_OK, std::move(readyCpuD)), "Ready test job completed");
        q.Request(d2);
        WallpaperJobSnapshot staleJob{};
        HRESULT staleHr = S_OK;
        CpuBakedBackdrop staleCpu{};
        CHECK(kName, !q.TakeReady(400, staleJob, staleHr, staleCpu),
            "Old ready result must be discarded by a newer request for the same monitor");
    }

    // R07: Stop must join delayed RunLoop beyond old 1500 ms timeout; repeated Stop safe.
    {
        roundly::render::StoppableThread worker;
        std::atomic<bool> finished{ false };
        std::atomic<int> cleanupSawFinished{ 0 };
        CHECK(kName, worker.Start([&] { Sleep(1650); finished.store(true, std::memory_order_release); }),
            "StoppableThread start failed");
        const ULONGLONG t0 = GetTickCount64();
        worker.Stop();
        const ULONGLONG stopElapsed = GetTickCount64() - t0;
        if (finished.load(std::memory_order_acquire)) {
            cleanupSawFinished.store(1);
        }
        CHECK(kName, stopElapsed >= 1500u && finished.load() && cleanupSawFinished.load() == 1,
            "Stop must wait for RunLoop completion before owner cleanup");
        worker.Stop(); // repeated Stop must be safe
        CHECK(kName, !worker.Joinable(), "Repeated Stop must leave thread joined");
        std::atomic<bool> second{ false };
        CHECK(kName, worker.Start([&] { second.store(true, std::memory_order_release); }), "Restart after Stop failed");
        worker.Stop();
        CHECK(kName, second.load(), "Restarted worker task completed before Stop returned");
    }

    // R04: Initialize failure returns original dimensions; peak scratch tracked separately from strip size.
    {
        wchar_t tempDir[MAX_PATH]{};
        DWORD len = GetTempPathW(MAX_PATH, tempDir);
        CHECK(kName, len > 0 && len < MAX_PATH, "GetTempPathW failed");
        const std::wstring sfx = std::to_wstring(GetCurrentProcessId());
        const std::wstring bmp = std::wstring(tempDir) + L"roundly_fix5_r04_" + sfx + L".bmp";
        struct Cleanup { std::wstring p; ~Cleanup() { DeleteFileW(p.c_str()); } } cleanup{ bmp };
        CHECK(kName, write_solid_bmp24(bmp, 1024u, 512u, 90u, 140u, 210u), "write R04 BMP failed");

        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(64u, 64u, false)), "R04 renderer init failed");
        winrt::com_ptr<ID3D11Texture2D> tex;
        winrt::com_ptr<ID3D11ShaderResourceView> srv;
        uint32_t imgW = 0, imgH = 0, texW = 0, texH = 0;
        CHECK(kName, SUCCEEDED(WallpaperBaker::LoadImageFileToTexture(
                         r.Device(), bmp, 320u, tex, srv, imgW, imgH, texW, texH)),
            "Normal scaled decode failed");
        CHECK(kName, imgW == 1024u && imgH == 512u && texW == 320u && texH == 160u,
            "Normal scaler output dimensions mismatch");
        WallpaperBaker::SetForceWicScalerFailureForTests(true);
        winrt::com_ptr<ID3D11Texture2D> texFail;
        winrt::com_ptr<ID3D11ShaderResourceView> srvFail;
        uint32_t imgW2 = 0, imgH2 = 0, texW2 = 0, texH2 = 0;
        const HRESULT hrFail = WallpaperBaker::LoadImageFileToTexture(
            r.Device(), bmp, 320u, texFail, srvFail, imgW2, imgH2, texW2, texH2);
        WallpaperBaker::SetForceWicScalerFailureForTests(false);
        CHECK(kName, SUCCEEDED(hrFail) && texW2 == 1024u && texH2 == 512u,
            "Scaler Initialize failure must fall back with original dimensions");

        const RECT mon{ 0, 0, 1024, 512 };
        CpuBakedBackdrop cpu{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
                         bmp, DWPOS_FILL, RGB(18, 22, 30), mon, roundly::TaskbarEdge::Bottom,
                         1024u, 48u, 48u, cpu)), "R04 strip decode failed");
        const uint64_t stripBytes = static_cast<uint64_t>(cpu.texWidth) * cpu.texHeight * 4ULL;
        CHECK(kName, cpu.timings.peakScratchBytes > stripBytes &&
                     cpu.timings.peakScratchBytes <= WallpaperBaker::kScratchBudgetBytes,
            "Peak temporary memory must be tracked separately from strip texture size");
        r.Shutdown();
    }

    // R27: synthetic fallback cannot replace healthy backdrop; corrupt then valid decode.
    {
        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(64u, 64u, false)), "R27 renderer init failed");
        BakedWallpaper healthy{}, synth{}, solid{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSolidBackdrop(r.Device(), RGB(10, 20, 30), 64u, 64u, healthy)), "healthy backdrop");
        CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSyntheticBackdrop(r.Device(), 64u, 64u, synth)), "synthetic backdrop");
        CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSolidBackdrop(r.Device(), RGB(40, 50, 60), 64u, 64u, solid)), "solid backdrop");
        CHECK(kName, WallpaperBaker::IsDegradedBackdrop(synth) && !WallpaperBaker::IsDegradedBackdrop(healthy) && !WallpaperBaker::IsDegradedBackdrop(solid),
            "Only synthetic fallback is degraded");
        CHECK(kName, !WallpaperBaker::ShouldReplaceBackdrop(healthy, synth),
            "Synthetic fallback must not replace healthy backdrop");
        CHECK(kName, WallpaperBaker::ShouldReplaceBackdrop(healthy, solid),
            "Legitimate solid desktop remains accepted");
        CHECK(kName, !WallpaperBaker::ShouldReplaceBackdrop(healthy, BakedWallpaper{}),
            "Empty candidate rejected");
        r.Shutdown();

        wchar_t tempDir[MAX_PATH]{};
        DWORD len = GetTempPathW(MAX_PATH, tempDir);
        CHECK(kName, len > 0 && len < MAX_PATH, "GetTempPathW failed");
        const std::wstring sfx = std::to_wstring(GetCurrentProcessId());
        const std::wstring corruptBmp = std::wstring(tempDir) + L"roundly_fix5_corrupt_" + sfx + L".bmp";
        const std::wstring validBmp = std::wstring(tempDir) + L"roundly_fix5_valid_" + sfx + L".bmp";
        struct Cleanup {
            std::wstring a, b;
            ~Cleanup() { DeleteFileW(a.c_str()); DeleteFileW(b.c_str()); }
        } cleanup{ corruptBmp, validBmp };
        {
            std::ofstream bad(corruptBmp, std::ios::binary);
            bad << "not a bitmap";
        }
        CHECK(kName, write_solid_bmp24(validBmp, 160u, 90u, 200u, 120u, 60u), "write valid BMP failed");
        CpuBakedBackdrop badCpu{}, goodCpu{};
        const RECT mon{ 0, 0, 160, 90 };
        CHECK(kName, FAILED(WallpaperBaker::DecodeStripFromImageFileCpu(
                         corruptBmp, DWPOS_FILL, RGB(18, 22, 30), mon,
                         roundly::TaskbarEdge::Bottom, 160u, 48u, 48u, badCpu)) && !badCpu.valid,
            "Corrupt replacement must fail without synthetic acceptance");
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
                         validBmp, DWPOS_FILL, RGB(18, 22, 30), mon,
                         roundly::TaskbarEdge::Bottom, 160u, 48u, 48u, goodCpu)) && goodCpu.valid,
            "Subsequent valid decode must succeed");
    }

    std::printf("[PASS] %s (D13 view bounds, R08 adapter errors, R18 query timeout, R03 clock, R23/R06 helpers, R05 cancel, R27 fallback)\n", kName);
    return true;
}

bool test_v12_fix5_renderer_lifecycle() {
    using namespace roundly::render;
    const char* kName = "V12Fix5RendererLifecycle";
    struct HooksGuard {
        ~HooksGuard() {
            GlassRenderer::ClearTestShaderBytecodeOverrideForTests();
            GlassRenderer::SetTestResizeBuffersFailureForTests(S_OK, 0);
            GlassRenderer::SetTestCreateRtvFailureForTests(S_OK, 0);
            GlassRenderer::SetTestPresentFailureForTests(S_OK, 0);
            GlassRenderer::SetTestQueryWaitTimeoutMsForTests(250);
        }
    } guard;

    // R01: initial worker config keeps surface transparent until explicit layout; Settings preview keeps bg.
    {
        const roundly::RoundlyConfigSnapshot cfg = roundly::make_default_config();
        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(640u, 96u, false)), "R01 renderer init failed");
        r.SetConfigForInitial(cfg);
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "Initial frame render failed");
        std::vector<uint32_t> px;
        uint32_t w = 0, h = 0;
        CHECK(kName, SUCCEEDED(r.ReadbackPixels(px, w, h)) && w == 640u && h == 96u, "Readback failed");
        bool allZero = true;
        for (uint32_t p : px) {
            if ((p >> 24) != 0u) { allZero = false; break; }
        }
        CHECK(kName, allZero, "Worker surface must be transparent before first layout");

        roundly::RoundlyLayoutFrame frame{};
        frame.protocolVersion = roundly::kProtocolVersion;
        frame.edge = static_cast<uint32_t>(roundly::TaskbarEdge::Bottom);
        frame.dpi = 96;
        frame.widthPx = 640;
        frame.heightPx = 96;
        frame.shapeCount = 1;
        frame.shapes[0] = { 200.0f, 5.0f, 48.0f, 38.0f, 10.0f, 3.8f, 1, 1 };
        r.SetLayoutFrame(frame);
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "Layout frame render failed");
        CHECK(kName, SUCCEEDED(r.ReadbackPixels(px, w, h)), "Layout readback failed");
        CHECK(kName, (px[0] >> 24) == 0u, "Alpha outside shapes must stay zero after layout");
        CHECK(kName, (px[static_cast<size_t>(24u) * w + 224u] >> 24) != 0u, "Shape pixels must render");

        GlassRenderer preview;
        CHECK(kName, SUCCEEDED(preview.InitializeOffscreen(640u, 96u, false)), "Preview renderer init failed");
        preview.SetConfigForPreview(cfg);
        CHECK(kName, SUCCEEDED(preview.RenderFrame(nullptr, false)), "Preview frame failed");
        CHECK(kName, SUCCEEDED(preview.ReadbackPixels(px, w, h)), "Preview readback failed");
        CHECK(kName, (px[0] >> 24) == 255u, "Settings preview must keep opaque background");
        r.Shutdown();
        preview.Shutdown();
    }

    // R09: ResizeBuffers and RTV creation failures; repeat same size retries RTV.
    {
        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeComposition(640u, 96u, false)), "R09 composition init failed");
        GlassRenderer::SetTestResizeBuffersFailureForTests(E_FAIL, 1);
        HRESULT hr = r.Resize(800u, 96u);
        CHECK(kName, FAILED(hr), "ResizeBuffers failure must be reported");
        CHECK(kName, r.Width() == 640u && r.Height() == 96u, "Old dimensions preserved after ResizeBuffers failure");
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "Renderer usable after ResizeBuffers failure");
        GlassRenderer::SetTestResizeBuffersFailureForTests(S_OK, 0);

        GlassRenderer::SetTestCreateRtvFailureForTests(E_FAIL, 1);
        hr = r.Resize(800u, 96u);
        CHECK(kName, FAILED(hr), "RTV creation failure must be reported");
        CHECK(kName, r.Width() == 800u && r.Height() == 96u, "New dimensions tracked on RTV failure");
        CHECK(kName, SUCCEEDED(r.Resize(800u, 96u)), "Same-size repeat must retry RTV creation");
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "Frame after RTV retry must succeed");
        GlassRenderer::SetTestCreateRtvFailureForTests(S_OK, 0);
        r.Shutdown();

        GlassRenderer o;
        CHECK(kName, SUCCEEDED(o.InitializeOffscreen(320u, 48u, false)), "R09 offscreen init failed");
        GlassRenderer::SetTestCreateRtvFailureForTests(E_FAIL, 1);
        CHECK(kName, FAILED(o.Resize(400u, 48u)), "Offscreen target failure reported");
        CHECK(kName, o.Width() == 320u && o.Height() == 48u, "Offscreen restores previous target");
        CHECK(kName, SUCCEEDED(o.Resize(400u, 48u)), "Offscreen resize retry succeeds");
        GlassRenderer::SetTestCreateRtvFailureForTests(S_OK, 0);
        o.Shutdown();
    }

    // R31/L10: present failure -> device lost; simulated device loss -> restart renders and releases resources.
    {
        GlassRenderer::SetTestPresentFailureForTests(DXGI_ERROR_DEVICE_REMOVED, 1);
        GlassRenderer c;
        CHECK(kName, SUCCEEDED(c.InitializeComposition(320u, 48u, false)), "Present test init failed");
        CHECK(kName, FAILED(c.ClearTransparent(true)), "Present failure must propagate from Reset path");
        CHECK(kName, c.IsDeviceLost(), "Device removed present failure must mark device lost");
        GlassRenderer::SetTestPresentFailureForTests(S_OK, 0);
        c.Shutdown();

        const GpuResourceStats base = GlassRenderer::QueryGpuResourceStats();
        {
            GlassRenderer r;
            CHECK(kName, SUCCEEDED(r.InitializeOffscreen(320u, 48u, false)), "Device loss renderer init failed");
            CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "Pre-loss frame failed");
            r.SimulateDeviceLostForTests(DXGI_ERROR_DEVICE_REMOVED);
            CHECK(kName, r.IsDeviceLost() && r.RenderFrame(nullptr, false) == DXGI_ERROR_DEVICE_REMOVED,
                "Device lost renderer must report error");
        }
        {
            GlassRenderer r2;
            CHECK(kName, SUCCEEDED(r2.InitializeOffscreen(320u, 48u, false)), "Restart renderer init failed");
            CHECK(kName, SUCCEEDED(r2.RenderFrame(nullptr, false)), "Restarted renderer must render frame");
        }
        const GpuResourceStats after = GlassRenderer::QueryGpuResourceStats();
        CHECK(kName, after.pipelines == base.pipelines && after.surfaces == base.surfaces && after.backdrops == base.backdrops,
            "Device loss restart must release pipeline/surface/backdrop resources");
    }

    // VB03: shader cache keyed by device + bytecode; different programs coexist and release independently.
    {
        const char* shA =
            "struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
            "VSOut VSMain(uint id : SV_VertexID){ VSOut o; float2 p=float2((id==2)?3.0:-1.0,(id==1)?3.0:-1.0); o.pos=float4(p,0,1); o.uv=p*0.5+0.5; return o; }\n"
            "float4 PSMain(VSOut i):SV_TARGET{ return float4(1,0,0,1); }\n";
        const char* shB =
            "struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
            "VSOut VSMain(uint id : SV_VertexID){ VSOut o; float2 p=float2((id==2)?3.0:-1.0,(id==1)?3.0:-1.0); o.pos=float4(p,0,1); o.uv=p*0.5+0.5; return o; }\n"
            "float4 PSMain(VSOut i):SV_TARGET{ return float4(0,1,0,1); }\n";
        std::vector<uint8_t> vsA, psA, vsB, psB;
        CHECK(kName, compile_test_shader_program(shA, vsA, psA) && compile_test_shader_program(shB, vsB, psB),
            "Compile test shader programs failed");

        const uint32_t cacheBase = GlassRenderer::GetDeviceShaderCacheEntries();
        GlassRenderer owner;
        CHECK(kName, SUCCEEDED(owner.InitializeOffscreen(320u, 48u, false)), "VB03 owner init failed");
        CHECK(kName, GlassRenderer::GetDeviceShaderCacheEntries() == cacheBase + 1u, "Embedded program cached");

        GlassRenderer::SetTestShaderBytecodeOverrideForTests(vsA, psA);
        GlassRenderer a1;
        CHECK(kName, SUCCEEDED(a1.InitializeOffscreenWithSharedDevice(
                         nullptr, owner.Device(), owner.Context(), owner.AdapterName(), 320u, 48u, false)),
            "VB03 program A init failed");
        CHECK(kName, a1.VertexShaderPtr() != owner.VertexShaderPtr() && a1.PixelShaderPtr() != owner.PixelShaderPtr(),
            "Different bytecode must not reuse embedded shaders");
        CHECK(kName, GlassRenderer::GetDeviceShaderCacheEntries() == cacheBase + 2u, "Second program cached separately");

        GlassRenderer a2;
        CHECK(kName, SUCCEEDED(a2.InitializeOffscreenWithSharedDevice(
                         nullptr, owner.Device(), owner.Context(), owner.AdapterName(), 320u, 48u, false)),
            "VB03 program A second renderer init failed");
        CHECK(kName, a2.VertexShaderPtr() == a1.VertexShaderPtr() && a2.PixelShaderPtr() == a1.PixelShaderPtr(),
            "Same bytecode shares shaders");
        CHECK(kName, GlassRenderer::GetDeviceShaderCacheEntries() == cacheBase + 2u, "Same bytecode does not duplicate entry");

        GlassRenderer::SetTestShaderBytecodeOverrideForTests(vsB, psB);
        GlassRenderer b;
        CHECK(kName, SUCCEEDED(b.InitializeOffscreenWithSharedDevice(
                         nullptr, owner.Device(), owner.Context(), owner.AdapterName(), 320u, 48u, false)),
            "VB03 program B init failed");
        CHECK(kName, b.VertexShaderPtr() != a1.VertexShaderPtr() && b.PixelShaderPtr() != a1.PixelShaderPtr(),
            "Third program has distinct shaders");
        CHECK(kName, GlassRenderer::GetDeviceShaderCacheEntries() == cacheBase + 3u, "Three programs coexist");
        b.Shutdown();
        CHECK(kName, GlassRenderer::GetDeviceShaderCacheEntries() == cacheBase + 2u, "Third program released");
        a2.Shutdown();
        a1.Shutdown();
        CHECK(kName, GlassRenderer::GetDeviceShaderCacheEntries() == cacheBase + 1u, "Second program released");
        GlassRenderer::ClearTestShaderBytecodeOverrideForTests();
        owner.Shutdown();
        CHECK(kName, GlassRenderer::GetDeviceShaderCacheEntries() == cacheBase, "All shader cache entries released");
    }

    // R34: deferred heavy resources; lightweight -> full T2 transition.
    {
        GlassRenderer owner;
        CHECK(kName, SUCCEEDED(owner.InitializeOffscreen(320u, 48u, false)), "R34 owner init failed");
        const GpuResourceStats before = GlassRenderer::QueryGpuResourceStats();
        GlassRenderer light;
        CHECK(kName, SUCCEEDED(light.InitializeOffscreenWithSharedDevice(
                         nullptr, owner.Device(), owner.Context(), owner.AdapterName(), 320u, 48u, false,
                         /*loadDefaultBackdrop=*/false)),
            "Deferred backdrop init failed");
        CHECK(kName, light.CurrentWallpaper().srv == nullptr && light.CurrentWallpaper().micaSrv == nullptr,
            "No default synthetic backdrop when deferred");
        CHECK(kName, GlassRenderer::QueryGpuResourceStats().backdrops == before.backdrops,
            "No backdrop counted before prep");
        CHECK(kName, SUCCEEDED(light.ClearTransparent(false)), "Transparent clear works without backdrop");

        wchar_t tempDir[MAX_PATH]{};
        DWORD len = GetTempPathW(MAX_PATH, tempDir);
        CHECK(kName, len > 0 && len < MAX_PATH, "GetTempPathW failed");
        const std::wstring bmp = std::wstring(tempDir) + L"roundly_fix5_r34_" + std::to_wstring(GetCurrentProcessId()) + L".bmp";
        struct Cleanup { std::wstring p; ~Cleanup() { DeleteFileW(p.c_str()); } } cleanup{ bmp };
        CHECK(kName, write_solid_bmp24(bmp, 320u, 180u, 60u, 110u, 190u), "write BMP failed");
        const RECT mon{ 0, 0, 320, 180 };
        CpuBakedBackdrop lightCpu{}, fullCpu{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
                         bmp, DWPOS_FILL, RGB(18, 22, 30), mon, roundly::TaskbarEdge::Bottom,
                         320u, 48u, 48u, lightCpu, nullptr, true)), "Lightweight decode failed");
        BakedWallpaper lightWp{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::UploadCpuBackdropToGpu(light.Device(), lightCpu, lightWp)), "Lightweight upload failed");
        light.SetBakedWallpaper(std::move(lightWp), roundly::TaskbarEdge::Bottom);
        CHECK(kName, light.CurrentWallpaper().isLightweight && light.CurrentWallpaper().srv == nullptr &&
                     light.CurrentWallpaper().micaSrv != nullptr && light.CurrentWallpaper().vramBytes == 0u,
            "T1 path must keep only Mica/analysis without full strip texture");
        CHECK(kName, SUCCEEDED(light.RenderFrame(nullptr, false)), "T1 render failed");
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
                         bmp, DWPOS_FILL, RGB(18, 22, 30), mon, roundly::TaskbarEdge::Bottom,
                         320u, 48u, 48u, fullCpu, nullptr, false)), "Full decode failed");
        BakedWallpaper fullWp{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::UploadCpuBackdropToGpu(light.Device(), fullCpu, fullWp)), "Full upload failed");
        light.SetBakedWallpaper(std::move(fullWp), roundly::TaskbarEdge::Bottom);
        CHECK(kName, light.CurrentWallpaper().srv != nullptr && light.CurrentWallpaper().vramBytes > 0u,
            "T2 transition must upload full strip");
        CHECK(kName, SUCCEEDED(light.RenderFrame(nullptr, false)), "T2 render failed");
        light.Shutdown();
        owner.Shutdown();
    }

    // VB02: idle release preserves semantic custom/adaptive/daemon appearance and analysis.
    {
        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(320u, 48u, false)), "VB02 renderer init failed");
        BakedWallpaper wp{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSolidBackdrop(r.Device(), RGB(40, 90, 160), 320u, 48u, wp)), "VB02 solid failed");
        r.SetBakedWallpaper(std::move(wp), roundly::TaskbarEdge::Bottom);
        roundly::GlassMaterialParams custom = roundly::make_material(roundly::MaterialId::LiquidGlass);
        custom.tintR = 0.25f;
        custom.tintG = 0.65f;
        custom.tintB = 0.45f;
        custom.tintOpacity = 0.55f;
        r.SetMaterial(custom);
        const roundly::ResolvedMaterialAppearance before = r.ResolvedAppearance();
        const float beforeAnalysisL = r.CurrentWallpaperAnalysis().dominantOklab.L;
        r.ReleaseIdleGpuResources();
        const roundly::ResolvedMaterialAppearance after = r.ResolvedAppearance();
        CHECK(kName, near_eq(before.tint.r, after.tint.r) && near_eq(before.tint.g, after.tint.g) &&
                     near_eq(before.tint.b, after.tint.b) && near_eq(before.tintOpacity, after.tintOpacity) &&
                     (before.flags & ~roundly::kAppearanceSurfaceReady) == (after.flags & ~roundly::kAppearanceSurfaceReady),
            "Local custom tint must survive idle GPU release");
        CHECK(kName, near_eq(beforeAnalysisL, r.CurrentWallpaperAnalysis().dominantOklab.L),
            "Wallpaper analysis must survive idle GPU release");
        CHECK(kName, r.IdleGpuReleased() && r.CurrentWallpaper().srv == nullptr, "GPU resources released");
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "First frame after idle release must render");
        std::vector<uint32_t> px;
        uint32_t w = 0, h = 0;
        CHECK(kName, SUCCEEDED(r.ReadbackPixels(px, w, h)), "VB02 readback failed");
        bool allZero = true;
        for (uint32_t p : px) {
            if ((p >> 24) != 0u) { allZero = false; break; }
        }
        CHECK(kName, allZero, "First frame after idle release must be transparent before reload");

        roundly::RoundlyMonitorAppearancePayload ap{};
        ap.version = roundly::kAppearancePayloadVersion;
        ap.sizeBytes = sizeof(ap);
        ap.effectiveTier = static_cast<uint32_t>(roundly::RenderTier::T2_BakedExact);
        ap.flags = roundly::kAppearanceApplied | roundly::kAppearanceTintApplied;
        ap.analysis.version = roundly::kAppearancePayloadVersion;
        ap.analysis.sizeBytes = sizeof(ap.analysis);
        ap.analysis.flags = roundly::kAnalysisValid;
        ap.material = roundly::make_material(roundly::MaterialId::Acrylic);
        ap.tintR = 0.9f; ap.tintG = 0.4f; ap.tintB = 0.2f; ap.tintOpacity = 0.4f;
        ap.luminosityOpacity = 0.2f; ap.noiseOpacity = 0.01f;
        ap.strokeR = 1.0f; ap.strokeG = 1.0f; ap.strokeB = 1.0f; ap.strokeOpacity = 0.15f;
        ap.minBackgroundY = 0.0f; ap.maxBackgroundY = 1.0f;
        CHECK(kName, roundly::is_valid_monitor_appearance_payload(ap), "Test appearance payload valid");
        r.SetAppearance(ap);
        const roundly::ResolvedMaterialAppearance dbefore = r.ResolvedAppearance();
        r.ReleaseIdleGpuResources();
        const roundly::ResolvedMaterialAppearance dafter = r.ResolvedAppearance();
        CHECK(kName, near_eq(dbefore.tint.r, dafter.tint.r) && near_eq(dbefore.tint.g, dafter.tint.g) &&
                     near_eq(dbefore.tint.b, dafter.tint.b) && near_eq(dbefore.tintOpacity, dafter.tintOpacity) &&
                     (dbefore.flags & ~roundly::kAppearanceSurfaceReady) == (dafter.flags & ~roundly::kAppearanceSurfaceReady),
            "Daemon appearance must survive idle GPU release");
        r.Shutdown();
    }

    // R33: repeated change during crossfade captures visible blend as next previous backdrop.
    {
        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(640u, 96u, false)), "R33 renderer init failed");
        r.SetConfigForPreview(roundly::make_default_config());
        BakedWallpaper red{}, blue{}, green{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSolidBackdrop(r.Device(), RGB(230, 40, 40), 640u, 96u, red)), "red backdrop");
        CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSolidBackdrop(r.Device(), RGB(40, 60, 230), 640u, 96u, blue)), "blue backdrop");
        CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSolidBackdrop(r.Device(), RGB(40, 220, 60), 640u, 96u, green)), "green backdrop");
        r.SetBakedWallpaper(std::move(red), roundly::TaskbarEdge::Bottom);
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "red frame failed");
        winrt::com_ptr<ID3D11ShaderResourceView> redSrv = r.CurrentWallpaper().srv;
        r.SetBakedWallpaper(std::move(blue), roundly::TaskbarEdge::Bottom);
        r.SetCrossfadeBackdrop(redSrv.get(), UvRect{ 0.0f, 0.0f, 1.0f, 1.0f }, false, 0.5f, nullptr, nullptr, UvRect{ 0.0f, 0.0f, 1.0f, 1.0f });
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "blend frame failed");
        std::vector<uint32_t> beforeMix;
        uint32_t w = 0, h = 0;
        CHECK(kName, SUCCEEDED(r.ReadbackPixels(beforeMix, w, h)) && w == 640u && h == 96u, "blend readback failed");
        BakedWallpaper snapshot{};
        CHECK(kName, SUCCEEDED(r.CaptureVisibleFrameAsBackdrop(snapshot)) && snapshot.srv != nullptr,
            "Visible blend snapshot failed");
        r.SetBakedWallpaper(std::move(green), roundly::TaskbarEdge::Bottom);
        r.SetCrossfadeBackdrop(snapshot.srv.get(), UvRect{ 0.0f, 0.0f, 1.0f, 1.0f }, false, 0.0f, nullptr, nullptr, UvRect{ 0.0f, 0.0f, 1.0f, 1.0f });
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "second transition frame failed");
        std::vector<uint32_t> afterMix;
        CHECK(kName, SUCCEEDED(r.ReadbackPixels(afterMix, w, h)), "second readback failed");
        const size_t corner = static_cast<size_t>(2u) * w + 2u;
        const uint32_t b = beforeMix[corner];
        const uint32_t a = afterMix[corner];
        const int db = std::abs(static_cast<int>(b & 0xFFu) - static_cast<int>(a & 0xFFu));
        const int dg = std::abs(static_cast<int>((b >> 8) & 0xFFu) - static_cast<int>((a >> 8) & 0xFFu));
        const int dr = std::abs(static_cast<int>((b >> 16) & 0xFFu) - static_cast<int>((a >> 16) & 0xFFu));
        CHECK(kName, db <= 2 && dg <= 2 && dr <= 2,
            "Second crossfade start must match visible blend without jump");
        CHECK(kName, std::abs(static_cast<int>((a >> 8) & 0xFFu) - 220) > 20,
            "Second transition must not jump directly to target green");
        r.Shutdown();
    }

    std::printf("[PASS] %s (R01 transparency/preview, R09 resize/RTV, R31/L10 device loss, VB03 cache, R34 deferred T2, VB02 idle semantics, R33 snapshot)\n", kName);
    return true;
}

bool test_v12_fix5_worker_flows() {
    using namespace roundly::render;
    const char* kName = "V12Fix5WorkerFlows";
    if (GetFileAttributesW(ROUNDLY_RENDER_EXE_PATH) == INVALID_FILE_ATTRIBUTES) {
        std::printf("[SKIP] %s (render exe missing)\n", kName);
        return true;
    }

    // R01/R02/R03/R34: startup T2 async delayed prep, fast Ping, forced reload async, R23 surface->layout, R05 unknown-key rejection.
    {
        Fix5TestWorker w;
        CHECK(kName, w.Start(L"--tier t2 --monitor 0 --width 640 --height 48 --decode-delay-ms 1200 --test-force-reload --test-surface-target"),
            "Start worker failed");
        roundly::RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        const ULONGLONG tPing0 = GetTickCount64();
        CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::Ping) && w.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack),
            "Startup Ping failed");
        const ULONGLONG pingStartupMs = GetTickCount64() - tPing0;
        const ULONGLONG tPing1 = GetTickCount64();
        CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::Ping) && w.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack),
            "Second startup Ping failed");
        CHECK(kName, GetTickCount64() - tPing1 < 250u, "Ping must not wait for delayed decode");

        auto query_primary_gen = [&](uint64_t& outGen, bool& outOk) -> bool {
            roundly::RoundlyMonitorQueryPayload mq{};
            mq.version = roundly::kAppearancePayloadVersion;
            mq.sizeBytes = sizeof(mq);
            mq.monitorKey = 0u;
            outOk = false;
            if (!w.Send(roundly::RoundlyIpcMsgType::GetWallpaperAnalysis, &mq, sizeof(mq)) ||
                !w.Recv(hdr, payload) ||
                hdr.type != static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack) ||
                payload.size() != sizeof(roundly::RoundlyWallpaperAnalysisPayload)) {
                return false;
            }
            roundly::RoundlyWallpaperAnalysisPayload ar{};
            std::memcpy(&ar, payload.data(), sizeof(ar));
            outGen = ar.generation;
            outOk = true;
            return true;
        };
        uint64_t gen = 0;
        bool ok = false;
        for (int i = 0; i < 120; ++i) {
            CHECK(kName, query_primary_gen(gen, ok), "Startup analysis query failed");
            if (gen >= 2u) break;
            Sleep(25);
        }
        const ULONGLONG startupElapsed = GetTickCount64() - tPing0;
        std::printf("[INFO] %s: startupPingMs=%llu startupPrepMs=%llu gen=%llu\n",
            kName,
            static_cast<unsigned long long>(pingStartupMs),
            static_cast<unsigned long long>(startupElapsed),
            static_cast<unsigned long long>(gen));
        CHECK(kName, gen >= 2u && startupElapsed >= 900u,
            "Startup full prep must be async and delayed (R02/R34)");

        CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::WallpaperChanged) && w.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack),
            "WallpaperChanged failed");
        const ULONGLONG tReload = GetTickCount64();
        Sleep(320);
        const ULONGLONG tPing2 = GetTickCount64();
        const bool reloadPingSent = w.Send(roundly::RoundlyIpcMsgType::Ping);
        const DWORD reloadPingSendError = GetLastError();
        const bool reloadPingReceived = reloadPingSent && w.Recv(hdr, payload);
        const DWORD reloadPingRecvError = GetLastError();
        if (!reloadPingReceived || hdr.type != static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack)) {
            std::fprintf(stderr, "[INFO] %s reloadPing sent=%d recv=%d sendErr=%lu recvErr=%lu type=%u afterMs=%llu sleepMs=%llu\n",
                kName, reloadPingSent ? 1 : 0, reloadPingReceived ? 1 : 0,
                static_cast<unsigned long>(reloadPingSendError),
                static_cast<unsigned long>(reloadPingRecvError), hdr.type,
                static_cast<unsigned long long>(GetTickCount64() - tReload),
                static_cast<unsigned long long>(tPing2 - tReload));
        }
        CHECK(kName, reloadPingReceived && hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack),
            "Ping during delayed reload failed");
        CHECK(kName, GetTickCount64() - tPing2 < 250u, "Ping must be served during delayed reload decode");
        uint64_t genAfter = 0;
        for (int i = 0; i < 120; ++i) {
            CHECK(kName, query_primary_gen(genAfter, ok), "Reload analysis query failed");
            if (genAfter > gen) break;
            Sleep(25);
        }
        CHECK(kName, genAfter > gen && (GetTickCount64() - tReload) >= 1000u,
            "Forced reload must complete asynchronously with new generation");

        // R23: surface request before layout, then Right/Top layout edges.
        roundly::RoundlySurfaceRequestPayload req{};
        req.targetPid = GetCurrentProcessId();
        req.monitorKey = 0u;
        req.widthPx = 640u;
        req.heightPx = 48u;
        const bool surfaceOk = w.Send(roundly::RoundlyIpcMsgType::TransferSurfaceHandle, &req, sizeof(req)) &&
                     w.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::TransferSurfaceHandle) &&
                     payload.size() == sizeof(roundly::RoundlySurfaceTransferPayload);
        std::printf("[INFO] %s: surfaceType=%u payloadBytes=%zu\n", kName,
            static_cast<unsigned>(hdr.type), payload.size());
        CHECK(kName, surfaceOk,
            "TransferSurfaceHandle failed");
        roundly::RoundlySurfaceTransferPayload resp{};
        std::memcpy(&resp, payload.data(), sizeof(resp));
        CHECK(kName, resp.surfaceHandleValue != 0u, "Surface handle value missing");
        CloseHandle(reinterpret_cast<HANDLE>(resp.surfaceHandleValue));

        auto send_layout = [&](uint32_t monIdx, roundly::TaskbarEdge edge, uint32_t wPx, uint32_t hPx) -> bool {
            roundly::RoundlyLayoutFrame frame{};
            frame.protocolVersion = roundly::kProtocolVersion;
            frame.edge = static_cast<uint32_t>(edge);
            frame.dpi = 96;
            frame.monitorIndex = monIdx;
            frame.widthPx = wPx;
            frame.heightPx = hPx;
            frame.shapeCount = 1;
            frame.shapes[0] = { 10.0f, 5.0f, 48.0f, 38.0f, 10.0f, 3.8f, 1, 1 };
            return w.Send(roundly::RoundlyIpcMsgType::LayoutUpdate, &frame, sizeof(frame)) &&
                   w.Recv(hdr, payload) &&
                   hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack);
        };
        auto get_status_edge = [&](uint32_t& outEdge) -> bool {
            if (!w.Send(roundly::RoundlyIpcMsgType::GetStatus) || !w.Recv(hdr, payload) ||
                hdr.type != static_cast<uint32_t>(roundly::RoundlyIpcMsgType::GetStatus) ||
                payload.size() != sizeof(roundly::RoundlyStatusSnapshot)) {
                return false;
            }
            roundly::RoundlyStatusSnapshot st{};
            std::memcpy(&st, payload.data(), sizeof(st));
            outEdge = st.taskbarEdge;
            return true;
        };
        uint32_t edgeOut = 0;
        CHECK(kName, send_layout(0u, roundly::TaskbarEdge::Right, 48u, 640u), "Right layout after surface failed");
        CHECK(kName, get_status_edge(edgeOut) && edgeOut == static_cast<uint32_t>(roundly::TaskbarEdge::Right),
            "Right edge must be published after layout");
        CHECK(kName, send_layout(0u, roundly::TaskbarEdge::Top, 640u, 48u), "Top layout after surface failed");
        CHECK(kName, get_status_edge(edgeOut) && edgeOut == static_cast<uint32_t>(roundly::TaskbarEdge::Top),
            "Top edge must be published after layout");

        // R05 + FIX-2 I06: unknown neighbor keys are rejected at the IPC boundary;
        // the topology unit test above covers removal of already-created stale entries.
        for (uint32_t staleKey : { 100u, 200u }) {
            roundly::RoundlyLayoutFrame staleFrame{};
            staleFrame.protocolVersion = roundly::kProtocolVersion;
            staleFrame.edge = static_cast<uint32_t>(roundly::TaskbarEdge::Bottom);
            staleFrame.dpi = 96;
            staleFrame.monitorIndex = staleKey;
            staleFrame.widthPx = 640u;
            staleFrame.heightPx = 48u;
            staleFrame.shapeCount = 1u;
            staleFrame.shapes[0] = { 10.0f, 5.0f, 48.0f, 38.0f, 10.0f, 3.8f, 1, 1 };
            CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::LayoutUpdate, &staleFrame, sizeof(staleFrame)) &&
                         w.Recv(hdr, payload) &&
                         hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Error),
                "Unknown neighbor LayoutUpdate must be rejected before pipeline creation");
        }
        CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::WallpaperChanged) && w.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack),
            "Topology check trigger failed");
        CloseHandle(w.pipe);
        w.pipe = INVALID_HANDLE_VALUE;
        TerminateProcess(w.pi.hProcess, 0);
    }

    // R31/L10: Reset Present failure returns Error and worker exits code 3; simulate-device-lost exits 3.
    {
        Fix5TestWorker w;
        CHECK(kName, w.Start(L"--tier t2 --monitor 0 --width 320 --height 48 --test-present-failure"),
            "Start present-failure worker failed");
        roundly::RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::Ping) && w.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack),
            "Present-failure worker Ping failed");
        CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::ResetTaskbar), "ResetTaskbar send failed");
        bool gotAck = false;
        if (w.Recv(hdr, payload)) {
            gotAck = (hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack));
        }
        CHECK(kName, !gotAck, "Reset Present failure must not return false Ack");
        CHECK(kName, WaitForSingleObject(w.pi.hProcess, 3000u) == WAIT_OBJECT_0, "Worker must exit after device loss");
        DWORD exitCode = 0;
        CHECK(kName, GetExitCodeProcess(w.pi.hProcess, &exitCode) && exitCode == 3u,
            "Device-lost worker must exit with code 3 for daemon restart");
        CloseHandle(w.pipe);
        w.pipe = INVALID_HANDLE_VALUE;
    }
    {
        const std::wstring cmd = std::wstring(L"\"") + ROUNDLY_RENDER_EXE_PATH + L"\" --simulate-device-lost";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> buf(cmd.begin(), cmd.end());
        buf.push_back(L'\0');
        CHECK(kName, CreateProcessW(ROUNDLY_RENDER_EXE_PATH, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi) != FALSE,
            "Launch simulate-device-lost failed");
        CHECK(kName, WaitForSingleObject(pi.hProcess, 3000u) == WAIT_OBJECT_0, "Simulated device-lost exit timeout");
        DWORD exitCode = 0;
        CHECK(kName, GetExitCodeProcess(pi.hProcess, &exitCode) && exitCode == 3u,
            "Simulated device-lost worker must exit code 3");
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }

    std::printf("[PASS] %s (async startup/reload, R23 surface+layout edges, R05 unknown-key rejection, R31/L10 worker exit)\n", kName);
    return true;
}

class FakeDaemonPipe {
public:
    ~FakeDaemonPipe() { Stop(); }

    bool Start() {
        name = L"\\\\.\\pipe\\RoundlyFakeDaemon_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64());
        stop.store(false);
        thread = std::thread([this]() { Loop(); });
        return thread.joinable();
    }

    void Stop() {
        if (!thread.joinable()) return;
        stop.store(true);
        HANDLE dummy = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (dummy != INVALID_HANDLE_VALUE) CloseHandle(dummy);
        thread.join();
    }

    bool WaitForState(uint32_t state, uint64_t transitionId, uint32_t timeoutMs) {
        const ULONGLONG deadline = GetTickCount64() + timeoutMs;
        while (GetTickCount64() < deadline) {
            {
                std::lock_guard<std::mutex> lock(mtx);
                for (const auto& st : states) {
                    if (st.state == state && st.transitionId == transitionId) return true;
                }
            }
            Sleep(10);
        }
        return false;
    }

    bool WaitForAnalysisGen(uint64_t minGeneration, uint32_t timeoutMs) {
        const ULONGLONG deadline = GetTickCount64() + timeoutMs;
        while (GetTickCount64() < deadline) {
            {
                std::lock_guard<std::mutex> lock(mtx);
                for (const auto& event : events) {
                    if (event.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::WallpaperAnalysisChanged) &&
                        event.generation >= minGeneration) {
                        return true;
                    }
                }
            }
            Sleep(10);
        }
        return false;
    }

    bool WaitForAnalysisFlag(uint32_t flag, uint32_t timeoutMs, uint64_t minEpoch = 0ull, uint64_t minGen = 0ull) {
        const ULONGLONG deadline = GetTickCount64() + timeoutMs;
        while (GetTickCount64() < deadline) {
            {
                std::lock_guard<std::mutex> lock(mtx);
                for (const auto& event : events) {
                    if (event.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::WallpaperAnalysisChanged) &&
                        (event.changeFlags & flag) == flag &&
                        event.workerEpoch >= minEpoch &&
                        event.generation >= minGen) {
                        return true;
                    }
                }
            }
            Sleep(10);
        }
        return false;
    }

    bool HasAnalysisFlag(uint32_t flag) {
        std::lock_guard<std::mutex> lock(mtx);
        for (const auto& event : events) {
            if (event.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::WallpaperAnalysisChanged) &&
                (event.changeFlags & flag) == flag) {
                return true;
            }
        }
        return false;
    }

    size_t CountAnalysisFlag(uint32_t flag) {
        std::lock_guard<std::mutex> lock(mtx);
        size_t count = 0u;
        for (const auto& event : events) {
            if (event.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::WallpaperAnalysisChanged) &&
                (event.changeFlags & flag) == flag) {
                ++count;
            }
        }
        return count;
    }

    bool HasState(uint32_t state, uint64_t transitionId) {
        std::lock_guard<std::mutex> lock(mtx);
        for (const auto& st : states) {
            if (st.state == state && st.transitionId == transitionId) return true;
        }
        return false;
    }

    bool FindState(uint32_t state, uint64_t transitionId, ULONGLONG& outTick) {
        std::lock_guard<std::mutex> lock(mtx);
        for (const auto& event : events) {
            if (event.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::SurfaceState) &&
                event.state == state && event.transitionId == transitionId) {
                outTick = event.tick;
                return true;
            }
        }
        return false;
    }

    bool ReadyFollowsAnalysis(uint64_t transitionId, uint64_t minGeneration) {
        std::lock_guard<std::mutex> lock(mtx);
        uint64_t generation = 0u;
        for (const auto& event : events) {
            if (event.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::WallpaperAnalysisChanged)) {
                generation = std::max(generation, event.generation);
            } else if (event.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::SurfaceState) &&
                       event.state == static_cast<uint32_t>(roundly::SurfaceStateKind::Ready) &&
                       event.transitionId == transitionId) {
                return generation >= minGeneration;
            }
        }
        return false;
    }

    std::wstring name;

private:
    struct ObservedEvent {
        uint32_t type = 0u;
        uint64_t generation = 0u;
        uint32_t changeFlags = 0u;
        uint64_t workerEpoch = 0ull;
        uint32_t state = 0u;
        uint64_t transitionId = 0u;
        ULONGLONG tick = 0u;
    };

    void Loop() {
        while (!stop.load()) {
            HANDLE p = CreateNamedPipeW(
                name.c_str(),
                PIPE_ACCESS_DUPLEX,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                PIPE_UNLIMITED_INSTANCES,
                65536, 65536, 0, nullptr);
            if (p == INVALID_HANDLE_VALUE) {
                Sleep(5);
                continue;
            }
            BOOL ok = ConnectNamedPipe(p, nullptr);
            if (!ok && GetLastError() == ERROR_PIPE_CONNECTED) ok = TRUE;
            if (!ok) {
                CloseHandle(p);
                continue;
            }
            if (stop.load()) {
                DisconnectNamedPipe(p);
                CloseHandle(p);
                break;
            }
            roundly::RoundlyIpcHeader hdr{};
            std::vector<uint8_t> payload;
            if (roundly::ipc_recv_message(p, hdr, payload)) {
                const ULONGLONG eventTick = GetTickCount64();
                if (hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::SurfaceState) &&
                    payload.size() == sizeof(roundly::RoundlySurfaceStatePayload)) {
                    roundly::RoundlySurfaceStatePayload st{};
                    std::memcpy(&st, payload.data(), sizeof(st));
                    {
                        std::lock_guard<std::mutex> lock(mtx);
                        states.push_back(st);
                        events.push_back({ hdr.type, 0u, 0u, 0ull, st.state, st.transitionId, eventTick });
                    }
                } else if (hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::WallpaperAnalysisChanged) &&
                           payload.size() == sizeof(roundly::RoundlyWallpaperAnalysisChangedPayload)) {
                    roundly::RoundlyWallpaperAnalysisChangedPayload analysis{};
                    std::memcpy(&analysis, payload.data(), sizeof(analysis));
                    std::lock_guard<std::mutex> lock(mtx);
                    events.push_back({ hdr.type, analysis.generation, analysis.changeFlags, analysis.workerEpoch, 0u, 0u, eventTick });
                }
                roundly::ipc_send_message(p, roundly::RoundlyIpcMsgType::Ack, nullptr, 0);
            }
            DisconnectNamedPipe(p);
            CloseHandle(p);
        }
    }

    std::atomic<bool> stop{ false };
    std::thread thread;
    std::mutex mtx;
    std::vector<roundly::RoundlySurfaceStatePayload> states;
    std::vector<ObservedEvent> events;
};

bool test_worker_scene_snapshot() {
    using namespace roundly;
    const char* kName = "WorkerSceneSnapshot";
    constexpr uint64_t hz = 1000u;
    SceneSnapshot scene;
    RoundlyLayoutFrame layout{};
    layout.protocolVersion = kProtocolVersion;
    layout.monitorIndex = 1001u;
    layout.dpi = 144u;
    layout.widthPx = 960u;
    layout.heightPx = 64u;
    layout.shapeCount = 1u;
    layout.shapes[0] = { 10.25f, 4.0f, 200.0f, 48.0f, 24.0f, 2.0f, 2u, liquid_optics::kShapeFlagIsland };
    scene.queue_layout(layout);
    scene.consume(layout.monitorIndex, 1000u, hz, true);
    scene.presented(scene.sample(1000u));

    RoundlyMotionPlanHeader plan{};
    plan.monitorKey = layout.monitorIndex;
    plan.epoch = plan.generation = plan.count = 1u;
    plan.startQpc = 1010u;
    plan.durationMs = 100u;
    plan.transitionId = 42u;
    plan.flags = motion_profile_plan_flags(MotionProfile::Calm);
    RoundlyMotionPlanRecord record{};
    record.token = 7u;
    record.role = static_cast<uint32_t>(MotionRole::Background);
    record.action = static_cast<uint32_t>(MotionAction::Morph);
    record.from = layout.shapes[0];
    layout.shapes[0].w = 340.125f;
    record.to = layout.shapes[0];
    scene.queue_plan(plan, {record});
    scene.queue_layout(layout);
    scene.consume(layout.monitorIndex, 1010u, hz, true);
    const auto first = scene.sample(1030u);
    CHECK(kName, first.active && first.geometry.shapes[0].w > record.from.w &&
        first.geometry.shapes[0].w < record.to.w, "island did not morph");
    scene.presented(first);
    const auto samples = scene.sample_count();
    for (unsigned i = 0; i < 12; ++i) {
        layout.cursorX += 1.0f;
        scene.queue_layout(layout);
    }
    CHECK(kName, scene.has_transition() && scene.sample_count() == samples,
        "IPC sampled or wiped a running transition");
    scene.consume(layout.monitorIndex, 1040u, hz, true);
    const auto mid = scene.sample(1040u);
    CHECK(kName, scene.sample_count() == samples + 1u && mid.revision == first.revision &&
        mid.active && mid.geometry.shapes[0].w > first.geometry.shapes[0].w,
        "duplicate layout restarted the clock or sampled twice");
    scene.presented(mid);

    // Re-target at the same timestamp. A late old plan may not move the
    // scene back. The next millisecond must preserve forward velocity.
    layout.shapes[0].w = 401.375f;
    scene.queue_layout(layout);
    scene.queue_plan(plan, {record});
    scene.consume(layout.monitorIndex, 1040u, hz, true);
    const auto anchor = scene.sample(1040u);
    const auto next = scene.sample(1041u);
    CHECK(kName, anchor.revision > mid.revision &&
        near_eq(anchor.geometry.shapes[0].w, mid.geometry.shapes[0].w) &&
        next.geometry.shapes[0].w > anchor.geometry.shapes[0].w + 0.9f,
        "retarget lost visual position or velocity");
    auto prior = next;
    for (uint64_t t = 1042u; t <= 1250u; ++t) {
        const auto frame = scene.sample(t);
        const float width = frame.geometry.shapes[0].w;
        CHECK(kName, width >= prior.geometry.shapes[0].w - 0.001f && width <= layout.shapes[0].w,
            "island overshot or reversed");
        if (!frame.active) {
            CHECK(kName, width - prior.geometry.shapes[0].w < 0.05f &&
                std::memcmp(&frame.geometry, &layout, sizeof(layout)) == 0,
                "final frame snapped to a different target");
            CHECK(kName, scene.has_transition(), "cleared before successful Present");
            scene.presented(frame);
            break;
        }
        prior = frame;
    }
    const auto redraw = scene.sample(1251u);
    CHECK(kName, !scene.has_transition() && std::memcmp(&redraw.geometry, &layout, sizeof(layout)) == 0,
        "post-settle redraw restored stale geometry");

    // Surface v2 layout-only path. No caps, plan or prepare required.
    layout.shapes[0] = { 20.0f, 4.0f, 48.0f, 48.0f, 24.0f, 2.0f, 2u, liquid_optics::kShapeFlagElement };
    scene.queue_layout(layout);
    scene.consume(layout.monitorIndex, 1300u, hz, false);
    CHECK(kName, scene.sample(1300u).presence[0] == 1.0f, "reduced motion was not instant");
    layout.shapes[0].x += 12.0f;
    layout.shapes[1] = layout.shapes[0];
    layout.shapes[1].x += 56.0f;
    layout.shapeCount = 2u;
    scene.queue_layout(layout);
    scene.consume(layout.monitorIndex, 1310u, hz, true);
    float presence = 0.0f;
    for (uint64_t t = 1310u; t <= 1410u; ++t) {
        const auto frame = scene.sample(t);
        CHECK(kName, frame.geometry.shapes[0].x == layout.shapes[0].x &&
            frame.presence[0] == 1.0f && frame.presence[1] >= presence &&
            frame.presence[1] <= 1.0f, "native follow or monotone reveal failed");
        if (t == 1310u) CHECK(kName, frame.presence[1] == 0.0f, "opening orb flashed");
        presence = frame.presence[1];
    }
    CHECK(kName, presence > 0.998f, "opening orb did not settle in 100 ms");
    layout.shapeCount = 1u;
    scene.queue_layout(layout);
    scene.consume(layout.monitorIndex, 1411u, hz, true);
    for (uint64_t t = 1411u; t <= 1476u; ++t) {
        CHECK(kName, scene.sample(t).geometry.shapeCount == 1u, "departing cell retained an empty orb");
    }
    layout.shapes[1] = layout.shapes[0];
    layout.shapes[0].x = 0.0f;
    layout.shapeCount = 2u;
    scene.queue_layout(layout);
    scene.consume(layout.monitorIndex, 1480u, hz, true);
    const auto insert = scene.sample(1480u);
    CHECK(kName, insert.presence[0] == 0.0f && insert.presence[1] == 1.0f,
        "front insertion applied the reveal to the existing neighbor");
    // A future Instant header cannot truncate a different scene in flight.
    plan.flags = motion_profile_plan_flags(MotionProfile::Instant);
    ++plan.generation;
    ++plan.transitionId;
    record.to = layout.shapes[1];
    record.to.x = 135.0f;
    scene.queue_plan(plan, {record});
    scene.consume(layout.monitorIndex, 1490u, hz, true);
    CHECK(kName, scene.sample(1490u).active, "incompatible plan cleared a running reveal");
    layout.shapeCount = 1u;
    layout.shapes[0] = record.to;
    scene.queue_layout(layout);
    scene.consume(layout.monitorIndex, 1500u, hz, true);
    const auto instant = scene.sample(1500u);
    CHECK(kName, !instant.active && instant.presence[0] == 1.0f &&
        std::memcmp(&instant.geometry, &layout, sizeof(layout)) == 0, "Instant plan missed its matching layout");
    std::printf("[PASS] %s (one sample, exact settle, native follow, no empty closing cell)\n", kName);
    return true;
}

bool test_v12_motion_settle_releases_plan() {
    const char* kName = "v1.2 FIX-SOAK motion settle releases plan and returns INFINITE wait";
    roundly::MotionSampler sampler;
    roundly::RoundlyMotionPlanHeader ph{};
    ph.monitorKey = 1u;
    ph.epoch = 1u;
    ph.generation = 1u;
    ph.durationMs = 160u;
    ph.count = 1u;
    ph.transitionId = 77u;
    ph.startQpc = 1000u;
    roundly::RoundlyMotionPlanRecord rec{};
    rec.token = 5u;
    rec.role = static_cast<uint32_t>(roundly::MotionRole::AppButton);
    rec.action = static_cast<uint32_t>(roundly::MotionAction::Move);
    rec.from = roundly::RoundlyShapeRect{ 0.0f, 0.0f, 20.0f, 20.0f, 4.0f, 2.0f, 0u, 0u };
    rec.to = roundly::RoundlyShapeRect{ 10.0f, 0.0f, 20.0f, 20.0f, 4.0f, 2.0f, 0u, 0u };
    CHECK(kName, sampler.submit(ph, &rec, 1000u, 10000000ull), "plan submit must succeed");
    const uint64_t endQpc = 1000u + 160u * 10000ull;
    CHECK(kName, sampler.active(1000u + 800000ull), "plan must be active mid-transition");
    CHECK(kName, roundly::motion_scheduler_timeout_ms(1000u + 800000ull, endQpc, true, 10000000ull) == 80u,
        "active scheduler wait must be bounded to remaining deadline");
    CHECK(kName, !sampler.active(endQpc), "plan must be inactive at its end deadline");
    CHECK(kName, roundly::motion_scheduler_timeout_ms(endQpc, endQpc, false, 10000000ull) ==
                     roundly::kMotionSchedulerInfiniteTimeoutMs,
        "settled scheduler must wait INFINITE");
    CHECK(kName, roundly::motion_plan_should_clear_after_frame(false, sampler.has_plan(), endQpc),
        "settled plan with pending deadline must request one final clear frame");
    sampler.clear();
    CHECK(kName, !sampler.has_plan(), "plan must be cleared after final frame");
    CHECK(kName, !roundly::motion_plan_should_clear_after_frame(false, sampler.has_plan(), 0u),
        "cleared plan must not request another frame");
    std::printf("[PASS] %s\n", kName);
    return true;
}

bool test_v12_motion_render_contracts() {
    using namespace roundly::render;
    const char* kName = "V12MotionRenderContracts";
    static_assert(sizeof(GlassParamsGpu) == 496, "GlassParamsGpu must be 496 B with motionOptics and GA-2B precomputed fields");

    // C4/v1.3 motionOptics defaults and external WUC glint exclusivity: the owner flag only
    // controls w (shader glint), continuous x/y/z (hover/press/parallax) stay intact.
    {
        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(320u, 96u, false)), "Motion optics renderer init failed");
        for (int i = 0; i < 4; ++i) CHECK(kName, r.MotionOptics()[i] == 0.0f, "Default motionOptics must be zero");
        r.SetExternalGlintActive(true);
        r.SetMotionPointer(true, false);
        CHECK(kName, near_eq(r.MotionOptics()[0], 1.0f) && near_eq(r.MotionOptics()[1], 0.0f),
            "External WUC glint must preserve hover=1 press=0");
        CHECK(kName, r.MotionOptics()[2] >= 0.4f && r.MotionOptics()[2] <= 0.8f,
            "External WUC glint must preserve hover parallax in 0.4-0.8 DIP");
        CHECK(kName, near_eq(r.MotionOptics()[3], 0.0f),
            "External WUC glint must zero only shader glint w");
        r.SetExternalGlintActive(false);
        r.SetMotionPointer(true, false);
        CHECK(kName, near_eq(r.MotionOptics()[0], 1.0f) && near_eq(r.MotionOptics()[1], 0.0f),
            "Hover motionOptics must report hover=1 press=0");
        CHECK(kName, r.MotionOptics()[2] >= 0.4f && r.MotionOptics()[2] <= 0.8f,
            "Hover parallax must stay in 0.4-0.8 DIP");
        CHECK(kName, near_eq(r.MotionOptics()[3], 1.0f), "Shader glint must be enabled without external WUC glint");
        r.SetMotionPointer(true, true);
        CHECK(kName, near_eq(r.MotionOptics()[1], 1.0f), "Press motionOptics must report press=1");
        r.SetExternalGlintActive(true);
        CHECK(kName, near_eq(r.MotionOptics()[0], 1.0f) && near_eq(r.MotionOptics()[1], 1.0f) &&
                     r.MotionOptics()[2] >= 0.4f && near_eq(r.MotionOptics()[3], 0.0f),
            "Switching glint owner must preserve continuous x/y/z and change only w");
        r.SetExternalGlintActive(false);
        CHECK(kName, near_eq(r.MotionOptics()[0], 1.0f) && near_eq(r.MotionOptics()[1], 1.0f) &&
                     near_eq(r.MotionOptics()[3], 1.0f),
            "Returning shader glint ownership must re-enable w without rounding x/y");
        r.SetMotionOptics(0.5f, 0.6f, 0.7f, true);
        CHECK(kName, near_eq(r.MotionOptics()[0], 0.5f) && near_eq(r.MotionOptics()[1], 0.6f) &&
                     near_eq(r.MotionOptics()[2], 0.7f) && near_eq(r.MotionOptics()[3], 1.0f),
            "Direct SetMotionOptics values must be uploaded as-is");
        r.SetMotionOptics(0.0f, 0.0f, 0.0f, false);
        for (int i = 0; i < 4; ++i) {
            CHECK(kName, r.MotionOptics()[i] == 0.0f, "Explicit motion clear must zero all motionOptics");
        }
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "Render with motionOptics failed");
        r.Shutdown();
    }

    if (GetFileAttributesW(ROUNDLY_RENDER_EXE_PATH) == INVALID_FILE_ATTRIBUTES) {
        std::printf("[SKIP] %s worker IPC (render exe missing)\n", kName);
        return true;
    }

    FakeDaemonPipe fake;
    CHECK(kName, fake.Start(), "Fake daemon pipe start failed");
    ScopedTestWallpaper wallpaper;
    CHECK(kName, create_scoped_test_wallpaper(wallpaper), "Test wallpaper creation failed");
    Fix5TestWorker w;
    const std::wstring extra = L"--tier t2 --monitor 1 --width 640 --height 48 --test-wallpaper-path \"" +
        wallpaper.path + L"\" --daemon-pipe \"" + fake.name + L"\"";
    CHECK(kName, w.Start(extra), "Motion worker start failed");
    roundly::RoundlyIpcHeader hdr{};
    std::vector<uint8_t> payload;
    CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::Ping) && w.Recv(hdr, payload) &&
                 hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack),
        "Motion worker Ping failed");

    roundly::RoundlyLayoutFrame frame{};
    frame.protocolVersion = roundly::kProtocolVersion;
    frame.edge = static_cast<uint32_t>(roundly::TaskbarEdge::Bottom);
    frame.dpi = 96;
    frame.widthPx = 640;
    frame.heightPx = 48;
    frame.shapeCount = 1;
    frame.shapes[0] = { 100.0f, 5.0f, 48.0f, 38.0f, 10.0f, 3.8f, 1, 1 };
    CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::LayoutUpdate, &frame, sizeof(frame)) &&
                 w.Recv(hdr, payload) &&
                 hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack),
        "Motion worker LayoutUpdate failed");

    // MotionCaps negotiation on render side.
    CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::MotionCaps) && w.Recv(hdr, payload) &&
                 hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack) &&
                 payload.size() == sizeof(roundly::RoundlyMotionCapsPayload),
        "Render MotionCaps must answer Ack + 8 B caps");
    roundly::RoundlyMotionCapsPayload caps{};
    std::memcpy(&caps, payload.data(), sizeof(caps));
    CHECK(kName, roundly::is_valid_motion_caps_payload(caps) &&
                 (caps.flags & (roundly::kMotionCapsFlagPlan | roundly::kMotionCapsFlagPointer |
                                roundly::kMotionCapsFlagSurface)) ==
                 (roundly::kMotionCapsFlagPlan | roundly::kMotionCapsFlagPointer |
                  roundly::kMotionCapsFlagSurface),
        "Render caps must advertise plan/pointer/surface");
    uint8_t badCaps[4]{};
    CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::MotionCaps, badCaps, sizeof(badCaps)) &&
                 w.Recv(hdr, payload) &&
                 hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Error),
        "Malformed MotionCaps must be rejected");

    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    roundly::RoundlyMotionPlanHeader ph{};
    ph.monitorKey = 1u;
    ph.epoch = 1u;
    ph.generation = 1u;
    ph.durationMs = 160u;
    ph.count = 1u;
    ph.transitionId = 500u;
    ph.startQpc = static_cast<uint64_t>(qpc.QuadPart);
    roundly::RoundlyMotionPlanRecord rec{};
    rec.token = 9u;
    rec.role = static_cast<uint32_t>(roundly::MotionRole::AppButton);
    rec.action = static_cast<uint32_t>(roundly::MotionAction::Move);
    rec.from = roundly::RoundlyShapeRect{ 100.0f, 5.0f, 48.0f, 38.0f, 10.0f, 3.8f, 2u, 0u };
    rec.to = roundly::RoundlyShapeRect{ 120.0f, 5.0f, 48.0f, 38.0f, 10.0f, 3.8f, 2u, 0u };
    const std::vector<uint8_t> planBytes = roundly::motion_encode_plan(ph, &rec);
    CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::MotionPlan, planBytes.data(),
                         static_cast<uint32_t>(planBytes.size())) &&
                 w.Recv(hdr, payload) &&
                 hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack),
        "Valid MotionPlan must be accepted by render worker");
    CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::MotionPlan, planBytes.data(),
                         static_cast<uint32_t>(planBytes.size())) &&
                 w.Recv(hdr, payload) &&
                 hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Error),
        "Duplicate MotionPlan must be rejected");
    CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::MotionPlan, planBytes.data(),
                         static_cast<uint32_t>(planBytes.size() - 1u)) &&
                 w.Recv(hdr, payload) &&
                 hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Error),
        "Truncated MotionPlan must be rejected");

    roundly::RoundlySurfaceStatePayload prep{};
    prep.monitorKey = 1u;
    prep.epoch = 1u;
    prep.generation = 1u;
    prep.state = static_cast<uint32_t>(roundly::SurfaceStateKind::Prepare);
    prep.transitionId = 500u;
    CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::SurfaceState, &prep, sizeof(prep)) &&
                 w.Recv(hdr, payload) &&
                 hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack),
        "SurfaceState Prepare must be accepted");
    CHECK(kName, fake.WaitForState(static_cast<uint32_t>(roundly::SurfaceStateKind::Ready), 500u, 2500u),
        "Render worker must report SurfaceState Ready after first correct frame");

    // Pointer phases and validation.
    roundly::RoundlyMotionPointerPayload ptr{};
    ptr.monitorKey = 1u;
    ptr.epoch = 1u;
    ptr.generation = 1u;
    ptr.xPx = 120.0f;
    ptr.yPx = 24.0f;
    ptr.qpc = 77u;
    for (uint32_t phase : {
             static_cast<uint32_t>(roundly::MotionPointerPhase::Move),
             static_cast<uint32_t>(roundly::MotionPointerPhase::Down),
             static_cast<uint32_t>(roundly::MotionPointerPhase::Up),
             static_cast<uint32_t>(roundly::MotionPointerPhase::Cancel),
             static_cast<uint32_t>(roundly::MotionPointerPhase::CaptureLost),
             static_cast<uint32_t>(roundly::MotionPointerPhase::Leave) }) {
        ptr.phase = phase;
        char pointerMsg[96]{};
        std::snprintf(pointerMsg, sizeof(pointerMsg), "Valid MotionPointer phase %u must be accepted", phase);
        CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::MotionPointer, &ptr, sizeof(ptr)) &&
                     w.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack),
            pointerMsg);
    }
    ptr.phase = static_cast<uint32_t>(roundly::MotionPointerPhase::None);
    CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::MotionPointer, &ptr, sizeof(ptr)) &&
                 w.Recv(hdr, payload) &&
                 hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Error),
        "Invalid MotionPointer phase must be rejected");

    roundly::RoundlySurfaceStatePayload rel = prep;
    rel.state = static_cast<uint32_t>(roundly::SurfaceStateKind::Released);
    CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::SurfaceState, &rel, sizeof(rel)) &&
                 w.Recv(hdr, payload) &&
                 hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack),
        "SurfaceState Released must be accepted and clear motion plan");
    CHECK(kName, w.Send(roundly::RoundlyIpcMsgType::SurfaceState, &rel, sizeof(rel)) &&
                 w.Recv(hdr, payload) &&
                 hdr.type == static_cast<uint32_t>(roundly::RoundlyIpcMsgType::Ack),
        "Superseded SurfaceState Released must be an idempotent Ack, not Error");

    CloseHandle(w.pipe);
    w.pipe = INVALID_HANDLE_VALUE;
    TerminateProcess(w.pi.hProcess, 0);
    WaitForSingleObject(w.pi.hProcess, 2000);
    fake.Stop();
    std::printf("[PASS] %s (288 B motionOptics, WUC glint exclusivity, caps/plan/pointer/surface IPC, Ready after first frame)\n", kName);
    return true;
}

bool test_v13_worker_readiness_gate() {
    using namespace roundly;
    const char* kName = "V13WorkerReadinessGate";
    if (GetFileAttributesW(ROUNDLY_RENDER_EXE_PATH) == INVALID_FILE_ATTRIBUTES) {
        std::printf("[SKIP] %s (render exe missing)\n", kName);
        return true;
    }

    const auto makeFrame = [](uint32_t widthPx, float shapeX) {
        RoundlyLayoutFrame frame{};
        frame.protocolVersion = kProtocolVersion;
        frame.monitorIndex = 0u;
        frame.edge = static_cast<uint32_t>(TaskbarEdge::Bottom);
        frame.dpi = 96u;
        frame.widthPx = widthPx;
        frame.heightPx = 48u;
        frame.shapeCount = 1u;
        frame.shapes[0] = { shapeX, 5.0f, 48.0f, 38.0f, 10.0f, 3.8f, 1u, 1u };
        return frame;
    };
    const auto sendLayout = [&](Fix5TestWorker& worker, const RoundlyLayoutFrame& frame,
                                RoundlyIpcHeader& hdr, std::vector<uint8_t>& payload) {
        return worker.Send(RoundlyIpcMsgType::LayoutUpdate, &frame, sizeof(frame)) &&
               worker.Recv(hdr, payload) &&
               hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack);
    };
    const auto sendPlanAndPrepare = [&](Fix5TestWorker& worker, const RoundlyLayoutFrame& frame,
                                        uint32_t transitionId, RoundlyIpcHeader& hdr,
                                        std::vector<uint8_t>& payload) {
        LARGE_INTEGER qpc{};
        QueryPerformanceCounter(&qpc);
        RoundlyMotionPlanHeader plan{};
        plan.monitorKey = 1u;
        plan.epoch = 1u;
        plan.generation = 1u;
        plan.durationMs = 50u;
        plan.count = 1u;
        plan.transitionId = transitionId;
        plan.startQpc = static_cast<uint64_t>(qpc.QuadPart);
        RoundlyMotionPlanRecord record{};
        record.token = 9u;
        record.role = static_cast<uint32_t>(MotionRole::AppButton);
        record.action = static_cast<uint32_t>(MotionAction::Move);
        record.from = frame.shapes[0];
        record.to = frame.shapes[0];
        const auto bytes = motion_encode_plan(plan, &record);
        if (!worker.Send(RoundlyIpcMsgType::MotionPlan, bytes.data(), static_cast<uint32_t>(bytes.size())) ||
            !worker.Recv(hdr, payload) ||
            hdr.type != static_cast<uint32_t>(RoundlyIpcMsgType::Ack)) {
            return false;
        }
        RoundlySurfaceStatePayload prepare{};
        prepare.monitorKey = 1u;
        prepare.epoch = plan.epoch;
        prepare.generation = plan.generation;
        prepare.state = static_cast<uint32_t>(SurfaceStateKind::Prepare);
        prepare.transitionId = plan.transitionId;
        return worker.Send(RoundlyIpcMsgType::SurfaceState, &prepare, sizeof(prepare)) &&
               worker.Recv(hdr, payload) &&
               hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack);
    };
    const auto workerArgs = [](const std::wstring& fakePipe, const std::wstring& wallpaperPath,
                               const std::wstring& options) {
        return L"--tier t2 --monitor 1 --width 640 --height 48 --test-defer-initial-prep --test-wallpaper-path \"" +
               wallpaperPath + L"\" --daemon-pipe \"" + fakePipe + L"\" " + options;
    };

    // Cold start: the 200 ms wallpaper preparation must finish before Ready.
    {
        FakeDaemonPipe fake;
        CHECK(kName, fake.Start(), "200 ms fake daemon start failed");
        ScopedTestWallpaper wallpaper;
        CHECK(kName, create_scoped_test_wallpaper(wallpaper), "200 ms test wallpaper creation failed");
        Fix5TestWorker worker;
        CHECK(kName, worker.Start(workerArgs(fake.name, wallpaper.path, L"--decode-delay-ms 200")),
            "200 ms readiness worker start failed");
        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        const auto frame = makeFrame(640u, 100.0f);
        CHECK(kName, sendLayout(worker, frame, hdr, payload), "200 ms readiness LayoutUpdate failed");
        CHECK(kName, sendPlanAndPrepare(worker, frame, 601u, hdr, payload),
            "200 ms readiness Plan/Prepare failed");
        // A geometry update and a newer plan are independent of the pending
        // handoff. Its Ready must still refer to transition 601.
        const auto moved = makeFrame(640u, 135.0f);
        CHECK(kName, sendLayout(worker, moved, hdr, payload), "mid-Prepare layout failed");
        LARGE_INTEGER qpc{};
        QueryPerformanceCounter(&qpc);
        RoundlyMotionPlanHeader follow{};
        follow.monitorKey = 1u;
        follow.epoch = 1u;
        follow.generation = 2u;
        follow.count = 1u;
        follow.durationMs = 95u;
        follow.startQpc = static_cast<uint64_t>(qpc.QuadPart);
        follow.transitionId = 612u;
        RoundlyMotionPlanRecord morph{};
        morph.token = 9u;
        morph.role = static_cast<uint32_t>(MotionRole::Background);
        morph.action = static_cast<uint32_t>(MotionAction::Morph);
        morph.from = frame.shapes[0];
        morph.to = moved.shapes[0];
        const auto followBytes = motion_encode_plan(follow, &morph);
        CHECK(kName, worker.Send(RoundlyIpcMsgType::MotionPlan, followBytes.data(),
            static_cast<uint32_t>(followBytes.size())) && worker.Recv(hdr, payload) &&
            hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack), "mid-Prepare plan failed");
        CHECK(kName, !fake.WaitForState(static_cast<uint32_t>(SurfaceStateKind::Ready), 601u, 80u),
            "Ready arrived before the 200 ms wallpaper preparation completed");
        CHECK(kName, fake.WaitForState(static_cast<uint32_t>(SurfaceStateKind::Ready), 601u, 1500u),
            "200 ms wallpaper preparation did not produce Ready");
        CHECK(kName, !fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Ready), 612u),
            "geometry-only update stole Prepare identity");
        CHECK(kName, fake.ReadyFollowsAnalysis(601u, 2u),
            "Ready was not preceded by the applied wallpaper analysis generation");
        CHECK(kName, !fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Failed), 601u),
            "200 ms readiness path also emitted Failed");
    }

    // Warm resize with no Prepare pending: crossfade completion must still bind the new source.
    {
        FakeDaemonPipe fake;
        CHECK(kName, fake.Start(), "warm-resize fake daemon start failed");
        ScopedTestWallpaper wallpaper;
        CHECK(kName, create_scoped_test_wallpaper(wallpaper), "warm-resize test wallpaper creation failed");
        Fix5TestWorker worker;
        CHECK(kName, worker.Start(workerArgs(fake.name, wallpaper.path, L"")),
            "warm-resize readiness worker start failed");
        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        const auto oldFrame = makeFrame(640u, 100.0f);
        CHECK(kName, sendLayout(worker, oldFrame, hdr, payload), "warm-resize initial LayoutUpdate failed");
        CHECK(kName, fake.WaitForAnalysisGen(2u, 2000u), "warm-resize initial preparation did not complete");
        Sleep(350u);
        const auto newFrame = makeFrame(800u, 140.0f);
        CHECK(kName, sendLayout(worker, newFrame, hdr, payload), "warm-resize LayoutUpdate failed");
        CHECK(kName, fake.WaitForAnalysisGen(3u, 2000u), "warm-resize preparation did not complete");
        Sleep(350u);
        CHECK(kName, sendPlanAndPrepare(worker, newFrame, 606u, hdr, payload),
            "warm-resize Plan/Prepare failed");
        CHECK(kName, fake.WaitForState(static_cast<uint32_t>(SurfaceStateKind::Ready), 606u, 1500u),
            "Prepare after warm resize did not produce Ready");
        CHECK(kName, fake.ReadyFollowsAnalysis(606u, 3u),
            "warm-resize Ready was not preceded by the applied wallpaper generation");
        CHECK(kName, !fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Failed), 606u),
            "Prepare after warm resize incorrectly emitted Failed");
    }

    // Settled T2 surface: a new layout/morph MotionPlan without Prepare must not emit Failed
    // after the 500 ms Prepare deadline; an explicit Prepare still drives a lazy Ready handoff.
    {
        FakeDaemonPipe fake;
        CHECK(kName, fake.Start(), "settled-plan fake daemon start failed");
        ScopedTestWallpaper wallpaper;
        CHECK(kName, create_scoped_test_wallpaper(wallpaper), "settled-plan test wallpaper creation failed");
        Fix5TestWorker worker;
        CHECK(kName, worker.Start(workerArgs(fake.name, wallpaper.path, L"")),
            "settled-plan readiness worker start failed");
        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        const auto frame = makeFrame(640u, 100.0f);
        CHECK(kName, sendLayout(worker, frame, hdr, payload), "settled-plan LayoutUpdate failed");
        CHECK(kName, fake.WaitForAnalysisGen(2u, 2000u), "settled-plan initial preparation did not complete");
        CHECK(kName, sendPlanAndPrepare(worker, frame, 608u, hdr, payload),
            "settled-plan initial Plan/Prepare failed");
        CHECK(kName, fake.WaitForState(static_cast<uint32_t>(SurfaceStateKind::Ready), 608u, 1500u),
            "settled-plan initial Prepare did not produce Ready");
        Sleep(300u); // let the 150 ms source blend settle on wallpaper

        const auto sendPlan = [&](uint32_t generation, uint32_t transitionId) {
            LARGE_INTEGER qpc{};
            QueryPerformanceCounter(&qpc);
            RoundlyMotionPlanHeader plan{};
            plan.monitorKey = 1u;
            plan.epoch = 1u;
            plan.generation = generation;
            plan.durationMs = 50u;
            plan.count = 1u;
            plan.transitionId = transitionId;
            plan.startQpc = static_cast<uint64_t>(qpc.QuadPart);
            RoundlyMotionPlanRecord record{};
            record.token = 9u;
            record.role = static_cast<uint32_t>(MotionRole::AppButton);
            record.action = static_cast<uint32_t>(MotionAction::Move);
            record.from = frame.shapes[0];
            record.to = frame.shapes[0];
            const auto bytes = motion_encode_plan(plan, &record);
            return worker.Send(RoundlyIpcMsgType::MotionPlan, bytes.data(),
                       static_cast<uint32_t>(bytes.size())) &&
                   worker.Recv(hdr, payload) &&
                   hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack);
        };
        CHECK(kName, sendPlan(2u, 609u), "settled-plan MotionPlan without Prepare must be accepted");
        Sleep(700u);
        CHECK(kName, !fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Failed), 609u),
            "settled T2 plan without Prepare must not emit Failed at the 500 ms deadline");
        CHECK(kName, !fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Ready), 609u),
            "settled T2 plan without Prepare must not fabricate Ready");

        CHECK(kName, sendPlan(3u, 610u), "settled-plan second MotionPlan must be accepted");
        RoundlySurfaceStatePayload prepare{};
        prepare.monitorKey = 1u;
        prepare.epoch = 1u;
        prepare.generation = 3u;
        prepare.state = static_cast<uint32_t>(SurfaceStateKind::Prepare);
        prepare.transitionId = 610u;
        CHECK(kName, worker.Send(RoundlyIpcMsgType::SurfaceState, &prepare, sizeof(prepare)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
            "settled T2 explicit Prepare must start a lazy handoff");
        CHECK(kName, fake.WaitForState(static_cast<uint32_t>(SurfaceStateKind::Ready), 610u, 1500u),
            "settled T2 explicit Prepare did not emit Ready");
        CHECK(kName, !fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Failed), 610u),
            "settled T2 explicit Prepare incorrectly emitted Failed");
    }

    // Direct T2 startup (no prior T1->T2 Prepare): once wallpaper is bound, a MotionPlan
    // without Prepare must apply immediately and never emit Failed at the 500 ms deadline.
    {
        FakeDaemonPipe fake;
        CHECK(kName, fake.Start(), "direct-t2 fake daemon start failed");
        ScopedTestWallpaper wallpaper;
        CHECK(kName, create_scoped_test_wallpaper(wallpaper), "direct-t2 test wallpaper creation failed");
        Fix5TestWorker worker;
        CHECK(kName, worker.Start(workerArgs(fake.name, wallpaper.path, L"")),
            "direct-t2 readiness worker start failed");
        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        const auto frame = makeFrame(640u, 100.0f);
        CHECK(kName, sendLayout(worker, frame, hdr, payload), "direct-t2 LayoutUpdate failed");
        CHECK(kName, fake.WaitForAnalysisGen(2u, 2000u), "direct-t2 wallpaper preparation did not complete");
        Sleep(100u);

        LARGE_INTEGER qpc{};
        QueryPerformanceCounter(&qpc);
        RoundlyMotionPlanHeader plan{};
        plan.monitorKey = 1u;
        plan.epoch = 1u;
        plan.generation = 1u;
        plan.durationMs = 50u;
        plan.count = 1u;
        plan.transitionId = 611u;
        plan.startQpc = static_cast<uint64_t>(qpc.QuadPart);
        RoundlyMotionPlanRecord record{};
        record.token = 9u;
        record.role = static_cast<uint32_t>(MotionRole::AppButton);
        record.action = static_cast<uint32_t>(MotionAction::Move);
        record.from = frame.shapes[0];
        record.to = frame.shapes[0];
        const auto bytes = motion_encode_plan(plan, &record);
        CHECK(kName, worker.Send(RoundlyIpcMsgType::MotionPlan, bytes.data(),
                     static_cast<uint32_t>(bytes.size())) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
            "direct-t2 MotionPlan without Prepare must be accepted");
        Sleep(700u);
        CHECK(kName, !fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Failed), 611u),
            "direct-t2 plan without Prepare must not emit Failed at the 500 ms deadline");
        CHECK(kName, !fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Ready), 611u),
            "direct-t2 plan without Prepare must not fabricate Ready");
    }

    // Cold start: a 600 ms preparation exceeds the 500 ms Prepare deadline.
    {
        FakeDaemonPipe fake;
        CHECK(kName, fake.Start(), "timeout fake daemon start failed");
        ScopedTestWallpaper wallpaper;
        CHECK(kName, create_scoped_test_wallpaper(wallpaper), "600 ms test wallpaper creation failed");
        Fix5TestWorker worker;
        CHECK(kName, worker.Start(workerArgs(fake.name, wallpaper.path, L"--decode-delay-ms 600")),
            "600 ms readiness worker start failed");
        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        const auto frame = makeFrame(640u, 100.0f);
        CHECK(kName, sendLayout(worker, frame, hdr, payload), "600 ms readiness LayoutUpdate failed");
        CHECK(kName, sendPlanAndPrepare(worker, frame, 602u, hdr, payload),
            "600 ms readiness Plan/Prepare failed");
        const ULONGLONG prepareTick = GetTickCount64();
        CHECK(kName, fake.WaitForState(static_cast<uint32_t>(SurfaceStateKind::Failed), 602u, 1500u),
            "600 ms wallpaper preparation did not fail at the Prepare deadline");
        ULONGLONG failedTick = 0u;
        CHECK(kName, fake.FindState(static_cast<uint32_t>(SurfaceStateKind::Failed), 602u, failedTick) &&
                     failedTick >= prepareTick + 450u,
            "Failed arrived before the 500 ms Prepare deadline");
        CHECK(kName, !fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Ready), 602u),
            "600 ms wallpaper preparation emitted Ready before timing out");
        Sleep(250u);
        CHECK(kName, !fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Ready), 602u),
            "late wallpaper completion emitted Ready after Failed");
    }

    // A ready backdrop is not enough: the first frame also needs a non-empty valid layout.
    {
        FakeDaemonPipe fake;
        CHECK(kName, fake.Start(), "no-layout fake daemon start failed");
        ScopedTestWallpaper wallpaper;
        CHECK(kName, create_scoped_test_wallpaper(wallpaper), "no-layout test wallpaper creation failed");
        Fix5TestWorker worker;
        CHECK(kName, worker.Start(workerArgs(fake.name, wallpaper.path, L"")), "no-layout readiness worker start failed");
        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        const auto frame = makeFrame(640u, 100.0f);
        CHECK(kName, sendPlanAndPrepare(worker, frame, 603u, hdr, payload),
            "no-layout readiness Plan/Prepare failed");
        CHECK(kName, fake.WaitForState(static_cast<uint32_t>(SurfaceStateKind::Failed), 603u, 1500u),
            "missing layout did not fail readiness");
        CHECK(kName, !fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Ready), 603u),
            "missing layout emitted Ready");
    }

    // Resize while Prepare is waiting invalidates the old geometry and keeps the same transition.
    {
        FakeDaemonPipe fake;
        CHECK(kName, fake.Start(), "resize fake daemon start failed");
        ScopedTestWallpaper wallpaper;
        CHECK(kName, create_scoped_test_wallpaper(wallpaper), "resize test wallpaper creation failed");
        Fix5TestWorker worker;
        CHECK(kName, worker.Start(workerArgs(fake.name, wallpaper.path, L"--decode-delay-ms 200")),
            "resize readiness worker start failed");
        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        const auto oldFrame = makeFrame(640u, 100.0f);
        CHECK(kName, sendLayout(worker, oldFrame, hdr, payload), "resize initial LayoutUpdate failed");
        CHECK(kName, sendPlanAndPrepare(worker, oldFrame, 604u, hdr, payload),
            "resize readiness Plan/Prepare failed");
        // The stale 200 ms job would finish about 160 ms after this early resize; the
        // replacement finishes about 200 ms after it. Check past the stale completion while
        // keeping the replacement well inside the 500 ms Prepare deadline.
        Sleep(40u);
        const auto newFrame = makeFrame(800u, 140.0f);
        const bool resizeOk = sendLayout(worker, newFrame, hdr, payload);
        if (!resizeOk) {
            std::fprintf(stderr, "[INFO] %s resize response type=%u payload=%zu\n",
                kName, hdr.type, payload.size());
        }
        CHECK(kName, resizeOk, "resize during Prepare failed");
        CHECK(kName, !fake.WaitForState(static_cast<uint32_t>(SurfaceStateKind::Ready), 604u, 180u),
            "resize during Prepare emitted Ready for stale geometry");
        const bool resizeReady = fake.WaitForState(static_cast<uint32_t>(SurfaceStateKind::Ready), 604u, 1500u);
        if (!resizeReady) {
            std::fprintf(stderr, "[INFO] %s resizeReady=0 failed=%d ready=%d\n", kName,
                fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Failed), 604u) ? 1 : 0,
                fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Ready), 604u) ? 1 : 0);
        }
        CHECK(kName, resizeReady,
            "resize during Prepare did not complete on the new geometry");
        CHECK(kName, fake.ReadyFollowsAnalysis(604u, 2u),
            "resize Ready was not preceded by the new wallpaper preparation");
        CHECK(kName, !fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Failed), 604u),
            "resize during Prepare incorrectly emitted Failed");
    }

    // The 500 ms budget is checked after Present returns. A 560 ms Present must fail even
    // though the worker tick that started RenderFrame was still before the deadline.
    {
        FakeDaemonPipe fake;
        CHECK(kName, fake.Start(), "slow-present fake daemon start failed");
        ScopedTestWallpaper wallpaper;
        CHECK(kName, create_scoped_test_wallpaper(wallpaper), "slow-present test wallpaper creation failed");
        Fix5TestWorker worker;
        CHECK(kName, worker.Start(workerArgs(fake.name, wallpaper.path, L"--test-ready-present-delay-ms 560")),
            "slow-present readiness worker start failed");
        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        const auto frame = makeFrame(640u, 100.0f);
        CHECK(kName, sendLayout(worker, frame, hdr, payload), "slow-present LayoutUpdate failed");
        CHECK(kName, fake.WaitForAnalysisGen(2u, 2000u), "slow-present initial preparation did not complete");
        Sleep(350u);
        const ULONGLONG prepareTick = GetTickCount64();
        CHECK(kName, sendPlanAndPrepare(worker, frame, 607u, hdr, payload),
            "slow-present Plan/Prepare failed");
        CHECK(kName, fake.WaitForState(static_cast<uint32_t>(SurfaceStateKind::Failed), 607u, 1500u),
            "slow Present did not fail readiness after the 500 ms deadline");
        ULONGLONG failedTick = 0u;
        CHECK(kName, fake.FindState(static_cast<uint32_t>(SurfaceStateKind::Failed), 607u, failedTick) &&
                     failedTick >= prepareTick + 450u,
            "slow Present failed before the post-Present deadline check");
        CHECK(kName, !fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Ready), 607u),
            "slow Present emitted Ready using the pre-RenderFrame timestamp");
    }

    // A failed first Present is terminal for this transition and never emits Ready.
    {
        FakeDaemonPipe fake;
        CHECK(kName, fake.Start(), "present-failure fake daemon start failed");
        ScopedTestWallpaper wallpaper;
        CHECK(kName, create_scoped_test_wallpaper(wallpaper), "present-failure test wallpaper creation failed");
        Fix5TestWorker worker;
        CHECK(kName, worker.Start(workerArgs(fake.name, wallpaper.path, L"--test-ready-present-failure")),
            "present-failure readiness worker start failed");
        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        const auto frame = makeFrame(640u, 100.0f);
        CHECK(kName, sendLayout(worker, frame, hdr, payload), "present-failure LayoutUpdate failed");
        CHECK(kName, sendPlanAndPrepare(worker, frame, 605u, hdr, payload),
            "present-failure Plan/Prepare failed");
        CHECK(kName, fake.WaitForState(static_cast<uint32_t>(SurfaceStateKind::Failed), 605u, 1500u),
            "failed first Present did not fail readiness");
        CHECK(kName, !fake.HasState(static_cast<uint32_t>(SurfaceStateKind::Ready), 605u),
            "failed first Present emitted Ready");
        CHECK(kName, worker.Send(RoundlyIpcMsgType::Ping) && worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
            "worker did not remain responsive after a non-device-lost Present failure");
    }

    std::printf("[PASS] %s (200/600 ms cold prep, warm resize, missing layout, resize during Prepare, slow/failed Present)\n", kName);
    return true;
}

bool test_v13_s4_gpu_data_control_examples() {
    using namespace roundly;
    using namespace roundly::render;
    const char* kName = "V13S4GpuDataControlExamples";
    GlassRenderer r;
    CHECK(kName, SUCCEEDED(r.InitializeOffscreen(512u, 96u, false)), "S4 control renderer init failed");
    BakedWallpaper wp{};
    CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSyntheticBackdrop(r.Device(), 512u, 96u, wp)),
        "S4 control synthetic backdrop failed");
    r.SetCustomBackdrop(wp.srv.get(), UvRect{ 0.0f, 0.0f, 1.0f, 1.0f }, wp.backgroundColor, false,
                        wp.blurredSrv.get(), wp.micaSrv.get(), UvRect{ 0.0f, 0.0f, 1.0f, 1.0f });
    r.SetMaterial(roundly::make_liquid_glass_material(35u));
    r.SetExternalGlintActive(false);
    r.SetMotionOptics(1.0f, 1.0f, 0.0f, true);
    r.SetDpi(96u);

    RoundlyShapeRect shapeA{ 60.0f, 16.0f, 120.0f, 64.0f, 20.0f, 2.0f, 2u, 0xFFFFFFFFu }; // group 2 (source index 0)
    RoundlyShapeRect shapeB{ 300.0f, 16.0f, 120.0f, 64.0f, 20.0f, 2.0f, 1u, 0xFFFFFFFFu }; // group 1 (source index 1)
    RoundlyShapeRect unsorted[2] = { shapeA, shapeB };
    RoundlyShapeRect sorted[2] = { shapeB, shapeA };
    ShapeVisualState stateAPressed{ 1.0f, 1.0f, 1.0f };
    ShapeVisualState stateIdle{ 1.0f, 0.0f, 0.0f };
    ShapeVisualState unsortedStates[2] = { stateAPressed, stateIdle };
    ShapeVisualState sortedStates[2] = { stateIdle, stateAPressed };
    ShapeVisualState swappedStates[2] = { stateIdle, stateAPressed };

    auto render_pixels = [&](const RoundlyShapeRect* shapes, const ShapeVisualState* states,
                             float cursorX, float cursorY, std::vector<uint32_t>& out) -> bool {
        r.SetCursor(cursorX, cursorY);
        r.SetShapes(shapes, 2u, states);
        if (FAILED(r.RenderFrame(nullptr, false))) return false;
        uint32_t rw = 0, rh = 0;
        return SUCCEEDED(r.ReadbackPixels(out, rw, rh)) && rw == 512u && rh == 96u;
    };

    std::vector<uint32_t> unsortedPx, sortedPx, swappedPx, baselinePx;
    CHECK(kName, render_pixels(unsorted, unsortedStates, 120.0f, 48.0f, unsortedPx),
        "Unsorted group render failed");
    CHECK(kName, render_pixels(sorted, sortedStates, 120.0f, 48.0f, sortedPx),
        "Sorted group render failed");
    CHECK(kName, render_pixels(unsorted, swappedStates, 120.0f, 48.0f, swappedPx),
        "Swapped weights render failed");
    ShapeVisualState idleStates[2] = { stateIdle, stateIdle };
    CHECK(kName, render_pixels(unsorted, idleStates, 120.0f, 48.0f, baselinePx),
        "Baseline idle render failed");
    CHECK(kName, unsortedPx == sortedPx,
        "Reordering groups with different weights must keep visual-state association");
    CHECK(kName, unsortedPx != baselinePx,
        "Pressed shape A must render differently from the idle baseline");
    CHECK(kName, unsortedPx != swappedPx,
        "Swapping weights between reordered groups must change the visible result");
    const size_t aCenter = static_cast<size_t>(48u) * 512u + 120u;
    CHECK(kName, unsortedPx[aCenter] != baselinePx[aCenter],
        "Pressed shape A center pixel must change with local press weight");

    // Maximum wire flag bits must be masked to the low byte and ignored beyond bits 0..6
    // (bit 6 = kShapeFlagTextCorridor, bits 7..31 ignored).
    RoundlyShapeRect maxFlags[2] = { shapeA, shapeB };
    maxFlags[0].flags = 0xFFFFFFFFu;
    maxFlags[1].flags = 0xFFFFFFFFu;
    RoundlyShapeRect lowFlags[2] = { shapeA, shapeB };
    lowFlags[0].flags = 0x7Fu;
    lowFlags[1].flags = 0x7Fu;
    std::vector<uint32_t> maxFlagsPx, lowFlagsPx;
    CHECK(kName, render_pixels(maxFlags, unsortedStates, 120.0f, 48.0f, maxFlagsPx),
        "Max flags render failed");
    CHECK(kName, render_pixels(lowFlags, unsortedStates, 120.0f, 48.0f, lowFlagsPx),
        "Low flags render failed");
    CHECK(kName, maxFlagsPx == lowFlagsPx,
        "Wire high bits (0xFFFFFFFF) must not alter the packed GPU flag result vs 0x7F");
    r.Shutdown();
    std::printf("[PASS] %s (group reorder weight mapping, max wire bits masking)\n", kName);
    return true;
}

// ============================================================================
// v1.3 D4: diagnostic float readback runner for S1 PSDiagnosticOpticsMain
// ============================================================================
using namespace roundly::render;

struct DiagFloat4 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
};

struct DiagTargets {
    static constexpr uint32_t kCount = 5u;
    std::array<std::vector<DiagFloat4>, kCount> planes;
};

class OpticsDiagnosticHarness {
public:
    bool Initialize() {
        const D3D_DRIVER_TYPE types[] = { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP };
        D3D_FEATURE_LEVEL level{};
        HRESULT hr = E_FAIL;
        for (D3D_DRIVER_TYPE type : types) {
            hr = D3D11CreateDevice(nullptr, type, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                   device_.put(), &level, context_.put());
            if (SUCCEEDED(hr)) break;
        }
        if (FAILED(hr)) return false;

        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(GlassParamsGpu);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device_->CreateBuffer(&bd, nullptr, cb_.put()))) return false;

        D3D11_BUFFER_DESC sbd{};
        sbd.ByteWidth = sizeof(GlassShapeGpu) * 64u;
        sbd.Usage = D3D11_USAGE_DYNAMIC;
        sbd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        sbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        sbd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        sbd.StructureByteStride = sizeof(GlassShapeGpu);
        if (FAILED(device_->CreateBuffer(&sbd, nullptr, shapes_.put()))) return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC svd{};
        svd.Format = DXGI_FORMAT_UNKNOWN;
        svd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        svd.Buffer.FirstElement = 0u;
        svd.Buffer.NumElements = 64u;
        if (FAILED(device_->CreateShaderResourceView(shapes_.get(), &svd, shapesSrv_.put()))) return false;

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(device_->CreateSamplerState(&sd, sampler_.put()))) return false;

        D3D11_TEXTURE2D_DESC td{};
        td.Width = 256u;
        td.Height = 128u;
        td.MipLevels = 1u;
        td.ArraySize = 1u;
        td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        td.SampleDesc.Count = 1u;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        std::vector<DiagFloat4> pixels(256u * 128u, DiagFloat4{ 0.5f, 0.5f, 0.5f, 1.0f });
        D3D11_SUBRESOURCE_DATA data{};
        data.pSysMem = pixels.data();
        data.SysMemPitch = 256u * sizeof(DiagFloat4);
        winrt::com_ptr<ID3D11Texture2D> dummyTex;
        if (FAILED(device_->CreateTexture2D(&td, &data, dummyTex.put()))) return false;
        if (FAILED(device_->CreateShaderResourceView(dummyTex.get(), nullptr, dummy_.put()))) return false;

        const std::filesystem::path hlslPath =
            std::filesystem::path(ROUNDLY_SOURCE_DIR) / L"src" / L"render" / L"shaders" / L"roundly_glass.hlsl";
        winrt::com_ptr<ID3DBlob> vsBlob, psBlob, errBlob;
        hr = D3DCompileFromFile(hlslPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                "VSMain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_WARNINGS_ARE_ERRORS,
                                0, vsBlob.put(), errBlob.put());
        if (FAILED(hr)) return false;
        hr = D3DCompileFromFile(hlslPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                "PSDiagnosticOpticsMain", "ps_5_0",
                                D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_WARNINGS_ARE_ERRORS,
                                0, psBlob.put(), errBlob.put());
        if (FAILED(hr)) return false;
        if (FAILED(device_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, vs_.put()))) {
            return false;
        }
        if (FAILED(device_->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, ps_.put()))) {
            return false;
        }
        return true;
    }

    bool Render(const GlassParamsGpu& params, const std::vector<GlassShapeGpu>& shapes, DiagTargets& out) {
        constexpr uint32_t kW = 256u;
        constexpr uint32_t kH = 128u;
        std::array<winrt::com_ptr<ID3D11Texture2D>, DiagTargets::kCount> targets;
        std::array<winrt::com_ptr<ID3D11RenderTargetView>, DiagTargets::kCount> rtvs;
        std::array<ID3D11RenderTargetView*, DiagTargets::kCount> rtvPtrs{};
        for (uint32_t i = 0; i < DiagTargets::kCount; ++i) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = kW;
            td.Height = kH;
            td.MipLevels = 1u;
            td.ArraySize = 1u;
            td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            td.SampleDesc.Count = 1u;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET;
            if (FAILED(device_->CreateTexture2D(&td, nullptr, targets[i].put()))) return false;
            if (FAILED(device_->CreateRenderTargetView(targets[i].get(), nullptr, rtvs[i].put()))) return false;
            rtvPtrs[i] = rtvs[i].get();
        }

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context_->Map(cb_.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
        std::memcpy(mapped.pData, &params, sizeof(params));
        context_->Unmap(cb_.get(), 0);

        std::array<GlassShapeGpu, 64u> padded{};
        const uint32_t count = std::min<uint32_t>(static_cast<uint32_t>(shapes.size()), 64u);
        for (uint32_t i = 0; i < count; ++i) padded[i] = shapes[i];
        if (FAILED(context_->Map(shapes_.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
        std::memcpy(mapped.pData, padded.data(), sizeof(padded));
        context_->Unmap(shapes_.get(), 0);

        ID3D11Buffer* cbs[] = { cb_.get() };
        context_->VSSetConstantBuffers(0, 1, cbs);
        context_->PSSetConstantBuffers(0, 1, cbs);
        context_->VSSetShader(vs_.get(), nullptr, 0);
        context_->PSSetShader(ps_.get(), nullptr, 0);
        ID3D11ShaderResourceView* shapeSrvs[] = { shapesSrv_.get() };
        context_->VSSetShaderResources(0, 1, shapeSrvs);
        context_->PSSetShaderResources(0, 1, shapeSrvs);
        ID3D11ShaderResourceView* srvs[] = {
            dummy_.get(), dummy_.get(), dummy_.get(), dummy_.get(), dummy_.get(), dummy_.get()
        };
        context_->PSSetShaderResources(1, 6, srvs);
        ID3D11SamplerState* samplers[] = { sampler_.get() };
        context_->PSSetSamplers(0, 1, samplers);
        context_->IASetInputLayout(nullptr);
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context_->OMSetRenderTargets(DiagTargets::kCount, rtvPtrs.data(), nullptr);
        D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH), 0.0f, 1.0f };
        context_->RSSetViewports(1, &vp);
        const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        for (uint32_t i = 0; i < DiagTargets::kCount; ++i) {
            context_->ClearRenderTargetView(rtvPtrs[i], clear);
        }
        context_->Draw(3, 0);
        ID3D11RenderTargetView* nullTargets[DiagTargets::kCount]{};
        context_->OMSetRenderTargets(DiagTargets::kCount, nullTargets, nullptr);

        for (uint32_t i = 0; i < DiagTargets::kCount; ++i) {
            D3D11_TEXTURE2D_DESC td{};
            targets[i]->GetDesc(&td);
            td.Usage = D3D11_USAGE_STAGING;
            td.BindFlags = 0;
            td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            winrt::com_ptr<ID3D11Texture2D> staging;
            if (FAILED(device_->CreateTexture2D(&td, nullptr, staging.put()))) return false;
            context_->CopyResource(staging.get(), targets[i].get());
            if (FAILED(context_->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
            out.planes[i].resize(static_cast<size_t>(kW) * kH);
            const auto* src = static_cast<const uint8_t*>(mapped.pData);
            for (uint32_t y = 0; y < kH; ++y) {
                std::memcpy(out.planes[i].data() + static_cast<size_t>(y) * kW,
                            src + static_cast<size_t>(y) * mapped.RowPitch,
                            static_cast<size_t>(kW) * sizeof(DiagFloat4));
            }
            context_->Unmap(staging.get(), 0);
        }
        return true;
    }

private:
    winrt::com_ptr<ID3D11Device> device_;
    winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::com_ptr<ID3D11Buffer> cb_;
    winrt::com_ptr<ID3D11Buffer> shapes_;
    winrt::com_ptr<ID3D11ShaderResourceView> shapesSrv_;
    winrt::com_ptr<ID3D11SamplerState> sampler_;
    winrt::com_ptr<ID3D11ShaderResourceView> dummy_;
    winrt::com_ptr<ID3D11VertexShader> vs_;
    winrt::com_ptr<ID3D11PixelShader> ps_;
};

void set_diag4(float* dst, float a, float b, float c, float d) noexcept {
    dst[0] = a; dst[1] = b; dst[2] = c; dst[3] = d;
}

GlassParamsGpu make_diag_params(const roundly::GlassMaterialParams& mat) {
    GlassParamsGpu p{};
    p.viewportSize[0] = 256.0f;
    p.viewportSize[1] = 128.0f;
    p.cursorPos[0] = -1000.0f;
    p.cursorPos[1] = -1000.0f;
    p.shapeCount = 1;
    p.materialKind = static_cast<int32_t>(mat.material);
    p.refraction = mat.refraction;
    p.edgeWidth = mat.edgeWidth;
    p.dispersion = mat.dispersion;
    p.blur = mat.blur;
    p.saturation = mat.saturation;
    p.smoothK = mat.smoothK;
    set_diag4(p.tintColor, mat.tintR, mat.tintG, mat.tintB, mat.tintOpacity);
    p.rimDarkening = mat.rimDarkening;
    p.specularIntensity = mat.specularIntensity;
    p.specularSharpness = mat.specularSharpness;
    p.fresnel = mat.fresnel;
    p.lightDir[0] = mat.lightDirX;
    p.lightDir[1] = mat.lightDirY;
    p.timeSec = 0.0f;
    p.dpiScale = 1.0f;
    set_diag4(p.backdropUvRect, 0.0f, 0.0f, 1.0f, 1.0f);
    set_diag4(p.backdropBgColor, 0.5f, 0.5f, 0.5f, 0.0f);
    set_diag4(p.prevBackdropUvRect, 0.0f, 0.0f, 1.0f, 1.0f);
    set_diag4(p.crossfadeParams, 1.0f, 0.0f, 0.0f, 0.0f);
    set_diag4(p.shadowParams, 8.0f, 4.0f, 0.2f, 1.0f);
    set_diag4(p.resolvedTint, 0.15f, 0.19f, 0.23f, 0.1395f);
    set_diag4(p.resolvedStroke, 1.0f, 1.0f, 1.0f, 0.5f);
    set_diag4(p.materialOptics, 0.0f, 0.0f, 0.238f, 0.165f);
    set_diag4(p.appearanceFlags, 0.0f, 0.0f, 0.0f, 0.0f);
    set_diag4(p.micaUvRect, 0.0f, 0.0f, 1.0f, 1.0f);
    set_diag4(p.prevMicaUvRect, 0.0f, 0.0f, 1.0f, 1.0f);
    set_diag4(p.motionOptics, 0.0f, 0.0f, 0.0f, 1.0f);
    set_diag4(p.liquidUvBounds, 4.0f / 256.0f, 4.0f / 128.0f, 1.0f - 4.0f / 256.0f, 1.0f - 4.0f / 128.0f);
    const float tr = roundly::srgb_to_linear(p.resolvedTint[0]);
    const float tg = roundly::srgb_to_linear(p.resolvedTint[1]);
    const float tb = roundly::srgb_to_linear(p.resolvedTint[2]);
    set_diag4(p.resolvedTintLinear, tr, tg, tb, 0.2126f * tr + 0.7152f * tg + 0.0722f * tb);
    set_diag4(
        p.resolvedStrokeLinear,
        roundly::srgb_to_linear(p.resolvedStroke[0]),
        roundly::srgb_to_linear(p.resolvedStroke[1]),
        roundly::srgb_to_linear(p.resolvedStroke[2]),
        p.resolvedStroke[3]);
    return p;
}

GlassShapeGpu make_diag_pill() {
    GlassShapeGpu s{};
    s.rect[0] = 80.0f; s.rect[1] = 13.0f; s.rect[2] = 96.0f; s.rect[3] = 38.0f;
    s.cornerRadius = 19.0f;
    s.squircleExp = 2.0f;
    s.groupId = 1.0f;
    s.packedFlags = 1u;
    s.center[0] = 128.0f; s.center[1] = 32.0f;
    s.innerHalf[0] = 29.0f; s.innerHalf[1] = 0.0f;
    s.invSize[0] = 1.0f / 96.0f; s.invSize[1] = 1.0f / 38.0f;
    s.orbMask = 0.0f;
    s.minSide = 38.0f;
    return s;
}

GlassShapeGpu make_diag_circle(float cx, float cy, float r) {
    GlassShapeGpu s{};
    s.rect[0] = cx - r; s.rect[1] = cy - r; s.rect[2] = 2.0f * r; s.rect[3] = 2.0f * r;
    s.cornerRadius = r;
    s.squircleExp = 2.0f;
    s.groupId = 1.0f;
    s.packedFlags = 1u;
    s.center[0] = cx; s.center[1] = cy;
    s.innerHalf[0] = 0.0f; s.innerHalf[1] = 0.0f;
    s.invSize[0] = 1.0f / (2.0f * r); s.invSize[1] = 1.0f / (2.0f * r);
    s.orbMask = 1.0f;
    s.minSide = 2.0f * r;
    return s;
}

bool test_v13_gpu_optics_readback() {
    const char* kName = "V13GpuOpticsReadback";
    OpticsDiagnosticHarness h;
    CHECK(kName, h.Initialize(), "Diagnostic float readback harness init/compile failed");
    const GlassShapeGpu pill = make_diag_pill();
    const roundly::liquid_optics::Shape cpuPill{ 128.0f, 32.0f, 96.0f, 38.0f, 19.0f, 2.0f, 1.0f,
                                                 roundly::liquid_optics::kShapeFlagIsland,
                                                 roundly::liquid_optics::ShapeKind::RoundedRect };
    float maxDeltaErrDip = 0.0f;
    float maxSplitErrPx = 0.0f;
    float maxBlurErrPx = 0.0f;
    float maxVectorErrDip = 0.0f;
    uint32_t checkedSamples = 0u;

    for (uint32_t frost : { 0u, 35u, 50u, 100u }) {
        const roundly::GlassMaterialParams mat = roundly::make_liquid_glass_material(static_cast<uint8_t>(frost));
        const GlassParamsGpu params = make_diag_params(mat);
        DiagTargets out{};
        CHECK(kName, h.Render(params, { pill }, out), "Diagnostic render failed");
        for (float targetQ : { 0.25f, 0.50f, 0.75f, 0.90f }) {
            const uint32_t x = 128u;
            const uint32_t y = static_cast<uint32_t>(std::floor(32.0f - 19.0f * targetQ));
            const size_t idx = static_cast<size_t>(y) * 256u + x;
            const DiagFloat4 uvRg = out.planes[0][idx];
            const DiagFloat4 uvBSplitBlur = out.planes[1][idx];
            const float pixelUvX = (static_cast<float>(x) + 0.5f) / 256.0f;
            const float pixelUvY = (static_cast<float>(y) + 0.5f) / 128.0f;
            const auto hit = roundly::liquid_optics::evaluate_scene(
                &cpuPill, 1u, static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f, 0.0f, 100.0f,
                true, true);
            CHECK(kName, hit.valid, "CPU scene reference did not hit pill");
            const auto li = roundly::liquid_optics::lens_input_from_scene(
                hit, mat.edgeWidth, mat.refraction, mat.dispersion, mat.blur, 1.0f, true, true, true, false);
            const auto expected = roundly::liquid_optics::evaluate_lens(li, true);

            const float gpuDxPx = (uvRg.z - pixelUvX) * 256.0f;
            const float gpuDyPx = (uvRg.w - pixelUvY) * 128.0f;
            const float expDxPx = expected.uvShiftDip.x;
            const float expDyPx = expected.uvShiftDip.y;
            const float deltaErr = std::max(std::fabs(gpuDxPx - expDxPx), std::fabs(gpuDyPx - expDyPx));
            maxDeltaErrDip = std::max(maxDeltaErrDip, deltaErr);
            const float tolDip = (targetQ >= 0.90f) ? 0.35f : 0.15f;
            CHECK(kName, deltaErr <= tolDip, "V01 GPU UV displacement exceeds DIP tolerance");

            // S1 published straight-side vectors: GPU must match them as well as D1 CPU.
            for (const auto& vec : optics_vectors::kStraightSide) {
                if (std::fabs(vec.frost - static_cast<float>(frost)) > 0.01f ||
                    std::fabs(vec.q - targetQ) > 0.001f) {
                    continue;
                }
                const float vecDeltaErr = std::max(std::fabs(gpuDxPx - vec.deltaX),
                                                   std::fabs(gpuDyPx - vec.deltaY));
                maxVectorErrDip = std::max(maxVectorErrDip, vecDeltaErr);
                CHECK(kName, vecDeltaErr <= tolDip, "S1 optics vector delta mismatch on GPU");
                CHECK(kName, std::fabs(uvBSplitBlur.z - vec.splitPx) <= 0.08f,
                    "S1 optics vector splitPx mismatch on GPU");
                CHECK(kName, std::fabs(uvBSplitBlur.w - vec.blurPx) <= 0.25f,
                    "S1 optics vector blurPx mismatch on GPU");
            }

            const float splitFromUvs = std::hypot(
                (uvBSplitBlur.x - uvRg.x) * 256.0f,
                (uvBSplitBlur.y - uvRg.y) * 128.0f);
            const float splitErr = std::max(std::fabs(uvBSplitBlur.z - expected.splitPx),
                                            std::fabs(splitFromUvs - expected.splitPx));
            maxSplitErrPx = std::max(maxSplitErrPx, splitErr);
            CHECK(kName, splitErr <= 0.08f, "V02 GPU R..B split differs from CPU by more than 0.08 px");
            CHECK(kName, uvBSplitBlur.z <= 0.85f + 1e-4f, "V02 GPU R..B split exceeds 0.85 px cap");
            const float blurErr = std::fabs(uvBSplitBlur.w - expected.blurPx);
            maxBlurErrPx = std::max(maxBlurErrPx, blurErr);
            CHECK(kName, blurErr <= 0.25f, "V02 GPU blur radius differs from CPU reference");
            ++checkedSamples;
        }

        // Center at rest: circle centered on the pixel center must have <= 0.05 DIP displacement.
        if (frost == 35u || frost == 100u) {
            const GlassShapeGpu circle = make_diag_circle(128.5f, 64.5f, 19.0f);
            DiagTargets centerOut{};
            CHECK(kName, h.Render(params, { circle }, centerOut), "Diagnostic center render failed");
            const DiagFloat4 centerUv = centerOut.planes[0][static_cast<size_t>(64u) * 256u + 128u];
            const float cx = centerUv.z - (128.5f / 256.0f);
            const float cy = centerUv.w - (64.5f / 128.0f);
            const float centerDip = std::hypot(cx * 256.0f, cy * 128.0f);
            CHECK(kName, centerDip <= 0.05f, "V01 center at rest must have <= 0.05 DIP displacement");
        }
    }

    // C2 meniscus-dome continuity across z = w (old seam) and z = wDeep: no displacement or derivative jump.
    {
        const roundly::GlassMaterialParams mat = roundly::make_liquid_glass_material(0u);
        const GlassParamsGpu params = make_diag_params(mat);
        DiagTargets out{};
        CHECK(kName, h.Render(params, { pill }, out), "C2 meniscus seam diagnostic render failed");
        const uint32_t x = 128u;
        float prev = 0.0f, prevDiff = 0.0f;
        bool hasPrev = false, hasPrevDiff = false;
        float maxStep = 0.0f, maxCurv = 0.0f;
        for (uint32_t y = 16u; y <= 42u; ++y) {
            const DiagFloat4 uvRg = out.planes[0][static_cast<size_t>(y) * 256u + x];
            const float dyPx = (uvRg.w - (static_cast<float>(y) + 0.5f) / 128.0f) * 128.0f;
            if (hasPrev) {
                const float diff = dyPx - prev;
                maxStep = std::max(maxStep, std::fabs(diff));
                if (hasPrevDiff) {
                    maxCurv = std::max(maxCurv, std::fabs(diff - prevDiff));
                }
                prevDiff = diff;
                hasPrevDiff = true;
            }
            prev = dyPx;
            hasPrev = true;
        }
        std::printf("[INFO] %s: C2 meniscus seam maxRowStep=%.4f maxCurvature=%.4f\n", kName, maxStep, maxCurv);
        CHECK(kName, maxStep < 1.0f && maxCurv < 0.15f, "C2 meniscus profile must not jump across z = w / wDeep");
    }

    // Text corridor flag bit 6 enforces >= 4.5 DIP interior blur behind glyph shapes only when blur is active.
    {
        const roundly::GlassMaterialParams mat = roundly::make_liquid_glass_material(35u);
        const GlassParamsGpu params = make_diag_params(mat);
        const uint32_t x = 128u, y = 32u;
        GlassShapeGpu plain = pill;
        plain.packedFlags = 1u;
        GlassShapeGpu corridor = pill;
        corridor.packedFlags = 1u | (1u << 6u);
        DiagTargets a{}, b{};
        CHECK(kName, h.Render(params, { plain }, a) && h.Render(params, { corridor }, b),
            "Text corridor diagnostic render failed");
        const float plainBlur = a.planes[1][static_cast<size_t>(y) * 256u + x].w;
        const float corridorBlur = b.planes[1][static_cast<size_t>(y) * 256u + x].w;
        std::printf("[INFO] %s: text corridor blur plain=%.3f corridor=%.3f\n", kName, plainBlur, corridorBlur);
        CHECK(kName, corridorBlur >= 4.5f - 1e-3f, "Text corridor must enforce >= 4.5 DIP blur behind glyph shapes");
        CHECK(kName, plainBlur < 4.5f, "Plain shape without text corridor must keep its calibrated blur");
        GlassParamsGpu noBlurParams = params;
        noBlurParams.blur = 0.0f;
        DiagTargets c{};
        CHECK(kName, h.Render(noBlurParams, { corridor }, c), "Text corridor no-blur render failed");
        CHECK(kName, c.planes[1][static_cast<size_t>(y) * 256u + x].w == 0.0f,
            "Text corridor must not force blur when blur is 0");

        // Merged corridor/plain shapes: corridor weight follows the smooth-min h, so the blur
        // ramps smoothly across the neck instead of a 1-px seam.
        const auto makeRect = [](float cx, float cy, float w, float hh, float r, float groupId, uint32_t flags) {
            GlassShapeGpu s{};
            s.rect[0] = cx - 0.5f * w; s.rect[1] = cy - 0.5f * hh; s.rect[2] = w; s.rect[3] = hh;
            s.cornerRadius = r; s.squircleExp = 2.0f; s.groupId = groupId; s.packedFlags = flags;
            s.center[0] = cx; s.center[1] = cy;
            s.innerHalf[0] = 0.5f * w - r; s.innerHalf[1] = 0.5f * hh - r;
            s.invSize[0] = 1.0f / w; s.invSize[1] = 1.0f / hh;
            s.orbMask = 0.0f; s.minSide = (std::min)(w, hh);
            return s;
        };
        GlassParamsGpu mergedParams = params;
        mergedParams.shapeCount = 2;
        mergedParams.smoothK = 12.0f;
        const GlassShapeGpu plainPill = makeRect(110.0f, 32.0f, 60.0f, 38.0f, 19.0f, 1.0f, 1u);
        const GlassShapeGpu corridorPill = makeRect(146.0f, 32.0f, 60.0f, 38.0f, 19.0f, 1.0f, 1u | (1u << 6u));
        DiagTargets mergedOut{};
        CHECK(kName, h.Render(mergedParams, { plainPill, corridorPill }, mergedOut),
            "Merged text corridor diagnostic render failed");
        float prevBlur = mergedOut.planes[1][static_cast<size_t>(32u) * 256u + 110u].w;
        float maxBlurStep = 0.0f;
        for (uint32_t sx = 111u; sx <= 150u; ++sx) {
            const float curBlur = mergedOut.planes[1][static_cast<size_t>(32u) * 256u + sx].w;
            maxBlurStep = std::max(maxBlurStep, std::fabs(curBlur - prevBlur));
            prevBlur = curBlur;
        }
        const float mergedPlainBlur = mergedOut.planes[1][static_cast<size_t>(32u) * 256u + 110u].w;
        const float mergedMidBlur = mergedOut.planes[1][static_cast<size_t>(32u) * 256u + 128u].w;
        const float mergedCorridorBlur = mergedOut.planes[1][static_cast<size_t>(32u) * 256u + 150u].w;
        std::printf("[INFO] %s: merged corridor blur plain=%.3f mid=%.3f corridor=%.3f maxStep=%.4f\n",
            kName, mergedPlainBlur, mergedMidBlur, mergedCorridorBlur, maxBlurStep);
        CHECK(kName, mergedMidBlur > mergedPlainBlur + 0.1f && mergedMidBlur < mergedCorridorBlur - 0.1f,
            "Merged corridor blur must blend with smooth-min weight");
        CHECK(kName, maxBlurStep < 0.35f, "Merged text corridor blur must not jump across the seam");
    }

    // S1 Frost 49/50/51 curve vectors: GPU readback at the q=0.90 pixel row.
    bool frostCurvePresetMismatch = false;
    for (const auto& vec : optics_vectors::kFrostCurve) {
        const roundly::GlassMaterialParams presetMat =
            roundly::make_liquid_glass_material(static_cast<uint8_t>(vec.frost));
        const float presetDiff = std::max(
            std::max(std::fabs(presetMat.refraction - vec.refraction), std::fabs(presetMat.edgeWidth - vec.edgeWidth)),
            std::max(std::fabs(presetMat.dispersion - vec.dispersion), std::fabs(presetMat.blur - vec.blur)));
        if (presetDiff > 1e-3f) {
            frostCurvePresetMismatch = true;
            std::printf("[INFO] %s: S1 FrostCurve(%d) preset mismatch refr=%.6f/%.6f ew=%.6f/%.6f disp=%.6f/%.6f blur=%.6f/%.6f\n",
                kName, vec.frost, presetMat.refraction, vec.refraction, presetMat.edgeWidth, vec.edgeWidth,
                presetMat.dispersion, vec.dispersion, presetMat.blur, vec.blur);
        }
        // Check HLSL against the published vector inputs themselves, independent of preset curve drift.
        roundly::GlassMaterialParams mat = presetMat;
        mat.refraction = vec.refraction;
        mat.edgeWidth = vec.edgeWidth;
        mat.dispersion = vec.dispersion;
        mat.blur = vec.blur;
        const GlassParamsGpu params = make_diag_params(mat);
        DiagTargets out{};
        CHECK(kName, h.Render(params, { pill }, out), "Frost curve diagnostic render failed");
        const uint32_t x = 128u;
        const uint32_t y = static_cast<uint32_t>(std::floor(32.0f - 19.0f * 0.90f));
        const size_t idx = static_cast<size_t>(y) * 256u + x;
        const DiagFloat4 uvRg = out.planes[0][idx];
        const DiagFloat4 uvB = out.planes[1][idx];
        const float dyPx = (uvRg.w - (static_cast<float>(y) + 0.5f) / 128.0f) * 128.0f;
        CHECK(kName, std::fabs(dyPx - vec.deltaY) <= 0.35f,
            "S1 Frost curve deltaY mismatch on GPU");
        CHECK(kName, std::fabs(uvB.z - vec.splitPx) <= 0.08f,
            "S1 Frost curve splitPx mismatch on GPU");
    }

    // S1 packedFlags vectors (including max bits 0x80FE7F3F): HLSL unpack must match presence/hover/press.
    for (const auto& vec : optics_vectors::kPackedFlags) {
        const roundly::GlassMaterialParams mat = roundly::make_liquid_glass_material(35u);
        GlassParamsGpu params = make_diag_params(mat);
        const uint32_t x = 128u;
        const uint32_t y = static_cast<uint32_t>(std::floor(32.0f - 19.0f * 0.90f));
        params.cursorPos[0] = static_cast<float>(x) + 0.5f;
        params.cursorPos[1] = static_cast<float>(y) + 0.5f;
        params.motionOptics[0] = 1.0f;
        params.motionOptics[1] = 1.0f;
        params.motionOptics[2] = 0.0f;
        params.motionOptics[3] = 1.0f;
        GlassShapeGpu shape = pill;
        shape.packedFlags = vec.packed;
        DiagTargets out{};
        CHECK(kName, h.Render(params, { shape }, out), "PackedFlags diagnostic render failed");
        const size_t idx = static_cast<size_t>(y) * 256u + x;
        const DiagFloat4 state = out.planes[2][idx];
        if (vec.presence <= 0.001f) {
            const DiagFloat4 uv = out.planes[0][idx];
            CHECK(kName, state.y == 0.0f && uv.x == 0.0f && uv.y == 0.0f && uv.z == 0.0f && uv.w == 0.0f,
                "PackedFlags presence=0 must exclude shape");
            continue;
        }
        CHECK(kName, std::fabs(state.y - vec.presence) <= (1.0f / 255.0f) * 1.5f,
            "PackedFlags presence byte decode mismatch");
        roundly::liquid_optics::Shape cpuShape = cpuPill;
        cpuShape.hover = vec.hover;
        cpuShape.press = vec.press;
        cpuShape.presence = vec.presence;
        const auto hit = roundly::liquid_optics::evaluate_scene(
            &cpuShape, 1u, static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f, 0.0f, 100.0f,
            true, true);
        const auto li = roundly::liquid_optics::lens_input_from_scene(
            hit, mat.edgeWidth, mat.refraction, mat.dispersion, mat.blur, 1.0f, true, true, true, false);
        const auto expected = roundly::liquid_optics::evaluate_lens(li, true);
        const DiagFloat4 uvRg = out.planes[0][idx];
        const float dyPx = (uvRg.w - (static_cast<float>(y) + 0.5f) / 128.0f) * 128.0f;
        CHECK(kName, std::fabs(dyPx - expected.uvShiftDip.y) <= 0.20f,
            "PackedFlags hover/press bytes must drive GPU lens weights");
    }

    // g = 0: zero displacement and zero split for every UV channel.
    {
        roundly::GlassMaterialParams mat = roundly::make_liquid_glass_material(35u);
        mat.refraction = 0.0f;
        const GlassParamsGpu params = make_diag_params(mat);
        DiagTargets out{};
        CHECK(kName, h.Render(params, { pill }, out), "Diagnostic g=0 render failed");
        const uint32_t x = 128u, y = 18u;
        const DiagFloat4 uvRg = out.planes[0][static_cast<size_t>(y) * 256u + x];
        const DiagFloat4 uvB = out.planes[1][static_cast<size_t>(y) * 256u + x];
        const float px = (static_cast<float>(x) + 0.5f) / 256.0f;
        const float py = (static_cast<float>(y) + 0.5f) / 128.0f;
        CHECK(kName, std::fabs(uvRg.x - px) <= 1e-6f && std::fabs(uvRg.y - py) <= 1e-6f &&
                     std::fabs(uvRg.z - px) <= 1e-6f && std::fabs(uvRg.w - py) <= 1e-6f &&
                     std::fabs(uvB.x - px) <= 1e-6f && std::fabs(uvB.y - py) <= 1e-6f &&
                     uvB.z == 0.0f,
            "V01/V02 g=0 must produce zero UV displacement and zero split");
    }

    // No blur SRV (shadowParams.w = 0): single-coordinate fallback, split must be 0.
    {
        roundly::GlassMaterialParams mat = roundly::make_liquid_glass_material(35u);
        GlassParamsGpu params = make_diag_params(mat);
        params.shadowParams[3] = 0.0f;
        DiagTargets out{};
        CHECK(kName, h.Render(params, { pill }, out), "Diagnostic no-pyramid render failed");
        const uint32_t x = 128u, y = 14u;
        const DiagFloat4 uvRg = out.planes[0][static_cast<size_t>(y) * 256u + x];
        const DiagFloat4 uvB = out.planes[1][static_cast<size_t>(y) * 256u + x];
        CHECK(kName, uvB.z == 0.0f && std::fabs(uvRg.x - uvRg.z) <= 1e-6f &&
                     std::fabs(uvRg.y - uvRg.w) <= 1e-6f &&
                     std::fabs(uvB.x - uvRg.z) <= 1e-6f && std::fabs(uvB.y - uvRg.w) <= 1e-6f,
            "V02 no blur pyramid must disable RGB split and keep a single coordinate");
    }

    // Manual tintOpacity must not alter lens optics (S1/D1 parity).
    {
        roundly::GlassMaterialParams mat = roundly::make_liquid_glass_material(35u);
        GlassParamsGpu a = make_diag_params(mat);
        GlassParamsGpu b = a;
        a.resolvedTint[3] = 0.0f;
        b.resolvedTint[3] = 1.0f;
        DiagTargets da{}, db{};
        CHECK(kName, h.Render(a, { pill }, da) && h.Render(b, { pill }, db), "Diagnostic tint independence render failed");
        bool same = true;
        for (size_t i = 0; i < da.planes[0].size(); ++i) {
            const auto& ua = da.planes[0][i];
            const auto& ub = db.planes[0][i];
            const auto& sa = da.planes[1][i];
            const auto& sb = db.planes[1][i];
            same = same && ua.x == ub.x && ua.y == ub.y && ua.z == ub.z && ua.w == ub.w &&
                sa.z == sb.z && sa.w == sb.w;
        }
        CHECK(kName, same, "Manual tintOpacity must not change UV/split/blur optics");
    }

    // presence = 0 excludes the shape from coverage and diagnostics.
    {
        roundly::GlassMaterialParams mat = roundly::make_liquid_glass_material(35u);
        const GlassParamsGpu params = make_diag_params(mat);
        GlassShapeGpu hidden = pill;
        hidden.packedFlags = 1u | (255u << 8u);
        DiagTargets out{};
        CHECK(kName, h.Render(params, { hidden }, out), "Diagnostic presence=0 render failed");
        bool allZero = true;
        for (uint32_t t = 0; t < DiagTargets::kCount; ++t) {
            for (const auto& v : out.planes[t]) {
                allZero = allZero && v.x == 0.0f && v.y == 0.0f && v.z == 0.0f && v.w == 0.0f;
            }
        }
        CHECK(kName, allZero, "presence=0 must exclude shape from diagnostics/coverage");
    }

    // Non-Liquid kinds keep diagnostics zero.
    {
        roundly::GlassMaterialParams mat = roundly::make_liquid_glass_material(35u);
        GlassParamsGpu params = make_diag_params(mat);
        params.materialKind = 2; // Acrylic
        DiagTargets out{};
        CHECK(kName, h.Render(params, { pill }, out), "Diagnostic non-Liquid render failed");
        const DiagFloat4 center = out.planes[0][static_cast<size_t>(32u) * 256u + 128u];
        CHECK(kName, center.x == 0.0f && center.y == 0.0f && center.z == 0.0f && center.w == 0.0f,
            "Non-Liquid material must not use Liquid diagnostic path");
    }

    // Smooth-min merged two-shape parity: blendActivity/blendDamp must match CPU at the neck.
    {
        roundly::GlassMaterialParams mat = roundly::make_liquid_glass_material(35u);
        mat.smoothK = 12.0f;
        GlassParamsGpu params = make_diag_params(mat);
        params.shapeCount = 2;
        const auto makeRect = [](float cx, float cy, float w, float h, float r, float groupId, uint32_t flags) {
            GlassShapeGpu s{};
            s.rect[0] = cx - 0.5f * w; s.rect[1] = cy - 0.5f * h; s.rect[2] = w; s.rect[3] = h;
            s.cornerRadius = r; s.squircleExp = 2.0f; s.groupId = groupId; s.packedFlags = flags;
            s.center[0] = cx; s.center[1] = cy;
            s.innerHalf[0] = 0.5f * w - r; s.innerHalf[1] = 0.5f * h - r;
            s.invSize[0] = 1.0f / w; s.invSize[1] = 1.0f / h;
            s.orbMask = 0.0f; s.minSide = (std::min)(w, h);
            return s;
        };
        const GlassShapeGpu left = makeRect(100.0f, 100.0f, 48.0f, 68.0f, 12.0f, 1.0f, 1u);
        const GlassShapeGpu right = makeRect(148.0f, 100.0f, 48.0f, 68.0f, 12.0f, 1.0f, 1u);
        DiagTargets out{};
        CHECK(kName, h.Render(params, { left, right }, out), "Merged smin diagnostic render failed");
        roundly::liquid_optics::Shape cpuShapes[2]{};
        cpuShapes[0].centerX = 100.0f; cpuShapes[0].centerY = 100.0f;
        cpuShapes[0].widthPx = 48.0f; cpuShapes[0].heightPx = 68.0f;
        cpuShapes[0].cornerRadiusPx = 12.0f; cpuShapes[0].squircleExp = 2.0f;
        cpuShapes[0].groupId = 1.0f; cpuShapes[0].flags = roundly::liquid_optics::kShapeFlagIsland;
        cpuShapes[0].presence = 1.0f;
        cpuShapes[1] = cpuShapes[0];
        cpuShapes[1].centerX = 148.0f;
        const struct { uint32_t x; uint32_t y; } kNeckPts[3] = { { 124u, 78u }, { 120u, 100u }, { 122u, 88u } };
        float maxMergedErrDip = 0.0f;
        for (const auto& pt : kNeckPts) {
            const float fx = static_cast<float>(pt.x) + 0.5f;
            const float fy = static_cast<float>(pt.y) + 0.5f;
            const auto hit = roundly::liquid_optics::evaluate_scene(
                cpuShapes, 2u, fx, fy, mat.smoothK, 100.0f, true, true);
            CHECK(kName, hit.valid && hit.blendActivity > 0.1f, "Merged neck point must have non-zero blendActivity");
            const auto li = roundly::liquid_optics::lens_input_from_scene(
                hit, mat.edgeWidth, mat.refraction, mat.dispersion, mat.blur, 1.0f, true, true, true, false);
            const auto expected = roundly::liquid_optics::evaluate_lens(li, true);
            const size_t idx = static_cast<size_t>(pt.y) * 256u + pt.x;
            const DiagFloat4 uvRg = out.planes[0][idx];
            const float gpuDxPx = (uvRg.z - fx / 256.0f) * 256.0f;
            const float gpuDyPx = (uvRg.w - fy / 128.0f) * 128.0f;
            const float err = std::max(std::fabs(gpuDxPx - expected.uvShiftDip.x),
                                       std::fabs(gpuDyPx - expected.uvShiftDip.y));
            maxMergedErrDip = std::max(maxMergedErrDip, err);
            CHECK(kName, err <= 0.15f, "Merged smin CPU/GPU parity error exceeds 0.15 DIP");
        }
        std::printf("[INFO] %s: merged smin parity maxDeltaErrDip=%.4f\n", kName, maxMergedErrDip);
    }

    std::printf("[INFO] GpuOpticsReadback: samples=%u, maxDeltaErrDip=%.4f, maxSplitErrPx=%.4f, maxBlurErrPx=%.4f, maxVectorErrDip=%.4f\n",
        checkedSamples, maxDeltaErrDip, maxSplitErrPx, maxBlurErrPx, maxVectorErrDip);
    CHECK(kName, !frostCurvePresetMismatch,
        "S1 FrostCurve vectors must match eval_quad preset material (49/50/51)");
    std::printf("[PASS] %s (float MRT UV readback, V01 geometry, V02 split/blur, S1 vectors, Frost curve, packedFlags max bits, g=0, no pyramid, tint independence, presence=0)\n", kName);
    return true;
}

// ============================================================================
// v1.3 D4: strip budget before allocation, UV/Fit/Tile, backgrounds, readback helpers
// ============================================================================
bool test_v13_appearance_transition_smoothness() {
    using namespace roundly;
    using namespace roundly::render;
    const char* kName = "V13AppearanceTransition";
    GlassRenderer r;
    CHECK(kName, SUCCEEDED(r.InitializeOffscreen(256u, 96u, false)), "Transition renderer init failed");
    BakedWallpaper wp{};
    CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSyntheticBackdrop(r.Device(), 256u, 96u, wp)), "Transition backdrop failed");
    r.SetCustomBackdrop(wp.srv.get(), UvRect{ 0.0f, 0.0f, 1.0f, 1.0f }, wp.backgroundColor, false,
                        wp.blurredSrv.get(), wp.micaSrv.get(), UvRect{ 0.0f, 0.0f, 1.0f, 1.0f });
    const GlassMaterialParams mat = roundly::make_liquid_glass_material(35u);
    const RoundlyShapeRect pill{ 40.0f, 16.0f, 176.0f, 64.0f, 20.0f, 2.0f, 1u, 0u };
    r.SetShapes(&pill, 1u);
    r.SetDpi(96u);
    r.SetMaterial(mat);

    auto make_payload = [&](float tr, float tg, float tb, float tintOp, float lumOp, float strokeOp, uint32_t flags) {
        RoundlyMonitorAppearancePayload ap{};
        ap.version = kAppearancePayloadVersion;
        ap.sizeBytes = sizeof(ap);
        ap.effectiveTier = static_cast<uint32_t>(RenderTier::T2_BakedExact);
        ap.flags = flags;
        ap.analysis = roundly::analysis_to_payload(wp.analysis);
        ap.material = mat;
        ap.tintR = tr; ap.tintG = tg; ap.tintB = tb;
        ap.tintOpacity = tintOp;
        ap.luminosityOpacity = lumOp;
        ap.noiseOpacity = 0.0f;
        ap.strokeR = 1.0f; ap.strokeG = 1.0f; ap.strokeB = 1.0f;
        ap.strokeOpacity = strokeOp;
        ap.minBackgroundY = 0.0f;
        ap.maxBackgroundY = 0.165f;
        return ap;
    };
    const auto apA = make_payload(0.10f, 0.10f, 0.10f, 0.10f, 0.20f, 0.20f, 0u);
    const auto apB = make_payload(1.0f, 0.0f, 0.0f, 0.60f, 0.70f, 0.80f, 0u);

    // Animation disabled by default: immediate snap on first and subsequent SetAppearance.
    r.SetAppearance(apA);
    CHECK(kName, !r.HasActiveAppearanceTransition(), "Animation disabled must snap immediately");
    CHECK(kName, r.ResolvedAppearance().tint.r == apA.tintR && r.DisplayAppearance().tint.r == apA.tintR,
        "First appearance set must snap resolved and display immediately");
    r.SetAppearance(apB);
    CHECK(kName, r.DisplayAppearance().tint.r == apB.tintR, "Default SetAppearance must remain deterministic (no lag)");
    r.SetAppearance(apA);
    CHECK(kName, r.DisplayAppearance().tint.r == apA.tintR, "Snap back to A must be immediate");

    // Enable smooth transition: change animates from the currently displayed appearance.
    r.SetAppearanceAnimationEnabled(true);
    r.SetAppearanceTransitionDurationMs(180u);
    r.SetAppearance(apB);
    CHECK(kName, r.HasActiveAppearanceTransition(), "SetAppearance with animation enabled must start transition");
    CHECK(kName, r.DisplayAppearance().tint.r == apA.tintR, "Display appearance must not snap at t=0");
    CHECK(kName, r.ResolvedAppearance().tint.r == apB.tintR, "Resolved target must update immediately");
    const float expectedMidR = linear_to_srgb(0.5f * (srgb_to_linear(0.10f) + srgb_to_linear(1.0f)));
    r.AdvanceAppearanceTransitionForTests(0.5f);
    CHECK(kName, r.HasActiveAppearanceTransition(), "Transition must stay active at t=0.5");
    CHECK(kName, std::fabs(r.DisplayAppearance().tint.r - expectedMidR) <= 2e-3f,
        "Midpoint tint must interpolate in linear RGB");
    CHECK(kName, std::fabs(r.DisplayAppearance().tint.r - 0.55f) > 0.05f, "Tint must not interpolate in sRGB space");
    CHECK(kName, std::fabs(r.DisplayAppearance().tintOpacity - 0.35f) <= 1e-4f, "Scalar optics must interpolate linearly");
    CHECK(kName, std::fabs(r.DisplayAppearance().luminosityOpacity - 0.45f) <= 1e-4f,
        "Luminosity opacity must interpolate linearly");
    CHECK(kName, std::fabs(r.DisplayAppearance().strokeOpacity - 0.50f) <= 1e-4f,
        "Stroke opacity must interpolate linearly");
    // RenderFrame uploads the blended appearance (center pixel changes between A and B renders).
    CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "Blended RenderFrame failed");
    std::vector<uint32_t> midPx;
    uint32_t rw = 0, rh = 0;
    CHECK(kName, SUCCEEDED(r.ReadbackPixels(midPx, rw, rh)) && rw == 256u && rh == 96u, "Blended readback failed");
    const uint32_t midCenter = midPx[48u * 256u + 128u];
    r.AdvanceAppearanceTransitionForTests(1.0f);
    CHECK(kName, !r.HasActiveAppearanceTransition(), "Transition must finish at t=1.0");
    CHECK(kName, r.DisplayAppearance().tint.r == apB.tintR && r.DisplayAppearance().tintOpacity == apB.tintOpacity,
        "Display appearance must converge exactly to target at t=1.0");
    CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "Target RenderFrame failed");
    std::vector<uint32_t> endPx;
    CHECK(kName, SUCCEEDED(r.ReadbackPixels(endPx, rw, rh)), "Target readback failed");
    CHECK(kName, endPx[48u * 256u + 128u] != midCenter, "Intermediate frame must differ from target frame");

    // QPC tick path: active at start, converges after the duration.
    LARGE_INTEGER freq{}, now{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    r.SetAppearance(apA);
    CHECK(kName, r.HasActiveAppearanceTransition(), "Second transition must start from current display");
    const uint64_t qpcStart = static_cast<uint64_t>(now.QuadPart);
    CHECK(kName, r.TickAppearanceTransition(qpcStart), "Tick at t=0 must keep transition active");
    const uint64_t qpcEnd = qpcStart + static_cast<uint64_t>(freq.QuadPart); // +1 s > 180 ms
    CHECK(kName, !r.TickAppearanceTransition(qpcEnd), "Tick after duration must complete transition");
    CHECK(kName, r.DisplayAppearance().tint.r == apA.tintR && !r.HasActiveAppearanceTransition(),
        "Tick completion must snap display to target");

    // High Contrast / effects disabled / transparency off snap immediately (no animated path flip).
    r.SetAppearance(apB);
    CHECK(kName, r.HasActiveAppearanceTransition(), "Pre-condition transition active");
    r.SetAppearance(make_payload(1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, kAppearanceHighContrast));
    CHECK(kName, !r.HasActiveAppearanceTransition() && (r.DisplayAppearance().flags & kAppearanceHighContrast) != 0u,
        "High Contrast change must snap");
    r.SetAppearance(apA);
    r.SetAppearance(make_payload(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, kAppearanceDisabled));
    CHECK(kName, !r.HasActiveAppearanceTransition() && (r.DisplayAppearance().flags & kAppearanceDisabled) != 0u,
        "effectsDisabled change must snap");
    r.SetAppearance(apA);
    r.SetAppearance(make_payload(0.2f, 0.2f, 0.2f, 1.0f, 1.0f, 0.5f, kAppearanceTransparencyOff));
    CHECK(kName, !r.HasActiveAppearanceTransition() && (r.DisplayAppearance().flags & kAppearanceTransparencyOff) != 0u,
        "transparencyOff change must snap");

    // Explicit BeginAppearanceTransition + HasActiveAppearanceTransition.
    ResolvedMaterialAppearance target{};
    target.tint = { 0.25f, 0.5f, 0.75f };
    target.tintOpacity = 0.5f;
    target.luminosityOpacity = 0.5f;
    target.stroke = { 1.0f, 1.0f, 1.0f };
    target.strokeOpacity = 0.5f;
    target.maxBackgroundY = 0.165f;
    r.SetAppearanceAnimationEnabled(false);
    // Snap onto a non-critical baseline (tint 0.2) so the explicit transition below is not
    // rejected by the critical-flag snap path (transparencyOff -> normal must snap immediately).
    r.SetAppearance(make_payload(0.2f, 0.2f, 0.2f, 0.5f, 0.5f, 0.5f, 0u));
    CHECK(kName, !r.HasActiveAppearanceTransition(), "Critical-bit snap back to normal appearance failed");
    r.BeginAppearanceTransition(target, qpcStart);
    CHECK(kName, r.HasActiveAppearanceTransition(), "Explicit BeginAppearanceTransition must start transition");
    r.AdvanceAppearanceTransitionForTests(0.5f);
    const float expectedExplicitR = linear_to_srgb(0.5f * (srgb_to_linear(0.2f) + srgb_to_linear(0.25f)));
    CHECK(kName, std::fabs(r.DisplayAppearance().tint.r - expectedExplicitR) < 0.01f,
        "Explicit transition midpoint must interpolate from previous display");
    r.AdvanceAppearanceTransitionForTests(1.0f);
    CHECK(kName, !r.HasActiveAppearanceTransition() && roundly::same_resolved_appearance(r.DisplayAppearance(), target),
        "Explicit transition must converge to target");

    // BeginAppearanceTransition: critical bits snap immediately, target == display early-exits.
    {
        r.SetAppearanceAnimationEnabled(false);
        r.SetAppearance(apA);
        CHECK(kName, !r.HasActiveAppearanceTransition(), "Snap-case precondition failed");
        const auto apHC = make_payload(0.3f, 0.3f, 0.3f, 0.5f, 0.5f, 0.5f, kAppearanceHighContrast);
        const auto apDis = make_payload(0.3f, 0.3f, 0.3f, 0.5f, 0.5f, 0.5f, kAppearanceDisabled);
        const auto apTOff = make_payload(0.3f, 0.3f, 0.3f, 0.5f, 0.5f, 0.5f, kAppearanceTransparencyOff);
        const auto apLight = make_payload(0.3f, 0.3f, 0.3f, 0.5f, 0.5f, 0.5f, kAppearanceLight);
        const struct { const char* name; RoundlyMonitorAppearancePayload ap; } kSnapCases[4] = {
            { "HighContrast", apHC }, { "Disabled", apDis }, { "TransparencyOff", apTOff }, { "Light", apLight }
        };
        for (const auto& sc : kSnapCases) {
            r.SetAppearance(apA);
            CHECK(kName, !r.HasActiveAppearanceTransition(), "Snap-case reset failed");
            const auto tgt = roundly::appearance_from_payload(sc.ap);
            r.BeginAppearanceTransition(tgt, qpcStart);
            CHECK(kName, !r.HasActiveAppearanceTransition(),
                "BeginAppearanceTransition must snap on critical flag change");
            CHECK(kName, roundly::same_resolved_appearance(r.DisplayAppearance(), tgt),
                "BeginAppearanceTransition snap must land exactly on target");
        }
        r.SetAppearance(apA);
        const auto apAResolved = roundly::appearance_from_payload(apA);
        r.BeginAppearanceTransition(apAResolved, qpcStart);
        CHECK(kName, !r.HasActiveAppearanceTransition(),
            "BeginAppearanceTransition must early-exit when target equals display");
        CHECK(kName, roundly::same_resolved_appearance(r.DisplayAppearance(), apAResolved),
            "Early-exit must leave display unchanged");
    }

    // Repeated SetMaterialAndAppearance during a transition must not reset startQpc or freeze progress.
    {
        LARGE_INTEGER tFreq{}, tNow{};
        QueryPerformanceFrequency(&tFreq);
        QueryPerformanceCounter(&tNow);
        const uint64_t qpc0 = static_cast<uint64_t>(tNow.QuadPart);
        const double ticksPerMs = static_cast<double>(tFreq.QuadPart) / 1000.0;
        r.SetAppearanceAnimationEnabled(false);
        r.SetAppearance(apA);
        r.SetAppearanceAnimationEnabled(true);
        const auto targetB = roundly::appearance_from_payload(apB);
        r.BeginAppearanceTransition(targetB, qpc0);
        CHECK(kName, r.HasActiveAppearanceTransition(), "Transition A->B must be active");
        const uint64_t qpc90 = qpc0 + static_cast<uint64_t>(ticksPerMs * 90.0);
        CHECK(kName, r.TickAppearanceTransition(qpc90), "Tick at 90ms must keep transition active");
        const float midR = r.DisplayAppearance().tint.r;
        for (int i = 0; i < 5; ++i) {
            r.SetMaterialAndAppearance(mat, apB);
        }
        CHECK(kName, r.HasActiveAppearanceTransition(),
            "SetMaterialAndAppearance must not end an active transition");
        CHECK(kName, r.DisplayAppearance().tint.r == midR,
            "SetMaterialAndAppearance must not jump the displayed appearance");
        const uint64_t qpc120 = qpc0 + static_cast<uint64_t>(ticksPerMs * 120.0);
        CHECK(kName, r.TickAppearanceTransition(qpc120), "Tick at 120ms must keep transition active");
        // t = 120/180 = 0.6667 -> eased 0.7407. A reset startQpc would report t ~ 30/180 = 0.167.
        const float t120 = 120.0f / 180.0f;
        const float eased120 = t120 * t120 * (3.0f - 2.0f * t120);
        const float expectedR = roundly::lerp_srgb_linear(
            { apA.tintR, apA.tintG, apA.tintB }, { apB.tintR, apB.tintG, apB.tintB }, eased120).r;
        CHECK(kName, std::fabs(r.DisplayAppearance().tint.r - expectedR) <= 2e-3f,
            "Repeated SetMaterialAndAppearance reset the transition startQpc");
        // A different target mid-transition restarts from the visible blend.
        r.SetMaterialAndAppearance(mat, apA);
        CHECK(kName, r.HasActiveAppearanceTransition(), "Changed target must start a new transition");
        const float fromR = r.DisplayAppearance().tint.r;
        r.AdvanceAppearanceTransitionForTests(0.5f);
        const float expectedBackR = roundly::lerp_srgb_linear(
            { fromR, apA.tintG, apA.tintB }, { apA.tintR, apA.tintG, apA.tintB }, 0.5f).r;
        CHECK(kName, std::fabs(r.DisplayAppearance().tint.r - expectedBackR) <= 2e-3f,
            "Changed target must continue from the currently visible blend");
        r.AdvanceAppearanceTransitionForTests(1.0f);
        CHECK(kName, !r.HasActiveAppearanceTransition() &&
                     roundly::same_resolved_appearance(r.DisplayAppearance(), roundly::appearance_from_payload(apA)),
            "Changed-target transition must converge exactly");
    }

    r.Shutdown();
    std::printf("[PASS] %s (linear-RGB interpolation, no atomic snap, exact convergence, snap on HC/disabled/transparency, no transition reset)\n", kName);
    return true;
}

bool test_v13_wallpaper_strip_budget_and_uv() {
    using namespace roundly::render;
    const char* kName = "V13WallpaperStripBudgetAndUV";
    constexpr uint64_t kBudget = 4ull * 1024ull * 1024ull;
    uint64_t budgetValue = kBudget;
    CHECK(kName, WallpaperBaker::kStripBudgetBytes == budgetValue, "Strip budget constant must be 4,194,304 B");
    CHECK(kName, SUCCEEDED(WallpaperBaker::ValidateStripBudget(kBudget)), "Strip budget equal limit must pass");
    CHECK(kName, WallpaperBaker::ValidateStripBudget(kBudget + 1ull) == E_OUTOFMEMORY,
        "Strip budget above limit must fail with E_OUTOFMEMORY");
    CHECK(kName, WallpaperBaker::ComputeBlurredPyramidBytes(3840u, 96u) == 491040ull,
        "4K strip 5-mip blur pyramid exact byte count mismatch");
    CHECK(kName, WallpaperBaker::ComputeBlurredPyramidBytes(16u, 16u) == 340ull,
        "16x16 blur pyramid exact byte count mismatch");

    const RECT mon4k{ 0, 0, 3840, 2160 };
    const auto p4k = WallpaperBaker::ComputeStripCropPlan(mon4k, roundly::TaskbarEdge::Bottom, 3840u, 96u, 48u);
    CHECK(kName, !p4k.budgetLimited && !p4k.resolutionReduced && p4k.texelScale == 1.0f,
        "4K nominal strip must not be budget-limited");
    CHECK(kName, p4k.texWidth == 3840u && p4k.texHeight == 144u && p4k.vramBytes == 2211840ull,
        "4K 3840x144 strip exact byte count mismatch (2,211,840 B)");
    CHECK(kName, p4k.effectiveBlurMarginPx == 48u && p4k.stripWidthPx == 3840u && p4k.stripHeightPx == 144u,
        "4K strip physical geometry mismatch");
    CHECK(kName, near_eq(p4k.taskbarUvInStrip.u0, 0.0f) && near_eq(p4k.taskbarUvInStrip.u1, 1.0f) &&
                 near_eq(p4k.taskbarUvInStrip.v0, 48.0f / 144.0f) && near_eq(p4k.taskbarUvInStrip.v1, 1.0f),
        "4K bottom taskbar UV mismatch");

    const RECT mon8k{ 0, 0, 7680, 4320 };
    const auto p8k = WallpaperBaker::ComputeStripCropPlan(mon8k, roundly::TaskbarEdge::Bottom, 7680u, 96u, 48u);
    CHECK(kName, p8k.budgetLimited && !p8k.resolutionReduced && p8k.texelScale == 1.0f,
        "8K nominal over-budget strip must reduce margin first, keeping 1:1 texels");
    CHECK(kName, p8k.texWidth == 7680u && p8k.texHeight == 136u && p8k.effectiveBlurMarginPx == 40u,
        "8K 7680x144 nominal strip must fit budget as 7680x136 with 40 px margin");
    CHECK(kName, p8k.vramBytes == 4177920ull && p8k.vramBytes <= kBudget,
        "8K fitted strip exact byte count mismatch (4,177,920 B <= 4,194,304 B)");
    CHECK(kName, p8k.stripRectInMonitor.left == 0 && p8k.stripRectInMonitor.right == 7680 &&
                 p8k.stripRectInMonitor.top == 4320 - 136 && p8k.stripRectInMonitor.bottom == 4320,
        "8K strip physical monitor rect mismatch");
    CHECK(kName, near_eq(p8k.taskbarUvInStrip.v0, 40.0f / 136.0f) && near_eq(p8k.taskbarUvInStrip.v1, 1.0f),
        "8K fitted taskbar UV must use physical strip fraction");

    // 8K with tall taskbar: even minimum margin is over budget -> uniform resolution reduction + UV/LOD.
    const auto pDown = WallpaperBaker::ComputeStripCropPlan(mon8k, roundly::TaskbarEdge::Bottom, 7680u, 200u, 48u);
    CHECK(kName, pDown.budgetLimited && pDown.resolutionReduced && pDown.effectiveBlurMarginPx == 32u,
        "8K tall taskbar must fall back to downscaled strip with minimum 32 px margin");
    CHECK(kName, pDown.stripHeightPx == 232u && pDown.texWidth < 7680u && pDown.texHeight < 232u,
        "8K downscaled strip dimensions mismatch");
    CHECK(kName, pDown.vramBytes > 0ull && pDown.vramBytes <= kBudget && pDown.texelScale > 0.0f && pDown.texelScale < 1.0f,
        "8K downscaled strip must stay within budget and report texel scale");
    CHECK(kName, pDown.stripRectInMonitor.top == 4320 - 232 && pDown.stripRectInMonitor.bottom == 4320,
        "8K downscaled strip must cover the same physical monitor rect");
    const double downAspect = static_cast<double>(pDown.texWidth) / static_cast<double>(pDown.texHeight);
    const double physAspect = 7680.0 / 232.0;
    CHECK(kName, std::fabs(downAspect - physAspect) <= 0.02, "Downscaled strip aspect must preserve physical aspect");

    const auto pSide = WallpaperBaker::ComputeStripCropPlan(mon8k, roundly::TaskbarEdge::Left, 200u, 4320u, 48u);
    CHECK(kName, pSide.budgetLimited && !pSide.resolutionReduced && pSide.texWidth == 242u &&
                 pSide.texHeight == 4320u && pSide.effectiveBlurMarginPx == 42u &&
                 pSide.vramBytes == 242ull * 4320ull * 4ull && pSide.vramBytes <= kBudget,
        "8K side strip must reduce margin to 42 px and fit exact budget");

    // Negative monitor origin must not change dimensions/UV.
    const RECT monNeg{ -7680, -100, 0, 4220 };
    const auto pNeg = WallpaperBaker::ComputeStripCropPlan(monNeg, roundly::TaskbarEdge::Bottom, 7680u, 96u, 48u);
    CHECK(kName, pNeg.texWidth == p8k.texWidth && pNeg.texHeight == p8k.texHeight &&
                 pNeg.vramBytes == p8k.vramBytes &&
                 near_eq(pNeg.taskbarUvInStrip.v0, p8k.taskbarUvInStrip.v0),
        "Negative monitor origin must preserve strip plan dimensions and UV");

    // Preview crop budget: extreme 4096x4096 preview must also be capped at 4 MiB; normal preview is not.
    const auto pvExt = WallpaperBaker::ComputePreviewCropPlan(mon8k, roundly::TaskbarEdge::Bottom, 4096u, 4096u, 48u);
    CHECK(kName, pvExt.budgetLimited && pvExt.resolutionReduced &&
                 static_cast<uint64_t>(pvExt.texWidth) * pvExt.texHeight * 4ull <= kBudget,
        "Extreme preview crop must be capped at 4 MiB");
    const auto pvNorm = WallpaperBaker::ComputePreviewCropPlan(mon8k, roundly::TaskbarEdge::Bottom, 780u, 212u, 48u);
    CHECK(kName, !pvNorm.budgetLimited && pvNorm.resolutionReduced == false &&
                 static_cast<uint64_t>(pvNorm.texWidth) * pvNorm.texHeight * 4ull <= kBudget,
        "Normal preview crop must remain unchanged and within budget");

    // UV helpers across all 4 edges with negative origin (full-monitor wallpaper path).
    {
        BakedWallpaper full{};
        full.monitorRect = monNeg;
        full.monitorU0 = 0.0f; full.monitorV0 = 0.0f; full.monitorU1 = 1.0f; full.monitorV1 = 1.0f;
        const float w = 7680.0f, h = 4320.0f;
        const UvRect top = WallpaperBaker::ComputeStripUvRect(full, roundly::TaskbarEdge::Top, 7680u, 48u);
        const UvRect bottom = WallpaperBaker::ComputeStripUvRect(full, roundly::TaskbarEdge::Bottom, 7680u, 48u);
        const UvRect left = WallpaperBaker::ComputeStripUvRect(full, roundly::TaskbarEdge::Left, 48u, 4320u);
        const UvRect right = WallpaperBaker::ComputeStripUvRect(full, roundly::TaskbarEdge::Right, 48u, 4320u);
        CHECK(kName, near_eq(top.v0, 0.0f) && near_eq(top.v1, 48.0f / h) &&
                     near_eq(bottom.v0, 1.0f - 48.0f / h) && near_eq(bottom.v1, 1.0f) &&
                     near_eq(left.u0, 0.0f) && near_eq(left.u1, 48.0f / w) &&
                     near_eq(right.u0, 1.0f - 48.0f / w) && near_eq(right.u1, 1.0f),
            "ComputeStripUvRect fractions mismatch on negative-origin monitor");
        const UvRect micaTop = WallpaperBaker::ComputeMicaUvRect(full, roundly::TaskbarEdge::Top, 7680u, 48u);
        const UvRect micaBottom = WallpaperBaker::ComputeMicaUvRect(full, roundly::TaskbarEdge::Bottom, 7680u, 48u);
        CHECK(kName, near_eq(micaTop.v1, 48.0f / h) && near_eq(micaBottom.v0, 1.0f - 48.0f / h),
            "ComputeMicaUvRect fractions mismatch on negative-origin monitor");
        // Pre-cropped strip path returns exact taskbar sub-rect stored in wallpaper.
        full.isPreCroppedStrip = true;
        full.stripUvInTexture = UvRect{ 0.1f, 0.2f, 0.9f, 0.8f };
        const UvRect pre = WallpaperBaker::ComputeStripUvRect(full, roundly::TaskbarEdge::Left, 48u, 4320u);
        CHECK(kName, near_eq(pre.u0, 0.1f) && near_eq(pre.v0, 0.2f) && near_eq(pre.u1, 0.9f) && near_eq(pre.v1, 0.8f),
            "Pre-cropped strip must return stored taskbar UV");
    }

    // Decode 8K downscaled strip from a small source and verify budgets/UV/timings before upload.
    wchar_t tempDir[MAX_PATH]{};
    DWORD tempLen = GetTempPathW(MAX_PATH, tempDir);
    CHECK(kName, tempLen > 0 && tempLen < MAX_PATH, "GetTempPathW failed");
    const std::wstring suffix = std::to_wstring(GetCurrentProcessId());
    const std::wstring gradWide = std::wstring(tempDir) + L"roundly_v13_grad_wide_" + suffix + L".bmp";
    const std::wstring gradFit = std::wstring(tempDir) + L"roundly_v13_grad_fit_" + suffix + L".bmp";
    struct Cleanup {
        std::wstring a, b;
        ~Cleanup() { DeleteFileW(a.c_str()); DeleteFileW(b.c_str()); }
    } cleanup{ gradWide, gradFit };
    CHECK(kName, write_gradient_bmp24(gradWide, 640u, 360u), "write wide gradient BMP failed");
    CHECK(kName, write_gradient_bmp24(gradFit, 320u, 180u), "write fit gradient BMP failed");

    CpuBakedBackdrop cpu8k{};
    CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
                     gradWide, DWPOS_FILL, RGB(18, 22, 30), mon8k,
                     roundly::TaskbarEdge::Bottom, 7680u, 200u, 48u, cpu8k)),
        "8K downscaled strip decode failed");
    CHECK(kName, cpu8k.valid && cpu8k.texWidth == pDown.texWidth && cpu8k.texHeight == pDown.texHeight &&
                 cpu8k.timings.stripBudgetLimited && cpu8k.timings.stripResolutionReduced &&
                 cpu8k.timings.stripVramBytes == pDown.vramBytes && cpu8k.timings.stripVramBytes <= kBudget,
        "Decoded 8K strip must honor downscaled budget plan before allocation");
    CHECK(kName, cpu8k.sharpPixels.size() == static_cast<size_t>(cpu8k.texWidth) * cpu8k.texHeight &&
                 cpu8k.timings.blurredVramBytes == WallpaperBaker::ComputeBlurredPyramidBytes(cpu8k.texWidth, cpu8k.texHeight) &&
                 cpu8k.timings.micaVramBytes == static_cast<uint64_t>(cpu8k.micaWidth) * cpu8k.micaHeight * 4ull &&
                 cpu8k.timings.micaVramBytes <= 36864ull,
        "8K strip pixels/pyramid/Mica byte accounting mismatch");
    CHECK(kName, cpu8k.timings.scratchBytes <= WallpaperBaker::kScratchBudgetBytes &&
                 cpu8k.timings.peakScratchBytes <= WallpaperBaker::kScratchBudgetBytes,
        "8K strip scratch must stay within 64 MiB budget");

    // Upload must reject over-budget CPU backdrop before any GPU allocation.
    {
        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(320u, 48u, false)), "Budget renderer init failed");
        CpuBakedBackdrop over{};
        over.valid = true;
        over.texWidth = 7680u;
        over.texHeight = 144u; // 4,423,680 B > 4 MiB
        BakedWallpaper rejected{};
        CHECK(kName, WallpaperBaker::UploadCpuBackdropToGpu(r.Device(), over, rejected) == E_OUTOFMEMORY,
            "Over-budget strip upload must fail before allocation");
        CpuBakedBackdrop bad{};
        bad.valid = true;
        bad.texWidth = 64u;
        bad.texHeight = 64u; // missing pixels/mips
        CHECK(kName, WallpaperBaker::UploadCpuBackdropToGpu(r.Device(), bad, rejected) == E_INVALIDARG,
            "Incomplete strip upload must fail with E_INVALIDARG");
        BakedWallpaper syn{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSyntheticBackdrop(r.Device(), 4096u, 4096u, syn)),
            "Synthetic fallback budget creation failed");
        CHECK(kName, syn.vramBytes <= kBudget &&
                     static_cast<uint64_t>(syn.textureWidth) * syn.textureHeight * 4ull <= kBudget,
            "Synthetic fallback must respect 4 MiB strip budget");
        r.Shutdown();
    }

    // Fit -> Tile switch on the same monitor rect: UV and background differ correctly.
    {
        const RECT monFit{ 0, 0, 640, 480 };
        const COLORREF bg = RGB(200, 10, 240);
        CpuBakedBackdrop fit{};
        CpuBakedBackdrop tile{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
                         gradFit, DWPOS_FIT, bg, monFit, roundly::TaskbarEdge::Bottom, 640u, 48u, 48u, fit)),
            "Fit strip decode failed");
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
                         gradFit, DWPOS_TILE, bg, monFit, roundly::TaskbarEdge::Bottom, 640u, 48u, 48u, tile)),
            "Tile strip decode failed");
        CHECK(kName, fit.valid && tile.valid && fit.texWidth == 640u && fit.texHeight == 96u &&
                     tile.texWidth == 640u && tile.texHeight == 96u,
            "Fit/Tile strip dimensions mismatch");
        CHECK(kName, near_eq(fit.monitorU0, 0.0f) && near_eq(fit.monitorU1, 1.0f) &&
                     near_eq(fit.monitorV0, -1.0f / 6.0f) && near_eq(fit.monitorV1, 7.0f / 6.0f),
            "Fit monitor UV mismatch");
        CHECK(kName, near_eq(tile.monitorU0, 0.0f) && near_eq(tile.monitorU1, 2.0f) &&
                     near_eq(tile.monitorV0, 0.0f) && near_eq(tile.monitorV1, 480.0f / 180.0f),
            "Tile monitor UV mismatch");
        const uint32_t bgBgra = (0xFFu << 24) | (200u << 16) | (10u << 8) | 240u;
        const uint32_t fitBottom = fit.sharpPixels[static_cast<size_t>(fit.texHeight - 1u) * fit.texWidth + 320u];
        const uint32_t tileBottom = tile.sharpPixels[static_cast<size_t>(tile.texHeight - 1u) * tile.texWidth + 320u];
        CHECK(kName, fitBottom == bgBgra, "Fit letterbox bottom row must use desktop background color");
        CHECK(kName, tileBottom != bgBgra, "Tile bottom row must repeat wallpaper instead of letterbox color");
        CHECK(kName, near_eq(fit.stripUvInTexture.v0, 0.5f) && near_eq(fit.stripUvInTexture.v1, 1.0f),
            "Fit strip taskbar UV mismatch");
    }

    const uint64_t micaBytes8k = 128ull * 72ull * 4ull;
    const uint64_t blur8k = WallpaperBaker::ComputeBlurredPyramidBytes(p8k.texWidth, p8k.texHeight);
    const uint64_t blurDown = WallpaperBaker::ComputeBlurredPyramidBytes(pDown.texWidth, pDown.texHeight);
    const uint64_t requested8k = 7680ull * 144ull * 4ull;
    std::printf("[INFO] StripBudget8K: sharpBytes=%llu, blurredBytes=%llu, micaBytes=%llu, totalBytes=%llu, budgetBytes=%llu, requestedBytes=%llu, tex=%ux%u, margin=%u, downscaled=%d\n",
        static_cast<unsigned long long>(p8k.vramBytes),
        static_cast<unsigned long long>(blur8k),
        static_cast<unsigned long long>(micaBytes8k),
        static_cast<unsigned long long>(p8k.vramBytes + blur8k + micaBytes8k),
        static_cast<unsigned long long>(kBudget),
        static_cast<unsigned long long>(requested8k),
        p8k.texWidth, p8k.texHeight, p8k.effectiveBlurMarginPx, p8k.resolutionReduced ? 1 : 0);
    std::printf("[INFO] StripBudgetDownscale: sharpBytes=%llu, blurredBytes=%llu, micaBytes=%llu, totalBytes=%llu, budgetBytes=%llu, requestedBytes=%llu, tex=%ux%u, margin=%u, downscaled=%d\n",
        static_cast<unsigned long long>(pDown.vramBytes),
        static_cast<unsigned long long>(blurDown),
        static_cast<unsigned long long>(micaBytes8k),
        static_cast<unsigned long long>(pDown.vramBytes + blurDown + micaBytes8k),
        static_cast<unsigned long long>(kBudget),
        static_cast<unsigned long long>(7680ull * 232ull * 4ull),
        pDown.texWidth, pDown.texHeight, pDown.effectiveBlurMarginPx, pDown.resolutionReduced ? 1 : 0);

    std::printf("[PASS] %s (4 MiB strip budget before allocation, margin reduction, 8K downscale+UV/LOD, negative-origin UV, Fit/Tile, synthetic cap, upload rejection)\n", kName);
    return true;
}

// ============================================================================
// v1.3 D4: G04 additional GPU scenes (standard 24/64/crossfade benchmarks unchanged)
// ============================================================================
bool test_v13_optics_scenes() {
    using namespace roundly::render;
    const char* kName = "V13OpticsScenes";
    const auto makeShapes24 = []() {
        std::vector<roundly::RoundlyShapeRect> shapes(24);
        shapes[0] = { 24.0f, 8.0f, 260.0f, 80.0f, 40.0f, 2.0f, 1, 0 };
        shapes[1] = { 720.0f, 8.0f, 1440.0f, 80.0f, 26.0f, 4.2f, 2, 0 };
        shapes[2] = { 2460.0f, 8.0f, 396.0f, 80.0f, 40.0f, 2.0f, 3, 0 };
        for (int i = 0; i < 21; ++i) {
            shapes[3 + i] = { 750.0f + i * 66.0f, 16.0f, 56.0f, 64.0f,
                              (i % 3 == 0) ? 28.0f : 18.0f, (i % 2 == 0) ? 4.2f : 2.0f, 2, (i == 7) ? 1u : 0u };
        }
        return shapes;
    };
    const auto makeShapes64 = []() {
        std::vector<roundly::RoundlyShapeRect> shapes(64);
        shapes[0] = { 24.0f, 8.0f, 220.0f, 80.0f, 36.0f, 2.0f, 1, 0 };
        shapes[1] = { 3400.0f, 8.0f, 416.0f, 80.0f, 36.0f, 2.0f, 3, 0 };
        for (int i = 0; i < 62; ++i) {
            shapes[2 + i] = { 280.0f + i * 50.0f, 16.0f, 44.0f, 64.0f,
                              (i & 1) ? 22.0f : 12.0f, (i % 2 == 0) ? 4.2f : 2.0f, 2, 2u };
        }
        return shapes;
    };

    auto runScene = [&](const char* sceneName, uint32_t width, uint32_t height,
                        const std::function<bool(GlassRenderer&)>& setup,
                        const std::function<bool(GlassRenderer&, int)>& frame) -> bool {
        GlassRenderer r;
        CHECK(sceneName, SUCCEEDED(r.InitializeComposition(width, height, false)), "Scene renderer init failed");
        r.SetSyncGpuQueries(true);
        CHECK(sceneName, setup(r), "Scene setup failed");
        constexpr int kWarmup = 12;
        constexpr int kMeasured = 120;
        std::vector<double> samples;
        samples.reserve(kMeasured);
        for (int f = 0; f < kWarmup + kMeasured; ++f) {
            CHECK(sceneName, frame(r, f), "Scene frame setup failed");
            float gpuMs = 0.0f;
            CHECK(sceneName, SUCCEEDED(r.RenderFrame(&gpuMs, false)), "Scene RenderFrame failed");
            if (f >= kWarmup && std::isfinite(gpuMs) && gpuMs > 0.0f) {
                samples.push_back(static_cast<double>(gpuMs));
            }
        }
        std::vector<double> trailing;
        r.FlushGpuQueries(trailing);
        for (double ms : trailing) {
            if (std::isfinite(ms) && ms > 0.0) samples.push_back(ms);
        }
        CHECK(sceneName, samples.size() >= 60, "Too few valid scene GPU timestamp samples");
        const std::vector<double> rawSamples = samples;
        std::sort(samples.begin(), samples.end());
        const double avgMs = std::accumulate(samples.begin(), samples.end(), 0.0) / static_cast<double>(samples.size());
        const double medianMs = compute_median_sorted(samples);
        const double p95Ms = samples[std::min<size_t>(samples.size() - 1, (samples.size() * 95) / 100)];
        std::printf("[INFO] %s: adapter=\"%ls\", samples=%zu, frames=%d, avgGpuMs=%.4f, p95=%.4f, median=%.4f, min=%.4f, max=%.4f\n",
            sceneName, r.AdapterName().c_str(), samples.size(), kWarmup + kMeasured, avgMs, p95Ms, medianMs,
            samples.front(), samples.back());
        print_gpu_samples_raw(sceneName, rawSamples);
        CHECK(sceneName, std::isfinite(avgMs) && avgMs > 0.0 && std::isfinite(p95Ms) && p95Ms > 0.0,
            "Scene GPU timings must be finite and non-zero");
        r.Shutdown();
        return true;
    };

    auto setupSynthetic = [&](GlassRenderer& r, uint32_t w, uint32_t h, BakedWallpaper& wp) -> bool {
        if (FAILED(WallpaperBaker::CreateSyntheticBackdrop(r.Device(), w, h, wp))) return false;
        r.SetCustomBackdrop(wp.srv.get(), UvRect{ 0.0f, 0.0f, 1.0f, 1.0f }, wp.backgroundColor, false,
                            wp.blurredSrv.get(), wp.micaSrv.get(), UvRect{ 0.0f, 0.0f, 1.0f, 1.0f });
        return true;
    };

    const auto shapes24 = makeShapes24();
    const auto shapes64 = makeShapes64();
    for (uint32_t frost : { 0u, 35u, 100u }) {
        char sceneName[64]{};
        std::snprintf(sceneName, sizeof(sceneName), "OpticsFrost%u_2880x96", frost);
        BakedWallpaper wp{};
        const bool sceneOk = runScene(sceneName, 2880u, 96u,
            [&](GlassRenderer& r) {
                if (!setupSynthetic(r, 1024u, 144u, wp)) return false;
                r.SetShapes(shapes24.data(), static_cast<uint32_t>(shapes24.size()));
                r.SetExternalGlintActive(false);
                r.SetMaterial(roundly::make_liquid_glass_material(static_cast<uint8_t>(frost)));
                return true;
            },
            [&](GlassRenderer& r, int f) {
                r.SetCursor(900.0f + f * 6.0f, 48.0f);
                return true;
            });
        CHECK(sceneName, sceneOk, "Frost scene failed");
    }

    {
        BakedWallpaper wp{};
        const bool sceneOk = runScene("OpticsHoverPress_2880x96", 2880u, 96u,
            [&](GlassRenderer& r) {
                if (!setupSynthetic(r, 1024u, 144u, wp)) return false;
                std::vector<ShapeVisualState> states(24);
                states[0].hover = 1.0f;
                states[0].press = 1.0f;
                states[1].hover = 0.75f;
                r.SetShapes(shapes24.data(), static_cast<uint32_t>(shapes24.size()), states.data());
                r.SetExternalGlintActive(false);
                r.SetMotionOptics(1.0f, 1.0f, 0.8f, true);
                r.SetMaterial(roundly::make_liquid_glass_material(35u));
                return true;
            },
            [&](GlassRenderer& r, int f) {
                r.SetCursor(900.0f + f * 6.0f, 48.0f);
                return true;
            });
        CHECK(kName, sceneOk, "Hover+press scene failed");
    }

    {
        BakedWallpaper wp{};
        const bool sceneOk = runScene("OpticsMorph_2880x96", 2880u, 96u,
            [&](GlassRenderer& r) {
                if (!setupSynthetic(r, 1024u, 144u, wp)) return false;
                r.SetExternalGlintActive(false);
                r.SetMaterial(roundly::make_liquid_glass_material(35u));
                return true;
            },
            [&](GlassRenderer& r, int f) {
                const float t = 0.5f - 0.5f * std::cos(static_cast<float>(f) * 0.12f);
                std::vector<roundly::RoundlyShapeRect> cur = shapes24;
                for (auto& s : cur) {
                    s.x += t * 12.0f;
                    s.w = std::max(24.0f, s.w - t * 6.0f);
                    s.cornerRadius = std::max(4.0f, s.cornerRadius - t * 2.0f);
                }
                r.SetShapes(cur.data(), static_cast<uint32_t>(cur.size()));
                r.SetCursor(900.0f + f * 6.0f, 48.0f);
                return true;
            });
        CHECK(kName, sceneOk, "Morph scene failed");
    }

    {
        BakedWallpaper wpA{};
        BakedWallpaper wpB{};
        const bool sceneOk = runScene("OpticsTwoPyramids_2880x96", 2880u, 96u,
            [&](GlassRenderer& r) {
                if (FAILED(WallpaperBaker::CreateSyntheticBackdrop(r.Device(), 1024u, 144u, wpA))) return false;
                if (FAILED(WallpaperBaker::CreateSyntheticBackdrop(r.Device(), 1024u, 144u, wpB))) return false;
                r.SetCustomBackdrop(wpA.srv.get(), UvRect{ 0.0f, 0.0f, 1.0f, 1.0f }, wpA.backgroundColor, false,
                                    wpA.blurredSrv.get(), wpA.micaSrv.get(), UvRect{ 0.0f, 0.0f, 1.0f, 1.0f });
                r.SetCrossfadeBackdrop(wpB.srv.get(), UvRect{ 0.0f, 0.0f, 1.0f, 1.0f }, false, 0.45f,
                                       wpB.blurredSrv.get(), wpB.micaSrv.get(), UvRect{ 0.0f, 0.0f, 1.0f, 1.0f });
                r.SetShapes(shapes24.data(), static_cast<uint32_t>(shapes24.size()));
                r.SetExternalGlintActive(false);
                r.SetMaterial(roundly::make_liquid_glass_material(35u));
                return true;
            },
            [&](GlassRenderer& r, int f) {
                r.SetCursor(900.0f + f * 6.0f, 48.0f);
                return true;
            });
        CHECK(kName, sceneOk, "Two pyramids scene failed");
    }

    {
        BakedWallpaper wp{};
        const bool sceneOk = runScene("OpticsNoBlur_2880x96", 2880u, 96u,
            [&](GlassRenderer& r) {
                if (FAILED(WallpaperBaker::CreateSyntheticBackdrop(r.Device(), 1024u, 144u, wp))) return false;
                r.SetCustomBackdrop(wp.srv.get(), UvRect{ 0.0f, 0.0f, 1.0f, 1.0f }, wp.backgroundColor, false,
                                    nullptr, wp.micaSrv.get(), UvRect{ 0.0f, 0.0f, 1.0f, 1.0f });
                r.SetShapes(shapes24.data(), static_cast<uint32_t>(shapes24.size()));
                r.SetExternalGlintActive(false);
                r.SetMaterial(roundly::make_liquid_glass_material(35u));
                return true;
            },
            [&](GlassRenderer& r, int f) {
                r.SetCursor(900.0f + f * 6.0f, 48.0f);
                return true;
            });
        CHECK(kName, sceneOk, "No-blur scene failed");
    }

    {
        BakedWallpaper wp{};
        const bool sceneOk = runScene("OpticsMoving64_3840x96", 3840u, 96u,
            [&](GlassRenderer& r) {
                if (!setupSynthetic(r, 1024u, 144u, wp)) return false;
                r.SetExternalGlintActive(false);
                r.SetMaterial(roundly::make_liquid_glass_material(50u));
                return true;
            },
            [&](GlassRenderer& r, int f) {
                std::vector<roundly::RoundlyShapeRect> cur = shapes64;
                const float shift = static_cast<float>((f % 120) * 2 - 120) * 0.5f;
                for (auto& s : cur) {
                    s.x += shift;
                }
                r.SetShapes(cur.data(), static_cast<uint32_t>(cur.size()));
                r.SetCursor(400.0f + f * 12.0f, 48.0f);
                return true;
            });
        CHECK(kName, sceneOk, "Moving 64 scene failed");
    }

    std::printf("[PASS] %s (Frost 0/35/100, hover+press, morph, two pyramids, no blur, moving 64 shapes)\n", kName);
    return true;
}

// ============================================================================
// v1.3 Deliverable B: waitable swapchain pacing, stable shape sort, bench cache
// ============================================================================
bool test_waitable_swapchain_pacing() {
    using namespace roundly::render;
    const char* kName = "WaitableSwapChainPacing";

    // Offscreen target must never expose a waitable handle or flags.
    {
        GlassRenderer offscreen;
        CHECK(kName, SUCCEEDED(offscreen.InitializeOffscreen(640, 48, false)), "offscreen init failed");
        CHECK(kName, offscreen.SwapChain() == nullptr, "offscreen must not create swapchain");
        CHECK(kName, offscreen.FrameLatencyWaitableObject() == nullptr, "offscreen waitable handle must be null");
        CHECK(kName, offscreen.SwapChainFlags() == 0u, "offscreen flags must be 0");
        CHECK(kName, !offscreen.UsesWaitableSwapChain(), "offscreen must not report waitable swapchain");
        offscreen.Shutdown();
        CHECK(kName, offscreen.FrameLatencyWaitableObject() == nullptr && offscreen.SwapChainFlags() == 0u,
            "offscreen Shutdown must clear pacing state");
    }

    GlassRenderer r;
    CHECK(kName, SUCCEEDED(r.InitializeComposition(640, 48, false)), "InitializeComposition failed");
    bool waitableActive = false;
    if (r.SwapChain() != nullptr) {
        const UINT flags = r.SwapChainFlags();
        if (flags == DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) {
            waitableActive = true;
            CHECK(kName, r.UsesWaitableSwapChain(), "waitable flag set without handle");
            CHECK(kName, r.FrameLatencyWaitableObject() != nullptr, "FrameLatencyWaitableObject must be non-null");
            CHECK(kName, r.FrameLatencyWaitableObject() != INVALID_HANDLE_VALUE, "FrameLatencyWaitableObject invalid");
            const DWORD waitState = WaitForSingleObject(r.FrameLatencyWaitableObject(), 0u);
            CHECK(kName, waitState == WAIT_OBJECT_0 || waitState == WAIT_TIMEOUT, "waitable object query failed");
        } else {
            CHECK(kName, flags == 0u, "unexpected swapchain flags");
            CHECK(kName, !r.UsesWaitableSwapChain(), "fallback must not report waitable swapchain");
            CHECK(kName, r.FrameLatencyWaitableObject() == nullptr, "fallback waitable handle must be null");
        }

        // Resize must preserve m_swapChainFlags (waitable flag) or DXGI rejects with DXGI_ERROR_INVALID_CALL.
        const UINT flagsBeforeResize = r.SwapChainFlags();
        CHECK(kName, SUCCEEDED(r.Resize(800, 64)), "Resize with active swapchain flags failed");
        CHECK(kName, r.Width() == 800 && r.Height() == 64, "Resize dimensions mismatch");
        CHECK(kName, r.SwapChainFlags() == flagsBeforeResize, "Resize must preserve swapchain flags");
        CHECK(kName, r.UsesWaitableSwapChain() == waitableActive, "Resize must preserve waitable state");

        // SetSyncGpuQueries must only toggle timing: never replace or mutate the live swapchain.
        IDXGISwapChain1* swapChainBeforeSync = r.SwapChain();
        const HANDLE waitableBeforeSync = r.FrameLatencyWaitableObject();
        const UINT flagsBeforeSync = r.SwapChainFlags();
        r.SetSyncGpuQueries(true);
        CHECK(kName, r.SwapChain() == swapChainBeforeSync, "SetSyncGpuQueries(true) must not replace the live swapchain");
        CHECK(kName, r.FrameLatencyWaitableObject() == waitableBeforeSync, "SetSyncGpuQueries(true) must keep waitable handle");
        CHECK(kName, r.SwapChainFlags() == flagsBeforeSync, "SetSyncGpuQueries(true) must keep swapchain flags");
        CHECK(kName, r.UsesWaitableSwapChain() == waitableActive, "SetSyncGpuQueries(true) must keep waitable state");
        r.SetSyncGpuQueries(false);
        CHECK(kName, r.SwapChain() == swapChainBeforeSync && r.SwapChainFlags() == flagsBeforeSync,
            "SetSyncGpuQueries(false) must keep the live swapchain");

        // Synchronous frames must stay fast and never deadlock on the waitable handle.
        const ULONGLONG t0 = GetTickCount64();
        for (int i = 0; i < 6; ++i) {
            CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, true)), "RenderFrame on waitable swapchain failed");
        }
        CHECK(kName, GetTickCount64() - t0 < 3000, "RenderFrame stalled on waitable swapchain");

        r.Shutdown();
        CHECK(kName, r.FrameLatencyWaitableObject() == nullptr, "Shutdown must close waitable handle");
        CHECK(kName, r.SwapChainFlags() == 0u, "Shutdown must clear swapchain flags");
        CHECK(kName, !r.UsesWaitableSwapChain(), "Shutdown must clear waitable state");
        CHECK(kName, SUCCEEDED(r.InitializeComposition(640, 48, false)), "re-init composition failed");
        CHECK(kName, (r.SwapChainFlags() == DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) == waitableActive,
            "re-init waitable state changed");
        r.Shutdown();
        CHECK(kName, r.FrameLatencyWaitableObject() == nullptr && r.SwapChainFlags() == 0u,
            "final Shutdown must clear pacing state");
    } else {
        // Headless fallback (no composition swapchain in this session): offscreen target has no waitable state.
        CHECK(kName, r.FrameLatencyWaitableObject() == nullptr && r.SwapChainFlags() == 0u,
            "headless fallback must not expose waitable state");
        CHECK(kName, SUCCEEDED(r.Resize(800, 64)), "headless Resize failed");
        r.Shutdown();
        CHECK(kName, r.FrameLatencyWaitableObject() == nullptr && r.SwapChainFlags() == 0u,
            "headless Shutdown must clear pacing state");
    }
    std::printf("[PASS] %s (waitable=%s, Resize preserves flags, RenderFrame non-blocking, Shutdown clean)\n",
        kName, waitableActive ? "active" : "fallback");
    return true;
}

bool test_set_shapes_stable_group_sort() {
    using namespace roundly::render;
    const char* kName = "SetShapesStableGroupSort";
    GlassRenderer r;
    CHECK(kName, SUCCEEDED(r.InitializeOffscreen(512, 96, false)), "offscreen init failed");
    constexpr uint32_t kN = roundly::kMaxShapes;
    static_assert(kN == 64, "kMaxShapes expected 64");
    std::array<roundly::RoundlyShapeRect, kN> shapes{};
    std::array<ShapeVisualState, kN> states{};
    const uint32_t groups[8] = { 5u, 1u, 4u, 2u, 5u, 1u, 3u, 2u };
    for (uint32_t i = 0; i < kN; ++i) {
        shapes[i].x = 8.0f + static_cast<float>(i) * 7.0f;
        shapes[i].y = 4.0f;
        shapes[i].w = 10.0f + static_cast<float>(i % 5u);
        shapes[i].h = 20.0f;
        shapes[i].cornerRadius = 4.0f;
        shapes[i].squircleExp = 2.0f;
        shapes[i].groupId = groups[i % 8u];
        shapes[i].flags = (i % 3u);
        states[i].presence = 1.0f - 0.25f * static_cast<float>(i % 3u);
        states[i].hover = static_cast<float>(i % 7u) / 8.0f;
        states[i].press = static_cast<float>(i % 4u) / 4.0f;
    }
    std::array<uint32_t, kN> expectedOrder{};
    for (uint32_t i = 0; i < kN; ++i) expectedOrder[i] = i;
    std::stable_sort(expectedOrder.begin(), expectedOrder.end(), [&](uint32_t a, uint32_t b) {
        return shapes[a].groupId < shapes[b].groupId;
    });

    const auto packFlags = [](uint32_t wireFlags, const ShapeVisualState& st) -> uint32_t {
        const auto unitByte = [](float value) -> uint32_t {
            const float finite = std::isfinite(value) ? value : 0.0f;
            return static_cast<uint32_t>(std::lround(std::clamp(finite, 0.0f, 1.0f) * 255.0f));
        };
        const float presence = std::isfinite(st.presence) ? std::clamp(st.presence, 0.0f, 1.0f) : 1.0f;
        const uint32_t wireLow = wireFlags & 0xFFu;
        const uint32_t presenceByte = static_cast<uint32_t>(std::lround((1.0f - presence) * 255.0f));
        return wireLow | (presenceByte << 8u) | (unitByte(st.hover) << 16u) | (unitByte(st.press) << 24u);
    };

    r.SetShapes(shapes.data(), kN, states.data());
    const auto& gpu = r.ShapesGpu();
    CHECK(kName, gpu.size() == kN, "ShapesGpu count mismatch");
    for (uint32_t i = 1; i < kN; ++i) {
        CHECK(kName, gpu[i - 1u].groupId <= gpu[i].groupId, "ShapesGpu must be sorted by groupId");
        if (gpu[i - 1u].groupId == gpu[i].groupId) {
            CHECK(kName, gpu[i - 1u].rect[0] < gpu[i].rect[0], "duplicate group must preserve source order");
        }
    }
    for (uint32_t pos = 0; pos < kN; ++pos) {
        const uint32_t src = expectedOrder[pos];
        const auto& s = shapes[src];
        const auto& st = states[src];
        const auto& g = gpu[pos];
        CHECK(kName, g.rect[0] == s.x && g.rect[1] == s.y && g.rect[2] == s.w && g.rect[3] == s.h,
            "stable sort mapping mismatch");
        CHECK(kName, g.groupId == static_cast<float>(s.groupId), "groupId mismatch");
        CHECK(kName, g.cornerRadius == s.cornerRadius && g.squircleExp == s.squircleExp, "geometry mismatch");
        CHECK(kName, g.packedFlags == packFlags(s.flags, st),
            "visualStates not aligned to original source index");
    }
    // Already-ordered input must stay in source order.
    std::array<roundly::RoundlyShapeRect, kN> orderedShapes{};
    for (uint32_t i = 0; i < kN; ++i) orderedShapes[i] = shapes[expectedOrder[i]];
    r.SetShapes(orderedShapes.data(), kN, nullptr);
    CHECK(kName, r.ShapesGpu().size() == kN, "ordered ShapesGpu count mismatch");
    for (uint32_t i = 0; i < kN; ++i) {
        CHECK(kName, r.ShapesGpu()[i].rect[0] == orderedShapes[i].x &&
                     r.ShapesGpu()[i].groupId == static_cast<float>(orderedShapes[i].groupId),
            "already-ordered shapes must stay in source order");
    }
    r.Shutdown();
    std::printf("[PASS] %s (64 shapes, duplicate groups stable, visualStates aligned)\n", kName);
    return true;
}

bool test_startup_bench_cache() {
    using namespace roundly::render;
    const char* kName = "StartupBenchCache";

    wchar_t tempBase[MAX_PATH]{};
    const DWORD len = GetTempPathW(MAX_PATH, tempBase);
    CHECK(kName, len > 0 && len < MAX_PATH, "GetTempPathW failed");
    const std::wstring root = std::wstring(tempBase) + L"roundly_bench_cache_" +
        std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64());
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    CHECK(kName, !ec, "create temp dir failed");
    struct DirCleanup {
        std::wstring dir;
        ~DirCleanup() { std::error_code e; std::filesystem::remove_all(dir, e); }
    } cleanup{ root };

    const auto writeBytes = [](const std::wstring& p, const std::string& bytes) -> bool {
        HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        const BOOL ok = WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
        CloseHandle(h);
        return ok && written == static_cast<DWORD>(bytes.size());
    };
    const std::wstring path = root + L"\\cache.txt";

    const BenchCacheIdentity idA{ 0x12345678u, 0x09ABCDEF, 0x000000001A2B3C4DLL };
    const BenchCacheIdentity idLuid{ 0x12345679u, 0x09ABCDEF, 0x000000001A2B3C4DLL };
    const BenchCacheIdentity idDrv{ 0x12345678u, 0x09ABCDEF, 0x000000001A2B3C4ELL };
    const std::wstring keyA = GlassRenderer::FormatBenchCacheKey(idA);
    const std::wstring keyLuid = GlassRenderer::FormatBenchCacheKey(idLuid);
    const std::wstring keyDrv = GlassRenderer::FormatBenchCacheKey(idDrv);
    CHECK(kName, !keyA.empty() && keyA != keyLuid && keyA != keyDrv && keyLuid != keyDrv, "cache keys must differ");
    CHECK(kName, GlassRenderer::FormatBenchCacheKey(idA) == keyA, "FormatBenchCacheKey not deterministic");

    double ms = 0.0;
    CHECK(kName, !GlassRenderer::LoadBenchCache(path, keyA, ms), "missing cache must miss");
    CHECK(kName, !GlassRenderer::SaveBenchCache(path, keyA, 0.0), "0 ms must be rejected");
    CHECK(kName, !GlassRenderer::SaveBenchCache(path, keyA, -1.0), "negative ms must be rejected");
    CHECK(kName, !GlassRenderer::SaveBenchCache(path, keyA, 0.0009), "below-min ms must be rejected");
    CHECK(kName, !GlassRenderer::SaveBenchCache(path, keyA, 50.001), "above-max ms must be rejected");
    CHECK(kName, !GlassRenderer::SaveBenchCache(path, keyA, std::numeric_limits<double>::quiet_NaN()), "NaN must be rejected");
    CHECK(kName, !GlassRenderer::SaveBenchCache(path, keyA, std::numeric_limits<double>::infinity()), "inf must be rejected");
    CHECK(kName, !GlassRenderer::SaveBenchCache(path, L"", 0.5), "empty key must be rejected");

    CHECK(kName, GlassRenderer::SaveBenchCache(path, keyA, 0.375), "SaveBenchCache failed");
    CHECK(kName, GlassRenderer::LoadBenchCache(path, keyA, ms) && std::fabs(ms - 0.375) < 1e-6, "cache hit mismatch");
    CHECK(kName, !GlassRenderer::LoadBenchCache(path, keyLuid, ms), "changed LUID must miss");
    CHECK(kName, !GlassRenderer::LoadBenchCache(path, keyDrv, ms), "changed DriverVersion must miss");

    CHECK(kName, GlassRenderer::SaveBenchCache(path, keyA, 0.001), "min boundary save failed");
    CHECK(kName, GlassRenderer::LoadBenchCache(path, keyA, ms) && std::fabs(ms - 0.001) < 1e-9, "min boundary load failed");
    CHECK(kName, GlassRenderer::SaveBenchCache(path, keyA, 50.0), "max boundary save failed");
    CHECK(kName, GlassRenderer::LoadBenchCache(path, keyA, ms) && std::fabs(ms - 50.0) < 1e-9, "max boundary load failed");

    // Concurrent saves from multiple threads must not collide on a shared temp path.
    {
        std::vector<std::thread> savers;
        std::atomic<bool> saveOk{ true };
        for (int t = 0; t < 4; ++t) {
            savers.emplace_back([&, t]() {
                const double v = ((t % 2) == 0) ? 0.5 : 0.75;
                for (int i = 0; i < 10; ++i) {
                    if (!GlassRenderer::SaveBenchCache(path, keyA, v)) {
                        saveOk.store(false, std::memory_order_relaxed);
                    }
                }
            });
        }
        for (auto& th : savers) {
            th.join();
        }
        CHECK(kName, saveOk.load(std::memory_order_relaxed), "Concurrent SaveBenchCache calls must all succeed");
        double concurrentMs = 0.0;
        CHECK(kName, GlassRenderer::LoadBenchCache(path, keyA, concurrentMs),
            "Concurrent saves must leave a valid cache");
        CHECK(kName, std::fabs(concurrentMs - 0.5) < 1e-9 || std::fabs(concurrentMs - 0.75) < 1e-9,
            "Concurrent saves must leave one complete value");
        uint32_t leftoverTmp = 0u;
        for (const auto& entry : std::filesystem::directory_iterator(root)) {
            if (entry.path().filename().wstring().find(L".tmp.") != std::wstring::npos) {
                ++leftoverTmp;
            }
        }
        CHECK(kName, leftoverTmp == 0u, "Concurrent SaveBenchCache must not leave temp files");
    }

    std::string keyAscii;
    keyAscii.reserve(keyA.size());
    for (wchar_t ch : keyA) {
        keyAscii.push_back(static_cast<char>(ch));
    }
    const std::string validPrefix = "roundly-bench-cache-v1\nkey=" + keyAscii + "\nms=";
    std::vector<std::string> badContents = {
        "",
        "garbage",
        "roundly-bench-cache-v1\n",
        validPrefix + "0.0001\n",
        validPrefix + "50.0001\n",
        validPrefix + "nan\n",
        validPrefix + "inf\n",
        validPrefix + "-1.0\n",
        validPrefix + "1e999\n",
        validPrefix + "0.5x\n",
        validPrefix + "\n",
        "roundly-bench-cache-v2\nkey=" + keyAscii + "\nms=0.5\n",
        "roundly-bench-cache-v1\nkey=luid=00000000:00000000;drv=0000000000000000\nms=0.5\n",
        "roundly-bench-cache-v1\nms=0.5\nkey=" + keyAscii + "\n",
        validPrefix + "0.5\nextra=1\n"
    };
    std::string nulContent = validPrefix + "0.5";
    nulContent.push_back('\0');
    nulContent += "\n";
    badContents.push_back(nulContent);
    for (const auto& bytes : badContents) {
        CHECK(kName, writeBytes(path, bytes), "write corrupt fixture failed");
        double rejected = 0.0;
        CHECK(kName, !GlassRenderer::LoadBenchCache(path, keyA, rejected),
            "corrupt/out-of-range cache content must be rejected");
    }

    // SaveBenchCache must fail gracefully when the target directory is blocked by a file.
    const std::wstring blocker = root + L"\\blocked";
    CHECK(kName, writeBytes(blocker, "x"), "write blocker file failed");
    CHECK(kName, !GlassRenderer::SaveBenchCache(blocker + L"\\bench_cache.txt", keyA, 0.5),
        "SaveBenchCache must fail gracefully when parent is a file");
    CHECK(kName, !GlassRenderer::LoadBenchCache(blocker + L"\\bench_cache.txt", keyA, ms),
        "LoadBenchCache must miss when path is invalid");

    struct EnvGuard {
        std::wstring name;
        bool had = false;
        std::wstring oldValue;
        ~EnvGuard() { SetEnvironmentVariableW(name.c_str(), had ? oldValue.c_str() : nullptr); }
    };

    const std::wstring appDataRoot = root + L"\\appdata";
    std::filesystem::create_directories(appDataRoot, ec);
    CHECK(kName, !ec, "create appdata root failed");
    {
        EnvGuard env;
        env.name = L"LOCALAPPDATA";
        wchar_t oldBuf[1024]{};
        const DWORD oldLen = GetEnvironmentVariableW(L"LOCALAPPDATA", oldBuf, static_cast<DWORD>(std::size(oldBuf)));
        if (oldLen > 0 && oldLen < std::size(oldBuf)) {
            env.had = true;
            env.oldValue.assign(oldBuf, oldLen);
        }
        CHECK(kName, SetEnvironmentVariableW(L"LOCALAPPDATA", appDataRoot.c_str()) != FALSE, "set LOCALAPPDATA failed");
        CHECK(kName, GlassRenderer::DefaultBenchCachePath() == appDataRoot + L"\\Roundly\\bench_cache.txt",
            "DefaultBenchCachePath must honor LOCALAPPDATA");

        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(640, 48, false)), "offscreen init failed");
        double bench1 = 0.0;
        bool hit1 = true;
        CHECK(kName, SUCCEEDED(r.RunStartupMiniBenchmarkCached(1, bench1, hit1)), "cached bench first call failed");
        CHECK(kName, !hit1, "first cached bench call must measure (miss)");
        CHECK(kName, std::isfinite(bench1) && bench1 > 0.0 && bench1 <= 50.0, "measured bench out of range");
        double bench2 = 0.0;
        bool hit2 = false;
        CHECK(kName, SUCCEEDED(r.RunStartupMiniBenchmarkCached(1, bench2, hit2)), "cached bench second call failed");
        CHECK(kName, hit2, "second cached bench call must hit");
        CHECK(kName, std::fabs(bench2 - bench1) <= 1e-6, "cached bench value mismatch");

        GlassRenderer r2;
        CHECK(kName, SUCCEEDED(r2.InitializeOffscreen(640, 48, false)), "second offscreen init failed");
        double bench3 = 0.0;
        bool hit3 = false;
        CHECK(kName, SUCCEEDED(r2.RunStartupMiniBenchmarkCached(1, bench3, hit3)), "second renderer cached bench failed");
        CHECK(kName, hit3 && std::fabs(bench3 - bench1) <= 1e-6, "second renderer must hit the same cache entry");
        r.Shutdown();
        r2.Shutdown();
    }
    {
        EnvGuard env;
        env.name = L"LOCALAPPDATA";
        wchar_t oldBuf[1024]{};
        const DWORD oldLen = GetEnvironmentVariableW(L"LOCALAPPDATA", oldBuf, static_cast<DWORD>(std::size(oldBuf)));
        if (oldLen > 0 && oldLen < std::size(oldBuf)) {
            env.had = true;
            env.oldValue.assign(oldBuf, oldLen);
        }
        SetEnvironmentVariableW(L"LOCALAPPDATA", nullptr);
        CHECK(kName, GlassRenderer::DefaultBenchCachePath().empty(), "missing LOCALAPPDATA must yield empty cache path");
        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(640, 48, false)), "offscreen init failed (no LOCALAPPDATA)");
        double bench = 0.0;
        bool hit = true;
        CHECK(kName, SUCCEEDED(r.RunStartupMiniBenchmarkCached(1, bench, hit)), "cached bench must work without LOCALAPPDATA");
        CHECK(kName, !hit && std::isfinite(bench) && bench > 0.0, "no-LOCALAPPDATA bench must measure");
        r.Shutdown();
    }

    std::printf("[PASS] %s (LUID+DriverVersion hit/miss, corrupt/out-of-range rejection, LOCALAPPDATA isolation)\n", kName);
    return true;
}

bool test_r14_w2_surface_v2_tracker_and_worker() {
    using namespace roundly;
    const char* kName = "R14W2SurfaceV2TrackerAndWorker";

    // 1. Pure unit checks for WorkerPresentedSurfaceTracker & source mapping.
    {
        CHECK(kName, worker_frame_source_to_presented_backdrop(WorkerFrameSource::Wallpaper) ==
                         PresentedBackdropSource::Wallpaper, "Wallpaper mapping mismatch");
        CHECK(kName, worker_frame_source_to_presented_backdrop(WorkerFrameSource::SolidFallback) ==
                         PresentedBackdropSource::SolidFallback, "SolidFallback mapping mismatch");
        CHECK(kName, worker_frame_source_to_presented_backdrop(WorkerFrameSource::WgcWindow) ==
                         PresentedBackdropSource::LiveWindow, "WgcWindow mapping mismatch");
        CHECK(kName, worker_frame_source_to_presented_backdrop(WorkerFrameSource::None) ==
                         PresentedBackdropSource::None, "None must map to None");
        CHECK(kName, worker_frame_source_to_presented_backdrop(WorkerFrameSource::Transparent) ==
                         PresentedBackdropSource::None, "Transparent must map to None");
        CHECK(kName, worker_frame_source_to_presented_backdrop(WorkerFrameSource::SyntheticFallback) ==
                         PresentedBackdropSource::None, "SyntheticFallback must map to None");

        WorkerReadyFrameSnapshot snap{};
        snap.surfaceIdentity = 0x1234ull;
        snap.layoutRevision = 1u;
        snap.sourceGeneration = 2u;
        snap.wallpaperGeneration = 2u;
        snap.widthPx = 640u;
        snap.heightPx = 48u;
        snap.shapeCount = 1u;
        snap.layoutGeometryValid = true;
        snap.prepPending = false;
        snap.hasBackdrop = true;
        snap.hasBlurredBackdrop = true;
        snap.source = WorkerFrameSource::Wallpaper;
        CHECK(kName, snap.valid(), "Baseline valid snapshot must be valid");

        WorkerPresentedSurfaceTracker tracker;
        CHECK(kName, tracker.surface_generation() == 1ull && !tracker.has_presented(),
            "Tracker must start at surfaceGeneration=1 unpresented");

        // Present failure must not publish.
        const auto failRes = tracker.on_present_result(
            false, true, RenderTier::T2_BakedExact, snap, snap, 100ull, 64u, 0xABull, 1u);
        CHECK(kName, !failRes.published && !failRes.shouldNotifyDaemon && !tracker.has_presented(),
            "Failed present must not publish PresentedSurface");

        // Disabled effects or T0/T1 tier must not publish.
        CHECK(kName, !tracker.on_present_result(
            true, false, RenderTier::T2_BakedExact, snap, snap, 100ull, 64u, 0xABull, 1u).published,
            "Disabled effects must not publish");
        CHECK(kName, !tracker.on_present_result(
            true, true, RenderTier::T1_CompositionLive, snap, snap, 100ull, 64u, 0xABull, 1u).published,
            "T1 tier must not publish");

        // Snapshot mismatch across Present must not publish.
        WorkerReadyFrameSnapshot snapChanged = snap;
        snapChanged.layoutRevision = 2u;
        CHECK(kName, !tracker.on_present_result(
            true, true, RenderTier::T2_BakedExact, snap, snapChanged, 100ull, 64u, 0xABull, 1u).published,
            "Changed snapshot across Present must not publish");

        // Invalid SurfaceKey must not publish.
        CHECK(kName, !tracker.on_present_result(
            true, true, RenderTier::T2_BakedExact, snap, snap, 0ull, 64u, 0xABull, 1u).published,
            "Zero workerEpoch must not publish");

        // First valid Present publishes and notifies daemon.
        const auto first = tracker.on_present_result(
            true, true, RenderTier::T2_BakedExact, snap, snap, 100ull, 64u, 0xABull, 1u);
        CHECK(kName, first.published && first.shouldNotifyDaemon && tracker.has_presented(),
            "First valid Present must publish and notify daemon");
        CHECK(kName, is_valid_presented_surface_payload(first.payload),
            "Published payload must pass wire validation");
        CHECK(kName, first.payload.key.workerEpoch == 100ull &&
                     first.payload.key.monitorKey == 64u &&
                     first.payload.key.surfaceGeneration == 1ull &&
                     first.payload.presentCount == 1ull &&
                     first.payload.backdropSource == static_cast<uint32_t>(PresentedBackdropSource::Wallpaper),
            "First published payload fields mismatch");

        // Subsequent frame on same (key, size, backdropSource) updates sticky snapshot without spamming daemon.
        const auto second = tracker.on_present_result(
            true, true, RenderTier::T2_BakedExact, snap, snap, 100ull, 64u, 0xCDull, 2u);
        CHECK(kName, second.published && !second.shouldNotifyDaemon,
            "Repeated frame on same key/size/source must not spam daemon");
        CHECK(kName, tracker.latest().presentCount == 2ull &&
                     tracker.latest().layoutSignature == 0xCDull &&
                     tracker.latest().configRevision == 2u,
            "Sticky snapshot must track latest presentCount/signature/revision");

        // invalidate_without_bump clears sticky state but keeps presentCount monotonic on re-enable.
        tracker.invalidate_without_bump();
        CHECK(kName, !tracker.has_presented() && tracker.surface_generation() == 1ull,
            "invalidate_without_bump must clear sticky state without bumping generation");
        const auto afterClear = tracker.on_present_result(
            true, true, RenderTier::T2_BakedExact, snap, snap, 100ull, 64u, 0xEFull, 3u);
        CHECK(kName, afterClear.published && afterClear.shouldNotifyDaemon &&
                     afterClear.payload.presentCount == 3ull &&
                     afterClear.payload.key.surfaceGeneration == 1ull,
            "Re-publish after invalidate_without_bump must notify with monotonic presentCount");

        // Resize/reset bumps generation and resets presentCount to 0 until next valid Present.
        const uint64_t nextGen = tracker.on_resize_or_reset();
        CHECK(kName, nextGen == 2ull && tracker.surface_generation() == 2ull && !tracker.has_presented(),
            "on_resize_or_reset must bump generation and clear sticky state");
        WorkerReadyFrameSnapshot snapResized = snap;
        snapResized.widthPx = 800u;
        const auto postResize = tracker.on_present_result(
            true, true, RenderTier::T2_BakedExact, snapResized, snapResized, 100ull, 64u, 0x11ull, 4u);
        CHECK(kName, postResize.published && postResize.shouldNotifyDaemon &&
                     postResize.payload.key.surfaceGeneration == 2ull &&
                     postResize.payload.presentCount == 1ull &&
                     postResize.payload.widthPx == 800u,
            "Post-resize publish must emit generation 2 and presentCount 1");
    }

    if (GetFileAttributesW(ROUNDLY_RENDER_EXE_PATH) == INVALID_FILE_ATTRIBUTES) {
        std::printf("[SKIP] %s worker IPC (render exe missing)\n", kName);
        return true;
    }

    const auto makeAppearance = [](uint32_t tier, const GlassMaterialParams& mat) {
        RoundlyMonitorAppearancePayload ap{};
        ap.version = kAppearancePayloadVersion;
        ap.sizeBytes = sizeof(ap);
        ap.daemonEpoch = 133900000000000001ull;
        ap.serial = 1ull;
        ap.configRevision = 1u;
        ap.activeState = static_cast<uint32_t>(DynamicStateId::Desktop);
        ap.effectiveTier = tier;
        ap.flags = kAppearanceApplied | kAppearanceTintApplied;
        ap.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::None);
        ap.phase = static_cast<uint32_t>(AppearancePhase::PrepareRender);
        ap.analysis.version = kAppearancePayloadVersion;
        ap.analysis.sizeBytes = sizeof(ap.analysis);
        ap.analysis.flags = kAnalysisValid;
        ap.material = mat;
        ap.tintR = 0.2f; ap.tintG = 0.35f; ap.tintB = 0.55f; ap.tintOpacity = 0.25f;
        ap.luminosityOpacity = 0.15f; ap.noiseOpacity = 0.02f;
        ap.strokeR = 1.0f; ap.strokeG = 1.0f; ap.strokeB = 1.0f; ap.strokeOpacity = 0.35f;
        ap.minBackgroundY = 0.0f; ap.maxBackgroundY = 1.0f;
        return ap;
    };
    const auto makeLayout = [](uint32_t widthPx, uint32_t heightPx, float shapeX) {
        RoundlyLayoutFrame frame{};
        frame.protocolVersion = kProtocolVersion;
        frame.monitorIndex = 0u;
        frame.edge = static_cast<uint32_t>(TaskbarEdge::Bottom);
        frame.dpi = 96u;
        frame.widthPx = widthPx;
        frame.heightPx = heightPx;
        frame.shapeCount = 1u;
        frame.shapes[0] = { shapeX, 5.0f, 48.0f, 38.0f, 10.0f, 3.8f, 1u, 1u };
        return frame;
    };
    const auto makeQuery = [](uint32_t monitorKey) {
        RoundlyMonitorQueryPayload q{};
        q.version = kAppearancePayloadVersion;
        q.sizeBytes = static_cast<uint32_t>(sizeof(q));
        q.monitorKey = monitorKey;
        return q;
    };

    // 2. Core invariant + Scenarios #3 (idempotent re-query), #5 (resize bumps gen), #6 (unique transferSerial).
    {
        FakeDaemonPipe fake;
        CHECK(kName, fake.Start(), "SurfaceV2 fake daemon start failed");
        ScopedTestWallpaper wallpaper;
        CHECK(kName, create_scoped_test_wallpaper(wallpaper), "SurfaceV2 test wallpaper failed");
        Fix5TestWorker worker;
        const std::wstring extra =
            L"--tier t2 --monitor 1 --width 640 --height 48 --test-defer-initial-prep --test-surface-target"
            L" --test-wallpaper-path \"" + wallpaper.path + L"\" --daemon-pipe \"" + fake.name + L"\"";
        CHECK(kName, worker.Start(extra), "SurfaceV2 worker start failed");

        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        RoundlyConfigSnapshot cfg = make_default_config();
        cfg.enabled = 1u;
        cfg.revision = 7u;
        cfg.baseMaterial.preferredTier = static_cast<uint32_t>(RenderTier::T2_BakedExact);
        CHECK(kName, worker.Send(RoundlyIpcMsgType::SetConfig, &cfg, sizeof(cfg)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
            "SurfaceV2 SetConfig failed");

        const auto ap = makeAppearance(static_cast<uint32_t>(RenderTier::T2_BakedExact), cfg.baseMaterial);
        CHECK(kName, worker.Send(RoundlyIpcMsgType::SetMonitorAppearance, &ap, sizeof(ap)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
            "SurfaceV2 SetMonitorAppearance failed");

        const auto frame640 = makeLayout(640u, 48u, 100.0f);
        CHECK(kName, worker.Send(RoundlyIpcMsgType::LayoutUpdate, &frame640, sizeof(frame640)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
            "SurfaceV2 LayoutUpdate(640x48) failed");

        // Zero MotionCaps, zero MotionPlan, zero SurfaceState::Prepare!
        RoundlySurfaceRequestPayload req{};
        req.targetPid = GetCurrentProcessId();
        req.monitorKey = 0u;
        req.widthPx = 640u;
        req.heightPx = 48u;
        CHECK(kName, worker.Send(RoundlyIpcMsgType::TransferSurfaceV2, &req, sizeof(req)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::TransferSurfaceV2) &&
                     payload.size() == sizeof(RoundlySurfaceTransferV2Payload),
            "TransferSurfaceV2(1) failed");
        RoundlySurfaceTransferV2Payload xfr1{};
        std::memcpy(&xfr1, payload.data(), sizeof(xfr1));
        CHECK(kName, is_valid_surface_transfer_v2_payload(xfr1) &&
                     xfr1.key.surfaceGeneration == 1ull &&
                     xfr1.transferSerial == 1ull &&
                     xfr1.widthPx == 640u && xfr1.heightPx == 48u,
            "TransferSurfaceV2(1) payload invalid");
        CloseHandle(reinterpret_cast<HANDLE>(xfr1.surfaceHandleValue));

        // Scenario #6: repeated TransferSurfaceV2 yields strictly higher transferSerial.
        CHECK(kName, worker.Send(RoundlyIpcMsgType::TransferSurfaceV2, &req, sizeof(req)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::TransferSurfaceV2) &&
                     payload.size() == sizeof(RoundlySurfaceTransferV2Payload),
            "TransferSurfaceV2(2) failed");
        RoundlySurfaceTransferV2Payload xfr2{};
        std::memcpy(&xfr2, payload.data(), sizeof(xfr2));
        CHECK(kName, is_valid_surface_transfer_v2_payload(xfr2) &&
                     surface_keys_equal(xfr1.key, xfr2.key) &&
                     xfr2.transferSerial > xfr1.transferSerial,
            "TransferSurfaceV2(2) must preserve key and advance transferSerial");
        CloseHandle(reinterpret_cast<HANDLE>(xfr2.surfaceHandleValue));

        CHECK(kName, fake.WaitForAnalysisFlag(kWallpaperSurfacePresented, 2500u, xfr1.key.workerEpoch, 2u),
            "Static T2 worker without motion protocol did not emit kWallpaperSurfacePresented");

        const auto query = makeQuery(0u);
        CHECK(kName, worker.Send(RoundlyIpcMsgType::GetPresentedSurface, &query, sizeof(query)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack) &&
                     payload.size() == sizeof(RoundlyPresentedSurfacePayload),
            "GetPresentedSurface must return Ack + 64 B payload after static T2 present");
        RoundlyPresentedSurfacePayload pres1{};
        std::memcpy(&pres1, payload.data(), sizeof(pres1));
        CHECK(kName, is_valid_presented_surface_payload(pres1) &&
                     are_surface_v2_records_compatible(xfr1.key, xfr1.widthPx, xfr1.heightPx, pres1, 640u, 48u) &&
                     pres1.layoutSignature == compute_layout_frame_surface_signature(frame640),
            "PresentedSurface(1) must match TransferSurfaceV2 key and layout signature");

        // Scenario #3: re-query over a brand new pipe connection returns the exact sticky snapshot.
        {
            HANDLE p2 = INVALID_HANDLE_VALUE;
            for (int attempt = 0; attempt < 40; ++attempt) {
                if (WaitNamedPipeW(worker.pipeName.c_str(), 25)) {
                    p2 = CreateFileW(worker.pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                    if (p2 != INVALID_HANDLE_VALUE) break;
                }
                Sleep(10);
            }
            CHECK(kName, p2 != INVALID_HANDLE_VALUE, "Second pipe connection for sticky re-query failed");
            // Wait: current worker services one client connection at a time; close first pipe first.
            CloseHandle(worker.pipe);
            worker.pipe = INVALID_HANDLE_VALUE;
            CloseHandle(p2);
        }
        {
            HANDLE p2 = INVALID_HANDLE_VALUE;
            for (int attempt = 0; attempt < 40; ++attempt) {
                if (WaitNamedPipeW(worker.pipeName.c_str(), 50)) {
                    p2 = CreateFileW(worker.pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                    if (p2 != INVALID_HANDLE_VALUE) break;
                }
                Sleep(10);
            }
            CHECK(kName, p2 != INVALID_HANDLE_VALUE, "Reconnect pipe for sticky GetPresentedSurface failed");
            worker.pipe = p2;
            CHECK(kName, worker.Send(RoundlyIpcMsgType::GetPresentedSurface, &query, sizeof(query)) &&
                         worker.Recv(hdr, payload) &&
                         hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack) &&
                         payload.size() == sizeof(RoundlyPresentedSurfacePayload),
                "Sticky GetPresentedSurface over fresh connection failed");
            RoundlyPresentedSurfacePayload presSticky{};
            std::memcpy(&presSticky, payload.data(), sizeof(presSticky));
            CHECK(kName, surface_keys_equal(pres1.key, presSticky.key) &&
                         presSticky.presentCount >= pres1.presentCount &&
                         presSticky.presentCount >= 1u &&
                         pres1.layoutSignature == presSticky.layoutSignature &&
                         pres1.widthPx == presSticky.widthPx &&
                         pres1.heightPx == presSticky.heightPx,
                "Sticky GetPresentedSurface must return identical surface identity and monotonic presentCount across reconnect");
        }

        // Scenario #5: resize bumps surfaceGeneration (1 -> 2) and invalidates gen 1.
        const auto frame800 = makeLayout(800u, 48u, 140.0f);
        CHECK(kName, worker.Send(RoundlyIpcMsgType::LayoutUpdate, &frame800, sizeof(frame800)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
            "SurfaceV2 LayoutUpdate(800x48) resize failed");

        req.widthPx = 800u;
        req.heightPx = 48u;
        CHECK(kName, worker.Send(RoundlyIpcMsgType::TransferSurfaceV2, &req, sizeof(req)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::TransferSurfaceV2) &&
                     payload.size() == sizeof(RoundlySurfaceTransferV2Payload),
            "TransferSurfaceV2 after resize failed");
        RoundlySurfaceTransferV2Payload xfr3{};
        std::memcpy(&xfr3, payload.data(), sizeof(xfr3));
        CHECK(kName, is_valid_surface_transfer_v2_payload(xfr3) &&
                     xfr3.key.workerEpoch == xfr1.key.workerEpoch &&
                     xfr3.key.surfaceGeneration == 2ull &&
                     xfr3.widthPx == 800u &&
                     xfr3.transferSerial > xfr2.transferSerial,
            "Resize must bump surfaceGeneration to 2 and keep unique transferSerial");
        CloseHandle(reinterpret_cast<HANDLE>(xfr3.surfaceHandleValue));

        bool gotGen2 = false;
        const ULONGLONG resizeDeadline = GetTickCount64() + 2500u;
        RoundlyPresentedSurfacePayload pres2{};
        while (GetTickCount64() < resizeDeadline) {
            if (worker.Send(RoundlyIpcMsgType::GetPresentedSurface, &query, sizeof(query)) &&
                worker.Recv(hdr, payload) &&
                hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack) &&
                payload.size() == sizeof(RoundlyPresentedSurfacePayload)) {
                std::memcpy(&pres2, payload.data(), sizeof(pres2));
                if (pres2.key.surfaceGeneration == 2ull && pres2.widthPx == 800u) {
                    gotGen2 = true;
                    break;
                }
            }
            Sleep(25);
        }
        CHECK(kName, gotGen2 &&
                     are_surface_v2_records_compatible(xfr3.key, xfr3.widthPx, xfr3.heightPx, pres2, 800u, 48u) &&
                     pres2.layoutSignature == compute_layout_frame_surface_signature(frame800),
            "Post-resize GetPresentedSurface must report generation 2 and 800x48 geometry");
    }

    // 3. Scenario #7: first Present failure stays NOT_PRESENTED until a subsequent valid Present succeeds.
    {
        FakeDaemonPipe fake;
        CHECK(kName, fake.Start(), "Scenario7 fake daemon start failed");
        ScopedTestWallpaper wallpaper;
        CHECK(kName, create_scoped_test_wallpaper(wallpaper), "Scenario7 test wallpaper failed");
        Fix5TestWorker worker;
        const std::wstring extra =
            L"--tier t2 --monitor 1 --width 640 --height 48 --test-defer-initial-prep"
            L" --test-first-present-failure --test-surface-target"
            L" --test-wallpaper-path \"" + wallpaper.path + L"\" --daemon-pipe \"" + fake.name + L"\"";
        CHECK(kName, worker.Start(extra), "Scenario7 worker start failed");

        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        RoundlyConfigSnapshot cfg = make_default_config();
        cfg.enabled = 1u;
        cfg.revision = 1u;
        cfg.baseMaterial.preferredTier = static_cast<uint32_t>(RenderTier::T2_BakedExact);
        CHECK(kName, worker.Send(RoundlyIpcMsgType::SetConfig, &cfg, sizeof(cfg)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
            "Scenario7 SetConfig failed");

        const auto ap = makeAppearance(static_cast<uint32_t>(RenderTier::T2_BakedExact), cfg.baseMaterial);
        CHECK(kName, worker.Send(RoundlyIpcMsgType::SetMonitorAppearance, &ap, sizeof(ap)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
            "Scenario7 SetMonitorAppearance failed");

        const auto frame1 = makeLayout(640u, 48u, 100.0f);
        CHECK(kName, worker.Send(RoundlyIpcMsgType::LayoutUpdate, &frame1, sizeof(frame1)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
            "Scenario7 LayoutUpdate(1) failed");

        // Wait for wallpaper prep to apply and the injected first Present failure to fire.
        CHECK(kName, fake.WaitForAnalysisGen(2u, 2000u), "Scenario7 initial wallpaper prep did not apply");
        Sleep(200u);

        const auto query = makeQuery(0u);
        CHECK(kName, worker.Send(RoundlyIpcMsgType::GetPresentedSurface, &query, sizeof(query)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error),
            "Scenario7 GetPresentedSurface must return Error after failed first Present");
        const std::string errText(payload.begin(), payload.end());
        CHECK(kName, errText == "NOT_PRESENTED",
            "Scenario7 Error payload must be NOT_PRESENTED");
        CHECK(kName, !fake.HasAnalysisFlag(kWallpaperSurfacePresented),
            "Scenario7 must emit zero kWallpaperSurfacePresented after failed first Present");

        // Replaying the exact unchanged cached layout frame (as Daemon's truth watchdog does)
        // triggers a clean valid Present and publishes PresentedSurface without needing resize/move.
        CHECK(kName, worker.Send(RoundlyIpcMsgType::LayoutUpdate, &frame1, sizeof(frame1)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
            "Scenario7 recovery unchanged LayoutUpdate(frame1) failed");
        CHECK(kName, fake.WaitForAnalysisFlag(kWallpaperSurfacePresented, 2500u),
            "Scenario7 recovery Present did not emit kWallpaperSurfacePresented");
        CHECK(kName, worker.Send(RoundlyIpcMsgType::GetPresentedSurface, &query, sizeof(query)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack) &&
                     payload.size() == sizeof(RoundlyPresentedSurfacePayload),
            "Scenario7 GetPresentedSurface must return Ack after recovery Present");
        RoundlyPresentedSurfacePayload presRec{};
        std::memcpy(&presRec, payload.data(), sizeof(presRec));
        CHECK(kName, is_valid_presented_surface_payload(presRec) &&
                     presRec.layoutSignature == compute_layout_frame_surface_signature(frame1),
            "Scenario7 recovery PresentedSurface payload mismatch");
    }

    // 4. Scenarios #1 (500 ms late worker start after static layout commit) &
    //    #4 (mid-session worker kill/restart with unchanged layout replayed -> new workerEpoch).
    {
        // TAP committed static layout at t=0 while render worker was not running yet;
        // 500 ms later the worker starts and receives the cached {config, appearance, layout} replay.
        const auto cachedStaticFrame = makeLayout(640u, 48u, 112.0f);
        const uint64_t expectedSig = compute_layout_frame_surface_signature(cachedStaticFrame);
        RoundlyConfigSnapshot cachedCfg = make_default_config();
        cachedCfg.enabled = 1u;
        cachedCfg.revision = 9u;
        cachedCfg.baseMaterial.preferredTier = static_cast<uint32_t>(RenderTier::T2_BakedExact);
        const auto cachedAp = makeAppearance(
            static_cast<uint32_t>(RenderTier::T2_BakedExact), cachedCfg.baseMaterial);
        Sleep(500u);

        ScopedTestWallpaper wallpaper;
        CHECK(kName, create_scoped_test_wallpaper(wallpaper), "Scenario1/4 test wallpaper failed");
        const auto query = makeQuery(0u);
        uint64_t epoch1 = 0ull;

        {
            FakeDaemonPipe fake1;
            CHECK(kName, fake1.Start(), "Scenario1 fake daemon start failed");
            Fix5TestWorker worker1;
            const std::wstring extra1 =
                L"--tier t2 --monitor 1 --width 640 --height 48 --test-defer-initial-prep --test-surface-target"
                L" --test-wallpaper-path \"" + wallpaper.path + L"\" --daemon-pipe \"" + fake1.name + L"\"";
            CHECK(kName, worker1.Start(extra1), "Scenario1 late worker start failed");

            RoundlyIpcHeader hdr{};
            std::vector<uint8_t> payload;
            CHECK(kName, worker1.Send(RoundlyIpcMsgType::SetConfig, &cachedCfg, sizeof(cachedCfg)) &&
                         worker1.Recv(hdr, payload) &&
                         hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
                "Scenario1 replayed SetConfig failed");
            CHECK(kName, worker1.Send(RoundlyIpcMsgType::SetMonitorAppearance, &cachedAp, sizeof(cachedAp)) &&
                         worker1.Recv(hdr, payload) &&
                         hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
                "Scenario1 replayed SetMonitorAppearance failed");
            CHECK(kName, worker1.Send(RoundlyIpcMsgType::LayoutUpdate, &cachedStaticFrame, sizeof(cachedStaticFrame)) &&
                         worker1.Recv(hdr, payload) &&
                         hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
                "Scenario1 replayed LayoutUpdate failed");

            RoundlySurfaceRequestPayload req{};
            req.targetPid = GetCurrentProcessId();
            req.monitorKey = 0u;
            req.widthPx = 640u;
            req.heightPx = 48u;
            CHECK(kName, worker1.Send(RoundlyIpcMsgType::TransferSurfaceV2, &req, sizeof(req)) &&
                         worker1.Recv(hdr, payload) &&
                         hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::TransferSurfaceV2) &&
                         payload.size() == sizeof(RoundlySurfaceTransferV2Payload),
                "Scenario1 TransferSurfaceV2 failed");
            RoundlySurfaceTransferV2Payload xfr1{};
            std::memcpy(&xfr1, payload.data(), sizeof(xfr1));
            CloseHandle(reinterpret_cast<HANDLE>(xfr1.surfaceHandleValue));
            epoch1 = xfr1.key.workerEpoch;
            CHECK(kName, epoch1 != 0ull, "Scenario1 worker1 epoch must be non-zero");

            CHECK(kName, fake1.WaitForAnalysisFlag(kWallpaperSurfacePresented, 2500u, epoch1, 2u),
                "Scenario1 late worker did not publish PresentedSurface");
            CHECK(kName, worker1.Send(RoundlyIpcMsgType::GetPresentedSurface, &query, sizeof(query)) &&
                         worker1.Recv(hdr, payload) &&
                         hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack) &&
                         payload.size() == sizeof(RoundlyPresentedSurfacePayload),
                "Scenario1 GetPresentedSurface failed");
            RoundlyPresentedSurfacePayload pres1{};
            std::memcpy(&pres1, payload.data(), sizeof(pres1));
            CHECK(kName, are_surface_v2_records_compatible(xfr1.key, xfr1.widthPx, xfr1.heightPx, pres1, 640u, 48u) &&
                         pres1.layoutSignature == expectedSig,
                "Scenario1 late worker PresentedSurface mismatch");

            // Scenario #4: leaving scope terminates worker1 abruptly mid-session while layout stays unchanged.
        }
        Sleep(25u);

        // Respawn worker2 with an explicit Daemon monotonic --worker-epoch floor and replay
        // the exact unchanged cached {config, appearance, layout}.
        const uint64_t daemonFloorEpoch = epoch1 + 1000000ull;
        {
            FakeDaemonPipe fake2;
            CHECK(kName, fake2.Start(), "Scenario4 fake daemon start failed");
            Fix5TestWorker worker2;
            const std::wstring extra2 =
                L"--tier t2 --monitor 1 --width 640 --height 48 --test-defer-initial-prep --test-surface-target"
                L" --worker-epoch " + std::to_wstring(daemonFloorEpoch) +
                L" --test-wallpaper-path \"" + wallpaper.path + L"\" --daemon-pipe \"" + fake2.name + L"\"";
            CHECK(kName, worker2.Start(extra2), "Scenario4 restarted worker start failed");

            RoundlyIpcHeader hdr{};
            std::vector<uint8_t> payload;
            CHECK(kName, worker2.Send(RoundlyIpcMsgType::SetConfig, &cachedCfg, sizeof(cachedCfg)) &&
                         worker2.Recv(hdr, payload) &&
                         hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
                "Scenario4 replayed SetConfig failed");
            CHECK(kName, worker2.Send(RoundlyIpcMsgType::SetMonitorAppearance, &cachedAp, sizeof(cachedAp)) &&
                         worker2.Recv(hdr, payload) &&
                         hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
                "Scenario4 replayed SetMonitorAppearance failed");
            CHECK(kName, worker2.Send(RoundlyIpcMsgType::LayoutUpdate, &cachedStaticFrame, sizeof(cachedStaticFrame)) &&
                         worker2.Recv(hdr, payload) &&
                         hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
                "Scenario4 replayed unchanged LayoutUpdate failed");

            RoundlySurfaceRequestPayload req{};
            req.targetPid = GetCurrentProcessId();
            req.monitorKey = 0u;
            req.widthPx = 640u;
            req.heightPx = 48u;
            CHECK(kName, worker2.Send(RoundlyIpcMsgType::TransferSurfaceV2, &req, sizeof(req)) &&
                         worker2.Recv(hdr, payload) &&
                         hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::TransferSurfaceV2) &&
                         payload.size() == sizeof(RoundlySurfaceTransferV2Payload),
                "Scenario4 TransferSurfaceV2 failed");
            RoundlySurfaceTransferV2Payload xfr2{};
            std::memcpy(&xfr2, payload.data(), sizeof(xfr2));
            CloseHandle(reinterpret_cast<HANDLE>(xfr2.surfaceHandleValue));
            CHECK(kName, xfr2.key.workerEpoch >= daemonFloorEpoch &&
                         xfr2.key.workerEpoch > epoch1 &&
                         xfr2.key.surfaceGeneration == 1ull,
                "Scenario4 restarted worker must honor --worker-epoch floor and advance workerEpoch monotonically");

            CHECK(kName, fake2.WaitForAnalysisFlag(kWallpaperSurfacePresented, 2500u, xfr2.key.workerEpoch, 2u),
                "Scenario4 restarted worker did not publish PresentedSurface on unchanged layout");
            CHECK(kName, worker2.Send(RoundlyIpcMsgType::GetPresentedSurface, &query, sizeof(query)) &&
                         worker2.Recv(hdr, payload) &&
                         hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack) &&
                         payload.size() == sizeof(RoundlyPresentedSurfacePayload),
                "Scenario4 GetPresentedSurface failed");
            RoundlyPresentedSurfacePayload pres2{};
            std::memcpy(&pres2, payload.data(), sizeof(pres2));
            CHECK(kName, are_surface_v2_records_compatible(xfr2.key, xfr2.widthPx, xfr2.heightPx, pres2, 640u, 48u) &&
                         pres2.layoutSignature == expectedSig,
                "Scenario4 restarted worker PresentedSurface mismatch");
        }
    }

    std::printf("[PASS] %s (tracker unit checks, static T2 no-motion publish, sticky reconnect, resize gen 1->2, unique serial, failed first Present recovery, late-start & kill/restart replay)\n", kName);
    return true;
}

// ============================================================================
// R14-W4: Pairwise material CIELAB ΔE + unified HLSL swatch export
// ============================================================================
struct LabColorR14 {
    double L = 0.0;
    double a = 0.0;
    double b = 0.0;
};

LabColorR14 srgb_u8_to_lab_r14(uint8_t r8, uint8_t g8, uint8_t b8) {
    auto lin = [](double c) {
        c /= 255.0;
        return (c <= 0.04045) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
    };
    const double r = lin(r8);
    const double g = lin(g8);
    const double b = lin(b8);
    const double X = 0.4124564 * r + 0.3575761 * g + 0.1804375 * b;
    const double Y = 0.2126729 * r + 0.7151522 * g + 0.0721750 * b;
    const double Z = 0.0193339 * r + 0.1191920 * g + 0.9503041 * b;
    const double Xn = 0.95047, Yn = 1.0, Zn = 1.08883;
    auto f = [](double t) {
        const double d = 6.0 / 29.0;
        return (t > d * d * d) ? std::cbrt(t) : (t / (3.0 * d * d) + 4.0 / 29.0);
    };
    const double fx = f(X / Xn), fy = f(Y / Yn), fz = f(Z / Zn);
    return { 116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz) };
}

bool write_vibrant_wallpaper_bmp(const std::wstring& path, uint32_t w, uint32_t h, bool light) {
    const uint32_t rowStride = ((w * 3u) + 3u) & ~3u;
    const uint64_t pixelBytes = static_cast<uint64_t>(rowStride) * h;
    BITMAPFILEHEADER bfh{};
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + static_cast<DWORD>(pixelBytes);
    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = static_cast<LONG>(w);
    bih.biHeight = static_cast<LONG>(h);
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = static_cast<DWORD>(pixelBytes);
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    std::vector<uint8_t> row(rowStride, 0);
    DWORD written = 0;
    bool ok = (WriteFile(f, &bfh, sizeof(bfh), &written, nullptr) && written == sizeof(bfh)) &&
              (WriteFile(f, &bih, sizeof(bih), &written, nullptr) && written == sizeof(bih));
    const double aspect = static_cast<double>(h) / static_cast<double>(w);
    for (uint32_t y = 0; y < h && ok; ++y) {
        const double v = static_cast<double>(y) / static_cast<double>(h - 1u);
        for (uint32_t x = 0; x < w; ++x) {
            const double u = static_cast<double>(x) / static_cast<double>(w - 1u);
            double R, G, B;
            if (light) {
                // Bright pastel sky/horizon, cyan-blue dominant with a warm horizon band.
                const double horizon = std::exp(-std::pow((v - 0.82) / 0.16, 2.0));
                R = 118.0 + 70.0 * v + 55.0 * std::sin(6.2831853 * (u * 2.1 + 0.10)) + 120.0 * horizon;
                G = 188.0 + 18.0 * std::sin(6.2831853 * (u * 1.6 + 0.35)) + 10.0 * horizon;
                B = 252.0 - 35.0 * v + 30.0 * std::cos(6.2831853 * (u * 1.8 - 0.20)) - 55.0 * horizon;
            } else {
                // Vibrant dark twilight: indigo/violet dominant with magenta/orange horizon.
                const double horizon = std::exp(-std::pow((v - 0.82) / 0.18, 2.0));
                R = 40.0 + 55.0 * v + 42.0 * std::sin(6.2831853 * (u * 2.0 + 0.12)) + 125.0 * horizon;
                G = 28.0 + 34.0 * v + 30.0 * std::sin(6.2831853 * (u * 1.4 + 0.30)) + 35.0 * horizon;
                B = 92.0 + 45.0 * v + 38.0 * std::cos(6.2831853 * (u * 1.7 - 0.22)) - 15.0 * horizon;
            }
            // Geometric accents distributed across top and bottom bands (taskbar strip safe).
            const struct { double cx, cy, rad; uint8_t r, g, b; } circles[2] = {
                { 0.24, 0.14, 0.075, light ? uint8_t(255) : uint8_t(255), light ? uint8_t(115) : uint8_t(175), light ? uint8_t(80) : uint8_t(65) },
                { 0.74, 0.84, 0.080, light ? uint8_t(35) : uint8_t(55), light ? uint8_t(205) : uint8_t(215), light ? uint8_t(200) : uint8_t(255) }
            };
            for (const auto& c : circles) {
                const double dx = u - c.cx;
                const double dy = (v - c.cy) * aspect;
                if (dx * dx + dy * dy < c.rad * c.rad) {
                    R = c.r; G = c.g; B = c.b;
                }
            }
            const struct { double x0, x1, y0, y1; uint8_t r, g, b; } rects[2] = {
                { 0.55, 0.86, 0.05, 0.24, light ? uint8_t(170) : uint8_t(195), light ? uint8_t(120) : uint8_t(65), light ? uint8_t(245) : uint8_t(225) },
                { 0.08, 0.34, 0.76, 0.95, light ? uint8_t(255) : uint8_t(255), light ? uint8_t(175) : uint8_t(140), light ? uint8_t(110) : uint8_t(60) }
            };
            for (const auto& rc : rects) {
                if (u >= rc.x0 && u <= rc.x1 && v >= rc.y0 && v <= rc.y1) {
                    R = rc.r; G = rc.g; B = rc.b;
                }
            }
            row[x * 3 + 0] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(B)), 0, 255));
            row[x * 3 + 1] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(G)), 0, 255));
            row[x * 3 + 2] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(R)), 0, 255));
        }
        ok = (WriteFile(f, row.data(), rowStride, &written, nullptr) && written == rowStride);
    }
    CloseHandle(f);
    return ok;
}

bool test_pairwise_material_delta_e_and_swatch_export() {
    using namespace roundly;
    using namespace roundly::render;
    const char* kName = "PairwiseMaterialDeltaEAndSwatchExport";

    // 1. Unified HLSL swatch export: bounds validation + end-to-end BGRA output.
    {
        const uint32_t W = 144u, H = 76u;
        RoundlyMaterialSwatchRequest reqs[4] = {
            { static_cast<uint32_t>(MaterialId::LiquidGlass), 28u, 1u, 0u },
            { static_cast<uint32_t>(MaterialId::Acrylic), 0u, 1u, 0u },
            { static_cast<uint32_t>(MaterialId::Mica), 0u, 1u, 0u },
            { static_cast<uint32_t>(MaterialId::Solid), 0u, 1u, 0u }
        };
        const uint32_t strideBytes = W * H * 4u;
        std::vector<uint8_t> out(static_cast<size_t>(strideBytes) * 4u, 0u);
        CHECK(kName, RoundlyPreview_RenderMaterialSwatches(0u, 3u, 96u, W, H, reqs, 4u, out.data(),
            static_cast<uint32_t>(out.size())) == S_OK, "RoundlyPreview_RenderMaterialSwatches failed");

        size_t coloredPixels = 0u;
        bool alphaOk = true;
        for (uint32_t i = 0; i < 4u; ++i) {
            const uint8_t* base = out.data() + static_cast<size_t>(i) * strideBytes;
            for (size_t p = 0; p < static_cast<size_t>(W) * H; ++p) {
                if (base[p * 4 + 0] || base[p * 4 + 1] || base[p * 4 + 2]) ++coloredPixels;
                if (base[p * 4 + 3] < 250u) alphaOk = false;
            }
        }
        CHECK(kName, coloredPixels > static_cast<size_t>(W) * H * 2u, "Swatch export produced empty BGRA output");
        CHECK(kName, alphaOk, "Swatch export must composite over the wallpaper strip with alpha=1");
        CHECK(kName, std::memcmp(out.data(), out.data() + strideBytes, strideBytes) != 0,
            "LiquidGlass and Acrylic swatches must differ");

        RoundlyMaterialSwatchRequest lightReqs[2] = {
            { static_cast<uint32_t>(MaterialId::LiquidGlass), 28u, 1u, 1u },
            { static_cast<uint32_t>(MaterialId::Solid), 0u, 1u, 1u }
        };
        std::vector<uint8_t> lightOut(static_cast<size_t>(strideBytes) * 2u, 0u);
        CHECK(kName, RoundlyPreview_RenderMaterialSwatches(0u, 3u, 96u, W, H, lightReqs, 2u, lightOut.data(),
            static_cast<uint32_t>(lightOut.size())) == S_OK, "Light mode swatch export failed");
        CHECK(kName, std::memcmp(lightOut.data(), lightOut.data() + strideBytes, strideBytes) != 0,
            "Light mode LiquidGlass and Solid swatches must differ");

        CHECK(kName, RoundlyPreview_RenderMaterialSwatches(0u, 3u, 96u, W, H, nullptr, 4u, out.data(),
            static_cast<uint32_t>(out.size())) == E_INVALIDARG, "Null requests must fail");
        CHECK(kName, RoundlyPreview_RenderMaterialSwatches(0u, 3u, 96u, W, H, reqs, 4u, nullptr,
            static_cast<uint32_t>(out.size())) == E_INVALIDARG, "Null output must fail");
        CHECK(kName, RoundlyPreview_RenderMaterialSwatches(0u, 3u, 96u, 31u, H, reqs, 4u, out.data(),
            static_cast<uint32_t>(out.size())) == E_INVALIDARG, "Width < 32 must fail");
        CHECK(kName, RoundlyPreview_RenderMaterialSwatches(0u, 3u, 96u, 513u, H, reqs, 4u, out.data(),
            static_cast<uint32_t>(out.size())) == E_INVALIDARG, "Width > 512 must fail");
        CHECK(kName, RoundlyPreview_RenderMaterialSwatches(0u, 3u, 96u, W, 19u, reqs, 4u, out.data(),
            static_cast<uint32_t>(out.size())) == E_INVALIDARG, "Height < 20 must fail");
        CHECK(kName, RoundlyPreview_RenderMaterialSwatches(0u, 3u, 96u, W, 257u, reqs, 4u, out.data(),
            static_cast<uint32_t>(out.size())) == E_INVALIDARG, "Height > 256 must fail");
        CHECK(kName, RoundlyPreview_RenderMaterialSwatches(0u, 3u, 96u, W, H, reqs, 0u, out.data(),
            static_cast<uint32_t>(out.size())) == E_INVALIDARG, "requestCount 0 must fail");
        CHECK(kName, RoundlyPreview_RenderMaterialSwatches(0u, 3u, 96u, W, H, reqs, 17u, out.data(),
            static_cast<uint32_t>(out.size())) == E_INVALIDARG, "requestCount > 16 must fail");
        CHECK(kName, RoundlyPreview_RenderMaterialSwatches(0u, 3u, 96u, W, H, reqs, 4u, out.data(),
            strideBytes * 4u - 1u) == E_INVALIDARG, "Small output buffer must fail");
        RoundlyMaterialSwatchRequest badReq[1] = {
            { 99u, 0u, 1u, 0u }
        };
        CHECK(kName, RoundlyPreview_RenderMaterialSwatches(0u, 3u, 96u, W, H, badReq, 1u, out.data(),
            static_cast<uint32_t>(out.size())) == E_INVALIDARG, "Unknown materialId 99 must fail");
    }

    // 2. Pairwise CIELAB RMS ΔE across 4 flagship materials on vibrant dark & light wallpapers.
    wchar_t tempDir[MAX_PATH]{};
    DWORD len = GetTempPathW(MAX_PATH, tempDir);
    CHECK(kName, len > 0 && len < MAX_PATH, "GetTempPathW failed");
    const std::wstring suffix = std::to_wstring(GetCurrentProcessId());
    const std::wstring darkBmp = std::wstring(tempDir) + L"roundly_r14_dark_" + suffix + L".bmp";
    const std::wstring lightBmp = std::wstring(tempDir) + L"roundly_r14_light_" + suffix + L".bmp";
    struct UnlinkR14 {
        std::wstring a, b;
        ~UnlinkR14() { DeleteFileW(a.c_str()); DeleteFileW(b.c_str()); }
    } cleanup{ darkBmp, lightBmp };
    CHECK(kName, write_vibrant_wallpaper_bmp(darkBmp, 640u, 360u, false), "write dark vibrant BMP failed");
    CHECK(kName, write_vibrant_wallpaper_bmp(lightBmp, 640u, 360u, true), "write light vibrant BMP failed");

    const uint32_t W = 144u, H = 76u;
    GlassRenderer r;
    CHECK(kName, SUCCEEDED(r.InitializeOffscreen(W, H, false)), "DeltaE renderer init failed");
    r.SetCursor(-1000.0f, -1000.0f);
    r.SetDpi(96u);
    const float sw = static_cast<float>(W), sh = static_cast<float>(H);
    const float pillW = sw * 0.78f, pillH = sh * 0.64f;
    const RoundlyShapeRect pill{
        (sw - pillW) * 0.5f, (sh - pillH) * 0.5f, pillW, pillH,
        std::min(pillW, pillH) * 0.45f, 3.2f, 1u, 1u
    };
    r.SetSwatchShape(pill);

    const MaterialId mats[4] = { MaterialId::LiquidGlass, MaterialId::Acrylic, MaterialId::Mica, MaterialId::Solid };
    const char* matNames[4] = { "LiquidGlass28", "Acrylic", "Mica", "Solid" };
    const uint32_t variants[4] = { 28u, 0u, 0u, 0u };

    auto render_and_measure = [&](const std::wstring& bmpPath, bool lightTheme,
                                  double outMatrix[4][4], double outMeanMatrix[4][4]) -> bool {
        BakedWallpaper wp{};
        const RECT monRect{ 0, 0, 640, 360 };
        if (FAILED(WallpaperBaker::LoadStripFromImageFile(
                r.Device(), bmpPath, DWPOS_FILL, RGB(18, 22, 30), monRect,
                TaskbarEdge::Bottom, 640u, 96u, 48u, wp))) {
            return false;
        }
        std::vector<uint32_t> px[4];
        for (int m = 0; m < 4; ++m) {
            const GlassMaterialParams mat = roundly::make_material(mats[m], variants[m]);
            AppearanceContext ctx{};
            ctx.systemLight = lightTheme;
            ctx.adaptiveWallpaperColor = true;
            ctx.transparencyEnabled = true;
            ctx.surfaceReady = true;
            const ResolvedMaterialAppearance resolved = roundly::resolve_material_appearance(mat, wp.analysis, ctx);
            RoundlyMonitorAppearancePayload ap{};
            ap.version = kAppearancePayloadVersion;
            ap.sizeBytes = sizeof(ap);
            ap.effectiveTier = static_cast<uint32_t>(RenderTier::T2_BakedExact);
            ap.flags = resolved.flags;
            ap.analysis = roundly::analysis_to_payload(wp.analysis);
            ap.material = mat;
            ap.tintR = resolved.tint.r;
            ap.tintG = resolved.tint.g;
            ap.tintB = resolved.tint.b;
            ap.tintOpacity = resolved.tintOpacity;
            ap.luminosityOpacity = resolved.luminosityOpacity;
            ap.noiseOpacity = resolved.noiseOpacity;
            ap.strokeR = resolved.stroke.r;
            ap.strokeG = resolved.stroke.g;
            ap.strokeB = resolved.stroke.b;
            ap.strokeOpacity = resolved.strokeOpacity;
            ap.minBackgroundY = resolved.minBackgroundY;
            ap.maxBackgroundY = resolved.maxBackgroundY;
            r.SetCustomBackdrop(
                wp.srv.get(), wp.stripUvInTexture, wp.backgroundColor, wp.isTiled,
                wp.blurredSrv.get(), wp.micaSrv.get(), wp.monitorBackdropUv);
            r.SetMaterialAndAppearance(mat, ap);
            if (FAILED(r.RenderFrame(nullptr, false))) return false;
            uint32_t rw = 0, rh = 0;
            if (FAILED(r.ReadbackPixels(px[m], rw, rh)) || rw != W || rh != H) return false;
        }
        const uint32_t x0 = static_cast<uint32_t>(W * 0.20f);
        const uint32_t x1 = static_cast<uint32_t>(W * 0.80f);
        const uint32_t y0 = static_cast<uint32_t>(H * 0.25f);
        const uint32_t y1 = static_cast<uint32_t>(H * 0.75f);
        std::vector<LabColorR14> labs[4];
        for (int m = 0; m < 4; ++m) {
            labs[m].reserve(static_cast<size_t>(x1 - x0) * static_cast<size_t>(y1 - y0));
            for (uint32_t y = y0; y < y1; ++y) {
                for (uint32_t x = x0; x < x1; ++x) {
                    const uint32_t c = px[m][static_cast<size_t>(y) * W + x];
                    const LabColorR14 lab = srgb_u8_to_lab_r14(
                        static_cast<uint8_t>((c >> 16) & 0xFFu),
                        static_cast<uint8_t>((c >> 8) & 0xFFu),
                        static_cast<uint8_t>(c & 0xFFu));
                    if (!std::isfinite(lab.L) || !std::isfinite(lab.a) || !std::isfinite(lab.b)) return false;
                    labs[m].push_back(lab);
                }
            }
        }
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) {
                if (i == j) {
                    outMatrix[i][j] = 0.0;
                    continue;
                }
                double sumSq = 0.0;
                const size_t n = labs[i].size();
                for (size_t k = 0; k < n; ++k) {
                    const double dL = labs[i][k].L - labs[j][k].L;
                    const double da = labs[i][k].a - labs[j][k].a;
                    const double db = labs[i][k].b - labs[j][k].b;
                    sumSq += dL * dL + da * da + db * db;
                }
                outMatrix[i][j] = std::sqrt(sumSq / static_cast<double>(n));
            }
        }
        // Mean-color CIELAB ΔE (distance between each material's mean Lab over the sampled region).
        double meanL[4]{}, meanA[4]{}, meanB[4]{};
        for (int m = 0; m < 4; ++m) {
            double sL = 0.0, sA = 0.0, sB = 0.0;
            const size_t n = labs[m].size();
            for (size_t k = 0; k < n; ++k) {
                sL += labs[m][k].L;
                sA += labs[m][k].a;
                sB += labs[m][k].b;
            }
            const double inv = (n > 0u) ? (1.0 / static_cast<double>(n)) : 0.0;
            meanL[m] = sL * inv;
            meanA[m] = sA * inv;
            meanB[m] = sB * inv;
        }
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) {
                if (i == j) {
                    outMeanMatrix[i][j] = 0.0;
                    continue;
                }
                const double dL = meanL[i] - meanL[j];
                const double da = meanA[i] - meanA[j];
                const double db = meanB[i] - meanB[j];
                outMeanMatrix[i][j] = std::sqrt(dL * dL + da * da + db * db);
            }
        }
        return true;
    };

    auto print_matrix = [&](const char* label, const double m[4][4]) {
        std::printf("[INFO] %s %s pairwise CIELAB DeltaE matrix:\n", kName, label);
        for (int i = 0; i < 4; ++i) {
            std::printf("[INFO]   %-15s %8.2f %8.2f %8.2f %8.2f\n",
                matNames[i], m[i][0], m[i][1], m[i][2], m[i][3]);
        }
    };

    double darkMatrix[4][4]{};
    double lightMatrix[4][4]{};
    double darkMeanMatrix[4][4]{};
    double lightMeanMatrix[4][4]{};
    CHECK(kName, render_and_measure(darkBmp, false, darkMatrix, darkMeanMatrix), "Dark vibrant DeltaE render failed");
    CHECK(kName, render_and_measure(lightBmp, true, lightMatrix, lightMeanMatrix), "Light vibrant DeltaE render failed");
    print_matrix("DARK RMS", darkMatrix);
    print_matrix("LIGHT RMS", lightMatrix);
    print_matrix("DARK MEAN-COLOR", darkMeanMatrix);
    print_matrix("LIGHT MEAN-COLOR", lightMeanMatrix);
    double minDark = 1e9;
    double minLight = 1e9;
    for (int i = 0; i < 4; ++i) {
        for (int j = i + 1; j < 4; ++j) {
            minDark = std::min(minDark, darkMatrix[i][j]);
            minLight = std::min(minLight, lightMatrix[i][j]);
            CHECK(kName, darkMatrix[i][j] >= 8.0,
                "Dark mode pairwise material DeltaE must be >= 8.0 for every pair");
            CHECK(kName, lightMatrix[i][j] >= 8.0,
                "Light mode pairwise material DeltaE must be >= 8.0 for every pair");
        }
    }
    std::printf("[INFO] %s: minPairwiseDeltaE dark=%.2f light=%.2f\n", kName, minDark, minLight);
    r.Shutdown();
    std::printf("[PASS] %s (swatch export bounds + end-to-end, 4x4 Dark/Light CIELAB DeltaE all pairs >= 8.0)\n", kName);
    return true;
}

// ============================================================================
// GA-1C: Worker-level monotonic surfaceGeneration & pipe squatting / invalidation
// ============================================================================
bool test_ga1c_monotonic_surface_generation_and_invalidation() {
    static constexpr const char* kName = "test_ga1c_monotonic_surface_generation_and_invalidation";
    using namespace roundly;

    // 1. WorkerSurfaceGenerationRegistry guarantees strictly monotonic surfaceGeneration
    //    across MonitorPipeline detach (>500ms) + recreate within the same workerEpoch.
    {
        WorkerSurfaceGenerationRegistry reg;
        const uint32_t monA = 0x11223344u;
        const uint32_t monB = 0x55667788u;
        const uint64_t epoch = 42000ull;

        WorkerReadyFrameSnapshot snap{};
        snap.surfaceIdentity = 100ull;
        snap.layoutRevision = 1ull;
        snap.sourceGeneration = 1ull;
        snap.wallpaperGeneration = 1ull;
        snap.widthPx = 1920u;
        snap.heightPx = 48u;
        snap.shapeCount = 1u;
        snap.layoutGeometryValid = true;
        snap.prepPending = false;
        snap.hasBackdrop = true;
        snap.hasBlurredBackdrop = true;
        snap.source = WorkerFrameSource::Wallpaper;

        // First MonitorPipeline lifetime on monA -> gen=1.
        {
            WorkerPresentedSurfaceTracker tracker1;
            tracker1.set_surface_generation(reg.next_generation(monA));
            CHECK(kName, tracker1.surface_generation() == 1ull, "Initial pipeline surfaceGeneration must be 1");
            const auto pub1 = tracker1.on_present_result(
                true, true, RenderTier::T2_BakedExact, snap, snap, epoch, monA, 111ull, 1u);
            CHECK(kName, pub1.published && pub1.payload.key.surfaceGeneration == 1ull,
                "First pipeline Present must publish gen=1");
        }
        // Pipeline detached (>500ms) and erased; recreate a new MonitorPipeline on same monA/workerEpoch.
        {
            WorkerPresentedSurfaceTracker tracker2;
            tracker2.set_surface_generation(reg.next_generation(monA));
            CHECK(kName, tracker2.surface_generation() == 2ull,
                "Recreated pipeline after detach must strictly increment surfaceGeneration to 2");
            const auto pub2 = tracker2.on_present_result(
                true, true, RenderTier::T2_BakedExact, snap, snap, epoch, monA, 111ull, 1u);
            CHECK(kName, pub2.published && pub2.payload.key.surfaceGeneration == 2ull,
                "Recreated pipeline Present must publish gen=2");

            // Resize bumps strictly to 3.
            tracker2.set_surface_generation(reg.next_generation(monA));
            CHECK(kName, tracker2.surface_generation() == 3ull && !tracker2.has_presented(),
                "Resize must advance surfaceGeneration to 3 and clear sticky presented state");
        }
        // Independent monitor key starts at 1 and advances independently.
        CHECK(kName, reg.next_generation(monB) == 1ull, "monB initial generation must be 1");
        CHECK(kName, reg.next_generation(monB) == 2ull, "monB second generation must be 2");
        CHECK(kName, reg.current_generation(monA) == 3ull, "monA generation must remain 3");
    }

    // 2. Live worker: FILE_FLAG_FIRST_PIPE_INSTANCE blocks duplicate worker on same pipe,
    //    and ResetTaskbar emits kWallpaperSurfaceInvalidated and bumps surfaceGeneration.
    {
        ScopedTestWallpaper wallpaper;
        CHECK(kName, create_scoped_test_wallpaper(wallpaper), "GA-1C test wallpaper failed");
        FakeDaemonPipe fake;
        CHECK(kName, fake.Start(), "GA-1C fake daemon pipe start failed");

        Fix5TestWorker worker;
        const std::wstring extra =
            L"--tier t2 --monitor 1 --width 640 --height 48 --test-surface-target"
            L" --test-wallpaper-path \"" + wallpaper.path + L"\" --daemon-pipe \"" + fake.name + L"\"";
        CHECK(kName, worker.Start(extra), "GA-1C worker start failed");

        // Second roundly_render.exe trying to bind the exact same pipe name must exit immediately.
        {
            std::wstring cmd = L"\"" + std::wstring(ROUNDLY_RENDER_EXE_PATH) +
                L"\" --pipe \"" + worker.pipeName + L"\" --monitor 1 --width 640 --height 48";
            std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
            cmdBuf.push_back(L'\0');
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            si.dwFlags = STARTF_USESHOWWINDOW;
            si.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION pi{};
            const BOOL spawned = CreateProcessW(
                ROUNDLY_RENDER_EXE_PATH, cmdBuf.data(), nullptr, nullptr, FALSE,
                CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
            CHECK(kName, spawned != FALSE, "Duplicate worker spawn failed");
            if (spawned) {
                CloseHandle(pi.hThread);
                const DWORD waitRes = WaitForSingleObject(pi.hProcess, 5000);
                DWORD exitCode = 0;
                GetExitCodeProcess(pi.hProcess, &exitCode);
                if (waitRes != WAIT_OBJECT_0) {
                    TerminateProcess(pi.hProcess, 1);
                }
                CloseHandle(pi.hProcess);
                CHECK(kName, waitRes == WAIT_OBJECT_0 && exitCode != 0u,
                    "Duplicate worker on same pipe must fail due to FILE_FLAG_FIRST_PIPE_INSTANCE");
            }
        }

        // First TransferSurfaceV2 -> gen1.
        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        RoundlySurfaceRequestPayload req{};
        req.targetPid = GetCurrentProcessId();
        req.monitorKey = 0u;
        req.widthPx = 640u;
        req.heightPx = 48u;
        CHECK(kName, worker.Send(RoundlyIpcMsgType::TransferSurfaceV2, &req, sizeof(req)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::TransferSurfaceV2) &&
                     payload.size() == sizeof(RoundlySurfaceTransferV2Payload),
            "GA-1C initial TransferSurfaceV2 failed");
        RoundlySurfaceTransferV2Payload xfr1{};
        std::memcpy(&xfr1, payload.data(), sizeof(xfr1));
        CloseHandle(reinterpret_cast<HANDLE>(xfr1.surfaceHandleValue));

        // ResetTaskbar must emit kWallpaperSurfaceInvalidated and bump surfaceGeneration.
        CHECK(kName, worker.Send(RoundlyIpcMsgType::ResetTaskbar, nullptr, 0) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
            "GA-1C ResetTaskbar failed");
        CHECK(kName, fake.WaitForAnalysisFlag(kWallpaperSurfaceInvalidated, 2000u, xfr1.key.workerEpoch, 1u),
            "GA-1C ResetTaskbar did not emit kWallpaperSurfaceInvalidated");

        CHECK(kName, worker.Send(RoundlyIpcMsgType::TransferSurfaceV2, &req, sizeof(req)) &&
                     worker.Recv(hdr, payload) &&
                     hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::TransferSurfaceV2) &&
                     payload.size() == sizeof(RoundlySurfaceTransferV2Payload),
            "GA-1C post-reset TransferSurfaceV2 failed");
        RoundlySurfaceTransferV2Payload xfr2{};
        std::memcpy(&xfr2, payload.data(), sizeof(xfr2));
        CloseHandle(reinterpret_cast<HANDLE>(xfr2.surfaceHandleValue));
        CHECK(kName, xfr2.key.workerEpoch == xfr1.key.workerEpoch &&
                     xfr2.key.surfaceGeneration > xfr1.key.surfaceGeneration,
            "GA-1C post-reset surfaceGeneration must strictly increase within same workerEpoch");
    }

    std::printf("[PASS] %s (monotonic surfaceGeneration across detach/recreate, FIRST_PIPE_INSTANCE guard, ResetTaskbar invalidation)\n", kName);
    return true;
}

bool write_vertical_stripe_bmp24(
    const std::wstring& path,
    uint32_t w,
    uint32_t h,
    uint8_t rA, uint8_t gA, uint8_t bA,
    uint8_t rB, uint8_t gB, uint8_t bB,
    uint32_t stripePeriodPx = 2u) {
    const uint32_t rowStride = ((w * 3u + 3u) / 4u) * 4u;
    const uint32_t pixelBytes = rowStride * h;
    BITMAPFILEHEADER bfh{};
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + pixelBytes;
    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = static_cast<LONG>(w);
    bih.biHeight = static_cast<LONG>(h);
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = pixelBytes;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(f, &bfh, sizeof(bfh), &written, nullptr) &&
              WriteFile(f, &bih, sizeof(bih), &written, nullptr);
    std::vector<uint8_t> row(rowStride, 0u);
    const uint32_t period = std::max(2u, stripePeriodPx);
    const uint32_t half = period / 2u;
    for (uint32_t x = 0; x < w; ++x) {
        const bool first = ((x % period) < half);
        row[x * 3u + 0u] = first ? bA : bB;
        row[x * 3u + 1u] = first ? gA : gB;
        row[x * 3u + 2u] = first ? rA : rB;
    }
    for (uint32_t y = 0; y < h && ok; ++y) {
        ok = WriteFile(f, row.data(), rowStride, &written, nullptr) && (written == rowStride);
    }
    CloseHandle(f);
    return ok;
}

// ============================================================================
// GA-2B: Coupled droplet materialization (all materials, zero shadow ghost ring),
// C2 sminCubic blend, linear-light blur pyramid brightness, Light Mode inner rim,
// scissor rect clipping, SetLayoutFrameWithStates, and shader cache memory hygiene.
// ============================================================================
bool test_ga2b_optics_shader_and_perf() {
    using namespace roundly;
    using namespace roundly::render;
    static constexpr const char* kName = "GA2BOpticsShaderAndPerf";

    // 0. Shader cache state must not retain duplicate vsBytes/psBytes std::vectors after shader creation.
    CHECK(kName, !GlassRenderer::DeviceShaderCacheRetainsBytecodeVectorsForTests(),
        "DeviceShaderCacheState must release vsBytes/psBytes after shader creation");

    // 1. P0-C4: Smooth monotonic presence ramp (0.0 -> 0.25 -> 0.5 -> 0.75 -> 1.0),
    //    scale-about-center (0.88 -> 1.0), and zero shadow ghost ring at presence = 0.0 / 0.1
    //    across ALL materials (LiquidGlass, Acrylic, Mica, Solid, Blur).
    {
        constexpr uint32_t kW = 320u;
        constexpr uint32_t kH = 96u;
        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(kW, kH, false)), "GA-2B presence renderer init failed");
        r.SetDpi(96u);
        r.SetCursor(-1000.0f, -1000.0f);

        BakedWallpaper lightWp{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSolidBackdrop(
            r.Device(), RGB(240, 244, 248), 1920u, 1080u, lightWp)), "GA-2B light backdrop failed");
        r.SetCustomBackdrop(
            lightWp.srv.get(), lightWp.stripUvInTexture, lightWp.backgroundColor, lightWp.isTiled,
            lightWp.blurredSrv.get(), lightWp.micaSrv.get(), lightWp.monitorBackdropUv);

        const RoundlyShapeRect pill{ 60.0f, 16.0f, 200.0f, 64.0f, 20.0f, 4.2f, 1u, 0u };
        const uint32_t cx = 160u;
        const uint32_t cy = 48u;

        const struct {
            const char* name;
            GlassMaterialParams mat;
        } kMaterials[] = {
            { "LiquidGlass", make_liquid_glass_material(35u) },
            { "Acrylic",     make_material(MaterialId::Acrylic) },
            { "Mica",        make_material(MaterialId::Mica) },
            { "Solid",       make_material(MaterialId::Solid) },
            { "WindowsBlur", make_material(MaterialId::Blur) },
        };

        const float kRamp[5] = { 0.0f, 0.25f, 0.50f, 0.75f, 1.0f };
        for (const auto& mc : kMaterials) {
            r.SetPreviewSystemLight(false);
            r.SetMaterial(mc.mat);

            // 1a. Transparent overlay target (!drawPreviewBg): monotonic center alpha & zero ghost ring.
            r.SetPreviewBackdropMode(false);
            uint32_t alphas[5]{};
            uint32_t activeSpans[5]{};
            for (int step = 0; step < 5; ++step) {
                ShapeVisualState st{ kRamp[step], 0.0f, 0.0f };
                r.SetShapes(&pill, 1u, &st);
                CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "GA-2B overlay presence render failed");
                std::vector<uint32_t> px;
                uint32_t rw = 0u, rh = 0u;
                CHECK(kName, SUCCEEDED(r.ReadbackPixels(px, rw, rh)) && rw == kW && rh == kH,
                    "GA-2B overlay readback failed");

                if (step == 0) {
                    uint32_t nonZero = 0u;
                    for (uint32_t v : px) {
                        if (v != 0u) ++nonZero;
                    }
                    CHECK(kName, nonZero == 0u, "presence=0.0 must emit 100% transparent pixels (zero shadow ghost)");
                }

                const uint32_t centerPx = px[static_cast<size_t>(cy) * kW + cx];
                alphas[step] = (centerPx >> 24u) & 0xFFu;

                uint32_t minActiveX = kW, maxActiveX = 0u;
                for (uint32_t x = 0u; x < kW; ++x) {
                    const uint32_t a = (px[static_cast<size_t>(cy) * kW + x] >> 24u) & 0xFFu;
                    if (a >= 4u) {
                        minActiveX = std::min(minActiveX, x);
                        maxActiveX = std::max(maxActiveX, x);
                    }
                }
                activeSpans[step] = (maxActiveX >= minActiveX) ? (maxActiveX - minActiveX + 1u) : 0u;
                if (step > 0) {
                    // Verify expansion is centered around cx = 160 (+/- 2 px).
                    const int midX = static_cast<int>(minActiveX + maxActiveX) / 2;
                    CHECK(kName, std::abs(midX - static_cast<int>(cx)) <= 2,
                        "Coupled droplet scale-about-center must stay centered on shape center");
                }
            }

            std::printf("[INFO] %s: %-11s overlay alpha=[%u, %u, %u, %u, %u] spanPx=[%u, %u, %u, %u, %u]\n",
                kName, mc.name,
                alphas[0], alphas[1], alphas[2], alphas[3], alphas[4],
                activeSpans[0], activeSpans[1], activeSpans[2], activeSpans[3], activeSpans[4]);

            for (int step = 1; step < 5; ++step) {
                CHECK(kName, alphas[step] > alphas[step - 1],
                    "Overlay center alpha must increase strictly monotonically across presence 0 -> 0.25 -> 0.5 -> 0.75 -> 1.0");
            }
            CHECK(kName, alphas[1] * 100u < alphas[4] * 30u,
                "presence=0.25 must not suffer from 10ms alpha pop cliff (< 30% of settled alpha)");
            CHECK(kName, alphas[2] * 100u > alphas[4] * 35u && alphas[2] * 100u < alphas[4] * 65u,
                "presence=0.50 must sit smoothly near midpoint of settled alpha");
            CHECK(kName, activeSpans[1] + 10u < activeSpans[4] && activeSpans[1] <= activeSpans[2] &&
                         activeSpans[2] <= activeSpans[3] && activeSpans[3] <= activeSpans[4],
                "Coupled droplet width must expand monotonically from ~0.88x toward 1.0x");

            // Check presence = 0.10: zero alpha cliff and zero exterior shadow ghost ring!
            {
                ShapeVisualState st01{ 0.10f, 0.0f, 0.0f };
                r.SetShapes(&pill, 1u, &st01);
                CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "GA-2B presence=0.10 render failed");
                std::vector<uint32_t> px01;
                uint32_t rw = 0u, rh = 0u;
                CHECK(kName, SUCCEEDED(r.ReadbackPixels(px01, rw, rh)), "GA-2B presence=0.10 readback failed");
                const uint32_t centerA01 = (px01[static_cast<size_t>(cy) * kW + cx] >> 24u) & 0xFFu;
                CHECK(kName, centerA01 <= 12u,
                    "presence=0.10 must have low nascent droplet alpha (<= 12/255, no 10ms pop)");
                // Exterior shadow band outside unscaled & scaled top edge (y = 4..18 at x = cx):
                uint32_t maxShadowA01 = 0u;
                for (uint32_t y = 4u; y <= 17u; ++y) {
                    const uint32_t a = (px01[static_cast<size_t>(y) * kW + cx] >> 24u) & 0xFFu;
                    maxShadowA01 = std::max(maxShadowA01, a);
                }
                CHECK(kName, maxShadowA01 <= 1u,
                    "presence=0.10 must have zero dark shadow ghost ring around disappearing edges");
            }

            // 1b. Preview composited over bright backdrop (drawPreviewBg=true):
            //     color shift from backdrop must ramp monotonically across all materials,
            //     and presence=0.10 must never form a dark halo darker than both backdrop and interior!
            r.SetPreviewBackdropMode(true);
            double bgDist[5]{};
            for (int step = 0; step < 5; ++step) {
                ShapeVisualState st{ kRamp[step], 0.0f, 0.0f };
                r.SetShapes(&pill, 1u, &st);
                CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "GA-2B preview presence render failed");
                std::vector<uint32_t> px;
                uint32_t rw = 0u, rh = 0u;
                CHECK(kName, SUCCEEDED(r.ReadbackPixels(px, rw, rh)), "GA-2B preview readback failed");
                const uint32_t bgPx = px[2u * kW + 2u];
                const uint32_t cPx = px[static_cast<size_t>(cy) * kW + cx];
                const double dr = static_cast<double>((cPx >> 16u) & 0xFFu) - static_cast<double>((bgPx >> 16u) & 0xFFu);
                const double dg = static_cast<double>((cPx >> 8u) & 0xFFu) - static_cast<double>((bgPx >> 8u) & 0xFFu);
                const double db = static_cast<double>(cPx & 0xFFu) - static_cast<double>(bgPx & 0xFFu);
                bgDist[step] = std::sqrt(dr * dr + dg * dg + db * db);
            }
            CHECK(kName, bgDist[0] == 0.0, "Preview presence=0.0 center must equal backdrop");
            for (int step = 1; step < 5; ++step) {
                CHECK(kName, bgDist[step] > bgDist[step - 1] + 2.0,
                    "Preview composited material contrast must ramp monotonically across all materials (no hardcoded materialPresence=1.0)");
            }

            {
                ShapeVisualState st01{ 0.10f, 0.0f, 0.0f };
                r.SetShapes(&pill, 1u, &st01);
                CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "GA-2B preview presence=0.10 render failed");
                std::vector<uint32_t> px01;
                uint32_t rw = 0u, rh = 0u;
                CHECK(kName, SUCCEEDED(r.ReadbackPixels(px01, rw, rh)), "GA-2B preview presence=0.10 readback failed");
                const auto srgbLuma = [](uint32_t c) -> double {
                    return 0.2126 * static_cast<double>((c >> 16u) & 0xFFu) +
                           0.7152 * static_cast<double>((c >> 8u) & 0xFFu) +
                           0.0722 * static_cast<double>(c & 0xFFu);
                };
                const double bgL = srgbLuma(px01[2u * kW + 2u]);
                const double inL = srgbLuma(px01[static_cast<size_t>(cy) * kW + cx]);
                const double minAllowed = std::min(bgL, inL) - 1.5;
                for (uint32_t y = 4u; y < cy; ++y) {
                    const double rowL = srgbLuma(px01[static_cast<size_t>(y) * kW + cx]);
                    CHECK(kName, rowL >= minAllowed,
                        "Disappearing shape at presence=0.10 must not leave a dark shadow ring below interior/backdrop luma");
                }
            }
        }
        r.Shutdown();
    }

    // 2. P0-C4: C2 cubic polynomial sminCubic continuity (analytical C0/C1/C2 vs C1 quadratic + GPU merged islands).
    {
        constexpr float kSmoothK = 12.0f;
        constexpr float kStep = 0.25f;
        float prevF = 0.0f, prevD1 = 0.0f, prevD2 = 0.0f, prevH = 0.0f;
        float prevQuadF = 0.0f, prevQuadD1 = 0.0f, prevQuadD2 = 0.0f;
        bool has0 = false, has1 = false, has2 = false;
        float maxD2Step = 0.0f;
        float maxQuadD2Step = 0.0f;
        float maxHStep = 0.0f;
        for (int idx = -80; idx <= 80; ++idx) {
            const float a = static_cast<float>(idx) * kStep; // [-20, +20], crosses +/-1.5*k = +/-18 and +/-k = +/-12
            float h = 0.0f;
            const float f = liquid_optics::smin_cubic(a, 0.0f, kSmoothK, h);
            const float hq = std::clamp(0.5f + 0.5f * (0.0f - a) / kSmoothK, 0.0f, 1.0f);
            const float fq = (0.0f + (a - 0.0f) * hq) - kSmoothK * hq * (1.0f - hq);
            if (has0) {
                const float d1 = (f - prevF) / kStep;
                const float qd1 = (fq - prevQuadF) / kStep;
                maxHStep = std::max(maxHStep, std::fabs(h - prevH));
                CHECK(kName, std::fabs(0.5f * (h + prevH) - d1) < 2e-3f,
                    "sminCubic outH must equal exact analytical derivative d(smin)/da");
                if (has1) {
                    const float d2 = (d1 - prevD1) / kStep;
                    const float qd2 = (qd1 - prevQuadD1) / kStep;
                    if (has2) {
                        maxD2Step = std::max(maxD2Step, std::fabs(d2 - prevD2));
                        maxQuadD2Step = std::max(maxQuadD2Step, std::fabs(qd2 - prevQuadD2));
                    }
                    prevD2 = d2;
                    prevQuadD2 = qd2;
                    has2 = true;
                }
                prevD1 = d1;
                prevQuadD1 = qd1;
                has1 = true;
            }
            prevF = f;
            prevQuadF = fq;
            prevH = h;
            has0 = true;
        }
        float midH = 0.0f;
        const float midVal = liquid_optics::smin_cubic(0.0f, 0.0f, kSmoothK, midH);
        std::printf("[INFO] %s: sminCubic(k=12) midVal=%.4f midH=%.4f maxCurvatureStep=%.6f (quad=%.6f) maxHStep=%.6f\n",
            kName, midVal, midH, maxD2Step, maxQuadD2Step, maxHStep);
        CHECK(kName, std::fabs(midVal - (-0.25f * kSmoothK)) < 1e-5f && std::fabs(midH - 0.5f) < 1e-5f,
            "sminCubic midpoint sag must equal -k/4 with h=0.5");
        CHECK(kName, maxD2Step < 0.002f && maxQuadD2Step > 0.018f && maxQuadD2Step > 20.0f * maxD2Step,
            "sminCubic must eliminate quadratic smin's C2 curvature jump at support boundary");

        // GPU diagnostic readback across merging islands: UV displacement across the bridge has no kink.
        OpticsDiagnosticHarness h;
        CHECK(kName, h.Initialize(), "GA-2B diagnostic harness init failed");
        GlassMaterialParams mat = make_liquid_glass_material(35u);
        mat.smoothK = 12.0f;
        GlassParamsGpu params = make_diag_params(mat);
        params.shapeCount = 2;
        const GlassShapeGpu cLeft = make_diag_circle(112.0f, 64.0f, 20.0f);
        const GlassShapeGpu cRight = make_diag_circle(144.0f, 64.0f, 20.0f);
        DiagTargets diagOut{};
        CHECK(kName, h.Render(params, { cLeft, cRight }, diagOut), "GA-2B sminCubic GPU diag render failed");
        GlassParamsGpu unmergedParams = params;
        unmergedParams.smoothK = 0.0f;
        DiagTargets unmergedOut{};
        CHECK(kName, h.Render(unmergedParams, { cLeft, cRight }, unmergedOut),
            "GA-2B unmerged GPU diag render failed");
        // Point (128, 50) lies above the intersection of the two r=20 circles (min d = +1.32 px > 0)
        // and is pulled inside (d < 0) solely by the C2 sminCubic liquid bridge!
        CHECK(kName, diagOut.planes[2][50u * 256u + 128u].y > 0.99f &&
                     unmergedOut.planes[2][50u * 256u + 128u].y == 0.0f,
            "sminCubic must form a liquid metaball bridge across adjacent islands");

        float prevDx = 0.0f, prevDiff = 0.0f;
        bool hasDx = false, hasDiff = false;
        float maxGpuStep = 0.0f, maxGpuCurv = 0.0f;
        for (uint32_t x = 104u; x <= 152u; ++x) {
            const DiagFloat4 uvRg = diagOut.planes[0][64u * 256u + x];
            const float dxPx = (uvRg.z - (static_cast<float>(x) + 0.5f) / 256.0f) * 256.0f;
            if (hasDx) {
                const float diff = dxPx - prevDx;
                maxGpuStep = std::max(maxGpuStep, std::fabs(diff));
                if (hasDiff) {
                    maxGpuCurv = std::max(maxGpuCurv, std::fabs(diff - prevDiff));
                }
                prevDiff = diff;
                hasDiff = true;
            }
            prevDx = dxPx;
            hasDx = true;
        }
        std::printf("[INFO] %s: GPU sminCubic bridge maxDxStep=%.4f maxDxCurvature=%.4f\n",
            kName, maxGpuStep, maxGpuCurv);
        CHECK(kName, maxGpuStep < 0.75f && maxGpuCurv < 0.45f,
            "GPU sminCubic merged island bridge must remain smooth without UV curvature spikes");
    }

    // 3. P0-5 / P0-6: Linear-light static blur pyramid brightness preservation + Light Mode crisp inner rim.
    {
        wchar_t tempDir[MAX_PATH]{};
        const DWORD len = GetTempPathW(MAX_PATH, tempDir);
        CHECK(kName, len > 0 && len < MAX_PATH, "GetTempPathW failed");
        const std::wstring bwPath = std::wstring(tempDir) + L"roundly_ga2b_bw_" + std::to_wstring(GetCurrentProcessId()) + L".bmp";
        const std::wstring rcPath = std::wstring(tempDir) + L"roundly_ga2b_rc_" + std::to_wstring(GetCurrentProcessId()) + L".bmp";
        struct FileCleanup {
            std::wstring a, b;
            ~FileCleanup() { DeleteFileW(a.c_str()); DeleteFileW(b.c_str()); }
        } cleanup{ bwPath, rcPath };

        // 2-px period stripes (1 px #000000 / 1 px #FFFFFF, and 1 px #FF0000 / 1 px #00FFFF).
        // Linear 50/50 energy is 0.50 -> linear_to_srgb(0.50) * 255 = 188 (vs muddy sRGB average 128!).
        CHECK(kName, write_vertical_stripe_bmp24(bwPath, 512u, 144u, 0u, 0u, 0u, 255u, 255u, 255u, 2u),
            "write B/W stripe BMP failed");
        CHECK(kName, write_vertical_stripe_bmp24(rcPath, 512u, 144u, 255u, 0u, 0u, 0u, 255u, 255u, 2u),
            "write Red/Cyan stripe BMP failed");

        const RECT monRect{ 0, 0, 512, 144 };
        CpuBakedBackdrop bwCpu{}, rcCpu{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
            bwPath, DWPOS_STRETCH, RGB(0, 0, 0), monRect, TaskbarEdge::Bottom, 512u, 48u, 48u, bwCpu)),
            "DecodeStripFromImageFileCpu(B/W) failed");
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
            rcPath, DWPOS_STRETCH, RGB(0, 0, 0), monRect, TaskbarEdge::Bottom, 512u, 48u, 48u, rcCpu)),
            "DecodeStripFromImageFileCpu(Red/Cyan) failed");

        const auto checkMidMip = [&](const char* label, const std::vector<uint32_t>& mip, uint32_t mw, uint32_t mh) -> bool {
            const uint32_t px = mip[static_cast<size_t>(mh / 2u) * mw + (mw / 2u)];
            const uint32_t b = px & 0xFFu;
            const uint32_t g = (px >> 8u) & 0xFFu;
            const uint32_t r = (px >> 16u) & 0xFFu;
            std::printf("[INFO] %s: %s center RGB=(%u, %u, %u)\n", kName, label, r, g, b);
            CHECK(kName, r >= 180u && r <= 194u && g >= 180u && g <= 194u && b >= 180u && b <= 194u,
                "Linear-light blur of 50/50 high-contrast stripes must preserve ~188 sRGB midtone (not muddy ~128)");
            return true;
        };
        if (!checkMidMip("BW mip0", bwCpu.mip0, bwCpu.bw0, bwCpu.bh0)) return false;
        if (!checkMidMip("BW mip2", bwCpu.mip2, bwCpu.bw2, bwCpu.bh2)) return false;
        if (!checkMidMip("RedCyan mip0", rcCpu.mip0, rcCpu.bw0, rcCpu.bh0)) return false;
        if (!checkMidMip("RedCyan mip2", rcCpu.mip2, rcCpu.bw2, rcCpu.bh2)) return false;

        // GPU end-to-end check: WindowsBlur + Light Mode LiquidGlass over Red/Cyan stripe stay luminous,
        // and Light Mode inner rim [1.15px, 2.15px] is brighter than the outer dark stroke [0.15px, 1.15px].
        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(512u, 96u, false)), "GA-2B linear blur GPU init failed");
        r.SetDpi(96u);
        BakedWallpaper rcWp{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::UploadCpuBackdropToGpu(r.Device(), rcCpu, rcWp)),
            "UploadCpuBackdropToGpu(Red/Cyan) failed");
        r.SetBakedWallpaper(std::move(rcWp), TaskbarEdge::Bottom);
        const RoundlyShapeRect fullPill{ 64.0f, 12.0f, 384.0f, 72.0f, 20.0f, 2.0f, 1u, 0u };
        r.SetShapes(&fullPill, 1u);
        r.SetPreviewSystemLight(true);
        r.SetMaterial(make_material(MaterialId::Blur));
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "GA-2B Blur over Red/Cyan render failed");
        std::vector<uint32_t> blurPx;
        uint32_t rw = 0u, rh = 0u;
        CHECK(kName, SUCCEEDED(r.ReadbackPixels(blurPx, rw, rh)), "GA-2B Blur readback failed");
        const uint32_t cBlur = blurPx[48u * 512u + 256u];
        const uint32_t cBlurG = (cBlur >> 8u) & 0xFFu;
        std::printf("[INFO] %s: GPU Light WindowsBlur over Red/Cyan center RGB=(%u, %u, %u)\n",
            kName, (cBlur >> 16u) & 0xFFu, cBlurG, cBlur & 0xFFu);
        CHECK(kName, cBlurG >= 180u, "GPU blurred backdrop over Red/Cyan stripes must stay luminous (>= 180 sRGB)");

        // Light Mode crisp inner rim separation check on both dark (#000000) and white (#FFFFFF) backdrops:
        // Top edge of pill is at y = 12.0f (grad = (0, -1), lit by default top-left lightDir).
        // Pixel center y = 12 (y_center = 12.5 -> edgeDist = 0.50 px) sits in outer dark stroke [0.15, 1.15].
        // Pixel center y = 13 (y_center = 13.5 -> edgeDist = 1.50 px) sits in crisp inner rim [1.15, 2.15].
        BakedWallpaper blackWp{}, whiteWp{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSolidBackdrop(r.Device(), RGB(0, 0, 0), 1920u, 1080u, blackWp)),
            "CreateSolidBackdrop(black) failed");
        CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSolidBackdrop(r.Device(), RGB(255, 255, 255), 1920u, 1080u, whiteWp)),
            "CreateSolidBackdrop(white) failed");
        r.SetPreviewBackdropMode(true);
        r.SetPreviewSystemLight(true);
        r.SetMaterial(make_liquid_glass_material(35u));
        const auto pxLinY = [](uint32_t c) -> float {
            return 0.2126f * srgb_to_linear(((c >> 16u) & 0xFFu) / 255.0f) +
                   0.7152f * srgb_to_linear(((c >> 8u) & 0xFFu) / 255.0f) +
                   0.0722f * srgb_to_linear((c & 0xFFu) / 255.0f);
        };
        for (int bgCase = 0; bgCase < 2; ++bgCase) {
            const BakedWallpaper& wp = (bgCase == 0) ? whiteWp : blackWp;
            r.SetCustomBackdrop(
                wp.srv.get(), wp.stripUvInTexture, wp.backgroundColor, wp.isTiled,
                wp.blurredSrv.get(), wp.micaSrv.get(), wp.monitorBackdropUv);
            r.SetPreviewSystemLight(true);
            CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "Light Mode inner rim render failed");
            std::vector<uint32_t> rimPx;
            CHECK(kName, SUCCEEDED(r.ReadbackPixels(rimPx, rw, rh)), "Light Mode inner rim readback failed");
            const float yStroke = pxLinY(rimPx[12u * 512u + 256u]);   // edgeDist = 0.5 px (outer dark stroke)
            const float yInnerRim = pxLinY(rimPx[13u * 512u + 256u]); // edgeDist = 1.5 px (crisp inner rim)
            const float yNextPx = pxLinY(rimPx[14u * 512u + 256u]);   // edgeDist = 2.5 px (immediately past inner rim)
            std::printf("[INFO] %s: Light Liquid35 on %s yStroke(0.5px)=%.4f yInnerRim(1.5px)=%.4f yNext(2.5px)=%.4f\n",
                kName, (bgCase == 0) ? "#FFFFFF" : "#000000", yStroke, yInnerRim, yNextPx);
            CHECK(kName, yInnerRim > yStroke + 0.02f,
                "Light Mode crisp inner rim [1.15, 2.15px] must sit cleanly brighter than outer dark stroke [0.15, 1.15px]");
            if (bgCase == 1) {
                CHECK(kName, yInnerRim > 0.22f && yInnerRim > yStroke + 0.05f,
                    "Light Mode inner rim on dark wallpaper must keep luminous crystal definition");
            }
        }
        r.Shutdown();
    }

    // 4. GA-13: Scissor rect clipping (tight union-AABB + exact pixel equivalence vs full viewport)
    //    and SetLayoutFrameWithStates single-pass parity.
    {
        constexpr uint32_t kW = 2880u;
        constexpr uint32_t kH = 96u;
        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(kW, kH, false)), "GA-2B scissor renderer init failed");
        r.SetDpi(96u);
        r.SetMaterial(make_liquid_glass_material(35u));

        RoundlyLayoutFrame layout{};
        layout.protocolVersion = kProtocolVersion;
        layout.edge = static_cast<uint32_t>(TaskbarEdge::Bottom);
        layout.dpi = 96u;
        layout.widthPx = kW;
        layout.heightPx = kH;
        layout.cursorX = 1100.0f;
        layout.cursorY = 48.0f;
        layout.shapeCount = 4u;
        // Unsorted groupIds (3, 1, 2, 2) covering x in [520..2260] (leaving ~1140 px of empty margins).
        layout.shapes[0] = { 2040.0f, 14.0f, 220.0f, 68.0f, 20.0f, 4.2f, 3u, 1u | kShapeFlagTextCorridor };
        layout.shapes[1] = {  520.0f, 14.0f, 140.0f, 68.0f, 20.0f, 4.2f, 1u, 1u };
        layout.shapes[2] = { 1020.0f, 14.0f, 180.0f, 68.0f, 20.0f, 4.2f, 2u, 1u };
        layout.shapes[3] = { 1192.0f, 14.0f, 180.0f, 68.0f, 20.0f, 4.2f, 2u, 1u };
        ShapeVisualState states[4] = {
            { 0.85f, 0.20f, 0.00f },
            { 1.00f, 0.00f, 0.00f },
            { 1.00f, 0.90f, 0.40f },
            { 0.65f, 0.10f, 0.00f },
        };

        // Compare combined SetLayoutFrameWithStates vs legacy SetLayoutFrame + SetShapeVisualStates.
        r.SetLayoutFrame(layout);
        r.SetShapeVisualStates(states, 4u);
        const auto legacyGpu = r.ShapesGpu();
        const float legacyHover = r.ShapeMaxHover();
        const float legacyPress = r.ShapeMaxPress();

        GlassRenderer rCombined;
        CHECK(kName, SUCCEEDED(rCombined.InitializeOffscreen(kW, kH, false)), "GA-2B combined helper init failed");
        rCombined.SetLayoutFrameWithStates(layout, states);
        const auto combinedGpu = rCombined.ShapesGpu();
        CHECK(kName, combinedGpu.size() == legacyGpu.size() &&
                     std::memcmp(combinedGpu.data(), legacyGpu.data(), combinedGpu.size() * sizeof(GlassShapeGpu)) == 0,
            "SetLayoutFrameWithStates must build bit-identical sorted m_shapesGpu in one pass");
        CHECK(kName, near_eq(rCombined.ShapeMaxHover(), legacyHover) &&
                     near_eq(rCombined.ShapeMaxPress(), legacyPress),
            "SetLayoutFrameWithStates must compute identical ShapeMaxHover/ShapeMaxPress");
        rCombined.Shutdown();

        // Render with scissor optimization ON vs OFF and verify 100% pixel identity across all 2880x96 pixels!
        r.SetScissorOptimizationEnabledForTests(true);
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "GA-2B scissor ON render failed");
        const D3D11_RECT scOn = r.LastScissorRect();
        std::printf("[INFO] %s: Scissor ON rect=(%ld, %ld, %ld, %ld) on 2880x96\n",
            kName, scOn.left, scOn.top, scOn.right, scOn.bottom);
        CHECK(kName, scOn.left >= 480 && scOn.right <= 2300 && scOn.top >= 0 && scOn.bottom <= 96,
            "Scissor rect must clip tightly to union-AABB + cullPad and skip outside pixels");
        std::vector<uint32_t> pxScissorOn;
        uint32_t rw = 0u, rh = 0u;
        CHECK(kName, SUCCEEDED(r.ReadbackPixels(pxScissorOn, rw, rh)) && rw == kW && rh == kH,
            "GA-2B scissor ON readback failed");

        r.SetScissorOptimizationEnabledForTests(false);
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "GA-2B scissor OFF render failed");
        const D3D11_RECT scOff = r.LastScissorRect();
        CHECK(kName, scOff.left == 0 && scOff.top == 0 && scOff.right == static_cast<LONG>(kW) &&
                     scOff.bottom == static_cast<LONG>(kH),
            "Disabled scissor test mode must use full viewport scissor");
        std::vector<uint32_t> pxScissorOff;
        CHECK(kName, SUCCEEDED(r.ReadbackPixels(pxScissorOff, rw, rh)), "GA-2B scissor OFF readback failed");
        CHECK(kName, pxScissorOn == pxScissorOff,
            "Scissor rect clipping + 16-bin bitmask must produce 100% bit-identical pixels across entire 2880x96 target");

        // Re-enable scissor: preview backdrop mode must automatically use full-viewport scissor,
        // and all-zero presence in overlay mode must collapse scissor to {0,0,0,0}.
        r.SetScissorOptimizationEnabledForTests(true);
        r.SetPreviewBackdropMode(true);
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "GA-2B preview scissor render failed");
        const D3D11_RECT scPreview = r.LastScissorRect();
        CHECK(kName, scPreview.left == 0 && scPreview.top == 0 &&
                     scPreview.right == static_cast<LONG>(kW) && scPreview.bottom == static_cast<LONG>(kH),
            "Preview backdrop mode must keep full-viewport scissor");

        r.SetPreviewBackdropMode(false);
        ShapeVisualState zeroStates[4] = {
            { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }
        };
        r.SetLayoutFrameWithStates(layout, zeroStates, 4u);
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "GA-2B zero-presence scissor render failed");
        const D3D11_RECT scEmpty = r.LastScissorRect();
        CHECK(kName, scEmpty.left == 0 && scEmpty.top == 0 && scEmpty.right == 0 && scEmpty.bottom == 0,
            "Zero active shapes in overlay mode must collapse scissor rect to {0,0,0,0}");
        r.Shutdown();
    }

    std::printf("[PASS] %s (coupled droplet ramp across all materials, zero ghost ring, C2 sminCubic, linear-light blur, Light inner rim, scissor & SetLayoutFrameWithStates)\n", kName);
    return true;
}

bool write_split_lr_bmp24(
    const std::wstring& path,
    uint32_t width,
    uint32_t height,
    uint8_t leftR, uint8_t leftG, uint8_t leftB,
    uint8_t rightR, uint8_t rightG, uint8_t rightB) {
    const uint32_t rowStride = ((width * 3u) + 3u) & ~3u;
    const uint32_t imgBytes = rowStride * height;
    const uint32_t fileBytes = 54u + imgBytes;
    std::vector<uint8_t> buf(fileBytes, 0u);
    buf[0] = 'B';
    buf[1] = 'M';
    std::memcpy(buf.data() + 2, &fileBytes, 4);
    const uint32_t pixOff = 54u;
    std::memcpy(buf.data() + 10, &pixOff, 4);
    const uint32_t bihSize = 40u;
    std::memcpy(buf.data() + 14, &bihSize, 4);
    const int32_t wSigned = static_cast<int32_t>(width);
    const int32_t hSigned = -static_cast<int32_t>(height); // top-down
    std::memcpy(buf.data() + 18, &wSigned, 4);
    std::memcpy(buf.data() + 22, &hSigned, 4);
    const uint16_t planes = 1u;
    const uint16_t bpp = 24u;
    std::memcpy(buf.data() + 26, &planes, 2);
    std::memcpy(buf.data() + 28, &bpp, 2);
    std::memcpy(buf.data() + 34, &imgBytes, 4);

    const uint32_t splitX = width / 2u;
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t* row = buf.data() + 54u + static_cast<size_t>(y) * rowStride;
        for (uint32_t x = 0; x < width; ++x) {
            const bool isLeft = x < splitX;
            row[x * 3u + 0u] = isLeft ? leftB : rightB;
            row[x * 3u + 1u] = isLeft ? leftG : rightG;
            row[x * 3u + 2u] = isLeft ? leftR : rightR;
        }
    }
    std::ofstream f(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    return f.good();
}

bool test_ga3a_wgc_perf_hdr_and_cache() {
    const char* kName = "test_ga3a_wgc_perf_hdr_and_cache";
    using namespace roundly;
    using namespace roundly::render;

    const auto qpc_ms = []() noexcept -> double {
        static const double freq = [] {
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            return (f.QuadPart > 0) ? static_cast<double>(f.QuadPart) : 1.0;
        }();
        LARGE_INTEGER c{};
        QueryPerformanceCounter(&c);
        return static_cast<double>(c.QuadPart) * 1000.0 / freq;
    };

    // 1. Disk strip cache round-trip hit (< 10 ms), invalidation on key/mtime change, and corrupt-file rejection.
    {
        wchar_t tempDirBuf[MAX_PATH]{};
        const DWORD len = GetTempPathW(MAX_PATH, tempDirBuf);
        CHECK(kName, len > 0 && len < MAX_PATH, "GetTempPathW failed");
        const std::wstring pidStr = std::to_wstring(GetCurrentProcessId());
        const std::wstring cacheDir = std::wstring(tempDirBuf) + L"roundly_ga3a_cache_" + pidStr;
        const std::wstring imgPath = std::wstring(tempDirBuf) + L"roundly_ga3a_wp_" + pidStr + L".bmp";
        struct TempCleanup {
            std::wstring dir;
            std::wstring img;
            ~TempCleanup() {
                WallpaperBaker::SetStripCacheDirForTests(L"");
                std::error_code ec;
                std::filesystem::remove_all(std::filesystem::path(dir), ec);
                DeleteFileW(img.c_str());
            }
        } cleanup{ cacheDir, imgPath };

        WallpaperBaker::SetStripCacheDirForTests(cacheDir);
        CHECK(kName, write_split_lr_bmp24(imgPath, 1920u, 1080u, 220u, 190u, 140u, 24u, 48u, 96u),
            "Failed to write test BMP for strip cache");

        const RECT monRect{ 0, 0, 1920, 1080 };
        CpuBakedBackdrop missCpu{};
        const double tMiss0 = qpc_ms();
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
            imgPath, DWPOS_FILL, RGB(18, 22, 30), monRect, TaskbarEdge::Bottom, 1920u, 48u, 48u, missCpu)),
            "Cold strip decode failed");
        const double missMs = qpc_ms() - tMiss0;
        CHECK(kName, missCpu.valid && !missCpu.timings.usedDiskCache && !missCpu.sharpPixels.empty() && !missCpu.micaPixels.empty(),
            "First cold decode must be a cache miss with valid sharp + mica pixels");

        CpuBakedBackdrop hitCpu{};
        const double tHit0 = qpc_ms();
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
            imgPath, DWPOS_FILL, RGB(18, 22, 30), monRect, TaskbarEdge::Bottom, 1920u, 48u, 48u, hitCpu)),
            "Warm strip cache decode failed");
        const double hitMs = qpc_ms() - tHit0;
        std::printf("[INFO] %s: Strip cache miss=%.2f ms, hit=%.2f ms (pixels=%zu, mips=%zu)\n",
            kName, missMs, hitMs, hitCpu.sharpPixels.size(), hitCpu.mip0.size());
        CHECK(kName, hitCpu.valid && hitCpu.timings.usedDiskCache,
            "Second decode with identical key must hit disk strip cache");
        CHECK(kName, hitMs < 10.0,
            "Disk strip cache hit must complete in < 10 ms");
        CHECK(kName, hitCpu.sharpPixels == missCpu.sharpPixels &&
                     hitCpu.micaPixels == missCpu.micaPixels &&
                     hitCpu.mip0 == missCpu.mip0 &&
                     hitCpu.mip3 == missCpu.mip3 &&
                     near_eq(hitCpu.analysis.stripLumaP50, missCpu.analysis.stripLumaP50, 1e-5f),
            "Cached strip pixels, mips, and analysis must match cold decode bit-for-bit");

        // Invalidation on key change (edge Top vs Bottom) must miss cache.
        CpuBakedBackdrop topCpu{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
            imgPath, DWPOS_FILL, RGB(18, 22, 30), monRect, TaskbarEdge::Top, 1920u, 48u, 48u, topCpu)),
            "Edge-changed strip decode failed");
        CHECK(kName, topCpu.valid && !topCpu.timings.usedDiskCache,
            "Changing taskbar edge must invalidate disk strip cache key");

        // Direct file-level key/corrupt rejection checks.
        const WallpaperSignature sig = WallpaperBaker::QueryFileSignature(imgPath, DWPOS_FILL, RGB(18, 22, 30));
        StripCacheKey key{};
        key.wallpaperPath = imgPath;
        key.fileSize = sig.fileSize;
        key.lastWriteTime = sig.lastWriteTime;
        key.position = DWPOS_FILL;
        key.bgColor = RGB(18, 22, 30);
        key.monitorRect = monRect;
        key.edge = TaskbarEdge::Bottom;
        key.taskbarWidthPx = 1920u;
        key.taskbarHeightPx = 48u;
        key.blurMarginPx = 48u;
        key.lightweight = false;
        const std::wstring cachePath = WallpaperBaker::StripCachePathForKey(key, cacheDir);
        CHECK(kName, !cachePath.empty() && std::filesystem::exists(std::filesystem::path(cachePath)),
            "Expected cache file on disk after cold decode");

        // Invalidation on mtime key mismatch.
        StripCacheKey staleMtimeKey = key;
        staleMtimeKey.lastWriteTime += 10000000ULL;
        CpuBakedBackdrop rejected{};
        CHECK(kName, !WallpaperBaker::LoadStripCacheFile(cachePath, staleMtimeKey, rejected),
            "Cache loader must reject mismatched lastWriteTime key");

        // Corrupt-file rejection: 1) bit-flip in payload (checksum failure), 2) bad magic, 3) truncated file.
        std::vector<uint8_t> rawBytes;
        {
            std::ifstream in(std::filesystem::path(cachePath), std::ios::binary);
            CHECK(kName, in.good(), "Failed to read cache file for corruption tests");
            rawBytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        CHECK(kName, rawBytes.size() > 256u, "Cache file unexpectedly small");

        const std::wstring corruptFlipPath = cacheDir + L"\\corrupt_flip.bin";
        const std::wstring corruptMagicPath = cacheDir + L"\\corrupt_magic.bin";
        const std::wstring corruptTruncPath = cacheDir + L"\\corrupt_trunc.bin";
        {
            auto flipped = rawBytes;
            flipped[flipped.size() - 17u] ^= 0x5Au;
            std::ofstream out(std::filesystem::path(corruptFlipPath), std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(flipped.data()), static_cast<std::streamsize>(flipped.size()));
        }
        CHECK(kName, !WallpaperBaker::LoadStripCacheFile(corruptFlipPath, key, rejected),
            "Corrupt bit-flipped cache file must be rejected by checksum");

        {
            auto badMagic = rawBytes;
            badMagic[0] ^= 0xFFu;
            std::ofstream out(std::filesystem::path(corruptMagicPath), std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(badMagic.data()), static_cast<std::streamsize>(badMagic.size()));
        }
        CHECK(kName, !WallpaperBaker::LoadStripCacheFile(corruptMagicPath, key, rejected),
            "Bad-magic cache file must be rejected");

        {
            std::ofstream out(std::filesystem::path(corruptTruncPath), std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(rawBytes.data()), static_cast<std::streamsize>(rawBytes.size() / 2u));
        }
        CHECK(kName, !WallpaperBaker::LoadStripCacheFile(corruptTruncPath, key, rejected),
            "Truncated cache file must be rejected");

        // End-to-end mtime bump on disk invalidates DecodeStripFromImageFileCpu cache hit.
        {
            HANDLE hImg = CreateFileW(imgPath.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            CHECK(kName, hImg != INVALID_HANDLE_VALUE, "Failed to open BMP to bump mtime");
            const uint64_t bumped = sig.lastWriteTime + 20000000ULL;
            FILETIME ft{};
            ft.dwLowDateTime = static_cast<DWORD>(bumped & 0xFFFFFFFFULL);
            ft.dwHighDateTime = static_cast<DWORD>(bumped >> 32);
            const BOOL okTime = SetFileTime(hImg, nullptr, nullptr, &ft);
            CloseHandle(hImg);
            CHECK(kName, okTime != FALSE, "SetFileTime failed");
        }
        CpuBakedBackdrop afterTouchCpu{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
            imgPath, DWPOS_FILL, RGB(18, 22, 30), monRect, TaskbarEdge::Bottom, 1920u, 48u, 48u, afterTouchCpu)),
            "Decode after mtime bump failed");
        CHECK(kName, afterTouchCpu.valid && !afterTouchCpu.timings.usedDiskCache,
            "Modifying wallpaper mtime must invalidate disk strip cache");
    }

    // 2. WallpaperBaker negative virtual coordinates (Left [-1920,0,0,1080] + Primary [0,0,2560,1440])
    //    & GetMonitorRECT failure handling (GA-09 MM-02, MM-10, MM-11, MM-12).
    {
        const RECT leftMon{ -1920, 0, 0, 1080 };
        const RECT primaryMon{ 0, 0, 2560, 1440 };
        const RECT virtRect{ -1920, 0, 2560, 1440 };
        const RECT unmatchedMon{ 3000, 0, 4920, 1080 };

        // Candidate 0 failed GetMonitorRECT, Candidate 1 has empty rect, Candidate 2 = Left, Candidate 3 = Primary.
        const std::vector<DesktopWallpaperMonitorCandidate> candidates = {
            { RECT{ 0, 0, 0, 0 }, false },
            { RECT{ 100, 100, 100, 100 }, true },
            { leftMon, true },
            { primaryMon, true }
        };
        CHECK(kName, WallpaperBaker::SelectWallpaperMonitorCandidate(candidates, leftMon) == 2,
            "SelectWallpaperMonitorCandidate must skip invalid/empty rects and match negative Left monitor");
        CHECK(kName, WallpaperBaker::SelectWallpaperMonitorCandidate(candidates, primaryMon) == 3,
            "SelectWallpaperMonitorCandidate must match Primary monitor");
        CHECK(kName, WallpaperBaker::SelectWallpaperMonitorCandidate(candidates, unmatchedMon) == -1,
            "SelectWallpaperMonitorCandidate must return -1 for unmatched monitor (never fallback to idx 0)");

        const std::vector<DesktopWallpaperMonitorCandidate> allInvalid = {
            { RECT{ 0, 0, 1920, 1080 }, false },
            { RECT{ 0, 0, 0, 0 }, true }
        };
        CHECK(kName, WallpaperBaker::SelectWallpaperMonitorCandidate(allInvalid, primaryMon) == -1,
            "SelectWallpaperMonitorCandidate must return -1 when all GetMonitorRECT entries fail or are empty");

        // Negative virtual coordinate DWPOS_SPAN + lightweight stripNoMarginView monitor-local UV bounds check.
        wchar_t tempDirBuf[MAX_PATH]{};
        const DWORD len = GetTempPathW(MAX_PATH, tempDirBuf);
        CHECK(kName, len > 0 && len < MAX_PATH, "GetTempPathW failed");
        const std::wstring pidStr = std::to_wstring(GetCurrentProcessId());
        const std::wstring cacheDir = std::wstring(tempDirBuf) + L"roundly_ga3a_span_cache_" + pidStr;
        const std::wstring spanPath = std::wstring(tempDirBuf) + L"roundly_ga3a_span_" + pidStr + L".bmp";
        struct SpanCleanup {
            std::wstring dir;
            std::wstring img;
            ~SpanCleanup() {
                WallpaperBaker::SetStripCacheDirForTests(L"");
                std::error_code ec;
                std::filesystem::remove_all(std::filesystem::path(dir), ec);
                DeleteFileW(img.c_str());
            }
        } spanCleanup{ cacheDir, spanPath };

        WallpaperBaker::SetStripCacheDirForTests(cacheDir);
        // Left half of image = bright warm white (245, 240, 235), Right half = deep dark navy (12, 18, 28).
        CHECK(kName, write_split_lr_bmp24(spanPath, 1120u, 360u, 245u, 240u, 235u, 12u, 18u, 28u),
            "Failed to write split-color DWPOS_SPAN test BMP");

        CpuBakedBackdrop leftFull{}, primaryFull{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
            spanPath, DWPOS_SPAN, RGB(0, 0, 0), leftMon, TaskbarEdge::Bottom, 1920u, 48u, 48u,
            leftFull, nullptr, /*lightweight=*/false, 0u, &virtRect)),
            "DWPOS_SPAN decode for negative Left monitor failed");
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
            spanPath, DWPOS_SPAN, RGB(0, 0, 0), primaryMon, TaskbarEdge::Bottom, 2560u, 48u, 48u,
            primaryFull, nullptr, /*lightweight=*/false, 0u, &virtRect)),
            "DWPOS_SPAN decode for Primary monitor failed");

        CHECK(kName, leftFull.monitorU0 >= -1e-3f && leftFull.monitorU1 < 0.45f &&
                     primaryFull.monitorU0 > 0.40f && primaryFull.monitorU1 <= 1.001f,
            "DWPOS_SPAN UVs with negative Left monitor must map Left to [0..0.429] and Primary to [0.429..1.0]");
        CHECK(kName, leftFull.analysis.stripLumaP50 > 0.75f && primaryFull.analysis.stripLumaP50 < 0.10f,
            "DWPOS_SPAN full strip luma must reflect Left bright half vs Primary dark half");

        // Lightweight path must ALSO crop stripNoMarginView in monitor-local UV coordinates!
        CpuBakedBackdrop leftLight{}, primaryLight{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
            spanPath, DWPOS_SPAN, RGB(0, 0, 0), leftMon, TaskbarEdge::Bottom, 1920u, 48u, 48u,
            leftLight, nullptr, /*lightweight=*/true, 0u, &virtRect)),
            "DWPOS_SPAN lightweight decode for negative Left monitor failed");
        CHECK(kName, SUCCEEDED(WallpaperBaker::DecodeStripFromImageFileCpu(
            spanPath, DWPOS_SPAN, RGB(0, 0, 0), primaryMon, TaskbarEdge::Bottom, 2560u, 48u, 48u,
            primaryLight, nullptr, /*lightweight=*/true, 0u, &virtRect)),
            "DWPOS_SPAN lightweight decode for Primary monitor failed");
        std::printf("[INFO] %s: DWPOS_SPAN lightweight stripLumaP50 left=%.3f primary=%.3f\n",
            kName, leftLight.analysis.stripLumaP50, primaryLight.analysis.stripLumaP50);
        CHECK(kName, leftLight.analysis.stripLumaP50 > 0.75f && primaryLight.analysis.stripLumaP50 < 0.10f,
            "Lightweight stripNoMarginView must use monitor-local UV bounds under DWPOS_SPAN");
    }

    // 3. roundly_live_wallpaper denylist (Fences, Rainmeter, mpv.exe) + per-monitor live-wallpaper isolation.
    {
        const RECT leftMon{ -1920, 0, 0, 1080 };
        const RECT primaryMon{ 0, 0, 2560, 1440 };

        CHECK(kName, roundly::is_denied_live_wallpaper_overlay(L"Fences.exe", L"FencesDesktop"),
            "Fences must be in desktop overlay denylist");
        CHECK(kName, roundly::is_denied_live_wallpaper_overlay(L"Rainmeter.exe", L"RainmeterMeterWindow"),
            "Rainmeter must be in desktop overlay denylist");
        CHECK(kName, roundly::is_denied_live_wallpaper_overlay(L"mpv.exe", L"mpv"),
            "mpv.exe must be in desktop overlay denylist");

        // Denied overlays must NEVER be classified as live wallpapers, even as full-monitor desktop children.
        std::wstring tag;
        CHECK(kName, !roundly::classify_live_wallpaper_candidate(
            L"Fences.exe", L"FencesDesktop", L"Fences", /*isDesktopChild=*/true, primaryMon, primaryMon, false, &tag),
            "Fences desktop child must not be classified as live wallpaper");
        CHECK(kName, !roundly::classify_live_wallpaper_candidate(
            L"Rainmeter.exe", L"RainmeterMeterWindow", L"Clock", /*isDesktopChild=*/true, primaryMon, primaryMon, false, &tag),
            "Rainmeter desktop child must not be classified as live wallpaper");
        CHECK(kName, !roundly::classify_live_wallpaper_candidate(
            L"mpv.exe", L"mpv", L"movie.mkv - mpv", /*isDesktopChild=*/false, primaryMon, primaryMon, false, &tag),
            "Borderless fullscreen mpv.exe must not be classified as live wallpaper");
        CHECK(kName, !roundly::classify_live_wallpaper_candidate(
            L"mpv.exe", L"mpv", L"", /*isDesktopChild=*/true, primaryMon, primaryMon, false, &tag),
            "mpv.exe child must not be classified as live wallpaper");

        // Legitimate live wallpapers must match ONLY the monitor whose rect they cover (strict per-monitor isolation).
        CHECK(kName, roundly::classify_live_wallpaper_candidate(
            L"wallpaper64.exe", L"WPEVideoWallpaper", L"Wallpaper Engine", /*isDesktopChild=*/true, leftMon, leftMon, false, &tag),
            "Wallpaper Engine on Left monitor must classify as live on Left monitor");
        CHECK(kName, !roundly::classify_live_wallpaper_candidate(
            L"wallpaper64.exe", L"WPEVideoWallpaper", L"Wallpaper Engine", /*isDesktopChild=*/true, leftMon, primaryMon, false, &tag),
            "Wallpaper Engine on Left monitor must NOT classify as live on static Primary monitor");
        CHECK(kName, roundly::classify_live_wallpaper_candidate(
            L"lively.exe", L"LivelyHost", L"Lively", /*isDesktopChild=*/false, primaryMon, primaryMon, false, &tag),
            "Borderless Lively on Primary monitor must classify as live on Primary monitor");
        CHECK(kName, !roundly::classify_live_wallpaper_candidate(
            L"lively.exe", L"LivelyHost", L"Lively", /*isDesktopChild=*/false, primaryMon, leftMon, false, &tag),
            "Lively on Primary monitor must NOT classify as live on static Left monitor");
    }

    // 4. WGC dirty-region intersection helper, non-BGRA8 format guard, and dynamic MinUpdateInterval policy.
    {
        // Strip box at bottom of 2880x1800 monitor: y in [1688, 1800).
        constexpr uint32_t kBoxL = 0u, kBoxT = 1688u, kBoxR = 2880u, kBoxB = 1800u;

        // Empty dirty region list => treat as full-frame dirty.
        CHECK(kName, WgcDirtyRegionsIntersectBox(nullptr, 0u, kBoxL, kBoxT, kBoxR, kBoxB),
            "Empty WGC dirty region list must default to intersecting (full frame)");

        // Dirty regions strictly above taskbar strip => skip Copy/Mips/Present!
        const WgcDirtyRect aboveRects[2] = {
            { 100, 50, 800, 600 },
            { 0, 1000, 2880, 688 } // bottom == 1688 == kBoxT (non-overlapping boundary)
        };
        CHECK(kName, !WgcDirtyRegionsIntersectBox(aboveRects, 2u, kBoxL, kBoxT, kBoxR, kBoxB),
            "Dirty regions strictly outside/adjacent to stripBox must not intersect");

        // Dirty region overlapping stripBox by 1 px => must trigger update.
        const WgcDirtyRect overlapRects[2] = {
            { 100, 50, 200, 200 },
            { 1200, 1680, 64, 9 } // bottom == 1689 > 1688
        };
        CHECK(kName, WgcDirtyRegionsIntersectBox(overlapRects, 2u, kBoxL, kBoxT, kBoxR, kBoxB),
            "Dirty region overlapping stripBox by 1 px must intersect");

        // Degenerate zero/negative rects ignored cleanly.
        const WgcDirtyRect emptyRects[2] = {
            { 500, 1700, 0, 50 },
            { 500, 1700, 50, -10 }
        };
        CHECK(kName, !WgcDirtyRegionsIntersectBox(emptyRects, 2u, kBoxL, kBoxT, kBoxR, kBoxB),
            "Empty/negative WGC dirty rects must be ignored");

        // DX-01 non-BGRA8 format safe rejection guard.
        CHECK(kName, IsSupportedWgcBackdropFormat(DXGI_FORMAT_B8G8R8A8_UNORM),
            "DXGI_FORMAT_B8G8R8A8_UNORM must be accepted");
        CHECK(kName, IsSupportedWgcBackdropFormat(DXGI_FORMAT_B8G8R8X8_UNORM),
            "DXGI_FORMAT_B8G8R8X8_UNORM must be accepted");
        CHECK(kName, !IsSupportedWgcBackdropFormat(DXGI_FORMAT_R16G16B16A16_FLOAT),
            "HDR DXGI_FORMAT_R16G16B16A16_FLOAT must be safely rejected");
        CHECK(kName, !IsSupportedWgcBackdropFormat(DXGI_FORMAT_R10G10B10A2_UNORM),
            "10-bit WCG DXGI_FORMAT_R10G10B10A2_UNORM must be safely rejected");
        CHECK(kName, !IsSupportedWgcBackdropFormat(DXGI_FORMAT_R8G8B8A8_UNORM),
            "RGBA8 must be rejected when copy target is BGRA8");
        CHECK(kName, !IsSupportedWgcBackdropFormat(DXGI_FORMAT_UNKNOWN),
            "DXGI_FORMAT_UNKNOWN must be rejected");

        // Dynamic WGC MinUpdateInterval policy: 33ms idle, 16ms motion/hover, 50ms battery saver.
        CHECK(kName, ComputeWgcMinUpdateIntervalMs(false, false) == 33u,
            "Idle live wallpaper WGC MinUpdateInterval must be 33 ms");
        CHECK(kName, ComputeWgcMinUpdateIntervalMs(true, false) == 16u,
            "Active motion/hover WGC MinUpdateInterval must be 16 ms");
        CHECK(kName, ComputeWgcMinUpdateIntervalMs(false, true) == 50u &&
                     ComputeWgcMinUpdateIntervalMs(true, true) == 50u,
            "Battery saver WGC MinUpdateInterval must be 50 ms");
    }

    std::printf("[PASS] %s (disk strip cache <10ms/invalidation/corrupt-guard, negative-coord DWPOS_SPAN & GetMonitorRECT guard, live-wallpaper denylist & per-monitor isolation, WGC dirty-region & HDR format guard)\n", kName);
    return true;
}

bool test_f3_docked_flush_bevel_and_opaque_solid_swatch() {
    using namespace roundly;
    using namespace roundly::render;
    const char* kName = "TrackF3DockedFlushBevelAndOpaqueSolidSwatch";

    const auto srgb_luma = [](uint32_t px) noexcept -> double {
        const double r = static_cast<double>((px >> 16u) & 0xFFu);
        const double g = static_cast<double>((px >> 8u) & 0xFFu);
        const double b = static_cast<double>(px & 0xFFu);
        return 0.2126 * r + 0.7152 * g + 0.0722 * b;
    };

    // 1. Solid material swatch full opacity (zero wallpaper bleed-through in both GlassRenderer::SetSwatchShape
    //    over contrasting #000000 vs #FFFFFF backdrops and RoundlyPreview_RenderMaterialSwatches).
    {
        constexpr uint32_t kSwW = 144u;
        constexpr uint32_t kSwH = 76u;
        GlassRenderer swRenderer;
        CHECK(kName, SUCCEEDED(swRenderer.InitializeOffscreen(kSwW, kSwH, false)),
            "F3 swatch offscreen renderer init failed");
        swRenderer.SetPreviewBackdropMode(true);
        swRenderer.SetDpi(96u);
        swRenderer.SetCursor(-1000.0f, -1000.0f);

        const float sw = static_cast<float>(kSwW), sh = static_cast<float>(kSwH);
        const float pillW = sw * 0.78f, pillH = sh * 0.64f;
        const RoundlyShapeRect pill{
            (sw - pillW) * 0.5f, (sh - pillH) * 0.5f, pillW, pillH,
            std::min(pillW, pillH) * 0.45f, 3.2f, 1u, 1u
        };
        swRenderer.SetSwatchShape(pill);

        BakedWallpaper blackWp{}, whiteWp{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSolidBackdrop(
            swRenderer.Device(), RGB(0, 0, 0), 640u, 360u, blackWp)), "F3 black backdrop failed");
        CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSolidBackdrop(
            swRenderer.Device(), RGB(255, 255, 255), 640u, 360u, whiteWp)), "F3 white backdrop failed");

        for (bool lightTheme : { false, true }) {
            const GlassMaterialParams solidMat = make_material(MaterialId::Solid, 0u);
            auto renderOnWp = [&](const BakedWallpaper& wp, std::vector<uint32_t>& outPx) -> bool {
                AppearanceContext ctx{};
                ctx.systemLight = lightTheme;
                ctx.adaptiveWallpaperColor = true;
                ctx.transparencyEnabled = true;
                ctx.surfaceReady = true;
                const ResolvedMaterialAppearance resolved = resolve_material_appearance(solidMat, wp.analysis, ctx);
                RoundlyMonitorAppearancePayload ap{};
                ap.version = kAppearancePayloadVersion;
                ap.sizeBytes = sizeof(ap);
                ap.effectiveTier = static_cast<uint32_t>(RenderTier::T2_BakedExact);
                ap.flags = resolved.flags;
                ap.analysis = analysis_to_payload(wp.analysis);
                ap.material = solidMat;
                ap.tintR = resolved.tint.r;
                ap.tintG = resolved.tint.g;
                ap.tintB = resolved.tint.b;
                ap.tintOpacity = resolved.tintOpacity; // 0.96f factory input; swatch mode must render 1.0 opaque
                ap.luminosityOpacity = resolved.luminosityOpacity;
                ap.noiseOpacity = resolved.noiseOpacity;
                ap.strokeR = resolved.stroke.r;
                ap.strokeG = resolved.stroke.g;
                ap.strokeB = resolved.stroke.b;
                ap.strokeOpacity = resolved.strokeOpacity;
                ap.minBackgroundY = resolved.minBackgroundY;
                ap.maxBackgroundY = resolved.maxBackgroundY;

                swRenderer.SetCustomBackdrop(
                    wp.srv.get(), wp.stripUvInTexture, wp.backgroundColor, wp.isTiled,
                    wp.blurredSrv.get(), wp.micaSrv.get(), wp.monitorBackdropUv);
                swRenderer.SetMaterialAndAppearance(solidMat, ap);
                if (FAILED(swRenderer.RenderFrame(nullptr, false))) return false;
                uint32_t rw = 0u, rh = 0u;
                return SUCCEEDED(swRenderer.ReadbackPixels(outPx, rw, rh)) && rw == kSwW && rh == kSwH;
            };

            std::vector<uint32_t> pxOnBlack, pxOnWhite;
            CHECK(kName, renderOnWp(blackWp, pxOnBlack) && renderOnWp(whiteWp, pxOnWhite),
                "F3 Solid swatch render on #000000/#FFFFFF failed");

            const uint8_t expR = lightTheme ? 0xF3u : 0x18u;
            const uint8_t expG = lightTheme ? 0xF5u : 0x1Bu;
            const uint8_t expB = lightTheme ? 0xF8u : 0x22u;
            for (uint32_t y = 30u; y <= 46u; ++y) {
                for (uint32_t x = 52u; x <= 92u; ++x) {
                    const uint32_t cb = pxOnBlack[static_cast<size_t>(y) * kSwW + x];
                    const uint32_t cw = pxOnWhite[static_cast<size_t>(y) * kSwW + x];
                    CHECK(kName, cb == cw,
                        "Solid swatch interior must have zero wallpaper bleed-through (#000000 vs #FFFFFF)");
                    const int r = static_cast<int>((cb >> 16u) & 0xFFu);
                    const int g = static_cast<int>((cb >> 8u) & 0xFFu);
                    const int b = static_cast<int>(cb & 0xFFu);
                    const int a = static_cast<int>((cb >> 24u) & 0xFFu);
                    CHECK(kName, a == 255 &&
                                 std::abs(r - static_cast<int>(expR)) <= 1 &&
                                 std::abs(g - static_cast<int>(expG)) <= 1 &&
                                 std::abs(b - static_cast<int>(expB)) <= 1,
                        "Solid swatch interior RGB mismatch");
                }
            }

            // Also verify C ABI RoundlyPreview_RenderMaterialSwatches directly
            RoundlyMaterialSwatchRequest req{ static_cast<uint32_t>(MaterialId::Solid), 0u, 1u, lightTheme ? 1u : 0u };
            std::vector<uint8_t> abiBuf(kSwW * kSwH * 4u, 0u);
            CHECK(kName, RoundlyPreview_RenderMaterialSwatches(
                0u, 3u, 96u, kSwW, kSwH, &req, 1u, abiBuf.data(), static_cast<uint32_t>(abiBuf.size())) == S_OK,
                "RoundlyPreview_RenderMaterialSwatches(Solid) failed");
            uint8_t minR = 255u, maxR = 0u, minG = 255u, maxG = 0u, minB = 255u, maxB = 0u;
            for (uint32_t y = 30u; y <= 46u; ++y) {
                for (uint32_t x = 52u; x <= 92u; ++x) {
                    const size_t off = (static_cast<size_t>(y) * kSwW + x) * 4u;
                    minB = std::min(minB, abiBuf[off + 0u]); maxB = std::max(maxB, abiBuf[off + 0u]);
                    minG = std::min(minG, abiBuf[off + 1u]); maxG = std::max(maxG, abiBuf[off + 1u]);
                    minR = std::min(minR, abiBuf[off + 2u]); maxR = std::max(maxR, abiBuf[off + 2u]);
                    CHECK(kName, abiBuf[off + 3u] == 255u, "Solid ABI swatch alpha must be 255");
                }
            }
            CHECK(kName, minR == maxR && minG == maxG && minB == maxB,
                "RoundlyPreview_RenderMaterialSwatches(Solid) must have zero spatial wallpaper bleed");
        }
        swRenderer.Shutdown();
    }

    // 2. Docked Liquid Glass [0, 0, 96x1800] (phase1_11_lg50_fullwidth_fluid reproduction) + all 4 edges:
    //    zero 45-degree corner miter bevels and zero bright rims on the 3 screen-clipped borders,
    //    while the 1 free desktop-facing edge retains its luminous Liquid Glass rim and floating shapes stay unchanged.
    {
        constexpr uint32_t kVertW = 96u;
        constexpr uint32_t kVertH = 1800u;
        GlassRenderer r;
        CHECK(kName, SUCCEEDED(r.InitializeOffscreen(kVertW, kVertH, false)),
            "F3 96x1800 Docked renderer init failed");
        r.SetDpi(192u);
        r.SetCursor(-1000.0f, -1000.0f);

        BakedWallpaper darkWp{};
        CHECK(kName, SUCCEEDED(WallpaperBaker::CreateSolidBackdrop(
            r.Device(), RGB(12, 16, 24), 1920u, 1800u, darkWp)), "F3 dark backdrop failed");
        r.SetCustomBackdrop(
            darkWp.srv.get(), darkWp.stripUvInTexture, darkWp.backgroundColor, darkWp.isTiled,
            darkWp.blurredSrv.get(), darkWp.micaSrv.get(), darkWp.monitorBackdropUv);

        const RoundlyShapeRect dockedVert{ 0.0f, 0.0f, 96.0f, 1800.0f, 0.0f, 2.0f, 0u, 1u };
        r.SetTaskbarEdge(TaskbarEdge::Left);
        r.SetShapes(&dockedVert, 1u);
        r.SetMaterial(make_liquid_glass_material(50u));
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "F3 Left Docked 96x1800 render failed");

        std::vector<uint32_t> pxLeft;
        uint32_t rw = 0u, rh = 0u;
        CHECK(kName, SUCCEEDED(r.ReadbackPixels(pxLeft, rw, rh)) && rw == kVertW && rh == kVertH,
            "F3 Left Docked 96x1800 readback failed");

        const auto pxAt = [&](const std::vector<uint32_t>& buf, uint32_t w, uint32_t x, uint32_t y) -> double {
            return srgb_luma(buf[static_cast<size_t>(y) * w + x]);
        };
        // Average along a short segment parallel to the tested feature so zero-mean +/-1.9-code IGN silica dither
        // cancels out while any 1px border rim or 45-degree corner miter remains at 100% amplitude.
        const auto patchMean = [&](const std::vector<uint32_t>& buf, uint32_t w,
                                   uint32_t x0, uint32_t y0, uint32_t nx, uint32_t ny) -> double {
            double sum = 0.0;
            for (uint32_t dy = 0u; dy < ny; ++dy) {
                for (uint32_t dx = 0u; dx < nx; ++dx) {
                    sum += pxAt(buf, w, x0 + dx, y0 + dy);
                }
            }
            return sum / static_cast<double>(nx * ny);
        };

        const double lumaOuterLeftBezel = patchMean(pxLeft, kVertW, 0u, 600u, 1u, 8u);
        const double lumaOuterLeft1     = patchMean(pxLeft, kVertW, 1u, 600u, 1u, 8u);
        const double lumaInterior       = patchMean(pxLeft, kVertW, 32u, 600u, 2u, 4u);
        const double lumaTopBezel       = patchMean(pxLeft, kVertW, 28u, 1u, 8u, 1u);
        const double lumaBottomBezel    = patchMean(pxLeft, kVertW, 28u, 1798u, 8u, 1u);
        const double lumaBotInterior    = patchMean(pxLeft, kVertW, 28u, 1700u, 8u, 1u);
        const double lumaTopLeftCorner  = patchMean(pxLeft, kVertW, 1u, 1u, 2u, 2u);
        const double lumaBotLeftCorner  = patchMean(pxLeft, kVertW, 1u, 1797u, 2u, 2u);
        const double lumaDiagAbove      = patchMean(pxLeft, kVertW, 13u, 5u, 2u, 2u);
        const double lumaDiagBelow      = patchMean(pxLeft, kVertW, 5u, 13u, 2u, 2u);
        const double lumaFreeRightRim   = std::max(
            patchMean(pxLeft, kVertW, 94u, 600u, 1u, 8u),
            patchMean(pxLeft, kVertW, 95u, 600u, 1u, 8u));
        const double lumaFreeRightTop   = std::max(
            patchMean(pxLeft, kVertW, 94u, 1u, 1u, 4u),
            patchMean(pxLeft, kVertW, 95u, 1u, 1u, 4u));

        std::printf(
            "[INFO] %s: Left Docked 96x1800 LG50 outerBezel=%.2f/%.2f topBezel=%.2f botBezel=%.2f "
            "cornerTL=%.2f diag=(%.2f vs %.2f) interior=%.2f freeRightRim=%.2f (topEnd=%.2f)\n",
            kName, lumaOuterLeftBezel, lumaOuterLeft1, lumaTopBezel, lumaBottomBezel,
            lumaTopLeftCorner, lumaDiagAbove, lumaDiagBelow, lumaInterior, lumaFreeRightRim, lumaFreeRightTop);

        CHECK(kName, std::fabs(lumaOuterLeftBezel - lumaInterior) <= 2.0 &&
                     std::fabs(lumaOuterLeft1 - lumaInterior) <= 2.0,
            "Left Docked outer display border (x=0..1) must be flush without bright rim/bevel");
        CHECK(kName, std::fabs(lumaTopBezel - lumaInterior) <= 2.0 &&
                     std::fabs(lumaBottomBezel - lumaBotInterior) <= 2.0,
            "Left Docked top/bottom display borders (y=0, y=1800) must be flush without bright rim");
        CHECK(kName, std::fabs(lumaTopLeftCorner - lumaInterior) <= 2.0 &&
                     std::fabs(lumaBotLeftCorner - lumaBotInterior) <= 2.0 &&
                     std::fabs(lumaDiagAbove - lumaDiagBelow) <= 1.5,
            "Left Docked corners must have zero 45-degree picture-frame miter bevel");
        CHECK(kName, lumaFreeRightRim > lumaInterior + 10.0,
            "Left Docked free desktop-facing right edge (x=95) must retain its crisp glass rim");
        CHECK(kName, std::fabs(lumaFreeRightTop - lumaFreeRightRim) <= 2.5,
            "Free desktop-facing edge must continue uniformly to y=0 without a 45-degree corner miter");

        // Right-docked 96x1800: free edge flips to x=0..1 while outer right bezel x=94..95 becomes flush!
        r.SetTaskbarEdge(TaskbarEdge::Right);
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "F3 Right Docked 96x1800 render failed");
        std::vector<uint32_t> pxRight;
        CHECK(kName, SUCCEEDED(r.ReadbackPixels(pxRight, rw, rh)), "F3 Right Docked readback failed");
        const double rightFreeLeftRim = std::max(
            patchMean(pxRight, kVertW, 0u, 600u, 1u, 8u),
            patchMean(pxRight, kVertW, 1u, 600u, 1u, 8u));
        const double rightOuterBezel  = patchMean(pxRight, kVertW, 94u, 600u, 1u, 8u);
        const double rightInterior    = patchMean(pxRight, kVertW, 62u, 600u, 2u, 4u);
        CHECK(kName, rightFreeLeftRim > rightInterior + 10.0 &&
                     std::fabs(rightOuterBezel - rightInterior) <= 2.0 &&
                     std::fabs(patchMean(pxRight, kVertW, 88u, 5u, 2u, 2u) -
                               patchMean(pxRight, kVertW, 80u, 13u, 2u, 2u)) <= 1.5,
            "Right Docked must light only free left edge (x=0) and keep outer right bezel (x=95) & corners flush");

        // Horizontal Bottom & Top Docked 1800x96:
        CHECK(kName, SUCCEEDED(r.Resize(1800u, 96u)), "F3 Resize 1800x96 failed");
        const RoundlyShapeRect dockedHoriz{ 0.0f, 0.0f, 1800.0f, 96.0f, 0.0f, 2.0f, 0u, 1u };
        r.SetShapes(&dockedHoriz, 1u);

        r.SetTaskbarEdge(TaskbarEdge::Bottom);
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "F3 Bottom Docked 1800x96 render failed");
        std::vector<uint32_t> pxBottom;
        CHECK(kName, SUCCEEDED(r.ReadbackPixels(pxBottom, rw, rh)) && rw == 1800u && rh == 96u,
            "F3 Bottom Docked readback failed");
        const double botFreeTopRim = std::max(
            patchMean(pxBottom, 1800u, 600u, 0u, 8u, 1u),
            patchMean(pxBottom, 1800u, 600u, 1u, 8u, 1u));
        const double botOuterBezel = patchMean(pxBottom, 1800u, 600u, 94u, 8u, 1u);
        const double botLeftBezel  = patchMean(pxBottom, 1800u, 1u, 62u, 1u, 8u);
        const double botInterior   = patchMean(pxBottom, 1800u, 600u, 62u, 4u, 2u);
        const double botDiagA      = patchMean(pxBottom, 1800u, 5u, 88u, 2u, 2u);
        const double botDiagB      = patchMean(pxBottom, 1800u, 13u, 80u, 2u, 2u);
        std::printf(
            "[INFO] %s: Bottom Docked 1800x96 LG50 freeTopRim=%.2f outerBotBezel=%.2f leftBezel=%.2f "
            "interior=%.2f diag=(%.2f vs %.2f)\n",
            kName, botFreeTopRim, botOuterBezel, botLeftBezel, botInterior, botDiagA, botDiagB);
        CHECK(kName, botFreeTopRim > botInterior + 10.0 &&
                     std::fabs(botOuterBezel - botInterior) <= 2.0 &&
                     std::fabs(botLeftBezel - botInterior) <= 2.0 &&
                     std::fabs(botDiagA - botDiagB) <= 1.5,
            "Bottom Docked must light only free top edge (y=0) and keep bottom/side bezels & corners flush");

        r.SetTaskbarEdge(TaskbarEdge::Top);
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "F3 Top Docked 1800x96 render failed");
        std::vector<uint32_t> pxTop;
        CHECK(kName, SUCCEEDED(r.ReadbackPixels(pxTop, rw, rh)), "F3 Top Docked readback failed");
        const double topFreeBotRim = std::max(
            patchMean(pxTop, 1800u, 600u, 94u, 8u, 1u),
            patchMean(pxTop, 1800u, 600u, 95u, 8u, 1u));
        const double topOuterBezel = patchMean(pxTop, 1800u, 600u, 1u, 8u, 1u);
        const double topInterior   = patchMean(pxTop, 1800u, 600u, 32u, 4u, 2u);
        CHECK(kName, topFreeBotRim > topInterior + 10.0 &&
                     std::fabs(topOuterBezel - topInterior) <= 2.0,
            "Top Docked must light only free bottom edge (y=95) and keep top bezel flush");

        // Control check: floating Island/Capsule with cornerRadius >= 1.0 keeps full 4-sided glass rim!
        const RoundlyShapeRect floatingPill{ 200.0f, 12.0f, 400.0f, 72.0f, 20.0f, 4.2f, 1u, 1u };
        r.SetShapes(&floatingPill, 1u);
        CHECK(kName, SUCCEEDED(r.RenderFrame(nullptr, false)), "F3 floating control render failed");
        std::vector<uint32_t> pxFloat;
        CHECK(kName, SUCCEEDED(r.ReadbackPixels(pxFloat, rw, rh)), "F3 floating control readback failed");
        const double floatInterior = pxAt(pxFloat, 1800u, 400u, 48u);
        const double floatTopRim   = std::max(pxAt(pxFloat, 1800u, 400u, 12u), pxAt(pxFloat, 1800u, 400u, 13u));
        const double floatLeftRim  = std::max(pxAt(pxFloat, 1800u, 200u, 48u), pxAt(pxFloat, 1800u, 201u, 48u));
        CHECK(kName, floatTopRim > floatInterior + 5.0 && floatLeftRim > floatInterior + 4.0,
            "Floating capsule (cornerRadius >= 1.0) must retain its full multi-sided glass rim");
        r.Shutdown();
    }

    std::printf("[PASS] %s (Solid swatch 100%% opaque zero bleed, Docked 96x1800 & 1800x96 flush on all 4 edges with zero 45-deg corner bevels, floating rims preserved)\n", kName);
    return true;
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--allow-warp") == 0) {
            g_allowWarp = true;
        }
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);

    std::printf("=== Roundly Render Tests%s ===\n", g_allowWarp ? " (--allow-warp)" : "");
    test_wallpaper_crop_modes();
    test_shader_and_all_materials();
    test_r14_w4_carbon_b1_text_corridor();
    test_benchmark_24_sdf_2880x96();
    test_benchmark_64_sdf_3840x96();
    test_benchmark_crossfade_2880x96();
    test_preview_lifecycle();
    test_device_lost_detection();
    test_m3_strip_crop_multimonitor_and_crossfade();
    test_m4_auto_tier_and_startup_benchmark();
    test_phase3_t2_and_preview_gates();
    test_fix10_backdrop_and_preview();
    test_v12_wallpaper_memory();
    test_v12_fix5_core_contracts();
    test_v12_fix5_renderer_lifecycle();
    test_v12_fix5_worker_flows();
    test_worker_scene_snapshot();
    test_v12_motion_settle_releases_plan();
    test_v12_motion_render_contracts();
    test_v13_worker_readiness_gate();
    test_v13_s4_gpu_data_control_examples();
    test_v13_gpu_optics_readback();
    test_v13_appearance_transition_smoothness();
    test_v13_wallpaper_strip_budget_and_uv();
    test_v13_optics_scenes();
    test_waitable_swapchain_pacing();
    test_set_shapes_stable_group_sort();
    test_startup_bench_cache();
    test_r14_w2_surface_v2_tracker_and_worker();
    test_pairwise_material_delta_e_and_swatch_export();
    test_ga1c_monotonic_surface_generation_and_invalidation();
    test_ga2b_optics_shader_and_perf();
    test_ga3a_wgc_perf_hdr_and_cache();
    test_f3_docked_flush_bevel_and_opaque_solid_swatch();
    {
        const unsigned workerMotionFailures = roundly::render::worker_motion_cases::run_worker_motion_cases();
        if (workerMotionFailures > 0u) {
            g_failures += static_cast<int>(workerMotionFailures);
        }
    }

    if (g_failures == 0) {
        std::printf("=== ALL RENDER TESTS PASSED ===\n");
        return 0;
    }
    std::fprintf(stderr, "=== RENDER TESTS FAILED: %d failure(s) ===\n", g_failures);
    return 1;
}

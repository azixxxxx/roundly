#include "roundly_render_api.h"
#include "roundly_presets.h"
#include "roundly_types.h"
#include "glass_renderer.h"
#include "wallpaper_baker.h"

#include <Unknwn.h>
#include <Windows.h>
#include <dxgi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <numeric>
#include <string>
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

    // Live wallpaper detection smoke test
    std::wstring detectedCls;
    bool live = roundly::render::WallpaperBaker::DetectLiveWallpaper(&detectedCls);
    std::printf("[PASS] %s (all 6 modes + validation + liveWallpaper=%s)\n", kName, live ? "true" : "false");
    return true;
}

// ============================================================================
// Test 2: HLSL compilation (file + embedded) and rendering all MaterialKind 0..8
// ============================================================================
bool test_shader_and_all_materials() {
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
                mat = roundly::make_material_aero7();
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

    // 2c. Verify T2 black-background optical body depth gradient (top interior > bottom interior for LightDirY < 0)
    {
        roundly::RoundlyShapeRect tallPill[1] = {
            { 156.0f, 12.0f, 200.0f, 72.0f, 20.0f, 4.2f, 1, 0 }
        };
        renderer.SetShapes(tallPill, 1);
        renderer.SetCursor(-1000.0f, -1000.0f);
        auto mat = roundly::make_material_ios26();
        mat.specularIntensity = 0.85f;
        renderer.SetMaterial(mat);
        float gpuMs = 0.0f;
        CHECK(kName, SUCCEEDED(renderer.RenderFrame(&gpuMs, false)), "T2 optical depth RenderFrame failed");
        std::vector<uint32_t> px;
        uint32_t rw = 0, rh = 0;
        CHECK(kName, SUCCEEDED(renderer.ReadbackPixels(px, rw, rh)), "T2 optical depth ReadbackPixels failed");
        auto lumaAt = [&](uint32_t x, uint32_t y) -> double {
            const uint32_t c = px[y * W + x];
            const double b = c & 0xFFu;
            const double g = (c >> 8) & 0xFFu;
            const double r = (c >> 16) & 0xFFu;
            return 0.2126 * r + 0.7152 * g + 0.0722 * b;
        };
        const double topLuma = lumaAt(256, 22);
        const double botLuma = lumaAt(256, 74);
        CHECK(kName, topLuma > botLuma + 4.0, "T2 optical depth must illuminate top interior brighter than bottom on dark backdrop");
    }

    std::printf("[PASS] %s (file + embedded HLSL compiled, all 9 MaterialKinds 0..8 verified)\n", kName);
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
    CHECK(kName, SUCCEEDED(renderer.InitializeComposition(kW, kH, false)), "Renderer init 2880x96 failed");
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
        CHECK(kName, SUCCEEDED(renderer.RenderFrame(&gpuMs, true)), "Benchmark RenderFrame failed");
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
    std::sort(gpuSamples.begin(), gpuSamples.end());
    const double avgMs = std::accumulate(gpuSamples.begin(), gpuSamples.end(), 0.0) / static_cast<double>(gpuSamples.size());
    const double minMs = gpuSamples.front();
    const double maxMs = gpuSamples.back();
    const double p95Ms = gpuSamples[std::min<size_t>(gpuSamples.size() - 1, (gpuSamples.size() * 95) / 100)];

    std::printf(
        "[INFO] %s: adapter=\"%ls\", samples=%zu, avgGpuMs=%.4f, p95=%.4f, min=%.4f, max=%.4f\n",
        kName, renderer.AdapterName().c_str(), gpuSamples.size(), avgMs, p95Ms, minMs, maxMs);

    if (g_allowWarp && isSoftware) {
        CHECK(kName, avgMs > 0.0, "avgGpuMs must be positive in --allow-warp software mode");
        std::printf("[PASS] %s (avgGpuMs=%.4f ms, --allow-warp software mode)\n", kName, avgMs);
    } else {
        CHECK(kName, avgMs > 0.0 && avgMs < 2.0, "avgGpuMs exceeded 2.0 ms budget");
        std::printf("[PASS] %s (avgGpuMs=%.4f ms < 2.0 ms)\n", kName, avgMs);
    }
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

    // Cycle through all 8 built-in presets, cursor updates, and rendering
    for (uint32_t preset = 0; preset < 8; ++preset) {
        roundly::RoundlyConfigSnapshot cfg = roundly::make_preset_config(preset);
        CHECK(kName, SUCCEEDED(RoundlyPreview_UpdateConfig(h, &cfg)), "UpdateConfig failed");
        CHECK(kName, SUCCEEDED(RoundlyPreview_UpdateCursor(h, 120.0f + preset * 80.0f, 32.0f)), "UpdateCursor failed");
        float gpuMs = -1.0f;
        CHECK(kName, SUCCEEDED(RoundlyPreview_RenderFrame(h, &gpuMs)), "RenderFrame failed");
        CHECK(kName, gpuMs >= 0.0f, "gpuMs must be non-negative");
    }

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
        roundly::RoundlyConfigSnapshot dockedCfg = roundly::make_preset_config(2);
        roundly::render::GlassRenderer::BuildPreviewShapes(dockedCfg, 1600, 420, dockedShapes);
        CHECK(kName, dockedShapes.size() == 1 && dockedShapes[0].y > 210.0f && dockedShapes[0].h < 150.0f, "Docked preview must sit as bottom strip");

        std::vector<roundly::RoundlyShapeRect> islandShapes;
        roundly::RoundlyConfigSnapshot islandCfg = roundly::make_preset_config(0);
        roundly::render::GlassRenderer::BuildPreviewShapes(islandCfg, 1600, 420, islandShapes);
        CHECK(kName, islandShapes.size() == 3 && islandShapes[1].y > 210.0f, "Islands preview must sit in bottom strip");
    }

    // Destroy should cleanly detach the bound panel
    RoundlyPreview_Destroy(h);
    CHECK(kName, uwpMock->lastSwapChain == nullptr, "Destroy should detach SwapChainPanel with SetSwapChain(nullptr)");

    winui3Mock->Release();
    uwpMock->Release();

    std::printf("[PASS] %s (Create/Bind[WinUI3+UWP]/UpdateConfig[8 presets]/UpdateCursor/Resize/RenderFrame/Destroy)\n", kName);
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
        CHECK(kName, GlassRenderer::EvaluateAutoTierPolicy(liveWp) == RenderTier::T1_CompositionLive, "Live wallpaper under Auto must use T1");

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

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--allow-warp") == 0) {
            g_allowWarp = true;
        }
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    std::printf("=== Roundly Render Tests%s ===\n", g_allowWarp ? " (--allow-warp)" : "");
    test_wallpaper_crop_modes();
    test_shader_and_all_materials();
    test_benchmark_24_sdf_2880x96();
    test_preview_lifecycle();
    test_device_lost_detection();
    test_m3_strip_crop_multimonitor_and_crossfade();
    test_m4_auto_tier_and_startup_benchmark();

    if (g_failures == 0) {
        std::printf("=== ALL RENDER TESTS PASSED ===\n");
        return 0;
    }
    std::fprintf(stderr, "=== RENDER TESTS FAILED: %d failure(s) ===\n", g_failures);
    return 1;
}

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
#include <numeric>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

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

    // Verify we did not fall back to Microsoft Basic Render Driver
    const bool isBasicDriver = renderer.AdapterName().find(L"Basic Render Driver") != std::wstring::npos;
    CHECK(kName, !isBasicDriver, "Selected adapter must not be Microsoft Basic Render Driver");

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

    CHECK(kName, avgMs > 0.0 && avgMs < 2.0, "avgGpuMs exceeded 2.0 ms budget");
    std::printf("[PASS] %s (avgGpuMs=%.4f ms < 2.0 ms)\n", kName, avgMs);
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

    // Re-bind to UWP SwapChainPanel native mock ({F92F19D2-3ADE-45A6-A20C-F6F1EA90554B})
    auto* uwpMock = new MockSwapChainPanel<IMockSwapChainPanelNativeUwp>();
    HRESULT hrBindUwp = RoundlyPreview_BindSwapChainPanel(h, static_cast<IUnknown*>(uwpMock));
    CHECK(kName, SUCCEEDED(hrBindUwp), "BindSwapChainPanel (UWP IID) failed");
    CHECK(kName, winui3Mock->lastSwapChain == nullptr, "Previous WinUI 3 panel should be detached");
    CHECK(kName, uwpMock->lastSwapChain != nullptr && uwpMock->setCalls == 1, "UWP SetSwapChain not invoked");

    // Cycle through all 8 built-in presets, cursor updates, and rendering
    for (uint32_t preset = 0; preset < 8; ++preset) {
        roundly::RoundlyConfigSnapshot cfg = roundly::make_preset_config(preset);
        CHECK(kName, SUCCEEDED(RoundlyPreview_UpdateConfig(h, &cfg)), "UpdateConfig failed");
        CHECK(kName, SUCCEEDED(RoundlyPreview_UpdateCursor(h, 120.0f + preset * 80.0f, 32.0f)), "UpdateCursor failed");
        float gpuMs = -1.0f;
        CHECK(kName, SUCCEEDED(RoundlyPreview_RenderFrame(h, &gpuMs)), "RenderFrame failed");
        CHECK(kName, gpuMs >= 0.0f, "gpuMs must be non-negative");
    }

    // Resize and render again
    CHECK(kName, SUCCEEDED(RoundlyPreview_Resize(h, 1280, 72)), "Resize failed");
    CHECK(kName, SUCCEEDED(RoundlyPreview_UpdateCursor(h, 640.0f, 36.0f)), "UpdateCursor after resize failed");
    float postResizeGpuMs = -1.0f;
    CHECK(kName, SUCCEEDED(RoundlyPreview_RenderFrame(h, &postResizeGpuMs)), "RenderFrame after resize failed");
    CHECK(kName, postResizeGpuMs >= 0.0f, "postResizeGpuMs must be non-negative");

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

} // namespace

int main() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    std::printf("=== Roundly Render Tests ===\n");
    test_wallpaper_crop_modes();
    test_shader_and_all_materials();
    test_benchmark_24_sdf_2880x96();
    test_preview_lifecycle();
    test_device_lost_detection();

    if (g_failures == 0) {
        std::printf("=== ALL RENDER TESTS PASSED ===\n");
        return 0;
    }
    std::fprintf(stderr, "=== RENDER TESTS FAILED: %d failure(s) ===\n", g_failures);
    return 1;
}

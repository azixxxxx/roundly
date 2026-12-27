#pragma once

#include "roundly_appearance.h"
#include "roundly_preset_codec.h"
#include "roundly_presets.h"
#include "roundly_types.h"
#include "wallpaper_baker.h"

#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <winrt/base.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace roundly::render {

struct DeviceShaderCacheState;

struct GpuResourceStats {
    uint32_t pipelines = 0;
    uint32_t surfaces = 0;
    uint32_t backdrops = 0;
    uint32_t idleReleases = 0;
};

struct ShapeVisualState {
    float presence = 1.0f;
    float hover = 0.0f;
    float press = 0.0f;
};

struct alignas(16) GlassShapeGpu {
    float rect[4];
    float cornerRadius;
    float squircleExp;
    float groupId;
    uint32_t packedFlags;
    float center[2];
    float innerHalf[2];
    float invSize[2];
    float orbMask;
    float minSide;
};
static_assert(sizeof(GlassShapeGpu) == 64, "GlassShapeGpu size mismatch");
static_assert(offsetof(GlassShapeGpu, packedFlags) == 28, "GlassShapeGpu::packedFlags offset mismatch");

struct alignas(16) GlassParamsGpu {
    float viewportSize[2];
    float cursorPos[2];
    int32_t shapeCount;
    int32_t materialKind;
    float refraction;
    float edgeWidth;
    float dispersion;
    float blur;
    float saturation;
    float smoothK;
    float tintColor[4];
    float rimDarkening;
    float specularIntensity;
    float specularSharpness;
    float fresnel;
    float lightDir[2];
    float timeSec;
    float dpiScale;
    float backdropUvRect[4];
    float backdropBgColor[4];
    float prevBackdropUvRect[4];
    float crossfadeParams[4];
    float shadowParams[4];
    float resolvedTint[4];
    float resolvedStroke[4];
    float materialOptics[4];
    float appearanceFlags[4];
    float micaUvRect[4];
    float prevMicaUvRect[4];
    float motionOptics[4]; // v1.2 C4: hover, press, parallaxDip, shaderGlintEnabled (default 0,0,0,0 with external WUC glint)
    float liquidUvBounds[4];
    float resolvedTintLinear[4];
    float resolvedStrokeLinear[4];
    float activeBounds[4];
    float binAxisParams[4];
    uint32_t binMaskLo0[4];
    uint32_t binMaskLo1[4];
    uint32_t binMaskLo2[4];
    uint32_t binMaskLo3[4];
    uint32_t binMaskHi0[4];
    uint32_t binMaskHi1[4];
    uint32_t binMaskHi2[4];
    uint32_t binMaskHi3[4];
};
static_assert(sizeof(GlassParamsGpu) == 496, "GlassParamsGpu size mismatch");
static_assert(offsetof(GlassParamsGpu, motionOptics) == 272, "GlassParamsGpu::motionOptics offset mismatch");
static_assert(offsetof(GlassParamsGpu, binMaskHi3) == 480, "GlassParamsGpu::binMaskHi3 offset mismatch");

enum class RenderTargetMode : uint32_t {
    None = 0,
    CompositionSwapChain = 1,
    SurfaceHandleSwapChain = 2,
    OffscreenTexture = 3
};

struct AutoTierInput {
    RenderTier preferredTier = RenderTier::Auto;
    RenderTier forcedTier = RenderTier::Auto;
    bool isSoftwareAdapter = false;
    bool liveWallpaperDetected = false;
    bool hasStaticWallpaperImage = true;
    bool batterySaverActive = false;
    double startupBenchAvgMs = 0.0;
    uint32_t activeMonitorCount = 1;
    double maxBudgetPerMonitorMs = 2.0;
};

struct BenchCacheIdentity {
    uint32_t luidLow = 0u;
    int32_t luidHigh = 0;
    int64_t driverVersion = 0;
};

class GlassRenderer {
public:
    GlassRenderer() = default;
    ~GlassRenderer() { Shutdown(); }

    GlassRenderer(const GlassRenderer&) = delete;
    GlassRenderer& operator=(const GlassRenderer&) = delete;

    // Selects preferred hardware adapter (Intel hardware first, then any hardware GPU, never Basic Render Driver unless none exist).
    static HRESULT SelectPreferredAdapter(
        winrt::com_ptr<IDXGIAdapter1>& outAdapter,
        DXGI_ADAPTER_DESC1* outDesc = nullptr);

    // Testable core: enumerates adapters via callback, stops on any enumeration error, ignores null adapters.
    using AdapterEnumFn = std::function<HRESULT(UINT, winrt::com_ptr<IDXGIAdapter1>&)>;
    static HRESULT SelectPreferredAdapterFromEnumerator(
        const AdapterEnumFn& enumFn,
        winrt::com_ptr<IDXGIAdapter1>& outAdapter,
        DXGI_ADAPTER_DESC1* outDesc = nullptr);

    // Queries the underlying DXGI adapter of an already-created D3D11 device (catches hardware->Basic Render Driver VM fallbacks).
    static void InspectCreatedDeviceAdapter(
        ID3D11Device* device,
        winrt::com_ptr<IDXGIAdapter1>& outAdapter,
        std::wstring& outAdapterName,
        bool& outIsSoftware);

    // Initializes D3D11 device + shaders + buffers + composition swapchain (suitable for SwapChainPanel).
    HRESULT InitializeComposition(uint32_t widthPx, uint32_t heightPx, bool forceEmbeddedShader = false);

    // Initializes D3D11 device + shaders + buffers + swapchain bound to a cross-process DComp surface handle.
    HRESULT InitializeForSurfaceHandle(HANDLE dcompSurfaceHandle, uint32_t widthPx, uint32_t heightPx, bool forceEmbeddedShader = false);

    // Initializes a pipeline sharing an existing D3D11 device/context (for multi-monitor N pipelines in 1 worker).
    HRESULT InitializeWithSharedDevice(
        IDXGIAdapter1* adapter,
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        const std::wstring& adapterName,
        HANDLE dcompSurfaceHandle,
        uint32_t widthPx,
        uint32_t heightPx,
        bool forceEmbeddedShader = false,
        bool loadDefaultBackdrop = true);

    // Rebinds an active SurfaceHandleSwapChain pipeline to a brand-new DComp surface handle
    // (preserving shared device, shaders, and all loaded wallpaper/blur SRVs).
    HRESULT RebindCompositionSurfaceHandle(HANDLE dcompSurfaceHandle);

    // Initializes an offscreen pipeline sharing an existing D3D11 device/context (used in tests).
    HRESULT InitializeOffscreenWithSharedDevice(
        IDXGIAdapter1* adapter,
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        const std::wstring& adapterName,
        uint32_t widthPx,
        uint32_t heightPx,
        bool forceEmbeddedShader = false,
        bool loadDefaultBackdrop = true);

    // Initializes D3D11 device + shaders + buffers + offscreen BGRA8 render target (for tests/headless).
    HRESULT InitializeOffscreen(uint32_t widthPx, uint32_t heightPx, bool forceEmbeddedShader = false);

    void Shutdown();

    HRESULT Resize(uint32_t widthPx, uint32_t heightPx);

    void SetMaterial(const GlassMaterialParams& material);
    // Applies a material and its daemon appearance in one atomic commit so an active appearance
    // transition is never reset by the intermediate local-appearance recompute.
    void SetMaterialAndAppearance(
        const GlassMaterialParams& material,
        const RoundlyMonitorAppearancePayload& appearance) noexcept;
    void SetCursor(float x, float y);
    void SetDpi(uint32_t dpi) noexcept;
    void SetShapes(const RoundlyShapeRect* shapes, uint32_t count);
    // Optional parallel visual state. Indices always refer to the original shapes array.
    void SetShapes(
        const RoundlyShapeRect* shapes,
        uint32_t count,
        const ShapeVisualState* visualStates);
    void UpdateShapeVisualStates(const ShapeVisualState* visualStates, uint32_t count);
    void SetShapeVisualStates(const ShapeVisualState* visualStates, uint32_t count) {
        UpdateShapeVisualStates(visualStates, count);
    }
    void SetLayoutFrame(const RoundlyLayoutFrame& frame);
    void SetLayoutFrameWithStates(
        const RoundlyLayoutFrame& frame,
        const ShapeVisualState* visualStates,
        uint32_t stateCount);
    void SetLayoutFrameWithStates(
        const RoundlyLayoutFrame& frame,
        const ShapeVisualState* visualStates) {
        SetLayoutFrameWithStates(frame, visualStates, frame.shapeCount);
    }
    // Explicit pointer input is newer than the cursor carried by a later LayoutUpdate.
    void SetPointerPosition(float x, float y, bool valid = true) noexcept;
    void ClearPointerPosition() noexcept;
    void SetPreviewEdge(TaskbarEdge edge);
    void SetTaskbarEdge(TaskbarEdge edge) noexcept;
    void SetConfigForPreview(const RoundlyConfigSnapshot& cfg);
    // Applies material/config semantics for worker pipelines without enabling Settings preview background/shapes.
    void SetConfigForInitial(const RoundlyConfigSnapshot& cfg);
    // Renders the offscreen swatch card: composites the glass pill over the real wallpaper strip (alpha=1)
    // without enabling the full Settings preview config/shape builder.
    void SetPreviewBackdropMode(bool enabled) noexcept;
    void SetSwatchShape(const RoundlyShapeRect& shape);
    void SetPreviewSystemLight(bool light) noexcept;
    void SetAppearance(const RoundlyMonitorAppearancePayload& appearance) noexcept;
    void ClearAppearance() noexcept;
    // Smooth appearance transitions: linear-RGB tint/stroke interpolation over durationMs.
    // Disabled by default so synchronous single-frame callers keep deterministic snapping.
    void SetAppearanceAnimationEnabled(bool enabled) noexcept;
    void SetAppearanceTransitionDurationMs(uint32_t durationMs) noexcept;
    void BeginAppearanceTransition(const roundly::ResolvedMaterialAppearance& target, uint64_t nowQpc) noexcept;
    bool TickAppearanceTransition(uint64_t nowQpc) noexcept;
    void AdvanceAppearanceTransitionForTests(float t) noexcept;
    bool HasActiveAppearanceTransition() const noexcept { return m_appearanceTransition.active; }
    const roundly::ResolvedMaterialAppearance& DisplayAppearance() const noexcept { return m_displayAppearance; }
    // v1.2 C4 motion optics (288 B cbuffer): hover/press/parallax/shader glint source.
    void SetMotionOptics(float hover, float press, float parallaxDip, bool shaderGlintEnabled) noexcept;
    void SetMotionPointer(bool hovered, bool pressed) noexcept;
    void SetExternalGlintActive(bool active) noexcept;
    const float* MotionOptics() const noexcept { return m_motionOptics; }

    // Preview-only pointer sampler. QPC is supplied by render_core; no timer polls this state.
    bool SetPreviewPointerPhase(uint32_t phase, float xPx, float yPx, uint64_t nowQpc) noexcept;
    bool TickPreviewPointerMotion(uint64_t nowQpc) noexcept;
    void ResetPreviewPointerMotion() noexcept;

    // Backdrop management
    HRESULT LoadDesktopWallpaperBackdrop(uint32_t monitorIndex, TaskbarEdge edge);
    HRESULT LoadDesktopWallpaperStripForRect(const RECT& monRect, TaskbarEdge edge, uint32_t blurMarginPx = 48u);
    HRESULT LoadSyntheticBackdrop();
    void SetBakedWallpaper(BakedWallpaper&& wp, TaskbarEdge edge = TaskbarEdge::Bottom) noexcept;
    void SetCustomBackdrop(
        ID3D11ShaderResourceView* srv,
        const UvRect& uvRect,
        COLORREF bgColor,
        bool isTiled,
        ID3D11ShaderResourceView* blurredSrv = nullptr,
        ID3D11ShaderResourceView* micaSrv = nullptr,
        const UvRect& micaUvRect = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f });
    void SetCrossfadeBackdrop(
        ID3D11ShaderResourceView* prevSrv,
        const UvRect& prevUv,
        bool prevTiled,
        float alpha,
        ID3D11ShaderResourceView* prevBlurredSrv = nullptr,
        ID3D11ShaderResourceView* prevMicaSrv = nullptr,
        const UvRect& prevMicaUvRect = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f });
    void ClearCrossfade();

    // Captures the currently visible frame (including active crossfade) into a strip backdrop texture
    // so a repeated wallpaper change during a transition continues from the visible blend (bounded memory).
    HRESULT CaptureVisibleFrameAsBackdrop(BakedWallpaper& outSnapshot) noexcept;

    // Releases only wallpaper/crossfade GPU textures and SRVs for idle T0/T1 pipelines while
    // keeping device, swapchain, shaders and sampler ready for fast T2 resume.
    void ReleaseIdleGpuResources() noexcept;

    // Device-scoped immutable shader/sampler cache telemetry (for tests and diagnostics).
    static uint32_t GetDeviceShaderCacheEntries() noexcept;
    static bool DeviceShaderCacheRetainsBytecodeVectorsForTests() noexcept;
    static GpuResourceStats QueryGpuResourceStats() noexcept;

    // Scissor optimization telemetry & test toggle.
    D3D11_RECT LastScissorRect() const noexcept { return m_lastScissorRect; }
    void SetScissorOptimizationEnabledForTests(bool enabled) noexcept { m_scissorEnabledForTests = enabled; }
    bool ScissorOptimizationEnabledForTests() const noexcept { return m_scissorEnabledForTests; }
    void SetSuppressGpuTiming(bool suppress) noexcept { m_suppressGpuTiming = suppress; }

    // Test-only hooks for fault injection and bytecode override (reset after test).
    static void SetTestShaderBytecodeOverrideForTests(const std::vector<uint8_t>& vsBytes, const std::vector<uint8_t>& psBytes);
    static void ClearTestShaderBytecodeOverrideForTests();
    static void SetTestResizeBuffersFailureForTests(HRESULT hr, int count);
    static void SetTestCreateRtvFailureForTests(HRESULT hr, int count);
    static void SetTestPresentFailureForTests(HRESULT hr, int count);
    static void SetTestQueryWaitTimeoutMsForTests(uint32_t timeoutMs);
    void SimulateDeviceLostForTests(HRESULT reason) noexcept;
    static bool CollectQuerySlotFromCallbackForTests(
        const std::function<HRESULT(void* async, void* dst, UINT size, UINT flags)>& getData,
        uint32_t timeoutMs,
        bool& outTimedOut,
        HRESULT& outLastHr);

    // Renders a single frame and presents (if backed by a swapchain).
    // If outGpuMs is non-null, writes the measured GPU render time in milliseconds.
    HRESULT RenderFrame(float* outGpuMs = nullptr, bool present = true);

    // Clears render target to fully transparent premultiplied (0,0,0,0) and presents.
    HRESULT ClearTransparent(bool present = true);

    // Flushes any pending GPU timestamp queries and collects their durations in ms.
    void FlushGpuQueries(std::vector<double>& outDurationsMs);

    // Enables synchronous GPU timestamp waiting inside RenderFrame (for benchmarks/tests only).
    // Never replaces or mutates the live swapchain; callers that benchmark pure shader cost
    // should render with present=false so waitable-swapchain pacing does not throttle frames.
    void SetSyncGpuQueries(bool enabled);

    // Reads back the current render target into a CPU BGRA8 buffer (for testing/verification).
    HRESULT ReadbackPixels(std::vector<uint32_t>& outBgra, uint32_t& outW, uint32_t& outH);

    // Accessors
    ID3D11Device* Device() const { return m_device.get(); }
    ID3D11DeviceContext* Context() const { return m_context.get(); }
    IDXGISwapChain1* SwapChain() const { return m_swapChain.get(); }
    HANDLE FrameLatencyWaitableObject() const noexcept { return m_frameLatencyWaitableObject; }
    UINT SwapChainFlags() const noexcept { return m_swapChainFlags; }
    bool UsesWaitableSwapChain() const noexcept { return m_frameLatencyWaitableObject != nullptr; }
    uint32_t Width() const { return m_width; }
    uint32_t Height() const { return m_height; }
    float LastGpuMs() const { return m_lastGpuMs; }
    bool ShaderLoadedFromFile() const { return m_shaderFromFile; }
    const std::wstring& AdapterName() const { return m_adapterName; }
    const std::wstring& ShaderSource() const { return m_shaderSource; }
    ID3D11VertexShader* VertexShaderPtr() const { return m_vs.get(); }
    ID3D11PixelShader* PixelShaderPtr() const { return m_ps.get(); }
    ID3D11SamplerState* SamplerPtr() const { return m_sampler.get(); }
    bool IdleGpuReleased() const noexcept { return m_idleGpuReleased; }
    const BakedWallpaper& CurrentWallpaper() const { return m_wallpaper; }
    const roundly::WallpaperAnalysis& CurrentWallpaperAnalysis() const noexcept { return m_wallpaper.analysis; }
    const roundly::ResolvedMaterialAppearance& ResolvedAppearance() const noexcept { return m_resolvedAppearance; }
    const std::vector<GlassShapeGpu>& ShapesGpu() const noexcept { return m_shapesGpu; }
    float ShapeMaxHover() const noexcept { return m_shapeMaxHover; }
    float ShapeMaxPress() const noexcept { return m_shapeMaxPress; }
    bool PointerPositionValid() const noexcept { return m_pointerPositionValid; }

    static bool IsDeviceLostHr(HRESULT hr) noexcept;
    bool IsDeviceLost() const noexcept { return m_deviceLost; }
    HRESULT DeviceRemovedReason() const noexcept { return m_deviceRemovedReason; }
    bool IsSoftwareAdapter() const noexcept { return m_isSoftwareAdapter; }

    // Runs 1 warmup + `frameCount` (default 3) synchronous 24-SDF frames at startup to gauge GPU cost.
    HRESULT RunStartupMiniBenchmark(uint32_t frameCount, double& outAvgGpuMs);

    // Cached variant keyed by (AdapterLUID, DriverVersion) persisted under %LOCALAPPDATA%\Roundly.
    // Falls back to measuring when the cache is missing, corrupt, mismatched, or unwritable.
    HRESULT RunStartupMiniBenchmarkCached(uint32_t frameCount, double& outAvgGpuMs, bool& outCacheHit);
    static std::wstring DefaultBenchCachePath();
    static std::wstring FormatBenchCacheKey(const BenchCacheIdentity& identity);
    static bool LoadBenchCache(const std::wstring& path, const std::wstring& expectedKey, double& outAvgGpuMs);
    static bool SaveBenchCache(const std::wstring& path, const std::wstring& key, double avgGpuMs);

    // Evaluates active RenderTier policy (WARP / >2.0 ms / live wallpaper / Battery Saver -> T1_CompositionLive).
    static RenderTier EvaluateAutoTierPolicy(const AutoTierInput& in) noexcept;

    // Builds preview shapes matching a RoundlyConfigSnapshot layout mode across all 4 taskbar edges in DIPs.
    static void BuildPreviewShapes(
        const RoundlyConfigSnapshot& cfg,
        uint32_t widthPx,
        uint32_t heightPx,
        std::vector<RoundlyShapeRect>& outShapes,
        TaskbarEdge edge = TaskbarEdge::Bottom,
        uint32_t dpi = 96u);

private:
    static constexpr uint32_t kQuerySlots = 4;

    struct QuerySlot {
        winrt::com_ptr<ID3D11Query> disjoint;
        winrt::com_ptr<ID3D11Query> start;
        winrt::com_ptr<ID3D11Query> end;
        bool inFlight = false;
    };

    HRESULT InitializeDeviceAndPipeline(bool forceEmbeddedShader);
    HRESULT CompileShaders(bool forceEmbeddedShader);
    HRESULT CreatePipelineResources();
    HRESULT CreateRenderTargetViewFromSwapChain();
    HRESULT CreateOffscreenTarget(uint32_t widthPx, uint32_t heightPx);
    bool CollectQuerySlot(QuerySlot& slot, double& outMs, bool blockUntilReady);
    HRESULT PollQueryData(
        ID3D11Asynchronous* async,
        void* dst,
        UINT size,
        UINT flags,
        bool blockUntilReady,
        ULONGLONG deadlineMs,
        bool& outTimedOut);
    void RecordIfDeviceLost(HRESULT hr) noexcept;
    void RecomputeLocalAppearance() noexcept;
    void ApplyMaterialAndNormalize(const GlassMaterialParams& material) noexcept;
    void CommitResolvedAppearance(const roundly::ResolvedMaterialAppearance& next, bool allowAnimate) noexcept;
    static uint64_t NowQpc() noexcept;
    void RefreshPreviewUvRect() noexcept;
    static uint32_t PackShapeFlags(uint32_t wireFlags, const ShapeVisualState& state) noexcept;
    void ApplyShapeVisualStates() noexcept;
    int HitTestShape(float xPx, float yPx) const noexcept;
    void BeginPreviewValueTransition(size_t index, bool hover, float target, uint64_t nowQpc, uint32_t durationMs) noexcept;
    bool QueryBenchCacheIdentity(BenchCacheIdentity& outIdentity) const;
    void mark_surface_counted() noexcept;
    void mark_backdrop_counted(bool active) noexcept;
    void release_tracked_stats() noexcept;

    RenderTargetMode m_mode = RenderTargetMode::None;
    uint32_t m_width = 0;
    uint32_t m_height = 0;

    std::wstring m_adapterName;
    std::wstring m_shaderSource;
    bool m_shaderFromFile = false;

    winrt::com_ptr<IDXGIAdapter1> m_adapter;
    winrt::com_ptr<ID3D11Device> m_device;
    winrt::com_ptr<ID3D11DeviceContext> m_context;
    winrt::com_ptr<IDXGISwapChain1> m_swapChain;
    HANDLE m_frameLatencyWaitableObject = nullptr;
    UINT m_swapChainFlags = 0u;
    winrt::com_ptr<ID3D11Texture2D> m_offscreenTex;
    winrt::com_ptr<ID3D11RenderTargetView> m_rtv;

    winrt::com_ptr<ID3D11VertexShader> m_vs;
    winrt::com_ptr<ID3D11PixelShader> m_ps;
    std::shared_ptr<DeviceShaderCacheState> m_deviceShaderCache;
    winrt::com_ptr<ID3D11Buffer> m_constantBuffer;
    winrt::com_ptr<ID3D11Buffer> m_shapeBuffer;
    winrt::com_ptr<ID3D11ShaderResourceView> m_shapeSrv;
    winrt::com_ptr<ID3D11SamplerState> m_sampler;
    winrt::com_ptr<ID3D11RasterizerState> m_scissorRasterizer;

    bool m_ownsDevice = true;
    BakedWallpaper m_wallpaper;
    winrt::com_ptr<ID3D11ShaderResourceView> m_activeBackdropSrv;
    winrt::com_ptr<ID3D11ShaderResourceView> m_activeBlurredSrv;
    winrt::com_ptr<ID3D11ShaderResourceView> m_activeMicaSrv;
    uint32_t m_activeBackdropW = 0u;
    uint32_t m_activeBackdropH = 0u;
    uint32_t m_activeBlurredW = 0u;
    uint32_t m_activeBlurredH = 0u;
    UvRect m_backdropUvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    UvRect m_micaUvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    COLORREF m_backdropBgColor = RGB(18, 22, 30);
    bool m_backdropTiled = false;
    winrt::com_ptr<ID3D11ShaderResourceView> m_prevBackdropSrv;
    winrt::com_ptr<ID3D11ShaderResourceView> m_prevBlurredSrv;
    winrt::com_ptr<ID3D11ShaderResourceView> m_prevMicaSrv;
    uint32_t m_prevBackdropW = 0u;
    uint32_t m_prevBackdropH = 0u;
    uint32_t m_prevBlurredW = 0u;
    uint32_t m_prevBlurredH = 0u;
    D3D11_RECT m_lastScissorRect{ 0, 0, 0, 0 };
    bool m_scissorEnabledForTests = true;
    UvRect m_prevBackdropUvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    UvRect m_prevMicaUvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    bool m_prevBackdropTiled = false;
    float m_crossfadeAlpha = 1.0f;

    GlassMaterialParams m_material = make_material_ios26();
    std::vector<RoundlyShapeRect> m_shapesSource;
    std::vector<uint32_t> m_shapeSourceIndices;
    std::vector<ShapeVisualState> m_visualStates;
    std::vector<GlassShapeGpu> m_shapesGpu;
    float m_shapeMaxHover = 0.0f;
    float m_shapeMaxPress = 0.0f;
    bool m_shapesDirty = true;
    bool m_hasPreviewConfig = false;
    bool m_previewBackdropMode = false;
    bool m_isSwatchMode = false;
    TaskbarEdge m_previewEdge = TaskbarEdge::Bottom;
    TaskbarEdge m_taskbarEdge = TaskbarEdge::Bottom;
    bool m_hasExplicitTaskbarEdge = false;
    RoundlyConfigSnapshot m_previewConfig = make_default_config();

    bool m_systemLight = false;
    bool m_adaptiveColor = false;
    bool m_customOverride = false;
    bool m_hasDaemonAppearance = false;
    RoundlyMonitorAppearancePayload m_daemonAppearance{};
    roundly::ResolvedMaterialAppearance m_resolvedAppearance{};
    roundly::ResolvedMaterialAppearance m_displayAppearance{};
    bool m_hasDisplayAppearance = false;
    bool m_animateAppearance = false;
    uint32_t m_appearanceTransitionDurationMs = 180u;
    struct AppearanceTransition {
        roundly::ResolvedMaterialAppearance from{};
        roundly::ResolvedMaterialAppearance target{};
        uint64_t startQpc = 0u;
        uint32_t durationMs = 0u;
        bool active = false;
    };
    AppearanceTransition m_appearanceTransition{};

    float m_cursorX = 0.0f;
    float m_cursorY = 0.0f;
    bool m_pointerPositionValid = false;
    bool m_pointerPositionOverride = false;
    uint32_t m_dpi = 96u;
    uint64_t m_frameCounter = 0;
    uint64_t m_startTickMs = 0;

    QuerySlot m_queries[kQuerySlots]{};
    float m_lastGpuMs = 0.0f;
    bool m_hasValidGpuMs = false;
    bool m_syncGpuQueries = false;
    bool m_deviceLost = false;
    HRESULT m_deviceRemovedReason = S_OK;
    bool m_isSoftwareAdapter = false;
    bool m_idleGpuReleased = false;
    float m_motionOptics[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
    float m_motionHover = 0.0f;
    float m_motionPress = 0.0f;
    bool m_externalGlintActive = true;
    bool m_suppressGpuTiming = false;

    struct PreviewValueTransition {
        float from = 0.0f;
        float target = 0.0f;
        uint64_t startQpc = 0u;
        uint32_t durationMs = 0u;
        bool active = false;
    };
    std::vector<PreviewValueTransition> m_previewHoverTransitions;
    std::vector<PreviewValueTransition> m_previewPressTransitions;
    int32_t m_previewHoverTarget = -1;
    int32_t m_previewPressTarget = -1;
    bool m_previewMotionDirty = false;
    bool m_statsPipelineCounted = false;
    bool m_statsSurfaceCounted = false;
    bool m_statsBackdropCounted = false;
};

} // namespace roundly::render

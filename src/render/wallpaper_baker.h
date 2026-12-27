#pragma once

#include "roundly_appearance.h"
#include "roundly_ipc.h"
#include "roundly_types.h"

#include <Windows.h>
#include <d3d11.h>
#include <ShObjIdl_core.h>
#include <winrt/base.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace roundly::render {

struct UvRect {
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 1.0f;
    float v1 = 1.0f;
};

struct DisplayMonitorInfo {
    std::wstring deviceName;
    RECT rcMonitor{};
    uint32_t monitorKey = 0;
    bool isPrimary = false;
};

struct WallpaperSignature {
    std::wstring path;
    uint64_t fileSize = 0;
    uint64_t lastWriteTime = 0;
    DESKTOP_WALLPAPER_POSITION position = DWPOS_FILL;
    COLORREF bgColor = 0;

    bool operator==(const WallpaperSignature&) const noexcept = default;
    bool operator!=(const WallpaperSignature&) const noexcept = default;
};

enum class BackdropFallbackReason : uint32_t {
    None = 0,
    Synthetic = 1,
    Solid = 2,
    DecodeFailed = 3,
    MonitorUnavailable = 4,
    ProbeUnavailable = 5
};

struct StripCropPlan {
    RECT stripRectInMonitor{};
    uint32_t texWidth = 0;
    uint32_t texHeight = 0;
    uint64_t vramBytes = 0;
    UvRect taskbarUvInStrip{};
    uint32_t requestedBlurMarginPx = 0;
    uint32_t effectiveBlurMarginPx = 0;
    uint32_t stripWidthPx = 0;
    uint32_t stripHeightPx = 0;
    float texelScale = 1.0f;
    bool budgetLimited = false;
    bool resolutionReduced = false;
};

struct PreviewCropPlan {
    RECT cropRectInMonitor{};
    RECT textureRectInMonitor{};
    uint32_t cropWidth = 0;
    uint32_t cropHeight = 0;
    uint32_t texWidth = 0;
    uint32_t texHeight = 0;
    UvRect stripUvInTexture{};
    UvRect monitorBackdropUv{};
    bool budgetLimited = false;
    bool resolutionReduced = false;
};

struct WallpaperStageTimings {
    double decodeMs = 0.0;
    double resizeMs = 0.0;
    double analysisMs = 0.0;
    double blurMs = 0.0;
    double uploadMs = 0.0;
    uint64_t scratchBytes = 0;
    uint64_t peakScratchBytes = 0;
    bool usedRoiDecode = false;
    bool usedOverview = false;
    bool usedBlockFallback = false;
    bool usedDiskCache = false;
    uint64_t stripVramBytes = 0;
    uint64_t blurredVramBytes = 0;
    uint64_t micaVramBytes = 0;
    bool stripBudgetLimited = false;
    bool stripResolutionReduced = false;
    float stripTexelScale = 1.0f;
};

struct WallpaperJobSnapshot {
    uint32_t monitorKey = 0;
    uint64_t topologyEpoch = 0;
    uint64_t revision = 0;
    uint32_t widthPx = 0;
    uint32_t heightPx = 0;
    TaskbarEdge edge = TaskbarEdge::Bottom;
    uint64_t wallpaperGeneration = 0;
    RECT monitorRect{};
    uint64_t requestSeq = 0;
    bool lightweight = false;
    uint32_t artificialDelayMs = 0;
    std::wstring filePath;
    DESKTOP_WALLPAPER_POSITION position = DWPOS_FILL;
    COLORREF bgColor = RGB(18, 22, 30);
    uint32_t taskbarWidthPx = 0;
    uint32_t taskbarHeightPx = 0;
    uint32_t blurMarginPx = 48;
    RECT virtualScreenRect{};
    bool hasVirtualScreenRect = false;

    bool operator==(const WallpaperJobSnapshot& o) const noexcept {
        return monitorKey == o.monitorKey &&
            topologyEpoch == o.topologyEpoch &&
            revision == o.revision &&
            widthPx == o.widthPx &&
            heightPx == o.heightPx &&
            edge == o.edge &&
            wallpaperGeneration == o.wallpaperGeneration &&
            monitorRect.left == o.monitorRect.left &&
            monitorRect.top == o.monitorRect.top &&
            monitorRect.right == o.monitorRect.right &&
            monitorRect.bottom == o.monitorRect.bottom &&
            requestSeq == o.requestSeq &&
            lightweight == o.lightweight &&
            artificialDelayMs == o.artificialDelayMs &&
            filePath == o.filePath &&
            position == o.position &&
            bgColor == o.bgColor &&
            taskbarWidthPx == o.taskbarWidthPx &&
            taskbarHeightPx == o.taskbarHeightPx &&
            blurMarginPx == o.blurMarginPx &&
            hasVirtualScreenRect == o.hasVirtualScreenRect &&
            (!hasVirtualScreenRect ||
             (virtualScreenRect.left == o.virtualScreenRect.left &&
              virtualScreenRect.top == o.virtualScreenRect.top &&
              virtualScreenRect.right == o.virtualScreenRect.right &&
              virtualScreenRect.bottom == o.virtualScreenRect.bottom));
    }
};

struct DesktopWallpaperMonitorCandidate {
    RECT rc{};
    bool rectValid = false;
};

struct StripCacheKey {
    std::wstring wallpaperPath;
    uint64_t fileSize = 0;
    uint64_t lastWriteTime = 0;
    DESKTOP_WALLPAPER_POSITION position = DWPOS_FILL;
    COLORREF bgColor = 0;
    RECT monitorRect{};
    RECT virtualScreenRect{};
    bool hasVirtualScreenRect = false;
    TaskbarEdge edge = TaskbarEdge::Bottom;
    uint32_t taskbarWidthPx = 0;
    uint32_t taskbarHeightPx = 0;
    uint32_t blurMarginPx = 48u;
    bool lightweight = false;

    bool operator==(const StripCacheKey& o) const noexcept {
        return wallpaperPath == o.wallpaperPath &&
            fileSize == o.fileSize &&
            lastWriteTime == o.lastWriteTime &&
            position == o.position &&
            bgColor == o.bgColor &&
            monitorRect.left == o.monitorRect.left &&
            monitorRect.top == o.monitorRect.top &&
            monitorRect.right == o.monitorRect.right &&
            monitorRect.bottom == o.monitorRect.bottom &&
            hasVirtualScreenRect == o.hasVirtualScreenRect &&
            (!hasVirtualScreenRect ||
             (virtualScreenRect.left == o.virtualScreenRect.left &&
              virtualScreenRect.top == o.virtualScreenRect.top &&
              virtualScreenRect.right == o.virtualScreenRect.right &&
              virtualScreenRect.bottom == o.virtualScreenRect.bottom)) &&
            edge == o.edge &&
            taskbarWidthPx == o.taskbarWidthPx &&
            taskbarHeightPx == o.taskbarHeightPx &&
            blurMarginPx == o.blurMarginPx &&
            lightweight == o.lightweight;
    }
    bool operator!=(const StripCacheKey& o) const noexcept { return !(*this == o); }
};

struct WgcDirtyRect {
    int32_t x = 0;
    int32_t y = 0;
    int32_t width = 0;
    int32_t height = 0;
};

inline bool IsSupportedWgcBackdropFormat(DXGI_FORMAT format) noexcept {
    return format == DXGI_FORMAT_B8G8R8A8_UNORM ||
           format == DXGI_FORMAT_B8G8R8X8_UNORM;
}

inline bool WgcDirtyRegionsIntersectBox(
    const WgcDirtyRect* rects,
    size_t count,
    uint32_t boxLeft,
    uint32_t boxTop,
    uint32_t boxRight,
    uint32_t boxBottom) noexcept {
    if (!rects || count == 0u) {
        return true;
    }
    if (boxRight <= boxLeft || boxBottom <= boxTop) {
        return false;
    }
    const int64_t bL = static_cast<int64_t>(boxLeft);
    const int64_t bT = static_cast<int64_t>(boxTop);
    const int64_t bR = static_cast<int64_t>(boxRight);
    const int64_t bB = static_cast<int64_t>(boxBottom);
    for (size_t i = 0; i < count; ++i) {
        const WgcDirtyRect& r = rects[i];
        if (r.width <= 0 || r.height <= 0) {
            continue;
        }
        const int64_t rL = static_cast<int64_t>(r.x);
        const int64_t rT = static_cast<int64_t>(r.y);
        const int64_t rR = rL + static_cast<int64_t>(r.width);
        const int64_t rB = rT + static_cast<int64_t>(r.height);
        if (rL < bR && rR > bL && rT < bB && rB > bT) {
            return true;
        }
    }
    return false;
}

inline uint32_t ComputeWgcMinUpdateIntervalMs(
    bool motionOrHoverActive,
    bool batterySaverActive) noexcept {
    if (batterySaverActive) {
        return 50u;
    }
    if (motionOrHoverActive) {
        return 16u;
    }
    return 33u;
}

struct BakedWallpaper {
    winrt::com_ptr<ID3D11Texture2D> texture;
    winrt::com_ptr<ID3D11ShaderResourceView> srv;
    winrt::com_ptr<ID3D11Texture2D> blurredTexture;
    winrt::com_ptr<ID3D11ShaderResourceView> blurredSrv;
    winrt::com_ptr<ID3D11Texture2D> micaTexture;
    winrt::com_ptr<ID3D11ShaderResourceView> micaSrv;
    uint32_t textureWidth = 0;
    uint32_t textureHeight = 0;
    uint64_t blurredVramBytes = 0;
    uint64_t micaVramBytes = 0;
    RECT monitorRect{};
    float monitorU0 = 0.0f;
    float monitorV0 = 0.0f;
    float monitorU1 = 1.0f;
    float monitorV1 = 1.0f;
    DESKTOP_WALLPAPER_POSITION position = DWPOS_FILL;
    COLORREF backgroundColor = RGB(18, 22, 30);
    std::wstring wallpaperPath;
    bool isTiled = false;
    bool isSyntheticFallback = false;
    bool isSolidFallback = false;
    bool isPreCroppedStrip = false;
    uint32_t fallbackReason = 0;
    bool isLightweight = false;
    RECT stripRectInMonitor{};
    UvRect stripUvInTexture{ 0.0f, 0.0f, 1.0f, 1.0f };
    UvRect monitorBackdropUv{ 0.0f, 0.0f, 1.0f, 1.0f };
    uint64_t vramBytes = 0;
    WallpaperSignature signature{};
    roundly::WallpaperAnalysis analysis{};
    uint32_t monitorKey = 0;
    WallpaperStageTimings timings{};
};

struct CpuBakedBackdrop {
    bool valid = false;
    bool isTiled = false;
    bool isSyntheticFallback = false;
    bool isSolidFallback = false;
    bool isPreCroppedStrip = false;
    uint32_t fallbackReason = 0;
    bool lightweight = false;
    DESKTOP_WALLPAPER_POSITION position = DWPOS_FILL;
    COLORREF backgroundColor = RGB(18, 22, 30);
    std::wstring wallpaperPath;
    RECT monitorRect{};
    float monitorU0 = 0.0f;
    float monitorV0 = 0.0f;
    float monitorU1 = 1.0f;
    float monitorV1 = 1.0f;
    RECT stripRectInMonitor{};
    UvRect stripUvInTexture{ 0.0f, 0.0f, 1.0f, 1.0f };
    UvRect monitorBackdropUv{ 0.0f, 0.0f, 1.0f, 1.0f };
    uint32_t texWidth = 0;
    uint32_t texHeight = 0;
    std::vector<uint32_t> sharpPixels;
    uint32_t bw0 = 0, bh0 = 0;
    uint32_t bw1 = 0, bh1 = 0;
    uint32_t bw2 = 0, bh2 = 0;
    uint32_t bw3 = 0, bh3 = 0;
    uint32_t bw4 = 0, bh4 = 0;
    std::vector<uint32_t> mip0;
    std::vector<uint32_t> mip1;
    std::vector<uint32_t> mip2;
    std::vector<uint32_t> mip3;
    std::vector<uint32_t> mip4;
    uint32_t micaWidth = 0;
    uint32_t micaHeight = 0;
    std::vector<uint32_t> micaPixels;
    roundly::WallpaperAnalysis analysis{};
    WallpaperSignature signature{};
    uint32_t monitorKey = 0;
    WallpaperStageTimings timings{};
};

// Per-monitor serialized CPU preparation queue: one active decode and only the latest pending request
// per monitor key; pending requests for other monitors are preserved. Thread-safe.
class WallpaperPrepQueue {
public:
    void Request(const WallpaperJobSnapshot& job);
    bool PopNext(WallpaperJobSnapshot& outJob);
    bool Complete(const WallpaperJobSnapshot& job, HRESULT hr, CpuBakedBackdrop&& cpu);
    bool TakeReady(uint32_t monitorKey, WallpaperJobSnapshot& outJob, HRESULT& outHr, CpuBakedBackdrop& outCpu);
    void CancelActive();
    void CancelAll();
    void CancelMonitor(uint32_t monitorKey);
    void InvalidateTopology(uint64_t newTopologyEpoch);
    const std::atomic<bool>* ActiveCancelFlag() const noexcept { return &m_activeCancel; }
    bool HasActive() const;
    bool HasPending() const;
    size_t ReadyCount() const;
    std::vector<uint32_t> PendingKeys() const;
    uint64_t CurrentTopologyEpoch() const;
private:
    mutable std::mutex m_mutex;
    uint64_t m_nextSeq = 0;
    uint64_t m_topologyEpoch = 0;
    bool m_hasActive = false;
    bool m_activeAccepted = false;
    WallpaperJobSnapshot m_active{};
    std::atomic<bool> m_activeCancel{ false };
    std::map<uint32_t, WallpaperJobSnapshot> m_pending;
    struct ReadyEntry {
        WallpaperJobSnapshot job{};
        HRESULT hr = S_OK;
        CpuBakedBackdrop cpu{};
    };
    std::map<uint32_t, ReadyEntry> m_ready;
};

struct MonitorTopologyReconcileResult {
    std::vector<uint32_t> staleKeys;
    std::vector<uint32_t> activeKeys;
    bool primaryReassigned = false;
    uint32_t primaryKey = 0;
};

class WallpaperBaker {
public:
    // Exact UV crop/tiling math for all 6 DESKTOP_WALLPAPER_POSITION modes (0..5):
    //   0 = DWPOS_CENTER
    //   1 = DWPOS_TILE
    //   2 = DWPOS_STRETCH
    //   3 = DWPOS_FIT
    //   4 = DWPOS_FILL
    //   5 = DWPOS_SPAN
    static HRESULT ComputeCropRect(
        int positionEnum,
        int imgW,
        int imgH,
        int monW,
        int monH,
        float* outU0,
        float* outV0,
        float* outU1,
        float* outV1);

    // Computes deterministic FNV-1a monitor key >= 64 from virtual screen rcMonitor.
    static uint32_t ComputeMonitorKey(const RECT& rc) noexcept;

    // Enumerates active desktop monitors with device names, rcMonitor rects, and keys.
    static std::vector<DisplayMonitorInfo> EnumerateDisplayMonitors();

    // Matches targetRect against candidateRects (exact rect first, then largest intersection area).
    // Returns -1 if no candidate matches or intersects.
    static int MatchMonitorIndexByRect(const std::vector<RECT>& candidateRects, const RECT& targetRect);

    // Selects the matching IDesktopWallpaper candidate skipping invalid/empty GetMonitorRECT entries.
    // Returns -1 when no valid candidate matches (never substitutes targetMonRect or defaults to 0).
    static int SelectWallpaperMonitorCandidate(
        const std::vector<DesktopWallpaperMonitorCandidate>& candidates,
        const RECT& targetMonRect);

    // Versioned binary disk strip cache helpers (%LOCALAPPDATA%\Roundly\cache\strip_cache_v1_<hash>.bin).
    static uint64_t ComputeStripCacheKeyHash(const StripCacheKey& key) noexcept;
    static std::wstring DefaultStripCacheDir();
    static void SetStripCacheDirForTests(const std::wstring& dir);
    static std::wstring StripCachePathForKey(const StripCacheKey& key, const std::wstring& cacheDir = {});
    static bool LoadStripCacheFile(
        const std::wstring& cacheFilePath,
        const StripCacheKey& expectedKey,
        CpuBakedBackdrop& outCpu);
    static bool SaveStripCacheFile(
        const std::wstring& cacheFilePath,
        const StripCacheKey& key,
        const CpuBakedBackdrop& cpu);

    // Queries file size + last write time without decoding image bytes.
    static WallpaperSignature QueryFileSignature(
        const std::wstring& path,
        DESKTOP_WALLPAPER_POSITION pos,
        COLORREF bgColor);

    // Queries current desktop wallpaper signature for the monitor matching targetMonRect.
    static bool QueryCurrentWallpaperSignatureForRect(
        const RECT& targetMonRect,
        WallpaperSignature& outSig);

    // Computes pre-cropped strip dimensions & UV sub-rectangle (e.g., ~2.3 MB VRAM on 4K instead of ~64 MB).
    static StripCropPlan ComputeStripCropPlan(
        const RECT& monRect,
        TaskbarEdge edge,
        uint32_t taskbarWidthPx,
        uint32_t taskbarHeightPx,
        uint32_t blurMarginPx = 48u);

    // Decodes an image file via WIC, samples only the taskbar strip + blurMarginPx into CPU memory,
    // and uploads only the compact strip BGRA8 texture to GPU.
    static HRESULT LoadStripFromImageFile(
        ID3D11Device* device,
        const std::wstring& filePath,
        DESKTOP_WALLPAPER_POSITION pos,
        COLORREF bgColor,
        const RECT& monRect,
        TaskbarEdge edge,
        uint32_t taskbarWidthPx,
        uint32_t taskbarHeightPx,
        uint32_t blurMarginPx,
        BakedWallpaper& outBaked);

    // Resolves the monitor via IDesktopWallpaper by rcMonitor and loads only the taskbar strip texture.
    static HRESULT LoadStripForMonitor(
        ID3D11Device* device,
        const RECT& targetMonRect,
        TaskbarEdge edge,
        uint32_t taskbarWidthPx,
        uint32_t taskbarHeightPx,
        uint32_t blurMarginPx,
        BakedWallpaper& outBaked);

    // Computes UV sub-rectangle for a taskbar strip located at `edge` on a monitor.
    static UvRect ComputeStripUvRect(
        const BakedWallpaper& wp,
        TaskbarEdge edge,
        uint32_t stripWidthPx,
        uint32_t stripHeightPx);

    // Computes normalized [0..1] UV rectangle of a taskbar strip inside the full-monitor Mica texture.
    static UvRect ComputeMicaUvRect(
        const BakedWallpaper& wp,
        TaskbarEdge edge,
        uint32_t stripWidthPx,
        uint32_t stripHeightPx) noexcept;

    // Returns full-monitor UV for synthetic/solid fallbacks (whose Mica is a full-monitor
    // thumbnail) and the strip sub-rect for real pre-cropped strips (R10).
    static UvRect ComputeBackdropMicaUv(
        const BakedWallpaper& wp,
        TaskbarEdge edge,
        uint32_t stripWidthPx,
        uint32_t stripHeightPx) noexcept;

    // Decides whether ReloadBackdrop must start a new decode, including bounded recovery
    // from synthetic/solid fallback when the wallpaper probe is unavailable (R15).
    static bool ShouldReloadBackdrop(
        bool paramsMatchLoaded,
        bool loadedIsFallback,
        bool haveSignature,
        const WallpaperSignature& currentSignature,
        const WallpaperSignature& loadedSignature) noexcept;

    // Computes aspect-preserving preview crop anchored to `edge` and centered along the long axis.
    static PreviewCropPlan ComputePreviewCropPlan(
        const RECT& monRect,
        TaskbarEdge edge,
        uint32_t previewWidthPx,
        uint32_t previewHeightPx,
        uint32_t blurMarginPx = 48u) noexcept;

    // CPU-side wallpaper decoding/analysis/blurring helpers (safe for background threads).
    // lightweight=true decodes only the downscaled overview for analysis + Mica (skips sharp strip and mip pyramid).
    static HRESULT DecodeStripFromImageFileCpu(
        const std::wstring& filePath,
        DESKTOP_WALLPAPER_POSITION pos,
        COLORREF bgColor,
        const RECT& monRect,
        TaskbarEdge edge,
        uint32_t taskbarWidthPx,
        uint32_t taskbarHeightPx,
        uint32_t blurMarginPx,
        CpuBakedBackdrop& outCpu,
        const std::atomic<bool>* cancelFlag = nullptr,
        bool lightweight = false,
        uint32_t artificialDelayMs = 0,
        const RECT* virtualScreenRect = nullptr);

    // Bounded scratch budget for wallpaper CPU preparation (derived from v1.2 memory targets).
    static constexpr uint64_t kScratchBudgetBytes = 64ull * 1024ull * 1024ull;
    // Hard per-monitor sharp strip GPU budget (G03: 4,194,304 B; 7680x144x4 = 4,423,680 B is over).
    static constexpr uint64_t kStripBudgetBytes = 4ull * 1024ull * 1024ull;
    // Minimum blur/UV margin retained when reducing the nominal 48 px margin to fit the strip budget.
    static constexpr uint32_t kMinStripBlurMarginPx = 32u;
    static constexpr uint32_t kMaxStripTextureDim = 16384u;
    static uint64_t EstimateDecodeScratchBytes(
        uint32_t srcW,
        uint32_t srcH,
        uint32_t roiW,
        uint32_t roiH,
        uint32_t overviewW,
        uint32_t overviewH,
        uint32_t stripW,
        uint32_t stripH,
        uint32_t micaW,
        uint32_t micaH) noexcept;
    static HRESULT ValidateScratchBudget(uint64_t bytes) noexcept;
    static HRESULT ValidateStripBudget(uint64_t bytes) noexcept;
    static bool IsStripPlanWithinBudget(const StripCropPlan& plan) noexcept;
    static uint64_t ComputeBlurredPyramidBytes(uint32_t width, uint32_t height) noexcept;
    static uint64_t ComputeBackdropVramBytes(const BakedWallpaper& wp) noexcept;

    // Test-only fault injection for WIC scaler fallback coverage (reset after test).
    static void SetForceWicScalerFailureForTests(bool force) noexcept;
    static bool IsForceWicScalerFailureForTests() noexcept;

    // Reconciles active pipeline keys against enumerated display keys.
    static MonitorTopologyReconcileResult ReconcileMonitorTopology(
        const std::vector<uint32_t>& pipelineKeys,
        const std::vector<uint32_t>& enumeratedKeys,
        uint32_t currentPrimaryKey);

    // Resolves current desktop wallpaper source metadata for a monitor rect without decoding pixels.
    static bool ResolveWallpaperSourceForRect(
        const RECT& targetMonRect,
        std::wstring& outPath,
        DESKTOP_WALLPAPER_POSITION& outPos,
        COLORREF& outBgColor,
        RECT& outResolvedRect);

    // Smoothstep crossfade alpha in [0,1] for elapsed milliseconds over durationMs.
    static float ComputeCrossfadeAlpha(uint64_t elapsedMs, uint64_t durationMs) noexcept;

    // Crossfade progress clock anchored at the moment both textures are ready on a display.
    struct CrossfadeTiming {
        bool active = false;
        uint64_t startTickMs = 0;
        static CrossfadeTiming StartAt(uint64_t readyTickMs) noexcept { return { true, readyTickMs }; }
        float AlphaAt(uint64_t nowTickMs, uint64_t durationMs) const noexcept;
        bool FinishedAt(uint64_t nowTickMs, uint64_t durationMs) const noexcept;
    };

    // Decides whether idle T0/T1 pipelines should release GPU backdrop resources.
    static bool ShouldReleaseIdleGpu(bool allPipelinesLightTier, bool hasActiveCrossfade, bool hasPendingPrep, uint64_t idleMs, uint64_t thresholdMs) noexcept;

    // True when a backdrop is a degraded synthetic/solid fallback that must not replace a healthy image.
    static bool IsDegradedBackdrop(const BakedWallpaper& wp) noexcept;
    static bool ShouldReplaceBackdrop(const BakedWallpaper& previous, const BakedWallpaper& candidate) noexcept;

    // Resolves initial taskbar edge for a new pipeline: known live AppBar edge wins for non-explicit surface requests.
    static TaskbarEdge ResolveInitialTaskbarEdge(
        bool explicitLayout,
        bool appBarQuerySucceeded,
        TaskbarEdge appBarEdge,
        TaskbarEdge requestedEdge) noexcept;

    // Resolves current primary monitor key honoring explicit startup selection while it stays enumerated.
    static uint32_t ResolvePrimaryMonitorKey(
        uint32_t currentPrimaryKey,
        uint32_t actualPrimaryKey,
        const std::vector<uint32_t>& enumeratedKeys,
        bool explicitSelection) noexcept;

    static HRESULT DecodePreviewFromImageFileCpu(
        const std::wstring& filePath,
        DESKTOP_WALLPAPER_POSITION pos,
        COLORREF bgColor,
        const RECT& monRect,
        TaskbarEdge edge,
        uint32_t previewWidthPx,
        uint32_t previewHeightPx,
        CpuBakedBackdrop& outCpu,
        const std::atomic<bool>* cancelFlag = nullptr);

    static HRESULT DecodePreviewMonitorBackdropCpu(
        uint32_t monitorKey,
        TaskbarEdge edge,
        uint32_t previewWidthPx,
        uint32_t previewHeightPx,
        CpuBakedBackdrop& outCpu,
        const std::atomic<bool>* cancelFlag = nullptr);

    static HRESULT UploadCpuBackdropToGpu(
        ID3D11Device* device,
        const CpuBakedBackdrop& cpu,
        BakedWallpaper& outBaked);

    // Detects Wallpaper Engine (WPEVideoWallpaper), Lively Wallpaper, or active live video
    // wallpaper child windows hosted under Progman / WorkerW.
    static bool DetectLiveWallpaper(std::wstring* outDetectedClass = nullptr);

    // Loads desktop wallpaper for `monitorIndex` via IDesktopWallpaper + WIC and uploads
    // a BGRA8 GPU texture to `device`. Falls back to background color / synthetic texture if needed.
    static HRESULT LoadForMonitor(
        ID3D11Device* device,
        uint32_t monitorIndex,
        uint32_t fallbackWidth,
        uint32_t fallbackHeight,
        BakedWallpaper& outBaked);

    // Decodes an image file via WIC into a D3D11 BGRA8 texture (downscaling if > maxDim).
    static HRESULT LoadImageFileToTexture(
        ID3D11Device* device,
        const std::wstring& filePath,
        uint32_t maxDim,
        winrt::com_ptr<ID3D11Texture2D>& outTex,
        winrt::com_ptr<ID3D11ShaderResourceView>& outSrv,
        uint32_t& outImgW,
        uint32_t& outImgH,
        uint32_t& outTexW,
        uint32_t& outTexH);

    // Creates a rich high-contrast synthetic gradient/mesh backdrop for preview or fallback.
    static HRESULT CreateSyntheticBackdrop(
        ID3D11Device* device,
        uint32_t width,
        uint32_t height,
        BakedWallpaper& outBaked);

    // Creates a solid-color backdrop texture from a Win32 COLORREF.
    static HRESULT CreateSolidBackdrop(
        ID3D11Device* device,
        COLORREF color,
        uint32_t monW,
        uint32_t monH,
        BakedWallpaper& outBaked);
};

// Joinable stop-aware worker thread: Stop() guarantees the task finished before owner cleanup.
class StoppableThread {
public:
    StoppableThread() = default;
    ~StoppableThread() { Stop(); }
    StoppableThread(const StoppableThread&) = delete;
    StoppableThread& operator=(const StoppableThread&) = delete;

    bool Start(std::function<void()> task);
    void RequestStop() noexcept;
    void Join() noexcept;
    void Stop() noexcept;
    bool Joinable() const noexcept { return m_thread.joinable(); }
    bool StopRequested() const noexcept { return m_stopRequested.load(std::memory_order_acquire); }

private:
    std::thread m_thread;
    std::atomic<bool> m_stopRequested{ false };
};

} // namespace roundly::render

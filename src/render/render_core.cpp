#include "roundly_render_api.h"
#include "roundly_appearance.h"
#include "roundly_motion.h"
#include "glass_renderer.h"
#include "wallpaper_baker.h"

#include <Unknwn.h>
#include <dxgi.h>
#include <dxgi1_3.h>
#include <winrt/base.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <thread>

namespace {

// WinUI 3 Microsoft.UI.Xaml.Controls.SwapChainPanel native interop interface
MIDL_INTERFACE("63AAD0B8-7C24-40FF-85A8-640D944CC325")
ISwapChainPanelNativeWinUI3 : public IUnknown {
public:
    virtual HRESULT STDMETHODCALLTYPE SetSwapChain(IDXGISwapChain* swapChain) = 0;
};

// UWP Windows.UI.Xaml.Controls.SwapChainPanel native interop interface
MIDL_INTERFACE("F92F19D2-3ADE-45A6-A20C-F6F1EA90554B")
ISwapChainPanelNativeUwp : public IUnknown {
public:
    virtual HRESULT STDMETHODCALLTYPE SetSwapChain(IDXGISwapChain* swapChain) = 0;
};

bool detect_os_system_light() noexcept {
    DWORD value = 0;
    DWORD cb = sizeof(value);
    LSTATUS st = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"SystemUsesLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &value,
        &cb);
    if (st == ERROR_SUCCESS) {
        return value != 0;
    }
    cb = sizeof(value);
    st = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &value,
        &cb);
    return (st == ERROR_SUCCESS) && (value != 0);
}

bool detect_os_transparency_enabled() noexcept {
    DWORD value = 0;
    DWORD cb = sizeof(value);
    const LSTATUS st = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"EnableTransparency",
        RRF_RT_REG_DWORD,
        nullptr,
        &value,
        &cb);
    // Missing value defaults to enabled (Windows default).
    return (st != ERROR_SUCCESS) || (value != 0);
}

bool detect_os_high_contrast() noexcept {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0)) {
        return (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
    }
    return false;
}

bool is_valid_swatch_material_id(uint32_t id) noexcept {
    switch (static_cast<roundly::MaterialId>(id)) {
        case roundly::MaterialId::LiquidGlass:
        case roundly::MaterialId::Clear:
        case roundly::MaterialId::Acrylic:
        case roundly::MaterialId::Blur:
        case roundly::MaterialId::Mica:
        case roundly::MaterialId::MicaAlt:
        case roundly::MaterialId::Solid:
            return true;
        default:
            return false;
    }
}

// Self-contained background decode job. Owned by PreviewInstance while active and by
// the worker thread while running, so Destroy/new requests never join or wait (R29).
struct BackdropJob {
    std::mutex mutex;
    std::atomic<bool> cancelFlag{ false };
    std::atomic<bool> completed{ false };
    uint64_t epoch = 0;
    uint32_t requestedMonitorKey = 0;
    roundly::TaskbarEdge edge = roundly::TaskbarEdge::Bottom;
    uint32_t w = 0;
    uint32_t h = 0;
    HRESULT hr = E_PENDING;
    uint32_t actualMonitorKey = 0;
    bool isSyntheticFallback = false;
    bool isSolidFallback = false;
    uint32_t fallbackReason = 0;
    roundly::render::CpuBakedBackdrop cpu{};
};

struct PreviewInstance {
    std::mutex mutex;
    roundly::render::GlassRenderer renderer;
    winrt::com_ptr<ISwapChainPanelNativeWinUI3> boundWinUI3Panel;
    winrt::com_ptr<ISwapChainPanelNativeUwp> boundUwpPanel;
    float scaleX = 1.0f;
    float scaleY = 1.0f;

    uint32_t monitorKey = 0;
    roundly::TaskbarEdge edge = roundly::TaskbarEdge::Bottom;
    uint32_t widthPx = 0;
    uint32_t heightPx = 0;
    uint32_t dpi = 96u;
    bool backdropDirty = true;
    bool hasLoadedBackdrop = false;
    roundly::render::WallpaperSignature loadedSignature{};
    uint32_t loadedMonitorKey = 0;
    uint32_t loadedRequestedMonitorKey = 0;
    roundly::TaskbarEdge loadedEdge = roundly::TaskbarEdge::Bottom;
    uint32_t loadedWidthPx = 0;
    uint32_t loadedHeightPx = 0;
    bool loadedIsFallback = false;
    uint32_t loadedFallbackReason = 0;
    uint64_t uploadedEpoch = 0;
    uint64_t reportedEpoch = 0;

    // Non-blocking async decode state. Worker never touches PreviewInstance.
    std::shared_ptr<BackdropJob> activeJob;
    uint64_t nextJobEpoch = 0;
    uint32_t reloadAttempts = 0;
    uint32_t decodeCount = 0;
    uint32_t lastFallbackReason = 0;

    void DetachPanel() {
        if (boundWinUI3Panel) {
            boundWinUI3Panel->SetSwapChain(nullptr);
            boundWinUI3Panel = nullptr;
        }
        if (boundUwpPanel) {
            boundUwpPanel->SetSwapChain(nullptr);
            boundUwpPanel = nullptr;
        }
    }
};

void run_backdrop_job(std::shared_ptr<BackdropJob> job) {
    if (!job) return;

    roundly::render::CpuBakedBackdrop cpu{};
    HRESULT hr = E_ABORT;
    if (!job->cancelFlag.load(std::memory_order_acquire)) {
        hr = roundly::render::WallpaperBaker::DecodePreviewMonitorBackdropCpu(
            job->requestedMonitorKey,
            job->edge,
            job->w,
            job->h,
            cpu,
            &job->cancelFlag);
    }

    {
        std::lock_guard<std::mutex> lock(job->mutex);
        if (!job->cancelFlag.load(std::memory_order_acquire)) {
            job->hr = hr;
            job->actualMonitorKey = cpu.valid ? cpu.monitorKey : 0u;
            job->isSyntheticFallback = cpu.isSyntheticFallback;
            job->isSolidFallback = cpu.isSolidFallback;
            job->fallbackReason = cpu.fallbackReason;
            job->cpu = std::move(cpu);
        } else {
            job->hr = E_ABORT;
        }
    }
    job->completed.store(true, std::memory_order_release);
}

void cancel_active_job(PreviewInstance* inst) noexcept {
    if (!inst || !inst->activeJob) return;
    inst->activeJob->cancelFlag.store(true, std::memory_order_release);
    inst->activeJob.reset();
}

void start_async_backdrop_reload(PreviewInstance* inst) {
    if (!inst) return;

    if (inst->activeJob) {
        const auto& current = inst->activeJob;
        const bool sameParams =
            !current->cancelFlag.load(std::memory_order_acquire) &&
            current->requestedMonitorKey == inst->monitorKey &&
            current->edge == inst->edge &&
            current->w == inst->widthPx &&
            current->h == inst->heightPx;
        if (sameParams) {
            // One decode per key/geometry; coalesce duplicate requests (R29).
            return;
        }
        current->cancelFlag.store(true, std::memory_order_release);
        inst->activeJob.reset();
    }

    auto job = std::make_shared<BackdropJob>();
    job->epoch = ++inst->nextJobEpoch;
    job->requestedMonitorKey = inst->monitorKey;
    job->edge = inst->edge;
    job->w = inst->widthPx;
    job->h = inst->heightPx;
    inst->activeJob = job;
    ++inst->reloadAttempts;
    ++inst->decodeCount;

    try {
        std::thread(run_backdrop_job, job).detach();
    } catch (...) {
        std::lock_guard<std::mutex> lock(job->mutex);
        job->hr = E_FAIL;
        job->completed.store(true, std::memory_order_release);
    }
}

void invalidate_loaded_backdrop(PreviewInstance* inst) noexcept {
    if (!inst) return;
    inst->backdropDirty = true;
    inst->hasLoadedBackdrop = false;
    inst->loadedSignature = {};
    inst->loadedMonitorKey = 0u;
    inst->loadedRequestedMonitorKey = 0u;
    inst->loadedEdge = roundly::TaskbarEdge::Bottom;
    inst->loadedWidthPx = 0u;
    inst->loadedHeightPx = 0u;
    inst->loadedIsFallback = false;
    inst->loadedFallbackReason = 0u;
}

// Uploads a finished background CPU decode if ready. Returns S_OK if a newly decoded backdrop uploaded,
// S_FALSE if pending or unchanged/failed without update. Caller must hold inst->mutex.
HRESULT try_consume_completed_backdrop(PreviewInstance* inst) {
    if (!inst) return E_INVALIDARG;
    if (!inst->activeJob) return S_FALSE;
    if (!inst->activeJob->completed.load(std::memory_order_acquire)) return S_FALSE;

    std::shared_ptr<BackdropJob> job = inst->activeJob;
    roundly::render::CpuBakedBackdrop cpu{};
    HRESULT decodeHr = S_FALSE;
    uint64_t compEpoch = 0;
    uint32_t actualKey = 0;
    uint32_t reqKey = 0;
    roundly::TaskbarEdge compEdge = roundly::TaskbarEdge::Bottom;
    uint32_t compW = 0;
    uint32_t compH = 0;
    bool isSyn = false;
    bool isSolid = false;
    uint32_t fbReason = 0;
    bool cancelled = false;
    {
        std::lock_guard<std::mutex> lock(job->mutex);
        cancelled = job->cancelFlag.load(std::memory_order_acquire);
        if (!cancelled) {
            decodeHr = job->hr;
            compEpoch = job->epoch;
            actualKey = job->actualMonitorKey;
            reqKey = job->requestedMonitorKey;
            compEdge = job->edge;
            compW = job->w;
            compH = job->h;
            isSyn = job->isSyntheticFallback;
            isSolid = job->isSolidFallback;
            fbReason = job->fallbackReason;
            cpu = std::move(job->cpu);
        }
    }
    if (inst->activeJob == job) {
        inst->activeJob.reset();
    }
    if (cancelled) {
        return S_FALSE;
    }
    if (FAILED(decodeHr) || !cpu.valid || !inst->renderer.Device()) {
        if (FAILED(decodeHr)) {
            inst->lastFallbackReason = static_cast<uint32_t>(roundly::render::BackdropFallbackReason::DecodeFailed);
        }
        return S_FALSE;
    }

    roundly::render::BakedWallpaper wp{};
    HRESULT upHr = roundly::render::WallpaperBaker::UploadCpuBackdropToGpu(
        inst->renderer.Device(), cpu, wp);
    if (FAILED(upHr)) {
        return upHr;
    }

    const uint32_t resolvedKey = actualKey != 0u ? actualKey : cpu.monitorKey;
    inst->loadedSignature = wp.signature;
    inst->loadedMonitorKey = resolvedKey;
    inst->loadedRequestedMonitorKey = reqKey;
    inst->loadedEdge = compEdge;
    inst->loadedWidthPx = compW;
    inst->loadedHeightPx = compH;
    inst->loadedIsFallback = isSyn || isSolid || fbReason != 0u;
    inst->loadedFallbackReason = fbReason;
    if (fbReason != 0u) {
        inst->lastFallbackReason = fbReason;
    }
    const bool keyMatches = (inst->monitorKey == 0u) || (resolvedKey == inst->monitorKey);
    const bool matchesActive =
        keyMatches &&
        (compEdge == inst->edge) &&
        (compW == inst->widthPx) &&
        (compH == inst->heightPx);
    inst->hasLoadedBackdrop = matchesActive;
    inst->backdropDirty = !matchesActive;
    if (matchesActive) {
        inst->uploadedEpoch = compEpoch;
    }
    inst->renderer.SetBakedWallpaper(std::move(wp), inst->edge);
    return matchesActive ? S_OK : S_FALSE;
}

bool query_current_signature_for_key(
    uint32_t monitorKey,
    uint32_t w,
    uint32_t h,
    roundly::render::WallpaperSignature& outSig,
    uint32_t& outActualKey,
    bool& outMatched) {
    outActualKey = 0u;
    outMatched = false;
    RECT targetRect{ 0, 0, static_cast<LONG>(std::max(1u, w)), static_cast<LONG>(std::max(1u, h)) };
    const auto monitors = roundly::render::WallpaperBaker::EnumerateDisplayMonitors();
    if (!monitors.empty()) {
        if (monitorKey != 0u) {
            for (const auto& m : monitors) {
                if (m.monitorKey == monitorKey) {
                    targetRect = m.rcMonitor;
                    outActualKey = m.monitorKey;
                    outMatched = true;
                    break;
                }
            }
        }
        if (!outMatched) {
            targetRect = monitors.front().rcMonitor;
            outActualKey = monitors.front().monitorKey;
            if (monitorKey == 0u) {
                outMatched = true;
            }
        }
    }
    const bool ok = roundly::render::WallpaperBaker::QueryCurrentWallpaperSignatureForRect(targetRect, outSig);
    if (!ok) {
        outMatched = false;
    }
    return ok;
}

PreviewInstance* to_instance(RoundlyPreviewHandle h) {
    return reinterpret_cast<PreviewInstance*>(h);
}

uint64_t query_qpc() noexcept {
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return static_cast<uint64_t>(value.QuadPart);
}

HRESULT apply_swapchain_scale(PreviewInstance* inst) {
    if (!inst) return E_INVALIDARG;
    IDXGISwapChain1* sc1 = inst->renderer.SwapChain();
    if (!sc1) return S_FALSE;
    winrt::com_ptr<IDXGISwapChain2> sc2;
    HRESULT hr = sc1->QueryInterface(__uuidof(IDXGISwapChain2), sc2.put_void());
    if (FAILED(hr) || !sc2) {
        return hr;
    }
    DXGI_MATRIX_3X2_F m{};
    m._11 = std::clamp(inst->scaleX, 0.1f, 4.0f);
    m._22 = std::clamp(inst->scaleY, 0.1f, 4.0f);
    return sc2->SetMatrixTransform(&m);
}

} // namespace

extern "C" {

ROUNDLY_RENDER_API RoundlyPreviewHandle __stdcall RoundlyPreview_Create(uint32_t widthPx, uint32_t heightPx) {
    if (widthPx == 0 || heightPx == 0) {
        return nullptr;
    }

    auto inst = std::make_unique<PreviewInstance>();
    inst->widthPx = widthPx;
    inst->heightPx = heightPx;

    // InitializeComposition loads synthetic twilight backdrop immediately with zero UI stall.
    HRESULT hr = inst->renderer.InitializeComposition(widthPx, heightPx);
    if (FAILED(hr)) {
        return nullptr;
    }

    inst->renderer.SetPreviewSystemLight(detect_os_system_light());
    inst->renderer.SetExternalGlintActive(false);
    inst->renderer.ResetPreviewPointerMotion();
    start_async_backdrop_reload(inst.get());
    return inst.release();
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_BindSwapChainPanel(RoundlyPreviewHandle h, void* swapChainPanelAbi) {
    auto* inst = to_instance(h);
    if (!inst || !swapChainPanelAbi) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    IDXGISwapChain1* swapChain = inst->renderer.SwapChain();
    if (!swapChain) {
        return E_UNEXPECTED;
    }

    auto* unk = reinterpret_cast<IUnknown*>(swapChainPanelAbi);

    // 1. Try WinUI 3 ISwapChainPanelNative ({63AAD0B8-7C24-40FF-85A8-640D944CC325})
    winrt::com_ptr<ISwapChainPanelNativeWinUI3> winui3Panel;
    HRESULT hr = unk->QueryInterface(__uuidof(ISwapChainPanelNativeWinUI3), winui3Panel.put_void());
    if (SUCCEEDED(hr) && winui3Panel) {
        inst->DetachPanel();
        hr = winui3Panel->SetSwapChain(swapChain);
        if (SUCCEEDED(hr)) {
            inst->boundWinUI3Panel = std::move(winui3Panel);
            apply_swapchain_scale(inst);
        }
        return hr;
    }

    // 2. Fallback to UWP ISwapChainPanelNative ({F92F19D2-3ADE-45A6-A20C-F6F1EA90554B})
    winrt::com_ptr<ISwapChainPanelNativeUwp> uwpPanel;
    hr = unk->QueryInterface(__uuidof(ISwapChainPanelNativeUwp), uwpPanel.put_void());
    if (SUCCEEDED(hr) && uwpPanel) {
        inst->DetachPanel();
        hr = uwpPanel->SetSwapChain(swapChain);
        if (SUCCEEDED(hr)) {
            inst->boundUwpPanel = std::move(uwpPanel);
            apply_swapchain_scale(inst);
        }
        return hr;
    }

    return hr;
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_UpdateConfig(RoundlyPreviewHandle h, const roundly::RoundlyConfigSnapshot* cfg) {
    auto* inst = to_instance(h);
    if (!inst || !cfg) {
        return E_INVALIDARG;
    }
    if (cfg->protocolVersion != 0 && cfg->protocolVersion != roundly::kProtocolVersion) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    inst->renderer.SetConfigForPreview(*cfg);
    return S_OK;
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_UpdateCursor(RoundlyPreviewHandle h, float x, float y) {
    auto* inst = to_instance(h);
    if (!inst) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    inst->renderer.SetCursor(x, y);
    return S_OK;
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_UpdatePointer(
    RoundlyPreviewHandle h,
    uint32_t phase,
    float xPx,
    float yPx) {
    auto* inst = to_instance(h);
    if (!inst) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    return inst->renderer.SetPreviewPointerPhase(phase, xPx, yPx, query_qpc()) ? S_OK : E_INVALIDARG;
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_TickMotion(RoundlyPreviewHandle h, uint32_t* needsNextFrame) {
    auto* inst = to_instance(h);
    if (!inst || !needsNextFrame) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    *needsNextFrame = inst->renderer.TickPreviewPointerMotion(query_qpc()) ? 1u : 0u;
    return S_OK;
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_Resize(RoundlyPreviewHandle h, uint32_t widthPx, uint32_t heightPx) {
    auto* inst = to_instance(h);
    if (!inst || widthPx == 0 || heightPx == 0) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    const bool sizeChanged = (widthPx != inst->widthPx || heightPx != inst->heightPx);
    inst->widthPx = widthPx;
    inst->heightPx = heightPx;
    HRESULT hr = inst->renderer.Resize(widthPx, heightPx);
    if (SUCCEEDED(hr)) {
        apply_swapchain_scale(inst);
        if (sizeChanged) {
            invalidate_loaded_backdrop(inst);
            start_async_backdrop_reload(inst);
        }
    }
    return hr;
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_SetScale(RoundlyPreviewHandle h, float scaleX, float scaleY) {
    auto* inst = to_instance(h);
    if (!inst || scaleX <= 0.0f || scaleY <= 0.0f) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    inst->scaleX = scaleX;
    inst->scaleY = scaleY;
    return apply_swapchain_scale(inst);
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_SetEdge(RoundlyPreviewHandle h, uint32_t edge) {
    auto* inst = to_instance(h);
    if (!inst || edge > static_cast<uint32_t>(roundly::TaskbarEdge::Bottom)) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    const auto nextEdge = static_cast<roundly::TaskbarEdge>(edge);
    const bool edgeChanged = (nextEdge != inst->edge);
    inst->edge = nextEdge;
    inst->renderer.SetPreviewEdge(nextEdge);
    if (edgeChanged) {
        invalidate_loaded_backdrop(inst);
        start_async_backdrop_reload(inst);
    }
    return S_OK;
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_SetMonitor(RoundlyPreviewHandle h, uint32_t monitorKey) {
    auto* inst = to_instance(h);
    if (!inst) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    const bool matchesLoaded =
        (monitorKey == inst->monitorKey) &&
        inst->hasLoadedBackdrop &&
        !inst->backdropDirty &&
        inst->loadedRequestedMonitorKey == monitorKey &&
        (monitorKey == 0u || inst->loadedMonitorKey == monitorKey) &&
        (inst->loadedEdge == inst->edge) &&
        (inst->loadedWidthPx == inst->widthPx) &&
        (inst->loadedHeightPx == inst->heightPx);
    if (matchesLoaded) {
        return S_FALSE;
    }
    inst->monitorKey = monitorKey;
    invalidate_loaded_backdrop(inst);
    start_async_backdrop_reload(inst);
    return S_OK;
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_SetBackdropParams(
    RoundlyPreviewHandle h,
    uint32_t monitorKey,
    uint32_t edge) {
    auto* inst = to_instance(h);
    if (!inst || edge > static_cast<uint32_t>(roundly::TaskbarEdge::Bottom)) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    const auto nextEdge = static_cast<roundly::TaskbarEdge>(edge);
    const bool changed = (monitorKey != inst->monitorKey) || (nextEdge != inst->edge);
    const bool matchesLoaded =
        !changed &&
        inst->hasLoadedBackdrop &&
        !inst->backdropDirty &&
        inst->loadedRequestedMonitorKey == monitorKey &&
        (monitorKey == 0u || inst->loadedMonitorKey == monitorKey) &&
        (inst->loadedEdge == nextEdge) &&
        (inst->loadedWidthPx == inst->widthPx) &&
        (inst->loadedHeightPx == inst->heightPx);
    if (matchesLoaded) {
        return S_FALSE;
    }
    inst->monitorKey = monitorKey;
    inst->edge = nextEdge;
    inst->renderer.SetPreviewEdge(nextEdge);
    invalidate_loaded_backdrop(inst);
    start_async_backdrop_reload(inst);
    return S_OK;
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_SetDpi(RoundlyPreviewHandle h, uint32_t dpi) {
    auto* inst = to_instance(h);
    if (!inst || dpi == 0u) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    inst->dpi = dpi;
    inst->renderer.SetDpi(dpi);
    return S_OK;
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_SetAppearance(
    RoundlyPreviewHandle h,
    const roundly::RoundlyMonitorAppearancePayload* appearance) {
    auto* inst = to_instance(h);
    if (!inst || !appearance || !roundly::is_valid_monitor_appearance_payload(*appearance)) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    inst->renderer.SetMaterial(appearance->material);
    inst->renderer.SetAppearance(*appearance);
    return S_OK;
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_ReloadBackdrop(RoundlyPreviewHandle h) {
    auto* inst = to_instance(h);
    if (!inst) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    HRESULT hrReady = try_consume_completed_backdrop(inst);
    if (FAILED(hrReady)) {
        return hrReady;
    }

    if (inst->activeJob && !inst->activeJob->completed.load(std::memory_order_acquire)) {
        return S_FALSE;
    }

    const uint64_t curEpoch = inst->activeJob ? inst->activeJob->epoch : inst->nextJobEpoch;
    const bool paramsMatchLoaded =
        inst->hasLoadedBackdrop &&
        !inst->backdropDirty &&
        inst->loadedRequestedMonitorKey == inst->monitorKey &&
        (inst->monitorKey == 0u || inst->loadedMonitorKey == inst->monitorKey) &&
        (inst->loadedEdge == inst->edge) &&
        (inst->loadedWidthPx == inst->widthPx) &&
        (inst->loadedHeightPx == inst->heightPx);

    if (paramsMatchLoaded &&
        inst->uploadedEpoch == curEpoch &&
        inst->uploadedEpoch > inst->reportedEpoch) {
        inst->reportedEpoch = inst->uploadedEpoch;
        return S_OK;
    }

    roundly::render::WallpaperSignature curSig{};
    uint32_t actualKey = 0u;
    bool matched = false;
    const bool haveSig = query_current_signature_for_key(
        inst->monitorKey, inst->widthPx, inst->heightPx, curSig, actualKey, matched);
    const bool topologyChanged =
        paramsMatchLoaded &&
        matched &&
        actualKey != 0u &&
        inst->loadedMonitorKey != 0u &&
        actualKey != inst->loadedMonitorKey;

    const bool needReload =
        topologyChanged ||
        roundly::render::WallpaperBaker::ShouldReloadBackdrop(
            paramsMatchLoaded,
            inst->loadedIsFallback,
            haveSig,
            curSig,
            inst->loadedSignature);
    if (needReload) {
        if (!haveSig && inst->loadedIsFallback) {
            inst->lastFallbackReason = static_cast<uint32_t>(roundly::render::BackdropFallbackReason::ProbeUnavailable);
        }
        // Keep the last actual resolved monitor key/reason for diagnostics while
        // the replacement decode is pending (R28).
        inst->backdropDirty = true;
        inst->hasLoadedBackdrop = false;
        inst->loadedSignature = {};
        start_async_backdrop_reload(inst);
    }
    return S_FALSE;
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_GetBackdropStats(
    RoundlyPreviewHandle h,
    RoundlyPreviewBackdropStats* outStats) {
    auto* inst = to_instance(h);
    if (!inst || !outStats) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    outStats->reloadAttempts = inst->reloadAttempts;
    outStats->decodeCount = inst->decodeCount;
    outStats->fallbackReason = inst->lastFallbackReason != 0u ? inst->lastFallbackReason : inst->loadedFallbackReason;
    outStats->requestedMonitorKey = inst->monitorKey;
    outStats->loadedMonitorKey = inst->loadedMonitorKey;
    outStats->hasLoadedBackdrop = inst->hasLoadedBackdrop ? 1u : 0u;
    return S_OK;
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_RenderFrame(RoundlyPreviewHandle h, float* outGpuMs) {
    auto* inst = to_instance(h);
    if (!inst) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    try_consume_completed_backdrop(inst);
    return inst->renderer.RenderFrame(outGpuMs, true);
}

ROUNDLY_RENDER_API void __stdcall RoundlyPreview_Destroy(RoundlyPreviewHandle h) {
    auto* inst = to_instance(h);
    if (!inst) {
        return;
    }
    // Cancel without waiting: the detached job owns its state and exits on its own (R29).
    {
        std::lock_guard<std::mutex> lock(inst->mutex);
        cancel_active_job(inst);
        inst->DetachPanel();
        inst->renderer.Shutdown();
    }
    delete inst;
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyWallpaper_ComputeCropRect(
    int positionEnum,
    int imgW,
    int imgH,
    int monW,
    int monH,
    float* outU0,
    float* outV0,
    float* outU1,
    float* outV1) {
    return roundly::render::WallpaperBaker::ComputeCropRect(
        positionEnum, imgW, imgH, monW, monH, outU0, outV0, outU1, outV1);
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_RenderMaterialSwatches(
    uint32_t monitorKey,
    uint32_t edge,
    uint32_t dpi,
    uint32_t swatchWidthPx,
    uint32_t swatchHeightPx,
    const RoundlyMaterialSwatchRequest* requests,
    uint32_t requestCount,
    uint8_t* outBgraBuffers,
    uint32_t outBgraBufferBytes) {
    try {
    if (!requests || !outBgraBuffers) {
        return E_INVALIDARG;
    }
    if (swatchWidthPx < 32u || swatchWidthPx > 512u ||
        swatchHeightPx < 20u || swatchHeightPx > 256u ||
        requestCount < 1u || requestCount > 16u) {
        return E_INVALIDARG;
    }
    if (edge > static_cast<uint32_t>(roundly::TaskbarEdge::Bottom)) {
        return E_INVALIDARG;
    }
    for (uint32_t i = 0u; i < requestCount; ++i) {
        if (!is_valid_swatch_material_id(requests[i].materialId)) {
            return E_INVALIDARG;
        }
    }
    const uint64_t strideBytes64 = static_cast<uint64_t>(swatchWidthPx) *
        static_cast<uint64_t>(swatchHeightPx) * 4ull;
    const uint64_t requiredBytes = strideBytes64 * static_cast<uint64_t>(requestCount);
    if (requiredBytes == 0ull || requiredBytes > static_cast<uint64_t>(outBgraBufferBytes)) {
        return E_INVALIDARG;
    }

    const bool osTransparency = detect_os_transparency_enabled();
    const bool osHighContrast = detect_os_high_contrast();

    roundly::render::GlassRenderer renderer;
    HRESULT hr = renderer.InitializeOffscreen(swatchWidthPx, swatchHeightPx, false);
    if (FAILED(hr)) {
        return hr;
    }
    renderer.SetPreviewBackdropMode(true);

    // Decode the real active monitor taskbar strip crop once; keep the synthetic fallback on failure.
    bool loadedReal = false;
    {
        roundly::render::CpuBakedBackdrop cpu{};
        const HRESULT decodeHr = roundly::render::WallpaperBaker::DecodePreviewMonitorBackdropCpu(
            monitorKey,
            static_cast<roundly::TaskbarEdge>(edge),
            swatchWidthPx,
            swatchHeightPx,
            cpu,
            nullptr);
        if (SUCCEEDED(decodeHr) && cpu.valid) {
            roundly::render::BakedWallpaper wp{};
            if (SUCCEEDED(roundly::render::WallpaperBaker::UploadCpuBackdropToGpu(renderer.Device(), cpu, wp))) {
                renderer.SetBakedWallpaper(std::move(wp), static_cast<roundly::TaskbarEdge>(edge));
                loadedReal = true;
            }
        }
    }
    if (!loadedReal) {
        if (FAILED(renderer.LoadSyntheticBackdrop())) {
            return E_FAIL;
        }
    }

    renderer.SetDpi(std::max(96u, dpi));

    const float sw = static_cast<float>(swatchWidthPx);
    const float sh = static_cast<float>(swatchHeightPx);
    const float pillW = sw * 0.78f;
    const float pillH = sh * 0.64f;
    roundly::RoundlyShapeRect pill{};
    pill.x = (sw - pillW) * 0.5f;
    pill.y = (sh - pillH) * 0.5f;
    pill.w = pillW;
    pill.h = pillH;
    pill.cornerRadius = (std::min)(pillW, pillH) * 0.45f;
    pill.squircleExp = 3.2f;
    pill.groupId = 1u;
    pill.flags = roundly::liquid_optics::kShapeFlagIsland;
    renderer.SetSwatchShape(pill);

    const uint32_t strideBytes = static_cast<uint32_t>(strideBytes64);
    for (uint32_t i = 0u; i < requestCount; ++i) {
        const RoundlyMaterialSwatchRequest& req = requests[i];
        const auto matId = static_cast<roundly::MaterialId>(req.materialId);
        const bool isSolidSwatch = (matId == roundly::MaterialId::Solid);
        roundly::GlassMaterialParams mat = roundly::make_material(matId, req.variant);
        if (isSolidSwatch) {
            mat.tintOpacity = 1.0f;
        }

        roundly::AppearanceContext ctx{};
        ctx.systemLight = (req.systemLight != 0u);
        ctx.adaptiveWallpaperColor = (req.adaptiveColor != 0u);
        ctx.transparencyEnabled = osTransparency;
        ctx.highContrast = osHighContrast;
        ctx.surfaceReady = true;
        const roundly::WallpaperAnalysis& analysis = renderer.CurrentWallpaperAnalysis();
        const roundly::ResolvedMaterialAppearance resolved =
            roundly::resolve_material_appearance(mat, analysis, ctx);

        roundly::RoundlyMonitorAppearancePayload ap{};
        ap.version = roundly::kAppearancePayloadVersion;
        ap.sizeBytes = sizeof(ap);
        ap.effectiveTier = static_cast<uint32_t>(roundly::RenderTier::T2_BakedExact);
        ap.flags = resolved.flags;
        ap.analysis = roundly::analysis_to_payload(analysis);
        ap.material = mat;
        ap.tintR = resolved.tint.r;
        ap.tintG = resolved.tint.g;
        ap.tintB = resolved.tint.b;
        ap.tintOpacity = isSolidSwatch ? 1.0f : resolved.tintOpacity;
        ap.luminosityOpacity = resolved.luminosityOpacity;
        ap.noiseOpacity = resolved.noiseOpacity;
        ap.strokeR = resolved.stroke.r;
        ap.strokeG = resolved.stroke.g;
        ap.strokeB = resolved.stroke.b;
        ap.strokeOpacity = resolved.strokeOpacity;
        ap.minBackgroundY = resolved.minBackgroundY;
        ap.maxBackgroundY = resolved.maxBackgroundY;

        renderer.SetMaterialAndAppearance(mat, ap);
        hr = renderer.RenderFrame(nullptr, false);
        if (FAILED(hr)) {
            return hr;
        }

        std::vector<uint32_t> pixels;
        uint32_t rw = 0u;
        uint32_t rh = 0u;
        hr = renderer.ReadbackPixels(pixels, rw, rh);
        if (FAILED(hr)) {
            return hr;
        }
        if (rw != swatchWidthPx || rh != swatchHeightPx ||
            pixels.size() < static_cast<size_t>(swatchWidthPx) * static_cast<size_t>(swatchHeightPx)) {
            return E_FAIL;
        }
        std::memcpy(
            outBgraBuffers + static_cast<size_t>(i) * static_cast<size_t>(strideBytes),
            pixels.data(),
            static_cast<size_t>(strideBytes));
    }
    return S_OK;
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    } catch (...) {
        return E_FAIL;
    }
}

} // extern "C"

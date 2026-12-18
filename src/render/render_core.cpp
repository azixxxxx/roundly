#include "roundly_render_api.h"
#include "roundly_appearance.h"
#include "glass_renderer.h"
#include "wallpaper_baker.h"

#include <Unknwn.h>
#include <dxgi.h>
#include <dxgi1_3.h>
#include <winrt/base.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>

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
    roundly::TaskbarEdge loadedEdge = roundly::TaskbarEdge::Bottom;
    uint32_t loadedWidthPx = 0;
    uint32_t loadedHeightPx = 0;
    uint64_t uploadedEpoch = 0;
    uint64_t reportedEpoch = 0;

    // Async threadpool decode state (never locks inst->mutex from background thread)
    std::mutex backdropMutex;
    std::atomic<bool> cancelFlag{ false };
    std::atomic<uint64_t> activeEpoch{ 0 };
    uint64_t pendingMonitorKey = 0;
    roundly::TaskbarEdge pendingEdge = roundly::TaskbarEdge::Bottom;
    uint32_t pendingW = 0;
    uint32_t pendingH = 0;
    uint64_t pendingEpoch = 0;
    PTP_WORK pendingWork = nullptr;
    bool workInFlight = false;

    bool hasCompletedCpu = false;
    uint64_t completedEpoch = 0;
    uint32_t completedMonitorKey = 0;
    roundly::TaskbarEdge completedEdge = roundly::TaskbarEdge::Bottom;
    uint32_t completedW = 0;
    uint32_t completedH = 0;
    HRESULT completedHr = S_FALSE;
    roundly::render::CpuBakedBackdrop completedCpu{};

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

VOID CALLBACK backdrop_work_callback(PTP_CALLBACK_INSTANCE, PVOID context, PTP_WORK) {
    auto* inst = static_cast<PreviewInstance*>(context);
    if (!inst) return;

    uint64_t epoch = 0;
    uint32_t monKey = 0;
    roundly::TaskbarEdge edge = roundly::TaskbarEdge::Bottom;
    uint32_t w = 0;
    uint32_t h = 0;
    {
        std::lock_guard<std::mutex> lock(inst->backdropMutex);
        epoch = inst->pendingEpoch;
        monKey = static_cast<uint32_t>(inst->pendingMonitorKey);
        edge = inst->pendingEdge;
        w = inst->pendingW;
        h = inst->pendingH;
    }

    if (inst->cancelFlag.load(std::memory_order_acquire) ||
        epoch != inst->activeEpoch.load(std::memory_order_acquire)) {
        return;
    }

    roundly::render::CpuBakedBackdrop cpu{};
    const HRESULT hr = roundly::render::WallpaperBaker::DecodePreviewMonitorBackdropCpu(
        monKey,
        edge,
        w,
        h,
        cpu,
        &inst->cancelFlag);

    if (inst->cancelFlag.load(std::memory_order_acquire) ||
        epoch != inst->activeEpoch.load(std::memory_order_acquire)) {
        return;
    }

    std::lock_guard<std::mutex> lock(inst->backdropMutex);
    if (!inst->cancelFlag.load(std::memory_order_acquire) &&
        epoch == inst->activeEpoch.load(std::memory_order_acquire)) {
        inst->hasCompletedCpu = true;
        inst->completedEpoch = epoch;
        inst->completedMonitorKey = monKey;
        inst->completedEdge = edge;
        inst->completedW = w;
        inst->completedH = h;
        inst->completedHr = hr;
        inst->completedCpu = std::move(cpu);
        inst->workInFlight = false;
    }
}

void cancel_and_join_work(PreviewInstance* inst) {
    if (!inst) return;
    inst->cancelFlag.store(true, std::memory_order_release);
    inst->activeEpoch.fetch_add(1u, std::memory_order_acq_rel);

    PTP_WORK work = nullptr;
    {
        std::lock_guard<std::mutex> lock(inst->backdropMutex);
        work = inst->pendingWork;
        inst->pendingWork = nullptr;
        inst->workInFlight = false;
        inst->hasCompletedCpu = false;
        inst->completedCpu = {};
    }
    if (work) {
        WaitForThreadpoolWorkCallbacks(work, TRUE);
        CloseThreadpoolWork(work);
    }
}

void start_async_backdrop_reload(PreviewInstance* inst) {
    if (!inst) return;
    cancel_and_join_work(inst);

    inst->cancelFlag.store(false, std::memory_order_release);
    const uint64_t nextEpoch = inst->activeEpoch.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    {
        std::lock_guard<std::mutex> lock(inst->backdropMutex);
        inst->pendingEpoch = nextEpoch;
        inst->pendingMonitorKey = inst->monitorKey;
        inst->pendingEdge = inst->edge;
        inst->pendingW = inst->widthPx;
        inst->pendingH = inst->heightPx;
        inst->hasCompletedCpu = false;
        inst->completedCpu = {};
        inst->workInFlight = true;
    }

    PTP_WORK work = CreateThreadpoolWork(backdrop_work_callback, inst, nullptr);
    if (!work) {
        std::lock_guard<std::mutex> lock(inst->backdropMutex);
        inst->workInFlight = false;
        return;
    }

    {
        std::lock_guard<std::mutex> lock(inst->backdropMutex);
        inst->pendingWork = work;
    }
    SubmitThreadpoolWork(work);
}

void invalidate_loaded_backdrop(PreviewInstance* inst) noexcept {
    if (!inst) return;
    inst->backdropDirty = true;
    inst->hasLoadedBackdrop = false;
    inst->loadedSignature = {};
    inst->loadedMonitorKey = 0u;
    inst->loadedEdge = roundly::TaskbarEdge::Bottom;
    inst->loadedWidthPx = 0u;
    inst->loadedHeightPx = 0u;
}

// Uploads a finished background CPU decode if ready. Returns S_OK if a newly decoded backdrop uploaded,
// S_FALSE if pending or unchanged/failed without update. Caller must hold inst->mutex.
HRESULT try_consume_completed_backdrop(PreviewInstance* inst) {
    if (!inst) return E_INVALIDARG;

    roundly::render::CpuBakedBackdrop cpu{};
    HRESULT decodeHr = S_FALSE;
    uint64_t compEpoch = 0;
    uint32_t compMonKey = 0;
    roundly::TaskbarEdge compEdge = roundly::TaskbarEdge::Bottom;
    uint32_t compW = 0;
    uint32_t compH = 0;
    bool ready = false;
    {
        std::lock_guard<std::mutex> lock(inst->backdropMutex);
        const uint64_t curEpoch = inst->activeEpoch.load(std::memory_order_acquire);
        if (inst->hasCompletedCpu && inst->completedEpoch == curEpoch) {
            ready = true;
            decodeHr = inst->completedHr;
            compEpoch = inst->completedEpoch;
            compMonKey = inst->completedMonitorKey;
            compEdge = inst->completedEdge;
            compW = inst->completedW;
            compH = inst->completedH;
            cpu = std::move(inst->completedCpu);
            inst->hasCompletedCpu = false;
            inst->completedCpu = {};
        }
    }
    if (!ready) {
        return S_FALSE;
    }

    if (inst->pendingWork) {
        WaitForThreadpoolWorkCallbacks(inst->pendingWork, FALSE);
        CloseThreadpoolWork(inst->pendingWork);
        inst->pendingWork = nullptr;
    }

    if (FAILED(decodeHr) || !cpu.valid || !inst->renderer.Device()) {
        return S_FALSE;
    }

    roundly::render::BakedWallpaper wp{};
    HRESULT upHr = roundly::render::WallpaperBaker::UploadCpuBackdropToGpu(
        inst->renderer.Device(), cpu, wp);
    if (FAILED(upHr)) {
        return upHr;
    }

    inst->loadedSignature = wp.signature;
    inst->loadedMonitorKey = compMonKey;
    inst->loadedEdge = compEdge;
    inst->loadedWidthPx = compW;
    inst->loadedHeightPx = compH;
    const bool matchesActive =
        (compMonKey == inst->monitorKey) &&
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

bool query_current_signature_for_key(uint32_t monitorKey, uint32_t w, uint32_t h, roundly::render::WallpaperSignature& outSig) {
    RECT targetRect{ 0, 0, static_cast<LONG>(std::max(1u, w)), static_cast<LONG>(std::max(1u, h)) };
    const auto monitors = roundly::render::WallpaperBaker::EnumerateDisplayMonitors();
    if (!monitors.empty()) {
        bool matched = false;
        if (monitorKey != 0u) {
            for (const auto& m : monitors) {
                if (m.monitorKey == monitorKey) {
                    targetRect = m.rcMonitor;
                    matched = true;
                    break;
                }
            }
        }
        if (!matched) {
            targetRect = monitors.front().rcMonitor;
        }
    }
    return roundly::render::WallpaperBaker::QueryCurrentWallpaperSignatureForRect(targetRect, outSig);
}

PreviewInstance* to_instance(RoundlyPreviewHandle h) {
    return reinterpret_cast<PreviewInstance*>(h);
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
        (inst->loadedMonitorKey == monitorKey) &&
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

    bool inFlight = false;
    {
        std::lock_guard<std::mutex> lockBg(inst->backdropMutex);
        inFlight = inst->workInFlight;
    }
    if (inFlight) {
        return S_FALSE;
    }

    const uint64_t curEpoch = inst->activeEpoch.load(std::memory_order_acquire);
    const bool paramsMatchLoaded =
        inst->hasLoadedBackdrop &&
        !inst->backdropDirty &&
        (inst->loadedMonitorKey == inst->monitorKey) &&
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
    const bool haveSig = query_current_signature_for_key(inst->monitorKey, inst->widthPx, inst->heightPx, curSig);
    if (!paramsMatchLoaded || (haveSig && !(curSig == inst->loadedSignature))) {
        invalidate_loaded_backdrop(inst);
        start_async_backdrop_reload(inst);
    }
    return S_FALSE;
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
    // Cancel & drain background decode threadpool work BEFORE acquiring mutex or deleting instance.
    cancel_and_join_work(inst);
    {
        std::lock_guard<std::mutex> lock(inst->mutex);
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

} // extern "C"

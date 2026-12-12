#include "roundly_render_api.h"
#include "glass_renderer.h"
#include "wallpaper_baker.h"

#include <Unknwn.h>
#include <dxgi.h>
#include <dxgi1_3.h>
#include <winrt/base.h>

#include <algorithm>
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

struct PreviewInstance {
    std::mutex mutex;
    roundly::render::GlassRenderer renderer;
    winrt::com_ptr<ISwapChainPanelNativeWinUI3> boundWinUI3Panel;
    winrt::com_ptr<ISwapChainPanelNativeUwp> boundUwpPanel;
    float scaleX = 1.0f;
    float scaleY = 1.0f;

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
    // InitializeComposition already loads the synthetic twilight backdrop and sets Preset 0.
    HRESULT hr = inst->renderer.InitializeComposition(widthPx, heightPx);
    if (FAILED(hr)) {
        return nullptr;
    }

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
    HRESULT hr = inst->renderer.Resize(widthPx, heightPx);
    if (SUCCEEDED(hr)) {
        apply_swapchain_scale(inst);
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
    inst->renderer.SetPreviewEdge(static_cast<roundly::TaskbarEdge>(edge));
    return S_OK;
}

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_RenderFrame(RoundlyPreviewHandle h, float* outGpuMs) {
    auto* inst = to_instance(h);
    if (!inst) {
        return E_INVALIDARG;
    }

    std::lock_guard<std::mutex> lock(inst->mutex);
    return inst->renderer.RenderFrame(outGpuMs, true);
}

ROUNDLY_RENDER_API void __stdcall RoundlyPreview_Destroy(RoundlyPreviewHandle h) {
    auto* inst = to_instance(h);
    if (!inst) {
        return;
    }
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

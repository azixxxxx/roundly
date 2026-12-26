#pragma once

#include "roundly_ipc.h"
#include "roundly_types.h"
#include <Windows.h>
#include <cstdint>

#ifdef ROUNDLY_RENDER_CORE_EXPORTS
#define ROUNDLY_RENDER_API __declspec(dllexport)
#else
#define ROUNDLY_RENDER_API __declspec(dllimport)
#endif

extern "C" {

using RoundlyPreviewHandle = void*;

ROUNDLY_RENDER_API RoundlyPreviewHandle __stdcall RoundlyPreview_Create(uint32_t widthPx, uint32_t heightPx);
ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_BindSwapChainPanel(RoundlyPreviewHandle h, void* swapChainPanelAbi);
ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_UpdateConfig(RoundlyPreviewHandle h, const roundly::RoundlyConfigSnapshot* cfg);
ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_UpdateCursor(RoundlyPreviewHandle h, float x, float y);
ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_UpdatePointer(RoundlyPreviewHandle h, uint32_t phase, float xPx, float yPx);
ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_TickMotion(RoundlyPreviewHandle h, uint32_t* needsNextFrame);
ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_Resize(RoundlyPreviewHandle h, uint32_t widthPx, uint32_t heightPx);
ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_SetScale(RoundlyPreviewHandle h, float scaleX, float scaleY);
ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_SetEdge(RoundlyPreviewHandle h, uint32_t edge);
ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_RenderFrame(RoundlyPreviewHandle h, float* outGpuMs);
ROUNDLY_RENDER_API void __stdcall RoundlyPreview_Destroy(RoundlyPreviewHandle h);

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyWallpaper_ComputeCropRect(
    int positionEnum,
    int imgW,
    int imgH,
    int monW,
    int monH,
    float* outU0,
    float* outV0,
    float* outU1,
    float* outV1);

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_SetMonitor(RoundlyPreviewHandle h, uint32_t monitorKey);
ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_SetDpi(RoundlyPreviewHandle h, uint32_t dpi);
ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_SetAppearance(RoundlyPreviewHandle h, const roundly::RoundlyMonitorAppearancePayload* appearance);
ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_ReloadBackdrop(RoundlyPreviewHandle h);

// Combined monitor+edge update that schedules at most one backdrop decode (U08/R29).
ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_SetBackdropParams(
    RoundlyPreviewHandle h,
    uint32_t monitorKey,
    uint32_t edge);

struct RoundlyPreviewBackdropStats {
    uint32_t reloadAttempts;
    uint32_t decodeCount;
    uint32_t fallbackReason;
    uint32_t requestedMonitorKey;
    uint32_t loadedMonitorKey;
    uint32_t hasLoadedBackdrop;
};

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_GetBackdropStats(
    RoundlyPreviewHandle h,
    RoundlyPreviewBackdropStats* outStats);

// Renders a batch of material swatch cards (BGRA8, opaque) over the real active monitor taskbar strip.
struct RoundlyMaterialSwatchRequest {
    uint32_t materialId;     // roundly::MaterialId (0=LiquidGlass, 6=Acrylic, 7=Blur, 8=Mica, 9=MicaAlt, 10=Solid)
    uint32_t variant;        // e.g. frost 0..100 for LiquidGlass (default 28), 0 otherwise
    uint32_t adaptiveColor;  // 0 or 1
    uint32_t systemLight;    // 0 = dark, 1 = light
};

ROUNDLY_RENDER_API HRESULT __stdcall RoundlyPreview_RenderMaterialSwatches(
    uint32_t monitorKey,
    uint32_t edge,
    uint32_t dpi,
    uint32_t swatchWidthPx,
    uint32_t swatchHeightPx,
    const RoundlyMaterialSwatchRequest* requests,
    uint32_t requestCount,
    uint8_t* outBgraBuffers,
    uint32_t outBgraBufferBytes);

} // extern "C"

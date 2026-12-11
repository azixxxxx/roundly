#pragma once

#include "roundly_types.h"

#include <Windows.h>
#include <d3d11.h>
#include <ShObjIdl_core.h>
#include <winrt/base.h>

#include <cstdint>
#include <string>

namespace roundly::render {

struct BakedWallpaper {
    winrt::com_ptr<ID3D11Texture2D> texture;
    winrt::com_ptr<ID3D11ShaderResourceView> srv;
    uint32_t textureWidth = 0;
    uint32_t textureHeight = 0;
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
};

struct UvRect {
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 1.0f;
    float v1 = 1.0f;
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

    // Computes UV sub-rectangle for a taskbar strip located at `edge` on a monitor.
    static UvRect ComputeStripUvRect(
        const BakedWallpaper& wp,
        TaskbarEdge edge,
        uint32_t stripWidthPx,
        uint32_t stripHeightPx);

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

} // namespace roundly::render

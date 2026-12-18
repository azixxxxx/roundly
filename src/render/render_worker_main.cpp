#include <Unknwn.h>
#include <Windows.h>
#include <ShlObj.h>
#include <shellapi.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <dwmapi.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>

#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include "roundly_types.h"
#include "roundly_presets.h"
#include "roundly_preset_codec.h"
#include "roundly_appearance.h"
#include "roundly_ipc.h"
#include "roundly_log.h"
#include "glass_renderer.h"
#include "wallpaper_baker.h"
#include "motion_scheduler.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgdx = winrt::Windows::Graphics::DirectX;
namespace wgdx11 = winrt::Windows::Graphics::DirectX::Direct3D11;

namespace {

constexpr ULONGLONG kWallpaperDebounceMs = 300ULL;
constexpr ULONGLONG kCrossfadeDurationMs = 300ULL;
constexpr uint32_t kDefaultBlurMarginPx = 48u;

bool query_system_animations_enabled() noexcept {
    BOOL enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) {
        return enabled != FALSE;
    }
    return true;
}

bool query_battery_saver_active() noexcept {
    SYSTEM_POWER_STATUS sps{};
    if (GetSystemPowerStatus(&sps)) {
        return sps.SystemStatusFlag != 0;
    }
    return false;
}

bool query_high_contrast_active() noexcept {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0)) {
        return (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
    }
    return false;
}

bool render_material_style_equal(const roundly::GlassMaterialParams& a, const roundly::GlassMaterialParams& b) noexcept {
    const auto nearEq = [](float x, float y) { return std::fabs(x - y) <= 1e-4f; };
    return a.material == b.material &&
           a.preferredTier == b.preferredTier &&
           nearEq(a.refraction, b.refraction) &&
           nearEq(a.edgeWidth, b.edgeWidth) &&
           nearEq(a.dispersion, b.dispersion) &&
           nearEq(a.blur, b.blur) &&
           nearEq(a.saturation, b.saturation) &&
           nearEq(a.smoothK, b.smoothK) &&
           nearEq(a.tintR, b.tintR) &&
           nearEq(a.tintG, b.tintG) &&
           nearEq(a.tintB, b.tintB) &&
           nearEq(a.tintOpacity, b.tintOpacity) &&
           nearEq(a.rimDarkening, b.rimDarkening) &&
           nearEq(a.specularIntensity, b.specularIntensity) &&
           nearEq(a.specularSharpness, b.specularSharpness) &&
           nearEq(a.fresnel, b.fresnel) &&
           nearEq(a.lightDirX, b.lightDirX) &&
           nearEq(a.lightDirY, b.lightDirY) &&
           a.aeroReflections == b.aeroReflections;
}

bool render_element_style_equal(const roundly::ElementStyleParams& a, const roundly::ElementStyleParams& b) noexcept {
    const auto nearEq = [](float x, float y) { return std::fabs(x - y) <= 1e-4f; };
    return a.shape == b.shape &&
           nearEq(a.cornerRadius, b.cornerRadius) &&
           nearEq(a.squircleExp, b.squircleExp) &&
           nearEq(a.padding, b.padding) &&
           nearEq(a.margin, b.margin) &&
           a.showOwnBackdrop == b.showOwnBackdrop;
}

bool render_layout_style_equal(const roundly::LayoutGeometryParams& a, const roundly::LayoutGeometryParams& b) noexcept {
    const auto nearEq = [](float x, float y) { return std::fabs(x - y) <= 1e-4f; };
    return a.mode == b.mode &&
           a.sizeMode == b.sizeMode &&
           nearEq(a.customThicknessPx, b.customThicknessPx) &&
           nearEq(a.outerMarginEdge, b.outerMarginEdge) &&
           nearEq(a.outerMarginEnds, b.outerMarginEnds) &&
           nearEq(a.islandGap, b.islandGap) &&
           nearEq(a.capsuleCornerRadius, b.capsuleCornerRadius) &&
           nearEq(a.squircleExp, b.squircleExp) &&
           a.clickThroughBetweenIslands == b.clickThroughBetweenIslands &&
           a.clickThroughBetweenIcons == b.clickThroughBetweenIcons &&
           a.fittsEdgeExtend == b.fittsEdgeExtend &&
           a.styleTrayOverflow == b.styleTrayOverflow &&
           render_element_style_equal(a.startButton, b.startButton) &&
           render_element_style_equal(a.appButtons, b.appButtons) &&
           render_element_style_equal(a.trayArea, b.trayArea) &&
           render_element_style_equal(a.notificationArea, b.notificationArea);
}

bool render_config_style_equal(const roundly::RoundlyConfigSnapshot& a, const roundly::RoundlyConfigSnapshot& b) noexcept {
    return a.enabled == b.enabled &&
           a.activePresetIndex == b.activePresetIndex &&
           render_material_style_equal(a.baseMaterial, b.baseMaterial) &&
           render_layout_style_equal(a.baseLayout, b.baseLayout);
}

std::atomic<bool> g_stopRequested{ false };
std::atomic<HANDLE> g_stopEvent{ nullptr };

BOOL WINAPI console_ctrl_handler(DWORD ctrlType) {
    switch (ctrlType) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
        case CTRL_SHUTDOWN_EVENT:
            g_stopRequested.store(true, std::memory_order_release);
            if (HANDLE ev = g_stopEvent.load(std::memory_order_acquire)) {
                SetEvent(ev);
            }
            return TRUE;
        default:
            return FALSE;
    }
}

bool ov_wait_io(HANDLE hPipe, OVERLAPPED* ov, HANDLE stopEvent, DWORD* outBytes) {
    HANDLE handles[2] = { ov->hEvent, stopEvent };
    const DWORD count = stopEvent ? 2u : 1u;
    DWORD w = WaitForMultipleObjects(count, handles, FALSE, INFINITE);
    if (w != WAIT_OBJECT_0) {
        CancelIoEx(hPipe, ov);
        GetOverlappedResult(hPipe, ov, outBytes, TRUE);
        return false;
    }
    return GetOverlappedResult(hPipe, ov, outBytes, FALSE) != FALSE;
}

bool ov_read_exact(HANDLE hPipe, void* dst, uint32_t bytes, HANDLE ioEvent, HANDLE stopEvent) {
    auto* out = static_cast<uint8_t*>(dst);
    uint32_t total = 0;
    while (total < bytes) {
        ResetEvent(ioEvent);
        OVERLAPPED ov{};
        ov.hEvent = ioEvent;
        DWORD rd = 0;
        BOOL ok = ReadFile(hPipe, out + total, bytes - total, &rd, &ov);
        if (!ok) {
            if (GetLastError() != ERROR_IO_PENDING) {
                return false;
            }
            if (!ov_wait_io(hPipe, &ov, stopEvent, &rd)) {
                return false;
            }
        }
        if (rd == 0) {
            return false;
        }
        total += rd;
    }
    return true;
}

bool ov_write_exact(HANDLE hPipe, const void* src, uint32_t bytes, HANDLE ioEvent, HANDLE stopEvent) {
    const auto* in = static_cast<const uint8_t*>(src);
    uint32_t total = 0;
    while (total < bytes) {
        ResetEvent(ioEvent);
        OVERLAPPED ov{};
        ov.hEvent = ioEvent;
        DWORD wr = 0;
        BOOL ok = WriteFile(hPipe, in + total, bytes - total, &wr, &ov);
        if (!ok) {
            if (GetLastError() != ERROR_IO_PENDING) {
                return false;
            }
            if (!ov_wait_io(hPipe, &ov, stopEvent, &wr)) {
                return false;
            }
        }
        if (wr == 0) {
            return false;
        }
        total += wr;
    }
    return true;
}

bool ov_send_message(
    HANDLE hPipe,
    roundly::RoundlyIpcMsgType type,
    const void* payload,
    uint32_t payloadSize,
    HANDLE ioEvent,
    HANDLE stopEvent) {
    if (payloadSize > roundly::kMaxIpcPayloadBytes) return false;
    if (payloadSize > 0 && !payload) return false;
    roundly::RoundlyIpcHeader hdr{
        roundly::kIpcMagic,
        roundly::kProtocolVersion,
        static_cast<uint32_t>(type),
        payloadSize
    };
    if (!ov_write_exact(hPipe, &hdr, sizeof(hdr), ioEvent, stopEvent)) return false;
    if (payloadSize > 0 && !ov_write_exact(hPipe, payload, payloadSize, ioEvent, stopEvent)) return false;
    return true;
}

bool ov_recv_message(
    HANDLE hPipe,
    roundly::RoundlyIpcHeader& outHdr,
    std::vector<uint8_t>& outPayload,
    HANDLE ioEvent,
    HANDLE stopEvent) {
    if (!ov_read_exact(hPipe, &outHdr, sizeof(outHdr), ioEvent, stopEvent)) return false;
    if (outHdr.magic != roundly::kIpcMagic ||
        outHdr.version != roundly::kProtocolVersion ||
        outHdr.payloadSize > roundly::kMaxIpcPayloadBytes) {
        return false;
    }
    outPayload.resize(outHdr.payloadSize);
    if (outHdr.payloadSize > 0 &&
        !ov_read_exact(hPipe, outPayload.data(), outHdr.payloadSize, ioEvent, stopEvent)) {
        return false;
    }
    return true;
}

HANDLE create_render_pipe_instance(const std::wstring& pipeName, LPSECURITY_ATTRIBUTES sa) {
    return CreateNamedPipeW(
        pipeName.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        PIPE_UNLIMITED_INSTANCES,
        65536,
        65536,
        0,
        sa);
}

struct ScopedHandle {
    HANDLE h = nullptr;
    ScopedHandle() = default;
    explicit ScopedHandle(HANDLE handle) : h(handle) {}
    ~ScopedHandle() { reset(); }
    ScopedHandle(const ScopedHandle&) = delete;
    ScopedHandle& operator=(const ScopedHandle&) = delete;
    ScopedHandle(ScopedHandle&& other) noexcept : h(other.h) { other.h = nullptr; }
    ScopedHandle& operator=(ScopedHandle&& other) noexcept {
        if (this != &other) {
            reset();
            h = other.h;
            other.h = nullptr;
        }
        return *this;
    }

    void reset(HANDLE next = nullptr) {
        if (h && h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
        }
        h = next;
    }
    bool valid() const { return h != nullptr && h != INVALID_HANDLE_VALUE; }
};

struct PipeListenSlot {
    ScopedHandle connectEvent;
    std::unique_ptr<OVERLAPPED> ov;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    bool immediate = false;
    bool pendingConnect = false;

    PipeListenSlot() = default;
    PipeListenSlot(const PipeListenSlot&) = delete;
    PipeListenSlot& operator=(const PipeListenSlot&) = delete;
    PipeListenSlot(PipeListenSlot&& other) noexcept
        : connectEvent(std::move(other.connectEvent))
        , ov(std::move(other.ov))
        , pipe(other.pipe)
        , immediate(other.immediate)
        , pendingConnect(other.pendingConnect) {
        other.pipe = INVALID_HANDLE_VALUE;
        other.immediate = false;
        other.pendingConnect = false;
    }
    PipeListenSlot& operator=(PipeListenSlot&& other) noexcept {
        if (this != &other) {
            closeSafe();
            connectEvent = std::move(other.connectEvent);
            ov = std::move(other.ov);
            pipe = other.pipe;
            immediate = other.immediate;
            pendingConnect = other.pendingConnect;
            other.pipe = INVALID_HANDLE_VALUE;
            other.immediate = false;
            other.pendingConnect = false;
        }
        return *this;
    }

    void closeSafe() {
        if (pipe != INVALID_HANDLE_VALUE) {
            if (pendingConnect && ov) {
                CancelIoEx(pipe, ov.get());
                DWORD cancelBytes = 0;
                GetOverlappedResult(pipe, ov.get(), &cancelBytes, TRUE);
            }
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
        }
        ov.reset();
        immediate = false;
        pendingConnect = false;
    }

    ~PipeListenSlot() {
        closeSafe();
    }
};

// Event-driven watcher for wallpaper/theme/slideshow changes (0.0% idle CPU, zero polling timers):
// - RegNotifyChangeKeyValue on HKCU\Control Panel\Desktop
// - RegNotifyChangeKeyValue on HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\Wallpapers
// - Overlapped ReadDirectoryChangesW on %APPDATA%\Microsoft\Windows\Themes
class WallpaperChangeWatcher {
public:
    WallpaperChangeWatcher() = default;
    ~WallpaperChangeWatcher() { Stop(); }

    WallpaperChangeWatcher(const WallpaperChangeWatcher&) = delete;
    WallpaperChangeWatcher& operator=(const WallpaperChangeWatcher&) = delete;

    void Start() {
        Stop();

        regDesktopEvt_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (regDesktopEvt_ &&
            RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", 0, KEY_NOTIFY, &regDesktopKey_) == ERROR_SUCCESS) {
            arm_registry_watch(regDesktopKey_, regDesktopEvt_);
        }

        regWallpapersEvt_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (regWallpapersEvt_ &&
            RegOpenKeyExW(
                HKEY_CURRENT_USER,
                L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Wallpapers",
                0,
                KEY_NOTIFY,
                &regWallpapersKey_) == ERROR_SUCCESS) {
            arm_registry_watch(regWallpapersKey_, regWallpapersEvt_);
        }

        std::wstring themesDir = resolve_themes_dir();
        if (!themesDir.empty()) {
            themesEvt_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            themesDir_ = CreateFileW(
                themesDir.c_str(),
                FILE_LIST_DIRECTORY,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr,
                OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
                nullptr);
            if (themesDir_ != INVALID_HANDLE_VALUE && themesEvt_) {
                arm_directory_watch();
            } else if (themesDir_ != INVALID_HANDLE_VALUE) {
                CloseHandle(themesDir_);
                themesDir_ = INVALID_HANDLE_VALUE;
            }
        }
    }

    void Stop() {
        if (themesDir_ != INVALID_HANDLE_VALUE) {
            if (themesPending_) {
                CancelIoEx(themesDir_, &themesOv_);
                DWORD dummy = 0;
                GetOverlappedResult(themesDir_, &themesOv_, &dummy, TRUE);
                themesPending_ = false;
            }
            CloseHandle(themesDir_);
            themesDir_ = INVALID_HANDLE_VALUE;
        }
        if (themesEvt_) {
            CloseHandle(themesEvt_);
            themesEvt_ = nullptr;
        }
        if (regDesktopKey_) {
            RegCloseKey(regDesktopKey_);
            regDesktopKey_ = nullptr;
        }
        if (regDesktopEvt_) {
            CloseHandle(regDesktopEvt_);
            regDesktopEvt_ = nullptr;
        }
        if (regWallpapersKey_) {
            RegCloseKey(regWallpapersKey_);
            regWallpapersKey_ = nullptr;
        }
        if (regWallpapersEvt_) {
            CloseHandle(regWallpapersEvt_);
            regWallpapersEvt_ = nullptr;
        }
    }

    void AppendWaitHandles(std::vector<HANDLE>& handles) const {
        if (regDesktopKey_ && regDesktopEvt_) handles.push_back(regDesktopEvt_);
        if (regWallpapersKey_ && regWallpapersEvt_) handles.push_back(regWallpapersEvt_);
        if (themesDir_ != INVALID_HANDLE_VALUE && themesEvt_ && themesPending_) handles.push_back(themesEvt_);
    }

    bool HandleSignaled(HANDLE signaled) {
        if (signaled && signaled == regDesktopEvt_ && regDesktopKey_) {
            ResetEvent(regDesktopEvt_);
            arm_registry_watch(regDesktopKey_, regDesktopEvt_);
            return true;
        }
        if (signaled && signaled == regWallpapersEvt_ && regWallpapersKey_) {
            ResetEvent(regWallpapersEvt_);
            arm_registry_watch(regWallpapersKey_, regWallpapersEvt_);
            return true;
        }
        if (signaled && signaled == themesEvt_ && themesDir_ != INVALID_HANDLE_VALUE) {
            DWORD bytes = 0;
            if (themesPending_) {
                GetOverlappedResult(themesDir_, &themesOv_, &bytes, FALSE);
                themesPending_ = false;
            }
            ResetEvent(themesEvt_);
            arm_directory_watch();
            return true;
        }
        return false;
    }

private:
    static std::wstring resolve_themes_dir() {
        PWSTR appData = nullptr;
        std::wstring base;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
            base = appData;
            CoTaskMemFree(appData);
        } else {
            wchar_t buf[MAX_PATH]{};
            DWORD len = GetEnvironmentVariableW(L"APPDATA", buf, static_cast<DWORD>(std::size(buf)));
            if (len > 0 && len < std::size(buf)) {
                base.assign(buf, len);
            }
        }
        if (base.empty()) return {};
        while (!base.empty() && (base.back() == L'\\' || base.back() == L'/')) {
            base.pop_back();
        }
        return base + L"\\Microsoft\\Windows\\Themes";
    }

    static void arm_registry_watch(HKEY key, HANDLE evt) {
        if (!key || !evt) return;
        RegNotifyChangeKeyValue(
            key,
            TRUE,
            REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_CHANGE_NAME,
            evt,
            TRUE);
    }

    void arm_directory_watch() {
        if (themesDir_ == INVALID_HANDLE_VALUE || !themesEvt_) return;
        ResetEvent(themesEvt_);
        themesOv_ = {};
        themesOv_.hEvent = themesEvt_;
        DWORD bytes = 0;
        BOOL ok = ReadDirectoryChangesW(
            themesDir_,
            themesBuf_,
            sizeof(themesBuf_),
            TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE,
            &bytes,
            &themesOv_,
            nullptr);
        themesPending_ = (ok != FALSE) || (GetLastError() == ERROR_IO_PENDING);
    }

    HKEY regDesktopKey_ = nullptr;
    HANDLE regDesktopEvt_ = nullptr;
    HKEY regWallpapersKey_ = nullptr;
    HANDLE regWallpapersEvt_ = nullptr;
    HANDLE themesDir_ = INVALID_HANDLE_VALUE;
    HANDLE themesEvt_ = nullptr;
    OVERLAPPED themesOv_{};
    bool themesPending_ = false;
    DWORD themesBuf_[1024]{};
};

// Optional Tier-3 per-window WGC borderless backdrop capture.
class WgcWindowBackdrop {
public:
    WgcWindowBackdrop() : m_frameEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~WgcWindowBackdrop() {
        Stop();
        if (m_frameEvent) {
            CloseHandle(m_frameEvent);
            m_frameEvent = nullptr;
        }
    }

    HANDLE FrameEvent() const { return m_frameEvent; }
    bool HasPendingFrame() const { return m_frameDirty.load(std::memory_order_acquire); }

    bool RequestBorderlessAccess() {
        if (m_accessRequested) return m_borderlessGranted;
        m_accessRequested = true;
        try {
            auto status = wgc::GraphicsCaptureAccess::RequestAccessAsync(
                wgc::GraphicsCaptureAccessKind::Borderless).get();
            m_borderlessGranted =
                (status == winrt::Windows::Security::Authorization::AppCapabilityAccess::AppCapabilityAccessStatus::Allowed);
        } catch (...) {
            m_borderlessGranted = false;
        }
        return m_borderlessGranted;
    }

    bool EnsureCapturingWindow(ID3D11Device* device, HWND targetHwnd) {
        if (!device || !targetHwnd || !IsWindow(targetHwnd) || !IsWindowVisible(targetHwnd)) {
            Stop();
            return false;
        }
        if (m_targetHwnd == targetHwnd && m_session && m_pool) {
            return true;
        }

        Stop();
        RequestBorderlessAccess();

        try {
            auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
            wgc::GraphicsCaptureItem item{ nullptr };
            HRESULT hr = interop->CreateForWindow(
                targetHwnd, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item));
            if (FAILED(hr) || !item) {
                return false;
            }

            winrt::com_ptr<IDXGIDevice> dxgiDev;
            hr = device->QueryInterface(IID_PPV_ARGS(dxgiDev.put()));
            if (FAILED(hr)) return false;

            winrt::com_ptr<IInspectable> inspDev;
            hr = CreateDirect3D11DeviceFromDXGIDevice(dxgiDev.get(), inspDev.put());
            if (FAILED(hr)) return false;

            auto rtDev = inspDev.as<wgdx11::IDirect3DDevice>();
            const auto size = item.Size();
            if (size.Width <= 0 || size.Height <= 0) {
                return false;
            }

            m_pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
                rtDev, wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, size);
            m_frameArrivedRevoker = m_pool.FrameArrived(
                winrt::auto_revoke,
                [this](const wgc::Direct3D11CaptureFramePool&, const winrt::Windows::Foundation::IInspectable&) {
                    m_frameDirty.store(true, std::memory_order_release);
                    if (m_frameEvent) {
                        SetEvent(m_frameEvent);
                    }
                });
            m_session = m_pool.CreateCaptureSession(item);
            try {
                m_session.IsBorderRequired(false);
            } catch (...) {}
            try {
                m_session.IsCursorCaptureEnabled(false);
            } catch (...) {}

            m_targetHwnd = targetHwnd;
            m_item = item;
            m_frameDirty.store(true, std::memory_order_release);
            m_session.StartCapture();
            return true;
        } catch (...) {
            Stop();
            return false;
        }
    }

    bool TryUpdateLatestFrame(
        ID3D11Device* device,
        ID3D11DeviceContext* ctx,
        const RECT& stripScreenRect,
        winrt::com_ptr<ID3D11ShaderResourceView>& outSrv,
        roundly::render::UvRect& outUvRect) {
        if (!device || !ctx || !m_pool || !m_targetHwnd || !IsWindow(m_targetHwnd)) {
            return false;
        }

        try {
            wgc::Direct3D11CaptureFrame latest{ nullptr };
            while (auto next = m_pool.TryGetNextFrame()) {
                latest = next;
            }
            if (latest) {
                m_frameDirty.store(false, std::memory_order_release);
                auto surface = latest.Surface();
                auto access = surface.as<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
                winrt::com_ptr<ID3D11Texture2D> frameTex;
                if (SUCCEEDED(access->GetInterface(IID_PPV_ARGS(frameTex.put()))) && frameTex) {
                    D3D11_TEXTURE2D_DESC fdesc{};
                    frameTex->GetDesc(&fdesc);

                    if (!m_copyTex || m_copyW != fdesc.Width || m_copyH != fdesc.Height) {
                        D3D11_TEXTURE2D_DESC td{};
                        td.Width = fdesc.Width;
                        td.Height = fdesc.Height;
                        td.MipLevels = 1;
                        td.ArraySize = 1;
                        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                        td.SampleDesc.Count = 1;
                        td.Usage = D3D11_USAGE_DEFAULT;
                        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

                        m_copySrv = nullptr;
                        m_copyTex = nullptr;
                        if (SUCCEEDED(device->CreateTexture2D(&td, nullptr, m_copyTex.put()))) {
                            device->CreateShaderResourceView(m_copyTex.get(), nullptr, m_copySrv.put());
                            m_copyW = fdesc.Width;
                            m_copyH = fdesc.Height;
                        }
                    }

                    if (m_copyTex && m_copySrv) {
                        ctx->CopyResource(m_copyTex.get(), frameTex.get());
                    }
                }
            }
        } catch (...) {
            return false;
        }

        if (!m_copySrv || m_copyW == 0 || m_copyH == 0) {
            return false;
        }

        RECT wndRect{};
        if (FAILED(DwmGetWindowAttribute(m_targetHwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wndRect, sizeof(wndRect)))) {
            if (!GetWindowRect(m_targetHwnd, &wndRect)) {
                return false;
            }
        }
        const float wndW = static_cast<float>(std::max<LONG>(1, wndRect.right - wndRect.left));
        const float wndH = static_cast<float>(std::max<LONG>(1, wndRect.bottom - wndRect.top));

        outUvRect.u0 = static_cast<float>(stripScreenRect.left - wndRect.left) / wndW;
        outUvRect.v0 = static_cast<float>(stripScreenRect.top - wndRect.top) / wndH;
        outUvRect.u1 = static_cast<float>(stripScreenRect.right - wndRect.left) / wndW;
        outUvRect.v1 = static_cast<float>(stripScreenRect.bottom - wndRect.top) / wndH;
        outSrv = m_copySrv;
        return true;
    }

    void Stop() {
        m_frameArrivedRevoker.revoke();
        m_frameDirty.store(false, std::memory_order_release);
        if (m_frameEvent) {
            ResetEvent(m_frameEvent);
        }
        try {
            if (m_session) m_session.Close();
            if (m_pool) m_pool.Close();
        } catch (...) {}
        m_session = nullptr;
        m_pool = nullptr;
        m_item = nullptr;
        m_copySrv = nullptr;
        m_copyTex = nullptr;
        m_copyW = 0;
        m_copyH = 0;
        m_targetHwnd = nullptr;
    }

    static HWND FindWindowBehindTaskbar(const RECT& stripRect) {
        struct SearchCtx {
            RECT strip;
            HWND found = nullptr;
        } sctx{ stripRect, nullptr };

        EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<SearchCtx*>(lp);
            if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;

            DWORD cloaked = 0;
            if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
                return TRUE;
            }

            const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if ((ex & WS_EX_TOOLWINDOW) != 0) return TRUE;

            wchar_t cls[128]{};
            GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
            if (wcscmp(cls, L"Shell_TrayWnd") == 0 ||
                wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
                wcscmp(cls, L"Progman") == 0 ||
                wcscmp(cls, L"WorkerW") == 0 ||
                wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0) {
                return TRUE;
            }

            RECT wr{};
            if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
                if (!GetWindowRect(hwnd, &wr)) return TRUE;
            }
            RECT inter{};
            if (IntersectRect(&inter, &wr, &c->strip)) {
                c->found = hwnd;
                return FALSE;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&sctx));

        return sctx.found;
    }

private:
    bool m_accessRequested = false;
    bool m_borderlessGranted = false;
    HWND m_targetHwnd = nullptr;
    wgc::GraphicsCaptureItem m_item{ nullptr };
    wgc::Direct3D11CaptureFramePool m_pool{ nullptr };
    wgc::Direct3D11CaptureFramePool::FrameArrived_revoker m_frameArrivedRevoker;
    wgc::GraphicsCaptureSession m_session{ nullptr };
    HANDLE m_frameEvent = nullptr;
    std::atomic<bool> m_frameDirty{ false };
    winrt::com_ptr<ID3D11Texture2D> m_copyTex;
    winrt::com_ptr<ID3D11ShaderResourceView> m_copySrv;
    uint32_t m_copyW = 0;
    uint32_t m_copyH = 0;
};

struct MonitorPipeline {
    uint32_t monitorKey = 0;
    RECT monitorRect{};
    roundly::TaskbarEdge edge = roundly::TaskbarEdge::Bottom;
    ScopedHandle localSurface;
    roundly::render::GlassRenderer renderer;
    WgcWindowBackdrop wgc;
    roundly::render::WallpaperSignature lastSignature{};
    bool hasExplicitLayout = false;

    roundly::RenderTier effectiveTier = roundly::RenderTier::T2_BakedExact;
    uint64_t wallpaperGeneration = 1;
    roundly::WallpaperAnalysis analysis{};
    bool hasAppearance = false;
    roundly::RoundlyMonitorAppearancePayload appearance{};

    // 300 ms atomic crossfade state
    bool crossfading = false;
    ULONGLONG crossfadeStartMs = 0;
    roundly::render::BakedWallpaper prevWallpaper{};
};

uint64_t current_filetime_u64() noexcept {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
}

class DaemonNotifier {
public:
    DaemonNotifier() = default;
    ~DaemonNotifier() { Stop(); }

    void Start(bool enabled) {
        Stop();
        m_enabled = enabled;
        if (!m_enabled) {
            return;
        }
        m_stopRequested.store(false, std::memory_order_release);
        m_stopEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        m_wakeEvent.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!m_stopEvent.valid() || !m_wakeEvent.valid()) {
            m_enabled = false;
            return;
        }
        m_thread = CreateThread(nullptr, 0, &DaemonNotifier::ThreadProc, this, 0, nullptr);
        if (!m_thread) {
            m_enabled = false;
        }
    }

    void Stop() {
        m_stopRequested.store(true, std::memory_order_release);
        if (m_stopEvent.valid()) {
            SetEvent(m_stopEvent.h);
        }
        if (m_wakeEvent.valid()) {
            SetEvent(m_wakeEvent.h);
        }
        if (m_thread) {
            WaitForSingleObject(m_thread, 1500u);
            CloseHandle(m_thread);
            m_thread = nullptr;
        }
        m_stopEvent.reset();
        m_wakeEvent.reset();
        std::lock_guard<std::mutex> lock(m_mutex);
        m_queue.clear();
        m_enabled = false;
    }

    void Enqueue(const roundly::RoundlyWallpaperAnalysisChangedPayload& evt) {
        if (!m_enabled || m_stopRequested.load(std::memory_order_acquire)) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (auto& existing : m_queue) {
                if (existing.monitorKey == evt.monitorKey) {
                    existing.changeFlags |= evt.changeFlags;
                    existing.generation = std::max(existing.generation, evt.generation);
                    existing.workerEpoch = evt.workerEpoch;
                    SetEvent(m_wakeEvent.h);
                    return;
                }
            }
            if (m_queue.size() >= 64u) {
                m_queue.pop_front();
            }
            m_queue.push_back(evt);
        }
        if (m_wakeEvent.valid()) {
            SetEvent(m_wakeEvent.h);
        }
    }

private:
    static DWORD WINAPI ThreadProc(LPVOID param) {
        auto* self = static_cast<DaemonNotifier*>(param);
        if (self) {
            self->RunLoop();
        }
        return 0;
    }

    void RunLoop() {
        ScopedHandle ioEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!ioEvent.valid()) {
            return;
        }
        HANDLE waitHandles[2] = { m_stopEvent.h, m_wakeEvent.h };
        while (!m_stopRequested.load(std::memory_order_acquire)) {
            DWORD w = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
            if (w == WAIT_OBJECT_0 || m_stopRequested.load(std::memory_order_acquire)) {
                break;
            }
            std::deque<roundly::RoundlyWallpaperAnalysisChangedPayload> batch;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                batch.swap(m_queue);
            }
            for (const auto& evt : batch) {
                if (m_stopRequested.load(std::memory_order_acquire)) {
                    break;
                }
                SendOneEvent(evt, ioEvent.h);
            }
        }
    }

    void SendOneEvent(const roundly::RoundlyWallpaperAnalysisChangedPayload& evt, HANDLE ioEvent) {
        if (!WaitNamedPipeW(roundly::kDaemonPipeName, 100u)) {
            return;
        }
        ScopedHandle pipe(CreateFileW(
            roundly::kDaemonPipeName,
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED,
            nullptr));
        if (!pipe.valid()) {
            return;
        }
        DWORD mode = PIPE_READMODE_BYTE;
        SetNamedPipeHandleState(pipe.h, &mode, nullptr, nullptr);

        if (!ov_send_message(
                pipe.h,
                roundly::RoundlyIpcMsgType::WallpaperAnalysisChanged,
                &evt,
                static_cast<uint32_t>(sizeof(evt)),
                ioEvent,
                m_stopEvent.h)) {
            return;
        }
        roundly::RoundlyIpcHeader ackHdr{};
        std::vector<uint8_t> ackPayload;
        ov_recv_message(pipe.h, ackHdr, ackPayload, ioEvent, m_stopEvent.h);
    }

    bool m_enabled = false;
    std::atomic<bool> m_stopRequested{ false };
    ScopedHandle m_stopEvent;
    ScopedHandle m_wakeEvent;
    HANDLE m_thread = nullptr;
    std::mutex m_mutex;
    std::deque<roundly::RoundlyWallpaperAnalysisChangedPayload> m_queue;
};

bool query_live_taskbar_appbar(uint32_t& outW, uint32_t& outH, roundly::TaskbarEdge& outEdge) {
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    if (!SHAppBarMessage(ABM_GETTASKBARPOS, &abd) ||
        abd.rc.right <= abd.rc.left ||
        abd.rc.bottom <= abd.rc.top) {
        return false;
    }
    switch (abd.uEdge) {
        case ABE_LEFT:   outEdge = roundly::TaskbarEdge::Left; break;
        case ABE_TOP:    outEdge = roundly::TaskbarEdge::Top; break;
        case ABE_RIGHT:  outEdge = roundly::TaskbarEdge::Right; break;
        case ABE_BOTTOM:
        default:         outEdge = roundly::TaskbarEdge::Bottom; break;
    }
    outW = static_cast<uint32_t>(abd.rc.right - abd.rc.left);
    outH = static_cast<uint32_t>(abd.rc.bottom - abd.rc.top);
    return true;
}

struct RenderWorkerOptions {
    std::wstring pipeName = roundly::kRenderPipeName;
    uint32_t monitorIndex = 0;
    uint32_t initialWidth = 0;
    uint32_t initialHeight = 48;
    roundly::RenderTier forcedTier = roundly::RenderTier::Auto;
    bool selfTest = false;
    bool simulateDeviceLost = false;
};

class RenderWorker {
public:
    explicit RenderWorker(const RenderWorkerOptions& opt)
        : m_opt(opt), m_config(roundly::make_default_config()), m_workerEpoch(current_filetime_u64()) {}

    ~RenderWorker() {
        m_daemonNotifier.Stop();
        m_wpWatcher.Stop();
        m_pipelines.clear();
        if (m_sharedContext) {
            m_sharedContext->ClearState();
            m_sharedContext->Flush();
            m_sharedContext = nullptr;
        }
        m_sharedDevice = nullptr;
        m_sharedAdapter = nullptr;
    }

    HRESULT Initialize() {
        HRESULT hr = InitSharedD3DDevice();
        if (FAILED(hr)) {
            fwprintf(stderr, L"[roundly_render] InitSharedD3DDevice failed: 0x%08X\n", static_cast<unsigned>(hr));
            return hr;
        }

        const auto monitors = roundly::render::WallpaperBaker::EnumerateDisplayMonitors();
        RECT initRect{};
        if (!monitors.empty()) {
            const size_t idx = std::min<size_t>(m_opt.monitorIndex, monitors.size() - 1);
            initRect = monitors[idx].rcMonitor;
            m_primaryMonitorKey = monitors[idx].monitorKey;
        } else {
            const LONG cx = std::max(640, GetSystemMetrics(SM_CXSCREEN));
            const LONG cy = std::max(480, GetSystemMetrics(SM_CYSCREEN));
            initRect = RECT{ 0, 0, cx, cy };
            m_primaryMonitorKey = roundly::render::WallpaperBaker::ComputeMonitorKey(initRect);
        }

        m_initialW = (m_opt.initialWidth > 0)
            ? m_opt.initialWidth
            : static_cast<uint32_t>(std::max<LONG>(640, initRect.right - initRect.left));
        m_initialH = std::max(16u, m_opt.initialHeight);
        m_initialEdge = roundly::TaskbarEdge::Bottom;
        if (!m_opt.selfTest && m_opt.initialWidth == 0) {
            uint32_t appW = 0;
            uint32_t appH = 0;
            roundly::TaskbarEdge appEdge = roundly::TaskbarEdge::Bottom;
            if (query_live_taskbar_appbar(appW, appH, appEdge)) {
                m_initialW = appW;
                m_initialH = appH;
                m_initialEdge = appEdge;
            }
        }
        return S_OK;
    }

    bool EnsurePrimaryReady() {
        if (m_primaryPrepared) {
            return GetPrimaryPipeline() != nullptr;
        }
        MonitorPipeline* primary = GetOrCreatePipeline(m_primaryMonitorKey, m_initialW, m_initialH, m_initialEdge);
        if (!primary) {
            fwprintf(stderr, L"[roundly_render] Failed to create primary monitor pipeline\n");
            return false;
        }
        m_liveWallpaperDetected = roundly::render::WallpaperBaker::DetectLiveWallpaper();
        primary->renderer.RunStartupMiniBenchmark(3, m_startupBenchAvgMs);
        BuildPipelineAnalysis(*primary);
        primary->effectiveTier = ResolveMonitorTier(*primary);
        RefreshBackdropAndRender(*primary);
        m_primaryPrepared = true;
        NotifyWallpaperAnalysisChanged(primary->monitorKey, primary->wallpaperGeneration, 0u);
        return true;
    }

    int RunPipeServer() {
        roundly::CurrentUserSecurityAttributes secAttr;
        if (!secAttr.init()) {
            fwprintf(stderr, L"[roundly_render] Failed to initialize CurrentUserSecurityAttributes\n");
            return 2;
        }

        ScopedHandle stopEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        ScopedHandle ioEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!stopEvent.valid() || !ioEvent.valid()) {
            return 2;
        }

        g_stopEvent.store(stopEvent.h, std::memory_order_release);
        SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
        m_wpWatcher.Start();
        m_daemonNotifier.Start(!m_opt.selfTest && (m_opt.pipeName == roundly::kRenderPipeName));

        // Heap-allocate OVERLAPPED inside PipeListenSlot so the kernel's OVERLAPPED*
        // address stays invariant across nextSlot -> curSlot swap/handoff.
        auto armSlot = [&](PipeListenSlot& slot) -> bool {
            slot.closeSafe();
            if (!slot.connectEvent.valid()) {
                slot.connectEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
                if (!slot.connectEvent.valid()) {
                    return false;
                }
            }
            ResetEvent(slot.connectEvent.h);

            HANDLE p = create_render_pipe_instance(m_opt.pipeName, &secAttr.sa);
            if (p == INVALID_HANDLE_VALUE) {
                return false;
            }

            auto ovPtr = std::make_unique<OVERLAPPED>();
            ovPtr->hEvent = slot.connectEvent.h;
            slot.pipe = p;
            slot.ov = std::move(ovPtr);
            slot.immediate = false;
            slot.pendingConnect = false;

            if (ConnectNamedPipe(slot.pipe, slot.ov.get())) {
                slot.immediate = true;
                return true;
            }
            const DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                slot.immediate = true;
                return true;
            }
            if (err == ERROR_IO_PENDING) {
                slot.pendingConnect = true;
                return true;
            }
            slot.closeSafe();
            return false;
        };

        PipeListenSlot curSlot;
        PipeListenSlot nextSlot;
        if (!armSlot(curSlot)) {
            fwprintf(stderr, L"[roundly_render] CreateNamedPipeW/ConnectNamedPipe failed: %lu\n", GetLastError());
            g_stopEvent.store(nullptr, std::memory_order_release);
            return 2;
        }

        // Pre-create and benchmark primary pipeline AFTER pipe instance is open in the kernel,
        // then immediately emit IPC 19 WallpaperAnalysisChanged for daemon pickup.
        if (!EnsurePrimaryReady()) {
            curSlot.closeSafe();
            nextSlot.closeSafe();
            m_daemonNotifier.Stop();
            m_wpWatcher.Stop();
            g_stopEvent.store(nullptr, std::memory_order_release);
            return 1;
        }

        while (!g_stopRequested.load(std::memory_order_acquire)) {
            if (!curSlot.immediate) {
                std::vector<HANDLE> waitHandles;
                waitHandles.push_back(stopEvent.h);
                waitHandles.push_back(curSlot.connectEvent.h);
                m_wpWatcher.AppendWaitHandles(waitHandles);

                std::vector<std::pair<HANDLE, MonitorPipeline*>> wgcHandles;
                for (auto& [key, pipePtr] : m_pipelines) {
                    (void)key;
                    if (waitHandles.size() >= MAXIMUM_WAIT_OBJECTS) break;
                    HANDLE wEv = pipePtr ? pipePtr->wgc.FrameEvent() : nullptr;
                    if (wEv) {
                        waitHandles.push_back(wEv);
                        wgcHandles.emplace_back(wEv, pipePtr.get());
                    }
                }

                const DWORD waitTimeoutMs = ComputeWaitTimeoutMs();
                DWORD w = WaitForMultipleObjects(
                    static_cast<DWORD>(waitHandles.size()),
                    waitHandles.data(),
                    FALSE,
                    waitTimeoutMs);

                if (w == WAIT_TIMEOUT) {
                    ProcessPendingTimersAndCrossfades();
                    continue;
                }
                if (w == WAIT_OBJECT_0) {
                    curSlot.closeSafe();
                    break;
                }
                if (w >= WAIT_OBJECT_0 + 2 && w < WAIT_OBJECT_0 + waitHandles.size()) {
                    HANDLE signaled = waitHandles[w - WAIT_OBJECT_0];
                    if (m_wpWatcher.HandleSignaled(signaled)) {
                        ScheduleWallpaperDebounce();
                    } else {
                        for (auto& [wEv, pipePtr] : wgcHandles) {
                            if (signaled == wEv && pipePtr) {
                                ResetEvent(wEv);
                                if (pipePtr->effectiveTier == roundly::RenderTier::T3_LiveExact &&
                                    m_config.enabled != 0 &&
                                    pipePtr->wgc.HasPendingFrame()) {
                                    RefreshBackdropAndRender(*pipePtr);
                                }
                                break;
                            }
                        }
                    }
                    ProcessPendingTimersAndCrossfades();
                    continue;
                }
                if (w != WAIT_OBJECT_0 + 1) {
                    curSlot.closeSafe();
                    break;
                }

                DWORD dummy = 0;
                const bool gotConnect = GetOverlappedResult(curSlot.pipe, curSlot.ov.get(), &dummy, FALSE) != FALSE;
                curSlot.pendingConnect = false;
                if (!gotConnect) {
                    curSlot.closeSafe();
                    if (!armSlot(curSlot)) {
                        break;
                    }
                    continue;
                }
            }

            // Pre-create next listening instance BEFORE servicing/disconnecting current client
            armSlot(nextSlot);

            HandleClientConnection(curSlot.pipe, ioEvent.h, stopEvent.h);
            FlushFileBuffers(curSlot.pipe);
            DisconnectNamedPipe(curSlot.pipe);
            CloseHandle(curSlot.pipe);
            curSlot.pipe = INVALID_HANDLE_VALUE;
            curSlot.ov.reset();
            curSlot.immediate = false;
            curSlot.pendingConnect = false;

            ProcessPendingTimersAndCrossfades();

            std::swap(curSlot, nextSlot);
            if (curSlot.pipe == INVALID_HANDLE_VALUE) {
                Sleep(50);
                if (!armSlot(curSlot)) {
                    break;
                }
            }
        }

        curSlot.closeSafe();
        nextSlot.closeSafe();
        m_daemonNotifier.Stop();
        m_wpWatcher.Stop();
        g_stopEvent.store(nullptr, std::memory_order_release);
        return m_deviceLostExit ? 3 : 0;
    }

    int RunSelfTest() {
        if (!EnsurePrimaryReady()) {
            return 10;
        }
        MonitorPipeline* primary = GetPrimaryPipeline();
        if (!primary) return 10;

        uint64_t dupVal = 0;
        HRESULT hrDup = DuplicateSurfaceForProcess(*primary, GetCurrentProcessId(), dupVal);
        if (FAILED(hrDup) || dupVal == 0) {
            fwprintf(stderr, L"[roundly_render] Self-test DuplicateHandle failed: 0x%08X\n", static_cast<unsigned>(hrDup));
            return 10;
        }
        CloseHandle(reinterpret_cast<HANDLE>(dupVal));

        primary->renderer.SetSyncGpuQueries(true);
        float gpuMs = 0.0f;
        HRESULT hrRender = primary->renderer.RenderFrame(&gpuMs, true);
        if (FAILED(hrRender)) {
            fwprintf(stderr, L"[roundly_render] Self-test RenderFrame failed: 0x%08X\n", static_cast<unsigned>(hrRender));
            return 11;
        }
        std::vector<double> stDurs;
        primary->renderer.FlushGpuQueries(stDurs);
        if (!stDurs.empty()) {
            gpuMs = static_cast<float>(stDurs.back());
        }
        const double vramMb = static_cast<double>(primary->renderer.CurrentWallpaper().vramBytes) / (1024.0 * 1024.0);
        wprintf(L"[roundly_render] Self-test OK (adapter=%ls, %ux%u, stripVram=%.2f MB, bench3=%.3f ms, tier=%u, gpu=%.3f ms, liveWp=%d)\n",
            primary->renderer.AdapterName().c_str(),
            primary->renderer.Width(),
            primary->renderer.Height(),
            vramMb,
            m_startupBenchAvgMs,
            static_cast<unsigned>(primary->effectiveTier),
            gpuMs,
            m_liveWallpaperDetected ? 1 : 0);
        return 0;
    }

private:
    HRESULT InitSharedD3DDevice() {
        m_isSoftwareAdapter = false;
        DXGI_ADAPTER_DESC1 desc{};
        HRESULT hr = roundly::render::GlassRenderer::SelectPreferredAdapter(m_sharedAdapter, &desc);
        const UINT createFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        const D3D_FEATURE_LEVEL flReq[] = {
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0
        };
        D3D_FEATURE_LEVEL flOut = D3D_FEATURE_LEVEL_11_0;

        if (SUCCEEDED(hr) && m_sharedAdapter) {
            m_sharedAdapterName = desc.Description;
            m_isSoftwareAdapter =
                ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) ||
                (desc.VendorId == 0x1414u);
            hr = D3D11CreateDevice(
                m_sharedAdapter.get(),
                D3D_DRIVER_TYPE_UNKNOWN,
                nullptr,
                createFlags,
                flReq,
                static_cast<UINT>(std::size(flReq)),
                D3D11_SDK_VERSION,
                m_sharedDevice.put(),
                &flOut,
                m_sharedContext.put());
        }

        if (FAILED(hr) || !m_sharedDevice) {
            m_sharedAdapter = nullptr;
            hr = D3D11CreateDevice(
                nullptr,
                D3D_DRIVER_TYPE_HARDWARE,
                nullptr,
                createFlags,
                flReq,
                static_cast<UINT>(std::size(flReq)),
                D3D11_SDK_VERSION,
                m_sharedDevice.put(),
                &flOut,
                m_sharedContext.put());
            if (SUCCEEDED(hr)) {
                roundly::render::GlassRenderer::InspectCreatedDeviceAdapter(
                    m_sharedDevice.get(), m_sharedAdapter, m_sharedAdapterName, m_isSoftwareAdapter);
            } else {
                hr = D3D11CreateDevice(
                    nullptr,
                    D3D_DRIVER_TYPE_WARP,
                    nullptr,
                    createFlags,
                    flReq,
                    static_cast<UINT>(std::size(flReq)),
                    D3D11_SDK_VERSION,
                    m_sharedDevice.put(),
                    &flOut,
                    m_sharedContext.put());
                if (FAILED(hr)) return hr;
                m_sharedAdapterName = L"WARP Fallback";
                m_isSoftwareAdapter = true;
            }
        }
        return S_OK;
    }

    uint32_t NormalizeMonitorKey(uint32_t requestedKey) const {
        if (requestedKey == 0) {
            return m_primaryMonitorKey;
        }
        if (requestedKey < 64u) {
            const auto monitors = roundly::render::WallpaperBaker::EnumerateDisplayMonitors();
            if (!monitors.empty()) {
                const size_t idx = std::min<size_t>(requestedKey, monitors.size() - 1);
                return monitors[idx].monitorKey;
            }
            return m_primaryMonitorKey;
        }
        return requestedKey;
    }

    RECT ResolveMonitorRectForKey(uint32_t monitorKey, uint32_t fallbackW, uint32_t fallbackH) const {
        const auto monitors = roundly::render::WallpaperBaker::EnumerateDisplayMonitors();
        for (const auto& m : monitors) {
            if (m.monitorKey == monitorKey) {
                return m.rcMonitor;
            }
        }
        if (!monitors.empty()) {
            return monitors.front().rcMonitor;
        }
        return RECT{
            0, 0,
            static_cast<LONG>(std::max(640u, fallbackW)),
            static_cast<LONG>(std::max<uint32_t>(480u, fallbackH * 10u))
        };
    }

    MonitorPipeline* GetPrimaryPipeline() {
        auto it = m_pipelines.find(m_primaryMonitorKey);
        if (it != m_pipelines.end()) return it->second.get();
        if (!m_pipelines.empty()) return m_pipelines.begin()->second.get();
        return nullptr;
    }

    MonitorPipeline* GetOrCreatePipeline(
        uint32_t rawMonitorKey,
        uint32_t widthPx,
        uint32_t heightPx,
        roundly::TaskbarEdge edge,
        bool explicitLayout = false) {
        const uint32_t key = NormalizeMonitorKey(rawMonitorKey);
        auto it = m_pipelines.find(key);
        if (it != m_pipelines.end()) {
            MonitorPipeline* existing = it->second.get();
            const bool sizeChanged = widthPx > 0 && heightPx > 0 &&
                (widthPx != existing->renderer.Width() || heightPx != existing->renderer.Height());
            bool edgeChanged = explicitLayout && (edge != existing->edge);
            if (edgeChanged) {
                existing->edge = edge;
            } else if (sizeChanged && !explicitLayout) {
                const bool targetVertical = (heightPx > widthPx);
                const bool edgeVertical =
                    (existing->edge == roundly::TaskbarEdge::Left || existing->edge == roundly::TaskbarEdge::Right);
                if (targetVertical != edgeVertical) {
                    uint32_t appW = 0;
                    uint32_t appH = 0;
                    roundly::TaskbarEdge appEdge = existing->edge;
                    if (query_live_taskbar_appbar(appW, appH, appEdge)) {
                        const bool appVertical =
                            (appEdge == roundly::TaskbarEdge::Left || appEdge == roundly::TaskbarEdge::Right);
                        if (appVertical == targetVertical && appEdge != existing->edge) {
                            existing->edge = appEdge;
                            edgeChanged = true;
                        }
                    }
                    if (!edgeChanged) {
                        existing->edge = targetVertical ? roundly::TaskbarEdge::Left : roundly::TaskbarEdge::Bottom;
                        edgeChanged = true;
                    }
                }
            }
            if (sizeChanged) {
                HRESULT hrResize = existing->renderer.Resize(widthPx, heightPx);
                HandleDeviceLostIfNeeded(existing->renderer, hrResize);
            }
            if (sizeChanged || edgeChanged) {
                existing->crossfading = false;
                existing->prevWallpaper = {};
                existing->renderer.ClearCrossfade();
                existing->renderer.LoadDesktopWallpaperStripForRect(existing->monitorRect, existing->edge, kDefaultBlurMarginPx);
                existing->lastSignature = existing->renderer.CurrentWallpaper().signature;
                ++existing->wallpaperGeneration;
                BuildPipelineAnalysis(*existing);
                existing->effectiveTier = ResolveMonitorTier(*existing);
                EnqueueAnalysisChanged(*existing, roundly::kWallpaperLayoutChanged);
                char resizeMsg[160]{};
                std::snprintf(
                    resizeMsg,
                    sizeof(resizeMsg),
                    "Resized MonitorPipeline key=0x%08X (%ux%u, edge=%u, stripVram=%llu B)",
                    key,
                    existing->renderer.Width(),
                    existing->renderer.Height(),
                    static_cast<unsigned>(existing->edge),
                    static_cast<unsigned long long>(existing->renderer.CurrentWallpaper().vramBytes));
                roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", resizeMsg);
            }
            return existing;
        }

        const RECT monRect = ResolveMonitorRectForKey(key, widthPx, heightPx);
        uint32_t w = widthPx;
        uint32_t h = heightPx;
        roundly::TaskbarEdge initialEdge = edge;
        if (!explicitLayout && (w == 0 || h == 0)) {
            APPBARDATA abd{};
            abd.cbSize = sizeof(abd);
            if (SHAppBarMessage(ABM_GETTASKBARPOS, &abd) &&
                abd.rc.right > abd.rc.left &&
                abd.rc.bottom > abd.rc.top) {
                switch (abd.uEdge) {
                    case ABE_LEFT:   initialEdge = roundly::TaskbarEdge::Left; break;
                    case ABE_TOP:    initialEdge = roundly::TaskbarEdge::Top; break;
                    case ABE_RIGHT:  initialEdge = roundly::TaskbarEdge::Right; break;
                    case ABE_BOTTOM:
                    default:         initialEdge = roundly::TaskbarEdge::Bottom; break;
                }
                if (w == 0) w = static_cast<uint32_t>(abd.rc.right - abd.rc.left);
                if (h == 0) h = static_cast<uint32_t>(abd.rc.bottom - abd.rc.top);
            }
        }
        if (w == 0) {
            w = static_cast<uint32_t>(std::max<LONG>(640, monRect.right - monRect.left));
        }
        if (h == 0) {
            h = 48u;
        }

        HANDLE surfHandle = nullptr;
        HRESULT hr = DCompositionCreateSurfaceHandle(COMPOSITIONOBJECT_ALL_ACCESS, nullptr, &surfHandle);
        if (FAILED(hr) || !surfHandle) {
            return nullptr;
        }

        auto pipe = std::make_unique<MonitorPipeline>();
        pipe->monitorKey = key;
        pipe->monitorRect = monRect;
        pipe->edge = initialEdge;
        pipe->localSurface.reset(surfHandle);

        hr = pipe->renderer.InitializeWithSharedDevice(
            m_sharedAdapter.get(),
            m_sharedDevice.get(),
            m_sharedContext.get(),
            m_sharedAdapterName,
            pipe->localSurface.h,
            w,
            h);
        if (FAILED(hr)) {
            return nullptr;
        }

        pipe->renderer.LoadDesktopWallpaperStripForRect(pipe->monitorRect, pipe->edge, kDefaultBlurMarginPx);
        pipe->lastSignature = pipe->renderer.CurrentWallpaper().signature;
        pipe->renderer.SetConfigForPreview(m_config);
        pipe->wallpaperGeneration = 1u;
        BuildPipelineAnalysis(*pipe);
        pipe->effectiveTier = ResolveMonitorTier(*pipe);

        MonitorPipeline* raw = pipe.get();
        m_pipelines.insert_or_assign(key, std::move(pipe));
        NotifyWallpaperAnalysisChanged(raw->monitorKey, raw->wallpaperGeneration, 0u);

        char logMsg[160]{};
        std::snprintf(
            logMsg,
            sizeof(logMsg),
            "Created MonitorPipeline key=0x%08X (%ux%u, stripVram=%llu B)",
            key,
            w,
            h,
            static_cast<unsigned long long>(raw->renderer.CurrentWallpaper().vramBytes));
        roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", logMsg);
        return raw;
    }

    HRESULT DuplicateSurfaceForProcess(MonitorPipeline& pipe, DWORD targetPid, uint64_t& outHandleValue) {
        if (!pipe.localSurface.valid() || targetPid == 0) {
            return E_INVALIDARG;
        }
        ScopedHandle hTarget(OpenProcess(PROCESS_DUP_HANDLE, FALSE, targetPid));
        if (!hTarget.valid()) {
            return HRESULT_FROM_WIN32(GetLastError());
        }
        HANDLE dup = nullptr;
        if (!DuplicateHandle(
                GetCurrentProcess(),
                pipe.localSurface.h,
                hTarget.h,
                &dup,
                0,
                FALSE,
                DUPLICATE_SAME_ACCESS)) {
            return HRESULT_FROM_WIN32(GetLastError());
        }
        outHandleValue = reinterpret_cast<uint64_t>(dup);
        return S_OK;
    }

    void BuildPipelineAnalysis(MonitorPipeline& pipe) const noexcept {
        const auto& wp = pipe.renderer.CurrentWallpaper();
        roundly::WallpaperAnalysis a = wp.analysis;
        a.monitorKey = pipe.monitorKey;
        a.workerEpoch = m_workerEpoch;
        a.generation = pipe.wallpaperGeneration;
        a.edge = pipe.edge;
        a.startupGpuMs = static_cast<float>(m_startupBenchAvgMs);
        a.flags |= roundly::kAnalysisValid;
        if (m_liveWallpaperDetected) a.flags |= roundly::kAnalysisLive;
        else a.flags &= ~roundly::kAnalysisLive;
        if (m_isSoftwareAdapter) a.flags |= roundly::kAnalysisSoftware;
        else a.flags &= ~roundly::kAnalysisSoftware;
        if (wp.micaSrv) a.flags |= roundly::kAnalysisHasMica;
        else a.flags &= ~roundly::kAnalysisHasMica;
        pipe.analysis = a;
    }

    void NotifyWallpaperAnalysisChanged(uint32_t monitorKey, uint64_t generation, uint32_t changeFlags) {
        roundly::RoundlyWallpaperAnalysisChangedPayload evt{};
        evt.version = roundly::kAppearancePayloadVersion;
        evt.sizeBytes = static_cast<uint32_t>(sizeof(evt));
        evt.monitorKey = monitorKey;
        evt.changeFlags = changeFlags;
        evt.workerEpoch = m_workerEpoch;
        evt.generation = generation;
        m_daemonNotifier.Enqueue(evt);
    }

    void EnqueueAnalysisChanged(const MonitorPipeline& pipe, uint32_t changeFlags) {
        if (changeFlags == 0u) return;
        NotifyWallpaperAnalysisChanged(pipe.monitorKey, pipe.analysis.generation, changeFlags);
    }

    bool system_motion_allowed_for_appearance(bool hasAppearance, uint32_t appearanceFlags) const noexcept {
        const bool saver = query_battery_saver_active() ||
            (hasAppearance && (appearanceFlags & roundly::kAppearanceSaver) != 0u);
        const bool highContrast = query_high_contrast_active() ||
            (hasAppearance && (appearanceFlags & roundly::kAppearanceHighContrast) != 0u);
        return roundly::motion_crossfade_allowed(query_system_animations_enabled(), saver, highContrast);
    }

    roundly::RenderTier ResolveMonitorTier(const MonitorPipeline& pipe) const {
        const bool batterySaver = query_battery_saver_active() ||
            (pipe.hasAppearance && (pipe.appearance.flags & roundly::kAppearanceSaver) != 0u);
        if (query_high_contrast_active() ||
            (pipe.hasAppearance && (pipe.appearance.flags & roundly::kAppearanceHighContrast) != 0u)) {
            return roundly::RenderTier::T0_Static;
        }

        const auto& wp = pipe.renderer.CurrentWallpaper();
        const bool hasStaticWallpaper = (!wp.wallpaperPath.empty() && !wp.isSyntheticFallback && !wp.isSolidFallback);

        roundly::render::AutoTierInput policy{};
        policy.preferredTier = pipe.hasAppearance
            ? static_cast<roundly::RenderTier>(pipe.appearance.material.preferredTier)
            : static_cast<roundly::RenderTier>(m_config.baseMaterial.preferredTier);
        policy.forcedTier = m_opt.forcedTier;
        policy.isSoftwareAdapter = m_isSoftwareAdapter;
        policy.liveWallpaperDetected = m_liveWallpaperDetected;
        policy.hasStaticWallpaperImage = hasStaticWallpaper;
        policy.batterySaverActive = batterySaver;
        policy.startupBenchAvgMs = m_startupBenchAvgMs;
        policy.activeMonitorCount = static_cast<uint32_t>(std::max<size_t>(1, m_pipelines.size()));
        policy.maxBudgetPerMonitorMs = 2.0;
        return roundly::render::GlassRenderer::EvaluateAutoTierPolicy(policy);
    }

    roundly::RenderTier EffectiveRenderTierForPipeline(const MonitorPipeline& pipe) const {
        if (pipe.hasAppearance) {
            if ((pipe.appearance.flags & roundly::kAppearanceDisabled) != 0u) {
                return roundly::RenderTier::T0_Static;
            }
            if ((pipe.appearance.flags & roundly::kAppearanceHighContrast) != 0u) {
                return roundly::RenderTier::T0_Static;
            }
            if (pipe.appearance.effectiveTier <= static_cast<uint32_t>(roundly::RenderTier::T3_LiveExact)) {
                const auto daemonTier = static_cast<roundly::RenderTier>(pipe.appearance.effectiveTier);
                const auto localTier = ResolveMonitorTier(pipe);
                if (localTier == roundly::RenderTier::T0_Static || localTier == roundly::RenderTier::T1_CompositionLive) {
                    return localTier;
                }
                if ((pipe.appearance.flags & roundly::kAppearanceSaver) != 0u &&
                    static_cast<uint32_t>(daemonTier) > static_cast<uint32_t>(roundly::RenderTier::T1_CompositionLive)) {
                    return roundly::RenderTier::T1_CompositionLive;
                }
                return daemonTier;
            }
        }
        return ResolveMonitorTier(pipe);
    }

    RECT ComputeStripScreenRect(const MonitorPipeline& pipe) const {
        const RECT mon = pipe.monitorRect;
        const LONG w = static_cast<LONG>(pipe.renderer.Width());
        const LONG h = static_cast<LONG>(pipe.renderer.Height());
        switch (pipe.edge) {
            case roundly::TaskbarEdge::Top:
                return RECT{ mon.left, mon.top, mon.left + w, mon.top + h };
            case roundly::TaskbarEdge::Left:
                return RECT{ mon.left, mon.top, mon.left + w, mon.top + h };
            case roundly::TaskbarEdge::Right:
                return RECT{ mon.right - w, mon.top, mon.right, mon.top + h };
            case roundly::TaskbarEdge::Bottom:
            default:
                return RECT{ mon.left, mon.bottom - h, mon.left + w, mon.bottom };
        }
    }

    void HandleDeviceLostIfNeeded(const roundly::render::GlassRenderer& renderer, HRESULT hr) {
        if (!roundly::render::GlassRenderer::IsDeviceLostHr(hr) && !renderer.IsDeviceLost()) {
            return;
        }
        const HRESULT reason = renderer.IsDeviceLost() ? renderer.DeviceRemovedReason() : hr;
        char msg[128]{};
        std::snprintf(
            msg,
            sizeof(msg),
            "DXGI device removed/reset detected (hr=0x%08X, reason=0x%08X); exiting with code 3 for daemon restart",
            static_cast<unsigned>(hr),
            static_cast<unsigned>(reason));
        roundly::log::global_logger().log(roundly::log::LogLevel::Error, "render", msg);
        roundly::log::global_logger().flush();
        m_deviceLostExit = true;
        g_stopRequested.store(true, std::memory_order_release);
        if (HANDLE ev = g_stopEvent.load(std::memory_order_acquire)) {
            SetEvent(ev);
        }
    }

    void ScheduleWallpaperDebounce() {
        m_wallpaperDebouncePending = true;
        m_wallpaperDebounceDeadline = GetTickCount64() + kWallpaperDebounceMs;
    }

    bool HasAnyCrossfade() const {
        for (const auto& [k, pipe] : m_pipelines) {
            (void)k;
            if (pipe && pipe->crossfading) return true;
        }
        return false;
    }

    DWORD ComputeWaitTimeoutMs() const {
        DWORD timeout = INFINITE;
        const ULONGLONG now = GetTickCount64();
        if (m_wallpaperDebouncePending) {
            timeout = (m_wallpaperDebounceDeadline > now)
                ? static_cast<DWORD>(m_wallpaperDebounceDeadline - now)
                : 0u;
        }
        if (HasAnyCrossfade()) {
            timeout = std::min<DWORD>(timeout, 16u);
        }
        return timeout;
    }

    void ReloadChangedWallpapers() {
        const bool prevLive = m_liveWallpaperDetected;
        m_liveWallpaperDetected = roundly::render::WallpaperBaker::DetectLiveWallpaper();
        const bool liveChanged = (prevLive != m_liveWallpaperDetected);
        const ULONGLONG now = GetTickCount64();
        const bool systemAnimations = query_system_animations_enabled();
        const bool systemSaver = query_battery_saver_active();
        const bool systemHighContrast = query_high_contrast_active();

        for (auto& [key, pipePtr] : m_pipelines) {
            (void)key;
            if (!pipePtr) continue;
            MonitorPipeline& pipe = *pipePtr;

            roundly::render::WallpaperSignature curSig{};
            if (roundly::render::WallpaperBaker::QueryCurrentWallpaperSignatureForRect(pipe.monitorRect, curSig) &&
                curSig == pipe.lastSignature) {
                if (liveChanged) {
                    BuildPipelineAnalysis(pipe);
                    pipe.effectiveTier = EffectiveRenderTierForPipeline(pipe);
                    EnqueueAnalysisChanged(pipe, roundly::kWallpaperLiveChanged);
                    RefreshBackdropAndRender(pipe);
                }
                continue;
            }

            roundly::render::BakedWallpaper oldWp = pipe.renderer.CurrentWallpaper();
            const roundly::render::UvRect oldUv =
                roundly::render::WallpaperBaker::ComputeStripUvRect(oldWp, pipe.edge, pipe.renderer.Width(), pipe.renderer.Height());
            const roundly::render::UvRect oldMicaUv = oldWp.isPreCroppedStrip
                ? oldWp.monitorBackdropUv
                : roundly::render::WallpaperBaker::ComputeMicaUvRect(oldWp, pipe.edge, pipe.renderer.Width(), pipe.renderer.Height());

            HRESULT hr = pipe.renderer.LoadDesktopWallpaperStripForRect(pipe.monitorRect, pipe.edge, kDefaultBlurMarginPx);
            if (FAILED(hr)) continue;

            pipe.lastSignature = pipe.renderer.CurrentWallpaper().signature;
            ++pipe.wallpaperGeneration;
            BuildPipelineAnalysis(pipe);
            pipe.effectiveTier = EffectiveRenderTierForPipeline(pipe);
            EnqueueAnalysisChanged(pipe, roundly::kWallpaperImageChanged | (liveChanged ? roundly::kWallpaperLiveChanged : 0u));

            if (pipe.effectiveTier == roundly::RenderTier::T0_Static ||
                pipe.effectiveTier == roundly::RenderTier::T1_CompositionLive ||
                m_config.enabled == 0 ||
                !roundly::motion_crossfade_allowed(
                    systemAnimations,
                    systemSaver || (pipe.hasAppearance && (pipe.appearance.flags & roundly::kAppearanceSaver) != 0u),
                    systemHighContrast ||
                        (pipe.hasAppearance && (pipe.appearance.flags & roundly::kAppearanceHighContrast) != 0u))) {
                pipe.renderer.ClearCrossfade();
                pipe.prevWallpaper = {};
                pipe.crossfading = false;
                RefreshBackdropAndRender(pipe);
            } else if (oldWp.srv) {
                pipe.prevWallpaper = std::move(oldWp);
                pipe.crossfading = true;
                pipe.crossfadeStartMs = now;
                pipe.renderer.SetCrossfadeBackdrop(
                    pipe.prevWallpaper.srv.get(),
                    oldUv,
                    pipe.prevWallpaper.isTiled,
                    0.0f,
                    pipe.prevWallpaper.blurredSrv.get(),
                    pipe.prevWallpaper.micaSrv.get(),
                    oldMicaUv);
                float gpuMs = 0.0f;
                HandleDeviceLostIfNeeded(pipe.renderer, pipe.renderer.RenderFrame(&gpuMs, true));
            } else {
                pipe.renderer.ClearCrossfade();
                pipe.prevWallpaper = {};
                pipe.crossfading = false;
                RefreshBackdropAndRender(pipe);
            }
        }
    }

    void StepCrossfades() {
        const ULONGLONG now = GetTickCount64();
        const bool systemAnimations = query_system_animations_enabled();
        const bool systemSaver = query_battery_saver_active();
        const bool systemHighContrast = query_high_contrast_active();
        for (auto& [key, pipePtr] : m_pipelines) {
            (void)key;
            if (!pipePtr || !pipePtr->crossfading) continue;
            MonitorPipeline& pipe = *pipePtr;

            pipe.effectiveTier = EffectiveRenderTierForPipeline(pipe);
            const ULONGLONG elapsed = (now >= pipe.crossfadeStartMs) ? (now - pipe.crossfadeStartMs) : 0ULL;
            const uint32_t elapsedMs = static_cast<uint32_t>(std::min<ULONGLONG>(elapsed, 0xFFFFFFFFULL));
            const bool tierSupports = (pipe.effectiveTier == roundly::RenderTier::T2_BakedExact ||
                                       pipe.effectiveTier == roundly::RenderTier::T3_LiveExact);
            const bool saver = systemSaver ||
                (pipe.hasAppearance && (pipe.appearance.flags & roundly::kAppearanceSaver) != 0u);
            const bool highContrast = systemHighContrast ||
                (pipe.hasAppearance && (pipe.appearance.flags & roundly::kAppearanceHighContrast) != 0u);
            const bool completeNow = roundly::motion_crossfade_should_complete(
                systemAnimations,
                saver,
                highContrast,
                m_config.enabled != 0,
                tierSupports,
                elapsedMs,
                static_cast<uint32_t>(kCrossfadeDurationMs));
            const float rawT = std::clamp(
                static_cast<float>(elapsed) / static_cast<float>(kCrossfadeDurationMs),
                0.0f,
                1.0f);

            if (completeNow) {
                pipe.renderer.ClearCrossfade();
                pipe.prevWallpaper = {};
                pipe.crossfading = false;
                RefreshBackdropAndRender(pipe);
            } else {
                const float smoothT = rawT * rawT * (3.0f - 2.0f * rawT);
                const roundly::render::UvRect prevUv = roundly::render::WallpaperBaker::ComputeStripUvRect(
                    pipe.prevWallpaper, pipe.edge, pipe.renderer.Width(), pipe.renderer.Height());
                const roundly::render::UvRect prevMicaUv = pipe.prevWallpaper.isPreCroppedStrip
                    ? pipe.prevWallpaper.monitorBackdropUv
                    : roundly::render::WallpaperBaker::ComputeMicaUvRect(
                          pipe.prevWallpaper, pipe.edge, pipe.renderer.Width(), pipe.renderer.Height());
                pipe.renderer.SetCrossfadeBackdrop(
                    pipe.prevWallpaper.srv.get(),
                    prevUv,
                    pipe.prevWallpaper.isTiled,
                    smoothT,
                    pipe.prevWallpaper.blurredSrv.get(),
                    pipe.prevWallpaper.micaSrv.get(),
                    prevMicaUv);
                float gpuMs = 0.0f;
                HandleDeviceLostIfNeeded(pipe.renderer, pipe.renderer.RenderFrame(&gpuMs, true));
            }
        }
    }

    void ProcessPendingTimersAndCrossfades() {
        if (m_wallpaperDebouncePending && GetTickCount64() >= m_wallpaperDebounceDeadline) {
            m_wallpaperDebouncePending = false;
            ReloadChangedWallpapers();
        }
        StepCrossfades();
    }

    void RefreshBackdropAndRender(MonitorPipeline& pipe) {
        if (m_config.enabled == 0) {
            pipe.wgc.Stop();
            HandleDeviceLostIfNeeded(pipe.renderer, pipe.renderer.ClearTransparent(true));
            return;
        }

        pipe.effectiveTier = EffectiveRenderTierForPipeline(pipe);
        if (pipe.effectiveTier == roundly::RenderTier::T0_Static ||
            pipe.effectiveTier == roundly::RenderTier::T1_CompositionLive) {
            pipe.wgc.Stop();
            HandleDeviceLostIfNeeded(pipe.renderer, pipe.renderer.ClearTransparent(true));
            return;
        }

        if (pipe.effectiveTier == roundly::RenderTier::T3_LiveExact) {
            const RECT stripRect = ComputeStripScreenRect(pipe);
            HWND behind = WgcWindowBackdrop::FindWindowBehindTaskbar(stripRect);
            winrt::com_ptr<ID3D11ShaderResourceView> liveSrv;
            roundly::render::UvRect liveUv{};
            if (behind &&
                pipe.wgc.EnsureCapturingWindow(m_sharedDevice.get(), behind) &&
                pipe.wgc.TryUpdateLatestFrame(m_sharedDevice.get(), m_sharedContext.get(), stripRect, liveSrv, liveUv)) {
                pipe.renderer.SetCustomBackdrop(liveSrv.get(), liveUv, RGB(0, 0, 0), false, nullptr, nullptr);
            } else {
                if (!behind) {
                    pipe.wgc.Stop();
                }
                const auto& wp = pipe.renderer.CurrentWallpaper();
                if (wp.srv) {
                    auto stripUv = roundly::render::WallpaperBaker::ComputeStripUvRect(
                        wp, pipe.edge, pipe.renderer.Width(), pipe.renderer.Height());
                    auto micaUv = wp.isPreCroppedStrip
                        ? wp.monitorBackdropUv
                        : roundly::render::WallpaperBaker::ComputeMicaUvRect(
                              wp, pipe.edge, pipe.renderer.Width(), pipe.renderer.Height());
                    pipe.renderer.SetCustomBackdrop(
                        wp.srv.get(), stripUv, wp.backgroundColor, wp.isTiled, wp.blurredSrv.get(), wp.micaSrv.get(), micaUv);
                } else {
                    HandleDeviceLostIfNeeded(pipe.renderer, pipe.renderer.ClearTransparent(true));
                    return;
                }
            }
        } else {
            pipe.wgc.Stop();
            const auto& wp = pipe.renderer.CurrentWallpaper();
            if (wp.srv) {
                auto stripUv = roundly::render::WallpaperBaker::ComputeStripUvRect(
                    wp, pipe.edge, pipe.renderer.Width(), pipe.renderer.Height());
                auto micaUv = wp.isPreCroppedStrip
                    ? wp.monitorBackdropUv
                    : roundly::render::WallpaperBaker::ComputeMicaUvRect(
                          wp, pipe.edge, pipe.renderer.Width(), pipe.renderer.Height());
                pipe.renderer.SetCustomBackdrop(
                    wp.srv.get(), stripUv, wp.backgroundColor, wp.isTiled, wp.blurredSrv.get(), wp.micaSrv.get(), micaUv);
            } else {
                HandleDeviceLostIfNeeded(pipe.renderer, pipe.renderer.ClearTransparent(true));
                return;
            }
        }

        float gpuMs = 0.0f;
        HandleDeviceLostIfNeeded(pipe.renderer, pipe.renderer.RenderFrame(&gpuMs, true));
    }

    void RefreshAllPipelines() {
        for (auto& [key, pipePtr] : m_pipelines) {
            (void)key;
            if (!pipePtr) continue;
            MonitorPipeline& pipe = *pipePtr;
            // R12: rebuild geometry/config without dropping daemon appearance. When an
            // appearance is active it is re-applied before the single render, so no
            // intermediate transparent frame is presented.
            if (!pipe.hasExplicitLayout) {
                pipe.renderer.SetConfigForPreview(m_config);
            }
            if (pipe.hasAppearance) {
                pipe.renderer.SetMaterial(pipe.appearance.material);
                pipe.renderer.SetAppearance(pipe.appearance);
            } else {
                pipe.renderer.SetMaterial(m_config.baseMaterial);
            }
            pipe.effectiveTier = EffectiveRenderTierForPipeline(pipe);
            if (!system_motion_allowed_for_appearance(pipe.hasAppearance, pipe.appearance.flags)) {
                pipe.crossfading = false;
                pipe.prevWallpaper = {};
                pipe.renderer.ClearCrossfade();
            }
            RefreshBackdropAndRender(pipe);
        }
    }

    void HandleClientConnection(HANDLE hPipe, HANDLE ioEvent, HANDLE stopEvent) {
        roundly::RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;

        while (!g_stopRequested.load(std::memory_order_acquire) &&
               ov_recv_message(hPipe, hdr, payload, ioEvent, stopEvent)) {
            const auto msgType = static_cast<roundly::RoundlyIpcMsgType>(hdr.type);
            switch (msgType) {
                case roundly::RoundlyIpcMsgType::Ping: {
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, nullptr, 0, ioEvent, stopEvent);
                    break;
                }

                case roundly::RoundlyIpcMsgType::GetConfig: {
                    ov_send_message(
                        hPipe, roundly::RoundlyIpcMsgType::GetConfig, &m_config, sizeof(m_config), ioEvent, stopEvent);
                    break;
                }

                case roundly::RoundlyIpcMsgType::SetConfig: {
                    if (payload.size() != sizeof(roundly::RoundlyConfigSnapshot)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                        break;
                    }
                    roundly::RoundlyConfigSnapshot nextConfig{};
                    std::memcpy(&nextConfig, payload.data(), sizeof(nextConfig));
                    roundly::migrate_config_snapshot(nextConfig);
                    const bool styleSame = render_config_style_equal(m_config, nextConfig);
                    m_config = nextConfig;
                    // R12: repeated signal with the same effective style does not re-render.
                    if (!styleSame) {
                        RefreshAllPipelines();
                    }
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, nullptr, 0, ioEvent, stopEvent);
                    break;
                }

                case roundly::RoundlyIpcMsgType::ApplyPreset: {
                    if (payload.size() != sizeof(uint32_t)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                        break;
                    }
                    uint32_t presetIdx = 0;
                    std::memcpy(&presetIdx, payload.data(), sizeof(presetIdx));
                    const uint32_t schema = roundly::preset_schema(presetIdx);
                    if (schema == roundly::kPresetSchemaV4) {
                        const roundly::DecodedMaterialCode dm = roundly::decode_material_code(presetIdx);
                        if (!dm.valid || dm.isFutureSchema) {
                            ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                            break;
                        }
                        m_config = roundly::make_material_config(
                            dm.materialId,
                            static_cast<roundly::LayoutMode>(m_config.baseLayout.mode),
                            dm.variant,
                            dm.compactPref,
                            dm.adaptiveWallpaperColor);
                    } else {
                        if (!roundly::is_valid_apply_preset_code(presetIdx)) {
                            ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                            break;
                        }
                        const roundly::DecodedMaterialCode dm = roundly::decode_material_code(presetIdx);
                        m_config = roundly::make_material_config(
                            dm.materialId,
                            roundly::legacy_preset_default_layout(presetIdx),
                            dm.variant,
                            dm.compactPref,
                            false);
                    }
                    RefreshAllPipelines();
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, nullptr, 0, ioEvent, stopEvent);
                    break;
                }

                case roundly::RoundlyIpcMsgType::LayoutUpdate: {
                    if (payload.size() != sizeof(roundly::RoundlyLayoutFrame)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                        break;
                    }
                    roundly::RoundlyLayoutFrame frame{};
                    std::memcpy(&frame, payload.data(), sizeof(frame));
                    if (frame.protocolVersion != 0 && frame.protocolVersion != roundly::kProtocolVersion) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                        break;
                    }

                    const auto nextEdge = static_cast<roundly::TaskbarEdge>(frame.edge);
                    MonitorPipeline* pipe = GetOrCreatePipeline(frame.monitorIndex, frame.widthPx, frame.heightPx, nextEdge, /*explicitLayout=*/true);
                    if (!pipe) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                        break;
                    }

                    pipe->hasExplicitLayout = true;
                    pipe->renderer.SetMaterial(pipe->hasAppearance ? pipe->appearance.material : m_config.baseMaterial);
                    if (pipe->hasAppearance) {
                        pipe->renderer.SetAppearance(pipe->appearance);
                    }
                    pipe->renderer.SetLayoutFrame(frame);
                    RefreshBackdropAndRender(*pipe);
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, nullptr, 0, ioEvent, stopEvent);
                    break;
                }

                case roundly::RoundlyIpcMsgType::TransferSurfaceHandle: {
                    ULONG targetPid = 0;
                    uint32_t reqMonKey = 0;
                    uint32_t reqW = 0;
                    uint32_t reqH = 0;

                    if (payload.size() == sizeof(roundly::RoundlySurfaceRequestPayload)) {
                        roundly::RoundlySurfaceRequestPayload req{};
                        std::memcpy(&req, payload.data(), sizeof(req));
                        targetPid = req.targetPid;
                        reqMonKey = req.monitorKey;
                        reqW = req.widthPx;
                        reqH = req.heightPx;
                    } else if (payload.size() == sizeof(uint32_t)) {
                        uint32_t requestedPid = 0;
                        std::memcpy(&requestedPid, payload.data(), sizeof(requestedPid));
                        targetPid = requestedPid;
                    } else {
                        GetNamedPipeClientProcessId(hPipe, &targetPid);
                    }

                    MonitorPipeline* pipe = GetOrCreatePipeline(reqMonKey, reqW, reqH, roundly::TaskbarEdge::Bottom, /*explicitLayout=*/false);
                    if (!pipe) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                        break;
                    }

                    uint64_t dupHandleVal = 0;
                    HRESULT hrDup = DuplicateSurfaceForProcess(*pipe, targetPid, dupHandleVal);
                    if (FAILED(hrDup)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                        break;
                    }

                    roundly::RoundlySurfaceTransferPayload resp{};
                    resp.surfaceHandleValue = dupHandleVal;
                    resp.widthPx = pipe->renderer.Width();
                    resp.heightPx = pipe->renderer.Height();
                    resp.monitorIndex = (reqMonKey != 0) ? pipe->monitorKey : 0u;
                    resp.reserved = static_cast<uint32_t>(targetPid);
                    ov_send_message(
                        hPipe, roundly::RoundlyIpcMsgType::TransferSurfaceHandle, &resp, sizeof(resp), ioEvent, stopEvent);
                    break;
                }

                case roundly::RoundlyIpcMsgType::WallpaperChanged: {
                    ScheduleWallpaperDebounce();
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, nullptr, 0, ioEvent, stopEvent);
                    break;
                }

                case roundly::RoundlyIpcMsgType::GetWallpaperAnalysis: {
                    if (payload.size() != sizeof(roundly::RoundlyMonitorQueryPayload)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                        break;
                    }
                    roundly::RoundlyMonitorQueryPayload req{};
                    std::memcpy(&req, payload.data(), sizeof(req));
                    if (req.version != roundly::kAppearancePayloadVersion ||
                        req.sizeBytes != sizeof(roundly::RoundlyMonitorQueryPayload)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                        break;
                    }
                    MonitorPipeline* pipe = nullptr;
                    if (req.monitorKey == 0u) {
                        pipe = GetPrimaryPipeline();
                        if (!pipe) {
                            pipe = GetOrCreatePipeline(m_primaryMonitorKey, m_initialW, m_initialH, m_initialEdge);
                        }
                    } else {
                        const uint32_t normKey = NormalizeMonitorKey(req.monitorKey);
                        auto it = m_pipelines.find(normKey);
                        if (it != m_pipelines.end()) {
                            pipe = it->second.get();
                        } else {
                            bool knownMon = (req.monitorKey < 64u);
                            if (!knownMon) {
                                const auto monitors = roundly::render::WallpaperBaker::EnumerateDisplayMonitors();
                                for (const auto& m : monitors) {
                                    if (m.monitorKey == normKey) {
                                        knownMon = true;
                                        break;
                                    }
                                }
                            }
                            if (knownMon) {
                                pipe = GetOrCreatePipeline(normKey, 0u, 0u, roundly::TaskbarEdge::Bottom);
                            }
                        }
                    }
                    if (!pipe) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                        break;
                    }
                    BuildPipelineAnalysis(*pipe);
                    const roundly::RoundlyWallpaperAnalysisPayload resp = roundly::analysis_to_payload(pipe->analysis);
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, &resp, sizeof(resp), ioEvent, stopEvent);
                    break;
                }

                case roundly::RoundlyIpcMsgType::SetMonitorAppearance: {
                    if (payload.size() != sizeof(roundly::RoundlyMonitorAppearancePayload)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                        break;
                    }
                    roundly::RoundlyMonitorAppearancePayload ap{};
                    std::memcpy(&ap, payload.data(), sizeof(ap));
                    if (!roundly::is_valid_monitor_appearance_payload(ap)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                        break;
                    }
                    MonitorPipeline* pipe = nullptr;
                    if (ap.analysis.monitorKey == 0u) {
                        pipe = GetPrimaryPipeline();
                    } else {
                        const uint32_t normKey = NormalizeMonitorKey(ap.analysis.monitorKey);
                        auto it = m_pipelines.find(normKey);
                        if (it != m_pipelines.end()) {
                            pipe = it->second.get();
                        } else {
                            const auto monitors = roundly::render::WallpaperBaker::EnumerateDisplayMonitors();
                            bool knownMon = false;
                            for (const auto& m : monitors) {
                                if (m.monitorKey == normKey) {
                                    knownMon = true;
                                    break;
                                }
                            }
                            if (knownMon || ap.analysis.monitorKey < 64u) {
                                pipe = GetOrCreatePipeline(normKey, 0u, 0u, static_cast<roundly::TaskbarEdge>(ap.analysis.edge));
                            }
                        }
                    }
                    if (!pipe) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                        break;
                    }

                    pipe->hasAppearance = true;
                    pipe->appearance = ap;
                    pipe->renderer.SetMaterial(ap.material);
                    pipe->renderer.SetAppearance(ap);
                    pipe->effectiveTier = EffectiveRenderTierForPipeline(*pipe);
                    // R11/R12: accessibility constraints apply immediately, finishing any
                    // running crossfade without extra fade frames.
                    if (!system_motion_allowed_for_appearance(pipe->hasAppearance, pipe->appearance.flags)) {
                        pipe->crossfading = false;
                        pipe->prevWallpaper = {};
                        pipe->renderer.ClearCrossfade();
                    }
                    RefreshBackdropAndRender(*pipe);
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, nullptr, 0, ioEvent, stopEvent);
                    break;
                }

                case roundly::RoundlyIpcMsgType::GetStatus: {
                    MonitorPipeline* primary = GetPrimaryPipeline();
                    roundly::RoundlyStatusSnapshot st{};
                    st.protocolVersion = roundly::kProtocolVersion;
                    st.daemonPid = GetCurrentProcessId();
                    st.activeRenderTier = primary ? static_cast<uint32_t>(primary->effectiveTier) : static_cast<uint32_t>(roundly::RenderTier::T1_CompositionLive);
                    st.taskbarEdge = primary ? static_cast<uint32_t>(primary->edge) : static_cast<uint32_t>(roundly::TaskbarEdge::Bottom);
                    st.liveWallpaperDetected = m_liveWallpaperDetected ? 1u : 0u;
                    st.lastRenderGpuMs = primary ? primary->renderer.LastGpuMs() : 0.0f;
                    st.appliedRevision = m_config.revision;
                    ov_send_message(
                        hPipe, roundly::RoundlyIpcMsgType::GetStatus, &st, sizeof(st), ioEvent, stopEvent);
                    break;
                }

                case roundly::RoundlyIpcMsgType::ResetTaskbar: {
                    for (auto& [key, pipePtr] : m_pipelines) {
                        (void)key;
                        if (!pipePtr) continue;
                        pipePtr->crossfading = false;
                        pipePtr->prevWallpaper = {};
                        pipePtr->hasAppearance = false;
                        pipePtr->renderer.ClearAppearance();
                        pipePtr->renderer.ClearCrossfade();
                        pipePtr->wgc.Stop();
                        pipePtr->renderer.ClearTransparent(true);
                    }
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, nullptr, 0, ioEvent, stopEvent);
                    break;
                }

                default: {
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                    break;
                }
            }
        }
    }

    RenderWorkerOptions m_opt;
    winrt::com_ptr<IDXGIAdapter1> m_sharedAdapter;
    winrt::com_ptr<ID3D11Device> m_sharedDevice;
    winrt::com_ptr<ID3D11DeviceContext> m_sharedContext;
    std::wstring m_sharedAdapterName;

    uint32_t m_primaryMonitorKey = 0;
    uint32_t m_initialW = 640;
    uint32_t m_initialH = 48;
    roundly::TaskbarEdge m_initialEdge = roundly::TaskbarEdge::Bottom;
    bool m_primaryPrepared = false;
    uint64_t m_workerEpoch = 0;
    std::unordered_map<uint32_t, std::unique_ptr<MonitorPipeline>> m_pipelines;
    WallpaperChangeWatcher m_wpWatcher;
    DaemonNotifier m_daemonNotifier;
    bool m_wallpaperDebouncePending = false;
    ULONGLONG m_wallpaperDebounceDeadline = 0;

    roundly::RoundlyConfigSnapshot m_config;
    bool m_isSoftwareAdapter = false;
    double m_startupBenchAvgMs = 0.0;
    bool m_liveWallpaperDetected = false;
    bool m_deviceLostExit = false;
};

RenderWorkerOptions parse_args(int argc, wchar_t** argv) {
    RenderWorkerOptions opt{};
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--pipe" && i + 1 < argc) {
            opt.pipeName = argv[++i];
        } else if (arg == L"--monitor" && i + 1 < argc) {
            opt.monitorIndex = static_cast<uint32_t>(wcstoul(argv[++i], nullptr, 10));
        } else if (arg == L"--width" && i + 1 < argc) {
            opt.initialWidth = static_cast<uint32_t>(wcstoul(argv[++i], nullptr, 10));
        } else if (arg == L"--height" && i + 1 < argc) {
            opt.initialHeight = static_cast<uint32_t>(wcstoul(argv[++i], nullptr, 10));
        } else if (arg == L"--tier" && i + 1 < argc) {
            std::wstring t = argv[++i];
            if (t == L"t2" || t == L"T2") opt.forcedTier = roundly::RenderTier::T2_BakedExact;
            else if (t == L"t3" || t == L"T3") opt.forcedTier = roundly::RenderTier::T3_LiveExact;
            else opt.forcedTier = roundly::RenderTier::Auto;
        } else if (arg == L"--self-test") {
            opt.selfTest = true;
        } else if (arg == L"--simulate-device-lost") {
            opt.simulateDeviceLost = true;
        }
    }
    return opt;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::multi_threaded);

    RenderWorkerOptions opt = parse_args(argc, argv);

    if (opt.simulateDeviceLost) {
        const std::wstring dataDir = roundly::log::resolve_data_dir();
        roundly::log::global_logger().start(dataDir + L"\\logs", L"roundly_render");
        roundly::log::global_logger().log(
            roundly::log::LogLevel::Error,
            "render",
            "Simulated DXGI_ERROR_DEVICE_REMOVED; exiting with code 3");
        roundly::log::global_logger().stop();
        fwprintf(stderr, L"[roundly_render] Simulated DXGI_ERROR_DEVICE_REMOVED (exit 3)\n");
        return 3;
    }

    if (!opt.selfTest) {
        const std::wstring dataDir = roundly::log::resolve_data_dir();
        roundly::log::install_crash_handlers(dataDir + L"\\dumps", L"roundly_render");
        roundly::log::global_logger().start(dataDir + L"\\logs", L"roundly_render");
        roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", "roundly_render worker starting");
    }

    RenderWorker worker(opt);

    HRESULT hr = worker.Initialize();
    if (FAILED(hr)) {
        roundly::log::global_logger().log(roundly::log::LogLevel::Error, "render", "RenderWorker::Initialize failed");
        roundly::log::global_logger().stop();
        return 1;
    }

    if (opt.selfTest) {
        return worker.RunSelfTest();
    }

    const int rc = worker.RunPipeServer();
    roundly::log::global_logger().stop();
    return rc;
}

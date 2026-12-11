#include <Unknwn.h>
#include <Windows.h>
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
#include "roundly_ipc.h"
#include "roundly_log.h"
#include "glass_renderer.h"
#include "wallpaper_baker.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgdx = winrt::Windows::Graphics::DirectX;
namespace wgdx11 = winrt::Windows::Graphics::DirectX::Direct3D11;

namespace {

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

    void reset(HANDLE next = nullptr) {
        if (h && h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
        }
        h = next;
    }
    bool valid() const { return h != nullptr && h != INVALID_HANDLE_VALUE; }
};

// Optional Tier-3 per-window WGC borderless backdrop capture.
// Falls back cleanly to Tier-2 baked wallpaper if no top-level window overlaps the taskbar strip
// or if WGC borderless capture is unavailable.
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
            m_borderlessGranted = (status == winrt::Windows::Security::Authorization::AppCapabilityAccess::AppCapabilityAccessStatus::Allowed);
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
            m_contentSize = size;
            m_frameDirty.store(true, std::memory_order_release);
            m_session.StartCapture();
            return true;
        } catch (...) {
            Stop();
            return false;
        }
    }

    // Pulls the newest WGC frame (if arrived) and copies into a reusable SRV texture.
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

    // Finds the topmost visible normal application window overlapping the taskbar strip.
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
    winrt::Windows::Graphics::SizeInt32 m_contentSize{};
    winrt::com_ptr<ID3D11Texture2D> m_copyTex;
    winrt::com_ptr<ID3D11ShaderResourceView> m_copySrv;
    uint32_t m_copyW = 0;
    uint32_t m_copyH = 0;
};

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
        : m_opt(opt), m_config(roundly::make_preset_config(0)) {}

    ~RenderWorker() {
        m_wgc.Stop();
        m_renderer.Shutdown();
        m_localSurface.reset();
    }

    HRESULT Initialize() {
        uint32_t w = m_opt.initialWidth;
        uint32_t h = std::max(16u, m_opt.initialHeight);
        if (w == 0) {
            w = static_cast<uint32_t>(std::max(640, GetSystemMetrics(SM_CXSCREEN)));
        }

        // 1. Create cross-process DComp surface handle
        HANDLE surfHandle = nullptr;
        HRESULT hr = DCompositionCreateSurfaceHandle(COMPOSITIONOBJECT_ALL_ACCESS, nullptr, &surfHandle);
        if (FAILED(hr) || !surfHandle) {
            fwprintf(stderr, L"[roundly_render] DCompositionCreateSurfaceHandle failed: 0x%08X\n", static_cast<unsigned>(hr));
            return FAILED(hr) ? hr : E_FAIL;
        }
        m_localSurface.reset(surfHandle);

        // 2. Initialize D3D11 GlassRenderer bound to the composition surface handle
        hr = m_renderer.InitializeForSurfaceHandle(m_localSurface.h, w, h);
        if (FAILED(hr)) {
            fwprintf(stderr, L"[roundly_render] InitializeForSurfaceHandle failed: 0x%08X\n", static_cast<unsigned>(hr));
            return hr;
        }

        m_monitorIndex = m_opt.monitorIndex;
        m_edge = roundly::TaskbarEdge::Bottom;
        m_liveWallpaperDetected = roundly::render::WallpaperBaker::DetectLiveWallpaper();

        // 3. Load T2 baked desktop wallpaper backdrop
        m_renderer.LoadDesktopWallpaperBackdrop(m_monitorIndex, m_edge);
        m_renderer.SetConfigForPreview(m_config);

        m_activeTier = ResolveActiveTier();
        float gpuMs = 0.0f;
        m_renderer.RenderFrame(&gpuMs, true);
        return S_OK;
    }

    HRESULT DuplicateSurfaceForProcess(DWORD targetPid, uint64_t& outHandleValue) {
        if (!m_localSurface.valid() || targetPid == 0) {
            return E_INVALIDARG;
        }
        ScopedHandle hTarget(OpenProcess(PROCESS_DUP_HANDLE, FALSE, targetPid));
        if (!hTarget.valid()) {
            return HRESULT_FROM_WIN32(GetLastError());
        }
        HANDLE dup = nullptr;
        if (!DuplicateHandle(
                GetCurrentProcess(),
                m_localSurface.h,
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

    int RunPipeServer() {
        roundly::CurrentUserSecurityAttributes secAttr;
        if (!secAttr.init()) {
            fwprintf(stderr, L"[roundly_render] Failed to initialize CurrentUserSecurityAttributes\n");
            return 2;
        }

        ScopedHandle stopEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        ScopedHandle connectEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        ScopedHandle ioEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!stopEvent.valid() || !connectEvent.valid() || !ioEvent.valid()) {
            return 2;
        }

        g_stopEvent.store(stopEvent.h, std::memory_order_release);
        SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

        auto startConnect = [&](HANDLE pipe, OVERLAPPED& ov, bool& outImmediate) -> bool {
            ResetEvent(connectEvent.h);
            ov = {};
            ov.hEvent = connectEvent.h;
            outImmediate = false;
            if (ConnectNamedPipe(pipe, &ov)) {
                outImmediate = true;
                return true;
            }
            const DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                outImmediate = true;
                return true;
            }
            return err == ERROR_IO_PENDING;
        };

        HANDLE hPipe = create_render_pipe_instance(m_opt.pipeName, &secAttr.sa);
        if (hPipe == INVALID_HANDLE_VALUE) {
            fwprintf(stderr, L"[roundly_render] CreateNamedPipeW failed: %lu\n", GetLastError());
            g_stopEvent.store(nullptr, std::memory_order_release);
            return 2;
        }

        OVERLAPPED ovConnect{};
        bool immediate = false;
        if (!startConnect(hPipe, ovConnect, immediate)) {
            CloseHandle(hPipe);
            g_stopEvent.store(nullptr, std::memory_order_release);
            return 2;
        }

        HANDLE wgcEvent = m_wgc.FrameEvent();
        while (!g_stopRequested.load(std::memory_order_acquire)) {
            if (!immediate) {
                HANDLE waitHandles[3] = { stopEvent.h, connectEvent.h, wgcEvent };
                const DWORD waitCount = wgcEvent ? 3u : 2u;
                DWORD w = WaitForMultipleObjects(waitCount, waitHandles, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0) {
                    CancelIoEx(hPipe, &ovConnect);
                    DWORD cancelBytes = 0;
                    GetOverlappedResult(hPipe, &ovConnect, &cancelBytes, TRUE);
                    break;
                }
                if (wgcEvent && w == WAIT_OBJECT_0 + 2) {
                    ResetEvent(wgcEvent);
                    if (m_activeTier == roundly::RenderTier::T3_LiveExact &&
                        m_config.enabled != 0 &&
                        m_wgc.HasPendingFrame()) {
                        RefreshBackdropAndRender();
                    }
                    continue;
                }
                if (w != WAIT_OBJECT_0 + 1) {
                    CancelIoEx(hPipe, &ovConnect);
                    DWORD cancelBytes = 0;
                    GetOverlappedResult(hPipe, &ovConnect, &cancelBytes, TRUE);
                    break;
                }
                DWORD dummy = 0;
                if (!GetOverlappedResult(hPipe, &ovConnect, &dummy, FALSE)) {
                    CloseHandle(hPipe);
                    hPipe = create_render_pipe_instance(m_opt.pipeName, &secAttr.sa);
                    if (hPipe == INVALID_HANDLE_VALUE || !startConnect(hPipe, ovConnect, immediate)) {
                        break;
                    }
                    continue;
                }
            }

            // Pre-create next listening instance BEFORE servicing/disconnecting the current client (zero 0-instance race)
            HANDLE nextPipe = create_render_pipe_instance(m_opt.pipeName, &secAttr.sa);
            OVERLAPPED nextOv{};
            bool nextImmediate = false;
            if (nextPipe != INVALID_HANDLE_VALUE && !startConnect(nextPipe, nextOv, nextImmediate)) {
                CloseHandle(nextPipe);
                nextPipe = INVALID_HANDLE_VALUE;
            }

            HandleClientConnection(hPipe, ioEvent.h, stopEvent.h);
            FlushFileBuffers(hPipe);
            DisconnectNamedPipe(hPipe);
            CloseHandle(hPipe);

            hPipe = nextPipe;
            ovConnect = nextOv;
            immediate = nextImmediate;
            if (hPipe == INVALID_HANDLE_VALUE) {
                Sleep(50);
                hPipe = create_render_pipe_instance(m_opt.pipeName, &secAttr.sa);
                if (hPipe == INVALID_HANDLE_VALUE || !startConnect(hPipe, ovConnect, immediate)) {
                    break;
                }
            }
        }

        if (hPipe != INVALID_HANDLE_VALUE) {
            if (!immediate) {
                CancelIoEx(hPipe, &ovConnect);
                DWORD cancelBytes = 0;
                GetOverlappedResult(hPipe, &ovConnect, &cancelBytes, TRUE);
            }
            CloseHandle(hPipe);
        }
        g_stopEvent.store(nullptr, std::memory_order_release);
        return m_deviceLostExit ? 3 : 0;
    }

    int RunSelfTest() {
        uint64_t dupVal = 0;
        HRESULT hrDup = DuplicateSurfaceForProcess(GetCurrentProcessId(), dupVal);
        if (FAILED(hrDup) || dupVal == 0) {
            fwprintf(stderr, L"[roundly_render] Self-test DuplicateHandle failed: 0x%08X\n", static_cast<unsigned>(hrDup));
            return 10;
        }
        CloseHandle(reinterpret_cast<HANDLE>(dupVal));

        m_renderer.SetSyncGpuQueries(true);
        float gpuMs = 0.0f;
        HRESULT hrRender = m_renderer.RenderFrame(&gpuMs, true);
        if (FAILED(hrRender)) {
            fwprintf(stderr, L"[roundly_render] Self-test RenderFrame failed: 0x%08X\n", static_cast<unsigned>(hrRender));
            return 11;
        }
        wprintf(L"[roundly_render] Self-test OK (adapter=%ls, %ux%u, gpu=%.3f ms, liveWp=%d)\n",
            m_renderer.AdapterName().c_str(),
            m_renderer.Width(),
            m_renderer.Height(),
            gpuMs,
            m_liveWallpaperDetected ? 1 : 0);
        return 0;
    }

private:
    roundly::RenderTier ResolveActiveTier() const {
        if (m_opt.forcedTier != roundly::RenderTier::Auto) {
            return m_opt.forcedTier;
        }
        const auto pref = static_cast<roundly::RenderTier>(m_config.baseMaterial.preferredTier);
        if (pref == roundly::RenderTier::T3_LiveExact) {
            return roundly::RenderTier::T3_LiveExact;
        }
        if (pref == roundly::RenderTier::T0_Static ||
            pref == roundly::RenderTier::T1_CompositionLive ||
            pref == roundly::RenderTier::T2_BakedExact) {
            return pref;
        }
        // Auto selects T1 CompositionLive when live wallpaper is active, otherwise T2 baked wallpaper.
        if (m_liveWallpaperDetected) {
            return roundly::RenderTier::T1_CompositionLive;
        }
        return roundly::RenderTier::T2_BakedExact;
    }

    RECT ComputeStripScreenRect() const {
        const RECT mon = m_renderer.CurrentWallpaper().monitorRect;
        const LONG w = static_cast<LONG>(m_renderer.Width());
        const LONG h = static_cast<LONG>(m_renderer.Height());
        switch (m_edge) {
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

    void HandleDeviceLostIfNeeded(HRESULT hr) {
        if (!roundly::render::GlassRenderer::IsDeviceLostHr(hr) && !m_renderer.IsDeviceLost()) {
            return;
        }
        const HRESULT reason = m_renderer.IsDeviceLost() ? m_renderer.DeviceRemovedReason() : hr;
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

    void RefreshBackdropAndRender() {
        if (m_config.enabled == 0) {
            m_wgc.Stop();
            HandleDeviceLostIfNeeded(m_renderer.ClearTransparent(true));
            return;
        }

        m_activeTier = ResolveActiveTier();
        if (m_activeTier == roundly::RenderTier::T0_Static ||
            m_activeTier == roundly::RenderTier::T1_CompositionLive) {
            m_wgc.Stop();
            HandleDeviceLostIfNeeded(m_renderer.ClearTransparent(true));
            return;
        }

        if (m_activeTier == roundly::RenderTier::T3_LiveExact) {
            const RECT stripRect = ComputeStripScreenRect();
            HWND behind = WgcWindowBackdrop::FindWindowBehindTaskbar(stripRect);
            winrt::com_ptr<ID3D11ShaderResourceView> liveSrv;
            roundly::render::UvRect liveUv{};
            if (behind &&
                m_wgc.EnsureCapturingWindow(m_renderer.Device(), behind) &&
                m_wgc.TryUpdateLatestFrame(m_renderer.Device(), m_renderer.Context(), stripRect, liveSrv, liveUv)) {
                m_renderer.SetCustomBackdrop(liveSrv.get(), liveUv, RGB(0, 0, 0), false);
            } else {
                if (!behind) {
                    m_wgc.Stop();
                }
                // Graceful fallback to T2 baked wallpaper when no window overlaps taskbar
                const auto& wp = m_renderer.CurrentWallpaper();
                if (wp.srv) {
                    auto stripUv = roundly::render::WallpaperBaker::ComputeStripUvRect(
                        wp, m_edge, m_renderer.Width(), m_renderer.Height());
                    m_renderer.SetCustomBackdrop(wp.srv.get(), stripUv, wp.backgroundColor, wp.isTiled);
                }
            }
        } else {
            m_wgc.Stop();
            const auto& wp = m_renderer.CurrentWallpaper();
            if (wp.srv) {
                auto stripUv = roundly::render::WallpaperBaker::ComputeStripUvRect(
                    wp, m_edge, m_renderer.Width(), m_renderer.Height());
                m_renderer.SetCustomBackdrop(wp.srv.get(), stripUv, wp.backgroundColor, wp.isTiled);
            }
        }

        float gpuMs = 0.0f;
        HandleDeviceLostIfNeeded(m_renderer.RenderFrame(&gpuMs, true));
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
                    std::memcpy(&m_config, payload.data(), sizeof(m_config));
                    m_renderer.SetMaterial(m_config.baseMaterial);
                    if (!m_hasExplicitLayout) {
                        m_renderer.SetConfigForPreview(m_config);
                    }
                    RefreshBackdropAndRender();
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
                    m_config = roundly::make_preset_config(presetIdx);
                    m_renderer.SetMaterial(m_config.baseMaterial);
                    if (!m_hasExplicitLayout) {
                        m_renderer.SetConfigForPreview(m_config);
                    }
                    RefreshBackdropAndRender();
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

                    const bool sizeChanged =
                        (frame.widthPx > 0 && frame.heightPx > 0) &&
                        (frame.widthPx != m_renderer.Width() || frame.heightPx != m_renderer.Height());
                    if (sizeChanged) {
                        m_renderer.Resize(frame.widthPx, frame.heightPx);
                    }

                    const auto nextEdge = static_cast<roundly::TaskbarEdge>(frame.edge);
                    if (frame.monitorIndex != m_monitorIndex || nextEdge != m_edge) {
                        m_monitorIndex = frame.monitorIndex;
                        m_edge = nextEdge;
                        m_liveWallpaperDetected = roundly::render::WallpaperBaker::DetectLiveWallpaper();
                        m_renderer.LoadDesktopWallpaperBackdrop(m_monitorIndex, m_edge);
                    }

                    m_hasExplicitLayout = true;
                    m_renderer.SetLayoutFrame(frame);
                    RefreshBackdropAndRender();
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, nullptr, 0, ioEvent, stopEvent);
                    break;
                }

                case roundly::RoundlyIpcMsgType::TransferSurfaceHandle: {
                    ULONG targetPid = 0;
                    if (payload.size() == sizeof(uint32_t)) {
                        uint32_t requestedPid = 0;
                        std::memcpy(&requestedPid, payload.data(), sizeof(requestedPid));
                        targetPid = requestedPid;
                    } else {
                        GetNamedPipeClientProcessId(hPipe, &targetPid);
                    }

                    uint64_t dupHandleVal = 0;
                    HRESULT hrDup = DuplicateSurfaceForProcess(targetPid, dupHandleVal);
                    if (FAILED(hrDup)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                        break;
                    }

                    roundly::RoundlySurfaceTransferPayload resp{};
                    resp.surfaceHandleValue = dupHandleVal;
                    resp.widthPx = m_renderer.Width();
                    resp.heightPx = m_renderer.Height();
                    resp.monitorIndex = m_monitorIndex;
                    resp.reserved = static_cast<uint32_t>(targetPid);
                    ov_send_message(
                        hPipe, roundly::RoundlyIpcMsgType::TransferSurfaceHandle, &resp, sizeof(resp), ioEvent, stopEvent);
                    break;
                }

                case roundly::RoundlyIpcMsgType::GetStatus: {
                    roundly::RoundlyStatusSnapshot st{};
                    st.protocolVersion = roundly::kProtocolVersion;
                    st.daemonPid = GetCurrentProcessId();
                    st.activeRenderTier = static_cast<uint32_t>(m_activeTier);
                    st.taskbarEdge = static_cast<uint32_t>(m_edge);
                    st.liveWallpaperDetected = m_liveWallpaperDetected ? 1u : 0u;
                    st.lastRenderGpuMs = m_renderer.LastGpuMs();
                    st.appliedRevision = m_config.revision;
                    ov_send_message(
                        hPipe, roundly::RoundlyIpcMsgType::GetStatus, &st, sizeof(st), ioEvent, stopEvent);
                    break;
                }

                case roundly::RoundlyIpcMsgType::ResetTaskbar: {
                    m_wgc.Stop();
                    m_renderer.ClearTransparent(true);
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
    ScopedHandle m_localSurface;
    roundly::render::GlassRenderer m_renderer;
    WgcWindowBackdrop m_wgc;
    roundly::RoundlyConfigSnapshot m_config;
    roundly::RenderTier m_activeTier = roundly::RenderTier::T2_BakedExact;
    roundly::TaskbarEdge m_edge = roundly::TaskbarEdge::Bottom;
    uint32_t m_monitorIndex = 0;
    bool m_liveWallpaperDetected = false;
    bool m_hasExplicitLayout = false;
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

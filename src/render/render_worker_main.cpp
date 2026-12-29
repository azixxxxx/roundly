#include <Unknwn.h>
#include <Windows.h>
#include <ShlObj.h>
#include <shellapi.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <dxgi1_4.h>
#include <dcomp.h>
#include <dwmapi.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Metadata.h>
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
#include "roundly_live_wallpaper.h"
#include "roundly_log.h"
#include "glass_renderer.h"
#include "wallpaper_baker.h"
#include "motion_scheduler.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgdx = winrt::Windows::Graphics::DirectX;
namespace wgdx11 = winrt::Windows::Graphics::DirectX::Direct3D11;

namespace {

constexpr ULONGLONG kWallpaperDebounceMs = 300ULL;
constexpr ULONGLONG kCrossfadeDurationMs = 300ULL;
constexpr uint32_t kDefaultBlurMarginPx = 48u;

using roundly::WorkerFrameSource;

const char* worker_frame_source_name(WorkerFrameSource source) noexcept {
    switch (source) {
        case WorkerFrameSource::Transparent: return "transparent";
        case WorkerFrameSource::Wallpaper: return "wallpaper";
        case WorkerFrameSource::WgcWindow: return "wgc-window";
        case WorkerFrameSource::SolidFallback: return "solid-fallback";
        case WorkerFrameSource::SyntheticFallback: return "synthetic-fallback";
        case WorkerFrameSource::None:
        default: return "none";
    }
}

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

void enable_d3d11_multithread_protection(ID3D11Device* device) noexcept {
    if (!device) return;
    winrt::com_ptr<ID3D10Multithread> mt;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(mt.put()))) && mt) {
        mt->SetMultithreadProtected(TRUE);
    }
}

void configure_swapchain_sdr_colorspace(IDXGISwapChain1* swapChain) noexcept {
    if (!swapChain) return;
    winrt::com_ptr<IDXGISwapChain3> sc3;
    if (SUCCEEDED(swapChain->QueryInterface(IID_PPV_ARGS(sc3.put()))) && sc3) {
        UINT support = 0u;
        if (SUCCEEDED(sc3->CheckColorSpaceSupport(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, &support)) &&
            (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) != 0u) {
            sc3->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        }
    }
}

void trim_dxgi_device(ID3D11Device* device) noexcept {
    if (!device) return;
    winrt::com_ptr<IDXGIDevice3> dxgiDev3;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(dxgiDev3.put()))) && dxgiDev3) {
        dxgiDev3->Trim();
    }
}

uint64_t compute_visual_states_hash(
    const roundly::render::ShapeVisualState* states,
    uint32_t count) noexcept {
    uint64_t h = 14695981039346656037ULL;
    const auto mix = [&](const void* data, size_t bytes) noexcept {
        const auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < bytes; ++i) {
            h ^= static_cast<uint64_t>(p[i]);
            h *= 1099511628211ULL;
        }
    };
    mix(&count, sizeof(count));
    if (states && count > 0u) {
        mix(states, static_cast<size_t>(count) * sizeof(roundly::render::ShapeVisualState));
    }
    return h;
}

bool material_needs_wgc_blur_mips(const roundly::GlassMaterialParams& material) noexcept {
    const auto kind = static_cast<roundly::MaterialKind>(material.material);
    return material.blur > 0.25f &&
           kind != roundly::MaterialKind::Clear &&
           kind != roundly::MaterialKind::Solid;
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

bool ov_wait_io(HANDLE hPipe, OVERLAPPED* ov, HANDLE stopEvent, DWORD* outBytes, ULONGLONG deadline) {
    if (!hPipe || !ov || !outBytes) return false;
    return roundly::ipc_wait_overlapped_io(hPipe, *ov, deadline, stopEvent, *outBytes);
}

bool pipe_has_buffered_bytes(HANDLE hPipe) noexcept {
    if (!hPipe || hPipe == INVALID_HANDLE_VALUE) return false;
    DWORD available = 0u;
    return PeekNamedPipe(hPipe, nullptr, 0u, nullptr, &available, nullptr) != FALSE && available > 0u;
}

bool ov_read_exact(
    HANDLE hPipe,
    void* dst,
    uint32_t bytes,
    HANDLE ioEvent,
    HANDLE stopEvent,
    ULONGLONG deadline = 0) {
    if (deadline == 0) deadline = GetTickCount64() + 5000;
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
            if (!ov_wait_io(hPipe, &ov, stopEvent, &rd, deadline)) {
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

bool ov_write_exact(
    HANDLE hPipe,
    const void* src,
    uint32_t bytes,
    HANDLE ioEvent,
    HANDLE stopEvent,
    ULONGLONG deadline = 0) {
    if (deadline == 0) deadline = GetTickCount64() + 5000;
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
            if (!ov_wait_io(hPipe, &ov, stopEvent, &wr, deadline)) {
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
    HANDLE stopEvent,
    ULONGLONG deadline = 0) {
    if (payloadSize > roundly::kMaxIpcPayloadBytes) return false;
    if (payloadSize > 0 && !payload) return false;
    roundly::RoundlyIpcHeader hdr{
        roundly::kIpcMagic,
        roundly::kProtocolVersion,
        static_cast<uint32_t>(type),
        payloadSize
    };
    if (!ov_write_exact(hPipe, &hdr, sizeof(hdr), ioEvent, stopEvent, deadline)) return false;
    if (payloadSize > 0 && !ov_write_exact(hPipe, payload, payloadSize, ioEvent, stopEvent, deadline)) return false;
    return true;
}

bool ov_recv_message(
    HANDLE hPipe,
    roundly::RoundlyIpcHeader& outHdr,
    std::vector<uint8_t>& outPayload,
    HANDLE ioEvent,
    HANDLE stopEvent,
    ULONGLONG deadline = 0) {
    if (deadline == 0) deadline = GetTickCount64() + 5000;
    if (!ov_read_exact(hPipe, &outHdr, sizeof(outHdr), ioEvent, stopEvent, deadline)) return false;
    const bool allowAnyVersion = roundly::is_version_agnostic_control_msg(outHdr.type);
    if (outHdr.magic != roundly::kIpcMagic ||
        (!allowAnyVersion && outHdr.version != roundly::kProtocolVersion) ||
        outHdr.payloadSize > roundly::kMaxIpcPayloadBytes) {
        return false;
    }
    try {
        outPayload.resize(outHdr.payloadSize);
    } catch (...) {
        return false;
    }
    if (outHdr.payloadSize > 0 &&
        !ov_read_exact(hPipe, outPayload.data(), outHdr.payloadSize, ioEvent, stopEvent, deadline)) {
        return false;
    }
    return true;
}

enum class WorkerClientRecvResult : uint32_t {
    Message = 0u,
    Wake = 1u,
    Timer = 2u,
    Disconnected = 3u,
};

// Keeps a partially received IPC message alive across wallpaper-prep wakeups. The overlapped
// read remains pending while the render thread applies completed preps, so no bytes are lost.
struct WorkerClientMessageReader {
    enum class Stage : uint32_t { Header = 0u, Payload = 1u, Done = 2u };
    roundly::RoundlyIpcHeader header{};
    std::vector<uint8_t> payload;
    Stage stage = Stage::Header;
    uint32_t total = 0u;
    OVERLAPPED ov{};
    bool pending = false;
};

WorkerClientRecvResult ov_recv_message_wakeable(
    HANDLE hPipe,
    WorkerClientMessageReader& reader,
    HANDLE ioEvent,
    HANDLE stopEvent,
    HANDLE wakeEvent,
    ULONGLONG deadline,
    ULONGLONG timerDeadline,
    HANDLE paceTimer,
    const HANDLE* extraWakeEvents = nullptr,
    DWORD extraWakeCount = 0u,
    HANDLE nextConnectEvent = nullptr) {
    if (reader.stage == WorkerClientMessageReader::Stage::Done) reader = {};
    const auto cancelPending = [&]() noexcept {
        if (reader.pending) {
            CancelIoEx(hPipe, &reader.ov);
            DWORD bytes = 0u;
            GetOverlappedResult(hPipe, &reader.ov, &bytes, TRUE);
            reader.pending = false;
        }
    };
    const auto advance = [&reader]() {
        if (reader.stage == WorkerClientMessageReader::Stage::Header) {
            const bool allowAnyVersion = roundly::is_version_agnostic_control_msg(reader.header.type);
            if (reader.header.magic != roundly::kIpcMagic ||
                (!allowAnyVersion && reader.header.version != roundly::kProtocolVersion) ||
                reader.header.payloadSize > roundly::kMaxIpcPayloadBytes) {
                return false;
            }
            try {
                reader.payload.resize(reader.header.payloadSize);
            } catch (...) {
                return false;
            }
            reader.total = 0u;
            reader.stage = reader.payload.empty()
                ? WorkerClientMessageReader::Stage::Done
                : WorkerClientMessageReader::Stage::Payload;
        } else if (reader.stage == WorkerClientMessageReader::Stage::Payload &&
                   reader.total == reader.payload.size()) {
            reader.stage = WorkerClientMessageReader::Stage::Done;
        }
        return true;
    };

    for (;;) {
        if (reader.stage == WorkerClientMessageReader::Stage::Done) {
            return WorkerClientRecvResult::Message;
        }
        const bool headerStage = reader.stage == WorkerClientMessageReader::Stage::Header;
        const bool betweenMessages = headerStage && reader.total == 0u;
        if (deadline != 0u && GetTickCount64() >= deadline) {
            cancelPending();
            return WorkerClientRecvResult::Disconnected;
        }
        if (betweenMessages && nextConnectEvent &&
            WaitForSingleObject(nextConnectEvent, 0) == WAIT_OBJECT_0 &&
            !pipe_has_buffered_bytes(hPipe)) {
            cancelPending();
            return WorkerClientRecvResult::Disconnected;
        }
        const uint32_t targetSize = headerStage
            ? static_cast<uint32_t>(sizeof(reader.header))
            : static_cast<uint32_t>(reader.payload.size());
        if (!reader.pending) {
            if (reader.total == targetSize) {
                if (!advance()) return WorkerClientRecvResult::Disconnected;
                continue;
            }
            ResetEvent(ioEvent);
            reader.ov = {};
            reader.ov.hEvent = ioEvent;
            void* destination = headerStage
                ? static_cast<void*>(&reader.header)
                : static_cast<void*>(reader.payload.data());
            DWORD bytes = 0u;
            const BOOL ok = ReadFile(
                hPipe,
                static_cast<uint8_t*>(destination) + reader.total,
                targetSize - reader.total,
                &bytes,
                &reader.ov);
            if (ok) {
                reader.total += bytes;
                if (bytes == 0u) return WorkerClientRecvResult::Disconnected;
                if (reader.total == targetSize && !advance()) {
                    return WorkerClientRecvResult::Disconnected;
                }
                continue;
            }
            if (GetLastError() != ERROR_IO_PENDING) {
                return WorkerClientRecvResult::Disconnected;
            }
            reader.pending = true;
        }

        HANDLE waits[MAXIMUM_WAIT_OBJECTS]{};
        waits[0] = ioEvent;
        waits[1] = stopEvent;
        DWORD waitCount = 2u;
        const DWORD nextConnectIndex = waitCount;
        if (betweenMessages && nextConnectEvent) waits[waitCount++] = nextConnectEvent;
        const DWORD wakeIndex = waitCount;
        if (wakeEvent) waits[waitCount++] = wakeEvent;
        const DWORD paceIndex = waitCount;
        if (paceTimer) waits[waitCount++] = paceTimer;
        const DWORD extraStart = waitCount;
        if (extraWakeEvents && extraWakeCount > 0u) {
            for (DWORD i = 0u; i < extraWakeCount && waitCount < MAXIMUM_WAIT_OBJECTS; ++i) {
                if (extraWakeEvents[i]) {
                    waits[waitCount++] = extraWakeEvents[i];
                }
            }
        }
        const DWORD extraEnd = waitCount;
        const ULONGLONG now = GetTickCount64();
        if (deadline != 0u && now >= deadline) {
            cancelPending();
            return WorkerClientRecvResult::Disconnected;
        }
        ULONGLONG waitDeadline = deadline;
        if (timerDeadline != 0u && (waitDeadline == 0u || timerDeadline < waitDeadline)) {
            waitDeadline = timerDeadline;
        }
        const DWORD waitMs = waitDeadline <= now ? 0u :
            ((waitDeadline - now > 0xFFFFFFFFull) ? INFINITE : static_cast<DWORD>(waitDeadline - now));
        const DWORD wait = WaitForMultipleObjects(waitCount, waits, FALSE, waitMs);
        if (wait == WAIT_OBJECT_0) {
            DWORD bytes = 0u;
            const BOOL ok = GetOverlappedResult(hPipe, &reader.ov, &bytes, FALSE);
            reader.pending = false;
            if (!ok || bytes == 0u) return WorkerClientRecvResult::Disconnected;
            reader.total += bytes;
            if (reader.total == targetSize && !advance()) {
                return WorkerClientRecvResult::Disconnected;
            }
            continue;
        }
        if (wait == WAIT_OBJECT_0 + 1 || wait == WAIT_FAILED) {
            cancelPending();
            return WorkerClientRecvResult::Disconnected;
        }
        if (betweenMessages && nextConnectEvent && wait == WAIT_OBJECT_0 + nextConnectIndex) {
            cancelPending();
            return WorkerClientRecvResult::Disconnected;
        }
        if (wait == WAIT_TIMEOUT) {
            // WaitForMultipleObjects already waited for the nearest deadline. GetTickCount64
            // can remain on the same coarse tick for short 1..15 ms timeouts, so re-reading it
            // here could misclassify a normal worker timer as a client disconnect.
            if (timerDeadline != 0u && (deadline == 0u || timerDeadline <= deadline)) {
                return WorkerClientRecvResult::Timer;
            }
            cancelPending();
            return WorkerClientRecvResult::Disconnected;
        }
        if (paceTimer && wait == WAIT_OBJECT_0 + paceIndex) return WorkerClientRecvResult::Timer;
        if (wakeEvent && wait == WAIT_OBJECT_0 + wakeIndex) {
            return WorkerClientRecvResult::Wake;
        }
        if (wait >= WAIT_OBJECT_0 + extraStart && wait < WAIT_OBJECT_0 + extraEnd) {
            return WorkerClientRecvResult::Wake;
        }
        cancelPending();
        return WorkerClientRecvResult::Disconnected;
    }
}

HANDLE create_render_pipe_instance(
    const std::wstring& pipeName,
    LPSECURITY_ATTRIBUTES sa,
    bool firstInstance = false) {
    const DWORD openMode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
        (firstInstance ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0u);
    return CreateNamedPipeW(
        pipeName.c_str(),
        openMode,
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

struct PaceWaitableTimer {
    HANDLE h = nullptr;

    PaceWaitableTimer() {
        h = CreateWaitableTimerExW(
            nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!h) {
            h = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        }
    }
    ~PaceWaitableTimer() {
        if (h) {
            CloseHandle(h);
            h = nullptr;
        }
    }
    PaceWaitableTimer(const PaceWaitableTimer&) = delete;
    PaceWaitableTimer& operator=(const PaceWaitableTimer&) = delete;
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

enum class WgcFrameUpdateResult : uint32_t {
    FrameUpdated = 0,
    SkippedUnchanged = 1,
    NoFrame = 2,
    InvalidFallback = 3
};

// Optional Tier-3 per-window WGC borderless backdrop capture.
class WgcWindowBackdrop {
public:
    WgcWindowBackdrop() : m_frameEvent(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}
    ~WgcWindowBackdrop() {
        Stop();
        if (m_frameEvent) {
            CloseHandle(m_frameEvent);
            m_frameEvent = nullptr;
        }
    }

    HANDLE FrameEvent() const { return m_frameEvent; }
    bool HasPendingFrame() const { return m_frameDirty.load(std::memory_order_acquire); }
    bool IsCapturing() const { return m_session != nullptr && m_pool != nullptr && m_targetHwnd != nullptr; }
    bool IsCapturingValid() const {
        return IsCapturing() &&
               !m_itemClosed.load(std::memory_order_acquire) &&
               IsWindow(m_targetHwnd) && IsWindowVisible(m_targetHwnd) &&
               m_captureHwnd != nullptr && IsWindow(m_captureHwnd);
    }
    bool HasFrame() const { return m_hasFrame && m_copySrv != nullptr; }
    HWND TargetHwnd() const { return m_targetHwnd; }
    HWND CaptureHwnd() const { return m_captureHwnd; }

    void SetMinUpdateIntervalMs(uint32_t intervalMs) noexcept {
        if (!m_session || !m_minUpdateIntervalSupported || intervalMs == m_minUpdateIntervalMs) {
            return;
        }
        try {
            if (auto s5 = m_session.try_as<wgc::IGraphicsCaptureSession5>()) {
                s5.MinUpdateInterval(std::chrono::milliseconds(intervalMs));
                m_minUpdateIntervalMs = intervalMs;
            }
        } catch (...) {}
    }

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

    bool EnsureCapturingWindow(ID3D11Device* device, HWND targetHwnd, uint32_t initialMinUpdateIntervalMs = 33u) {
        if (!device || !targetHwnd || !IsWindow(targetHwnd) || !IsWindowVisible(targetHwnd)) {
            Stop();
            return false;
        }
        if (m_targetHwnd == targetHwnd && m_session && m_pool &&
            m_captureHwnd && IsWindow(m_captureHwnd)) {
            SetMinUpdateIntervalMs(initialMinUpdateIntervalMs);
            return true;
        }

        Stop();
        if (!RequestBorderlessAccess()) {
            if (!m_loggedBorderlessDenied) {
                m_loggedBorderlessDenied = true;
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Warn,
                    "render",
                    "[WGC] Borderless capture access denied; skipping WGC to avoid yellow capture border");
            }
            return false;
        }

        try {
            // P0-F1: enable D3D11 multithread protection BEFORE creating a free-threaded WGC pool.
            enable_d3d11_multithread_protection(device);

            auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
            wgc::GraphicsCaptureItem item{ nullptr };
            HWND captureHwnd = targetHwnd;
            HRESULT hr = interop->CreateForWindow(
                captureHwnd, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item));
            if (FAILED(hr) || !item) {
                // WS_CHILD live wallpaper engines cannot be captured directly by WGC;
                // fall back to their root Progman/WorkerW host window.
                HWND rootHwnd = GetAncestor(targetHwnd, GA_ROOT);
                if (rootHwnd && rootHwnd != targetHwnd && IsWindow(rootHwnd)) {
                    captureHwnd = rootHwnd;
                    item = nullptr;
                    hr = interop->CreateForWindow(
                        captureHwnd, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item));
                }
            }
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

            // GA-13: prefer 1 frame buffer to halve WGC working-set footprint; fall back to 2 on failure.
            m_poolBufferCount = 1;
            try {
                m_pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
                    rtDev, wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 1, size);
            } catch (...) {
                m_pool = nullptr;
            }
            if (!m_pool) {
                m_poolBufferCount = 2;
                m_pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
                    rtDev, wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, size);
            }
            if (!m_pool) {
                return false;
            }

            m_frameArrivedRevoker = m_pool.FrameArrived(
                winrt::auto_revoke,
                [this](const wgc::Direct3D11CaptureFramePool&, const winrt::Windows::Foundation::IInspectable&) {
                    m_frameDirty.store(true, std::memory_order_release);
                    if (m_frameEvent) {
                        SetEvent(m_frameEvent);
                    }
                });
            m_itemClosed.store(false, std::memory_order_release);
            m_itemClosedRevoker = item.Closed(
                winrt::auto_revoke,
                [this](const wgc::GraphicsCaptureItem&, const winrt::Windows::Foundation::IInspectable&) {
                    m_itemClosed.store(true, std::memory_order_release);
                    if (m_frameEvent) {
                        SetEvent(m_frameEvent);
                    }
                });
            m_session = m_pool.CreateCaptureSession(item);
            bool borderlessDisabled = false;
            try {
                m_session.IsBorderRequired(false);
                borderlessDisabled = true;
            } catch (...) {
                borderlessDisabled = false;
            }
            if (!m_borderlessGranted || !borderlessDisabled) {
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Warn,
                    "render",
                    "[WGC] Borderless capture unavailable; aborting WGC to avoid yellow capture border");
                Stop();
                return false;
            }
            try {
                m_session.IsCursorCaptureEnabled(false);
            } catch (...) {}

            // GA-13: Win11 24H2 hardware throttling (MinUpdateInterval + DirtyRegionMode::ReportOnly).
            m_dirtyRegionSupported = false;
            m_minUpdateIntervalSupported = false;
            m_minUpdateIntervalMs = 0u;
            try {
                if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                        L"Windows.Graphics.Capture.GraphicsCaptureSession", L"DirtyRegionMode")) {
                    if (auto s4 = m_session.try_as<wgc::IGraphicsCaptureSession4>()) {
                        s4.DirtyRegionMode(wgc::GraphicsCaptureDirtyRegionMode::ReportOnly);
                        m_dirtyRegionSupported = true;
                    }
                }
            } catch (...) {
                m_dirtyRegionSupported = false;
            }
            try {
                if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                        L"Windows.Graphics.Capture.GraphicsCaptureSession", L"MinUpdateInterval")) {
                    if (auto s5 = m_session.try_as<wgc::IGraphicsCaptureSession5>()) {
                        s5.MinUpdateInterval(std::chrono::milliseconds(initialMinUpdateIntervalMs));
                        m_minUpdateIntervalSupported = true;
                        m_minUpdateIntervalMs = initialMinUpdateIntervalMs;
                    }
                }
            } catch (...) {
                m_minUpdateIntervalSupported = false;
            }

            m_targetHwnd = targetHwnd;
            m_captureHwnd = captureHwnd;
            m_rtDev = rtDev;
            m_poolSize = size;
            m_lastContentSize = size;
            m_hasCachedWndRect = false;
            m_wndRectTickMs = 0u;
            m_mipsValid = false;
            m_loggedUnsupportedFormat = false;
            m_hasFrame = false;
            m_item = item;
            m_frameDirty.store(true, std::memory_order_release);
            m_session.StartCapture();

            char msg[256]{};
            std::snprintf(
                msg,
                sizeof(msg),
                "[WGC] Capture started target=0x%llX capture=0x%llX size=%dx%d buffers=%d borderless=%d minIntMs=%u dirtyMode=%d",
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(m_targetHwnd)),
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(m_captureHwnd)),
                size.Width,
                size.Height,
                m_poolBufferCount,
                (borderlessDisabled || m_borderlessGranted) ? 1 : 0,
                m_minUpdateIntervalSupported ? m_minUpdateIntervalMs : 0u,
                m_dirtyRegionSupported ? 1 : 0);
            roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", msg);
            return true;
        } catch (...) {
            Stop();
            return false;
        }
    }

    WgcFrameUpdateResult TryUpdateLatestFrame(
        ID3D11Device* device,
        ID3D11DeviceContext* ctx,
        const RECT& stripScreenRect,
        bool needBlurMips,
        winrt::com_ptr<ID3D11ShaderResourceView>& outSrv,
        winrt::com_ptr<ID3D11ShaderResourceView>& outBlurSrv,
        roundly::render::UvRect& outUvRect) {
        if (!device || !ctx || !m_pool || !m_targetHwnd || !m_captureHwnd ||
            !IsWindow(m_targetHwnd) || !IsWindowVisible(m_targetHwnd) || !IsWindow(m_captureHwnd)) {
            Stop();
            return WgcFrameUpdateResult::InvalidFallback;
        }

        const auto refreshWndRect = [&](ULONGLONG nowMs, bool force) -> bool {
            if (!force && m_hasCachedWndRect && nowMs >= m_wndRectTickMs && (nowMs - m_wndRectTickMs) < 250ULL) {
                return true;
            }
            RECT wr{};
            if (FAILED(DwmGetWindowAttribute(m_captureHwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
                if (!GetWindowRect(m_captureHwnd, &wr)) {
                    return false;
                }
            }
            m_cachedWndRect = wr;
            m_hasCachedWndRect = true;
            m_wndRectTickMs = nowMs;
            return true;
        };

        const ULONGLONG nowMs = GetTickCount64();
        if (!refreshWndRect(nowMs, false)) {
            Stop();
            return WgcFrameUpdateResult::InvalidFallback;
        }

        try {
            // Clear dirty flag BEFORE draining so any FrameArrived racing concurrently
            // re-arms m_frameDirty=true and SetEvent(m_frameEvent) without losing a wakeup.
            m_frameDirty.store(false, std::memory_order_release);
            wgc::Direct3D11CaptureFrame latest{ nullptr };
            while (auto next = m_pool.TryGetNextFrame()) {
                latest = next;
            }
            if (latest) {
                const auto contentSize = latest.ContentSize();
                const bool contentSizeChanged =
                    contentSize.Width > 0 && contentSize.Height > 0 &&
                    (contentSize.Width != m_lastContentSize.Width || contentSize.Height != m_lastContentSize.Height);
                if (contentSizeChanged) {
                    m_lastContentSize = contentSize;
                    if (!refreshWndRect(nowMs, true)) {
                        latest = nullptr;
                        Stop();
                        return WgcFrameUpdateResult::InvalidFallback;
                    }
                }

                // P0-F2: verify stripScreenRect intersects wndRect BEFORE CopySubresourceRegion.
                RECT stripInter{};
                if (!IntersectRect(&stripInter, &stripScreenRect, &m_cachedWndRect)) {
                    latest = nullptr;
                    Stop();
                    return WgcFrameUpdateResult::InvalidFallback;
                }

                const float wndW = static_cast<float>(std::max<LONG>(1, m_cachedWndRect.right - m_cachedWndRect.left));
                const float wndH = static_cast<float>(std::max<LONG>(1, m_cachedWndRect.bottom - m_cachedWndRect.top));

                const bool needRecreate =
                    contentSize.Width > 0 && contentSize.Height > 0 &&
                    (contentSize.Width != m_poolSize.Width || contentSize.Height != m_poolSize.Height) &&
                    m_rtDev != nullptr;
                auto surface = latest.Surface();
                auto access = surface.as<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
                winrt::com_ptr<ID3D11Texture2D> frameTex;
                if (SUCCEEDED(access->GetInterface(IID_PPV_ARGS(frameTex.put()))) && frameTex) {
                    D3D11_TEXTURE2D_DESC fdesc{};
                    frameTex->GetDesc(&fdesc);

                    // DX-01: reject non-BGRA8/BGRX8 formats (e.g. R16G16B16A16_FLOAT HDR) cleanly.
                    if (!roundly::render::IsSupportedWgcBackdropFormat(fdesc.Format)) {
                        if (!m_loggedUnsupportedFormat) {
                            m_loggedUnsupportedFormat = true;
                            char fmtMsg[160]{};
                            std::snprintf(
                                fmtMsg,
                                sizeof(fmtMsg),
                                "[WGC] Unsupported capture texture format=%u (HDR/non-BGRA8); falling back to static backdrop",
                                static_cast<unsigned>(fdesc.Format));
                            roundly::log::global_logger().log(roundly::log::LogLevel::Warn, "render", fmtMsg);
                        }
                        latest = nullptr;
                        Stop();
                        return WgcFrameUpdateResult::InvalidFallback;
                    }

                    const UINT logicalW = (contentSize.Width > 0)
                        ? static_cast<UINT>(contentSize.Width)
                        : fdesc.Width;
                    const UINT logicalH = (contentSize.Height > 0)
                        ? static_cast<UINT>(contentSize.Height)
                        : fdesc.Height;
                    const UINT clampW = std::min<UINT>(fdesc.Width, logicalW);
                    const UINT clampH = std::min<UINT>(fdesc.Height, logicalH);
                    if (logicalW == 0u || logicalH == 0u || clampW == 0u || clampH == 0u) {
                        return WgcFrameUpdateResult::NoFrame;
                    }

                    // Crop WGC frame to a padded taskbar strip (+64 px margin) before GenerateMips:
                    // cuts VRAM and GPU mipmap bandwidth ~10-20x on 2880x1800 / 4K displays while
                    // preserving full blur/refraction neighborhood around the taskbar.
                    constexpr LONG kWgcStripPadPx = 64;
                    const float scaleX = static_cast<float>(logicalW) / wndW;
                    const float scaleY = static_cast<float>(logicalH) / wndH;
                    const LONG stripTexL = static_cast<LONG>(std::floor((stripScreenRect.left - m_cachedWndRect.left) * scaleX));
                    const LONG stripTexT = static_cast<LONG>(std::floor((stripScreenRect.top - m_cachedWndRect.top) * scaleY));
                    const LONG stripTexR = static_cast<LONG>(std::ceil((stripScreenRect.right - m_cachedWndRect.left) * scaleX));
                    const LONG stripTexB = static_cast<LONG>(std::ceil((stripScreenRect.bottom - m_cachedWndRect.top) * scaleY));

                    const UINT boxLeft = static_cast<UINT>(std::clamp<LONG>(
                        stripTexL - kWgcStripPadPx, 0, static_cast<LONG>(clampW) - 1));
                    const UINT boxTop = static_cast<UINT>(std::clamp<LONG>(
                        stripTexT - kWgcStripPadPx, 0, static_cast<LONG>(clampH) - 1));
                    const UINT boxRight = static_cast<UINT>(std::clamp<LONG>(
                        stripTexR + kWgcStripPadPx, static_cast<LONG>(boxLeft) + 1, static_cast<LONG>(clampW)));
                    const UINT boxBottom = static_cast<UINT>(std::clamp<LONG>(
                        stripTexB + kWgcStripPadPx, static_cast<LONG>(boxTop) + 1, static_cast<LONG>(clampH)));
                    const UINT boxW = std::max<UINT>(1u, boxRight - boxLeft);
                    const UINT boxH = std::max<UINT>(1u, boxBottom - boxTop);

                    // GA-13: Inspect Win11 24H2 DirtyRegions() when available. Only trust DirtyRegions()
                    // for direct top-level captures (m_captureHwnd == m_targetHwnd): when capturing
                    // Progman/WorkerW for a child DirectComposition/SwapChain wallpaper host (e.g. Rastra,
                    // Wallpaper Engine), DWM can omit child swapchain dirty rects from the parent host.
                    if (m_dirtyRegionSupported && m_captureHwnd == m_targetHwnd &&
                        m_hasFrame && m_copyTex && m_copySrv &&
                        !needRecreate &&
                        m_copyW == boxW && m_copyH == boxH &&
                        m_copyBoxLeft == boxLeft && m_copyBoxTop == boxTop &&
                        m_copyFrameW == logicalW && m_copyFrameH == logicalH) {
                        bool stripTouched = true;
                        try {
                            if (auto frame2 = latest.try_as<wgc::IDirect3D11CaptureFrame2>()) {
                                auto dirtyRegions = frame2.DirtyRegions();
                                if (dirtyRegions) {
                                    const uint32_t regionCount = dirtyRegions.Size();
                                    if (regionCount > 0u) {
                                        std::vector<roundly::render::WgcDirtyRect> rects;
                                        rects.reserve(regionCount);
                                        for (uint32_t i = 0u; i < regionCount; ++i) {
                                            const auto dr = dirtyRegions.GetAt(i);
                                            rects.push_back(roundly::render::WgcDirtyRect{ dr.X, dr.Y, dr.Width, dr.Height });
                                        }
                                        stripTouched = roundly::render::WgcDirtyRegionsIntersectBox(
                                            rects.data(), rects.size(), boxLeft, boxTop, boxRight, boxBottom);
                                    }
                                }
                            }
                        } catch (...) {
                            stripTouched = true;
                        }

                        if (!stripTouched) {
                            latest = nullptr;
                            if (needBlurMips && !m_mipsValid && m_canGenMips) {
                                ctx->GenerateMips(m_copySrv.get());
                                m_mipsValid = true;
                                const float invBoxW = 1.0f / static_cast<float>(m_copyW);
                                const float invBoxH = 1.0f / static_cast<float>(m_copyH);
                                outUvRect.u0 = (static_cast<float>(stripScreenRect.left - m_cachedWndRect.left) * scaleX - static_cast<float>(m_copyBoxLeft)) * invBoxW;
                                outUvRect.v0 = (static_cast<float>(stripScreenRect.top - m_cachedWndRect.top) * scaleY - static_cast<float>(m_copyBoxTop)) * invBoxH;
                                outUvRect.u1 = (static_cast<float>(stripScreenRect.right - m_cachedWndRect.left) * scaleX - static_cast<float>(m_copyBoxLeft)) * invBoxW;
                                outUvRect.v1 = (static_cast<float>(stripScreenRect.bottom - m_cachedWndRect.top) * scaleY - static_cast<float>(m_copyBoxTop)) * invBoxH;
                                outSrv = m_copySrv;
                                outBlurSrv = m_blurSrv;
                                return WgcFrameUpdateResult::FrameUpdated;
                            }
                            return WgcFrameUpdateResult::SkippedUnchanged;
                        }
                    }

                    if (!m_copyTex || m_copyW != boxW || m_copyH != boxH) {
                        UINT fmtSupport = 0u;
                        const bool canGenMips =
                            SUCCEEDED(device->CheckFormatSupport(DXGI_FORMAT_B8G8R8A8_UNORM, &fmtSupport)) &&
                            ((fmtSupport & D3D11_FORMAT_SUPPORT_MIP_AUTOGEN) != 0u) &&
                            ((fmtSupport & D3D11_FORMAT_SUPPORT_RENDER_TARGET) != 0u);

                        D3D11_TEXTURE2D_DESC td{};
                        td.Width = boxW;
                        td.Height = boxH;
                        td.MipLevels = canGenMips ? 0u : 1u;
                        td.ArraySize = 1;
                        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                        td.SampleDesc.Count = 1;
                        td.Usage = D3D11_USAGE_DEFAULT;
                        td.BindFlags = canGenMips
                            ? (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET)
                            : D3D11_BIND_SHADER_RESOURCE;
                        td.MiscFlags = canGenMips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0u;

                        m_blurSrv = nullptr;
                        m_copySrv = nullptr;
                        m_copyTex = nullptr;
                        m_canGenMips = false;
                        m_mipsValid = false;
                        if (SUCCEEDED(device->CreateTexture2D(&td, nullptr, m_copyTex.put())) && m_copyTex) {
                            D3D11_TEXTURE2D_DESC actualDesc{};
                            m_copyTex->GetDesc(&actualDesc);

                            D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
                            srvDesc.Format = actualDesc.Format;
                            srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                            srvDesc.Texture2D.MostDetailedMip = 0u;
                            srvDesc.Texture2D.MipLevels = actualDesc.MipLevels;
                            if (SUCCEEDED(device->CreateShaderResourceView(m_copyTex.get(), &srvDesc, m_copySrv.put()))) {
                                m_copyW = boxW;
                                m_copyH = boxH;
                                m_canGenMips = canGenMips && actualDesc.MipLevels > 1u;
                                // Hardware mip pyramid view starting at mip 1 (2x..32x downsampled),
                                // matching WallpaperBaker's half-res 5-level blur pyramid for crisp
                                // Liquid Glass, Acrylic, Blur, and Mica refraction with zero CPU readback.
                                if (m_canGenMips && actualDesc.MipLevels >= 2u) {
                                    D3D11_SHADER_RESOURCE_VIEW_DESC blurDesc{};
                                    blurDesc.Format = actualDesc.Format;
                                    blurDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                                    blurDesc.Texture2D.MostDetailedMip = 1u;
                                    blurDesc.Texture2D.MipLevels = actualDesc.MipLevels - 1u;
                                    device->CreateShaderResourceView(m_copyTex.get(), &blurDesc, m_blurSrv.put());
                                }
                            }
                        }
                    }

                    if (m_copyTex && m_copySrv) {
                        D3D11_BOX srcBox{};
                        srcBox.left = boxLeft;
                        srcBox.top = boxTop;
                        srcBox.front = 0u;
                        srcBox.right = boxRight;
                        srcBox.bottom = boxBottom;
                        srcBox.back = 1u;
                        ctx->CopySubresourceRegion(m_copyTex.get(), 0u, 0u, 0u, 0u, frameTex.get(), 0u, &srcBox);
                        if (needBlurMips && m_canGenMips) {
                            ctx->GenerateMips(m_copySrv.get());
                            m_mipsValid = true;
                        } else {
                            m_mipsValid = false;
                        }
                        m_copyFrameW = logicalW;
                        m_copyFrameH = logicalH;
                        m_copyBoxLeft = boxLeft;
                        m_copyBoxTop = boxTop;
                        m_hasFrame = true;
                    }
                }
                // Recreate pool AFTER copying and releasing the active frame (Win32CaptureSample order).
                latest = nullptr;
                if (needRecreate) {
                    try {
                        m_pool.Recreate(
                            m_rtDev,
                            wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                            m_poolBufferCount,
                            contentSize);
                    } catch (...) {
                        if (m_poolBufferCount != 2) {
                            m_poolBufferCount = 2;
                            m_pool.Recreate(
                                m_rtDev,
                                wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                                2,
                                contentSize);
                        } else {
                            throw;
                        }
                    }
                    m_poolSize = contentSize;
                }
            }
        } catch (...) {
            return WgcFrameUpdateResult::NoFrame;
        }

        if (!m_hasFrame || !m_copySrv || m_copyW == 0 || m_copyH == 0 ||
            m_copyFrameW == 0 || m_copyFrameH == 0) {
            return WgcFrameUpdateResult::NoFrame;
        }

        // Verify intersection even when reusing the last frame (e.g. window moved off-monitor).
        RECT stripInter{};
        if (!IntersectRect(&stripInter, &stripScreenRect, &m_cachedWndRect)) {
            Stop();
            return WgcFrameUpdateResult::InvalidFallback;
        }

        if (needBlurMips && !m_mipsValid && m_canGenMips && m_copySrv) {
            ctx->GenerateMips(m_copySrv.get());
            m_mipsValid = true;
        }

        const float wndW = static_cast<float>(std::max<LONG>(1, m_cachedWndRect.right - m_cachedWndRect.left));
        const float wndH = static_cast<float>(std::max<LONG>(1, m_cachedWndRect.bottom - m_cachedWndRect.top));
        const float scaleX = static_cast<float>(m_copyFrameW) / wndW;
        const float scaleY = static_cast<float>(m_copyFrameH) / wndH;
        const float stripTexL = static_cast<float>(stripScreenRect.left - m_cachedWndRect.left) * scaleX;
        const float stripTexT = static_cast<float>(stripScreenRect.top - m_cachedWndRect.top) * scaleY;
        const float stripTexR = static_cast<float>(stripScreenRect.right - m_cachedWndRect.left) * scaleX;
        const float stripTexB = static_cast<float>(stripScreenRect.bottom - m_cachedWndRect.top) * scaleY;
        const float invBoxW = 1.0f / static_cast<float>(m_copyW);
        const float invBoxH = 1.0f / static_cast<float>(m_copyH);

        outUvRect.u0 = (stripTexL - static_cast<float>(m_copyBoxLeft)) * invBoxW;
        outUvRect.v0 = (stripTexT - static_cast<float>(m_copyBoxTop)) * invBoxH;
        outUvRect.u1 = (stripTexR - static_cast<float>(m_copyBoxLeft)) * invBoxW;
        outUvRect.v1 = (stripTexB - static_cast<float>(m_copyBoxTop)) * invBoxH;
        outSrv = m_copySrv;
        outBlurSrv = (needBlurMips && m_mipsValid) ? m_blurSrv : nullptr;
        return WgcFrameUpdateResult::FrameUpdated;
    }

    void Stop() {
        m_frameArrivedRevoker.revoke();
        m_itemClosedRevoker.revoke();
        m_itemClosed.store(false, std::memory_order_release);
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
        m_rtDev = nullptr;
        m_poolSize = {};
        m_lastContentSize = {};
        m_poolBufferCount = 1;
        m_dirtyRegionSupported = false;
        m_minUpdateIntervalSupported = false;
        m_minUpdateIntervalMs = 0u;
        m_cachedWndRect = {};
        m_hasCachedWndRect = false;
        m_wndRectTickMs = 0u;
        m_blurSrv = nullptr;
        m_copySrv = nullptr;
        m_copyTex = nullptr;
        m_copyW = 0;
        m_copyH = 0;
        m_copyFrameW = 0;
        m_copyFrameH = 0;
        m_copyBoxLeft = 0;
        m_copyBoxTop = 0;
        m_canGenMips = false;
        m_mipsValid = false;
        m_hasFrame = false;
        m_targetHwnd = nullptr;
        m_captureHwnd = nullptr;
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
    bool m_loggedBorderlessDenied = false;
    bool m_loggedUnsupportedFormat = false;
    bool m_dirtyRegionSupported = false;
    bool m_minUpdateIntervalSupported = false;
    uint32_t m_minUpdateIntervalMs = 0u;
    int32_t m_poolBufferCount = 1;
    HWND m_targetHwnd = nullptr;
    HWND m_captureHwnd = nullptr;
    wgc::GraphicsCaptureItem m_item{ nullptr };
    wgc::GraphicsCaptureItem::Closed_revoker m_itemClosedRevoker;
    wgdx11::IDirect3DDevice m_rtDev{ nullptr };
    winrt::Windows::Graphics::SizeInt32 m_poolSize{};
    winrt::Windows::Graphics::SizeInt32 m_lastContentSize{};
    RECT m_cachedWndRect{};
    bool m_hasCachedWndRect = false;
    ULONGLONG m_wndRectTickMs = 0u;
    wgc::Direct3D11CaptureFramePool m_pool{ nullptr };
    wgc::Direct3D11CaptureFramePool::FrameArrived_revoker m_frameArrivedRevoker;
    wgc::GraphicsCaptureSession m_session{ nullptr };
    HANDLE m_frameEvent = nullptr;
    std::atomic<bool> m_frameDirty{ false };
    std::atomic<bool> m_itemClosed{ false };
    winrt::com_ptr<ID3D11Texture2D> m_copyTex;
    winrt::com_ptr<ID3D11ShaderResourceView> m_copySrv;
    winrt::com_ptr<ID3D11ShaderResourceView> m_blurSrv;
    uint32_t m_copyW = 0;
    uint32_t m_copyH = 0;
    uint32_t m_copyFrameW = 0;
    uint32_t m_copyFrameH = 0;
    uint32_t m_copyBoxLeft = 0;
    uint32_t m_copyBoxTop = 0;
    bool m_canGenMips = false;
    bool m_mipsValid = false;
    bool m_hasFrame = false;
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
    bool surfaceTransferredOnce = false;
    ULONG lastTransferClientPid = 0;
    bool prepPending = false;
    bool idleReleased = false;
    bool hasWallpaperSourceKnown = false;
    bool hasStaticWallpaperSource = false;

    roundly::RenderTier effectiveTier = roundly::RenderTier::T2_BakedExact;
    uint64_t wallpaperGeneration = 1;
    roundly::WallpaperAnalysis analysis{};
    bool hasAppearance = false;
    roundly::RoundlyMonitorAppearancePayload appearance{};

    // 300 ms atomic crossfade state anchored when both textures are ready on this display.
    bool crossfading = false;
    uint64_t crossfadeStartQpc = 0u;
    uint64_t crossfadeDurationQpc = 0u;
    roundly::render::BakedWallpaper prevWallpaper{};

    roundly::SceneSnapshot scene;
    roundly::MotionPointerMailbox pendingPointer;
    roundly::RoundlyMotionPlanHeader latestPlan{};
    bool motionFailedSent = false;

    roundly::WorkerPointerState pointerState;
    roundly::WorkerGlintOwner glintOwner;
    bool appliedExternalGlint = true;
    roundly::WorkerSurfaceLifecycle surfaceLifecycle;
    roundly::WorkerPresentedSurfaceTracker presentedTracker;
    roundly::WorkerStyleTransition styleTransition;
    roundly::GlassMaterialParams currentMaterial{};
    roundly::WorkerDeadlineSet deadlines;
    uint32_t dirtyFlags = 0u;
    uint32_t refreshHz = 60u;
    uint64_t lastPresentQpc = 0u;
    bool hasPresented = false;
    // P0-F2: independent WGC capture clock so 120Hz motion/hover never starves 30/60Hz WGC updates.
    uint64_t lastWgcCaptureQpc = 0u;
    bool hasWgcCapture = false;
    uint64_t wgcGateQpc = 0u;
    bool liveWallpaperDetected = false;
    // GA-13: cache uploaded geometry & visual state hash to skip redundant SetLayoutFrameWithStates calls.
    uint64_t lastUploadedSceneRevision = 0u;
    uint64_t lastUploadedLayoutSignature = 0u;
    uint64_t lastVisualStatesHash = 0u;
    bool hasUploadedShapes = false;
    WorkerFrameSource frameSource = WorkerFrameSource::None;
    uint64_t frameSourceGeneration = 0u;
    bool hasFrameSource = false;
    bool frameSourceHasLiveBackdrop = false;
    bool hasSettledSource = false;
    WorkerFrameSource settledSource = WorkerFrameSource::None;
};

// Serialized CPU wallpaper preparation worker: one active WIC decode, latest pending request per
// monitor key, generation/topology validation on completion. GPU upload stays on the render thread.
class WallpaperPrepScheduler {
public:
    WallpaperPrepScheduler() {
        m_completionEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    ~WallpaperPrepScheduler() { Stop(); }
    WallpaperPrepScheduler(const WallpaperPrepScheduler&) = delete;
    WallpaperPrepScheduler& operator=(const WallpaperPrepScheduler&) = delete;

    bool Start() {
        if (m_thread.joinable()) return true;
        if (!m_completionEvent) return false;
        m_stop.store(false, std::memory_order_release);
        m_thread = std::thread([this] { ThreadMain(); });
        return m_thread.joinable();
    }

    void Stop() {
        m_stop.store(true, std::memory_order_release);
        m_queue.CancelAll();
        {
            std::lock_guard<std::mutex> lock(m_waitMutex);
        }
        m_waitCv.notify_all();
        if (m_thread.joinable()) {
            m_thread.join();
        }
        if (m_completionEvent) {
            CloseHandle(m_completionEvent);
            m_completionEvent = nullptr;
        }
    }

    void Request(const roundly::render::WallpaperJobSnapshot& job) {
        m_queue.Request(job);
        {
            std::lock_guard<std::mutex> lock(m_waitMutex);
        }
        m_waitCv.notify_one();
    }

    bool TakeReady(
        uint32_t monitorKey,
        roundly::render::WallpaperJobSnapshot& outJob,
        HRESULT& outHr,
        roundly::render::CpuBakedBackdrop& outCpu) {
        return m_queue.TakeReady(monitorKey, outJob, outHr, outCpu);
    }

    void CancelAll() { m_queue.CancelAll(); }
    void CancelMonitor(uint32_t monitorKey) { m_queue.CancelMonitor(monitorKey); }
    void InvalidateTopology(uint64_t epoch) { m_queue.InvalidateTopology(epoch); }
    bool HasActive() const { return m_queue.HasActive(); }
    bool HasPending() const { return m_queue.HasPending(); }
    size_t ReadyCount() const { return m_queue.ReadyCount(); }
    HANDLE CompletionEvent() const { return m_completionEvent; }

private:
    void ThreadMain() {
        for (;;) {
            roundly::render::WallpaperJobSnapshot job{};
            {
                std::unique_lock<std::mutex> lock(m_waitMutex);
                m_waitCv.wait(lock, [this] {
                    return m_stop.load(std::memory_order_acquire) || m_queue.HasPending();
                });
            }
            if (!m_queue.PopNext(job)) {
                if (m_stop.load(std::memory_order_acquire)) {
                    break;
                }
                continue;
            }
            if (m_stop.load(std::memory_order_acquire)) {
                m_queue.CancelAll();
                break;
            }
            roundly::render::CpuBakedBackdrop cpu{};
            HRESULT hr = E_ABORT;
            if (!job.filePath.empty()) {
                hr = roundly::render::WallpaperBaker::DecodeStripFromImageFileCpu(
                    job.filePath,
                    job.position,
                    job.bgColor,
                    job.monitorRect,
                    job.edge,
                    job.taskbarWidthPx,
                    job.taskbarHeightPx,
                    job.blurMarginPx,
                    cpu,
                    m_queue.ActiveCancelFlag(),
                    job.lightweight,
                    job.artificialDelayMs,
                    job.hasVirtualScreenRect ? &job.virtualScreenRect : nullptr);
            } else {
                hr = E_INVALIDARG;
            }
            const bool accepted = m_queue.Complete(job, hr, std::move(cpu));
            if (accepted && m_completionEvent) {
                SetEvent(m_completionEvent);
            }
        }
    }

    roundly::render::WallpaperPrepQueue m_queue;
    std::thread m_thread;
    std::mutex m_waitMutex;
    std::condition_variable m_waitCv;
    std::atomic<bool> m_stop{ false };
    HANDLE m_completionEvent = nullptr;
};

uint64_t worker_qpc_frequency() noexcept {
    static const uint64_t freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return (f.QuadPart > 0) ? static_cast<uint64_t>(f.QuadPart) : 10000000ull;
    }();
    return freq;
}

uint64_t worker_qpc_now() noexcept {
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<uint64_t>(c.QuadPart);
}

double worker_qpc_ms() noexcept {
    static const double freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return (f.QuadPart > 0) ? static_cast<double>(f.QuadPart) : 1.0;
    }();
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * 1000.0 / freq;
}

uint32_t query_display_refresh_hz(const RECT& monitorRect) noexcept {
    DISPLAY_DEVICEW device{};
    device.cb = sizeof(device);
    for (DWORD index = 0u; EnumDisplayDevicesW(nullptr, index, &device, 0); ++index) {
        if ((device.StateFlags & DISPLAY_DEVICE_ACTIVE) == 0u) continue;
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        if (!EnumDisplaySettingsW(device.DeviceName, ENUM_CURRENT_SETTINGS, &mode)) continue;
        const RECT candidate{
            mode.dmPosition.x,
            mode.dmPosition.y,
            mode.dmPosition.x + static_cast<LONG>(mode.dmPelsWidth),
            mode.dmPosition.y + static_cast<LONG>(mode.dmPelsHeight)
        };
        RECT intersection{};
        if (candidate.right <= candidate.left || candidate.bottom <= candidate.top) continue;
        if (!IntersectRect(&intersection, &candidate, &monitorRect)) continue;
        if (mode.dmDisplayFrequency >= 30u && mode.dmDisplayFrequency <= 360u) {
            return mode.dmDisplayFrequency;
        }
    }
    return 60u;
}

uint64_t next_worker_epoch_u64(uint64_t minFloor = 0ull) noexcept {
    static std::atomic<uint64_t> s_lastEpoch{ 0ull };
    // Use OS-wide hardware monotonic QPC instead of wall-clock FILETIME so NTP or manual
    // clock backward steps across worker restarts can never produce a smaller workerEpoch.
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    const uint64_t rawQpc = (qpc.QuadPart > 0) ? static_cast<uint64_t>(qpc.QuadPart) : 1ull;
    const uint32_t pid = GetCurrentProcessId();
    // Mix PID only into the lowest 3 sub-microsecond bits (< 0.8 us at 10 MHz, far below
    // CreateProcessW latency) and enforce both caller floor and in-process CAS monotonicity.
    const uint64_t pidTag = static_cast<uint64_t>((pid ^ (pid >> 8) ^ (pid >> 16)) & 0x7u);
    uint64_t candidate = (rawQpc & ~0x7ull) | pidTag;
    if (candidate <= minFloor) {
        candidate = (minFloor == std::numeric_limits<uint64_t>::max()) ? minFloor : (minFloor + 1ull);
    }
    if (candidate == 0ull) {
        candidate = 1ull;
    }
    uint64_t prev = s_lastEpoch.load(std::memory_order_relaxed);
    for (;;) {
        const uint64_t next = (candidate > prev) ? candidate : (prev + 1ull);
        if (s_lastEpoch.compare_exchange_weak(
                prev, next, std::memory_order_acq_rel, std::memory_order_relaxed)) {
            return next;
        }
    }
}

class DaemonNotifier {
public:
    DaemonNotifier() = default;
    ~DaemonNotifier() { Stop(); }

    void Start(bool enabled, const std::wstring& daemonPipeName = roundly::kDaemonPipeName) {
        Stop();
        m_pipeName = daemonPipeName.empty() ? std::wstring(roundly::kDaemonPipeName) : daemonPipeName;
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
        if (!m_thread.Start([this] { RunLoop(); })) {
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
        // Guarantee RunLoop finished before releasing owner/events (no timeout drop).
        m_thread.Join();
        m_stopEvent.reset();
        m_wakeEvent.reset();
        std::lock_guard<std::mutex> lock(m_mutex);
        m_queue.clear();
        m_surfaceQueue.clear();
        m_enabled = false;
    }

    void EnqueueSurfaceState(const roundly::RoundlySurfaceStatePayload& state) {
        if (!m_enabled || m_stopRequested.load(std::memory_order_acquire)) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (auto& existing : m_surfaceQueue) {
                if (existing.monitorKey == state.monitorKey &&
                    existing.transitionId == state.transitionId &&
                    existing.state == state.state) {
                    existing = state;
                    SetEvent(m_wakeEvent.h);
                    return;
                }
            }
            if (m_surfaceQueue.size() >= 64u) {
                m_surfaceQueue.pop_front();
            }
            m_surfaceQueue.push_back(state);
        }
        if (m_wakeEvent.valid()) {
            SetEvent(m_wakeEvent.h);
        }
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
            std::deque<roundly::RoundlySurfaceStatePayload> surfaceBatch;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                batch.swap(m_queue);
                surfaceBatch.swap(m_surfaceQueue);
            }
            for (const auto& evt : batch) {
                if (m_stopRequested.load(std::memory_order_acquire)) {
                    break;
                }
                SendOneEvent(evt, ioEvent.h);
            }
            for (const auto& st : surfaceBatch) {
                if (m_stopRequested.load(std::memory_order_acquire)) {
                    break;
                }
                SendSurfaceState(st, ioEvent.h);
            }
        }
    }

    ScopedHandle ConnectDaemonPipe() {
        for (int attempt = 0; attempt < 5 && !m_stopRequested.load(std::memory_order_acquire); ++attempt) {
            if (WaitNamedPipeW(m_pipeName.c_str(), 100u)) {
                ScopedHandle pipe(CreateFileW(
                    m_pipeName.c_str(),
                    GENERIC_READ | GENERIC_WRITE,
                    0,
                    nullptr,
                    OPEN_EXISTING,
                    roundly::kIpcClientCreateFileFlags,
                    nullptr));
                if (pipe.valid()) return pipe;
            }
            Sleep(10);
        }
        return {};
    }

    void SendSurfaceState(const roundly::RoundlySurfaceStatePayload& state, HANDLE ioEvent) {
        ScopedHandle pipe = ConnectDaemonPipe();
        if (!pipe.valid()) {
            return;
        }
        DWORD mode = PIPE_READMODE_BYTE;
        SetNamedPipeHandleState(pipe.h, &mode, nullptr, nullptr);
        if (!ov_send_message(
                pipe.h,
                roundly::RoundlyIpcMsgType::SurfaceState,
                &state,
                static_cast<uint32_t>(sizeof(state)),
                ioEvent,
                m_stopEvent.h)) {
            return;
        }
        roundly::RoundlyIpcHeader ackHdr{};
        std::vector<uint8_t> ackPayload;
        ov_recv_message(pipe.h, ackHdr, ackPayload, ioEvent, m_stopEvent.h);
    }

    void SendOneEvent(const roundly::RoundlyWallpaperAnalysisChangedPayload& evt, HANDLE ioEvent) {
        ScopedHandle pipe = ConnectDaemonPipe();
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
    roundly::render::StoppableThread m_thread;
    std::mutex m_mutex;
    std::wstring m_pipeName = roundly::kDaemonPipeName;
    std::deque<roundly::RoundlyWallpaperAnalysisChangedPayload> m_queue;
    std::deque<roundly::RoundlySurfaceStatePayload> m_surfaceQueue;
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

bool query_live_taskbar_window_rect(
    const RECT& monitorRect,
    uint32_t& outW,
    uint32_t& outH,
    roundly::TaskbarEdge& outEdge) {
    HWND trayHwnd = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!trayHwnd || !IsWindow(trayHwnd)) {
        return false;
    }
    RECT rc{};
    if (!GetWindowRect(trayHwnd, &rc) || rc.right <= rc.left || rc.bottom <= rc.top) {
        return false;
    }
    RECT inter{};
    if (!IntersectRect(&inter, &rc, &monitorRect)) {
        return false;
    }
    const uint32_t w = static_cast<uint32_t>(rc.right - rc.left);
    const uint32_t h = static_cast<uint32_t>(rc.bottom - rc.top);
    if (w < 16u || h < 16u || w > roundly::kMaxLayoutDimensionPx || h > roundly::kMaxLayoutDimensionPx) {
        return false;
    }
    outW = w;
    outH = h;
    if (h > w) {
        const LONG distLeft = std::abs(rc.left - monitorRect.left);
        const LONG distRight = std::abs(monitorRect.right - rc.right);
        outEdge = (distRight < distLeft) ? roundly::TaskbarEdge::Right : roundly::TaskbarEdge::Left;
    } else {
        const LONG distTop = std::abs(rc.top - monitorRect.top);
        const LONG distBottom = std::abs(monitorRect.bottom - rc.bottom);
        outEdge = (distTop < distBottom) ? roundly::TaskbarEdge::Top : roundly::TaskbarEdge::Bottom;
    }
    return true;
}

struct RenderWorkerOptions {
    std::wstring pipeName = roundly::kRenderPipeName;
    uint32_t monitorIndex = 0;
    bool monitorExplicit = false;
    uint32_t initialWidth = 0;
    uint32_t initialHeight = 48;
    roundly::RenderTier forcedTier = roundly::RenderTier::Auto;
    bool selfTest = false;
    bool simulateDeviceLost = false;
    uint32_t decodeDelayMs = 0;
    uint32_t idleReleaseMs = 20000;
    bool testPresentFailure = false;
    bool testFirstPresentFailure = false;
    bool testForceReload = false;
    bool testDeferInitialPrep = false;
    bool testReadyPresentFailure = false;
    uint32_t testReadyPresentDelayMs = 0;
    std::wstring testWallpaperPath;
    bool allowTestSurfaceTarget = false;
    std::wstring daemonPipeName = roundly::kDaemonPipeName;
    bool daemonPipeExplicit = false;
    uint64_t explicitWorkerEpoch = 0ull;
};

class RenderWorker {
public:
    static constexpr size_t kMaxPipelines = 8u;

    explicit RenderWorker(const RenderWorkerOptions& opt)
        : m_opt(opt)
        , m_config(roundly::make_default_config())
        , m_workerEpoch(opt.explicitWorkerEpoch != 0ull
              ? next_worker_epoch_u64(opt.explicitWorkerEpoch - 1ull)
              : next_worker_epoch_u64())
        , m_firstPresentFailureArmed(opt.testFirstPresentFailure) {
        m_waitHandles.reserve(MAXIMUM_WAIT_OBJECTS);
        m_wgcHandles.reserve(MAXIMUM_WAIT_OBJECTS);
    }

    ~RenderWorker() {
        m_prep.Stop();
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
        m_sharedFactory = nullptr;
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
            m_knownMonitorKeys.clear();
            for (const auto& m : monitors) {
                m_knownMonitorKeys.push_back(m.monitorKey);
            }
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
        m_lastActivityTick = GetTickCount64();
        m_qpcHz = worker_qpc_frequency();
        if (!m_opt.testWallpaperPath.empty()) {
            const HRESULT testBackdropHr = roundly::render::WallpaperBaker::CreateSolidBackdrop(
                m_sharedDevice.get(), RGB(36, 72, 128), 64u, 16u, m_testBackdrop);
            if (FAILED(testBackdropHr)) return testBackdropHr;
        }
        m_prep.Start();
        return S_OK;
    }

    static bool IsLightTier(roundly::RenderTier tier) noexcept {
        return tier == roundly::RenderTier::T0_Static ||
               tier == roundly::RenderTier::T1_CompositionLive;
    }

    bool EnsurePrimaryReady() {
        if (m_primaryPrepared) {
            return GetPrimaryPipeline() != nullptr;
        }
        // GA-13: query actual Shell_TrayWnd window dimensions before initial backdrop prep
        // so the first LayoutUpdate does not trigger a redundant resize + 2nd full WIC decode.
        if (!m_opt.selfTest && m_opt.initialWidth == 0 && (!m_opt.monitorExplicit || m_opt.monitorIndex == 0u)) {
            const RECT primaryRect = ResolveMonitorRectForKey(m_primaryMonitorKey, m_initialW, m_initialH);
            uint32_t trayW = 0u;
            uint32_t trayH = 0u;
            roundly::TaskbarEdge trayEdge = m_initialEdge;
            if (query_live_taskbar_window_rect(primaryRect, trayW, trayH, trayEdge)) {
                m_initialW = trayW;
                m_initialH = trayH;
                m_initialEdge = trayEdge;
            }
        }
        HRESULT hrCreate = S_OK;
        MonitorPipeline* primary = GetOrCreatePipeline(
            m_primaryMonitorKey, m_initialW, m_initialH, m_initialEdge,
            /*explicitLayout=*/false, /*deferBackdropPrep=*/true, &hrCreate);
        if (!primary) {
            fwprintf(stderr, L"[roundly_render] Failed to create primary monitor pipeline\n");
            return false;
        }
        primary->liveWallpaperDetected =
            (roundly::find_live_wallpaper_hwnd_for_rect(primary->monitorRect) != nullptr);
        RefreshAggregateLiveWallpaperFlag();
        bool benchCacheHit = false;
        HRESULT hrBench = primary->renderer.RunStartupMiniBenchmarkCached(3, m_startupBenchAvgMs, benchCacheHit);
        if (FAILED(hrBench)) {
            fwprintf(stderr, L"[roundly_render] Startup mini-benchmark failed: 0x%08X\n",
                static_cast<unsigned>(hrBench));
            m_startupBenchAvgMs = 0.0;
        } else {
            char benchMsg[160]{};
            std::snprintf(
                benchMsg,
                sizeof(benchMsg),
                "StartupMiniBenchmark %s: %.3f ms",
                benchCacheHit ? "cache-hit" : "measured",
                m_startupBenchAvgMs);
            roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", benchMsg);
        }
        BuildPipelineAnalysis(*primary);
        primary->effectiveTier = ResolveMonitorTier(*primary);
        // Defer heavy wallpaper resources: lightweight prep for T0/T1, full async prep for T2,
        // and skip static strip bake completely if live wallpaper is already active (T3_LiveExact).
        // Tests can start with an empty pipeline so LayoutUpdate deterministically begins a cold prep.
        if (!m_opt.testDeferInitialPrep) {
            if (primary->effectiveTier != roundly::RenderTier::T3_LiveExact) {
                RequestBackdropPrep(*primary, ShouldUseLightweightPrep(*primary));
            }
            RefreshBackdropAndRender(*primary);
        }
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
        m_daemonNotifier.Start(
            !m_opt.selfTest && (m_opt.pipeName == roundly::kRenderPipeName || m_opt.daemonPipeExplicit),
            m_opt.daemonPipeName);

        // Heap-allocate OVERLAPPED inside PipeListenSlot so the kernel's OVERLAPPED*
        // address stays invariant across nextSlot -> curSlot swap/handoff.
        auto armSlot = [&](PipeListenSlot& slot, bool firstInstance) -> bool {
            slot.closeSafe();
            if (!slot.connectEvent.valid()) {
                slot.connectEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
                if (!slot.connectEvent.valid()) {
                    return false;
                }
            }
            ResetEvent(slot.connectEvent.h);

            HANDLE p = create_render_pipe_instance(m_opt.pipeName, &secAttr.sa, firstInstance);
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
                SetEvent(slot.connectEvent.h);
                return true;
            }
            const DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                slot.immediate = true;
                SetEvent(slot.connectEvent.h);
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
        if (!armSlot(curSlot, true)) {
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
                m_waitHandles.clear();
                m_wgcHandles.clear();
                m_waitHandles.push_back(stopEvent.h);
                m_waitHandles.push_back(curSlot.connectEvent.h);
                m_wpWatcher.AppendWaitHandles(m_waitHandles);

                for (auto& [key, pipePtr] : m_pipelines) {
                    (void)key;
                    if (m_waitHandles.size() >= MAXIMUM_WAIT_OBJECTS) break;
                    if (!pipePtr || m_config.enabled == 0 ||
                        pipePtr->effectiveTier != roundly::RenderTier::T3_LiveExact ||
                        !pipePtr->wgc.IsCapturing() ||
                        pipePtr->wgcGateQpc != 0u) {
                        continue;
                    }
                    HANDLE wEv = pipePtr->wgc.FrameEvent();
                    if (wEv) {
                        m_waitHandles.push_back(wEv);
                        m_wgcHandles.emplace_back(wEv, pipePtr.get());
                    }
                }
                HANDLE prepEvt = m_prep.CompletionEvent();
                const size_t prepIdx = m_waitHandles.size();
                if (prepEvt && m_waitHandles.size() < MAXIMUM_WAIT_OBJECTS) {
                    m_waitHandles.push_back(prepEvt);
                }

                // High-resolution waitable timer pacing: while any finite deadline is active, arm a
                // relative 100-ns timer so Windows wakes with sub-ms precision instead of coarse 15.6 ms
                // timer quantization. Once settled, no timer is armed and the wait is pure INFINITE.
                if (m_paceTimerPending) {
                    if (m_paceTimer.h) CancelWaitableTimer(m_paceTimer.h);
                    m_paceTimerPending = false;
                }
                int64_t due100Ns = 0;
                const bool hasDeadline = ComputeNextWaitDue100Ns(due100Ns);
                bool paceTimerArmed = false;
                const size_t paceTimerIdx = m_waitHandles.size();
                if (hasDeadline && due100Ns > 0 && m_paceTimer.h &&
                    m_waitHandles.size() < MAXIMUM_WAIT_OBJECTS) {
                    const int64_t due = std::max<int64_t>(1, due100Ns);
                    LARGE_INTEGER li{};
                    li.QuadPart = -due;
                    if (SetWaitableTimer(m_paceTimer.h, &li, 0, nullptr, nullptr, FALSE)) {
                        m_waitHandles.push_back(m_paceTimer.h);
                        m_paceTimerPending = true;
                        paceTimerArmed = true;
                    }
                }
                DWORD waitTimeoutMs = INFINITE;
                if (hasDeadline) {
                    waitTimeoutMs = (due100Ns <= 0)
                        ? 0u
                        : (paceTimerArmed ? INFINITE : ComputeWaitTimeoutMs());
                }
                DWORD w = WaitForMultipleObjects(
                    static_cast<DWORD>(m_waitHandles.size()),
                    m_waitHandles.data(),
                    FALSE,
                    waitTimeoutMs);
                if (paceTimerArmed) {
                    CancelWaitableTimer(m_paceTimer.h);
                    m_paceTimerPending = false;
                }

                if (w == WAIT_TIMEOUT) {
                    ProcessPendingTimersAndCrossfades();
                    continue;
                }
                if (w == WAIT_OBJECT_0) {
                    curSlot.closeSafe();
                    break;
                }
                if (w >= WAIT_OBJECT_0 + 2 && w < WAIT_OBJECT_0 + m_waitHandles.size()) {
                    const size_t signaledIdx = static_cast<size_t>(w - WAIT_OBJECT_0);
                    if (prepEvt && signaledIdx == prepIdx) {
                        ProcessCompletedPreps();
                        ProcessPendingTimersAndCrossfades();
                        continue;
                    }
                    if (paceTimerArmed && signaledIdx == paceTimerIdx) {
                        ProcessPendingTimersAndCrossfades();
                        continue;
                    }
                    HANDLE signaled = m_waitHandles[signaledIdx];
                    if (m_wpWatcher.HandleSignaled(signaled)) {
                        ScheduleWallpaperDebounce();
                    } else {
                        for (auto& [wEv, pipePtr] : m_wgcHandles) {
                            if (signaled == wEv && pipePtr) {
                                // Pacing and frame upload are handled uniformly below in
                                // ProcessPendingTimersAndCrossfades().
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
                    if (!armSlot(curSlot, false)) {
                        break;
                    }
                    continue;
                }
            }

            // Pre-create next listening instance BEFORE servicing/disconnecting current client
            armSlot(nextSlot, false);

            HandleClientConnection(curSlot.pipe, ioEvent.h, stopEvent.h, nextSlot.connectEvent.h);
            roundly::ipc_flush_pipe_bounded(curSlot.pipe, stopEvent.h, roundly::kIpcFlushTimeoutMs);
            CloseHandle(curSlot.pipe);
            curSlot.pipe = INVALID_HANDLE_VALUE;
            curSlot.ov.reset();
            curSlot.immediate = false;
            curSlot.pendingConnect = false;

            ProcessPendingTimersAndCrossfades();

            std::swap(curSlot, nextSlot);
            if (curSlot.pipe == INVALID_HANDLE_VALUE) {
                Sleep(50);
                if (!armSlot(curSlot, false)) {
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
        if (!std::isfinite(m_startupBenchAvgMs) || m_startupBenchAvgMs <= 0.0 || m_startupBenchAvgMs >= 2.0) {
            // A stale or out-of-range cached value must never mask the real startup cost in --self-test.
            double remeasured = 0.0;
            if (SUCCEEDED(primary->renderer.RunStartupMiniBenchmark(3, remeasured)) &&
                std::isfinite(remeasured) && remeasured > 0.0) {
                m_startupBenchAvgMs = remeasured;
            }
        }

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
        wprintf(L"[roundly_render] Self-test OK (adapter=%ls, %ux%u, stripVram=%.2f MB, bench3=%.3f ms, tier=%u, source=%hs, gpu=%.3f ms, liveWp=%d)\n",
            primary->renderer.AdapterName().c_str(),
            primary->renderer.Width(),
            primary->renderer.Height(),
            vramMb,
            m_startupBenchAvgMs,
            static_cast<unsigned>(primary->effectiveTier),
            worker_frame_source_name(primary->frameSource),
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

        // P0-F1: enable D3D11 multithread protection on the shared device before any
        // free-threaded WGC capture pool or worker pipeline touches the immediate context.
        enable_d3d11_multithread_protection(m_sharedDevice.get());

        m_sharedFactory = nullptr;
        m_sharedAdapterLuid = {};
        if (m_sharedAdapter) {
            DXGI_ADAPTER_DESC1 actualDesc{};
            if (SUCCEEDED(m_sharedAdapter->GetDesc1(&actualDesc))) {
                m_sharedAdapterLuid = actualDesc.AdapterLuid;
            }
            m_sharedAdapter->GetParent(IID_PPV_ARGS(m_sharedFactory.put()));
        }
        if (!m_sharedFactory) {
            CreateDXGIFactory1(IID_PPV_ARGS(m_sharedFactory.put()));
        }
        return S_OK;
    }

    bool TryNormalizeMonitorKey(uint32_t requestedKey, uint32_t& outKey) const {
        outKey = 0;
        if (requestedKey == 0) {
            if (m_primaryMonitorKey == 0) return false;
            outKey = m_primaryMonitorKey;
            return true;
        }
        if (requestedKey == m_primaryMonitorKey) {
            outKey = requestedKey;
            return true;
        }
        if (requestedKey < 64u) {
            const auto monitors = roundly::render::WallpaperBaker::EnumerateDisplayMonitors();
            if (!monitors.empty()) {
                const size_t idx = std::min<size_t>(requestedKey, monitors.size() - 1);
                outKey = monitors[idx].monitorKey;
                return outKey != 0;
            }
            if (m_primaryMonitorKey == 0) return false;
            outKey = m_primaryMonitorKey;
            return true;
        }
        const auto monitors = roundly::render::WallpaperBaker::EnumerateDisplayMonitors();
        for (const auto& m : monitors) {
            if (m.monitorKey == requestedKey) {
                outKey = requestedKey;
                return true;
            }
        }
        return false;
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
        bool explicitLayout = false,
        bool deferBackdropPrep = false,
        HRESULT* outHr = nullptr) {
        if (outHr) *outHr = S_OK;
        // S2-02: never immediately erase pipelines without the 500ms confirmed-detach
        // grace window. Stale removal is unified in ReconcileTopologyAndStale().
        ScheduleTopologyCheck();
        uint32_t key = 0;
        if (!TryNormalizeMonitorKey(rawMonitorKey, key)) {
            if (outHr) *outHr = E_INVALIDARG;
            return nullptr;
        }
        auto it = m_pipelines.find(key);
        if (it == m_pipelines.end() && m_pipelines.size() >= kMaxPipelines) {
            return nullptr;
        }
        if (it != m_pipelines.end()) {
            MonitorPipeline* existing = it->second.get();
            const bool sizeChanged = widthPx > 0 && heightPx > 0 &&
                (widthPx != existing->renderer.Width() || heightPx != existing->renderer.Height());
            if (sizeChanged) {
                HRESULT hrResize = existing->renderer.Resize(widthPx, heightPx);
                if (FAILED(hrResize)) {
                    HandleDeviceLostIfNeeded(existing->renderer, hrResize);
                    if (outHr) *outHr = hrResize;
                    char resizeErrMsg[160]{};
                    std::snprintf(
                        resizeErrMsg,
                        sizeof(resizeErrMsg),
                        "Resize failed MonitorPipeline key=0x%08X (%ux%u) hr=0x%08X",
                        key,
                        widthPx,
                        heightPx,
                        static_cast<unsigned>(hrResize));
                    roundly::log::global_logger().log(roundly::log::LogLevel::Warn, "render", resizeErrMsg);
                    return nullptr;
                }
                existing->presentedTracker.set_surface_generation(
                    m_surfaceGenRegistry.next_generation(key));
                configure_swapchain_sdr_colorspace(existing->renderer.SwapChain());
            }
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
            if (sizeChanged || edgeChanged) {
                ++existing->scene.sceneRevision;
                existing->pointerState.reset();
                existing->pendingPointer.reset();
                existing->scene.cancel_transition();
                // A Prepare that is already waiting survives resize. Its old geometry is invalid,
                // but the same transition may complete after the new layout and backdrop are ready.
                existing->deadlines.clear();
                existing->wgcGateQpc = 0u;
                existing->hasWgcCapture = false;
                existing->hasUploadedShapes = false;
                existing->crossfading = false;
                existing->crossfadeStartQpc = 0u;
                existing->crossfadeDurationQpc = 0u;
                existing->prevWallpaper = {};
                existing->renderer.ClearCrossfade();
                existing->refreshHz = query_display_refresh_hz(existing->monitorRect);
                if (existing->effectiveTier != roundly::RenderTier::T3_LiveExact) {
                    RequestBackdropPrep(*existing, ShouldUseLightweightPrep(*existing));
                }
                char resizeMsg[200]{};
                std::snprintf(
                    resizeMsg,
                    sizeof(resizeMsg),
                    "Resize MonitorPipeline key=0x%08X (%ux%u, edge=%u, prepPending=%d)",
                    key,
                    existing->renderer.Width(),
                    existing->renderer.Height(),
                    static_cast<unsigned>(existing->edge),
                    existing->prepPending ? 1 : 0);
                roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", resizeMsg);
                ScheduleTopologyCheck();
            }
            return existing;
        }

        const RECT monRect = ResolveMonitorRectForKey(key, widthPx, heightPx);
        uint32_t w = widthPx;
        uint32_t h = heightPx;
        uint32_t appW = 0;
        uint32_t appH = 0;
        roundly::TaskbarEdge appEdge = roundly::TaskbarEdge::Bottom;
        const bool appOk = query_live_taskbar_appbar(appW, appH, appEdge);
        const roundly::TaskbarEdge initialEdge = roundly::render::WallpaperBaker::ResolveInitialTaskbarEdge(
            explicitLayout, appOk, appEdge, edge);
        if (!explicitLayout && appOk) {
            if (w == 0) w = appW;
            if (h == 0) h = appH;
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
            if (outHr) *outHr = FAILED(hr) ? hr : E_FAIL;
            return nullptr;
        }

        auto pipe = std::make_unique<MonitorPipeline>();
        pipe->monitorKey = key;
        pipe->monitorRect = monRect;
        pipe->edge = initialEdge;
        pipe->hasExplicitLayout = explicitLayout;
        pipe->localSurface.reset(surfHandle);
        pipe->refreshHz = query_display_refresh_hz(monRect);
        pipe->glintOwner.update(false, false, false);
        pipe->presentedTracker.set_surface_generation(m_surfaceGenRegistry.next_generation(key));

        hr = pipe->renderer.InitializeWithSharedDevice(
            m_sharedAdapter.get(),
            m_sharedDevice.get(),
            m_sharedContext.get(),
            m_sharedAdapterName,
            pipe->localSurface.h,
            w,
            h,
            /*forceEmbeddedShader=*/false,
            /*loadDefaultBackdrop=*/false);
        if (FAILED(hr)) {
            if (outHr) *outHr = hr;
            return nullptr;
        }

        // DX-01: set deterministic SDR sRGB color space for Win11 ACM / HDR monitors.
        configure_swapchain_sdr_colorspace(pipe->renderer.SwapChain());

        pipe->renderer.SetConfigForInitial(m_config);
        pipe->currentMaterial = m_config.baseMaterial;
        pipe->wallpaperGeneration = 1u;

        RECT resolved = pipe->monitorRect;
        std::wstring wpPath;
        DESKTOP_WALLPAPER_POSITION pos = DWPOS_FILL;
        COLORREF bgColor = RGB(18, 22, 30);
        const bool sourceOk = roundly::render::WallpaperBaker::ResolveWallpaperSourceForRect(
            pipe->monitorRect, wpPath, pos, bgColor, resolved);
        pipe->hasWallpaperSourceKnown = true;
        pipe->hasStaticWallpaperSource = sourceOk && !wpPath.empty();
        pipe->liveWallpaperDetected =
            (roundly::find_live_wallpaper_hwnd_for_rect(pipe->monitorRect) != nullptr);

        BuildPipelineAnalysis(*pipe);
        pipe->effectiveTier = ResolveMonitorTier(*pipe);

        MonitorPipeline* raw = pipe.get();
        m_pipelines.insert_or_assign(key, std::move(pipe));
        RefreshAggregateLiveWallpaperFlag();
        if (!deferBackdropPrep && raw->effectiveTier != roundly::RenderTier::T3_LiveExact) {
            RequestBackdropPrep(*raw, ShouldUseLightweightPrep(*raw));
        }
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

    bool ShouldUseLightweightPrep(const MonitorPipeline& pipe) const {
        if (m_config.enabled == 0) {
            return true;
        }
        const auto tier = pipe.effectiveTier;
        return tier == roundly::RenderTier::T0_Static || tier == roundly::RenderTier::T1_CompositionLive;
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

    void RefreshAggregateLiveWallpaperFlag() noexcept {
        bool anyLive = false;
        for (const auto& [key, pipePtr] : m_pipelines) {
            (void)key;
            if (pipePtr && pipePtr->liveWallpaperDetected) {
                anyLive = true;
                break;
            }
        }
        m_liveWallpaperDetected = anyLive;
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
        if (pipe.liveWallpaperDetected) a.flags |= roundly::kAnalysisLive;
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
        return roundly::resolve_effective_motion_profile(m_config.activePresetIndex,
            query_system_animations_enabled(), saver, highContrast) != roundly::MotionProfile::Instant;
    }

    roundly::RenderTier ResolveMonitorTier(const MonitorPipeline& pipe) const {
        const bool batterySaver = query_battery_saver_active() ||
            (pipe.hasAppearance && (pipe.appearance.flags & roundly::kAppearanceSaver) != 0u);
        if (query_high_contrast_active() ||
            (pipe.hasAppearance && (pipe.appearance.flags & roundly::kAppearanceHighContrast) != 0u)) {
            return roundly::RenderTier::T0_Static;
        }

        const auto& wp = pipe.renderer.CurrentWallpaper();
        const bool hasStaticWallpaper = pipe.hasWallpaperSourceKnown
            ? pipe.hasStaticWallpaperSource
            : (!wp.wallpaperPath.empty() && !wp.isSyntheticFallback && !wp.isSolidFallback);

        roundly::render::AutoTierInput policy{};
        policy.preferredTier = pipe.hasAppearance
            ? static_cast<roundly::RenderTier>(pipe.appearance.material.preferredTier)
            : static_cast<roundly::RenderTier>(m_config.baseMaterial.preferredTier);
        policy.forcedTier = m_opt.forcedTier;
        policy.isSoftwareAdapter = m_isSoftwareAdapter;
        policy.liveWallpaperDetected = pipe.liveWallpaperDetected;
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

    // Bounded one-shot re-probe for live wallpaper hosts (Rastra, Wallpaper Engine, Lively)
    // that briefly tear down and recreate their child HWND during scene/wallpaper switches.
    // Expires after a few attempts and never polls when idle.
    void ScheduleLiveWallpaperReprobe(uint32_t attempts = 3u, ULONGLONG delayMs = 450ULL) {
        if (attempts == 0u) return;
        const ULONGLONG now = GetTickCount64();
        const ULONGLONG target = now + delayMs;
        if (m_liveReprobeRemaining == 0u || m_liveReprobeDeadline == 0ULL || target < m_liveReprobeDeadline) {
            m_liveReprobeDeadline = target;
        }
        m_liveReprobeRemaining = std::max(m_liveReprobeRemaining, attempts);
    }

    bool HasAnyCrossfade() const {
        for (const auto& [k, pipe] : m_pipelines) {
            (void)k;
            if (pipe && pipe->crossfading) return true;
        }
        return false;
    }

    // Computes the nearest finite active deadline as a relative wait due time in 100-ns units.
    // Returns false when fully idle (no finite deadline): callers must wait INFINITE without a timer.
    bool ComputeNextWaitDue100Ns(int64_t& outDue100Ns) const {
        bool any = false;
        int64_t best = 0;
        const auto take = [&](int64_t due) {
            if (!any || due < best) {
                best = due;
                any = true;
            }
        };
        const ULONGLONG now = GetTickCount64();
        if (m_wallpaperDebouncePending) {
            const int64_t remMs = (m_wallpaperDebounceDeadline > now)
                ? static_cast<int64_t>(m_wallpaperDebounceDeadline - now)
                : 0;
            take(remMs * 10000);
        }
        if (m_topologyCheckScheduled && m_topologyCheckDeadline != 0) {
            const int64_t remMs = (m_topologyCheckDeadline > now)
                ? static_cast<int64_t>(m_topologyCheckDeadline - now)
                : 0;
            take(remMs * 10000);
        }
        if (m_liveReprobeRemaining > 0u && m_liveReprobeDeadline != 0ULL) {
            const int64_t remMs = (m_liveReprobeDeadline > now)
                ? static_cast<int64_t>(m_liveReprobeDeadline - now)
                : 0;
            take(remMs * 10000);
        }
        const bool lightAll = (m_config.enabled == 0) || AllPipelinesLightTier();
        if (lightAll && !HasAnyCrossfade() && !m_prep.HasPending() && !m_prep.HasActive()) {
            bool anyNotReleased = false;
            for (const auto& [k, pipe] : m_pipelines) {
                (void)k;
                if (pipe && !pipe->idleReleased) {
                    anyNotReleased = true;
                    break;
                }
            }
            if (anyNotReleased) {
                const ULONGLONG threshold = std::max<uint64_t>(100ULL, static_cast<uint64_t>(m_opt.idleReleaseMs));
                const ULONGLONG deadline = m_lastActivityTick + threshold;
                const int64_t remMs = (deadline > now) ? static_cast<int64_t>(deadline - now) : 0;
                take(remMs * 10000);
            }
        }
        for (const auto& entry : m_pendingLayouts) {
            const auto it = m_pipelines.find(entry.first);
            if (it == m_pipelines.end() || !it->second->deadlines.frameGate) take(0);
        }
        if (m_qpcHz != 0u) {
            const uint64_t nowQpc = worker_qpc_now();
            for (const auto& [k, pipe] : m_pipelines) {
                (void)k;
                if (!pipe) continue;
                uint64_t deadline = pipe->deadlines.nearest();
                if (pipe->wgcGateQpc != 0u && (deadline == 0u || pipe->wgcGateQpc < deadline)) {
                    deadline = pipe->wgcGateQpc;
                }
                if (deadline == 0u && pipe->dirtyFlags != 0u) deadline = nowQpc;
                if (deadline == 0u) continue;
                if (deadline <= nowQpc) {
                    take(0);
                    continue;
                }
                const uint64_t delta = deadline - nowQpc;
                const long double ticks =
                    static_cast<long double>(delta) * 10000000.0L / static_cast<long double>(m_qpcHz);
                int64_t due = (ticks >= static_cast<long double>(std::numeric_limits<int64_t>::max()))
                    ? std::numeric_limits<int64_t>::max()
                    : static_cast<int64_t>(std::ceil(ticks));
                take(due);
            }
        }
        outDue100Ns = any ? best : 0;
        return any;
    }

    DWORD ComputeWaitTimeoutMs() const {
        int64_t due100Ns = 0;
        if (!ComputeNextWaitDue100Ns(due100Ns)) {
            return INFINITE;
        }
        if (due100Ns <= 0) {
            return 0u;
        }
        const int64_t infinite = static_cast<int64_t>(roundly::kMotionSchedulerInfiniteTimeoutMs);
        if (due100Ns >= infinite * 10000LL) {
            return roundly::kMotionSchedulerInfiniteTimeoutMs - 1u;
        }
        const int64_t ms = (due100Ns + 9999) / 10000;
        return static_cast<DWORD>(std::min<int64_t>(ms, infinite - 1));
    }

    bool AllPipelinesLightTier() const {
        if (m_config.enabled == 0) {
            return true;
        }
        for (const auto& [key, pipe] : m_pipelines) {
            (void)key;
            if (!pipe) continue;
            const auto tier = EffectiveRenderTierForPipeline(*pipe);
            if (tier == roundly::RenderTier::T2_BakedExact || tier == roundly::RenderTier::T3_LiveExact) {
                return false;
            }
        }
        return true;
    }

    void MarkDirty(MonitorPipeline& pipe, uint32_t flags) {
        pipe.dirtyFlags |= flags;
        m_lastActivityTick = GetTickCount64();
    }

    void SetFrameSource(MonitorPipeline& pipe, WorkerFrameSource source, uint64_t generation) {
        if (pipe.hasFrameSource && pipe.frameSource == source && pipe.frameSourceGeneration == generation) {
            return;
        }
        pipe.hasFrameSource = true;
        pipe.frameSource = source;
        pipe.frameSourceGeneration = generation;
        // WgcWindow is assigned only after TryUpdateLatestFrame returned a live SRV.
        pipe.frameSourceHasLiveBackdrop = source == WorkerFrameSource::WgcWindow;
        char msg[224]{};
        std::snprintf(
            msg,
            sizeof(msg),
            "FrameSourceChanged key=0x%08X source=%s generation=%llu tier=%u",
            pipe.monitorKey,
            worker_frame_source_name(source),
            static_cast<unsigned long long>(generation),
            static_cast<unsigned>(pipe.effectiveTier));
        roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", msg);
    }

    void ApplyPointerToRenderer(MonitorPipeline& pipe) {
        if (roundly::worker_pointer_cursor_visible(pipe.pointerState)) {
            pipe.renderer.SetCursor(pipe.pointerState.x(), pipe.pointerState.y());
        } else {
            pipe.renderer.ClearPointerPosition();
        }
        const float hover = pipe.pointerState.hover();
        const float press = pipe.pointerState.press();
        const float parallaxDip = hover > 0.001f ? roundly::motion_lerp(0.4f, 0.8f, hover) : 0.0f;
        const bool shaderGlint = pipe.glintOwner.shader_enabled() && !pipe.glintOwner.suppressed();
        pipe.renderer.SetMotionOptics(hover, press, parallaxDip, shaderGlint);
    }

    void ApplySceneFrame(MonitorPipeline& pipe, const roundly::WorkerSceneFrame& frame,
                         uint64_t nowQpc, bool animate) {
        const auto& layout = frame.geometry;
        const auto* shapes = layout.shapes;
        const uint32_t count = layout.shapeCount;
        if (!animate) {
            pipe.pendingPointer.reset();
            pipe.pointerState.reset();
        } else {
            pipe.pointerState.confirm_generation(pipe.latestPlan.epoch, pipe.latestPlan.generation,
                shapes, count, nowQpc, m_qpcHz);
            pipe.pointerState.refresh_targets(shapes, count);
            roundly::RoundlyMotionPointerPayload events[roundly::MotionPointerMailbox::kMaxEventsPerMonitor]{};
            const auto n = pipe.pendingPointer.take_batch(pipe.monitorKey, events,
                roundly::MotionPointerMailbox::kMaxEventsPerMonitor);
            for (uint32_t i = 0; i < n; ++i) {
                pipe.pointerState.apply(events[i], shapes, count, nowQpc, m_qpcHz);
            }
            pipe.pointerState.update(nowQpc, m_qpcHz, pipe.refreshHz);
        }
        const uint64_t next = roundly::worker_next_frame_deadline(
            nowQpc, nowQpc, true, m_qpcHz, pipe.refreshHz);
        pipe.deadlines.pointer = pipe.pointerState.next_deadline_qpc() ? next : 0u;
        pipe.deadlines.motion = frame.active ? next : 0u;
        if (pipe.scene.hasLayout) {
            roundly::render::ShapeVisualState states[roundly::kMaxShapes]{};
            roundly::WorkerShapePointerWeights weights[roundly::kMaxShapes]{};
            roundly::worker_pointer_weights_for_shapes(
                pipe.pointerState, shapes, count, weights, roundly::kMaxShapes);
            for (uint32_t i = 0; i < count; ++i) {
                states[i].presence = frame.presence[i];
                states[i].hover = weights[i].hover;
                states[i].press = weights[i].press;
            }
            // GA-13: build m_shapesGpu in a single pass via SetLayoutFrameWithStates and skip
            // completely when scene revision, geometry signature, and visual states are unchanged.
            const uint64_t layoutSig = roundly::compute_layout_frame_surface_signature(layout);
            const uint64_t statesHash = compute_visual_states_hash(states, count);
            if (!pipe.hasUploadedShapes ||
                frame.active ||
                pipe.lastUploadedSceneRevision != frame.revision ||
                pipe.lastUploadedLayoutSignature != layoutSig ||
                pipe.lastVisualStatesHash != statesHash) {
                pipe.renderer.SetLayoutFrameWithStates(layout, states, count);
                pipe.lastUploadedSceneRevision = frame.revision;
                pipe.lastUploadedLayoutSignature = layoutSig;
                pipe.lastVisualStatesHash = statesHash;
                pipe.hasUploadedShapes = true;
            }
        }
        ApplyGlintOwnership(pipe);
    }

    void ApplyGlintOwnership(MonitorPipeline& pipe) {
        const bool external = pipe.glintOwner.external_active();
        if (external != pipe.appliedExternalGlint) {
            pipe.renderer.SetExternalGlintActive(external);
            pipe.appliedExternalGlint = external;
        }
        ApplyPointerToRenderer(pipe);
    }

    void ApplyMaterial(MonitorPipeline& pipe, const roundly::GlassMaterialParams& material) {
        pipe.currentMaterial = material;
        if (pipe.hasAppearance) {
            pipe.renderer.SetMaterialAndAppearance(material, pipe.appearance);
        } else {
            pipe.renderer.SetMaterial(material);
        }
    }

    void BeginStyleTransition(MonitorPipeline& pipe, const roundly::GlassMaterialParams& target, uint64_t nowQpc) {
        // There is no visible material to blend from before the first
        // committed layout. Publish that surface once with its final style.
        if (!pipe.scene.hasLayout || render_material_style_equal(pipe.currentMaterial, target)) {
            pipe.styleTransition = {};
            ApplyMaterial(pipe, target);
            pipe.deadlines.style = 0u;
            return;
        }
        const bool allowed = system_motion_allowed_for_appearance(pipe.hasAppearance, pipe.appearance.flags);
        pipe.styleTransition.begin(pipe.currentMaterial, target, nowQpc, 160u, m_qpcHz, allowed);
        if (!pipe.styleTransition.active(nowQpc)) {
            ApplyMaterial(pipe, target);
            pipe.deadlines.style = 0u;
        }
        MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Style));
    }

    void UpdateStyleTransition(MonitorPipeline& pipe, uint64_t nowQpc) {
        const bool wasActive = pipe.styleTransition.active(nowQpc);
        if (!wasActive) {
            if (pipe.styleTransition.needs_final_frame(nowQpc)) {
                ApplyMaterial(pipe, pipe.styleTransition.target());
                pipe.styleTransition.clear();
                MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Style));
            }
            pipe.deadlines.style = 0u;
            return;
        }
        ApplyMaterial(pipe, pipe.styleTransition.sample(nowQpc, m_qpcHz));
        MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Style));
        if (!pipe.styleTransition.active(nowQpc)) {
            ApplyMaterial(pipe, pipe.styleTransition.target());
            pipe.styleTransition.clear();
            pipe.deadlines.style = 0u;
        } else {
            const uint64_t end = pipe.styleTransition.next_deadline_qpc();
            const uint64_t next = roundly::worker_next_frame_deadline(
                nowQpc, nowQpc, true, m_qpcHz, pipe.refreshHz);
            pipe.deadlines.style = std::min(end, next);
        }
    }

    roundly::WorkerReadyFrameSnapshot CaptureReadyFrameSnapshot(const MonitorPipeline& pipe) const {
        roundly::WorkerReadyFrameSnapshot snapshot{};
        snapshot.surfaceIdentity = reinterpret_cast<uint64_t>(pipe.localSurface.h);
        snapshot.layoutRevision = pipe.scene.sceneRevision;
        snapshot.widthPx = pipe.renderer.Width();
        snapshot.heightPx = pipe.renderer.Height();
        snapshot.shapeCount = pipe.scene.hasLayout ? pipe.scene.committedLayout.shapeCount : 0u;
        snapshot.layoutGeometryValid = pipe.scene.hasLayout &&
            roundly::is_valid_layout_frame_geometry(pipe.scene.committedLayout) &&
            pipe.scene.committedLayout.widthPx == snapshot.widthPx &&
            pipe.scene.committedLayout.heightPx == snapshot.heightPx;
        snapshot.prepPending = pipe.prepPending;
        snapshot.source = pipe.frameSource;
        snapshot.sourceGeneration = pipe.hasFrameSource ? pipe.frameSourceGeneration : 0u;
        snapshot.wallpaperGeneration = pipe.wallpaperGeneration;
        const auto& wallpaper = pipe.renderer.CurrentWallpaper();
        snapshot.hasLiveBackdrop = pipe.hasFrameSource &&
            pipe.frameSource == WorkerFrameSource::WgcWindow && pipe.frameSourceHasLiveBackdrop;
        snapshot.hasBackdrop = wallpaper.srv != nullptr || snapshot.hasLiveBackdrop;
        snapshot.hasBlurredBackdrop = wallpaper.blurredSrv != nullptr;
        snapshot.syntheticFallback = wallpaper.isSyntheticFallback;
        return snapshot;
    }

    void FailPendingSurface(MonitorPipeline& pipe, bool forceNotify = false) {
        const bool notify = !pipe.motionFailedSent &&
            (forceNotify || pipe.surfaceLifecycle.pending_ready() ||
             pipe.surfaceLifecycle.phase() == roundly::SourceSwitchPhase::Preparing);
        pipe.surfaceLifecycle.failed();
        if (notify) {
            pipe.motionFailedSent = true;
            EnqueueSurfaceState(pipe, roundly::SurfaceStateKind::Failed);
        }
        MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Layout) |
                         static_cast<uint32_t>(roundly::WorkerDirtyFlag::Source));
    }

    void UpdateSourceLifecycle(MonitorPipeline& pipe, uint64_t nowQpc) {
        if ((pipe.surfaceLifecycle.pending_ready() ||
             pipe.surfaceLifecycle.phase() == roundly::SourceSwitchPhase::Preparing) &&
            nowQpc >= pipe.surfaceLifecycle.ready_deadline_qpc()) {
            FailPendingSurface(pipe);
        }

        auto phase = pipe.surfaceLifecycle.phase();
        if (phase == roundly::SourceSwitchPhase::Ready || phase == roundly::SourceSwitchPhase::Blending) {
            const roundly::SourceBlendSample blend = pipe.surfaceLifecycle.sample(nowQpc, m_qpcHz);
            const uint64_t end = pipe.surfaceLifecycle.next_deadline_qpc();
            if (end == 0u) {
                pipe.deadlines.source = 0u;
            } else {
                const uint64_t next = roundly::worker_next_frame_deadline(
                    nowQpc, nowQpc, true, m_qpcHz, pipe.refreshHz);
                pipe.deadlines.source = std::min(end, next);
            }
            MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Source));
            if (!blend.active) {
                char msg[192]{};
                std::snprintf(
                    msg,
                    sizeof(msg),
                    "SourceSwitchSettled key=0x%08X transition=%llu source=%s",
                    pipe.monitorKey,
                    static_cast<unsigned long long>(pipe.surfaceLifecycle.active_transition_id()),
                    worker_frame_source_name(pipe.frameSource));
                roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", msg);
            }
            phase = pipe.surfaceLifecycle.phase();
        } else {
            pipe.deadlines.source = phase == roundly::SourceSwitchPhase::Preparing
                ? pipe.surfaceLifecycle.ready_deadline_qpc() : 0u;
        }

        pipe.effectiveTier = EffectiveRenderTierForPipeline(pipe);
        const bool t2 = pipe.effectiveTier == roundly::RenderTier::T2_BakedExact ||
                        pipe.effectiveTier == roundly::RenderTier::T3_LiveExact;
        const bool activeSurface = pipe.surfaceLifecycle.active_transition_id() != 0u;
        const bool sourceReady = phase == roundly::SourceSwitchPhase::Idle ||
                                 phase == roundly::SourceSwitchPhase::Settled ||
                                 (phase == roundly::SourceSwitchPhase::Failed && activeSurface);
        const bool blending = phase == roundly::SourceSwitchPhase::Blending;
        pipe.glintOwner.update(t2, sourceReady, blending);
    }

    bool PresentPipeline(MonitorPipeline& pipe, uint64_t nowQpc, bool force = false) {
        if (pipe.dirtyFlags == 0u && !force) return false;
        // A pending resize/layout must be resolved before any backdrop-only
        // wake (including WGC) can publish another frame.
        if (m_pendingLayouts.count(pipe.monitorKey)) return false;
        const uint64_t period = roundly::worker_frame_period_qpc(m_qpcHz, pipe.refreshHz);
        if (!force && pipe.hasPresented && pipe.lastPresentQpc <= nowQpc &&
            nowQpc - pipe.lastPresentQpc < period) {
            pipe.deadlines.frameGate = pipe.lastPresentQpc + period;
            return false;
        }

        const bool animate = system_motion_allowed_for_appearance(pipe.hasAppearance, pipe.appearance.flags);
        nowQpc = worker_qpc_now();
        pipe.scene.consume(pipe.monitorKey, nowQpc, m_qpcHz, animate);
        const roundly::WorkerReadyFrameSnapshot snapBefore = CaptureReadyFrameSnapshot(pipe);
        roundly::WorkerReadyFrameSnapshot readyBefore{};
        if (pipe.surfaceLifecycle.pending_ready()) {
            readyBefore = snapBefore;
            if (!readyBefore.valid()) {
                // Keep the previous usable frame (or T1 before transfer). Source/layout work
                // will mark dirty again; the readiness deadline remains the only wake-up.
                pipe.dirtyFlags = 0u;
                pipe.deadlines.frameGate = 0u;
                return false;
            }
        }

        // Inject only at the eligible Present. A transparent clear during
        // deferred backdrop preparation must not consume this test fault.
        if (snapBefore.valid() && (m_firstPresentFailureArmed ||
            (m_opt.testReadyPresentFailure && pipe.surfaceLifecycle.pending_ready()))) {
            m_firstPresentFailureArmed = false;
            roundly::render::GlassRenderer::SetTestPresentFailureForTests(E_FAIL, 1);
        }

        const auto frame = pipe.scene.sample(nowQpc);
        ApplySceneFrame(pipe, frame, nowQpc, animate);
        const HRESULT hr = pipe.renderer.RenderFrame(nullptr, true);
        if (SUCCEEDED(hr) && pipe.surfaceLifecycle.pending_ready() &&
            m_opt.testReadyPresentDelayMs != 0u) {
            // Test hook: model a driver blocking inside Present after the frame was submitted.
            Sleep(m_opt.testReadyPresentDelayMs);
        }
        HandleDeviceLostIfNeeded(pipe.renderer, hr);
        if (FAILED(hr) || m_deviceLostExit) {
            pipe.dirtyFlags = 0u;
            pipe.deadlines.frameGate = 0u;
            if (pipe.surfaceLifecycle.pending_ready()) FailPendingSurface(pipe);
            return false;
        }

        // Readiness and blend timing start after Present returns, not at the pre-render tick.
        const uint64_t presentedQpc = worker_qpc_now();
        pipe.hasPresented = true;
        // Pace from frame start; a blocking Present already spent part of this period.
        pipe.lastPresentQpc = nowQpc;
        pipe.pointerState.note_present(presentedQpc);
        pipe.dirtyFlags = 0u;
        pipe.deadlines.frameGate = 0u;

        const auto snapAfter = CaptureReadyFrameSnapshot(pipe);
        const uint64_t layoutSig = pipe.scene.hasLayout
            ? roundly::compute_layout_frame_surface_signature(pipe.scene.committedLayout)
            : 0ull;
        const auto pub = pipe.presentedTracker.on_present_result(
            /*presentSucceeded=*/true,
            /*effectsEnabled=*/m_config.enabled != 0u,
            EffectiveRenderTierForPipeline(pipe),
            snapBefore,
            snapAfter,
            m_workerEpoch,
            pipe.monitorKey,
            layoutSig,
            m_config.revision);
        if (pub.published && pub.shouldNotifyDaemon) {
            NotifyWallpaperAnalysisChanged(
                pipe.monitorKey,
                pipe.wallpaperGeneration,
                roundly::kWallpaperSurfacePresented);
            char pubMsg[224]{};
            std::snprintf(
                pubMsg,
                sizeof(pubMsg),
                "PresentedSurfacePublished key=0x%08X epoch=%llu surfGen=%llu present=%llu %ux%u src=%u",
                pipe.monitorKey,
                static_cast<unsigned long long>(pub.payload.key.workerEpoch),
                static_cast<unsigned long long>(pub.payload.key.surfaceGeneration),
                static_cast<unsigned long long>(pub.payload.presentCount),
                pub.payload.widthPx,
                pub.payload.heightPx,
                pub.payload.backdropSource);
            roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", pubMsg);
        }
        if (pipe.surfaceLifecycle.pending_ready()) {
            const auto readyAfter = CaptureReadyFrameSnapshot(pipe);
            const bool frameValid = readyAfter.valid() && readyBefore.same_identity(readyAfter);
            const bool skipBlendIfSameSource =
                pipe.hasSettledSource &&
                pipe.surfaceLifecycle.active_transition_id() != 0u &&
                pipe.settledSource == readyAfter.source &&
                readyAfter.source != WorkerFrameSource::None &&
                readyAfter.source != WorkerFrameSource::Transparent;
            const auto result = pipe.surfaceLifecycle.complete_first_frame(
                presentedQpc, m_qpcHz, frameValid, true, skipBlendIfSameSource);
            if (result == roundly::WorkerSurfaceLifecycle::FirstFrameResult::Ready) {
                pipe.hasSettledSource = true;
                pipe.settledSource = readyAfter.source;
                pipe.motionFailedSent = false;
                EnqueueSurfaceState(pipe, roundly::SurfaceStateKind::Ready);
                if (!skipBlendIfSameSource) {
                    MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Source));
                }
            } else if (result == roundly::WorkerSurfaceLifecycle::FirstFrameResult::Failed) {
                FailPendingSurface(pipe, true);
            } else if (readyAfter.valid()) {
                // State changed while the frame was in flight. Present the new identity once more.
                MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Source) |
                                 static_cast<uint32_t>(roundly::WorkerDirtyFlag::Layout));
            }
        }
        pipe.scene.presented(frame);
        return true;
    }

    void NotePresented(MonitorPipeline& pipe, uint64_t nowQpc) {
        pipe.hasPresented = true;
        pipe.lastPresentQpc = nowQpc;
        pipe.pointerState.note_present(nowQpc);
        pipe.dirtyFlags = 0u;
        pipe.deadlines.frameGate = 0u;
    }

    float CrossfadeAlpha(const MonitorPipeline& pipe, uint64_t nowQpc) const {
        if (!pipe.crossfading || pipe.crossfadeDurationQpc == 0u) return 1.0f;
        const uint64_t elapsed = nowQpc > pipe.crossfadeStartQpc ? nowQpc - pipe.crossfadeStartQpc : 0u;
        const uint64_t elapsedMs = static_cast<uint64_t>(static_cast<long double>(elapsed) * 1000.0L /
                                                        static_cast<long double>(m_qpcHz));
        return roundly::render::WallpaperBaker::ComputeCrossfadeAlpha(elapsedMs, kCrossfadeDurationMs);
    }

    void StartCrossfadeOrRefresh(
        MonitorPipeline& pipe,
        roundly::render::BakedWallpaper oldWp,
        const roundly::render::UvRect& oldUv,
        const roundly::render::UvRect& oldMicaUv) {
        const uint64_t nowQpc = worker_qpc_now();
        const bool motionAllowed = system_motion_allowed_for_appearance(pipe.hasAppearance, pipe.appearance.flags);
        if (pipe.effectiveTier == roundly::RenderTier::T0_Static ||
            pipe.effectiveTier == roundly::RenderTier::T1_CompositionLive ||
            pipe.effectiveTier == roundly::RenderTier::T3_LiveExact ||
            m_config.enabled == 0 || !motionAllowed) {
            pipe.renderer.ClearCrossfade();
            pipe.prevWallpaper = {};
            pipe.crossfading = false;
            pipe.crossfadeStartQpc = 0u;
            pipe.crossfadeDurationQpc = 0u;
            pipe.deadlines.crossfade = 0u;
            RefreshBackdropAndRender(pipe);
        } else if (oldWp.srv) {
            pipe.prevWallpaper = std::move(oldWp);
            pipe.crossfading = true;
            pipe.crossfadeStartQpc = nowQpc;
            pipe.crossfadeDurationQpc = roundly::motion_ms_to_qpc(static_cast<uint32_t>(kCrossfadeDurationMs), m_qpcHz);
            pipe.deadlines.crossfade = pipe.crossfadeStartQpc + pipe.crossfadeDurationQpc;
            pipe.renderer.SetCrossfadeBackdrop(
                pipe.prevWallpaper.srv.get(),
                oldUv,
                pipe.prevWallpaper.isTiled,
                0.0f,
                pipe.prevWallpaper.blurredSrv.get(),
                pipe.prevWallpaper.micaSrv.get(),
                oldMicaUv);
            MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Crossfade));
        } else {
            pipe.renderer.ClearCrossfade();
            pipe.prevWallpaper = {};
            pipe.crossfading = false;
            pipe.crossfadeStartQpc = 0u;
            pipe.crossfadeDurationQpc = 0u;
            pipe.deadlines.crossfade = 0u;
            RefreshBackdropAndRender(pipe);
        }
    }

    void ReloadPipelineSync(MonitorPipeline& pipe) {
        roundly::render::BakedWallpaper oldWp = pipe.renderer.CurrentWallpaper();
        const roundly::render::UvRect oldUv =
            roundly::render::WallpaperBaker::ComputeStripUvRect(oldWp, pipe.edge, pipe.renderer.Width(), pipe.renderer.Height());
        const roundly::render::UvRect oldMicaUv = oldWp.isPreCroppedStrip
            ? oldWp.monitorBackdropUv
            : roundly::render::WallpaperBaker::ComputeMicaUvRect(oldWp, pipe.edge, pipe.renderer.Width(), pipe.renderer.Height());
        roundly::render::BakedWallpaper newWp{};
        HRESULT hr = roundly::render::WallpaperBaker::LoadStripForMonitor(
            m_sharedDevice.get(),
            pipe.monitorRect,
            pipe.edge,
            pipe.renderer.Width(),
            pipe.renderer.Height(),
            kDefaultBlurMarginPx,
            newWp);
        if (FAILED(hr)) {
            char msg[128]{};
            std::snprintf(msg, sizeof(msg), "Synchronous wallpaper fallback failed hr=0x%08X; keeping previous backdrop", static_cast<unsigned>(hr));
            roundly::log::global_logger().log(roundly::log::LogLevel::Warn, "render", msg);
            return;
        }
        if (!roundly::render::WallpaperBaker::ShouldReplaceBackdrop(oldWp, newWp)) {
            char msg[160]{};
            std::snprintf(
                msg,
                sizeof(msg),
                "Wallpaper degraded fallback rejected key=0x%08X synthetic=%d; keeping previous backdrop",
                pipe.monitorKey,
                newWp.isSyntheticFallback ? 1 : 0);
            roundly::log::global_logger().log(roundly::log::LogLevel::Warn, "render", msg);
            return;
        }
        pipe.renderer.SetBakedWallpaper(std::move(newWp), pipe.edge);
        pipe.lastSignature = pipe.renderer.CurrentWallpaper().signature;
        ++pipe.wallpaperGeneration;
        pipe.prepPending = false;
        pipe.idleReleased = false;
        BuildPipelineAnalysis(pipe);
        pipe.effectiveTier = EffectiveRenderTierForPipeline(pipe);
        EnqueueAnalysisChanged(pipe, roundly::kWallpaperImageChanged);
        if (!m_inRefreshBackdrop) {
            StartCrossfadeOrRefresh(pipe, std::move(oldWp), oldUv, oldMicaUv);
            // The crossfade branch does not bind a source by itself. Bind it even when no
            // Prepare is waiting; non-crossfade branches already refreshed above.
            if (pipe.crossfading || pipe.surfaceLifecycle.pending_ready()) {
                MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Backdrop) |
                                 static_cast<uint32_t>(roundly::WorkerDirtyFlag::Source));
                RefreshBackdropAndRender(pipe, false);
            }
        }
    }

    void RequestBackdropPrep(MonitorPipeline& pipe, bool lightweight) {
        if (m_deviceLostExit) {
            return;
        }
        roundly::render::WallpaperJobSnapshot job{};
        job.monitorKey = pipe.monitorKey;
        job.topologyEpoch = m_topologyEpoch;
        job.revision = m_config.revision;
        job.widthPx = pipe.renderer.Width();
        job.heightPx = pipe.renderer.Height();
        job.edge = pipe.edge;
        job.wallpaperGeneration = pipe.wallpaperGeneration + 1;
        job.monitorRect = pipe.monitorRect;
        job.lightweight = lightweight;
        job.artificialDelayMs = m_opt.decodeDelayMs;
        job.taskbarWidthPx = job.widthPx;
        job.taskbarHeightPx = job.heightPx;
        job.blurMarginPx = kDefaultBlurMarginPx;

        RECT resolved = pipe.monitorRect;
        std::wstring wpPath = m_opt.testWallpaperPath;
        DESKTOP_WALLPAPER_POSITION pos = DWPOS_FILL;
        COLORREF bgColor = RGB(18, 22, 30);
        const bool sourceOk = !wpPath.empty() ||
            roundly::render::WallpaperBaker::ResolveWallpaperSourceForRect(
                pipe.monitorRect, wpPath, pos, bgColor, resolved);
        pipe.hasWallpaperSourceKnown = true;
        pipe.hasStaticWallpaperSource = sourceOk && !wpPath.empty();
        if (!sourceOk) {
            const auto& cur = pipe.renderer.CurrentWallpaper();
            if (cur.srv || cur.micaSrv) {
                char msg[160]{};
                std::snprintf(
                    msg,
                    sizeof(msg),
                    "Wallpaper source query failed key=0x%08X; keeping previous backdrop",
                    pipe.monitorKey);
                roundly::log::global_logger().log(roundly::log::LogLevel::Warn, "render", msg);
                pipe.prepPending = false;
                return;
            }
            // Initial query failure: cheap fallback only when no healthy backdrop exists.
            ReloadPipelineSync(pipe);
            return;
        }
        if (wpPath.empty()) {
            // Solid color desktop: no WIC decode/blur/mip; cheap synchronous solid backdrop.
            ReloadPipelineSync(pipe);
            return;
        }
        job.filePath = std::move(wpPath);
        job.position = pos;
        job.bgColor = bgColor;
        job.monitorRect = resolved;
        {
            const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
            const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
            const int vw = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
            const int vh = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
            job.virtualScreenRect = RECT{ vx, vy, vx + vw, vy + vh };
            job.hasVirtualScreenRect = true;
        }
        m_prep.Request(job);
        pipe.prepPending = true;
        pipe.idleReleased = false;
        m_lastActivityTick = GetTickCount64();

        char msg[224]{};
        std::snprintf(
            msg,
            sizeof(msg),
            "Queued wallpaper prep key=0x%08X gen=%llu %ux%u edge=%u lightweight=%d delayMs=%u",
            pipe.monitorKey,
            static_cast<unsigned long long>(job.wallpaperGeneration),
            job.widthPx,
            job.heightPx,
            static_cast<unsigned>(job.edge),
            lightweight ? 1 : 0,
            job.artificialDelayMs);
        roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", msg);
    }

    void ProcessCompletedPreps() {
        for (auto& [key, pipePtr] : m_pipelines) {
            (void)key;
            if (!pipePtr) continue;
            MonitorPipeline& pipe = *pipePtr;
            roundly::render::WallpaperJobSnapshot job{};
            HRESULT hr = S_OK;
            roundly::render::CpuBakedBackdrop cpu{};
            if (!m_prep.TakeReady(pipe.monitorKey, job, hr, cpu)) {
                continue;
            }
            pipe.prepPending = false;
            m_lastActivityTick = GetTickCount64();
            if (FAILED(hr) || !cpu.valid) {
                char msg[128]{};
                std::snprintf(
                    msg,
                    sizeof(msg),
                    "Wallpaper prep failed key=0x%08X hr=0x%08X; keeping previous backdrop",
                    pipe.monitorKey,
                    static_cast<unsigned>(hr));
                roundly::log::global_logger().log(roundly::log::LogLevel::Warn, "render", msg);
                if (pipe.effectiveTier == roundly::RenderTier::T3_LiveExact) {
                    RefreshBackdropAndRender(pipe, false);
                }
                continue;
            }
            if (job.topologyEpoch != m_topologyEpoch ||
                job.monitorKey != pipe.monitorKey ||
                job.wallpaperGeneration != pipe.wallpaperGeneration + 1 ||
                job.edge != pipe.edge ||
                job.widthPx != pipe.renderer.Width() ||
                job.heightPx != pipe.renderer.Height() ||
                !EqualRect(&job.monitorRect, &pipe.monitorRect)) {
                char msg[192]{};
                std::snprintf(
                    msg,
                    sizeof(msg),
                    "Discarding stale wallpaper prep key=0x%08X jobEpoch=%llu curEpoch=%llu jobGen=%llu curGen=%llu rectMatch=%d",
                    pipe.monitorKey,
                    static_cast<unsigned long long>(job.topologyEpoch),
                    static_cast<unsigned long long>(m_topologyEpoch),
                    static_cast<unsigned long long>(job.wallpaperGeneration),
                    static_cast<unsigned long long>(pipe.wallpaperGeneration),
                    EqualRect(&job.monitorRect, &pipe.monitorRect) ? 1 : 0);
                roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", msg);
                continue;
            }
            if (cpu.lightweight && !AllPipelinesLightTier()) {
                // Tier became T2 while lightweight analysis job was in flight: request full decode.
                RequestBackdropPrep(pipe, false);
                continue;
            }

            roundly::render::BakedWallpaper oldWp = pipe.renderer.CurrentWallpaper();
            const roundly::render::UvRect oldUv =
                roundly::render::WallpaperBaker::ComputeStripUvRect(oldWp, pipe.edge, pipe.renderer.Width(), pipe.renderer.Height());
            const roundly::render::UvRect oldMicaUv = oldWp.isPreCroppedStrip
                ? oldWp.monitorBackdropUv
                : roundly::render::WallpaperBaker::ComputeMicaUvRect(oldWp, pipe.edge, pipe.renderer.Width(), pipe.renderer.Height());

            roundly::render::BakedWallpaper newWp{};
            const double uploadStartMs = worker_qpc_ms();
            HRESULT upHr = S_OK;
            if (m_opt.testWallpaperPath.empty()) {
                upHr = roundly::render::WallpaperBaker::UploadCpuBackdropToGpu(m_sharedDevice.get(), cpu, newWp);
            } else {
                // Readiness tests control only the prep delay. Reuse a backdrop created before
                // the pipe opened so driver upload stalls cannot move Present past the deadline.
                newWp = m_testBackdrop;
            }
            const double uploadMs = worker_qpc_ms() - uploadStartMs;
            if (FAILED(upHr)) {
                char msg[128]{};
                std::snprintf(msg, sizeof(msg), "Wallpaper GPU upload failed key=0x%08X hr=0x%08X; keeping previous backdrop", pipe.monitorKey, static_cast<unsigned>(upHr));
                roundly::log::global_logger().log(roundly::log::LogLevel::Warn, "render", msg);
                HandleDeviceLostIfNeeded(pipe.renderer, upHr);
                continue;
            }
            newWp.timings = cpu.timings;
            newWp.timings.uploadMs = uploadMs;
            if (!roundly::render::WallpaperBaker::ShouldReplaceBackdrop(pipe.renderer.CurrentWallpaper(), newWp)) {
                char msg[160]{};
                std::snprintf(
                    msg,
                    sizeof(msg),
                    "Wallpaper degraded prep rejected key=0x%08X synthetic=%d; keeping previous backdrop",
                    pipe.monitorKey,
                    newWp.isSyntheticFallback ? 1 : 0);
                roundly::log::global_logger().log(roundly::log::LogLevel::Warn, "render", msg);
                if (pipe.effectiveTier == roundly::RenderTier::T3_LiveExact) {
                    RefreshBackdropAndRender(pipe, false);
                }
                continue;
            }

            // R33: never feed an already lit visible frame back through the glass shader.
            // If a wallpaper change interrupts a fade, switch the raw backdrop atomically and
            // record the fallback instead of capturing a double-lit strip.
            bool interruptedCrossfade = false;
            if (pipe.crossfading) {
                interruptedCrossfade = true;
                pipe.renderer.ClearCrossfade();
                pipe.prevWallpaper = {};
                pipe.crossfading = false;
                pipe.crossfadeStartQpc = 0u;
                pipe.crossfadeDurationQpc = 0u;
                pipe.deadlines.crossfade = 0u;
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Info,
                    "render",
                    "Wallpaper crossfade interrupted; atomic raw-backdrop fallback");
            }

            pipe.renderer.SetBakedWallpaper(std::move(newWp), pipe.edge);
            pipe.lastSignature = pipe.renderer.CurrentWallpaper().signature;
            ++pipe.wallpaperGeneration;
            pipe.idleReleased = false;
            BuildPipelineAnalysis(pipe);
            pipe.effectiveTier = EffectiveRenderTierForPipeline(pipe);
            EnqueueAnalysisChanged(pipe, roundly::kWallpaperImageChanged);

            const auto& applied = pipe.renderer.CurrentWallpaper();
            char timingMsg[352]{};
            std::snprintf(
                timingMsg,
                sizeof(timingMsg),
                "WallpaperPrepApplied key=0x%08X gen=%llu decode=%.2fms resize=%.2fms analysis=%.2fms blur=%.2fms upload=%.2fms scratch=%lluB peak=%lluB roi=%d overview=%d blockFallback=%d diskCache=%d lightweight=%d",
                pipe.monitorKey,
                static_cast<unsigned long long>(pipe.wallpaperGeneration),
                applied.timings.decodeMs,
                applied.timings.resizeMs,
                applied.timings.analysisMs,
                applied.timings.blurMs,
                applied.timings.uploadMs,
                static_cast<unsigned long long>(applied.timings.scratchBytes),
                static_cast<unsigned long long>(applied.timings.peakScratchBytes),
                applied.timings.usedRoiDecode ? 1 : 0,
                applied.timings.usedOverview ? 1 : 0,
                applied.timings.usedBlockFallback ? 1 : 0,
                applied.timings.usedDiskCache ? 1 : 0,
                applied.isLightweight ? 1 : 0);
            roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", timingMsg);

            if (applied.isLightweight &&
                (pipe.effectiveTier == roundly::RenderTier::T2_BakedExact || pipe.effectiveTier == roundly::RenderTier::T3_LiveExact) &&
                m_config.enabled != 0) {
                RequestBackdropPrep(pipe, false);
            }
            if (interruptedCrossfade) {
                MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Backdrop));
                RefreshBackdropAndRender(pipe);
            } else {
                StartCrossfadeOrRefresh(pipe, std::move(oldWp), oldUv, oldMicaUv);
                // The crossfade branch does not bind a source by itself. Bind it even when no
                // Prepare is waiting; non-crossfade branches already refreshed above.
                if (pipe.crossfading || pipe.surfaceLifecycle.pending_ready()) {
                    MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Backdrop) |
                                     static_cast<uint32_t>(roundly::WorkerDirtyFlag::Source));
                    RefreshBackdropAndRender(pipe, false);
                }
            }
            cpu = {};
            if (!m_prep.HasActive() && !m_prep.HasPending() && !HasAnyCrossfade()) {
                trim_dxgi_device(m_sharedDevice.get());
            }
        }
    }

    void ScheduleTopologyCheck() {
        const ULONGLONG now = GetTickCount64();
        if (!m_topologyCheckScheduled || m_topologyCheckDeadline == 0 || m_topologyCheckDeadline > now + 400ULL) {
            m_topologyCheckDeadline = now + 400ULL;
        }
        m_topologyCheckScheduled = true;
    }

    void ReconcileTopologyAndStale() {
        m_topologyCheckScheduled = false;
        m_topologyCheckDeadline = 0;

        // P0-F2: detect DXGI adapter / output topology changes via IDXGIFactory1::IsCurrent().
        if (m_sharedFactory && !m_sharedFactory->IsCurrent()) {
            const HRESULT devReason = m_sharedDevice ? m_sharedDevice->GetDeviceRemovedReason() : S_OK;
            if (FAILED(devReason)) {
                MonitorPipeline* primary = GetPrimaryPipeline();
                if (primary) {
                    HandleDeviceLostIfNeeded(primary->renderer, devReason);
                } else {
                    m_deviceLostExit = true;
                    g_stopRequested.store(true, std::memory_order_release);
                    if (HANDLE ev = g_stopEvent.load(std::memory_order_acquire)) {
                        SetEvent(ev);
                    }
                }
                return;
            }
            winrt::com_ptr<IDXGIFactory1> freshFactory;
            if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(freshFactory.put()))) && freshFactory) {
                m_sharedFactory = std::move(freshFactory);
            }
            winrt::com_ptr<IDXGIAdapter1> prefAdapter;
            DXGI_ADAPTER_DESC1 prefDesc{};
            if (SUCCEEDED(roundly::render::GlassRenderer::SelectPreferredAdapter(prefAdapter, &prefDesc)) &&
                (m_sharedAdapterLuid.LowPart != 0u || m_sharedAdapterLuid.HighPart != 0) &&
                (prefDesc.AdapterLuid.LowPart != m_sharedAdapterLuid.LowPart ||
                 prefDesc.AdapterLuid.HighPart != m_sharedAdapterLuid.HighPart)) {
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Warn,
                    "render",
                    "DXGI preferred adapter changed (factory not current); exiting with code 3 for daemon restart");
                roundly::log::global_logger().flush();
                m_deviceLostExit = true;
                g_stopRequested.store(true, std::memory_order_release);
                if (HANDLE ev = g_stopEvent.load(std::memory_order_acquire)) {
                    SetEvent(ev);
                }
                return;
            }
            roundly::log::global_logger().log(
                roundly::log::LogLevel::Info,
                "render",
                "DXGI factory invalidated (outputs/modes changed); refreshed factory and re-applied SDR color space");
            for (auto& [key, pipePtr] : m_pipelines) {
                (void)key;
                if (!pipePtr) continue;
                configure_swapchain_sdr_colorspace(pipePtr->renderer.SwapChain());
                pipePtr->refreshHz = query_display_refresh_hz(pipePtr->monitorRect);
            }
        }

        const auto monitors = roundly::render::WallpaperBaker::EnumerateDisplayMonitors();
        std::vector<uint32_t> enumKeys;
        enumKeys.reserve(monitors.size());
        for (const auto& m : monitors) {
            enumKeys.push_back(m.monitorKey);
        }
        if (enumKeys != m_knownMonitorKeys) {
            m_knownMonitorKeys = enumKeys;
            ++m_topologyEpoch;
            m_prep.InvalidateTopology(m_topologyEpoch);
            for (auto& [key, pipe] : m_pipelines) {
                (void)key;
                if (!pipe) continue;
                pipe->pointerState.reset();
                pipe->scene.cancel_transition();
                pipe->deadlines.pointer = 0u;
                pipe->deadlines.motion = 0u;
                MarkDirty(*pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Layout));
            }
            char msg[128]{};
            std::snprintf(
                msg,
                sizeof(msg),
                "Display topology changed epoch=%llu monitors=%zu",
                static_cast<unsigned long long>(m_topologyEpoch),
                enumKeys.size());
            roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", msg);
        }

        std::vector<uint32_t> pipeKeys;
        pipeKeys.reserve(m_pipelines.size());
        for (const auto& [key, pipePtr] : m_pipelines) {
            (void)pipePtr;
            pipeKeys.push_back(key);
        }
        uint32_t actualPrimaryKey = 0;
        for (const auto& m : monitors) {
            if (m.isPrimary) {
                actualPrimaryKey = m.monitorKey;
                break;
            }
        }
        const uint32_t resolvedPrimary = roundly::render::WallpaperBaker::ResolvePrimaryMonitorKey(
            m_primaryMonitorKey, actualPrimaryKey, enumKeys, m_opt.monitorExplicit);
        if (resolvedPrimary != m_primaryMonitorKey) {
            char msg[128]{};
            std::snprintf(
                msg,
                sizeof(msg),
                "Primary monitor changed 0x%08X -> 0x%08X explicit=%d",
                m_primaryMonitorKey,
                resolvedPrimary,
                m_opt.monitorExplicit ? 1 : 0);
            roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", msg);
            m_primaryMonitorKey = resolvedPrimary;
        }
        const auto rec = roundly::render::WallpaperBaker::ReconcileMonitorTopology(
            pipeKeys, enumKeys, m_primaryMonitorKey);
        if (rec.primaryReassigned) {
            m_primaryMonitorKey = rec.primaryKey;
        }

        const ULONGLONG now = GetTickCount64();
        bool needReschedule = false;
        for (uint32_t staleKey : rec.staleKeys) {
            auto it = m_staleFirstSeen.find(staleKey);
            if (it == m_staleFirstSeen.end()) {
                m_staleFirstSeen[staleKey] = now;
                needReschedule = true;
                continue;
            }
            if (now >= it->second && (now - it->second) >= 500ULL) {
                auto pit = m_pipelines.find(staleKey);
                if (pit != m_pipelines.end()) {
                    uint64_t removedGeneration = 0;
                    if (pit->second) {
                        removedGeneration = pit->second->wallpaperGeneration;
                        pit->second->wgc.Stop();
                        pit->second->crossfading = false;
                        pit->second->crossfadeStartQpc = 0u;
                        pit->second->crossfadeDurationQpc = 0u;
                        pit->second->prevWallpaper = {};
                    }
                    m_prep.CancelMonitor(staleKey);
                    m_pipelines.erase(pit);
                    RefreshAggregateLiveWallpaperFlag();
                    trim_dxgi_device(m_sharedDevice.get());
                    NotifyWallpaperAnalysisChanged(
                        staleKey,
                        removedGeneration,
                        roundly::kWallpaperMonitorRemoved | roundly::kWallpaperSurfaceInvalidated);
                    char msg[160]{};
                    std::snprintf(
                        msg,
                        sizeof(msg),
                        "Removed stale MonitorPipeline key=0x%08X after confirmed detach; active=%zu staleRemoved=1 primary=0x%08X",
                        staleKey,
                        m_pipelines.size(),
                        m_primaryMonitorKey);
                    roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", msg);
                }
                m_staleFirstSeen.erase(it);
            } else {
                needReschedule = true;
            }
        }
        for (auto it = m_staleFirstSeen.begin(); it != m_staleFirstSeen.end();) {
            if (std::find(rec.staleKeys.begin(), rec.staleKeys.end(), it->first) == rec.staleKeys.end()) {
                it = m_staleFirstSeen.erase(it);
            } else {
                ++it;
            }
        }
        {
            char msg[160]{};
            std::snprintf(
                msg,
                sizeof(msg),
                "Topology reconcile active=%zu stale=%zu pendingStale=%zu primary=0x%08X",
                rec.activeKeys.size(),
                rec.staleKeys.size(),
                m_staleFirstSeen.size(),
                m_primaryMonitorKey);
            roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", msg);
        }
        if (needReschedule) {
            m_topologyCheckScheduled = true;
            m_topologyCheckDeadline = now + 500ULL;
        }
    }

    void ProcessIdleGpuRelease() {
        if (m_config.enabled != 0 && !AllPipelinesLightTier()) {
            return;
        }
        if (HasAnyCrossfade() || m_prep.HasPending() || m_prep.HasActive()) {
            return;
        }
        const uint64_t nowQpc = worker_qpc_now();
        for (const auto& [key, pipe] : m_pipelines) {
            (void)key;
            if (pipe && (pipe->dirtyFlags != 0u || pipe->deadlines.nearest() != 0u ||
                         pipe->pointerState.active(nowQpc))) {
                return;
            }
        }
        const ULONGLONG now = GetTickCount64();
        const uint64_t threshold = std::max<uint64_t>(100ULL, static_cast<uint64_t>(m_opt.idleReleaseMs));
        if (now < m_lastActivityTick || static_cast<uint64_t>(now - m_lastActivityTick) < threshold) {
            return;
        }
        bool anyReleased = false;
        for (auto& [key, pipePtr] : m_pipelines) {
            (void)key;
            if (!pipePtr || pipePtr->idleReleased) continue;
            pipePtr->wgc.Stop();
            pipePtr->wgcGateQpc = 0u;
            pipePtr->hasWgcCapture = false;
            pipePtr->renderer.ReleaseIdleGpuResources();
            pipePtr->idleReleased = true;
            anyReleased = true;
            char msg[128]{};
            std::snprintf(msg, sizeof(msg), "Idle GPU backdrop release key=0x%08X idleMs=%llu", pipePtr->monitorKey, static_cast<unsigned long long>(now - m_lastActivityTick));
            roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", msg);
        }
        if (anyReleased) {
            trim_dxgi_device(m_sharedDevice.get());
        }
    }

    bool UpdateLiveWallpaperState() {
        bool anyChanged = false;
        for (auto& [key, pipePtr] : m_pipelines) {
            (void)key;
            if (!pipePtr) continue;
            const bool nextLive =
                (roundly::find_live_wallpaper_hwnd_for_rect(pipePtr->monitorRect) != nullptr);
            if (nextLive == pipePtr->liveWallpaperDetected) {
                continue;
            }
            pipePtr->liveWallpaperDetected = nextLive;
            anyChanged = true;
            BuildPipelineAnalysis(*pipePtr);
            pipePtr->effectiveTier = EffectiveRenderTierForPipeline(*pipePtr);
            EnqueueAnalysisChanged(*pipePtr, roundly::kWallpaperLiveChanged);
        }
        RefreshAggregateLiveWallpaperFlag();
        return anyChanged;
    }

    void ReloadChangedWallpapers() {
        const bool wasLiveAny = m_liveWallpaperDetected;
        const bool liveChanged = UpdateLiveWallpaperState();
        if (wasLiveAny && !m_liveWallpaperDetected) {
            ScheduleLiveWallpaperReprobe();
        }

        for (auto& [key, pipePtr] : m_pipelines) {
            (void)key;
            if (!pipePtr) continue;
            MonitorPipeline& pipe = *pipePtr;

            // Never stomp an active T3 WGC live-wallpaper capture with a static wallpaper
            // bake when a live wallpaper host triggers WallpaperChanged / registry updates.
            if (pipe.effectiveTier == roundly::RenderTier::T3_LiveExact &&
                (pipe.wgc.IsCapturingValid() || pipe.liveWallpaperDetected)) {
                roundly::render::WallpaperSignature curSig{};
                if (roundly::render::WallpaperBaker::QueryCurrentWallpaperSignatureForRect(pipe.monitorRect, curSig)) {
                    pipe.lastSignature = curSig;
                }
                if (!pipe.wgc.IsCapturingValid() || liveChanged) {
                    RefreshBackdropAndRender(pipe);
                }
                continue;
            }

            roundly::render::WallpaperSignature curSig{};
            if (!m_opt.testForceReload &&
                roundly::render::WallpaperBaker::QueryCurrentWallpaperSignatureForRect(pipe.monitorRect, curSig) &&
                curSig == pipe.lastSignature) {
                if (liveChanged) {
                    RefreshBackdropAndRender(pipe);
                }
                continue;
            }

            // Async CPU preparation: keep render/IPC loop responsive (Ping answered during decode).
            RequestBackdropPrep(pipe, ShouldUseLightweightPrep(pipe));
        }
        ScheduleTopologyCheck();
    }

    void StepCrossfades() {
        const uint64_t nowQpc = worker_qpc_now();
        const bool systemAnimations = query_system_animations_enabled() &&
            roundly::decode_motion_profile(m_config.activePresetIndex) != roundly::MotionProfile::Instant;
        const bool systemSaver = query_battery_saver_active();
        const bool systemHighContrast = query_high_contrast_active();
        for (auto& [key, pipePtr] : m_pipelines) {
            (void)key;
            if (!pipePtr || !pipePtr->crossfading) continue;
            MonitorPipeline& pipe = *pipePtr;

            pipe.effectiveTier = EffectiveRenderTierForPipeline(pipe);
            const uint64_t elapsedQpc = nowQpc > pipe.crossfadeStartQpc ? nowQpc - pipe.crossfadeStartQpc : 0u;
            const uint64_t elapsedMs = static_cast<uint64_t>(static_cast<long double>(elapsedQpc) * 1000.0L /
                                                            static_cast<long double>(m_qpcHz));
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
                static_cast<uint32_t>(std::min<uint64_t>(elapsedMs, 0xFFFFFFFFULL)),
                static_cast<uint32_t>(kCrossfadeDurationMs));
            if (completeNow) {
                pipe.renderer.ClearCrossfade();
                pipe.prevWallpaper = {};
                pipe.crossfading = false;
                pipe.crossfadeStartQpc = 0u;
                pipe.crossfadeDurationQpc = 0u;
                pipe.deadlines.crossfade = 0u;
                MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Backdrop));
            } else {
                const float alpha = CrossfadeAlpha(pipe, nowQpc);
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
                    alpha,
                    pipe.prevWallpaper.blurredSrv.get(),
                    pipe.prevWallpaper.micaSrv.get(),
                    prevMicaUv);
                MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Crossfade));
                const uint64_t end = pipe.crossfadeStartQpc + pipe.crossfadeDurationQpc;
                const uint64_t next = roundly::worker_next_frame_deadline(
                    nowQpc, nowQpc, true, m_qpcHz, pipe.refreshHz);
                pipe.deadlines.crossfade = std::min(end, next);
            }
        }
    }

    void EnqueueSurfaceState(MonitorPipeline& pipe, roundly::SurfaceStateKind kind) {
        // Bind acknowledgements to Prepare, never to the last motion message.
        const auto& source = pipe.surfaceLifecycle.source();
        roundly::RoundlySurfaceStatePayload st{};
        st.monitorKey = pipe.monitorKey;
        st.epoch = source.epoch;
        st.generation = source.generation;
        st.state = static_cast<uint32_t>(kind);
        st.transitionId = source.transitionId;
        if (!roundly::is_valid_surface_state(st)) return;
        const char* stateName = "unknown";
        switch (kind) {
            case roundly::SurfaceStateKind::Ready: stateName = "ready"; break;
            case roundly::SurfaceStateKind::Failed: stateName = "failed"; break;
            case roundly::SurfaceStateKind::Released: stateName = "released"; break;
            case roundly::SurfaceStateKind::Prepare: stateName = "prepare"; break;
            default: break;
        }
        char msg[256]{};
        std::snprintf(msg, sizeof(msg),
            "[MOTION] Surface send key=0x%08X epoch=%u generation=%u transition=%llu state=%s",
            pipe.monitorKey, st.epoch, st.generation,
            static_cast<unsigned long long>(st.transitionId), stateName);
        roundly::log::global_logger().log(roundly::log::LogLevel::Info, "render", msg);
        m_daemonNotifier.EnqueueSurfaceState(st);
    }

    // Resize and backdrop preparation can touch D3D resources. Keep them out
    // of the IPC handler and coalesce all pending measurements per monitor.
    void ProcessPendingLayouts() {
        for (auto it = m_pendingLayouts.begin(); it != m_pendingLayouts.end();) {
            const auto& layout = it->second;
            auto existing = m_pipelines.find(it->first);
            if (existing != m_pipelines.end() && existing->second) {
                auto& pipe = *existing->second;
                const auto due = pipe.lastPresentQpc +
                    roundly::worker_frame_period_qpc(m_qpcHz, pipe.refreshHz);
                if (pipe.hasPresented && !pipe.surfaceLifecycle.pending_ready() && worker_qpc_now() < due) {
                    pipe.deadlines.frameGate = due;
                    ++it;
                    continue;
                }
            }
            auto* pipe = existing != m_pipelines.end() ? existing->second.get() : nullptr;
            const auto edge = static_cast<roundly::TaskbarEdge>(layout.edge);
            // Avoid enumerating monitors and reconfiguring the backdrop for
            // every moving native button on an unchanged surface.
            if (!pipe || pipe->renderer.Width() != layout.widthPx ||
                pipe->renderer.Height() != layout.heightPx || pipe->edge != edge) {
                pipe = GetOrCreatePipeline(it->first, layout.widthPx, layout.heightPx, edge, true, false);
            }
            if (pipe) {
                pipe->hasExplicitLayout = true;
                pipe->scene.queue_layout(layout);
                pipe->deadlines.frameGate = 0u;
                MarkDirty(*pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Layout));
                if (!pipe->hasFrameSource || pipe->frameSource == WorkerFrameSource::Transparent ||
                    pipe->idleReleased || pipe->frameSourceGeneration != pipe->wallpaperGeneration) {
                    RefreshBackdropAndRender(*pipe, false);
                }
            }
            it = m_pendingLayouts.erase(it);
        }
    }

    void ProcessPendingTimersAndCrossfades() {
        if (m_wallpaperDebouncePending && GetTickCount64() >= m_wallpaperDebounceDeadline) {
            m_wallpaperDebouncePending = false;
            ReloadChangedWallpapers();
        }
        if (m_topologyCheckScheduled && m_topologyCheckDeadline != 0 && GetTickCount64() >= m_topologyCheckDeadline) {
            ReconcileTopologyAndStale();
        }
        if (m_liveReprobeRemaining > 0u && m_liveReprobeDeadline != 0ULL &&
            GetTickCount64() >= m_liveReprobeDeadline) {
            --m_liveReprobeRemaining;
            m_liveReprobeDeadline = (m_liveReprobeRemaining > 0u) ? (GetTickCount64() + 1000ULL) : 0ULL;
            const bool changed = UpdateLiveWallpaperState();
            bool anyAttached = false;
            for (auto& [key, pipePtr] : m_pipelines) {
                (void)key;
                if (!pipePtr) continue;
                if (pipePtr->liveWallpaperDetected ||
                    (changed && pipePtr->effectiveTier == roundly::RenderTier::T3_LiveExact)) {
                    RefreshBackdropAndRender(*pipePtr, false);
                    if (pipePtr->wgc.IsCapturingValid()) {
                        anyAttached = true;
                    }
                }
            }
            if (anyAttached) {
                m_liveReprobeRemaining = 0u;
                m_liveReprobeDeadline = 0ULL;
            }
        }
        ProcessPendingLayouts();
        ProcessCompletedPreps();
        StepCrossfades();
        const uint64_t nowQpc = worker_qpc_now();
        for (auto& [key, pipePtr] : m_pipelines) {
            (void)key;
            if (!pipePtr) continue;
            MonitorPipeline& pipe = *pipePtr;
            if (pipe.deadlines.motion && pipe.deadlines.motion <= nowQpc) {
                pipe.deadlines.motion = 0u;
                MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Motion));
            }
            if (pipe.deadlines.pointer && pipe.deadlines.pointer <= nowQpc) {
                pipe.deadlines.pointer = 0u;
                MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Pointer));
            }
            if (pipe.deadlines.frameGate && pipe.deadlines.frameGate <= nowQpc) {
                pipe.deadlines.frameGate = 0u;
            }
            if (pipe.wgcGateQpc && pipe.wgcGateQpc <= nowQpc) {
                pipe.wgcGateQpc = 0u;
            }
            if (m_config.enabled != 0 &&
                pipe.effectiveTier == roundly::RenderTier::T3_LiveExact &&
                pipe.wgc.IsCapturing()) {
                if (HANDLE wEv = pipe.wgc.FrameEvent()) {
                    ResetEvent(wEv);
                }
                if (!pipe.wgc.IsCapturingValid()) {
                    pipe.wgc.Stop();
                    trim_dxgi_device(m_sharedDevice.get());
                    pipe.wgcGateQpc = 0u;
                    pipe.hasWgcCapture = false;
                    UpdateLiveWallpaperState();
                    if (!pipe.liveWallpaperDetected) {
                        ScheduleLiveWallpaperReprobe();
                    }
                    RefreshBackdropAndRender(pipe, false);
                } else {
                    const bool batterySaver = query_battery_saver_active() ||
                        (pipe.hasAppearance && (pipe.appearance.flags & roundly::kAppearanceSaver) != 0u);
                    const bool motionOrHoverActive =
                        pipe.pointerState.active(nowQpc) ||
                        pipe.deadlines.motion != 0u ||
                        pipe.deadlines.pointer != 0u ||
                        pipe.deadlines.style != 0u ||
                        pipe.styleTransition.active(nowQpc);
                    const uint32_t targetWgcIntervalMs =
                        roundly::render::ComputeWgcMinUpdateIntervalMs(motionOrHoverActive, batterySaver);
                    pipe.wgc.SetMinUpdateIntervalMs(targetWgcIntervalMs);

                    if (pipe.wgc.HasPendingFrame()) {
                        // P0-F2: pace WGC updates against lastWgcCaptureQpc (independent of 120Hz lastPresentQpc)
                        // so 120Hz hover/motion frames never starve WGC live-wallpaper updates.
                        const uint64_t wgcPeriod = roundly::motion_ms_to_qpc(targetWgcIntervalMs, m_qpcHz);
                        const bool frameDue = !pipe.hasWgcCapture || !pipe.wgc.HasFrame() ||
                            pipe.lastWgcCaptureQpc > nowQpc || (nowQpc - pipe.lastWgcCaptureQpc) >= wgcPeriod;
                        if (frameDue) {
                            pipe.wgcGateQpc = 0u;
                            RefreshBackdropAndRender(pipe, false);
                        } else {
                            pipe.wgcGateQpc = pipe.lastWgcCaptureQpc + wgcPeriod;
                        }
                    }
                }
            }
            UpdateStyleTransition(pipe, nowQpc);
            UpdateSourceLifecycle(pipe, nowQpc);
            if (pipe.dirtyFlags != 0u) {
                // Cold-start readiness bypasses the refresh gate for minimum first-frame latency.
                // Already-settled same-source updates stay refresh-gated to avoid Present storms.
                const bool forceReadyPresent =
                    pipe.surfaceLifecycle.pending_ready() &&
                    !(pipe.hasSettledSource &&
                      pipe.surfaceLifecycle.active_transition_id() != 0u &&
                      pipe.hasFrameSource &&
                      pipe.frameSource == pipe.settledSource);
                PresentPipeline(pipe, nowQpc, forceReadyPresent);
            }
        }
        ProcessIdleGpuRelease();
    }

    // Set up the correct backdrop and mark the pipeline dirty. When presentNow is false the
    // caller (IPC handler) returns Ack immediately and the render loop presents on its next tick;
    // a synchronous Present inside the IPC handler can stall message delivery (LayoutUpdate /
    // Prepare / Ready) for a frame or longer and delay motion surface readiness.
    void RefreshBackdropAndRender(MonitorPipeline& pipe, bool presentNow = true) {
        if (m_inRefreshBackdrop) {
            return;
        }
        m_inRefreshBackdrop = true;
        struct RefreshGuard {
            bool& flag;
            ~RefreshGuard() { flag = false; }
        } guard{ m_inRefreshBackdrop };
        const uint64_t nowQpc = worker_qpc_now();
        const auto clearTransparent = [&]() {
            const bool wasPresented = pipe.presentedTracker.has_presented();
            pipe.presentedTracker.invalidate_without_bump();
            SetFrameSource(pipe, WorkerFrameSource::Transparent, pipe.wallpaperGeneration);
            const HRESULT hr = pipe.renderer.ClearTransparent(true);
            HandleDeviceLostIfNeeded(pipe.renderer, hr);
            if (SUCCEEDED(hr) && !m_deviceLostExit) NotePresented(pipe, nowQpc);
            if (wasPresented) {
                NotifyWallpaperAnalysisChanged(
                    pipe.monitorKey,
                    pipe.wallpaperGeneration,
                    roundly::kWallpaperSurfaceInvalidated);
            }
        };

        const auto stopWgcAndTrim = [&]() {
            const bool wasCapturing = pipe.wgc.IsCapturing();
            pipe.wgc.Stop();
            pipe.wgcGateQpc = 0u;
            pipe.hasWgcCapture = false;
            if (wasCapturing) {
                trim_dxgi_device(m_sharedDevice.get());
            }
        };

        if (m_config.enabled == 0) {
            stopWgcAndTrim();
            clearTransparent();
            return;
        }

        pipe.effectiveTier = EffectiveRenderTierForPipeline(pipe);
        if (pipe.effectiveTier == roundly::RenderTier::T2_BakedExact) {
            const auto& wpNow = pipe.renderer.CurrentWallpaper();
            if (!pipe.prepPending && (pipe.idleReleased || !wpNow.srv || wpNow.isLightweight)) {
                RequestBackdropPrep(pipe, false);
                if (pipe.prepPending) {
                    clearTransparent();
                    return;
                }
            }
        } else if (pipe.effectiveTier == roundly::RenderTier::T1_CompositionLive) {
            const auto& wpNow = pipe.renderer.CurrentWallpaper();
            if (!pipe.prepPending && (pipe.idleReleased || !wpNow.micaSrv)) {
                RequestBackdropPrep(pipe, true);
                if (pipe.prepPending) {
                    clearTransparent();
                    return;
                }
            }
        }
        if (pipe.effectiveTier == roundly::RenderTier::T0_Static ||
            pipe.effectiveTier == roundly::RenderTier::T1_CompositionLive) {
            stopWgcAndTrim();
            clearTransparent();
            return;
        }

        if (pipe.effectiveTier == roundly::RenderTier::T3_LiveExact) {
            if (pipe.crossfading) {
                pipe.renderer.ClearCrossfade();
                pipe.prevWallpaper = {};
                pipe.crossfading = false;
                pipe.crossfadeStartQpc = 0u;
                pipe.crossfadeDurationQpc = 0u;
                pipe.deadlines.crossfade = 0u;
            }
            // Do not start continuous WGC desktop capture for an unattached idle pipeline
            // (e.g. startup Ping-only health checks before Daemon/TAP sends a layout or appearance).
            if (!pipe.hasExplicitLayout && !pipe.hasAppearance) {
                stopWgcAndTrim();
                return;
            }
            const RECT stripRect = ComputeStripScreenRect(pipe);
            HWND targetHwnd = pipe.wgc.IsCapturingValid() ? pipe.wgc.TargetHwnd() : nullptr;
            if (!targetHwnd) {
                targetHwnd = roundly::find_live_wallpaper_hwnd_for_rect(pipe.monitorRect);
                const roundly::RenderTier prefTier = pipe.hasAppearance
                    ? static_cast<roundly::RenderTier>(pipe.appearance.material.preferredTier)
                    : static_cast<roundly::RenderTier>(m_config.baseMaterial.preferredTier);
                const bool explicitT3 =
                    (prefTier == roundly::RenderTier::T3_LiveExact) ||
                    (m_opt.forcedTier == roundly::RenderTier::T3_LiveExact);
                if (!targetHwnd && explicitT3) {
                    targetHwnd = WgcWindowBackdrop::FindWindowBehindTaskbar(stripRect);
                }
            }
            const bool batterySaver = query_battery_saver_active() ||
                (pipe.hasAppearance && (pipe.appearance.flags & roundly::kAppearanceSaver) != 0u);
            const bool motionOrHoverActive =
                pipe.pointerState.active(nowQpc) ||
                pipe.deadlines.motion != 0u ||
                pipe.deadlines.pointer != 0u ||
                pipe.deadlines.style != 0u ||
                pipe.styleTransition.active(nowQpc);
            const uint32_t targetWgcIntervalMs =
                roundly::render::ComputeWgcMinUpdateIntervalMs(motionOrHoverActive, batterySaver);
            const bool needBlurMips = material_needs_wgc_blur_mips(pipe.currentMaterial);

            winrt::com_ptr<ID3D11ShaderResourceView> liveSrv;
            winrt::com_ptr<ID3D11ShaderResourceView> liveBlurSrv;
            roundly::render::UvRect liveUv{};
            bool fallBackToStatic = false;
            if (targetHwnd && pipe.wgc.EnsureCapturingWindow(m_sharedDevice.get(), targetHwnd, targetWgcIntervalMs)) {
                const WgcFrameUpdateResult wgcRes = pipe.wgc.TryUpdateLatestFrame(
                    m_sharedDevice.get(), m_sharedContext.get(), stripRect, needBlurMips, liveSrv, liveBlurSrv, liveUv);
                if (wgcRes == WgcFrameUpdateResult::FrameUpdated) {
                    pipe.lastWgcCaptureQpc = nowQpc;
                    pipe.hasWgcCapture = true;
                    pipe.wgcGateQpc = 0u;
                    m_liveReprobeRemaining = 0u;
                    m_liveReprobeDeadline = 0ULL;
                    // GA-13: release unused static wallpaper GPU textures once T3 WGC is settled and live.
                    const auto& curWp = pipe.renderer.CurrentWallpaper();
                    if (curWp.texture || curWp.blurredTexture || curWp.micaTexture) {
                        roundly::render::BakedWallpaper semantic = curWp;
                        semantic.texture = nullptr;
                        semantic.srv = nullptr;
                        semantic.blurredTexture = nullptr;
                        semantic.blurredSrv = nullptr;
                        semantic.micaTexture = nullptr;
                        semantic.micaSrv = nullptr;
                        semantic.vramBytes = 0ULL;
                        semantic.blurredVramBytes = 0ULL;
                        semantic.micaVramBytes = 0ULL;
                        pipe.renderer.SetBakedWallpaper(std::move(semantic), pipe.edge);
                        trim_dxgi_device(m_sharedDevice.get());
                    }
                    pipe.renderer.SetCustomBackdrop(
                        liveSrv.get(), liveUv, RGB(0, 0, 0), false, liveBlurSrv.get(), nullptr);
                    SetFrameSource(pipe, WorkerFrameSource::WgcWindow, pipe.wallpaperGeneration);
                } else if (wgcRes == WgcFrameUpdateResult::SkippedUnchanged) {
                    // DirtyRegions() did not touch the taskbar strip: skip Copy/Mips/Present completely!
                    pipe.lastWgcCaptureQpc = nowQpc;
                    pipe.hasWgcCapture = true;
                    pipe.wgcGateQpc = 0u;
                    return;
                } else if (wgcRes == WgcFrameUpdateResult::NoFrame) {
                    // WGC session just started; wait for the first FrameArrived signal (~5-16 ms)
                    // rather than flashing the hidden static Windows wallpaper underneath.
                    return;
                } else {
                    fallBackToStatic = true;
                }
            } else {
                fallBackToStatic = true;
            }
            if (fallBackToStatic) {
                const bool hadWgc = pipe.wgc.IsCapturing() || pipe.hasWgcCapture;
                stopWgcAndTrim();
                if (hadWgc || pipe.liveWallpaperDetected) {
                    ScheduleLiveWallpaperReprobe();
                }
                const auto& wpNow = pipe.renderer.CurrentWallpaper();
                if (!pipe.prepPending && (pipe.idleReleased || !wpNow.srv || wpNow.isLightweight)) {
                    RequestBackdropPrep(pipe, false);
                    if (pipe.prepPending) {
                        clearTransparent();
                        return;
                    }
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
                    SetFrameSource(
                        pipe,
                        wp.isSyntheticFallback ? WorkerFrameSource::SyntheticFallback
                            : (wp.isSolidFallback ? WorkerFrameSource::SolidFallback : WorkerFrameSource::Wallpaper),
                        pipe.wallpaperGeneration);
                } else {
                    clearTransparent();
                    return;
                }
            }
        } else {
            stopWgcAndTrim();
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
                SetFrameSource(
                    pipe,
                    wp.isSyntheticFallback ? WorkerFrameSource::SyntheticFallback
                        : (wp.isSolidFallback ? WorkerFrameSource::SolidFallback : WorkerFrameSource::Wallpaper),
                    pipe.wallpaperGeneration);
            } else {
                clearTransparent();
                return;
            }
        }

        UpdateStyleTransition(pipe, nowQpc);
        UpdateSourceLifecycle(pipe, nowQpc);
        MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Backdrop));
        if (presentNow) {
            PresentPipeline(pipe, nowQpc);
        }
    }

    void RefreshAllPipelines() {
        const uint64_t nowQpc = worker_qpc_now();
        for (auto& [key, pipePtr] : m_pipelines) {
            (void)key;
            if (!pipePtr) continue;
            MonitorPipeline& pipe = *pipePtr;
            // R12: rebuild geometry/config without dropping daemon appearance. When an
            // appearance is active it is re-applied before the single render, so no
            // intermediate transparent frame is presented.
            if (!pipe.hasExplicitLayout) {
                pipe.renderer.SetConfigForPreview(m_config);
                pipe.hasUploadedShapes = false;
            }
            const roundly::GlassMaterialParams target = pipe.hasAppearance
                ? pipe.appearance.material : m_config.baseMaterial;
            BeginStyleTransition(pipe, target, nowQpc);
            pipe.effectiveTier = EffectiveRenderTierForPipeline(pipe);
            if (!system_motion_allowed_for_appearance(pipe.hasAppearance, pipe.appearance.flags)) {
                pipe.crossfading = false;
                pipe.crossfadeStartQpc = 0u;
                pipe.crossfadeDurationQpc = 0u;
                pipe.prevWallpaper = {};
                pipe.deadlines.crossfade = 0u;
                pipe.renderer.ClearCrossfade();
            }
            RefreshBackdropAndRender(pipe);
        }
    }

    struct RemoteSurfaceHandleGuard {
        DWORD targetPid = 0u;
        uint64_t handleValue = 0ull;
        bool armed = false;

        RemoteSurfaceHandleGuard(DWORD pid, uint64_t val) noexcept
            : targetPid(pid), handleValue(val), armed(pid != 0u && val != 0ull) {}
        ~RemoteSurfaceHandleGuard() noexcept { close_if_armed(); }
        RemoteSurfaceHandleGuard(const RemoteSurfaceHandleGuard&) = delete;
        RemoteSurfaceHandleGuard& operator=(const RemoteSurfaceHandleGuard&) = delete;

        void release() noexcept { armed = false; }

        void close_if_armed() noexcept {
            if (!armed || targetPid == 0u || handleValue == 0ull) return;
            armed = false;
            ScopedHandle hTarget(OpenProcess(PROCESS_DUP_HANDLE, FALSE, targetPid));
            if (!hTarget.valid()) return;
            HANDLE localDup = nullptr;
            if (DuplicateHandle(
                    hTarget.h,
                    reinterpret_cast<HANDLE>(static_cast<uintptr_t>(handleValue)),
                    GetCurrentProcess(),
                    &localDup,
                    0,
                    FALSE,
                    DUPLICATE_CLOSE_SOURCE) && localDup) {
                CloseHandle(localDup);
            }
        }
    };

    void HandleClientConnection(
        HANDLE hPipe,
        HANDLE ioEvent,
        HANDLE stopEvent,
        HANDLE nextConnectEvent = nullptr) {
        roundly::RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        WorkerClientMessageReader reader;
        // Guarantee any pending overlapped ReadFile on stack-local reader.ov is cancelled
        // and completed before HandleClientConnection exits on any path.
        struct ReaderCancelGuard {
            HANDLE pipe = INVALID_HANDLE_VALUE;
            WorkerClientMessageReader* r = nullptr;
            ~ReaderCancelGuard() noexcept {
                if (r && r->pending && pipe && pipe != INVALID_HANDLE_VALUE) {
                    CancelIoEx(pipe, &r->ov);
                    DWORD dummy = 0u;
                    GetOverlappedResult(pipe, &r->ov, &dummy, TRUE);
                    r->pending = false;
                }
            }
        } readerGuard{ hPipe, &reader };

        DWORD clientPid = 0;
        const bool sameUserSession = roundly::ipc_verify_client_same_user_and_session(hPipe, &clientPid);
        const bool strictPipe = (m_opt.pipeName == roundly::kRenderPipeName);
        const bool clientRoleOk = sameUserSession &&
            (!strictPipe || roundly::ipc_classify_peer_role(clientPid) == roundly::IpcPeerRole::Daemon);
        if (!clientRoleOk) {
            return;
        }

        uint32_t messagesSinceTick = 0u;
        // Anchor recvDeadline outside Wake/Timer iterations so WGC or pace timers
        // can never push the client idle deadline out forever.
        ULONGLONG recvDeadline = GetTickCount64() + roundly::kIpcServerClientTimeoutMs;
        while (!g_stopRequested.load(std::memory_order_acquire)) {
            if (!pipe_has_buffered_bytes(hPipe) || messagesSinceTick >= 16u) {
                ProcessPendingTimersAndCrossfades();
                messagesSinceTick = 0u;
            }
            const ULONGLONG recvNow = GetTickCount64();
            if (recvNow >= recvDeadline) {
                break;
            }
            // Persistent IPC clients use the same sub-ms clock as the outer
            // loop. Keep the coarse timeout only as a timer creation fallback.
            int64_t due100Ns = 0;
            HANDLE paceTimer = nullptr;
            ULONGLONG timerDeadline = 0u;
            if (ComputeNextWaitDue100Ns(due100Ns)) {
                LARGE_INTEGER due{};
                due.QuadPart = -due100Ns;
                if (due100Ns > 0 && m_paceTimer.h &&
                    SetWaitableTimer(m_paceTimer.h, &due, 0, nullptr, nullptr, FALSE)) {
                    paceTimer = m_paceTimer.h;
                } else {
                    timerDeadline = recvNow + ComputeWaitTimeoutMs();
                }
            }
            HANDLE wgcWakeHandles[MAXIMUM_WAIT_OBJECTS]{};
            DWORD wgcWakeCount = 0u;
            if (m_config.enabled != 0) {
                for (auto& [key, pipePtr] : m_pipelines) {
                    (void)key;
                    if (!pipePtr ||
                        pipePtr->effectiveTier != roundly::RenderTier::T3_LiveExact ||
                        !pipePtr->wgc.IsCapturing() ||
                        pipePtr->wgcGateQpc != 0u) {
                        continue;
                    }
                    if (HANDLE wEv = pipePtr->wgc.FrameEvent()) {
                        if (wgcWakeCount < MAXIMUM_WAIT_OBJECTS - 5u) {
                            wgcWakeHandles[wgcWakeCount++] = wEv;
                        }
                    }
                }
            }
            const auto recv = ov_recv_message_wakeable(
                hPipe,
                reader,
                ioEvent,
                stopEvent,
                m_prep.CompletionEvent(),
                recvDeadline,
                timerDeadline,
                paceTimer,
                wgcWakeHandles,
                wgcWakeCount,
                nextConnectEvent);
            if (paceTimer) CancelWaitableTimer(paceTimer);
            if (recv == WorkerClientRecvResult::Wake || recv == WorkerClientRecvResult::Timer) {
                ProcessPendingTimersAndCrossfades();
                messagesSinceTick = 0u;
                continue;
            }
            if (recv != WorkerClientRecvResult::Message) break;
            hdr = reader.header;
            payload = std::move(reader.payload);
            reader = {};
            m_lastActivityTick = GetTickCount64();
            recvDeadline = m_lastActivityTick + roundly::kIpcServerClientTimeoutMs;
            const ULONGLONG msgDeadline = GetTickCount64() + roundly::kIpcServerClientTimeoutMs;
            const auto msgType = static_cast<roundly::RoundlyIpcMsgType>(hdr.type);
            switch (msgType) {
                case roundly::RoundlyIpcMsgType::MotionCaps: {
                    roundly::log::global_logger().log(
                        roundly::log::LogLevel::Debug, "render", "[MOTION] Caps recv peer=daemon");
                    bool ok = true;
                    if (!payload.empty()) {
                        if (payload.size() == sizeof(roundly::RoundlyMotionCapsPayload)) {
                            roundly::RoundlyMotionCapsPayload peerCaps{};
                            std::memcpy(&peerCaps, payload.data(), sizeof(peerCaps));
                            ok = roundly::is_valid_motion_caps_payload(peerCaps);
                        } else {
                            ok = false;
                        }
                    }
                    if (ok) {
                        roundly::RoundlyMotionCapsPayload caps{};
                        caps.version = roundly::kMotionCapsVersion;
                        caps.flags = roundly::kMotionCapsFlagPlan |
                                     roundly::kMotionCapsFlagPointer |
                                     roundly::kMotionCapsFlagSurface;
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, &caps, sizeof(caps), ioEvent, stopEvent, msgDeadline);
                    } else {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                    }
                    break;
                }

                case roundly::RoundlyIpcMsgType::MotionPlan: {
                    bool ok = false;
                    if (payload.size() >= sizeof(roundly::RoundlyMotionPlanHeader) &&
                        payload.size() <= roundly::kMaxIpcPayloadBytes) {
                        roundly::RoundlyMotionPlanHeader header{};
                        std::memcpy(&header, payload.data(), sizeof(header));
                        if (header.count <= roundly::kMotionMaxPlanRecords) {
                            const uint32_t expected = roundly::motion_plan_wire_size(header.count);
                            if (expected != 0u && payload.size() == expected) {
                                std::vector<roundly::RoundlyMotionPlanRecord> records(header.count);
                                if (header.count > 0u) {
                                    std::memcpy(
                                        records.data(),
                                        payload.data() + sizeof(header),
                                        static_cast<size_t>(header.count) * sizeof(roundly::RoundlyMotionPlanRecord));
                                }
                                if (roundly::is_valid_motion_plan(
                                        header,
                                        records.empty() ? nullptr : records.data(),
                                        payload.size())) {
                                    uint32_t normKey = 0u;
                                    if (TryNormalizeMonitorKey(header.monitorKey, normKey)) {
                                        auto pit = m_pipelines.find(normKey);
                                        if (pit != m_pipelines.end() && pit->second) {
                                            MonitorPipeline& pipe = *pit->second;
                                            const auto& last = pipe.latestPlan;
                                            if (header.epoch > last.epoch ||
                                                (header.epoch == last.epoch && header.generation > last.generation &&
                                                 header.transitionId != last.transitionId)) {
                                                header.monitorKey = normKey;
                                                pipe.latestPlan = header;
                                                pipe.scene.queue_plan(header, std::move(records));
                                                MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Motion));
                                                ok = true;
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                    ov_send_message(hPipe, ok ? roundly::RoundlyIpcMsgType::Ack : roundly::RoundlyIpcMsgType::Error,
                        nullptr, 0, ioEvent, stopEvent, msgDeadline);
                    break;
                }

                case roundly::RoundlyIpcMsgType::MotionPointer: {
                    bool ok = false;
                    if (payload.size() == sizeof(roundly::RoundlyMotionPointerPayload)) {
                        roundly::RoundlyMotionPointerPayload pointer{};
                        std::memcpy(&pointer, payload.data(), sizeof(pointer));
                        if (roundly::is_valid_motion_pointer(pointer)) {
                            uint32_t normKey = 0u;
                            if (TryNormalizeMonitorKey(pointer.monitorKey, normKey)) {
                                auto pit = m_pipelines.find(normKey);
                                if (pit != m_pipelines.end() && pit->second) {
                                    MonitorPipeline& pipe = *pit->second;
                                    pointer.monitorKey = normKey;
                                    pipe.pendingPointer.post(pointer);
                                    MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Pointer));
                                    ok = true;
                                }
                            }
                        }
                    }
                    ov_send_message(hPipe, ok ? roundly::RoundlyIpcMsgType::Ack : roundly::RoundlyIpcMsgType::Error,
                        nullptr, 0, ioEvent, stopEvent, msgDeadline);
                    break;
                }

                case roundly::RoundlyIpcMsgType::SurfaceState: {
                    bool ok = false;
                    if (payload.size() == sizeof(roundly::RoundlySurfaceStatePayload)) {
                        roundly::RoundlySurfaceStatePayload st{};
                        std::memcpy(&st, payload.data(), sizeof(st));
                        if (roundly::is_valid_surface_state(st)) {
                            uint32_t normKey = 0u;
                            if (TryNormalizeMonitorKey(st.monitorKey, normKey)) {
                                auto pit = m_pipelines.find(normKey);
                                if (pit != m_pipelines.end() && pit->second) {
                                    MonitorPipeline& pipe = *pit->second;
                                    const auto kind = static_cast<roundly::SurfaceStateKind>(st.state);
                                    const uint64_t nowQpc = worker_qpc_now();
                                    if (kind == roundly::SurfaceStateKind::Prepare) {
                                        // Surface v2 and geometry-only updates never require
                                        // a legacy Ready. Only an explicit Prepare starts its clock.
                                        const auto& last = pipe.latestPlan;
                                        const bool prepared = last.epoch == st.epoch &&
                                            last.generation == st.generation && last.transitionId == st.transitionId &&
                                            pipe.surfaceLifecycle.source().transitionId != st.transitionId &&
                                            pipe.surfaceLifecycle.begin(st.epoch, st.generation, st.transitionId, nowQpc, m_qpcHz) &&
                                            pipe.surfaceLifecycle.prepare(nowQpc, m_qpcHz);
                                        if (prepared) {
                                            pipe.motionFailedSent = false;
                                            MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Source));
                                            char prepareMsg[256]{};
                                            std::snprintf(prepareMsg, sizeof(prepareMsg),
                                                "[MOTION] Prepare recv key=0x%08X epoch=%u generation=%u transition=%llu",
                                                pipe.monitorKey, st.epoch, st.generation,
                                                static_cast<unsigned long long>(st.transitionId));
                                            roundly::log::global_logger().log(
                                                roundly::log::LogLevel::Info, "render", prepareMsg);
                                            ok = true;
                                        }
                                    } else if (kind == roundly::SurfaceStateKind::Released) {
                                        ok = pipe.surfaceLifecycle.release(st.transitionId);
                                        if (ok) {
                                            if (pipe.surfaceLifecycle.active_transition_id() == 0u) {
                                                pipe.hasSettledSource = false;
                                                pipe.settledSource = WorkerFrameSource::None;
                                            }
                                            MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Source));
                                        } else {
                                            const bool superseded =
                                                (st.epoch < pipe.latestPlan.epoch) ||
                                                (st.epoch == pipe.latestPlan.epoch &&
                                                 pipe.latestPlan.generation != 0u &&
                                                 st.generation <= pipe.latestPlan.generation);
                                            if (superseded) {
                                                // Releasing an already superseded transition is cleanup,
                                                // not a protocol error: Ack idempotently without touching
                                                // the active surface so daemon render caps stay intact.
                                                ok = true;
                                            }
                                        }
                                    } else if (kind == roundly::SurfaceStateKind::Failed) {
                                        if (pipe.surfaceLifecycle.source().transitionId == st.transitionId ||
                                            pipe.surfaceLifecycle.active_transition_id() == st.transitionId) {
                                            if (pipe.surfaceLifecycle.source().transitionId == st.transitionId) {
                                                pipe.surfaceLifecycle.failed();
                                                pipe.motionFailedSent = true;
                                            }
                                            MarkDirty(pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Source) |
                                                             static_cast<uint32_t>(roundly::WorkerDirtyFlag::Layout));
                                            ok = true;
                                        }
                                    } else if (kind == roundly::SurfaceStateKind::Ready) {
                                        // Worker Ready is outbound after the first successful Present.
                                        // An inbound Ready is accepted only for the exact current plan identity.
                                        ok = pipe.latestPlan.epoch == st.epoch &&
                                              pipe.latestPlan.generation == st.generation &&
                                              pipe.latestPlan.transitionId == st.transitionId;
                                    }
                                }
                            }
                        }
                    }
                    ov_send_message(hPipe, ok ? roundly::RoundlyIpcMsgType::Ack : roundly::RoundlyIpcMsgType::Error,
                        nullptr, 0, ioEvent, stopEvent, msgDeadline);
                    break;
                }

                case roundly::RoundlyIpcMsgType::Ping: {
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                    break;
                }

                case roundly::RoundlyIpcMsgType::GetConfig: {
                    ov_send_message(
                        hPipe, roundly::RoundlyIpcMsgType::GetConfig, &m_config, sizeof(m_config), ioEvent, stopEvent, msgDeadline);
                    break;
                }

                case roundly::RoundlyIpcMsgType::SetConfig: {
                    if (payload.size() != sizeof(roundly::RoundlyConfigSnapshot)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    roundly::RoundlyConfigSnapshot incoming{};
                    std::memcpy(&incoming, payload.data(), sizeof(incoming));
                    if (incoming.protocolVersion != roundly::kProtocolVersion) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    roundly::migrate_config_snapshot(incoming);
                    if (!roundly::validate_config_snapshot(incoming)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    const bool styleSame = render_config_style_equal(m_config, incoming);
                    m_config = incoming;
                    // R12: repeated signal with the same effective style does not re-render.
                    if (!styleSame) {
                        RefreshAllPipelines();
                    }
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                    break;
                }

                case roundly::RoundlyIpcMsgType::ApplyPreset: {
                    if (payload.size() != sizeof(uint32_t)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    uint32_t presetIdx = 0;
                    std::memcpy(&presetIdx, payload.data(), sizeof(presetIdx));
                    const uint32_t schema = roundly::preset_schema(presetIdx);
                    if (schema == roundly::kPresetSchemaV4) {
                        const roundly::DecodedMaterialCode dm = roundly::decode_material_code(presetIdx);
                        if (!dm.valid || dm.isFutureSchema) {
                            ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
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
                            ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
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
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                    break;
                }

                case roundly::RoundlyIpcMsgType::LayoutUpdate: {
                    if (payload.size() != sizeof(roundly::RoundlyLayoutFrame)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    roundly::RoundlyLayoutFrame frame{};
                    std::memcpy(&frame, payload.data(), sizeof(frame));
                    if (!roundly::is_valid_layout_frame_geometry(frame)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }

                    uint32_t key = 0u;
                    if (!TryNormalizeMonitorKey(frame.monitorIndex, key) ||
                        (m_pendingLayouts.size() >= kMaxPipelines && !m_pendingLayouts.count(key))) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    m_pendingLayouts[key] = frame;
                    const auto existing = m_pipelines.find(key);
                    if (existing != m_pipelines.end() && existing->second) {
                        MarkDirty(*existing->second, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Layout));
                    }
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, nullptr, 0, ioEvent, stopEvent, msgDeadline);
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
                        roundly::ipc_get_named_pipe_client_pid(hPipe, targetPid);
                    }
                    const bool targetOk = targetPid != 0 &&
                        (strictPipe
                            ? roundly::ipc_process_same_user_and_session(targetPid) &&
                              roundly::ipc_image_name_equals(
                                  roundly::ipc_process_image_name(targetPid), L"explorer.exe")
                            : (m_opt.allowTestSurfaceTarget && targetPid == clientPid));
                    if (!targetOk) {
                        roundly::log::global_logger().log(roundly::log::LogLevel::Warn, "render", "Surface transfer rejected: target identity validation failed");
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    if ((reqW != 0 && reqW > roundly::kMaxLayoutDimensionPx) ||
                        (reqH != 0 && reqH > roundly::kMaxLayoutDimensionPx)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    uint32_t normalizedReqKey = 0;
                    if (reqMonKey != 0 && !TryNormalizeMonitorKey(reqMonKey, normalizedReqKey)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    HRESULT hrCreate = S_OK;
                    MonitorPipeline* pipe = GetOrCreatePipeline(
                        (reqMonKey != 0) ? normalizedReqKey : 0u,
                        reqW,
                        reqH,
                        roundly::TaskbarEdge::Bottom,
                        /*explicitLayout=*/false, /*deferBackdropPrep=*/false, &hrCreate);
                    if (!pipe) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }

                    // On re-transfer (e.g. daemon restart adopting live worker as owned=0, or
                    // TAP re-binding after reset), dwmcore can present transparent when a
                    // previously bound-and-released DCompositionCreateSurfaceHandle is reused.
                    // Mint a virgin DComp surface handle + rebind swapchain (<2 ms, keeping
                    // wallpaper/blur SRVs intact) and bump surfaceGeneration so TAP binds fresh.
                    if (pipe->surfaceTransferredOnce &&
                        pipe->lastTransferClientPid != 0 &&
                        pipe->lastTransferClientPid != clientPid &&
                        pipe->renderer.SwapChain() != nullptr) {
                        HANDLE freshHandle = nullptr;
                        const HRESULT hrFresh = DCompositionCreateSurfaceHandle(
                            COMPOSITIONOBJECT_ALL_ACCESS, nullptr, &freshHandle);
                        if (SUCCEEDED(hrFresh) && freshHandle) {
                            const HRESULT hrRebind = pipe->renderer.RebindCompositionSurfaceHandle(freshHandle);
                            if (SUCCEEDED(hrRebind)) {
                                configure_swapchain_sdr_colorspace(pipe->renderer.SwapChain());
                                pipe->localSurface.reset(freshHandle);
                                pipe->presentedTracker.set_surface_generation(
                                    m_surfaceGenRegistry.next_generation(pipe->monitorKey));
                                pipe->hasPresented = false;
                                MarkDirty(*pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Layout));
                                PresentPipeline(*pipe, worker_qpc_now(), /*force=*/true);
                            } else {
                                CloseHandle(freshHandle);
                            }
                        }
                    }

                    uint64_t dupHandleVal = 0;
                    HRESULT hrDup = DuplicateSurfaceForProcess(*pipe, targetPid, dupHandleVal);
                    if (FAILED(hrDup)) {
                        char dupErrMsg[160]{};
                        std::snprintf(dupErrMsg, sizeof(dupErrMsg), "Surface duplication failed: hr=0x%08X", static_cast<unsigned>(hrDup));
                        roundly::log::global_logger().log(roundly::log::LogLevel::Warn, "render", dupErrMsg);
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    RemoteSurfaceHandleGuard dupGuard(static_cast<DWORD>(targetPid), dupHandleVal);

                    roundly::RoundlySurfaceTransferPayload resp{};
                    resp.surfaceHandleValue = dupHandleVal;
                    resp.widthPx = pipe->renderer.Width();
                    resp.heightPx = pipe->renderer.Height();
                    resp.monitorIndex = (reqMonKey != 0) ? pipe->monitorKey : 0u;
                    resp.reserved = static_cast<uint32_t>(targetPid);
                    if (ov_send_message(
                            hPipe, roundly::RoundlyIpcMsgType::TransferSurfaceHandle, &resp, sizeof(resp), ioEvent, stopEvent, msgDeadline)) {
                        dupGuard.release();
                    }
                    break;
                }

                case roundly::RoundlyIpcMsgType::TransferSurfaceV2: {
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
                        roundly::ipc_get_named_pipe_client_pid(hPipe, targetPid);
                    }
                    const bool targetOk = targetPid != 0 &&
                        (strictPipe
                            ? roundly::ipc_process_same_user_and_session(targetPid) &&
                              roundly::ipc_image_name_equals(
                                  roundly::ipc_process_image_name(targetPid), L"explorer.exe")
                            : (m_opt.allowTestSurfaceTarget && targetPid == clientPid));
                    if (!targetOk) {
                        roundly::log::global_logger().log(roundly::log::LogLevel::Warn, "render", "Surface v2 transfer rejected: target identity validation failed");
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    if ((reqW != 0 && reqW > roundly::kMaxLayoutDimensionPx) ||
                        (reqH != 0 && reqH > roundly::kMaxLayoutDimensionPx)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    uint32_t normalizedReqKey = 0;
                    if (reqMonKey != 0 && !TryNormalizeMonitorKey(reqMonKey, normalizedReqKey)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    HRESULT hrCreate = S_OK;
                    MonitorPipeline* pipe = GetOrCreatePipeline(
                        (reqMonKey != 0) ? normalizedReqKey : 0u,
                        reqW,
                        reqH,
                        roundly::TaskbarEdge::Bottom,
                        /*explicitLayout=*/false, /*deferBackdropPrep=*/false, &hrCreate);
                    if (!pipe) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }

                    // On re-transfer (e.g. daemon restart adopting live worker as owned=0, or
                    // TAP re-binding after reset), dwmcore can present transparent when a
                    // previously bound-and-released DCompositionCreateSurfaceHandle is reused.
                    // Mint a virgin DComp surface handle + rebind swapchain (<2 ms, keeping
                    // wallpaper/blur SRVs intact) and bump surfaceGeneration so TAP binds fresh.
                    if (pipe->surfaceTransferredOnce &&
                        pipe->lastTransferClientPid != 0 &&
                        pipe->lastTransferClientPid != clientPid &&
                        pipe->renderer.SwapChain() != nullptr) {
                        HANDLE freshHandle = nullptr;
                        const HRESULT hrFresh = DCompositionCreateSurfaceHandle(
                            COMPOSITIONOBJECT_ALL_ACCESS, nullptr, &freshHandle);
                        if (SUCCEEDED(hrFresh) && freshHandle) {
                            const HRESULT hrRebind = pipe->renderer.RebindCompositionSurfaceHandle(freshHandle);
                            if (SUCCEEDED(hrRebind)) {
                                configure_swapchain_sdr_colorspace(pipe->renderer.SwapChain());
                                pipe->localSurface.reset(freshHandle);
                                pipe->presentedTracker.set_surface_generation(
                                    m_surfaceGenRegistry.next_generation(pipe->monitorKey));
                                pipe->hasPresented = false;
                                MarkDirty(*pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Layout));
                                PresentPipeline(*pipe, worker_qpc_now(), /*force=*/true);
                            } else {
                                CloseHandle(freshHandle);
                            }
                        }
                    }

                    uint64_t dupHandleVal = 0;
                    HRESULT hrDup = DuplicateSurfaceForProcess(*pipe, targetPid, dupHandleVal);
                    if (FAILED(hrDup)) {
                        char dupErrMsg[160]{};
                        std::snprintf(dupErrMsg, sizeof(dupErrMsg), "Surface v2 duplication failed: hr=0x%08X", static_cast<unsigned>(hrDup));
                        roundly::log::global_logger().log(roundly::log::LogLevel::Warn, "render", dupErrMsg);
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    RemoteSurfaceHandleGuard dupGuard(static_cast<DWORD>(targetPid), dupHandleVal);

                    roundly::RoundlySurfaceTransferV2Payload resp{};
                    resp.version = roundly::kSurfaceV2PayloadVersion;
                    resp.sizeBytes = static_cast<uint32_t>(sizeof(roundly::RoundlySurfaceTransferV2Payload));
                    resp.key = roundly::SurfaceKey{
                        m_workerEpoch,
                        pipe->monitorKey,
                        pipe->presentedTracker.surface_generation()
                    };
                    resp.flags = 0u;
                    resp.transferSerial = ++m_nextTransferSerial;
                    resp.surfaceHandleValue = dupHandleVal;
                    resp.targetPid = static_cast<uint32_t>(targetPid);
                    resp.widthPx = pipe->renderer.Width();
                    resp.heightPx = pipe->renderer.Height();
                    if (!roundly::is_valid_surface_transfer_v2_payload(resp)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    if (ov_send_message(
                            hPipe, roundly::RoundlyIpcMsgType::TransferSurfaceV2, &resp, sizeof(resp), ioEvent, stopEvent, msgDeadline)) {
                        dupGuard.release();
                        pipe->surfaceTransferredOnce = true;
                        pipe->lastTransferClientPid = clientPid;
                    }
                    break;
                }

                case roundly::RoundlyIpcMsgType::GetPresentedSurface: {
                    if (payload.size() != sizeof(roundly::RoundlyMonitorQueryPayload)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    roundly::RoundlyMonitorQueryPayload req{};
                    std::memcpy(&req, payload.data(), sizeof(req));
                    if (req.version != roundly::kAppearancePayloadVersion ||
                        req.sizeBytes != sizeof(roundly::RoundlyMonitorQueryPayload)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    MonitorPipeline* pipe = nullptr;
                    if (req.monitorKey == 0u) {
                        pipe = GetPrimaryPipeline();
                    } else {
                        uint32_t normKey = 0;
                        if (TryNormalizeMonitorKey(req.monitorKey, normKey)) {
                            auto it = m_pipelines.find(normKey);
                            if (it != m_pipelines.end()) {
                                pipe = it->second.get();
                            }
                        }
                    }
                    if (pipe && pipe->presentedTracker.has_presented()) {
                        const roundly::RoundlyPresentedSurfacePayload resp = pipe->presentedTracker.latest();
                        ov_send_message(
                            hPipe, roundly::RoundlyIpcMsgType::Ack, &resp, sizeof(resp), ioEvent, stopEvent, msgDeadline);
                    } else {
                        static constexpr char kNotPresented[] = "NOT_PRESENTED";
                        ov_send_message(
                            hPipe, roundly::RoundlyIpcMsgType::Error, kNotPresented,
                            static_cast<uint32_t>(sizeof(kNotPresented) - 1u), ioEvent, stopEvent, msgDeadline);
                    }
                    break;
                }

                case roundly::RoundlyIpcMsgType::WallpaperChanged: {
                    ScheduleWallpaperDebounce();
                    ScheduleTopologyCheck();
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                    break;
                }

                case roundly::RoundlyIpcMsgType::GetWallpaperAnalysis: {
                    if (payload.size() != sizeof(roundly::RoundlyMonitorQueryPayload)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    roundly::RoundlyMonitorQueryPayload req{};
                    std::memcpy(&req, payload.data(), sizeof(req));
                    if (req.version != roundly::kAppearancePayloadVersion ||
                        req.sizeBytes != sizeof(roundly::RoundlyMonitorQueryPayload)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    MonitorPipeline* pipe = nullptr;
                    if (req.monitorKey == 0u) {
                        pipe = GetPrimaryPipeline();
                        if (!pipe) {
                            HRESULT hrCreate = S_OK;
                            pipe = GetOrCreatePipeline(
                                m_primaryMonitorKey, m_initialW, m_initialH, m_initialEdge,
                                /*explicitLayout=*/false, /*deferBackdropPrep=*/false, &hrCreate);
                        }
                    } else {
                        uint32_t normKey = 0;
                        if (!TryNormalizeMonitorKey(req.monitorKey, normKey)) {
                            ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                            break;
                        }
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
                                HRESULT hrCreate = S_OK;
                                pipe = GetOrCreatePipeline(
                                    normKey, 0u, 0u, roundly::TaskbarEdge::Bottom,
                                    /*explicitLayout=*/false, /*deferBackdropPrep=*/false, &hrCreate);
                            }
                        }
                    }
                    if (!pipe) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    BuildPipelineAnalysis(*pipe);
                    const roundly::RoundlyWallpaperAnalysisPayload resp = roundly::analysis_to_payload(pipe->analysis);
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, &resp, sizeof(resp), ioEvent, stopEvent, msgDeadline);
                    break;
                }

                case roundly::RoundlyIpcMsgType::SetMonitorAppearance: {
                    if (payload.size() != sizeof(roundly::RoundlyMonitorAppearancePayload)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    roundly::RoundlyMonitorAppearancePayload ap{};
                    std::memcpy(&ap, payload.data(), sizeof(ap));
                    if (!roundly::is_valid_monitor_appearance_payload(ap)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }
                    MonitorPipeline* pipe = nullptr;
                    if (ap.analysis.monitorKey == 0u) {
                        pipe = GetPrimaryPipeline();
                    } else {
                        uint32_t normKey = 0;
                        if (!TryNormalizeMonitorKey(ap.analysis.monitorKey, normKey)) {
                            ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                            break;
                        }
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
                                HRESULT hrCreate = S_OK;
                                pipe = GetOrCreatePipeline(
                                    normKey, 0u, 0u, static_cast<roundly::TaskbarEdge>(ap.analysis.edge),
                                    /*explicitLayout=*/false, /*deferBackdropPrep=*/false, &hrCreate);
                            }
                        }
                    }
                    if (!pipe) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                        break;
                    }

                    const bool apWantsLive =
                        (ap.effectiveTier == static_cast<uint32_t>(roundly::RenderTier::T3_LiveExact)) ||
                        ((ap.analysis.flags & roundly::kAnalysisLive) != 0u);
                    if (apWantsLive != pipe->liveWallpaperDetected) {
                        UpdateLiveWallpaperState();
                    }
                    pipe->hasAppearance = true;
                    pipe->appearance = ap;
                    pipe->renderer.SetAppearance(ap);
                    pipe->effectiveTier = EffectiveRenderTierForPipeline(*pipe);
                    const uint64_t nowQpc = worker_qpc_now();
                    BeginStyleTransition(*pipe, ap.material, nowQpc);
                    // R11/R12: accessibility constraints apply immediately, finishing any
                    // running crossfade without extra fade frames.
                    if (!system_motion_allowed_for_appearance(pipe->hasAppearance, pipe->appearance.flags)) {
                        pipe->pointerState.reset();
                        pipe->scene.cancel_transition();
                        pipe->deadlines.motion = 0u;
                        pipe->crossfading = false;
                        pipe->crossfadeStartQpc = 0u;
                        pipe->crossfadeDurationQpc = 0u;
                        pipe->prevWallpaper = {};
                        pipe->deadlines.crossfade = 0u;
                        pipe->renderer.ClearCrossfade();
                        MarkDirty(*pipe, static_cast<uint32_t>(roundly::WorkerDirtyFlag::Accessibility));
                    }
                    RefreshBackdropAndRender(*pipe, false);
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                    break;
                }

                case roundly::RoundlyIpcMsgType::GetStatus: {
                    MonitorPipeline* primary = GetPrimaryPipeline();
                    roundly::RoundlyStatusSnapshot st{};
                    st.protocolVersion = roundly::kProtocolVersion;
                    st.daemonPid = GetCurrentProcessId();
                    st.activeRenderTier = primary ? static_cast<uint32_t>(primary->effectiveTier) : static_cast<uint32_t>(roundly::RenderTier::T1_CompositionLive);
                    st.taskbarEdge = primary ? static_cast<uint32_t>(primary->edge) : static_cast<uint32_t>(roundly::TaskbarEdge::Bottom);
                    // Status reports the newest accepted edge even if the
                    // frame gate has not yet allowed the swap chain resize.
                    if (primary) {
                        const auto pending = m_pendingLayouts.find(primary->monitorKey);
                        if (pending != m_pendingLayouts.end()) st.taskbarEdge = pending->second.edge;
                    }
                    st.liveWallpaperDetected = m_liveWallpaperDetected ? 1u : 0u;
                    st.lastRenderGpuMs = primary ? primary->renderer.LastGpuMs() : 0.0f;
                    st.appliedRevision = m_config.revision;
                    ov_send_message(
                        hPipe, roundly::RoundlyIpcMsgType::GetStatus, &st, sizeof(st), ioEvent, stopEvent, msgDeadline);
                    break;
                }

                case roundly::RoundlyIpcMsgType::ResetTaskbar: {
                    m_prep.CancelAll();
                    m_liveReprobeRemaining = 0u;
                    m_liveReprobeDeadline = 0ULL;
                    if (m_opt.testPresentFailure) {
                        roundly::render::GlassRenderer::SetTestPresentFailureForTests(DXGI_ERROR_DEVICE_REMOVED, 1);
                    }
                    m_pendingLayouts.clear();
                    HRESULT hrClear = S_OK;
                    for (auto& [key, pipePtr] : m_pipelines) {
                        (void)key;
                        if (!pipePtr) continue;
                        pipePtr->crossfading = false;
                        pipePtr->crossfadeStartQpc = 0u;
                        pipePtr->crossfadeDurationQpc = 0u;
                        pipePtr->prevWallpaper = {};
                        pipePtr->prepPending = false;
                        pipePtr->hasAppearance = false;
                        pipePtr->scene = {};
                        pipePtr->pendingPointer.reset();
                        pipePtr->latestPlan = {};
                        pipePtr->motionFailedSent = false;
                        pipePtr->pointerState.reset();
                        pipePtr->surfaceLifecycle = {};
                        pipePtr->presentedTracker.set_surface_generation(
                            m_surfaceGenRegistry.next_generation(key));
                        NotifyWallpaperAnalysisChanged(
                            key,
                            pipePtr->wallpaperGeneration,
                            roundly::kWallpaperSurfaceInvalidated);
                        pipePtr->styleTransition = {};
                        pipePtr->currentMaterial = m_config.baseMaterial;
                        pipePtr->deadlines.clear();
                        pipePtr->wgcGateQpc = 0u;
                        pipePtr->hasWgcCapture = false;
                        pipePtr->hasUploadedShapes = false;
                        pipePtr->dirtyFlags = 0u;
                        pipePtr->glintOwner.update(false, false, false);
                        pipePtr->renderer.SetExternalGlintActive(true);
                        pipePtr->appliedExternalGlint = true;
                        pipePtr->renderer.SetMotionOptics(0.0f, 0.0f, 0.0f, false);
                        pipePtr->renderer.ClearAppearance();
                        pipePtr->renderer.ClearCrossfade();
                        pipePtr->wgc.Stop();
                        const HRESULT hr = pipePtr->renderer.ClearTransparent(true);
                        if (SUCCEEDED(hr)) {
                            NotePresented(*pipePtr, worker_qpc_now());
                        }
                        if (FAILED(hr) && SUCCEEDED(hrClear)) {
                            hrClear = hr;
                        }
                    }
                    trim_dxgi_device(m_sharedDevice.get());
                    if (FAILED(hrClear)) {
                        ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent);
                        for (auto& [key, pipePtr] : m_pipelines) {
                            (void)key;
                            if (!pipePtr) continue;
                            HandleDeviceLostIfNeeded(pipePtr->renderer, hrClear);
                        }
                        break;
                    }
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Ack, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                    break;
                }

                default: {
                    ov_send_message(hPipe, roundly::RoundlyIpcMsgType::Error, nullptr, 0, ioEvent, stopEvent, msgDeadline);
                    break;
                }
            }
            ++messagesSinceTick;
            if (!pipe_has_buffered_bytes(hPipe) || messagesSinceTick >= 16u) {
                ProcessPendingTimersAndCrossfades();
                messagesSinceTick = 0u;
            }
        }
    }

    RenderWorkerOptions m_opt;
    winrt::com_ptr<IDXGIFactory1> m_sharedFactory;
    LUID m_sharedAdapterLuid{};
    winrt::com_ptr<IDXGIAdapter1> m_sharedAdapter;
    winrt::com_ptr<ID3D11Device> m_sharedDevice;
    winrt::com_ptr<ID3D11DeviceContext> m_sharedContext;
    std::wstring m_sharedAdapterName;
    roundly::render::BakedWallpaper m_testBackdrop;

    uint32_t m_primaryMonitorKey = 0;
    uint32_t m_initialW = 640;
    uint32_t m_initialH = 48;
    roundly::TaskbarEdge m_initialEdge = roundly::TaskbarEdge::Bottom;
    bool m_primaryPrepared = false;
    uint64_t m_workerEpoch = 0;
    uint64_t m_nextTransferSerial = 0ull;
    roundly::WorkerSurfaceGenerationRegistry m_surfaceGenRegistry;
    bool m_firstPresentFailureArmed = false;
    std::unordered_map<uint32_t, roundly::RoundlyLayoutFrame> m_pendingLayouts;
    std::unordered_map<uint32_t, std::unique_ptr<MonitorPipeline>> m_pipelines;
    WallpaperChangeWatcher m_wpWatcher;
    PaceWaitableTimer m_paceTimer;
    bool m_paceTimerPending = false;
    std::vector<HANDLE> m_waitHandles;
    std::vector<std::pair<HANDLE, MonitorPipeline*>> m_wgcHandles;
    DaemonNotifier m_daemonNotifier;
    WallpaperPrepScheduler m_prep;
    bool m_wallpaperDebouncePending = false;
    ULONGLONG m_wallpaperDebounceDeadline = 0;
    bool m_topologyCheckScheduled = false;
    ULONGLONG m_topologyCheckDeadline = 0;
    uint32_t m_liveReprobeRemaining = 0u;
    ULONGLONG m_liveReprobeDeadline = 0ULL;
    uint64_t m_topologyEpoch = 1;
    std::vector<uint32_t> m_knownMonitorKeys;
    std::unordered_map<uint32_t, ULONGLONG> m_staleFirstSeen;
    ULONGLONG m_lastActivityTick = 0;
    bool m_inRefreshBackdrop = false;

    roundly::RoundlyConfigSnapshot m_config;
    bool m_isSoftwareAdapter = false;
    double m_startupBenchAvgMs = 0.0;
    bool m_liveWallpaperDetected = false;
    bool m_deviceLostExit = false;
    uint64_t m_qpcHz = 10000000ull;
};

RenderWorkerOptions parse_args(int argc, wchar_t** argv) {
    RenderWorkerOptions opt{};
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--pipe" && i + 1 < argc) {
            opt.pipeName = argv[++i];
        } else if (arg == L"--monitor" && i + 1 < argc) {
            opt.monitorIndex = static_cast<uint32_t>(wcstoul(argv[++i], nullptr, 10));
            opt.monitorExplicit = true;
        } else if (arg == L"--width" && i + 1 < argc) {
            opt.initialWidth = static_cast<uint32_t>(wcstoul(argv[++i], nullptr, 10));
        } else if (arg == L"--height" && i + 1 < argc) {
            opt.initialHeight = static_cast<uint32_t>(wcstoul(argv[++i], nullptr, 10));
        } else if (arg == L"--tier" && i + 1 < argc) {
            std::wstring t = argv[++i];
            if (t == L"t2" || t == L"T2") opt.forcedTier = roundly::RenderTier::T2_BakedExact;
            else if (t == L"t3" || t == L"T3") opt.forcedTier = roundly::RenderTier::T3_LiveExact;
            else if (t == L"t1" || t == L"T1") opt.forcedTier = roundly::RenderTier::T1_CompositionLive;
            else opt.forcedTier = roundly::RenderTier::Auto;
        } else if (arg == L"--self-test") {
            opt.selfTest = true;
        } else if (arg == L"--simulate-device-lost") {
            opt.simulateDeviceLost = true;
        } else if (arg == L"--decode-delay-ms" && i + 1 < argc) {
            opt.decodeDelayMs = static_cast<uint32_t>(wcstoul(argv[++i], nullptr, 10));
        } else if (arg == L"--idle-release-ms" && i + 1 < argc) {
            opt.idleReleaseMs = static_cast<uint32_t>(wcstoul(argv[++i], nullptr, 10));
        } else if (arg == L"--test-present-failure") {
            opt.testPresentFailure = true;
        } else if (arg == L"--test-first-present-failure") {
            opt.testFirstPresentFailure = true;
        } else if (arg == L"--test-force-reload") {
            opt.testForceReload = true;
        } else if (arg == L"--test-defer-initial-prep") {
            opt.testDeferInitialPrep = true;
        } else if (arg == L"--test-ready-present-failure") {
            opt.testReadyPresentFailure = true;
        } else if (arg == L"--test-ready-present-delay-ms" && i + 1 < argc) {
            opt.testReadyPresentDelayMs = static_cast<uint32_t>(wcstoul(argv[++i], nullptr, 10));
        } else if (arg == L"--test-wallpaper-path" && i + 1 < argc) {
            opt.testWallpaperPath = argv[++i];
        } else if (arg == L"--test-surface-target") {
            opt.allowTestSurfaceTarget = true;
        } else if (arg == L"--daemon-pipe" && i + 1 < argc) {
            opt.daemonPipeName = argv[++i];
            opt.daemonPipeExplicit = true;
        } else if (arg == L"--worker-epoch" && i + 1 < argc) {
            opt.explicitWorkerEpoch = _wcstoui64(argv[++i], nullptr, 10);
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

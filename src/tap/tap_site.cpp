#include <Unknwn.h>
#include <Windows.h>
#include <CommCtrl.h>
#include <shellapi.h>
#include <olectl.h>
#include <ocidl.h>
#include <xamlom.h>
#include <windows.ui.xaml.hosting.desktopwindowxamlsource.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Input.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>

#include <windows.ui.composition.interop.h>

#include "roundly_appearance.h"
#include "roundly_ipc.h"
#include "roundly_preset_codec.h"
#include "roundly_presets.h"
#include "roundly_transition_trace.h"
#include "roundly_types.h"

#include "anim_sync.h"
#include "compact_dock_controller.h"
#include "compact_dock_solver.h"
#include "composition_tree.h"
#include "appearance_epoch_cache.h"
#include "fitcheck_settle.h"
#include "motion_adapter.h"
#include "property_rollback.h"
#include "rgn_calculator.h"
#include "roundly_chrome_fit.h"
#include "roundly_visual_constants.h"
#include "selector_engine.h"
#include "squircle_geometry.h"
#include "tap_clsid.h"
#include "tap_config_gate.h"
#include "tap_debug_privacy.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>

#ifndef ROUNDLY_VERSION_STR
#define ROUNDLY_VERSION_STR "1.2.0.0"
#endif
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace wf = winrt::Windows::Foundation;
namespace wfn = winrt::Windows::Foundation::Numerics;
namespace wuc = winrt::Windows::UI::Composition;
namespace wux = winrt::Windows::UI::Xaml;

namespace {

using namespace roundly;
using namespace roundly::tap;

constexpr UINT_PTR kTaskbarSubclassId = 0x524E4459u; // "RNDY"
constexpr uint8_t kTraceFlagHrgnRejected = 1u << 1;
constexpr uint8_t kTraceFlagHrgnApplyFailed = 1u << 2;
constexpr uint64_t kSyntheticHandleBit = (1ULL << 63);

uint64_t tap_qpc_now() noexcept {
    LARGE_INTEGER li{};
    QueryPerformanceCounter(&li);
    return static_cast<uint64_t>(li.QuadPart);
}

uint64_t tap_qpc_frequency() noexcept {
    static const uint64_t freq = []() -> uint64_t {
        LARGE_INTEGER li{};
        if (QueryPerformanceFrequency(&li) && li.QuadPart > 0) {
            return static_cast<uint64_t>(li.QuadPart);
        }
        return kMotionQpcHzDefault;
    }();
    return freq;
}

uint64_t next_anim_transition_id() noexcept {
    static const uint64_t sessionKey = []() -> uint64_t {
        FILETIME creation{}, exit{}, kernel{}, user{};
        if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
            return ((static_cast<uint64_t>(creation.dwHighDateTime) << 32u) |
                static_cast<uint64_t>(creation.dwLowDateTime)) ^ static_cast<uint64_t>(GetCurrentProcessId());
        }
        return static_cast<uint64_t>(GetCurrentProcessId()) ^ tap_qpc_now();
    }();
    static std::atomic<uint64_t> sequence{ 1ull };
    return anim_sync::make_transition_id(sessionKey, sequence.fetch_add(1ull, std::memory_order_relaxed));
}

uint64_t make_synthetic_handle(const void* comId) noexcept {
    return kSyntheticHandleBit | static_cast<uint64_t>(reinterpret_cast<uintptr_t>(comId));
}

bool is_synthetic_handle(uint64_t h) noexcept {
    return (h & kSyntheticHandleBit) != 0;
}

bool query_system_uses_light_theme() noexcept {
    DWORD val = 0;
    DWORD cb = sizeof(val);
    const LONG rc = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"SystemUsesLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &val,
        &cb);
    return (rc == ERROR_SUCCESS) && (val != 0);
}

const void* com_identity(const wux::DependencyObject& obj) noexcept {
    if (!obj) return nullptr;
    try {
        return winrt::get_abi(obj.as<winrt::Windows::Foundation::IUnknown>());
    } catch (...) {
        return winrt::get_abi(obj);
    }
}

bool ov_wait_io(HANDLE h, OVERLAPPED& ov, HANDLE stopEvent, DWORD& outBytes, DWORD timeoutMs = INFINITE, ULONGLONG deadline = 0) noexcept {
    if (deadline == 0) {
        const ULONGLONG now = GetTickCount64();
        deadline = (timeoutMs == INFINITE) ? (now + 5000ull) : (now + timeoutMs);
    }
    return ipc_wait_overlapped_io(h, ov, deadline, stopEvent, outBytes);
}

bool ov_read_exact(HANDLE h, void* dst, uint32_t bytes, HANDLE stopEvent, HANDLE ioEvent, ULONGLONG deadline = 0) noexcept {
    if (deadline == 0) deadline = GetTickCount64() + 5000ull;
    auto* out = static_cast<uint8_t*>(dst);
    uint32_t total = 0;
    while (total < bytes) {
        ResetEvent(ioEvent);
        OVERLAPPED ov{};
        ov.hEvent = ioEvent;
        DWORD rd = 0;
        BOOL ok = ReadFile(h, out + total, bytes - total, &rd, &ov);
        if (!ok) {
            if (GetLastError() != ERROR_IO_PENDING) return false;
            if (!ov_wait_io(h, ov, stopEvent, rd, 5000, deadline)) return false;
        }
        if (rd == 0) return false;
        total += rd;
    }
    return true;
}

bool ov_write_exact(HANDLE h, const void* src, uint32_t bytes, HANDLE stopEvent, HANDLE ioEvent, ULONGLONG deadline = 0) noexcept {
    if (deadline == 0) deadline = GetTickCount64() + 5000ull;
    const auto* in = static_cast<const uint8_t*>(src);
    uint32_t total = 0;
    while (total < bytes) {
        ResetEvent(ioEvent);
        OVERLAPPED ov{};
        ov.hEvent = ioEvent;
        DWORD wr = 0;
        BOOL ok = WriteFile(h, in + total, bytes - total, &wr, &ov);
        if (!ok) {
            if (GetLastError() != ERROR_IO_PENDING) return false;
            if (!ov_wait_io(h, ov, stopEvent, wr, 5000, deadline)) return false;
        }
        if (wr == 0) return false;
        total += wr;
    }
    return true;
}

bool ov_recv_msg(HANDLE h, RoundlyIpcHeader& hdr, std::vector<uint8_t>& payload, HANDLE stopEvent, HANDLE ioEvent, ULONGLONG deadline = 0) noexcept {
    if (deadline == 0) deadline = GetTickCount64() + 5000ull;
    if (!ov_read_exact(h, &hdr, sizeof(hdr), stopEvent, ioEvent, deadline)) return false;
    const bool allowAnyVersion = is_version_agnostic_control_msg(hdr.type);
    if (hdr.magic != kIpcMagic ||
        (!allowAnyVersion && hdr.version != kProtocolVersion) ||
        hdr.payloadSize > kMaxIpcPayloadBytes) {
        return false;
    }
    try {
        payload.resize(hdr.payloadSize);
    } catch (...) {
        return false;
    }
    if (hdr.payloadSize > 0 && !ov_read_exact(h, payload.data(), hdr.payloadSize, stopEvent, ioEvent, deadline)) {
        return false;
    }
    return true;
}

bool ov_send_msg(HANDLE h, RoundlyIpcMsgType type, const void* payload, uint32_t payloadSize, HANDLE stopEvent, HANDLE ioEvent, ULONGLONG deadline = 0) noexcept {
    if (payloadSize > kMaxIpcPayloadBytes) return false;
    if (payloadSize > 0 && !payload) return false;
    RoundlyIpcHeader hdr{ kIpcMagic, kProtocolVersion, static_cast<uint32_t>(type), payloadSize };
    if (!ov_write_exact(h, &hdr, sizeof(hdr), stopEvent, ioEvent, deadline)) return false;
    if (payloadSize > 0 && !ov_write_exact(h, payload, payloadSize, stopEvent, ioEvent, deadline)) return false;
    return true;
}

const std::wstring kPropOpacity             = L"UIElement.Opacity";
const std::wstring kPropWidth               = L"FrameworkElement.Width";
const std::wstring kPropHeight              = L"FrameworkElement.Height";
const std::wstring kPropMaxWidth            = L"FrameworkElement.MaxWidth";
const std::wstring kPropMaxHeight           = L"FrameworkElement.MaxHeight";
const std::wstring kPropMargin              = L"FrameworkElement.Margin";
const std::wstring kPropHAlign              = L"FrameworkElement.HorizontalAlignment";
const std::wstring kPropVAlign              = L"FrameworkElement.VerticalAlignment";
const std::wstring kPropBorderCornerRadius  = L"Border.CornerRadius";
const std::wstring kPropControlCornerRadius = L"Control.CornerRadius";
const std::wstring kPropBorderThickness     = L"Border.BorderThickness";

std::atomic<long> g_dllRefCount{ 0 };

uint8_t float_to_byte(float v) noexcept {
    float c = std::clamp(v, 0.0f, 1.0f);
    return static_cast<uint8_t>(std::lround(c * 255.0f));
}

TaskbarEdge detect_taskbar_edge(HWND hwnd) noexcept {
    if (!hwnd) return TaskbarEdge::Bottom;

    wchar_t cls[64]{};
    GetClassNameW(hwnd, cls, 64);
    if (wcscmp(cls, L"Shell_TrayWnd") == 0) {
        APPBARDATA abd{};
        abd.cbSize = sizeof(abd);
        abd.hWnd = hwnd;
        if (SHAppBarMessage(ABM_GETTASKBARPOS, &abd)) {
            switch (abd.uEdge) {
                case ABE_LEFT:   return TaskbarEdge::Left;
                case ABE_TOP:    return TaskbarEdge::Top;
                case ABE_RIGHT:  return TaskbarEdge::Right;
                case ABE_BOTTOM: return TaskbarEdge::Bottom;
                default: break;
            }
        }
    }

    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return TaskbarEdge::Bottom;
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) {
        const LONG w = rc.right - rc.left;
        const LONG h = rc.bottom - rc.top;
        if (h > w) {
            const LONG distLeft = std::abs(rc.left - mi.rcMonitor.left);
            const LONG distRight = std::abs(mi.rcMonitor.right - rc.right);
            return (distLeft <= distRight) ? TaskbarEdge::Left : TaskbarEdge::Right;
        }
        const LONG distTop = std::abs(rc.top - mi.rcMonitor.top);
        const LONG distBottom = std::abs(mi.rcMonitor.bottom - rc.bottom);
        return (distTop <= distBottom) ? TaskbarEdge::Top : TaskbarEdge::Bottom;
    }

    return ((rc.bottom - rc.top) > (rc.right - rc.left)) ? TaskbarEdge::Left : TaskbarEdge::Bottom;
}

bool detect_auto_hide_active() noexcept {
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    UINT_PTR state = SHAppBarMessage(ABM_GETSTATE, &abd);
    return (state & ABS_AUTOHIDE) != 0;
}

bool is_valid_taskbar_hwnd_for_current_process(HWND hwnd) noexcept {
    if (!hwnd || !IsWindow(hwnd)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return false;
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, 64) <= 0) return false;
    return wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0;
}

std::vector<HWND> enumerate_process_taskbars() noexcept {
    struct EnumCtx {
        DWORD pid;
        std::vector<HWND> hwnds;
    } ctx{ GetCurrentProcessId(), {} };

    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<EnumCtx*>(lp);
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid != c->pid) return TRUE;
        wchar_t cls[64]{};
        if (GetClassNameW(hwnd, cls, 64) > 0) {
            if (wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0) {
                c->hwnds.push_back(hwnd);
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));

    return ctx.hwnds;
}

class RoundlyTapSite final : public IObjectWithSite, public IVisualTreeServiceCallback2 {
public:
    RoundlyTapSite()
        : m_rollback(&m_xamlBackend) {
        g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
        m_config = make_default_config();
        m_config.enabled = 0; // Stay passive until daemon sends active config
        m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        m_sendEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }

    ~RoundlyTapSite() {
        shutdown_internal();
        if (m_stopEvent) {
            CloseHandle(m_stopEvent);
            m_stopEvent = nullptr;
        }
        if (m_sendEvent) {
            CloseHandle(m_sendEvent);
            m_sendEvent = nullptr;
        }
        g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
    }

    // =========================================================================
    // IUnknown
    // =========================================================================
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IObjectWithSite)) {
            *ppv = static_cast<IObjectWithSite*>(this);
        } else if (riid == __uuidof(IVisualTreeServiceCallback) || riid == __uuidof(IVisualTreeServiceCallback2)) {
            *ppv = static_cast<IVisualTreeServiceCallback2*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() noexcept override {
        return static_cast<ULONG>(m_refCount.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() noexcept override {
        long count = m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (count == 0) {
            const DWORD uiTid = m_uiThreadId.load(std::memory_order_acquire);
            if (uiTid != 0 && uiTid != GetCurrentThreadId() &&
                !m_finalReleaseQueued.exchange(true, std::memory_order_acq_rel)) {
                // The queue callback owns the only remaining reference and destroys the site.
                const bool queued = dispatch_to_ui([this]() {
                    shutdown_internal();
                }, true);
                if (!queued) {
                    m_shutdownDone.store(true, std::memory_order_release);
                    delete this;
                }
                return 0;
            }
            delete this;
            return 0;
        }
        return static_cast<ULONG>(count);
    }

    // =========================================================================
    // IObjectWithSite — NEVER block, NEVER throw
    // =========================================================================
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* pUnkSite) noexcept override {
        try {
            if (!pUnkSite) {
                shutdown_internal();
                return S_OK;
            }

            m_uiThreadId.store(GetCurrentThreadId(), std::memory_order_release);

            // Stop any previous session first. After Detach the worker threads are joinable
            // but finished; a reused COM site must not keep stale callbacks, timers, tree,
            // motion or pending surface state across re-attach.
            clear_daemon_watcher();
            if (m_stopEvent) SetEvent(m_stopEvent);
            if (m_sendEvent) SetEvent(m_sendEvent);
            {
                std::lock_guard<std::mutex> tlock(m_timerMutex);
                m_stopping.store(true, std::memory_order_release);
            }
            cleanup_timer();
            if (m_inboundServerThread.joinable()) {
                if (m_inboundServerThread.get_id() != std::this_thread::get_id()) {
                    m_inboundServerThread.join();
                } else {
                    m_inboundServerThread.detach();
                }
            }
            if (m_outboundThread.joinable()) {
                if (m_outboundThread.get_id() != std::this_thread::get_id()) {
                    m_outboundThread.join();
                } else {
                    m_outboundThread.detach();
                }
            }

            winrt::com_ptr<IVisualTreeService3> oldVts;
            {
                std::lock_guard<std::mutex> lock(m_comMutex);
                oldVts = std::move(m_vts);
                m_vts = nullptr;
                m_diag = nullptr;
                m_site = nullptr;
                m_coreDisp = nullptr;
                m_dq = nullptr;
            }
            if (oldVts && !m_unadvised.exchange(true, std::memory_order_acq_rel)) {
                oldVts->UnadviseVisualTreeChange(this);
            }

            // Reset all lifecycle flags and per-session state BEFORE AdviseVisualTreeChange:
            // XAML delivers the initial visual-tree snapshot synchronously from Advise, and
            // OnVisualTreeChange rejects Add events while stopping/unadvised.
            perform_ui_teardown_on_current_thread();
            {
                std::lock_guard<std::mutex> lock(m_treeMutex);
                m_treeIndex.clear();
                m_rootToHwnd.clear();
                m_roleHandles.clear();
                m_handleRole.clear();
                m_liveObjects.clear();
                m_profileDepartedHandles.clear();
                ++m_treeGeneration;
            }
            {
                std::lock_guard<std::mutex> olock(m_outboundMutex);
                m_sendHeartbeat = true;
                m_motionChannel.reset_for_reconnect();
                m_needMotionCaps = true;
                m_pointerMailbox.reset();
                m_pointerMonitors.clear();
                m_pendingMotionPlans.clear();
                m_pendingSurfaceStates.clear();
                m_pendingLayoutFrames.clear();
                m_lastSentLayoutsByMonitor.clear();
                m_retryLayoutsByMonitor.clear();
                m_retryAppliedsByMonitor.clear();
                m_traceMetaByMonitor.clear();
                m_pendingRoleHealth = RoundlyRoleHealthPayload{};
                m_hasPendingRoleHealth = false;
                m_hasReportedRoleHealth = false;
                m_lastReportedRoleMask = 0;
                m_lastReportedObservationOnly = 0;
                m_lastReportedStylingAllowed = 0;
                std::memset(m_lastReportedProfileId, 0, sizeof(m_lastReportedProfileId));
                m_logQueue.clear();
            }
            {
                std::lock_guard<std::mutex> mlock(m_motionMutex);
                m_motionSamplers.clear();
                m_sourceSwitchByMonitor.clear();
                m_readySurfaceByMonitor.clear();
                m_motionPlanState.new_epoch();
            }
            m_lastMotionSigByMonitor.clear();
            m_motionPlanResync.store(false, std::memory_order_release);
            m_needResyncLiveObjects.store(false, std::memory_order_release);
            m_needRefreshWallpaperBrush.store(false, std::memory_order_release);
            m_loggedObserveHold.store(false, std::memory_order_release);
            if (m_stopEvent) ResetEvent(m_stopEvent);
            if (m_sendEvent) ResetEvent(m_sendEvent);
            m_shutdownDone.store(false, std::memory_order_release);
            m_finalReleaseQueued.store(false, std::memory_order_release);
            m_unadvised.store(false, std::memory_order_release);
            {
                std::lock_guard<std::mutex> tlock(m_timerMutex);
                m_stopping.store(false, std::memory_order_release);
            }

            DWORD parsedDaemonPid = 0;
            {
                std::lock_guard<std::mutex> lock(m_comMutex);
                m_site.copy_from(pUnkSite);
                pUnkSite->QueryInterface(IID_PPV_ARGS(m_diag.put()));
                pUnkSite->QueryInterface(IID_PPV_ARGS(m_vts.put()));

                m_daemonPipeName = roundly::kDaemonPipeName;
                m_tapPipeName = roundly::kTapPipeName;
                if (m_diag) {
                    BSTR bInit = nullptr;
                    if (SUCCEEDED(m_diag->GetInitializationData(&bInit)) && bInit) {
                        std::wstring initStr(bInit, SysStringLen(bInit));
                        SysFreeString(bInit);
                        if (!initStr.empty()) {
                            const size_t sep = initStr.find(L'|');
                            const std::wstring firstPart = (sep == std::wstring::npos) ? initStr : initStr.substr(0, sep);
                            if (firstPart.rfind(L"\\\\.\\pipe\\", 0) == 0) {
                                m_daemonPipeName = firstPart;
                            }
                            const size_t pidPos = initStr.find(L"|pid=");
                            if (pidPos != std::wstring::npos) {
                                unsigned long pval = wcstoul(initStr.c_str() + pidPos + 5, nullptr, 10);
                                if (pval > 0) {
                                    parsedDaemonPid = static_cast<DWORD>(pval);
                                }
                            }
                            const size_t tapPipePos = initStr.find(L"|tappipe=");
                            if (tapPipePos != std::wstring::npos) {
                                const size_t valStart = tapPipePos + 9;
                                const size_t valEnd = initStr.find(L'|', valStart);
                                const std::wstring tapPipeVal = (valEnd == std::wstring::npos)
                                    ? initStr.substr(valStart)
                                    : initStr.substr(valStart, valEnd - valStart);
                                if (tapPipeVal.rfind(L"\\\\.\\pipe\\", 0) == 0) {
                                    m_tapPipeName = tapPipeVal;
                                }
                            }
                        }
                    }

                    winrt::com_ptr<IInspectable> dispInsp;
                    if (SUCCEEDED(m_diag->GetDispatcher(dispInsp.put())) && dispInsp) {
                        wf::IInspectable rtDisp{ nullptr };
                        winrt::attach_abi(rtDisp, dispInsp.detach());
                        m_coreDisp = rtDisp.try_as<winrt::Windows::UI::Core::CoreDispatcher>();
                    }
                    try {
                        m_dq = winrt::Windows::System::DispatcherQueue::GetForCurrentThread();
                    } catch (...) {
                    }
                }
            }

            register_xaml_properties();
            install_taskbar_subclasses();

            if (m_vts) {
                m_vts->AdviseVisualTreeChange(this);
            }
            if (m_sendEvent) SetEvent(m_sendEvent);
            start_daemon_watcher(parsedDaemonPid);
            queue_tap_log(std::string("RoundlyTAP SetSite attached (ver=") + ROUNDLY_VERSION_STR + ")");

            if (!m_inboundServerThread.joinable()) {
                m_inboundServerThread = std::thread([this]() { inbound_server_main(); });
            }
            if (!m_outboundThread.joinable()) {
                m_outboundThread = std::thread([this]() { outbound_client_main(); });
            }

            return S_OK;
        } catch (...) {
            return S_OK;
        }
    }

    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** ppvSite) noexcept override {
        try {
            if (!ppvSite) return E_POINTER;
            *ppvSite = nullptr;
            std::lock_guard<std::mutex> lock(m_comMutex);
            if (!m_site) return E_FAIL;
            return m_site->QueryInterface(riid, ppvSite);
        } catch (...) {
            return E_FAIL;
        }
    }

    // =========================================================================
    // IVisualTreeServiceCallback2 — NEVER move/remove native elements
    // =========================================================================
    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(
        ParentChildRelation relation,
        VisualElement element,
        VisualMutationType mutationType) noexcept override {
        try {
            if (m_stopping.load(std::memory_order_acquire) || m_unadvised.load(std::memory_order_acquire)) {
                return S_OK;
            }

            if (mutationType == Add) {
                XamlNodeInfo info{};
                info.handle = static_cast<uint64_t>(element.Handle);
                info.parentHandle = static_cast<uint64_t>(relation.Parent);
                if (element.Type) info.type.assign(element.Type, SysStringLen(element.Type));
                if (element.Name) info.name.assign(element.Name, SysStringLen(element.Name));

                auto diag = local_diag();
                winrt::com_ptr<IInspectable> inspAbi;
                wux::DependencyObject depObj{ nullptr };
                HWND detectedRootHwnd = nullptr;
                if (diag && SUCCEEDED(diag->GetIInspectableFromHandle(element.Handle, inspAbi.put())) && inspAbi) {
                    try {
                        if (auto xamlSourceNative = inspAbi.try_as<IDesktopWindowXamlSourceNative>()) {
                            HWND islandHwnd = nullptr;
                            if (SUCCEEDED(xamlSourceNative->get_WindowHandle(&islandHwnd)) && islandHwnd) {
                                HWND topTaskbar = GetAncestor(islandHwnd, GA_ROOT);
                                if (topTaskbar) {
                                    detectedRootHwnd = topTaskbar;
                                }
                            }
                        }
                        wf::IInspectable insp{ nullptr };
                        winrt::attach_abi(insp, inspAbi.detach());
                        depObj = insp.try_as<wux::DependencyObject>();
                        if (auto fe = insp.try_as<wux::FrameworkElement>()) {
                            info.visible = (fe.Visibility() == wux::Visibility::Visible);
                            info.automationId = wux::Automation::AutomationProperties::GetAutomationId(fe).c_str();
                            info.automationName = wux::Automation::AutomationProperties::GetName(fe).c_str();
                        }
                    } catch (...) {
                    }
                }

                TaskbarNodeRole role = TaskbarNodeRole::Unknown;
                uint64_t nodeRootH = 0;
                bool signalHealth = false;
                bool anyDescRoleTracked = false;
                std::vector<uint64_t> needResolveHandles;
                {
                    std::lock_guard<std::mutex> lock(m_treeMutex);
                    m_treeIndex.upsert(info);
                    nodeRootH = m_treeIndex.root_handle(info.handle);
                    if (detectedRootHwnd && nodeRootH != 0 &&
                        is_valid_taskbar_hwnd_for_current_process(detectedRootHwnd)) {
                        m_rootToHwnd[nodeRootH] = detectedRootHwnd;
                    }
                    role = SelectorEngine::classify_node_with_profile(info, m_treeIndex, m_selectorProfile);
                    if (role != TaskbarNodeRole::Unknown) {
                        m_roleHandles[role].insert(info.handle);
                        m_handleRole[info.handle] = role;
                    }

                    // Re-classify indexed descendants that may have arrived before their ancestor links
                    for (uint64_t dh : m_treeIndex.descendant_handles(info.handle)) {
                        const XamlNodeInfo* dNode = m_treeIndex.find(dh);
                        if (!dNode) continue;
                        const TaskbarNodeRole newRole = SelectorEngine::classify_node_with_profile(*dNode, m_treeIndex, m_selectorProfile);
                        auto oldIt = m_handleRole.find(dh);
                        const TaskbarNodeRole oldRole = (oldIt != m_handleRole.end()) ? oldIt->second : TaskbarNodeRole::Unknown;
                        if (newRole != oldRole) {
                            if (oldRole != TaskbarNodeRole::Unknown) {
                                auto rIt = m_roleHandles.find(oldRole);
                                if (rIt != m_roleHandles.end()) {
                                    rIt->second.erase(dh);
                                }
                                m_handleRole.erase(oldIt);
                            }
                            if (newRole != TaskbarNodeRole::Unknown) {
                                m_roleHandles[newRole].insert(dh);
                                m_handleRole[dh] = newRole;
                                anyDescRoleTracked = true;
                                if (m_liveObjects.find(dh) == m_liveObjects.end()) {
                                    needResolveHandles.push_back(dh);
                                }
                            }
                        }
                    }

                    RoundlyRoleHealthPayload dummyHealth{};
                    signalHealth = queue_role_health_if_changed_locked(dummyHealth, false);
                }

                if (!needResolveHandles.empty()) {
                    auto descendantDiag = local_diag();
                    std::vector<std::pair<uint64_t, wux::DependencyObject>> resolvedDesc;
                    resolvedDesc.reserve(needResolveHandles.size());
                    for (uint64_t dh : needResolveHandles) {
                        winrt::com_ptr<IInspectable> dInspAbi;
                        if (SUCCEEDED(descendantDiag->GetIInspectableFromHandle(dh, dInspAbi.put())) && dInspAbi) {
                            try {
                                wf::IInspectable dInsp{ nullptr };
                                winrt::attach_abi(dInsp, dInspAbi.detach());
                                if (auto dDepObj = dInsp.try_as<wux::DependencyObject>()) {
                                    resolvedDesc.emplace_back(dh, std::move(dDepObj));
                                }
                            } catch (...) {
                            }
                        }
                    }
                    if (!resolvedDesc.empty()) {
                        std::lock_guard<std::mutex> lock(m_treeMutex);
                        for (auto& [dh, dDepObj] : resolvedDesc) {
                            if (m_handleRole.find(dh) != m_handleRole.end()) {
                                m_xamlBackend.register_element(dh, dDepObj);
                                m_liveObjects.insert_or_assign(dh, std::move(dDepObj));
                            }
                        }
                    }
                }

                if (signalHealth && m_sendEvent) {
                    SetEvent(m_sendEvent);
                }

                if (depObj && role != TaskbarNodeRole::Unknown) {
                    m_xamlBackend.register_element(info.handle, depObj);
                    std::lock_guard<std::mutex> lock(m_treeMutex);
                    m_liveObjects.insert_or_assign(info.handle, depObj);
                }

                if (role != TaskbarNodeRole::Unknown || anyDescRoleTracked) {
                    uint64_t genAfter = 0;
                    {
                        std::lock_guard<std::mutex> lock(m_treeMutex);
                        ++m_treeGeneration;
                        genAfter = m_treeGeneration;
                    }
                    if (nodeRootH != 0) {
                        m_compactController.notify_structural_change(nodeRootH);
                    }
                    roundly::transition_trace().record(
                        roundly::TransitionStage::LocalXamlMutation,
                        0u, static_cast<uint32_t>(genAfter), 0ull, tap_qpc_now(),
                        1.0f, roundly::kTraceFlagLocal);
                    schedule_layout_refresh(35);
                }
            } else if (mutationType == Remove) {
                const uint64_t h = static_cast<uint64_t>(element.Handle);
                cleanup_persistent_tree_for_handle(h);
                m_compactController.on_element_removed(h);
                m_animGeometry.note_removed(h, static_cast<uint64_t>(GetTickCount64()));
                m_pipOriginByHandle.erase(h);
                m_loggedPipOverlapHandles.erase(h);
                m_rollback.forget_element(h);
                m_xamlBackend.unregister_element(h);

                bool wasTracked = false;
                bool signalHealth = false;
                uint64_t removedRootHwndCleanup = 0;
                uint64_t removedRootHandle = 0;
                HWND removedRootHwnd = nullptr;
                uint64_t genAfterRemove = 0;
                {
                    std::lock_guard<std::mutex> lock(m_treeMutex);
                    const uint64_t parentRootH = m_treeIndex.root_handle(h);
                    m_treeIndex.remove(h);
                    auto rhit = m_rootToHwnd.find(h);
                    if (rhit != m_rootToHwnd.end()) {
                        removedRootHwndCleanup = h;
                        removedRootHandle = h;
                        removedRootHwnd = rhit->second;
                        m_rootToHwnd.erase(rhit);
                    } else if (parentRootH != 0 && parentRootH != h) {
                        removedRootHwndCleanup = parentRootH;
                    }
                    m_liveObjects.erase(h);
                    auto it = m_handleRole.find(h);
                    if (it != m_handleRole.end()) {
                        wasTracked = true;
                        ++m_treeGeneration;
                        genAfterRemove = m_treeGeneration;
                        auto rit = m_roleHandles.find(it->second);
                        if (rit != m_roleHandles.end()) {
                            rit->second.erase(h);
                        }
                        m_handleRole.erase(it);
                    }
                    RoundlyRoleHealthPayload dummyHealth{};
                    signalHealth = queue_role_health_if_changed_locked(dummyHealth, false);
                }
                roundly::transition_trace().record(
                    roundly::TransitionStage::LocalXamlMutation,
                    0u, static_cast<uint32_t>(genAfterRemove), 0ull, tap_qpc_now(),
                    -1.0f, roundly::kTraceFlagLocal);
                roundly::transition_trace().record(
                    roundly::TransitionStage::RemoveFade,
                    0u, static_cast<uint32_t>(genAfterRemove), 0ull, tap_qpc_now(),
                    static_cast<float>(anim_sync::kRemovalOutlineMs), roundly::kTraceFlagLocal);
                if (removedRootHwnd != nullptr) {
                    m_compactController.on_root_removed(h, m_rollback);
                    m_animGeometry.invalidate_root(h);
                    m_rgnDedup.restore_hwnd(removedRootHwnd);
                } else if (removedRootHwndCleanup != 0 && wasTracked) {
                    m_compactController.notify_structural_change(removedRootHwndCleanup);
                }
                (void)removedRootHandle;
                if (signalHealth && m_sendEvent) {
                    SetEvent(m_sendEvent);
                }

                if (wasTracked) {
                    schedule_layout_refresh(35);
                }
            }

            return S_OK;
        } catch (...) {
            return S_OK;
        }
    }

    HRESULT STDMETHODCALLTYPE OnElementStateChanged(
        InstanceHandle,
        VisualElementState,
        LPCWSTR) noexcept override {
        return S_OK;
    }

private:
    static LRESULT CALLBACK taskbar_subclass_proc(
        HWND hwnd,
        UINT uMsg,
        WPARAM wParam,
        LPARAM lParam,
        UINT_PTR uIdSubclass,
        DWORD_PTR dwRefData) noexcept {
        try {
            auto* self = reinterpret_cast<RoundlyTapSite*>(dwRefData);
            if (uMsg == WM_NCDESTROY) {
                RemoveWindowSubclass(hwnd, taskbar_subclass_proc, uIdSubclass);
                if (self) {
                    std::lock_guard<std::mutex> lock(self->m_subclassMutex);
                    self->m_subclassedHwnds.erase(hwnd);
                }
                return DefSubclassProc(hwnd, uMsg, wParam, lParam);
            }

            if (self && !self->m_stopping.load(std::memory_order_acquire)) {
                if (uMsg == WM_WINDOWPOSCHANGED || uMsg == WM_DPICHANGED || uMsg == WM_DISPLAYCHANGE) {
                    self->schedule_layout_refresh(20);
                } else if (uMsg == WM_THEMECHANGED ||
                           uMsg == WM_SETTINGCHANGE ||
                           (uMsg == WM_POWERBROADCAST &&
                            (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND))) {
                    self->m_needRefreshWallpaperBrush.store(true, std::memory_order_release);
                    self->schedule_layout_refresh(120);
                }
            }
        } catch (...) {
        }
        return DefSubclassProc(hwnd, uMsg, wParam, lParam);
    }

    void register_xaml_properties() noexcept {
        try {
            m_xamlBackend.register_property(kPropOpacity, wux::UIElement::OpacityProperty());
            m_xamlBackend.register_property(kPropWidth, wux::FrameworkElement::WidthProperty());
            m_xamlBackend.register_property(kPropHeight, wux::FrameworkElement::HeightProperty());
            m_xamlBackend.register_property(kPropMaxWidth, wux::FrameworkElement::MaxWidthProperty());
            m_xamlBackend.register_property(kPropMaxHeight, wux::FrameworkElement::MaxHeightProperty());
            m_xamlBackend.register_property(kPropMargin, wux::FrameworkElement::MarginProperty());
            m_xamlBackend.register_property(kPropHAlign, wux::FrameworkElement::HorizontalAlignmentProperty());
            m_xamlBackend.register_property(kPropVAlign, wux::FrameworkElement::VerticalAlignmentProperty());
            m_xamlBackend.register_property(kPropBorderCornerRadius, wux::Controls::Border::CornerRadiusProperty());
            m_xamlBackend.register_property(kPropControlCornerRadius, wux::Controls::Control::CornerRadiusProperty());
            m_xamlBackend.register_property(kPropBorderThickness, wux::Controls::Border::BorderThicknessProperty());
            m_xamlBackend.register_property(kPropRenderTransform, wux::UIElement::RenderTransformProperty());
        } catch (...) {
        }
    }

    void install_taskbar_subclasses() noexcept {
        try {
            const DWORD curTid = GetCurrentThreadId();
            auto hwnds = enumerate_process_taskbars();
            std::lock_guard<std::mutex> lock(m_subclassMutex);
            for (HWND hwnd : hwnds) {
                if (GetWindowThreadProcessId(hwnd, nullptr) != curTid) continue;
                if (m_subclassedHwnds.find(hwnd) != m_subclassedHwnds.end()) continue;
                if (SetWindowSubclass(hwnd, taskbar_subclass_proc, kTaskbarSubclassId, reinterpret_cast<DWORD_PTR>(this))) {
                    m_subclassedHwnds.insert(hwnd);
                }
            }
        } catch (...) {
        }
    }

    void remove_all_subclasses_and_restore_rgn() noexcept {
        try {
            const DWORD curTid = GetCurrentThreadId();
            std::vector<HWND> hwnds;
            {
                std::lock_guard<std::mutex> lock(m_subclassMutex);
                hwnds.assign(m_subclassedHwnds.begin(), m_subclassedHwnds.end());
                m_subclassedHwnds.clear();
            }
            for (HWND hwnd : hwnds) {
                if (IsWindow(hwnd)) {
                    if (GetWindowThreadProcessId(hwnd, nullptr) == curTid) {
                        RemoveWindowSubclass(hwnd, taskbar_subclass_proc, kTaskbarSubclassId);
                    }
                }
            }
            m_rgnDedup.restore_all();
        } catch (...) {
        }
    }

    void restore_all_window_rgns() noexcept {
        try {
            m_rgnDedup.restore_all();
        } catch (...) {
        }
    }

    void cleanup_timer() noexcept {
        try {
            PTP_TIMER t = nullptr;
            {
                std::lock_guard<std::mutex> lock(m_timerMutex);
                m_stopping.store(true, std::memory_order_release);
                t = m_timer;
                m_timer = nullptr;
            }
            if (t) {
                SetThreadpoolTimer(t, nullptr, 0, 0);
                if (m_timerThreadId.load(std::memory_order_acquire) != GetCurrentThreadId()) {
                    WaitForThreadpoolTimerCallbacks(t, TRUE);
                }
                CloseThreadpoolTimer(t);
            }
        } catch (...) {
        }
    }

    void schedule_layout_refresh(DWORD delayMs) noexcept {
        try {
            std::lock_guard<std::mutex> lock(m_timerMutex);
            if (m_stopping.load(std::memory_order_acquire)) return;
            if (!m_timer) {
                m_timer = CreateThreadpoolTimer(debounce_timer_cb, this, nullptr);
            }
            if (m_timer) {
                ULARGE_INTEGER ul{};
                ul.QuadPart = static_cast<ULONGLONG>(-static_cast<LONGLONG>(delayMs) * 10000LL);
                FILETIME ft{ ul.LowPart, ul.HighPart };
                SetThreadpoolTimer(m_timer, &ft, 0, 20);
            }
        } catch (...) {
        }
    }

    static void CALLBACK debounce_timer_cb(PTP_CALLBACK_INSTANCE, PVOID ctx, PTP_TIMER) noexcept {
        auto* self = static_cast<RoundlyTapSite*>(ctx);
        if (!self) return;
        self->m_timerThreadId.store(GetCurrentThreadId(), std::memory_order_release);
        if (!self->m_stopping.load(std::memory_order_acquire)) {
            self->dispatch_to_ui([self]() {
                self->apply_current_config_on_ui_thread();
            });
        }
        self->m_timerThreadId.store(0, std::memory_order_release);
    }

    template <typename Fn>
    bool dispatch_to_ui(Fn&& fn, bool allowWhenStopping = false) noexcept {
        try {
            if (!allowWhenStopping && m_stopping.load(std::memory_order_acquire)) return false;
            winrt::com_ptr<RoundlyTapSite> selfRef;
            selfRef.copy_from(this);
            auto wrapped = [selfRef, allowWhenStopping, f = std::forward<Fn>(fn)]() mutable noexcept {
                try {
                    if (allowWhenStopping || !selfRef->m_stopping.load(std::memory_order_acquire)) {
                        f();
                    }
                } catch (...) {
                }
            };

            winrt::Windows::UI::Core::CoreDispatcher coreDisp{ nullptr };
            winrt::Windows::System::DispatcherQueue dq{ nullptr };
            {
                std::lock_guard<std::mutex> lock(m_comMutex);
                coreDisp = m_coreDisp;
                dq = m_dq;
            }

            if (coreDisp) {
                try {
                    coreDisp.RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Normal, std::move(wrapped));
                    return true;
                } catch (...) {
                }
            } else if (dq) {
                try {
                    if (dq.TryEnqueue(std::move(wrapped))) {
                        return true;
                    }
                } catch (...) {
                }
            } else if (allowWhenStopping) {
                // No XAML dispatcher exists in isolated mocks. Teardown has no UI work to queue.
                wrapped();
                return true;
            }
        } catch (...) {
        }
        return false;
    }

    void close_external_surface_handle() noexcept {
        std::lock_guard<std::mutex> lock(m_surfaceMutex);
        for (auto& [monKey, handle] : m_pendingSurfacesByMonitor) {
            (void)monKey;
            if (handle) {
                CloseHandle(handle);
            }
        }
        m_pendingSurfacesByMonitor.clear();
        m_boundSurfacesByMonitor.clear();
        m_lastAcceptedSurfaceHandleByMonitor.clear();
    }

    winrt::com_ptr<IXamlDiagnostics> local_diag() noexcept {
        std::lock_guard<std::mutex> lock(m_comMutex);
        winrt::com_ptr<IXamlDiagnostics> local;
        local.copy_from(m_diag.get());
        return local;
    }

    bool rollback_synthetic_handle(uint64_t handle) noexcept {
        wux::DependencyObject object{ nullptr };
        {
            std::lock_guard<std::mutex> lock(m_syntheticMutex);
            auto it = m_syntheticObjects.find(handle);
            if (it == m_syntheticObjects.end()) return true;
            object = it->second;
        }
        if (!object) return false;
        const RollbackStats stats = m_rollback.rollback_element(handle);
        if (stats.failedOps != 0) return false;
        m_xamlBackend.unregister_element(handle);
        std::lock_guard<std::mutex> lock(m_syntheticMutex);
        m_syntheticObjects.erase(handle);
        return true;
    }

    void perform_ui_teardown_on_current_thread() noexcept {
        flush_transition_trace_log();
        release_all_motion_and_clear(true);
        m_compactController.reset_all(m_rollback);
        reset_anim_sync_state();
        remove_all_subclasses_and_restore_rgn();
        cleanup_all_persistent_trees();
        m_rollback.rollback_all();
        {
            std::lock_guard<std::mutex> lock(m_syntheticMutex);
            m_syntheticObjects.clear();
        }
        m_pipOriginByHandle.clear();
        m_loggedPipOverlapHandles.clear();
        m_loggedUnconfirmedRoots.clear();
        m_lastStateLogByMonitor.clear();
        m_fitSettleByMonitor.clear();
        m_lastFitcheckByMonitor.clear();
        {
            std::lock_guard<std::mutex> alock(m_appearanceMutex);
            m_appearanceCache.clear_all();
        }
        {
            std::lock_guard<std::mutex> olock(m_outboundMutex);
            m_pendingAppliedAppearances.clear();
            m_lastQueuedAppliedByMonitor.clear();
            m_retryAppliedsByMonitor.clear();
            m_retryLayoutsByMonitor.clear();
            m_pendingLayoutFrames.clear();
            m_lastSentLayoutsByMonitor.clear();
            m_pendingSurfaceStates.clear();
            m_pendingMotionPlans.clear();
            m_traceMetaByMonitor.clear();
            m_pointerMailbox.reset();
            m_pointerMonitors.clear();
        }
        m_xamlBackend.clear_elements();
        {
            std::lock_guard<std::mutex> lock(m_treeMutex);
            m_treeIndex.clear();
            m_rootToHwnd.clear();
            m_roleHandles.clear();
            m_handleRole.clear();
            m_liveObjects.clear();
            m_profileDepartedHandles.clear();
            ++m_treeGeneration;
        }
        close_external_surface_handle();
    }

    void queue_applied_appearance_if_changed(const RoundlyMonitorAppearancePayload& payload) noexcept {
        try {
            const uint32_t monKey = payload.analysis.monitorKey;
            bool shouldWake = false;
            {
                std::lock_guard<std::mutex> lock(m_outboundMutex);
                auto it = m_lastQueuedAppliedByMonitor.find(monKey);
                if (it != m_lastQueuedAppliedByMonitor.end() &&
                    it->second.daemonEpoch == payload.daemonEpoch &&
                    it->second.serial == payload.serial &&
                    it->second.tier == payload.effectiveTier &&
                    it->second.flags == payload.flags &&
                    it->second.reason == payload.fallbackReason) {
                    return;
                }
                m_lastQueuedAppliedByMonitor[monKey] = SentAppliedKey{
                    payload.daemonEpoch,
                    payload.serial,
                    payload.effectiveTier,
                    payload.flags,
                    payload.fallbackReason
                };
                m_retryAppliedsByMonitor.erase(monKey);
                bool replaced = false;
                for (auto& queued : m_pendingAppliedAppearances) {
                    if (queued.analysis.monitorKey == monKey) {
                        queued = payload;
                        replaced = true;
                        break;
                    }
                }
                if (!replaced) {
                    if (m_pendingAppliedAppearances.size() >= 16) {
                        m_pendingAppliedAppearances.pop_front();
                    }
                    m_pendingAppliedAppearances.push_back(payload);
                }
                shouldWake = true;
            }
            if (shouldWake && m_sendEvent) {
                SetEvent(m_sendEvent);
            }
        } catch (...) {
        }
    }

    void queue_tap_log(const std::string& line) noexcept {
        try {
            {
                std::lock_guard<std::mutex> lock(m_outboundMutex);
                if (m_logQueue.size() >= 256) {
                    m_logQueue.pop_front();
                }
                m_logQueue.push_back(line);
            }
            if (m_sendEvent) SetEvent(m_sendEvent);
        } catch (...) {
        }
    }

    bool motion_plan_enabled() noexcept {
        std::lock_guard<std::mutex> lock(m_outboundMutex);
        return m_motionChannel.can_send_plan();
    }

    bool motion_surface_enabled() noexcept {
        std::lock_guard<std::mutex> lock(m_outboundMutex);
        return m_motionChannel.can_send_surface();
    }

    void queue_motion_plan(const RoundlyMotionPlanHeader& header,
                           const std::vector<RoundlyMotionPlanRecord>& records) noexcept {
        try {
            const std::vector<uint8_t> bytes = motion_encode_plan(
                header, records.empty() ? nullptr : records.data());
            if (bytes.empty()) return;
            std::lock_guard<std::mutex> lock(m_outboundMutex);
            if (!m_motionChannel.can_send_plan()) return;
            PendingMotionPlan pending{};
            pending.header = header;
            pending.bytes = bytes;
            m_pendingMotionPlans[header.monitorKey] = std::move(pending);
            if (m_sendEvent) SetEvent(m_sendEvent);
        } catch (...) {
        }
    }

    void queue_surface_state(const RoundlySurfaceStatePayload& st) noexcept {
        try {
            if (!is_valid_surface_state(st)) return;
            std::lock_guard<std::mutex> lock(m_outboundMutex);
            if (!m_motionChannel.can_send_surface()) return;
            m_pendingSurfaceStates[st.monitorKey] = st;
            if (m_sendEvent) SetEvent(m_sendEvent);
        } catch (...) {
        }
    }

    // Completes the motion surface lifecycle once a submitted plan has settled:
    // clears the local sampler and queues one SurfaceState Released so render drops its
    // plan and daemon releases the in-use surface guard. No periodic timer remains after settle.
    void release_finished_motion_plans() noexcept {
        try {
            const uint64_t nowQpc = tap_qpc_now();
            std::vector<uint32_t> finished;
            bool anyActive = false;
            {
                std::lock_guard<std::mutex> lock(m_motionMutex);
                for (auto& [mon, smp] : m_motionSamplers) {
                    if (!smp.has_plan()) continue;
                    if (smp.active(nowQpc)) {
                        anyActive = true;
                    } else {
                        finished.push_back(mon);
                    }
                }
            }
            for (uint32_t mon : finished) {
                queue_released_for_monitor(mon);
                std::lock_guard<std::mutex> lock(m_motionMutex);
                auto it = m_motionSamplers.find(mon);
                if (it != m_motionSamplers.end() && it->second.has_plan() && !it->second.active(nowQpc)) {
                    it->second.clear();
                    m_sourceSwitchByMonitor.erase(mon);
                }
            }
            if (anyActive) {
                schedule_layout_refresh(kMotionAppearDurationMs + 48u);
            }
        } catch (...) {
        }
    }

    void queue_released_for_monitor(uint32_t monitorKey) noexcept {
        RoundlySurfaceStatePayload released{};
        bool have = false;
        {
            std::lock_guard<std::mutex> lock(m_motionMutex);
            auto it = m_readySurfaceByMonitor.find(monitorKey);
            if (it != m_readySurfaceByMonitor.end()) {
                released = it->second;
                released.state = static_cast<uint32_t>(SurfaceStateKind::Released);
                m_readySurfaceByMonitor.erase(it);
                have = true;
            }
        }
        if (have) queue_surface_state(released);
    }

    void clear_local_motion_state() noexcept {
        std::lock_guard<std::mutex> lock(m_motionMutex);
        m_motionSamplers.clear();
        m_sourceSwitchByMonitor.clear();
    }

    void release_all_motion_and_clear(bool resetEpoch) noexcept {
        std::vector<RoundlySurfaceStatePayload> toRelease;
        {
            std::lock_guard<std::mutex> lock(m_motionMutex);
            for (auto& [mon, ready] : m_readySurfaceByMonitor) {
                (void)mon;
                RoundlySurfaceStatePayload released = ready;
                released.state = static_cast<uint32_t>(SurfaceStateKind::Released);
                toRelease.push_back(released);
            }
            m_readySurfaceByMonitor.clear();
            m_motionSamplers.clear();
            m_sourceSwitchByMonitor.clear();
        }
        for (const auto& st : toRelease) {
            queue_surface_state(st);
        }
        m_lastMotionSigByMonitor.clear();
        if (resetEpoch) {
            std::lock_guard<std::mutex> lock(m_motionMutex);
            m_motionPlanState.new_epoch();
        }
    }

    void queue_pointer_event(uint32_t monitorKey, MotionPointerPhase phase, float xPx, float yPx) noexcept {
        try {
            if (monitorKey == 0u) return;
            uint32_t epoch = 1u;
            uint32_t generation = 1u;
            {
                std::lock_guard<std::mutex> lock(m_motionMutex);
                epoch = m_motionPlanState.epoch();
                const uint32_t gen = m_motionPlanState.generation_for(monitorKey);
                generation = (gen == 0u) ? 1u : gen;
            }
            RoundlyMotionPointerPayload p{};
            p.monitorKey = monitorKey;
            p.epoch = epoch;
            p.generation = generation;
            p.phase = static_cast<uint32_t>(phase);
            p.xPx = xPx;
            p.yPx = yPx;
            p.qpc = tap_qpc_now();
            if (!is_valid_motion_pointer(p)) return;
            bool wake = false;
            {
                std::lock_guard<std::mutex> lock(m_outboundMutex);
                if (!m_motionChannel.can_send_pointer()) return;
                wake = m_pointerMailbox.post(p);
                if (wake) m_pointerMonitors.insert(monitorKey);
            }
            if (wake && m_sendEvent) SetEvent(m_sendEvent);
        } catch (...) {
        }
    }

    void maybe_emit_motion_plan(
        uint32_t monitorKey,
        uint64_t rootH,
        float bgOriginX,
        float bgOriginY,
        uint64_t animTid,
        bool animNewTransition,
        const RoundlyLayoutFrame& layoutFrame,
        const std::vector<MeasuredElement>& elements,
        uint64_t animNowMs) noexcept {
        try {
            if (m_motionPlanResync.exchange(false, std::memory_order_acq_rel)) {
                m_lastMotionSigByMonitor.clear();
            }
            if (!motion_plan_enabled()) {
                m_lastMotionSigByMonitor.erase(monitorKey);
                bool requestRetry = false;
                {
                    std::lock_guard<std::mutex> lock(m_outboundMutex);
                    if (m_motionChannel.can_retry()) {
                        m_needMotionCaps = true;
                        requestRetry = true;
                    }
                }
                if (requestRetry && m_sendEvent) SetEvent(m_sendEvent);
                return;
            }
            std::vector<TapMotionElement> candidates;
            candidates.reserve(elements.size() + 8);
            auto find_shape_style = [&](const anim_sync::RectF& r, float& outRadius, float& outExp) {
                outRadius = std::min(r.w, r.h) * 0.25f;
                outExp = 2.0f;
                float bestOverlap = 0.0f;
                for (uint32_t i = 0; i < layoutFrame.shapeCount; ++i) {
                    const auto& sh = layoutFrame.shapes[i];
                    const float x0 = std::max(r.x, sh.x);
                    const float y0 = std::max(r.y, sh.y);
                    const float x1 = std::min(r.x + r.w, sh.x + sh.w);
                    const float y1 = std::min(r.y + r.h, sh.y + sh.h);
                    if (x1 <= x0 || y1 <= y0) continue;
                    const float overlap = (x1 - x0) * (y1 - y0);
                    if (overlap > bestOverlap) {
                        bestOverlap = overlap;
                        outRadius = sh.cornerRadius;
                        outExp = sh.squircleExp;
                    }
                }
            };
            for (const auto& me : elements) {
                if (me.handle == 0) continue;
                const auto* rec = m_animGeometry.find(rootH, me.handle);
                if (!rec || !rec->present) continue;
                const uint32_t role = motion_role_for_element_kind(me.kind);
                if (role == 0u || role >= static_cast<uint32_t>(MotionRole::Count)) continue;
                const anim_sync::RectF to{ me.x, me.y, me.w, me.h };
                if (!motion_rect_valid_for_plan(to)) continue;
                anim_sync::RectF from{ rec->previous.x - bgOriginX, rec->previous.y - bgOriginY,
                                       rec->previous.w, rec->previous.h };
                const bool hasFrom = rec->hasPrevious && motion_rect_valid_for_plan(from);
                TapMotionElement el{};
                el.token = rec->token;
                el.role = role;
                el.to = to;
                el.from = hasFrom ? from : to;
                el.hasFrom = hasFrom;
                el.action = hasFrom ? MotionAction::Move : MotionAction::Appear;
                find_shape_style(to, el.cornerRadius, el.squircleExp);
                candidates.push_back(el);
            }
            const auto outlines = m_animGeometry.removal_outlines(animNowMs);
            for (const auto& o : outlines) {
                if (o.rootH != rootH) continue;
                const auto* rec = m_animGeometry.find_by_token(o.token);
                uint32_t role = 0u;
                if (rec) {
                    role = motion_role_for_element_kind(static_cast<TaskbarElementKind>(rec->role));
                }
                if (role == 0u || role >= static_cast<uint32_t>(MotionRole::Count)) continue;
                const anim_sync::RectF to{ o.rect.x - bgOriginX, o.rect.y - bgOriginY, o.rect.w, o.rect.h };
                if (!motion_rect_valid_for_plan(to)) continue;
                TapMotionElement el{};
                el.token = o.token;
                el.role = role;
                el.to = to;
                el.from = to;
                el.hasFrom = false;
                el.action = MotionAction::Remove;
                find_shape_style(to, el.cornerRadius, el.squircleExp);
                candidates.push_back(el);
            }
            const std::vector<RoundlyMotionPlanRecord> records = build_tap_motion_plan_records(candidates);
            if (records.empty()) return;
            const uint64_t sig = motion_plan_records_signature(records);
            auto lastSigIt = m_lastMotionSigByMonitor.find(monitorKey);
            const bool sigChanged = (lastSigIt == m_lastMotionSigByMonitor.end()) || (lastSigIt->second != sig);
            if (!animNewTransition && !sigChanged) return;
            uint64_t transitionId = animNewTransition ? animTid : 0ull;
            uint64_t lastTid = 0ull;
            {
                std::lock_guard<std::mutex> lock(m_motionMutex);
                lastTid = m_motionPlanState.last_transition_for(monitorKey);
            }
            if (transitionId == 0ull || transitionId == lastTid) {
                transitionId = next_anim_transition_id();
            }
            const uint64_t startQpc = tap_qpc_now();
            RoundlyMotionPlanHeader header{};
            std::vector<RoundlyMotionPlanRecord> built;
            bool builtOk = false;
            {
                std::lock_guard<std::mutex> lock(m_motionMutex);
                builtOk = m_motionPlanState.build_plan(
                    monitorKey, transitionId, kMotionAppearDurationMs, startQpc, records, header, built);
                if (builtOk) {
                    m_motionSamplers[monitorKey].submit(
                        header, built.data(), startQpc, tap_qpc_frequency());
                }
            }
            if (!builtOk) return;
            m_lastMotionSigByMonitor[monitorKey] = sig;
            queue_motion_plan(header, built);
            schedule_layout_refresh(kMotionAppearDurationMs + 48u);
        } catch (...) {
        }
    }

    // Must be called while m_treeMutex is held.
    bool queue_role_health_if_changed_locked(RoundlyRoleHealthPayload& outHealth, bool forceQueue) noexcept {
        try {
            outHealth = SelectorEngine::compute_role_health(m_roleHandles, m_treeIndex.size(), m_selectorProfile);
            std::lock_guard<std::mutex> olock(m_outboundMutex);
            const bool changed = forceQueue ||
                !m_hasReportedRoleHealth ||
                outHealth.foundRoleMask != m_lastReportedRoleMask ||
                outHealth.observationOnly != m_lastReportedObservationOnly ||
                outHealth.stylingAllowed != m_lastReportedStylingAllowed ||
                std::strncmp(outHealth.profileId, m_lastReportedProfileId, sizeof(outHealth.profileId)) != 0;
            if (!changed) {
                return false;
            }
            m_pendingRoleHealth = outHealth;
            m_hasPendingRoleHealth = true;
            m_hasReportedRoleHealth = true;
            m_lastReportedRoleMask = outHealth.foundRoleMask;
            m_lastReportedObservationOnly = outHealth.observationOnly;
            m_lastReportedStylingAllowed = outHealth.stylingAllowed;
            std::memcpy(m_lastReportedProfileId, outHealth.profileId, sizeof(m_lastReportedProfileId));
            return true;
        } catch (...) {
            return false;
        }
    }

    static void CALLBACK daemon_exit_wait_cb(PVOID lpParameter, BOOLEAN /*timerOrWaitFired*/) noexcept {
        auto* self = static_cast<RoundlyTapSite*>(lpParameter);
        if (!self || self->m_stopping.load(std::memory_order_acquire)) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(self->m_configMutex);
            self->m_config.enabled = 0;
        }
        self->queue_tap_log("Daemon process terminated unexpectedly; reverting taskbar visual state");
        self->dispatch_to_ui([self]() { self->apply_reset_on_ui_thread(); });
    }

    void clear_daemon_watcher() noexcept {
        HANDLE waitHandle = nullptr;
        HANDLE procHandle = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_daemonMutex);
            waitHandle = m_daemonWait;
            m_daemonWait = nullptr;
            procHandle = m_daemonHandle;
            m_daemonHandle = nullptr;
            m_daemonPid = 0;
        }
        if (waitHandle) {
            UnregisterWaitEx(waitHandle, INVALID_HANDLE_VALUE);
        }
        if (procHandle) {
            CloseHandle(procHandle);
        }
    }

    void start_daemon_watcher(DWORD daemonPid) noexcept {
        clear_daemon_watcher();
        if (daemonPid == 0) return;

        HANDLE hProc = OpenProcess(SYNCHRONIZE, FALSE, daemonPid);
        if (!hProc) {
            // Keep the new daemon authorized even if its process handle cannot be opened.
            std::lock_guard<std::mutex> lock(m_daemonMutex);
            m_daemonPid = daemonPid;
            return;
        }

        HANDLE hWait = nullptr;
        if (!RegisterWaitForSingleObject(
                &hWait,
                hProc,
                &RoundlyTapSite::daemon_exit_wait_cb,
                this,
                INFINITE,
                WT_EXECUTEONLYONCE)) {
            CloseHandle(hProc);
            std::lock_guard<std::mutex> lock(m_daemonMutex);
            m_daemonPid = daemonPid;
            return;
        }

        std::lock_guard<std::mutex> lock(m_daemonMutex);
        m_daemonPid = daemonPid;
        m_daemonHandle = hProc;
        m_daemonWait = hWait;
    }

    void shutdown_internal() noexcept {
        try {
            if (m_shutdownDone.exchange(true, std::memory_order_acq_rel)) {
                return;
            }
            clear_daemon_watcher();
            cleanup_timer();
            if (m_stopEvent) SetEvent(m_stopEvent);
            if (m_sendEvent) SetEvent(m_sendEvent);

            if (m_inboundServerThread.joinable()) {
                if (m_inboundServerThread.get_id() != std::this_thread::get_id()) {
                    m_inboundServerThread.join();
                } else {
                    m_inboundServerThread.detach();
                }
            }
            if (m_outboundThread.joinable()) {
                if (m_outboundThread.get_id() != std::this_thread::get_id()) {
                    m_outboundThread.join();
                } else {
                    m_outboundThread.detach();
                }
            }

            const DWORD uiTid = m_uiThreadId.load(std::memory_order_acquire);
            if (uiTid == 0 || uiTid == GetCurrentThreadId()) {
                perform_ui_teardown_on_current_thread();
            } else {
                auto doneEvt = std::shared_ptr<void>(
                    CreateEventW(nullptr, TRUE, FALSE, nullptr),
                    [](HANDLE h) noexcept { if (h) CloseHandle(h); });
                const bool queued = dispatch_to_ui([this, doneEvt]() {
                    perform_ui_teardown_on_current_thread();
                    if (doneEvt) SetEvent(doneEvt.get());
                }, true);
                if (queued && doneEvt) {
                    WaitForSingleObject(doneEvt.get(), 500);
                }
            }

            {
                std::lock_guard<std::mutex> lock(m_treeMutex);
                m_treeIndex.clear();
                m_rootToHwnd.clear();
                m_roleHandles.clear();
                m_handleRole.clear();
                m_liveObjects.clear();
            }
            {
                std::lock_guard<std::mutex> lock(m_outboundMutex);
                m_pendingLayoutFrames.clear();
                m_lastSentLayoutsByMonitor.clear();
                m_retryLayoutsByMonitor.clear();
                m_retryAppliedsByMonitor.clear();
            }

            winrt::com_ptr<IVisualTreeService3> localVts;
            {
                std::lock_guard<std::mutex> lock(m_comMutex);
                localVts = std::move(m_vts);
                m_vts = nullptr;
                m_diag = nullptr;
                m_site = nullptr;
                m_coreDisp = nullptr;
                m_dq = nullptr;
            }
            if (localVts && !m_unadvised.exchange(true, std::memory_order_acq_rel)) {
                localVts->UnadviseVisualTreeChange(this);
            }
        } catch (...) {
        }
    }

    // =========================================================================
    // UI Thread: Style & Layout Application
    // =========================================================================
    wux::FrameworkElement get_first_element(TaskbarNodeRole role, uint64_t* outHandle = nullptr) noexcept {
        try {
            std::lock_guard<std::mutex> lock(m_treeMutex);
            auto it = m_roleHandles.find(role);
            if (it == m_roleHandles.end() || it->second.empty()) return nullptr;
            for (uint64_t h : it->second) {
                auto oit = m_liveObjects.find(h);
                if (oit != m_liveObjects.end() && oit->second) {
                    if (auto fe = oit->second.try_as<wux::FrameworkElement>()) {
                        if (outHandle) *outHandle = h;
                        return fe;
                    }
                }
            }
        } catch (...) {
        }
        return nullptr;
    }

    std::vector<std::pair<uint64_t, wux::FrameworkElement>> get_all_elements(TaskbarNodeRole role) noexcept {
        std::vector<std::pair<uint64_t, wux::FrameworkElement>> out;
        try {
            std::lock_guard<std::mutex> lock(m_treeMutex);
            auto it = m_roleHandles.find(role);
            if (it == m_roleHandles.end()) return out;
            for (uint64_t h : it->second) {
                auto oit = m_liveObjects.find(h);
                if (oit != m_liveObjects.end() && oit->second) {
                    if (auto fe = oit->second.try_as<wux::FrameworkElement>()) {
                        out.emplace_back(h, fe);
                    }
                }
            }
        } catch (...) {
        }
        return out;
    }

    void bind_pending_external_surfaces(const wuc::Compositor& compositor) noexcept {
        try {
            std::unordered_map<uint32_t, HANDLE> toBind;
            {
                std::lock_guard<std::mutex> lock(m_surfaceMutex);
                if (m_pendingSurfacesByMonitor.empty()) return;
                toBind.swap(m_pendingSurfacesByMonitor);
            }

            auto interop = compositor.try_as<ABI::Windows::UI::Composition::ICompositorInterop>();
            for (auto& [monKey, hToBind] : toBind) {
                if (!hToBind) continue;
                if (interop) {
                    wuc::ICompositionSurface surf{ nullptr };
                    HRESULT hr = interop->CreateCompositionSurfaceForHandle(
                        hToBind,
                        reinterpret_cast<ABI::Windows::UI::Composition::ICompositionSurface**>(winrt::put_abi(surf)));
                    if (SUCCEEDED(hr) && surf) {
                        std::lock_guard<std::mutex> lock(m_surfaceMutex);
                        m_boundSurfacesByMonitor.insert_or_assign(monKey, surf);
                    }
                }
                CloseHandle(hToBind);
            }
        } catch (...) {
        }
    }

    wuc::ICompositionSurface get_bound_surface_for_monitor(uint32_t monitorKey, bool isPrimaryTaskbar) noexcept {
        try {
            std::lock_guard<std::mutex> lock(m_surfaceMutex);
            auto it = m_boundSurfacesByMonitor.find(monitorKey);
            if (it != m_boundSurfacesByMonitor.end() && it->second) {
                return it->second;
            }
            if (isPrimaryTaskbar) {
                auto legacyIt = m_boundSurfacesByMonitor.find(0u);
                if (legacyIt != m_boundSurfacesByMonitor.end() && legacyIt->second) {
                    return legacyIt->second;
                }
            }
        } catch (...) {
        }
        return nullptr;
    }

    void cleanup_persistent_tree_for_handle(uint64_t h) noexcept {
        try {
            auto it = m_persistentTrees.find(h);
            if (it != m_persistentTrees.end()) {
                if (it->second.monitorKey != 0u) {
                    queue_pointer_event(it->second.monitorKey, MotionPointerPhase::Cancel, 0.0f, 0.0f);
                }
                it->second.tree.reset_interaction(false);
                it->second.detach_hover_events();
                it->second.tree.reset();
                m_persistentTrees.erase(it);
            }
            for (auto& [k, slot] : m_persistentTrees) {
                (void)k;
                if (slot.hoverHostHandle == h) {
                    if (slot.monitorKey != 0u) {
                        queue_pointer_event(slot.monitorKey, MotionPointerPhase::Cancel, 0.0f, 0.0f);
                    }
                    slot.tree.reset_interaction(false);
                    slot.tree.set_hover_active(false, nullptr, 0.0f, false);
                    slot.detach_hover_events();
                    slot.hoverHostHandle = 0;
                    slot.isHovered = false;
                    slot.hoverEligible = false;
                }
            }
        } catch (...) {
        }
    }

    void cleanup_all_persistent_trees() noexcept {
        try {
            for (auto& [k, slot] : m_persistentTrees) {
                (void)k;
                if (slot.monitorKey != 0u) {
                    queue_pointer_event(slot.monitorKey, MotionPointerPhase::Cancel, 0.0f, 0.0f);
                }
                slot.tree.reset_interaction(false);
                slot.detach_hover_events();
                slot.tree.reset();
            }
            m_persistentTrees.clear();
        } catch (...) {
        }
    }

    void apply_reset_on_ui_thread() noexcept {
        try {
            flush_transition_trace_log();
            release_all_motion_and_clear(true);
            m_compactController.reset_all(m_rollback);
            reset_anim_sync_state();
            cleanup_all_persistent_trees();
            m_rollback.rollback_all();
            for (const auto& [sh, obj] : m_syntheticObjects) {
                (void)obj;
                m_xamlBackend.unregister_element(sh);
            }
            m_syntheticObjects.clear();
            m_pipOriginByHandle.clear();
            m_loggedPipOverlapHandles.clear();
            m_loggedUnconfirmedRoots.clear();
            m_lastStateLogByMonitor.clear();
            m_fitSettleByMonitor.clear();
            {
                // T14: Reset stays inside the current daemon epoch session boundary.
                // Payloads are dropped, but serial watermarks are kept so replayed stale commands stay rejected
                // until a newer daemon epoch (or full TAP teardown) begins.
                std::lock_guard<std::mutex> alock(m_appearanceMutex);
                m_appearanceCache.clear_payloads_keep_watermarks();
            }
            m_loggedVisualDump.store(false, std::memory_order_release);
            m_loggedT1Caps.store(false, std::memory_order_release);
            m_loggedObserveHold.store(false, std::memory_order_release);
            {
                std::lock_guard<std::mutex> olock(m_outboundMutex);
                m_pendingAppliedAppearances.clear();
                m_lastQueuedAppliedByMonitor.clear();
                m_retryAppliedsByMonitor.clear();
                m_retryLayoutsByMonitor.clear();
            }
            restore_all_window_rgns();
        } catch (...) {
        }
    }

    void dump_visual_tree_snapshot_once(
        HWND tbHwnd,
        const wux::FrameworkElement& taskbarFrame,
        const wux::FrameworkElement& bgControl,
        float dpiScale,
        const std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>>& rolesMap,
        const std::unordered_map<uint64_t, wux::DependencyObject>& liveSnap) noexcept {
        try {
            if (!isPrimaryWindow(tbHwnd) || m_loggedVisualDump.exchange(true, std::memory_order_acq_rel)) {
                return;
            }
            const wux::UIElement refEl = bgControl
                ? bgControl.try_as<wux::UIElement>()
                : taskbarFrame.try_as<wux::UIElement>();
            auto frameEl = taskbarFrame.try_as<wux::UIElement>();

            auto narrow = [](const std::wstring& ws) -> std::string {
                if (ws.empty()) return "";
                std::string out;
                out.reserve(ws.size());
                for (wchar_t ch : ws) {
                    out.push_back((ch >= 32 && ch < 127) ? static_cast<char>(ch) : '?');
                }
                return out;
            };

            auto fmt_box = [&](const wux::FrameworkElement& fe, const wux::UIElement& ref) -> std::string {
                if (!fe || !ref) return "null";
                try {
                    auto xf = fe.TransformToVisual(ref);
                    wf::Rect r = xf.TransformBounds(wf::Rect{
                        0.0f, 0.0f,
                        static_cast<float>(fe.ActualWidth()),
                        static_cast<float>(fe.ActualHeight()) });
                    char buf[96]{};
                    snprintf(buf, sizeof(buf), "[%.1f,%.1f %.1fx%.1f]",
                        r.X * dpiScale, r.Y * dpiScale, r.Width * dpiScale, r.Height * dpiScale);
                    return std::string(buf);
                } catch (...) {
                    return "xfErr";
                }
            };

            auto fmt_fe_props = [&](const wux::FrameworkElement& fe) -> std::string {
                if (!fe) return "";
                try {
                    auto vis = (fe.Visibility() == wux::Visibility::Visible) ? "V" : "C";
                    double op = fe.Opacity();
                    double w = fe.Width();
                    double h = fe.Height();
                    double aw = fe.ActualWidth();
                    double ah = fe.ActualHeight();
                    auto m = fe.Margin();
                    int ha = static_cast<int>(fe.HorizontalAlignment());
                    int va = static_cast<int>(fe.VerticalAlignment());
                    std::string nameId = roundly::tap::debug_identifier(std::wstring(fe.Name()));
                    std::string aidId = roundly::tap::debug_identifier(
                        std::wstring(wux::Automation::AutomationProperties::GetAutomationId(fe)));
                    char buf[256]{};
                    snprintf(buf, sizeof(buf),
                        "vis=%s op=%.2f aw=%.1f ah=%.1f W=%.1f H=%.1f M=(%.1f,%.1f,%.1f,%.1f) A=(%d,%d) name=%s aid=%s",
                        vis, op, aw, ah, std::isnan(w) ? -1.0 : w, std::isnan(h) ? -1.0 : h,
                        m.Left, m.Top, m.Right, m.Bottom, ha, va, nameId.c_str(), aidId.c_str());
                    return std::string(buf);
                } catch (...) {
                    return "propErr";
                }
            };

            RECT wr{}, cr{};
            if (tbHwnd) {
                GetWindowRect(tbHwnd, &wr);
                GetClientRect(tbHwnd, &cr);
            }
            char hdr[256]{};
            snprintf(hdr, sizeof(hdr),
                "[TAPDUMP] hwnd=%p win=%ldx%ld cli=%ldx%ld dpi=%.2f frameBg=%s bgFrame=%s",
                tbHwnd, wr.right - wr.left, wr.bottom - wr.top, cr.right, cr.bottom, dpiScale,
                fmt_box(taskbarFrame, refEl).c_str(), fmt_box(bgControl, frameEl).c_str());
            queue_tap_log(hdr);

            auto dump_subtree = [&](const char* tag, const wux::DependencyObject& rootObj, int maxDepth, int& budget) {
                auto rec = [&](auto& self, const wux::DependencyObject& cur, int depth) -> void {
                    if (!cur || depth > maxDepth || budget <= 0) return;
                    --budget;
                    std::string typeStr = narrow(std::wstring(winrt::get_class_name(cur)));
                    auto fe = cur.try_as<wux::FrameworkElement>();
                    std::string line = "[TAPDUMP] ";
                    line += tag;
                    line += std::string(depth * 2, ' ');
                    line += typeStr;
                    if (fe) {
                        line += " bg=" + fmt_box(fe, refEl) + " " + fmt_fe_props(fe);
                    }
                    queue_tap_log(line);
                    const int cc = wux::Media::VisualTreeHelper::GetChildrenCount(cur);
                    for (int i = 0; i < cc && budget > 0; ++i) {
                        self(self, wux::Media::VisualTreeHelper::GetChild(cur, i), depth + 1);
                    }
                };
                rec(rec, rootObj, 0);
            };

            auto dump_role = [&](const char* rname, TaskbarNodeRole role, bool subtree, int maxDepth, int maxItems) {
                auto rit = rolesMap.find(role);
                if (rit == rolesMap.end()) {
                    queue_tap_log(std::string("[TAPDUMP] role ") + rname + ": <none>");
                    return;
                }
                int dumped = 0;
                for (uint64_t h : rit->second) {
                    auto oit = liveSnap.find(h);
                    if (oit == liveSnap.end() || !oit->second) continue;
                    auto fe = oit->second.try_as<wux::FrameworkElement>();
                    queue_tap_log(std::string("[TAPDUMP] role ") + rname + " h=" + std::to_string(h) +
                        " bg=" + fmt_box(fe, refEl) + " fr=" + fmt_box(fe, frameEl) + " " + fmt_fe_props(fe));
                    if (subtree && dumped < maxItems) {
                        int budget = 24;
                        dump_subtree(rname, oit->second, maxDepth, budget);
                    }
                    ++dumped;
                }
            };

            dump_role("StartButton", TaskbarNodeRole::StartButton, true, 3, 2);
            dump_role("SearchOrSystem", TaskbarNodeRole::SearchOrSystemButton, false, 0, 0);
            dump_role("Widgets", TaskbarNodeRole::WidgetsButton, false, 0, 0);
            dump_role("AppButton", TaskbarNodeRole::AppButton, true, 2, 1);
            dump_role("SystemTrayFrame", TaskbarNodeRole::SystemTrayFrame, true, 4, 1);
            dump_role("TrayChevron", TaskbarNodeRole::TrayChevronButton, true, 2, 1);
            dump_role("TrayIcon", TaskbarNodeRole::TrayIcon, true, 2, 4);
            dump_role("ControlCenter", TaskbarNodeRole::ControlCenterButton, true, 2, 1);
            dump_role("NotificationCenter", TaskbarNodeRole::NotificationCenterButton, true, 3, 1);
            dump_role("ShowDesktop", TaskbarNodeRole::ShowDesktopButton, false, 0, 0);
            if (auto bgFillIt = rolesMap.find(TaskbarNodeRole::BackgroundFill);
                bgFillIt != rolesMap.end()) {
                for (uint64_t h : bgFillIt->second) {
                    auto oit = liveSnap.find(h);
                    if (oit == liveSnap.end() || !oit->second) continue;
                    std::string elemType = narrow(std::wstring(winrt::get_class_name(oit->second)));
                    std::string brushType = "<none>";
                    if (auto shape = oit->second.try_as<wux::Shapes::Shape>()) {
                        auto fill = shape.Fill();
                        brushType = fill ? narrow(std::wstring(winrt::get_class_name(fill))) : "<null>";
                    } else if (auto border = oit->second.try_as<wux::Controls::Border>()) {
                        auto bg = border.Background();
                        brushType = bg ? narrow(std::wstring(winrt::get_class_name(bg))) : "<null>";
                    } else if (auto panel = oit->second.try_as<wux::Controls::Panel>()) {
                        auto bg = panel.Background();
                        brushType = bg ? narrow(std::wstring(winrt::get_class_name(bg))) : "<null>";
                    }
                    queue_tap_log("[TAPDUMP] BackgroundFill h=" + std::to_string(h) +
                        " type=" + elemType + " fill=" + brushType);
                }
            } else {
                queue_tap_log("[TAPDUMP] BackgroundFill: <none>");
            }
        } catch (...) {
            queue_tap_log("[TAPDUMP] exception during snapshot");
        }
    }

    static bool isPrimaryWindow(HWND hwnd) noexcept {
        if (!hwnd) return true;
        wchar_t cls[64]{};
        GetClassNameW(hwnd, cls, 64);
        return wcscmp(cls, L"Shell_TrayWnd") == 0;
    }

    void apply_current_config_on_ui_thread() noexcept {
        try {
            if (m_stopping.load(std::memory_order_acquire)) return;

            RoundlyConfigSnapshot cfg{};
            uint32_t configRev = 1;
            {
                std::lock_guard<std::mutex> lock(m_configMutex);
                cfg = m_config;
                configRev = m_configRevision;
            }

            if (decide_tap_config_apply(cfg.enabled, RoundlyRoleHealthPayload{}) ==
                TapConfigApplyAction::ResetDisabled) {
                apply_reset_on_ui_thread();
                return;
            }

            release_finished_motion_plans();

            {
                std::lock_guard<std::mutex> lock(m_treeMutex);
                for (uint64_t h : m_profileDepartedHandles) {
                    m_rollback.rollback_element(h);
                }
                m_profileDepartedHandles.clear();
            }

            RoundlyRoleHealthPayload health{};
            {
                std::lock_guard<std::mutex> lock(m_treeMutex);
                health = SelectorEngine::compute_role_health(m_roleHandles, m_treeIndex.size(), m_selectorProfile);
            }
            if (decide_tap_config_apply(cfg.enabled, health) == TapConfigApplyAction::HoldObservation) {
                apply_reset_on_ui_thread();
                if (!m_loggedObserveHold.exchange(true, std::memory_order_acq_rel)) {
                    queue_tap_log(std::string("Observation mode holding style on profile ") +
                        ipc_fixed_string(health.profileId) + " (foundMask=" + std::to_string(health.foundRoleMask) +
                        ", criticalMask=" + std::to_string(health.criticalRoleMask) + ")");
                }
                return;
            }
            m_loggedObserveHold.store(false, std::memory_order_release);
            install_taskbar_subclasses();

            auto diag = local_diag();
            if (m_needResyncLiveObjects.exchange(false, std::memory_order_acq_rel) && diag) {
                std::vector<uint64_t> missingHandles;
                {
                    std::lock_guard<std::mutex> lock(m_treeMutex);
                    for (const auto& [h, r] : m_handleRole) {
                        (void)r;
                        if (m_liveObjects.find(h) == m_liveObjects.end()) {
                            missingHandles.push_back(h);
                        }
                    }
                }
                if (!missingHandles.empty()) {
                    std::vector<std::pair<uint64_t, wux::DependencyObject>> resolvedMissing;
                    resolvedMissing.reserve(missingHandles.size());
                    for (uint64_t mh : missingHandles) {
                        winrt::com_ptr<IInspectable> mInspAbi;
                        if (SUCCEEDED(diag->GetIInspectableFromHandle(mh, mInspAbi.put())) && mInspAbi) {
                            try {
                                wf::IInspectable mInsp{ nullptr };
                                winrt::attach_abi(mInsp, mInspAbi.detach());
                                if (auto mDep = mInsp.try_as<wux::DependencyObject>()) {
                                    resolvedMissing.emplace_back(mh, std::move(mDep));
                                }
                            } catch (...) {
                            }
                        }
                    }
                    if (!resolvedMissing.empty()) {
                        std::lock_guard<std::mutex> lock(m_treeMutex);
                        for (auto& [mh, mDep] : resolvedMissing) {
                            if (m_handleRole.find(mh) != m_handleRole.end()) {
                                m_xamlBackend.register_element(mh, mDep);
                                m_liveObjects.insert_or_assign(mh, std::move(mDep));
                            }
                        }
                    }
                }
            }

            // Snapshot tree grouping by XAML island root (isolates primary & all secondary monitors - fixes D2 & D3)
            SelectorEngine::RootRoleMap rootRoles;
            std::unordered_map<uint64_t, HWND> rootHwndSnap;
            std::unordered_map<uint64_t, wux::DependencyObject> liveSnap;
            XamlTreeIndex treeSnap;
            uint64_t treeGen = 1;
            {
                std::lock_guard<std::mutex> lock(m_treeMutex);
                rootRoles = SelectorEngine::group_roles_by_root(m_treeIndex, m_handleRole);
                rootHwndSnap = m_rootToHwnd;
                liveSnap = m_liveObjects;
                treeSnap = m_treeIndex;
                treeGen = m_treeGeneration;
            }

            auto get_role_elements = [&](
                const std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>>& rolesMap,
                TaskbarNodeRole role) -> std::vector<std::pair<uint64_t, wux::FrameworkElement>> {
                std::vector<std::pair<uint64_t, wux::FrameworkElement>> out;
                auto rit = rolesMap.find(role);
                if (rit == rolesMap.end()) return out;
                for (uint64_t h : rit->second) {
                    auto oit = liveSnap.find(h);
                    if (oit != liveSnap.end() && oit->second) {
                        if (auto fe = oit->second.try_as<wux::FrameworkElement>()) {
                            out.emplace_back(h, fe);
                        }
                    }
                }
                return out;
            };

            auto first_role_element = [&](
                const std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>>& rolesMap,
                TaskbarNodeRole role,
                uint64_t* outHandle) -> wux::FrameworkElement {
                auto list = get_role_elements(rolesMap, role);
                if (list.empty()) return nullptr;
                if (outHandle) *outHandle = list.front().first;
                return list.front().second;
            };

            std::vector<uint64_t> taskbarRoots;
            for (const auto& [rootH, rolesMap] : rootRoles) {
                if (rolesMap.find(TaskbarNodeRole::TaskbarFrame) != rolesMap.end()) {
                    taskbarRoots.push_back(rootH);
                }
            }

            // Resolve confirmed root -> HWND bindings from IDesktopWindowXamlSourceNative only (PID + class checked)
            std::unordered_map<uint64_t, HWND> confirmedHwndByRoot;
            std::unordered_map<HWND, uint32_t> confirmedHwndRefCount;
            for (uint64_t rootH : taskbarRoots) {
                HWND hFound = nullptr;
                if (auto it = rootHwndSnap.find(rootH); it != rootHwndSnap.end()) {
                    hFound = it->second;
                }
                if (!is_valid_taskbar_hwnd_for_current_process(hFound)) {
                    hFound = nullptr;
                    winrt::com_ptr<IInspectable> rootInsp;
                    if (diag && SUCCEEDED(diag->GetIInspectableFromHandle(rootH, rootInsp.put())) && rootInsp) {
                        if (auto xamlSourceNative = rootInsp.try_as<IDesktopWindowXamlSourceNative>()) {
                            HWND islandHwnd = nullptr;
                            if (SUCCEEDED(xamlSourceNative->get_WindowHandle(&islandHwnd)) && islandHwnd) {
                                HWND topTaskbar = GetAncestor(islandHwnd, GA_ROOT);
                                if (is_valid_taskbar_hwnd_for_current_process(topTaskbar)) {
                                    hFound = topTaskbar;
                                    std::lock_guard<std::mutex> lock(m_treeMutex);
                                    m_rootToHwnd[rootH] = topTaskbar;
                                }
                            }
                        }
                    }
                }
                if (is_valid_taskbar_hwnd_for_current_process(hFound)) {
                    confirmedHwndByRoot[rootH] = hFound;
                    ++confirmedHwndRefCount[hFound];
                }
            }

            std::sort(taskbarRoots.begin(), taskbarRoots.end(), [&](uint64_t a, uint64_t b) {
                HWND ha = nullptr, hb = nullptr;
                if (auto it = confirmedHwndByRoot.find(a); it != confirmedHwndByRoot.end()) ha = it->second;
                if (auto it = confirmedHwndByRoot.find(b); it != confirmedHwndByRoot.end()) hb = it->second;
                wchar_t ca[64]{}, cb[64]{};
                if (ha) GetClassNameW(ha, ca, 64);
                if (hb) GetClassNameW(hb, cb, 64);
                const bool pa = (wcscmp(ca, L"Shell_TrayWnd") == 0);
                const bool pb = (wcscmp(cb, L"Shell_TrayWnd") == 0);
                if (pa != pb) return pa > pb;
                return a < b;
            });

            const auto sizeMode = static_cast<TaskbarSizeMode>(cfg.baseLayout.sizeMode);
            const auto mode = static_cast<LayoutMode>(cfg.baseLayout.mode);
            const bool autoHideActive = detect_auto_hide_active();
            const bool batterySaverActive = query_battery_saver_active();
            const bool animEnabled = should_enable_implicit_animations(
                query_system_animations_enabled(),
                batterySaverActive);
            const bool compactRequested = resolve_compact_dock_enabled(cfg.activePresetIndex, mode);
            if (m_needRefreshWallpaperBrush.exchange(false, std::memory_order_acq_rel)) {
                for (auto& [treeH, treeSlot] : m_persistentTrees) {
                    (void)treeH;
                    treeSlot.tree.refresh_wallpaper_brush_on_resume();
                }
            }

            std::unordered_map<const void*, uint64_t> comIdToRealHandle;
            comIdToRealHandle.reserve(liveSnap.size());
            for (const auto& [lh, lObj] : liveSnap) {
                if (!lObj) continue;
                if (const void* cid = com_identity(lObj)) {
                    comIdToRealHandle.emplace(cid, lh);
                }
            }

            bool anyConfirmedRoot = false;
            std::unordered_set<uint64_t> seenSyntheticThisPass;
            auto resolve_or_register_live_handle = [&](const wux::DependencyObject& depObj) -> uint64_t {
                if (!depObj) return 0;
                const void* comId = com_identity(depObj);
                if (!comId) return 0;
                if (auto itReal = comIdToRealHandle.find(comId); itReal != comIdToRealHandle.end()) {
                    const uint64_t maybeSynth = make_synthetic_handle(comId);
                    bool hasSynth = false;
                    {
                        std::lock_guard<std::mutex> lock(m_syntheticMutex);
                        hasSynth = m_syntheticObjects.find(maybeSynth) != m_syntheticObjects.end();
                    }
                    if (hasSynth) {
                        if (!rollback_synthetic_handle(maybeSynth)) return 0;
                        m_pipOriginByHandle.erase(maybeSynth);
                        m_loggedPipOverlapHandles.erase(maybeSynth);
                        m_xamlBackend.unregister_element(maybeSynth);
                        m_syntheticObjects.erase(maybeSynth);
                    }
                    return itReal->second;
                }
                const uint64_t synthH = make_synthetic_handle(comId);
                {
                    std::lock_guard<std::mutex> lock(m_syntheticMutex);
                    auto itSyn = m_syntheticObjects.find(synthH);
                    if (itSyn == m_syntheticObjects.end() || com_identity(itSyn->second) != comId) {
                        m_syntheticObjects.insert_or_assign(synthH, depObj);
                        m_xamlBackend.register_element(synthH, depObj);
                    }
                }
                seenSyntheticThisPass.insert(synthH);
                return synthH;
            };

            for (uint64_t rootH : taskbarRoots) {
                const auto& rolesMap = rootRoles[rootH];
                uint64_t frameHandle = 0;
                auto taskbarFrame = first_role_element(rolesMap, TaskbarNodeRole::TaskbarFrame, &frameHandle);
                if (!taskbarFrame) continue;

                HWND tbHwnd = nullptr;
                if (auto hit = confirmedHwndByRoot.find(rootH); hit != confirmedHwndByRoot.end()) {
                    tbHwnd = hit->second;
                }
                const bool hasConfirmedHwndBinding =
                    is_valid_taskbar_hwnd_for_current_process(tbHwnd) &&
                    (confirmedHwndRefCount[tbHwnd] == 1u);

                auto belongs_to_taskbar_frame = [&](uint64_t h) -> bool {
                    if (h == 0 || frameHandle == 0) return false;
                    if (h == frameHandle) return true;
                    for (uint64_t anc : treeSnap.ancestor_handles(h, false)) {
                        if (anc == frameHandle) return true;
                    }
                    return false;
                };

                if (!hasConfirmedHwndBinding) {
                    m_compactController.reset_root(rootH, m_rollback);
                    m_animGeometry.invalidate_root(rootH);
                    for (const auto& [h, fe] : get_role_elements(rolesMap, TaskbarNodeRole::BackgroundControl)) {
                        (void)fe;
                        cleanup_persistent_tree_for_handle(h);
                        m_rollback.rollback_element(h);
                    }
                    for (TaskbarNodeRole role : { TaskbarNodeRole::BackgroundFill, TaskbarNodeRole::BackgroundStroke, TaskbarNodeRole::ScreenEdgeStroke }) {
                        for (const auto& [h, fe] : get_role_elements(rolesMap, role)) {
                            (void)fe;
                            if (m_rollback.has_property(h, kPropOpacity)) {
                                m_rollback.rollback_element(h);
                            }
                        }
                    }
                    if (tbHwnd) {
                        m_rgnDedup.restore_hwnd(tbHwnd);
                    }
                    if (m_loggedUnconfirmedRoots.insert(rootH).second) {
                        queue_tap_log("Skipping unconfirmed/ambiguous root->HWND binding for root=" + std::to_string(rootH));
                    }
                    continue;
                }
                m_loggedUnconfirmedRoots.erase(rootH);
                anyConfirmedRoot = true;

                wchar_t tbCls[64]{};
                GetClassNameW(tbHwnd, tbCls, 64);
                const bool isPrimary = (wcscmp(tbCls, L"Shell_TrayWnd") == 0);

                uint32_t monitorKey = 0u;
                {
                    HMONITOR hMon = MonitorFromWindow(tbHwnd, MONITOR_DEFAULTTONEAREST);
                    MONITORINFOEXW mi{};
                    mi.cbSize = sizeof(mi);
                    if (hMon && GetMonitorInfoW(hMon, &mi)) {
                        monitorKey = compute_monitor_rect_key(mi.rcMonitor);
                    }
                }

                std::optional<RoundlyMonitorAppearancePayload> optApp;
                {
                    std::lock_guard<std::mutex> alock(m_appearanceMutex);
                    const RoundlyMonitorAppearancePayload* cached = m_appearanceCache.find(monitorKey);
                    if (cached == nullptr && isPrimary) {
                        cached = m_appearanceCache.find(0u);
                    }
                    if (cached != nullptr) {
                        const auto& cand = *cached;
                        if (cand.configRevision == 0u || cfg.revision == 0u || cand.configRevision >= cfg.revision) {
                            optApp = cand;
                        }
                    }
                }
                const bool rootEffectsDisabled = (cfg.enabled == 0) ||
                    (optApp.has_value() && ((optApp->flags & kAppearanceDisabled) != 0u));
                const bool suppressNativeChrome = !rootEffectsDisabled;

                const TaskbarEdge edge = detect_taskbar_edge(tbHwnd);
                const bool vertical = RgnCalculator::is_vertical_edge(edge);
                const UINT dpi = GetDpiForWindow(tbHwnd);
                const float dpiScale = static_cast<float>(dpi > 0 ? dpi : 96u) / 96.0f;

                RECT winRc{};
                uint32_t winW = static_cast<uint32_t>(std::lround(taskbarFrame.ActualWidth() * dpiScale));
                uint32_t winH = static_cast<uint32_t>(std::lround(taskbarFrame.ActualHeight() * dpiScale));
                if (GetWindowRect(tbHwnd, &winRc)) {
                    winW = static_cast<uint32_t>(std::max<LONG>(0, winRc.right - winRc.left));
                    winH = static_cast<uint32_t>(std::max<LONG>(0, winRc.bottom - winRc.top));
                }

                // 1. Apply TaskbarSizeMode safely bounded within available HWND space, cleaning up on edge/mode change
                const float availCrossDips = (vertical ? static_cast<float>(winW) : static_cast<float>(winH)) / dpiScale;
                float targetThicknessDips = RgnCalculator::compute_taskbar_thickness_dips(sizeMode, cfg.baseLayout.customThicknessPx);
                if (availCrossDips > 20.0f) {
                    targetThicknessDips = std::clamp(targetThicknessDips, 28.0f, std::min(96.0f, availCrossDips));
                }
                const std::wstring& thicknessProp = vertical ? kPropWidth : kPropHeight;
                const std::wstring& otherThicknessProp = vertical ? kPropHeight : kPropWidth;
                if (m_rollback.has_property(frameHandle, otherThicknessProp)) {
                    m_rollback.rollback_element(frameHandle);
                    m_pipOriginByHandle.clear();
                }
                if (sizeMode != TaskbarSizeMode::Standard) {
                    m_rollback.set_property(frameHandle, thicknessProp, PropertyValue::from(winrt::box_value(static_cast<double>(targetThicknessDips))));
                } else if (m_rollback.has_property(frameHandle, thicknessProp)) {
                    m_rollback.rollback_element(frameHandle);
                }

                // 2. Suppress native solid/stroke fills ONLY inside this owning TaskbarFrame
                auto hide_or_restore_role = [&](TaskbarNodeRole role, bool hide) {
                    for (const auto& [h, fe] : get_role_elements(rolesMap, role)) {
                        (void)fe;
                        if (!belongs_to_taskbar_frame(h)) continue;
                        if (hide) {
                            m_rollback.set_property(h, kPropOpacity, PropertyValue::from(winrt::box_value(0.0)));
                        } else if (m_rollback.has_property(h, kPropOpacity)) {
                            m_rollback.rollback_element(h);
                        }
                    }
                };
                hide_or_restore_role(TaskbarNodeRole::BackgroundFill, suppressNativeChrome);
                hide_or_restore_role(TaskbarNodeRole::BackgroundStroke, suppressNativeChrome);
                hide_or_restore_role(TaskbarNodeRole::ScreenEdgeStroke, suppressNativeChrome);

                uint64_t bgHandle = 0;
                wux::FrameworkElement bgControl{ nullptr };
                for (const auto& [h, fe] : get_role_elements(rolesMap, TaskbarNodeRole::BackgroundControl)) {
                    if (belongs_to_taskbar_frame(h)) {
                        bgHandle = h;
                        bgControl = fe;
                        break;
                    }
                }

                dump_visual_tree_snapshot_once(tbHwnd, taskbarFrame, bgControl, dpiScale, rolesMap, liveSnap);

                // Measure BackgroundControl origin and size inside tbHwnd (relevant when TaskbarSizeMode != Standard)
                float bgOriginX = 0.0f;
                float bgOriginY = 0.0f;
                float bgWidthPx = static_cast<float>(winW);
                float bgHeightPx = static_cast<float>(winH);
                if (bgControl) {
                    try {
                        const double bgAw = bgControl.ActualWidth();
                        const double bgAh = bgControl.ActualHeight();
                        if (bgAw > 4.0 && bgAh > 4.0) {
                            bgWidthPx = static_cast<float>(bgAw) * dpiScale;
                            bgHeightPx = static_cast<float>(bgAh) * dpiScale;

                            wux::FrameworkElement topHostFe = taskbarFrame;
                            wux::DependencyObject cur = wux::Media::VisualTreeHelper::GetParent(taskbarFrame);
                            for (int d = 0; cur && d < 6; ++d) {
                                if (auto pfe = cur.try_as<wux::FrameworkElement>()) {
                                    if (pfe.ActualWidth() >= 8.0 && pfe.ActualHeight() >= 8.0) {
                                        topHostFe = pfe;
                                    }
                                }
                                cur = wux::Media::VisualTreeHelper::GetParent(cur);
                            }
                            if (topHostFe) {
                                auto xfBg = bgControl.TransformToVisual(topHostFe);
                                const wf::Rect rBg = xfBg.TransformBounds(wf::Rect{
                                    0.0f, 0.0f, static_cast<float>(bgAw), static_cast<float>(bgAh) });
                                bgOriginX = std::clamp(rBg.X * dpiScale, 0.0f, std::max(0.0f, static_cast<float>(winW) - bgWidthPx));
                                bgOriginY = std::clamp(rBg.Y * dpiScale, 0.0f, std::max(0.0f, static_cast<float>(winH) - bgHeightPx));
                            }
                        }
                    } catch (...) {
                    }
                }

                // 3. Measure live XAML elements relative to BackgroundControl / TaskbarFrame in tbHwnd px
                POINT pt{};
                const bool hasCursor = (GetCursorPos(&pt) != FALSE);
                if (hasCursor) {
                    ScreenToClient(tbHwnd, &pt);
                }
                const float cursorWinX = hasCursor ? static_cast<float>(pt.x) : -1.0f;
                const float cursorWinY = hasCursor ? static_cast<float>(pt.y) : -1.0f;

                const wux::UIElement refEl = bgControl
                    ? bgControl.try_as<wux::UIElement>()
                    : taskbarFrame.try_as<wux::UIElement>();
                const auto frameObj = taskbarFrame.try_as<wux::DependencyObject>();

                auto is_effectively_visible = [&](const wux::FrameworkElement& fe) -> bool {
                    try {
                        if (!fe || fe.Visibility() != wux::Visibility::Visible || fe.Opacity() <= 0.01) {
                            return false;
                        }
                        wux::DependencyObject cur = fe.try_as<wux::DependencyObject>();
                        for (int depth = 0; cur && depth < 16; ++depth) {
                            if (frameObj && cur == frameObj) {
                                break;
                            }
                            if (auto curUi = cur.try_as<wux::UIElement>()) {
                                if (curUi.Visibility() != wux::Visibility::Visible || curUi.Opacity() <= 0.01) {
                                    return false;
                                }
                            }
                            cur = wux::Media::VisualTreeHelper::GetParent(cur);
                        }
                        return true;
                    } catch (...) {
                        return false;
                    }
                };

                auto measure_box_in_ref = [&](const wux::FrameworkElement& fe) -> Box {
                    Box b{};
                    try {
                        if (!fe || !refEl) return b;
                        const double aw = fe.ActualWidth();
                        const double ah = fe.ActualHeight();
                        if (aw <= 0.5 || ah <= 0.5) return b;
                        auto xf = fe.TransformToVisual(refEl);
                        const wf::Rect r = xf.TransformBounds(wf::Rect{
                            0.0f, 0.0f, static_cast<float>(aw), static_cast<float>(ah) });
                        b.x = r.X * dpiScale;
                        b.y = r.Y * dpiScale;
                        b.w = r.Width * dpiScale;
                        b.h = r.Height * dpiScale;
                    } catch (...) {
                    }
                    return b;
                };

                auto offset_box = [](Box b, float dx, float dy) noexcept -> Box {
                    if (!b.valid()) return b;
                    b.x += dx;
                    b.y += dy;
                    return b;
                };

                auto has_ancestor_by_name = [&](const wux::DependencyObject& start, const wchar_t* targetName) -> bool {
                    try {
                        wux::DependencyObject cur = wux::Media::VisualTreeHelper::GetParent(start);
                        for (int depth = 0; cur && depth < 10; ++depth) {
                            if (auto fe = cur.try_as<wux::FrameworkElement>()) {
                                if (fe.Name() == targetName) return true;
                            }
                            cur = wux::Media::VisualTreeHelper::GetParent(cur);
                        }
                    } catch (...) {
                    }
                    return false;
                };

                auto is_descendant_of = [&](uint64_t h, uint64_t ancHandle) -> bool {
                    if (h == 0 || ancHandle == 0) return false;
                    if (h == ancHandle) return true;
                    for (uint64_t anc : treeSnap.ancestor_handles(h, false)) {
                        if (anc == ancHandle) return true;
                    }
                    return false;
                };

                auto find_descendant_chrome = [&](const wux::DependencyObject& rootObj) -> Box {
                    try {
                        std::deque<std::pair<wux::DependencyObject, int>> q;
                        q.emplace_back(rootObj, 0);
                        while (!q.empty()) {
                            auto [cur, depth] = q.front();
                            q.pop_front();
                            if (!cur || depth > 6) continue;
                            if (depth > 0) {
                                if (auto border = cur.try_as<wux::Controls::Border>()) {
                                    const auto nm = border.Name();
                                    if ((nm == L"BackgroundElement" || nm == L"BackgroundBorder") &&
                                        border.Visibility() == wux::Visibility::Visible) {
                                        Box cb = measure_box_in_ref(border);
                                        if (cb.valid()) return cb;
                                    }
                                }
                            }
                            const int cc = wux::Media::VisualTreeHelper::GetChildrenCount(cur);
                            for (int i = 0; i < cc; ++i) {
                                q.emplace_back(wux::Media::VisualTreeHelper::GetChild(cur, i), depth + 1);
                            }
                        }
                    } catch (...) {
                    }
                    return Box{};
                };

                auto find_descendant_content = [&](const wux::DependencyObject& rootObj, bool preferText) -> Box {
                    Box best{};
                    bool hasBest = false;
                    Box fallbackIcon{};
                    bool hasFallbackIcon = false;
                    auto union_box = [&](const Box& b) {
                        if (!b.valid()) return;
                        if (!hasBest) {
                            best = b;
                            hasBest = true;
                        } else {
                            const float x0 = (std::min)(best.x, b.x);
                            const float y0 = (std::min)(best.y, b.y);
                            const float x1 = (std::max)(best.x + best.w, b.x + b.w);
                            const float y1 = (std::max)(best.y + best.h, b.y + b.h);
                            best = Box{ x0, y0, x1 - x0, y1 - y0 };
                        }
                    };
                    try {
                        std::deque<std::pair<wux::DependencyObject, int>> q;
                        q.emplace_back(rootObj, 0);
                        while (!q.empty()) {
                            auto [cur, depth] = q.front();
                            q.pop_front();
                            if (!cur || depth > 16) continue;
                            if (depth > 0) {
                                if (auto fe = cur.try_as<wux::FrameworkElement>()) {
                                    if (fe.Visibility() != wux::Visibility::Visible || fe.Opacity() <= 0.01) {
                                        continue;
                                    }
                                    const auto nm = fe.Name();
                                    if (nm == L"BadgeIcon" || nm == L"BadgeTextBlock") {
                                        continue;
                                    }
                                    if (preferText) {
                                        if (cur.try_as<wux::Controls::TextBlock>()) {
                                            union_box(measure_box_in_ref(fe));
                                        }
                                    } else {
                                        if (nm == L"Icon" || nm == L"AnimatedIcon") {
                                            Box ib = measure_box_in_ref(fe);
                                            if (ib.valid()) return ib;
                                        }
                                        if (!hasFallbackIcon &&
                                            (cur.try_as<wux::Controls::FontIcon>() ||
                                             cur.try_as<wux::Controls::Image>())) {
                                            Box ib = measure_box_in_ref(fe);
                                            if (ib.valid()) {
                                                fallbackIcon = ib;
                                                hasFallbackIcon = true;
                                            }
                                        }
                                    }
                                }
                            }
                            const int cc = wux::Media::VisualTreeHelper::GetChildrenCount(cur);
                            for (int i = 0; i < cc; ++i) {
                                q.emplace_back(wux::Media::VisualTreeHelper::GetChild(cur, i), depth + 1);
                            }
                        }
                    } catch (...) {
                    }
                    return (!preferText && !hasBest && hasFallbackIcon) ? fallbackIcon : best;
                };

                auto wstring_icontains_ascii = [](const std::wstring& hay, const wchar_t* needle) noexcept -> bool {
                    if (!needle || !*needle) return false;
                    size_t nlen = 0;
                    while (needle[nlen] != L'\0') ++nlen;
                    if (hay.size() < nlen) return false;
                    auto to_low = [](wchar_t ch) noexcept -> wchar_t {
                        return (ch >= L'A' && ch <= L'Z') ? static_cast<wchar_t>(ch + 32) : ch;
                    };
                    for (size_t i = 0; i + nlen <= hay.size(); ++i) {
                        bool ok = true;
                        for (size_t j = 0; j < nlen; ++j) {
                            if (to_low(hay[i + j]) != to_low(needle[j])) {
                                ok = false;
                                break;
                            }
                        }
                        if (ok) return true;
                    }
                    return false;
                };

                bool isRtl = false;
                if (!vertical) {
                    try {
                        isRtl = (taskbarFrame.FlowDirection() == wux::FlowDirection::RightToLeft);
                    } catch (...) {
                    }
                }

                uint64_t repeaterHandle = 0;
                wux::FrameworkElement repeaterEl{ nullptr };
                uint64_t fallbackRepeaterHandle = 0;
                wux::FrameworkElement fallbackRepeaterEl{ nullptr };

                uint64_t trayFrameHandle = 0;
                wux::FrameworkElement trayFrameEl = first_role_element(rolesMap, TaskbarNodeRole::SystemTrayFrame, &trayFrameHandle);
                if (trayFrameHandle != 0 && !belongs_to_taskbar_frame(trayFrameHandle)) {
                    trayFrameHandle = 0;
                    trayFrameEl = nullptr;
                }

                uint64_t showDesktopHandle = 0;
                wux::FrameworkElement showDesktopEl{ nullptr };
                {
                    const auto sdCandidates = get_role_elements(rolesMap, TaskbarNodeRole::ShowDesktopButton);
                    std::unordered_set<uint64_t> sdHandleSet;
                    sdHandleSet.reserve(sdCandidates.size());
                    for (const auto& [h, fe] : sdCandidates) {
                        (void)fe;
                        if (belongs_to_taskbar_frame(h)) {
                            sdHandleSet.insert(h);
                        }
                    }
                    auto has_sd_ancestor = [&](uint64_t h) -> bool {
                        for (uint64_t anc : treeSnap.ancestor_handles(h, false)) {
                            if (sdHandleSet.count(anc)) return true;
                        }
                        return false;
                    };
                    // Prefer outermost Grid#ShowDesktopStack over nested IconStack[AutomationId=ShowDesktop]
                    for (const auto& [h, nodeInfo] : treeSnap.nodes()) {
                        if (h == 0 || !belongs_to_taskbar_frame(h) || nodeInfo.name != L"ShowDesktopStack") continue;
                        if (auto oit = liveSnap.find(h); oit != liveSnap.end() && oit->second) {
                            if (auto fe = oit->second.try_as<wux::FrameworkElement>()) {
                                if (is_effectively_visible(fe)) {
                                    showDesktopHandle = h;
                                    showDesktopEl = fe;
                                    break;
                                }
                            }
                        }
                    }
                    if (!showDesktopEl) {
                        for (const auto& [h, fe] : sdCandidates) {
                            if (!belongs_to_taskbar_frame(h) || has_sd_ancestor(h)) continue;
                            if (is_effectively_visible(fe)) {
                                showDesktopHandle = h;
                                showDesktopEl = fe;
                                break;
                            }
                        }
                    }
                }

                uint64_t clockHandle = 0;
                wux::FrameworkElement clockEl{ nullptr };
                for (const auto& [h, fe] : get_role_elements(rolesMap, TaskbarNodeRole::NotificationCenterButton)) {
                    if (belongs_to_taskbar_frame(h) && is_effectively_visible(fe)) {
                        clockHandle = h;
                        clockEl = fe;
                        break;
                    }
                }

                bool hasNativeOverflow = false;
                for (const auto& [h, nodeInfo] : treeSnap.nodes()) {
                    if (h == 0 || !belongs_to_taskbar_frame(h)) continue;
                    if (nodeInfo.name == L"TaskbarFrameRepeater") {
                        if (auto oit = liveSnap.find(h); oit != liveSnap.end() && oit->second) {
                            if (auto fe = oit->second.try_as<wux::FrameworkElement>()) {
                                repeaterHandle = h;
                                repeaterEl = fe;
                            }
                        }
                    } else if (!fallbackRepeaterEl &&
                               nodeInfo.type.find(L"ItemsRepeater") != std::wstring::npos) {
                        if (auto oit = liveSnap.find(h); oit != liveSnap.end() && oit->second) {
                            if (auto fe = oit->second.try_as<wux::FrameworkElement>()) {
                                fallbackRepeaterHandle = h;
                                fallbackRepeaterEl = fe;
                            }
                        }
                    }

                    if (!hasNativeOverflow &&
                        (wstring_icontains_ascii(nodeInfo.name, L"Overflow") ||
                         wstring_icontains_ascii(nodeInfo.type, L"Overflow"))) {
                        const bool insideTrayOrFlyout =
                            (nodeInfo.name == L"OverflowRootGrid" ||
                             nodeInfo.type.find(L"NotificationAreaOverflow") != std::wstring::npos ||
                             nodeInfo.type.find(L"TrayChevron") != std::wstring::npos ||
                             (trayFrameHandle != 0 && is_descendant_of(h, trayFrameHandle)));
                        if (!insideTrayOrFlyout) {
                            if (auto oit = liveSnap.find(h); oit != liveSnap.end() && oit->second) {
                                if (auto fe = oit->second.try_as<wux::FrameworkElement>()) {
                                    if (is_effectively_visible(fe) && fe.ActualWidth() > 1.0 && fe.ActualHeight() > 1.0) {
                                        hasNativeOverflow = true;
                                    }
                                }
                            }
                        }
                    }
                }
                if (!repeaterEl && fallbackRepeaterEl) {
                    repeaterHandle = fallbackRepeaterHandle;
                    repeaterEl = fallbackRepeaterEl;
                }

                std::vector<MeasuredElement> winElements;
                std::vector<std::pair<uint64_t, wux::FrameworkElement>> startGroupElements;
                std::vector<std::pair<uint64_t, wux::FrameworkElement>> appGroupElements;
                std::unordered_set<uint64_t> inRepeaterHandles;
                bool hasUnarrangedElement = false;

                std::unordered_set<uint64_t> measuredHandles;
                auto is_ancestor_already_seen = [&](uint64_t h) -> bool {
                    for (uint64_t anc : treeSnap.ancestor_handles(h, false)) {
                        if (measuredHandles.count(anc)) return true;
                    }
                    return false;
                };

                auto append_measured = [&](TaskbarNodeRole role, TaskbarElementKind kind, bool isText) {
                    for (const auto& [h, fe] : get_role_elements(rolesMap, role)) {
                        try {
                            if (!belongs_to_taskbar_frame(h)) continue;
                            if (measuredHandles.count(h)) continue;
                            if (kind == TaskbarElementKind::TrayIcon) {
                                const auto obj = fe.try_as<wux::DependencyObject>();
                                if (obj && (has_ancestor_by_name(obj, L"ControlCenterButton") ||
                                            has_ancestor_by_name(obj, L"NotificationCenterButton") ||
                                            has_ancestor_by_name(obj, L"OverflowRootGrid") ||
                                            has_ancestor_by_name(obj, L"ShowDesktopStack"))) {
                                    continue;
                                }
                            }
                            if (kind == TaskbarElementKind::ShowDesktop &&
                                (showDesktopHandle == 0 || h != showDesktopHandle)) {
                                continue;
                            }
                            if (kind == TaskbarElementKind::StartButton ||
                                kind == TaskbarElementKind::SearchOrSystem ||
                                kind == TaskbarElementKind::AppButton) {
                                if (is_ancestor_already_seen(h)) continue;
                            }
                            if (!is_effectively_visible(fe)) continue;
                            if (fe.ActualWidth() <= 0.5 || fe.ActualHeight() <= 0.5) {
                                hasUnarrangedElement = true;
                                continue;
                            }
                            const Box outer = offset_box(measure_box_in_ref(fe), bgOriginX, bgOriginY);
                            if (!outer.valid()) {
                                hasUnarrangedElement = true;
                                continue;
                            }
                            // Reject off-screen recycled virtualized ItemsRepeater slots (e.g. [-20096, -20088])
                            if (outer.x + outer.w <= 0.5f || outer.x >= static_cast<float>(winW) - 0.5f ||
                                outer.y + outer.h <= 0.5f || outer.y >= static_cast<float>(winH) - 0.5f) {
                                continue;
                            }

                            MeasuredElement me{};
                            me.kind = kind;
                            me.x = outer.x;
                            me.y = outer.y;
                            me.w = outer.w;
                            me.h = outer.h;
                            me.visible = true;
                            bool treatAsText = isText;
                            if (!treatAsText && kind == TaskbarElementKind::TrayIcon) {
                                if (const auto obj = fe.try_as<wux::DependencyObject>()) {
                                    treatAsText = has_ancestor_by_name(obj, L"NonActivatableStack");
                                }
                            }
                            me.isText = treatAsText;
                            me.handle = h;
                            if (const auto obj = fe.try_as<wux::DependencyObject>()) {
                                me.chrome = offset_box(find_descendant_chrome(obj), bgOriginX, bgOriginY);
                                me.content = offset_box(find_descendant_content(obj, treatAsText), bgOriginX, bgOriginY);
                            }
                            winElements.push_back(me);
                            measuredHandles.insert(h);
                            if (repeaterHandle != 0 && is_descendant_of(h, repeaterHandle)) {
                                inRepeaterHandles.insert(h);
                                if (kind == TaskbarElementKind::StartButton ||
                                    kind == TaskbarElementKind::SearchOrSystem) {
                                    startGroupElements.emplace_back(h, fe);
                                } else if (kind == TaskbarElementKind::AppButton ||
                                           kind == TaskbarElementKind::Widgets) {
                                    appGroupElements.emplace_back(h, fe);
                                }
                            }
                        } catch (...) {
                        }
                    }
                };

                append_measured(TaskbarNodeRole::WidgetsButton, TaskbarElementKind::Widgets, false);
                append_measured(TaskbarNodeRole::StartButton, TaskbarElementKind::StartButton, false);
                append_measured(TaskbarNodeRole::SearchOrSystemButton, TaskbarElementKind::SearchOrSystem, false);
                append_measured(TaskbarNodeRole::AppButton, TaskbarElementKind::AppButton, false);
                append_measured(TaskbarNodeRole::TrayChevronButton, TaskbarElementKind::TrayChevron, false);
                append_measured(TaskbarNodeRole::InputIndicator, TaskbarElementKind::InputIndicator, true);
                append_measured(TaskbarNodeRole::ControlCenterButton, TaskbarElementKind::TrayArea, false);
                append_measured(TaskbarNodeRole::NotificationCenterButton, TaskbarElementKind::Clock, true);
                append_measured(TaskbarNodeRole::TrayIcon, TaskbarElementKind::TrayIcon, false);
                append_measured(TaskbarNodeRole::ShowDesktopButton, TaskbarElementKind::ShowDesktop, false);
                if (showDesktopHandle != 0 && !measuredHandles.count(showDesktopHandle) && showDesktopEl &&
                    showDesktopEl.ActualWidth() > 0.5 && showDesktopEl.ActualHeight() > 0.5) {
                    const Box sdOuter = offset_box(measure_box_in_ref(showDesktopEl), bgOriginX, bgOriginY);
                    if (sdOuter.valid() &&
                        sdOuter.x + sdOuter.w > 0.5f && sdOuter.x < static_cast<float>(winW) - 0.5f &&
                        sdOuter.y + sdOuter.h > 0.5f && sdOuter.y < static_cast<float>(winH) - 0.5f) {
                        MeasuredElement sdMe{};
                        sdMe.kind = TaskbarElementKind::ShowDesktop;
                        sdMe.x = sdOuter.x;
                        sdMe.y = sdOuter.y;
                        sdMe.w = sdOuter.w;
                        sdMe.h = sdOuter.h;
                        sdMe.visible = true;
                        sdMe.handle = showDesktopHandle;
                        winElements.push_back(sdMe);
                        measuredHandles.insert(showDesktopHandle);
                    }
                }

                bool hasTrayMeasured = false;
                for (const auto& e : winElements) {
                    if (e.kind == TaskbarElementKind::TrayArea ||
                        e.kind == TaskbarElementKind::TrayChevron ||
                        e.kind == TaskbarElementKind::InputIndicator ||
                        e.kind == TaskbarElementKind::TrayIcon ||
                        e.kind == TaskbarElementKind::Clock ||
                        e.kind == TaskbarElementKind::NotificationArea) {
                        hasTrayMeasured = true;
                        break;
                    }
                }
                if (!hasTrayMeasured) {
                    append_measured(TaskbarNodeRole::SystemTrayFrame, TaskbarElementKind::TrayArea, false);
                }

                LayoutCalcInput bgCalcInput{};
                bgCalcInput.monitorIndex = monitorKey;
                bgCalcInput.edge = edge;
                bgCalcInput.dpi = dpi > 0 ? dpi : 96u;
                bgCalcInput.widthPx = static_cast<uint32_t>((std::max)(1.0f, std::round(bgWidthPx)));
                bgCalcInput.heightPx = static_cast<uint32_t>((std::max)(1.0f, std::round(bgHeightPx)));
                bgCalcInput.autoHideActive = autoHideActive;
                bgCalcInput.shadowExpandPx = roundly::kVisualBleedDips;
                bgCalcInput.layout = cfg.baseLayout;
                if (hasCursor) {
                    bgCalcInput.cursorX = cursorWinX - bgOriginX;
                    bgCalcInput.cursorY = cursorWinY - bgOriginY;
                }
                // Fit and solver must consume the same native measurements. Populate
                // the plan input before computing chrome sizes, then replace it with
                // post-solver coordinates below without appending duplicates.
                bgCalcInput.elements.reserve(winElements.size());
                for (MeasuredElement me : winElements) {
                    me.x -= bgOriginX;
                    me.y -= bgOriginY;
                    if (me.chrome.valid()) {
                        me.chrome.x -= bgOriginX;
                        me.chrome.y -= bgOriginY;
                    }
                    if (me.content.valid()) {
                        me.content.x -= bgOriginX;
                        me.content.y -= bgOriginY;
                    }
                    bgCalcInput.elements.push_back(me);
                }

                const ChromeFitPlan fitPlan = RgnCalculator::compute_chrome_fit_plan(bgCalcInput);

                // Compact Dock physical-pixel RenderTransform solver (single source of truth before geometry)
                CompactDockRootRequest cdReq{};
                cdReq.rootH = rootH;
                cdReq.tbHwnd = tbHwnd;
                cdReq.hasConfirmedHwndBinding = hasConfirmedHwndBinding;
                cdReq.monitorKey = monitorKey;
                cdReq.edge = edge;
                cdReq.dpi = bgCalcInput.dpi;
                cdReq.dpiScale = dpiScale;
                cdReq.windowMainPx = vertical ? static_cast<float>(winH) : static_cast<float>(winW);
                cdReq.windowCrossPx = vertical ? static_cast<float>(winW) : static_cast<float>(winH);
                cdReq.bgOriginMainPx = vertical ? bgOriginY : bgOriginX;
                cdReq.isRtl = isRtl;
                cdReq.autoHideActive = autoHideActive;
                cdReq.hasNativeOverflow = hasNativeOverflow;
                cdReq.compactRequested = compactRequested;
                cdReq.hasUnarrangedElement = hasUnarrangedElement;
                cdReq.treeGeneration = treeGen;
                cdReq.configRevision = configRev;
                cdReq.config = &cfg;
                cdReq.fitPlan = &fitPlan;
                cdReq.taskbarFrame = taskbarFrame;
                cdReq.bgControl = bgControl;
                cdReq.repeaterHandle = repeaterHandle;
                cdReq.repeaterEl = repeaterEl;
                cdReq.trayFrameHandle = trayFrameHandle;
                cdReq.trayFrameEl = trayFrameEl;
                cdReq.showDesktopHandle = showDesktopHandle;
                cdReq.showDesktopEl = showDesktopEl;
                cdReq.clockHandle = clockHandle;
                cdReq.clockEl = clockEl;
                cdReq.treeIndex = &treeSnap;
                cdReq.elements = &winElements;
                cdReq.startGroupElements = std::move(startGroupElements);
                cdReq.appGroupElements = std::move(appGroupElements);
                cdReq.inRepeaterHandles = std::move(inRepeaterHandles);
                cdReq.scheduleRefresh = [this](DWORD delayMs) { schedule_layout_refresh(delayMs); };

                CompactDockEvalResult cdRes{};
                m_compactController.evaluate_and_apply(cdReq, m_rollback, cdRes);
                if (cdRes.needStabilizationCheck) {
                    schedule_layout_refresh(24);
                }

                // Stream A (anim-sync): stable target, previous/current/target geometry
                // per root/HWND/instance/generation, reveal decisions and local trace.
                const uint64_t animNowMs = static_cast<uint64_t>(GetTickCount64());
                uint64_t animPrevTid = 0;
                {
                    auto tidIt = m_animTransitionIdByMonitor.find(monitorKey);
                    if (tidIt != m_animTransitionIdByMonitor.end()) animPrevTid = tidIt->second;
                }
                const uint64_t animTid = ensure_anim_transition_id(
                    monitorKey, configRev, static_cast<uint32_t>(mode), treeGen, bgCalcInput.dpi);
                const bool animNewTransition = (animPrevTid == 0ull) || (animPrevTid != animTid);
                roundly::transition_trace().record(
                    roundly::TransitionStage::SolverTarget,
                    monitorKey, static_cast<uint32_t>(treeGen), animTid, tap_qpc_now(),
                    static_cast<float>(cdRes.appliedAppsOffsetPx), roundly::kTraceFlagLocal);

                std::vector<anim_sync::ElementFrameInput> animInputs;
                animInputs.reserve(winElements.size());
                for (const auto& me : winElements) {
                    anim_sync::ElementFrameInput fi{};
                    fi.handle = me.handle;
                    fi.role = static_cast<uint32_t>(me.kind);
                    if (const auto* ni = treeSnap.find(me.handle)) {
                        fi.fingerprint = anim_sync::hash_node_identity(ni->type, ni->name, ni->automationId);
                    }
                    fi.measured = anim_sync::RectF{ me.x, me.y, me.w, me.h };
                    fi.chrome = anim_sync::RectF{ me.chrome.x, me.chrome.y, me.chrome.w, me.chrome.h };
                    fi.content = anim_sync::RectF{ me.content.x, me.content.y, me.content.w, me.content.h };
                    fi.visible = me.visible;
                    fi.validContentBox = me.content.valid();
                    fi.glyphVisible = fi.validContentBox && me.visible;
                    fi.glyphUnknown = !fi.validContentBox;
                    animInputs.push_back(fi);
                }
                const uint64_t animHwndToken = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(tbHwnd));
                m_animGeometry.update_root(rootH, animHwndToken, static_cast<uint32_t>(treeGen), animInputs, animNowMs);

                bool animEmptyActiveCircle = false;
                bool animEmptyActiveCircleViolation = false;
                bool animNeutralBacking = false;
                bool animAnyGlyphVisible = false;
                bool animAnyGlyphUnknown = false;
                bool animAnyValidContent = false;
                uint32_t animNewSeen = 0;
                std::unordered_set<uint64_t> animLiveTokens;
                animLiveTokens.reserve(animInputs.size());
                for (const auto& fi : animInputs) {
                    const auto* rec = m_animGeometry.find(rootH, fi.handle);
                    if (!rec) continue;
                    animLiveTokens.insert(rec->token);
                    animAnyValidContent = animAnyValidContent || fi.validContentBox;
                    animAnyGlyphVisible = animAnyGlyphVisible || fi.glyphVisible;
                    animAnyGlyphUnknown = animAnyGlyphUnknown || fi.glyphUnknown;
                    auto& tracker = m_animRevealByToken[rec->token];
                    anim_sync::RevealInput rin{};
                    rin.isNew = rec->newInstance;
                    rin.validContentBox = fi.validContentBox;
                    rin.glyph = fi.glyphVisible ? anim_sync::GlyphVisibility::Visible
                        : (fi.glyphUnknown ? anim_sync::GlyphVisibility::Unknown : anim_sync::GlyphVisibility::Hidden);
                    rin.animationSuppressed = !animEnabled;
                    rin.removing = false;
                    rin.staggerIndex = animNewSeen;
                    rin.nowMs = animNowMs;
                    const auto rdec = tracker.evaluate(rin);
                    if (rec->newInstance && animNewSeen < 64u) ++animNewSeen;
                    if (rdec.mode == anim_sync::BackingMode::NeutralCommon) animNeutralBacking = true;
                    if (rdec.hitTestActive && !fi.glyphVisible) {
                        animEmptyActiveCircle = true;
                        animEmptyActiveCircleViolation = true;
                    }
                }
                for (auto itR = m_animRevealByToken.begin(); itR != m_animRevealByToken.end();) {
                    if (animLiveTokens.find(itR->first) == animLiveTokens.end()) {
                        itR = m_animRevealByToken.erase(itR);
                    } else {
                        ++itR;
                    }
                }
                anim_sync::FirstFrameInput ffin{};
                ffin.structuralTransition = animNewTransition;
                ffin.validContentBox = animAnyValidContent;
                ffin.glyphVisible = animAnyGlyphVisible;
                ffin.glyphUnknown = animAnyGlyphUnknown;
                ffin.neutralCommonBacking = animNeutralBacking;
                ffin.emptyActiveCircle = animEmptyActiveCircle;
                ffin.emptyActiveCircleViolation = animEmptyActiveCircleViolation;
                const auto animFirstFrame = anim_sync::evaluate_first_frame_entry(ffin);
                const bool animFirstFrameOk = animFirstFrame.passed;

                // Shift post-solver coordinates into BackgroundControl-local frame for layout & T1/T2
                bgCalcInput.compactDockActive = cdRes.active;
                bgCalcInput.elements.clear();
                bgCalcInput.elements.reserve(winElements.size());
                for (MeasuredElement me : winElements) {
                    me.x -= bgOriginX;
                    me.y -= bgOriginY;
                    if (me.chrome.valid()) {
                        me.chrome.x -= bgOriginX;
                        me.chrome.y -= bgOriginY;
                    }
                    if (me.content.valid()) {
                        me.content.x -= bgOriginX;
                        me.content.y -= bgOriginY;
                    }
                    bgCalcInput.elements.push_back(me);
                }

                const RoundlyLayoutFrame layoutFrame = RgnCalculator::compute_layout_frame(bgCalcInput);
                roundly::transition_trace().record(
                    roundly::TransitionStage::GeometryCommitted,
                    monitorKey, static_cast<uint32_t>(treeGen), animTid, tap_qpc_now(),
                    static_cast<float>(layoutFrame.shapeCount), roundly::kTraceFlagLocal);
                maybe_emit_motion_plan(
                    monitorKey, rootH, bgOriginX, bgOriginY, animTid, animNewTransition,
                    layoutFrame, bgCalcInput.elements, animNowMs);

                // 4. Apply HRGN click-through region in tbHwnd coordinates with EqualRgn deduplication
                if (tbHwnd && IsWindow(tbHwnd)) {
                    LayoutCalcInput winCalcInput = bgCalcInput;
                    winCalcInput.widthPx = (std::max)(1u, winW);
                    winCalcInput.heightPx = (std::max)(1u, winH);
                    if (hasCursor) {
                        winCalcInput.cursorX = cursorWinX;
                        winCalcInput.cursorY = cursorWinY;
                    }
                    winCalcInput.elements = winElements;

                    RoundlyLayoutFrame winLayoutFrame = layoutFrame;
                    winLayoutFrame.widthPx = winCalcInput.widthPx;
                    winLayoutFrame.heightPx = winCalcInput.heightPx;
                    for (uint32_t i = 0; i < winLayoutFrame.shapeCount; ++i) {
                        winLayoutFrame.shapes[i].x += bgOriginX;
                        winLayoutFrame.shapes[i].y += bgOriginY;
                    }

                    RgnResult rgn = RgnCalculator::compute_window_rgn(winCalcInput, winLayoutFrame);
                    // Stream A HRGN guard: never accept a region that expands past
                    // allowed visual bounds (compensation must not widen hit areas).
                    const bool rgnAllowed = RgnCalculator::rgn_within_allowed_bounds(rgn, winCalcInput, winLayoutFrame);
                    RgnResult fallbackRgn;
                    if (!rgnAllowed) {
                        // Fail closed with a region made only from committed shapes.
                        // This keeps the new picture and hit-test paired even when the
                        // normal bleed/Fitts candidate is rejected.
                        fallbackRgn.useCustomRgn = true;
                        fallbackRgn.hrgn = CreateRectRgn(0, 0, 0, 0);
                        auto add_safe_rect = [&](const RECT& rawRc) {
                            RECT rc{
                                std::clamp<LONG>(rawRc.left, 0, static_cast<LONG>(winW)),
                                std::clamp<LONG>(rawRc.top, 0, static_cast<LONG>(winH)),
                                std::clamp<LONG>(rawRc.right, 0, static_cast<LONG>(winW)),
                                std::clamp<LONG>(rawRc.bottom, 0, static_cast<LONG>(winH))
                            };
                            if (rc.right <= rc.left || rc.bottom <= rc.top || !fallbackRgn.hrgn) return;
                            if (HRGN piece = CreateRectRgn(rc.left, rc.top, rc.right, rc.bottom)) {
                                CombineRgn(fallbackRgn.hrgn, fallbackRgn.hrgn, piece, RGN_OR);
                                DeleteObject(piece);
                                fallbackRgn.rgnRects.push_back(rc);
                            }
                        };
                        for (uint32_t i = 0; i < winLayoutFrame.shapeCount; ++i) {
                            const auto& s = winLayoutFrame.shapes[i];
                            add_safe_rect(RECT{
                                static_cast<int>(std::floor(s.x)), static_cast<int>(std::floor(s.y)),
                                static_cast<int>(std::ceil(s.x + s.w)), static_cast<int>(std::ceil(s.y + s.h))
                            });
                        }
                        for (const auto& el : winCalcInput.elements) {
                            if (el.kind == TaskbarElementKind::ShowDesktop && el.visible && el.w > 0.5f && el.h > 0.5f) {
                                add_safe_rect(RECT{
                                    static_cast<int>(std::floor(el.x)), static_cast<int>(std::floor(el.y)),
                                    static_cast<int>(std::ceil(el.x + el.w)), static_cast<int>(std::ceil(el.y + el.h))
                                });
                            }
                        }
                        if (!m_loggedRgnGuard.exchange(true, std::memory_order_acq_rel)) {
                            queue_tap_log("[ANIM] HRGN guard rejected candidate; applied shape-only fallback");
                        }
                    }
                    RgnResult& selectedRgn = rgnAllowed ? rgn : fallbackRgn;
                    const size_t selectedRgnRects = selectedRgn.rgnRects.size();
                    const bool rgnApplied = m_rgnDedup.apply_rgn(tbHwnd, selectedRgn);
                    uint8_t rgnTraceFlags = roundly::kTraceFlagLocal;
                    if (!rgnAllowed) rgnTraceFlags |= kTraceFlagHrgnRejected;
                    if (!rgnApplied) {
                        rgnTraceFlags |= kTraceFlagHrgnApplyFailed;
                        schedule_layout_refresh(20);
                    }
                    roundly::transition_trace().record(
                        roundly::TransitionStage::HrgnApplied,
                        monitorKey, static_cast<uint32_t>(treeGen), animTid, tap_qpc_now(),
                        static_cast<float>(rgnApplied ? selectedRgnRects : 0u), rgnTraceFlags);
                }

                // 5. Bind pending external surfaces FIRST, then attach Composition backdrop visual
                wuc::ICompositionSurface extSurface{ nullptr };
                const GlassMaterialParams& effMaterial = optApp ? optApp->material : cfg.baseMaterial;
                const auto prefTier = static_cast<RenderTier>(effMaterial.preferredTier);
                const auto appReqTier = optApp ? static_cast<RenderTier>(optApp->effectiveTier) : prefTier;
                bool useExternalSurface = false;
                bool nativeMicaActive = false;

                if (bgControl) {
                    auto elemVis = wux::Hosting::ElementCompositionPreview::GetElementVisual(bgControl);
                    auto compositor = elemVis.Compositor();
                    bind_pending_external_surfaces(compositor);

                    extSurface = get_bound_surface_for_monitor(monitorKey, isPrimary);
                    if (rootEffectsDisabled) {
                        useExternalSurface = false;
                    } else if (optApp.has_value()) {
                        if (appReqTier == RenderTier::T0_Static || appReqTier == RenderTier::T1_CompositionLive) {
                            useExternalSurface = false;
                        } else if (appReqTier == RenderTier::T2_BakedExact || appReqTier == RenderTier::T3_LiveExact) {
                            useExternalSurface = (extSurface != nullptr);
                        } else {
                            useExternalSurface = (extSurface != nullptr) &&
                                (prefTier == RenderTier::Auto || prefTier == RenderTier::T2_BakedExact || prefTier == RenderTier::T3_LiveExact);
                        }
                    } else {
                        useExternalSurface = (extSurface != nullptr) &&
                            (prefTier == RenderTier::Auto || prefTier == RenderTier::T2_BakedExact || prefTier == RenderTier::T3_LiveExact);
                    }

                    const float widthDips = bgWidthPx / dpiScale;
                    const float heightDips = bgHeightPx / dpiScale;

                    std::vector<SquircleRect> clipRects;
                    clipRects.reserve(layoutFrame.shapeCount);
                    bool anyCanBleed = false;
                    for (uint32_t i = 0; i < layoutFrame.shapeCount; ++i) {
                        const auto& s = layoutFrame.shapes[i];
                        if ((s.flags & roundly::kShapeFlagNoBleed) == 0u) {
                            anyCanBleed = true;
                        }
                        clipRects.push_back(SquircleRect{
                            s.x / dpiScale,
                            s.y / dpiScale,
                            s.w / dpiScale,
                            s.h / dpiScale,
                            s.cornerRadius / dpiScale,
                            s.squircleExp
                        });
                    }

                    const auto matKind = static_cast<MaterialKind>(effMaterial.material);
                    const bool isSolid = (matKind == MaterialKind::Solid);
                    const bool isMica = (matKind == MaterialKind::MicaEmulated || matKind == MaterialKind::MicaAltEmulated);

                    PersistentTreeSlot& slot = m_persistentTrees[bgHandle];
                    if (slot.tree.ensure_initialized(compositor)) {
                        if (!slot.childVisualAttached) {
                            slot.childVisualAttached = m_rollback.set_child_visual(
                                bgHandle, std::any(wuc::Visual(slot.tree.root_visual())));
                        }

                        VisualUpdateParams vp{};
                        vp.widthDips = widthDips;
                        vp.heightDips = heightDips;
                        vp.dpiScale = dpiScale;
                        vp.useExternalSurface = useExternalSurface;
                        vp.externalSurface = extSurface;
                        vp.materialKind = matKind;
                        if (optApp.has_value()) {
                            vp.tintColor = winrt::Windows::UI::Color{
                                float_to_byte(optApp->tintOpacity),
                                float_to_byte(optApp->tintR),
                                float_to_byte(optApp->tintG),
                                float_to_byte(optApp->tintB)
                            };
                            vp.tintOpacity = optApp->tintOpacity;
                            vp.luminosityOpacity = optApp->luminosityOpacity;
                            vp.noiseOpacity = optApp->noiseOpacity;
                            vp.strokeColor = winrt::Windows::UI::Color{
                                float_to_byte(optApp->strokeOpacity),
                                float_to_byte(optApp->strokeR),
                                float_to_byte(optApp->strokeG),
                                float_to_byte(optApp->strokeB)
                            };
                            vp.strokeOpacity = optApp->strokeOpacity;
                            vp.appearanceFlags = optApp->flags;
                            const bool isLight = ((optApp->flags & kAppearanceLight) != 0u);
                            float minBgY = std::isfinite(optApp->minBackgroundY)
                                ? std::clamp(optApp->minBackgroundY, 0.0f, 1.0f)
                                : (isLight ? 0.195f : 0.0f);
                            float maxBgY = std::isfinite(optApp->maxBackgroundY)
                                ? std::clamp(optApp->maxBackgroundY, 0.0f, 1.0f)
                                : (isLight ? 1.0f : 0.165f);
                            if (minBgY > maxBgY) {
                                minBgY = isLight ? 0.195f : 0.0f;
                                maxBgY = isLight ? 1.0f : 0.165f;
                            }
                            vp.minBackgroundY = minBgY;
                            vp.maxBackgroundY = maxBgY;
                            vp.hasResolvedAppearance = true;
                        } else {
                            const bool sysLight = query_system_uses_light_theme();
                            const float tintAlpha = (isSolid && effMaterial.tintOpacity <= 0.0f)
                                ? 1.0f : effMaterial.tintOpacity;
                            vp.tintColor = winrt::Windows::UI::Color{
                                float_to_byte(tintAlpha),
                                float_to_byte(effMaterial.tintR),
                                float_to_byte(effMaterial.tintG),
                                float_to_byte(effMaterial.tintB)
                            };
                            vp.tintOpacity = effMaterial.tintOpacity;
                            vp.luminosityOpacity = -1.0f;
                            vp.noiseOpacity = -1.0f;
                            vp.strokeOpacity = -1.0f;
                            vp.appearanceFlags = (rootEffectsDisabled ? kAppearanceDisabled : 0u) |
                                (sysLight ? kAppearanceLight : 0u);
                            vp.minBackgroundY = sysLight ? 0.195f : 0.0f;
                            vp.maxBackgroundY = sysLight ? 1.0f : 0.165f;
                            vp.hasResolvedAppearance = false;
                        }
                        if (rootEffectsDisabled) {
                            vp.appearanceFlags |= kAppearanceDisabled;
                        }
                        const bool isOpaqueFlag = ((vp.appearanceFlags & (kAppearanceHighContrast | kAppearanceTransparencyOff | kAppearanceDisabled)) != 0u);
                        const bool hoverEligible = !useExternalSurface &&
                            !isOpaqueFlag &&
                            matKind != MaterialKind::Clear &&
                            !isSolid &&
                            !isMica &&
                            effMaterial.specularIntensity > 0.01f &&
                            !batterySaverActive;

                        slot.lastSpecular = effMaterial.specularIntensity;
                        slot.lastAnimEnabled = animEnabled;
                        slot.hoverEligible = hoverEligible;
                        slot.monitorKey = monitorKey;
                        slot.dpiScale = dpiScale;

                        vp.rimDarkening = effMaterial.rimDarkening;
                        vp.specularIntensity = effMaterial.specularIntensity;
                        vp.fresnel = effMaterial.fresnel;
                        vp.lightDirX = effMaterial.lightDirX;
                        vp.lightDirY = effMaterial.lightDirY;
                        vp.clipEnabled = (!clipRects.empty() && mode != LayoutMode::Docked);
                        vp.disableShadow = !anyCanBleed;
                        vp.clipRects = std::move(clipRects);
                        vp.animationsEnabled = animEnabled;
                        vp.hoverEligible = hoverEligible;
                        vp.isDocked = (mode == LayoutMode::Docked);
                        vp.blurDips = effMaterial.blur;
                        vp.motionClipTransition = false;
                        TapVisualMotion tapVm{};
                        bool tapMotionActive = false;
                        {
                            std::lock_guard<std::mutex> mlock(m_motionMutex);
                            auto smpIt = m_motionSamplers.find(monitorKey);
                            if (smpIt != m_motionSamplers.end() && smpIt->second.has_plan()) {
                                const uint64_t nowQpc = tap_qpc_now();
                                const MotionSample sample = smpIt->second.sample(nowQpc);
                                tapMotionActive = smpIt->second.active(nowQpc);
                                if (!useExternalSurface) {
                                    tapVm = motion_sample_to_t1_visual(sample);
                                }
                            }
                        }
                        if (!useExternalSurface) {
                            vp.motionOffsetX = tapVm.offsetX;
                            vp.motionOffsetY = tapVm.offsetY;
                            vp.motionScale = tapVm.scale;
                            vp.motionOpacity = tapVm.opacity;
                            vp.motionClipTransition = tapMotionActive;
                        }
                        if (!animEnabled || batterySaverActive || isOpaqueFlag) {
                            slot.tree.reset_interaction(animEnabled);
                        }

                        slot.tree.update(vp);
                        if (tapMotionActive && !useExternalSurface) {
                            schedule_layout_refresh(8);
                        }
                        nativeMicaActive = slot.tree.native_mica_active();
                        if (!m_loggedT1Caps.exchange(true, std::memory_order_acq_rel)) {
                            queue_tap_log("T1 capabilities mask=" + std::to_string(slot.tree.capabilities_mask()));
                        }

                        if (optApp.has_value()) {
                            RoundlyMonitorAppearancePayload applied = *optApp;
                            applied.version = kAppearancePayloadVersion;
                            applied.sizeBytes = sizeof(RoundlyMonitorAppearancePayload);
                            applied.phase = static_cast<uint32_t>(AppearancePhase::Applied);
                            applied.analysis.monitorKey = (optApp->analysis.monitorKey != 0u) ? optApp->analysis.monitorKey : monitorKey;
                            applied.flags |= kAppearanceApplied;
                            applied.flags &= ~(kAppearanceNativeMica | kAppearanceSurfaceReady);
                            if (extSurface != nullptr) {
                                applied.flags |= kAppearanceSurfaceReady;
                            }
                            if (isOpaqueFlag || matKind == MaterialKind::Clear || isSolid) {
                                applied.effectiveTier = static_cast<uint32_t>(RenderTier::T0_Static);
                            } else if (useExternalSurface) {
                                applied.effectiveTier = (appReqTier == RenderTier::T3_LiveExact)
                                    ? static_cast<uint32_t>(RenderTier::T3_LiveExact)
                                    : static_cast<uint32_t>(RenderTier::T2_BakedExact);
                                applied.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::None);
                            } else {
                                applied.effectiveTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
                                if (isMica) {
                                    if (nativeMicaActive) {
                                        applied.flags |= kAppearanceNativeMica;
                                        applied.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::None);
                                    } else {
                                        applied.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::WallpaperBrushUnavailable);
                                    }
                                } else if (appReqTier == RenderTier::T2_BakedExact || appReqTier == RenderTier::T3_LiveExact) {
                                    applied.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::SurfaceUnavailable);
                                }
                            }
                            queue_applied_appearance_if_changed(applied);
                        }

                        // Attach compositor-side hover ExpressionAnimation handlers once per TaskbarFrame
                        if (slot.hoverHostHandle != frameHandle) {
                            slot.detach_hover_events();
                        }
                        if (!slot.enteredToken.value) {
                            wux::UIElement hostUi = taskbarFrame.try_as<wux::UIElement>();
                            if (hostUi) {
                                slot.hoverHost = winrt::make_weak(hostUi);
                                slot.hoverHostHandle = frameHandle;
                                try {
                                    slot.pointerPropSet = wux::Hosting::ElementCompositionPreview::GetPointerPositionPropertySet(hostUi);
                                    slot.usingFallbackPointer = (slot.pointerPropSet == nullptr);
                                } catch (...) {
                                    slot.pointerPropSet = nullptr;
                                    slot.usingFallbackPointer = true;
                                }
                                if (!slot.pointerPropSet) {
                                    slot.pointerPropSet = compositor.CreatePropertySet();
                                    slot.pointerPropSet.InsertVector3(L"Position", wfn::float3{ 0.0f, 0.0f, 0.0f });
                                    slot.usingFallbackPointer = true;
                                }

                                auto pointer_px = [](const PersistentTreeSlot& st, wf::IInspectable const& sender, const wux::Input::PointerRoutedEventArgs& args, float& outX, float& outY) {
                                    outX = 0.0f;
                                    outY = 0.0f;
                                    try {
                                        if (auto rel = sender.try_as<wux::UIElement>()) {
                                            const auto pt = args.GetCurrentPoint(rel).Position();
                                            outX = static_cast<float>(pt.X) * st.dpiScale;
                                            outY = static_cast<float>(pt.Y) * st.dpiScale;
                                        }
                                    } catch (...) {
                                    }
                                };
                                slot.enteredToken = hostUi.PointerEntered(wux::Input::PointerEventHandler(
                                    [this, bgHandle, pointer_px](wf::IInspectable const& sender, wux::Input::PointerRoutedEventArgs const& args) {
                                        if (m_stopping.load(std::memory_order_acquire)) return;
                                        auto it = m_persistentTrees.find(bgHandle);
                                        if (it == m_persistentTrees.end()) return;
                                        PersistentTreeSlot& s = it->second;
                                        s.isHovered = true;
                                        float xPx = 0.0f, yPx = 0.0f;
                                        pointer_px(s, sender, args, xPx, yPx);
                                        if (s.usingFallbackPointer && s.pointerPropSet) {
                                            if (auto rel = sender.try_as<wux::UIElement>()) {
                                                auto pt = args.GetCurrentPoint(rel).Position();
                                                s.pointerPropSet.InsertVector3(L"Position", wfn::float3{ static_cast<float>(pt.X), static_cast<float>(pt.Y), 0.0f });
                                            }
                                        }
                                        if (s.hoverEligible) {
                                            s.tree.set_hover_active(true, s.pointerPropSet, s.lastSpecular, s.lastAnimEnabled);
                                        }
                                        queue_pointer_event(s.monitorKey, MotionPointerPhase::Move, xPx, yPx);
                                    }));

                                slot.exitedToken = hostUi.PointerExited(wux::Input::PointerEventHandler(
                                    [this, bgHandle](wf::IInspectable const&, wux::Input::PointerRoutedEventArgs const&) {
                                        if (m_stopping.load(std::memory_order_acquire)) return;
                                        auto it = m_persistentTrees.find(bgHandle);
                                        if (it == m_persistentTrees.end()) return;
                                        PersistentTreeSlot& s = it->second;
                                        s.isHovered = false;
                                        if (s.hoverEligible) {
                                            s.tree.set_press_active(false, s.lastAnimEnabled);
                                        }
                                        s.tree.set_hover_active(false, s.pointerPropSet, 0.0f, s.lastAnimEnabled);
                                        queue_pointer_event(s.monitorKey, MotionPointerPhase::Leave, 0.0f, 0.0f);
                                    }));
                                slot.canceledToken = hostUi.PointerCanceled(wux::Input::PointerEventHandler(
                                    [this, bgHandle](wf::IInspectable const&, wux::Input::PointerRoutedEventArgs const&) {
                                        if (m_stopping.load(std::memory_order_acquire)) return;
                                        auto it = m_persistentTrees.find(bgHandle);
                                        if (it == m_persistentTrees.end()) return;
                                        PersistentTreeSlot& s = it->second;
                                        s.isHovered = false;
                                        s.tree.reset_interaction(s.lastAnimEnabled);
                                        queue_pointer_event(s.monitorKey, MotionPointerPhase::Cancel, 0.0f, 0.0f);
                                    }));
                                slot.pressedToken = hostUi.PointerPressed(wux::Input::PointerEventHandler(
                                    [this, bgHandle, pointer_px](wf::IInspectable const& sender, wux::Input::PointerRoutedEventArgs const& args) {
                                        if (m_stopping.load(std::memory_order_acquire)) return;
                                        auto it = m_persistentTrees.find(bgHandle);
                                        if (it == m_persistentTrees.end()) return;
                                        PersistentTreeSlot& s = it->second;
                                        float xPx = 0.0f, yPx = 0.0f;
                                        pointer_px(s, sender, args, xPx, yPx);
                                        if (s.hoverEligible) {
                                            s.tree.set_press_active(true, s.lastAnimEnabled);
                                        }
                                        queue_pointer_event(s.monitorKey, MotionPointerPhase::Down, xPx, yPx);
                                    }));
                                slot.releasedToken = hostUi.PointerReleased(wux::Input::PointerEventHandler(
                                    [this, bgHandle, pointer_px](wf::IInspectable const& sender, wux::Input::PointerRoutedEventArgs const& args) {
                                        if (m_stopping.load(std::memory_order_acquire)) return;
                                        auto it = m_persistentTrees.find(bgHandle);
                                        if (it == m_persistentTrees.end()) return;
                                        PersistentTreeSlot& s = it->second;
                                        float xPx = 0.0f, yPx = 0.0f;
                                        pointer_px(s, sender, args, xPx, yPx);
                                        if (s.hoverEligible) {
                                            s.tree.set_press_active(false, s.lastAnimEnabled);
                                        }
                                        queue_pointer_event(s.monitorKey, MotionPointerPhase::Up, xPx, yPx);
                                    }));
                                slot.captureLostToken = hostUi.PointerCaptureLost(wux::Input::PointerEventHandler(
                                    [this, bgHandle](wf::IInspectable const&, wux::Input::PointerRoutedEventArgs const&) {
                                        if (m_stopping.load(std::memory_order_acquire)) return;
                                        auto it = m_persistentTrees.find(bgHandle);
                                        if (it == m_persistentTrees.end()) return;
                                        PersistentTreeSlot& s = it->second;
                                        s.isHovered = false;
                                        s.tree.reset_interaction(s.lastAnimEnabled);
                                        queue_pointer_event(s.monitorKey, MotionPointerPhase::CaptureLost, 0.0f, 0.0f);
                                    }));
                                slot.movedToken = hostUi.PointerMoved(wux::Input::PointerEventHandler(
                                    [this, bgHandle, pointer_px](wf::IInspectable const& sender, wux::Input::PointerRoutedEventArgs const& args) {
                                        if (m_stopping.load(std::memory_order_acquire)) return;
                                        auto it = m_persistentTrees.find(bgHandle);
                                        if (it == m_persistentTrees.end()) return;
                                        PersistentTreeSlot& s = it->second;
                                        float xPx = 0.0f, yPx = 0.0f;
                                        pointer_px(s, sender, args, xPx, yPx);
                                        if (s.usingFallbackPointer && s.isHovered && s.hoverEligible && s.pointerPropSet) {
                                            if (auto rel = sender.try_as<wux::UIElement>()) {
                                                auto pt = args.GetCurrentPoint(rel).Position();
                                                s.pointerPropSet.InsertVector3(L"Position", wfn::float3{ static_cast<float>(pt.X), static_cast<float>(pt.Y), 0.0f });
                                            }
                                        }
                                        if (s.isHovered) {
                                            queue_pointer_event(s.monitorKey, MotionPointerPhase::Move, xPx, yPx);
                                        }
                                    }));
                            }
                        }
                    }
                }

                // Log active render tier / external surface / Compact Dock offsets on state transitions
                {
                    const RenderTier effectiveShowTier = optApp ? appReqTier : prefTier;
                    const char* tierName = "T1";
                    if (rootEffectsDisabled) tierName = "Disabled";
                    else if (effectiveShowTier == RenderTier::T0_Static) tierName = "T0_Static";
                    else if (useExternalSurface) tierName = "T2_Ext";
                    else if (nativeMicaActive) tierName = "T1_Mica";
                    else if (effectiveShowTier == RenderTier::T2_BakedExact) tierName = "T2->T1";
                    else if (effectiveShowTier == RenderTier::T3_LiveExact) tierName = "T3->T1";

                    const char* reasonName = cdRes.active
                        ? "Active"
                        : compact_fallback_reason_name(cdRes.fallbackReason);
                    const std::string stateKey =
                        "m=" + std::to_string(static_cast<uint32_t>(mode)) +
                        " tier=" + tierName +
                        " hasExt=" + std::to_string(extSurface ? 1 : 0) +
                        " useExt=" + std::to_string(useExternalSurface ? 1 : 0) +
                        " mica=" + std::to_string(nativeMicaActive ? 1 : 0) +
                        " cd=" + std::to_string(cdRes.active ? 1 : 0) +
                        " reason=" + reasonName +
                        " appsOff=" + std::to_string(cdRes.appliedAppsOffsetPx) +
                        " trayOff=" + std::to_string(cdRes.appliedTrayOffsetPx) +
                        " startOff=" + std::to_string(cdRes.appliedStartRelOffsetPx) +
                        " sdOff=" + std::to_string(cdRes.appliedShowDesktopOffsetPx) +
                        " clkOff=" + std::to_string(cdRes.appliedClockRelOffsetPx);
                    auto itSt = m_lastStateLogByMonitor.find(monitorKey);
                    if (itSt == m_lastStateLogByMonitor.end() || itSt->second != stateKey) {
                        m_lastStateLogByMonitor[monitorKey] = stateKey;
                        std::string logLine = "[STATE] mon=" + std::to_string(monitorKey) + " " + stateKey;
                        if (!cdRes.diagNote.empty()) {
                            logLine += " note=" + cdRes.diagNote;
                        }
                        queue_tap_log(logLine);
                    }
                }

                // 6. Native chrome fitting & 4-edge physical-pixel RunningIndicator Margin isolated to this TaskbarInstance
                const wux::Thickness zeroThickness{ 0.0, 0.0, 0.0, 0.0 };

                std::unordered_map<const void*, float> mainByComId;
                std::unordered_map<const void*, size_t> comIdToElemIndex;
                std::unordered_map<uint64_t, size_t> bgElemByHandle;
                mainByComId.reserve(bgCalcInput.elements.size());
                comIdToElemIndex.reserve(bgCalcInput.elements.size());
                bgElemByHandle.reserve(bgCalcInput.elements.size());
                for (size_t ei = 0; ei < bgCalcInput.elements.size(); ++ei) {
                    const auto& me = bgCalcInput.elements[ei];
                    if (me.handle == 0) continue;
                    bgElemByHandle[me.handle] = ei;
                    auto itObj = liveSnap.find(me.handle);
                    if (itObj != liveSnap.end() && itObj->second) {
                        if (const void* id = com_identity(itObj->second)) {
                            mainByComId[id] = vertical ? me.h : me.w;
                            comIdToElemIndex[id] = ei;
                        }
                    }
                }

                struct RunningIndicatorTarget {
                    uint64_t handle = 0;
                    wux::FrameworkElement fe{ nullptr };
                    size_t ownerElemIndex = static_cast<size_t>(-1);
                };
                std::vector<std::pair<uint64_t, wux::FrameworkElement>> appChromeTargets;
                std::vector<std::pair<uint64_t, wux::FrameworkElement>> trayChromeTargets;
                std::vector<RunningIndicatorTarget> runningIndicatorTargets;
                std::unordered_set<const void*> seenAppChromeIds;
                std::unordered_set<const void*> seenTrayChromeIds;
                std::unordered_set<const void*> seenPipIds;

                for (const auto& [h, fe] : get_role_elements(rolesMap, TaskbarNodeRole::AppButtonBackground)) {
                    if (!belongs_to_taskbar_frame(h) || !fe) continue;
                    if (const void* cid = com_identity(fe)) {
                        if (seenAppChromeIds.insert(cid).second) {
                            appChromeTargets.emplace_back(h, fe);
                        }
                    }
                }
                for (const auto& [h, fe] : get_role_elements(rolesMap, TaskbarNodeRole::TrayButtonBackground)) {
                    if (!belongs_to_taskbar_frame(h) || !fe) continue;
                    if (const void* cid = com_identity(fe)) {
                        if (seenTrayChromeIds.insert(cid).second) {
                            trayChromeTargets.emplace_back(h, fe);
                        }
                    }
                }
                for (const auto& [h, fe] : get_role_elements(rolesMap, TaskbarNodeRole::RunningIndicator)) {
                    if (!belongs_to_taskbar_frame(h) || !fe) continue;
                    if (const void* cid = com_identity(fe)) {
                        if (seenPipIds.insert(cid).second) {
                            runningIndicatorTargets.push_back(RunningIndicatorTarget{ h, fe, static_cast<size_t>(-1) });
                        }
                    }
                }

                auto scan_live_button_descendants = [&](TaskbarNodeRole btnRole) {
                    for (const auto& [btnH, btnFe] : get_role_elements(rolesMap, btnRole)) {
                        if (!belongs_to_taskbar_frame(btnH) || !is_effectively_visible(btnFe)) continue;
                        size_t ownerIdx = static_cast<size_t>(-1);
                        if (auto itBg = bgElemByHandle.find(btnH); itBg != bgElemByHandle.end()) {
                            ownerIdx = itBg->second;
                        } else if (const void* bcid = com_identity(btnFe)) {
                            if (auto itCid = comIdToElemIndex.find(bcid); itCid != comIdToElemIndex.end()) {
                                ownerIdx = itCid->second;
                            }
                        }
                        try {
                            std::deque<std::pair<wux::DependencyObject, int>> q;
                            if (auto rootObj = btnFe.try_as<wux::DependencyObject>()) {
                                q.emplace_back(rootObj, 0);
                            }
                            while (!q.empty()) {
                                auto [cur, depth] = q.front();
                                q.pop_front();
                                if (!cur || depth > 6) continue;
                                if (depth > 0) {
                                    if (auto b = cur.try_as<wux::Controls::Border>()) {
                                        const auto bName = b.Name();
                                        bool matchBg = (bName == L"BackgroundElement");
                                        if (!matchBg && bName.empty()) {
                                            if (auto pObj = wux::Media::VisualTreeHelper::GetParent(cur)) {
                                                if (auto pGrid = pObj.try_as<wux::Controls::Grid>()) {
                                                    matchBg = (pGrid.Name() == L"IconPanel");
                                                }
                                            }
                                        }
                                        if (matchBg) {
                                            if (const void* cid = com_identity(cur)) {
                                                if (seenAppChromeIds.insert(cid).second) {
                                                    const uint64_t ch = resolve_or_register_live_handle(cur);
                                                    if (ch != 0) {
                                                        appChromeTargets.emplace_back(ch, b.as<wux::FrameworkElement>());
                                                    }
                                                }
                                            }
                                        }
                                    } else if (auto cfe = cur.try_as<wux::FrameworkElement>()) {
                                        if (cfe.Name() == L"RunningIndicator") {
                                            if (const void* cid = com_identity(cur)) {
                                                if (seenPipIds.insert(cid).second) {
                                                    const uint64_t ph = resolve_or_register_live_handle(cur);
                                                    if (ph != 0) {
                                                        runningIndicatorTargets.push_back(RunningIndicatorTarget{ ph, cfe, ownerIdx });
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                                const int cc = wux::Media::VisualTreeHelper::GetChildrenCount(cur);
                                for (int ci = 0; ci < cc; ++ci) {
                                    q.emplace_back(wux::Media::VisualTreeHelper::GetChild(cur, ci), depth + 1);
                                }
                            }
                        } catch (...) {
                        }
                    }
                };
                scan_live_button_descendants(TaskbarNodeRole::AppButton);
                scan_live_button_descendants(TaskbarNodeRole::StartButton);
                scan_live_button_descendants(TaskbarNodeRole::SearchOrSystemButton);

                auto scan_live_tray_descendants = [&](TaskbarNodeRole trayRole) {
                    for (const auto& [th, tFe] : get_role_elements(rolesMap, trayRole)) {
                        if (!belongs_to_taskbar_frame(th) || !is_effectively_visible(tFe)) continue;
                        try {
                            std::deque<std::pair<wux::DependencyObject, int>> q;
                            if (auto rootObj = tFe.try_as<wux::DependencyObject>()) {
                                q.emplace_back(rootObj, 0);
                            }
                            while (!q.empty()) {
                                auto [cur, depth] = q.front();
                                q.pop_front();
                                if (!cur || depth > 6) continue;
                                if (depth > 0) {
                                    if (auto b = cur.try_as<wux::Controls::Border>()) {
                                        if (b.Name() == L"BackgroundBorder") {
                                            if (const void* cid = com_identity(cur)) {
                                                if (seenTrayChromeIds.insert(cid).second) {
                                                    const uint64_t ch = resolve_or_register_live_handle(cur);
                                                    if (ch != 0) {
                                                        trayChromeTargets.emplace_back(ch, b.as<wux::FrameworkElement>());
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                                const int cc = wux::Media::VisualTreeHelper::GetChildrenCount(cur);
                                for (int ci = 0; ci < cc; ++ci) {
                                    q.emplace_back(wux::Media::VisualTreeHelper::GetChild(cur, ci), depth + 1);
                                }
                            }
                        } catch (...) {
                        }
                    }
                };
                scan_live_tray_descendants(TaskbarNodeRole::SystemTrayFrame);
                scan_live_tray_descendants(TaskbarNodeRole::ControlCenterButton);
                scan_live_tray_descendants(TaskbarNodeRole::NotificationCenterButton);
                scan_live_tray_descendants(TaskbarNodeRole::TrayChevronButton);

                auto find_ancestor_outer_main_dips = [&](const wux::DependencyObject& start, bool checkTrayRoles) -> double {
                    try {
                        wux::DependencyObject cur = wux::Media::VisualTreeHelper::GetParent(start);
                        for (int depth = 0; cur && depth < 6; ++depth) {
                            if (const void* id = com_identity(cur)) {
                                if (auto it = mainByComId.find(id); it != mainByComId.end()) {
                                    return static_cast<double>(it->second) / dpiScale;
                                }
                            }
                            if (checkTrayRoles) {
                                if (auto cfe = cur.try_as<wux::FrameworkElement>()) {
                                    const auto nm = cfe.Name();
                                    if (nm == L"NotificationCenterButton" || nm == L"ControlCenterButton") {
                                        const double d = vertical ? cfe.ActualHeight() : cfe.ActualWidth();
                                        if (d > 4.0) return d;
                                    }
                                }
                            }
                            cur = wux::Media::VisualTreeHelper::GetParent(cur);
                        }
                    } catch (...) {
                    }
                    return 0.0;
                };

                const bool isCircleApps = (mode == LayoutMode::IndividualElements) &&
                    (static_cast<ElementShapeKind>(cfg.baseLayout.appButtons.shape) == ElementShapeKind::Circle);
                bool anyLayoutPropWritten = false;

                if (mode != LayoutMode::Docked) {
                    const double bandDips = static_cast<double>(fitPlan.bandPx) / dpiScale;
                    const double chromeDips = static_cast<double>(fitPlan.chromePx) / dpiScale;
                    const double sysChromeDips = static_cast<double>(fitPlan.sysChromePx) / dpiScale;
                    const double chevDips = static_cast<double>(fitPlan.chevronChromePx) / dpiScale;
                    const double circleDips = static_cast<double>(fitPlan.circlePx) / dpiScale;
                    const double chromeRadiusDips = static_cast<double>(fitPlan.chromeRadiusPx) / dpiScale;
                    const double trayMainInsetDips = static_cast<double>(fitPlan.trayMainInsetPx) / dpiScale;
                    const double chromeInsetDips = static_cast<double>(fitPlan.insetPx) / dpiScale;
                    const std::wstring& chromeCrossProp = vertical ? kPropWidth : kPropHeight;
                    const std::wstring& chromeMainProp = vertical ? kPropHeight : kPropWidth;
                    const wf::IInspectable centerH = winrt::box_value(wux::HorizontalAlignment::Center);
                    const wf::IInspectable centerV = winrt::box_value(wux::VerticalAlignment::Center);

                    auto set_dim_prop_if_changed = [&](uint64_t h, const wux::FrameworkElement& fe, const std::wstring& prop, double val) {
                        double curVal = -1.0;
                        try {
                            curVal = (prop == kPropWidth) ? fe.Width() : fe.Height();
                        } catch (...) {
                            curVal = -1.0;
                        }
                        if (!m_rollback.has_property(h, prop) || !std::isfinite(curVal) || std::fabs(curVal - val) > 0.05) {
                            anyLayoutPropWritten = true;
                            m_rollback.set_property(h, prop, PropertyValue::from(winrt::box_value(val)));
                        }
                    };

                    auto set_zero_margin_if_changed = [&](uint64_t h, const wux::FrameworkElement& fe) {
                        bool marginWasNonZero = false;
                        try {
                            const auto curM = fe.Margin();
                            marginWasNonZero =
                                std::fabs(curM.Left) > 0.05 ||
                                std::fabs(curM.Top) > 0.05 ||
                                std::fabs(curM.Right) > 0.05 ||
                                std::fabs(curM.Bottom) > 0.05;
                        } catch (...) {
                            marginWasNonZero = true;
                        }
                        if (marginWasNonZero) {
                            anyLayoutPropWritten = true;
                        }
                        if (marginWasNonZero || !m_rollback.has_property(h, kPropMargin)) {
                            m_rollback.set_property(h, kPropMargin, PropertyValue::from(winrt::box_value(zeroThickness)));
                        }
                    };

                    auto set_center_align_if_changed = [&](uint64_t h, const wux::FrameworkElement& fe) {
                        bool diffH = true;
                        bool diffV = true;
                        try {
                            diffH = (fe.HorizontalAlignment() != wux::HorizontalAlignment::Center);
                            diffV = (fe.VerticalAlignment() != wux::VerticalAlignment::Center);
                        } catch (...) {
                        }
                        if (diffH || diffV || !m_rollback.has_property(h, kPropHAlign) || !m_rollback.has_property(h, kPropVAlign)) {
                            if (diffH || diffV) {
                                anyLayoutPropWritten = true;
                            }
                            m_rollback.set_property(h, kPropHAlign, PropertyValue::from(centerH));
                            m_rollback.set_property(h, kPropVAlign, PropertyValue::from(centerV));
                        }
                    };

                    auto set_corner_radius_if_changed = [&](uint64_t h, const wux::FrameworkElement& fe, const wux::CornerRadius& cr) {
                        bool diff = true;
                        try {
                            if (auto b = fe.try_as<wux::Controls::Border>()) {
                                const auto curCr = b.CornerRadius();
                                diff =
                                    std::fabs(curCr.TopLeft - cr.TopLeft) > 0.05 ||
                                    std::fabs(curCr.TopRight - cr.TopRight) > 0.05 ||
                                    std::fabs(curCr.BottomRight - cr.BottomRight) > 0.05 ||
                                    std::fabs(curCr.BottomLeft - cr.BottomLeft) > 0.05;
                            }
                        } catch (...) {
                            diff = true;
                        }
                        if (diff || !m_rollback.has_property(h, kPropBorderCornerRadius)) {
                            if (diff) {
                                anyLayoutPropWritten = true;
                            }
                            m_rollback.set_property(h, kPropBorderCornerRadius, PropertyValue::from(winrt::box_value(cr)));
                        }
                    };

                    auto fit_app_chrome = [&](uint64_t h, const wux::FrameworkElement& fe, const ElementStyleParams& st, bool isStartChild) {
                        // Do not resize tiny badge/accessory Borders that happen to have empty names
                        if (fe.Name().empty()) {
                            const double aw = fe.ActualWidth();
                            const double ah = fe.ActualHeight();
                            if ((aw > 0.5 && aw < 28.0) || (ah > 0.5 && ah < 28.0)) {
                                return;
                            }
                        }

                        const auto shape = static_cast<ElementShapeKind>(st.shape);
                        bool btDiff = !m_rollback.has_property(h, kPropBorderThickness);
                        if (!btDiff) {
                            if (auto b = fe.try_as<wux::Controls::Border>()) {
                                const auto bt = b.BorderThickness();
                                if (bt.Left > 0.01 || bt.Top > 0.01 || bt.Right > 0.01 || bt.Bottom > 0.01) {
                                    btDiff = true;
                                }
                            }
                        }
                        if (btDiff) {
                            anyLayoutPropWritten = true;
                            m_rollback.set_property(h, kPropBorderThickness, PropertyValue::from(winrt::box_value(zeroThickness)));
                        }
                        set_zero_margin_if_changed(h, fe);

                        if (mode == LayoutMode::IndividualElements && shape == ElementShapeKind::Circle) {
                            const double circleR = circleDips * 0.5;
                            wux::CornerRadius cr{ circleR, circleR, circleR, circleR };
                            set_dim_prop_if_changed(h, fe, kPropWidth, circleDips);
                            set_dim_prop_if_changed(h, fe, kPropHeight, circleDips);
                            set_center_align_if_changed(h, fe);
                            set_corner_radius_if_changed(h, fe, cr);
                            return;
                        }

                        const auto obj = fe.try_as<wux::DependencyObject>();
                        const double slotMainDips = (!isStartChild && obj) ? find_ancestor_outer_main_dips(obj, false) : 0.0;
                        const double mainDips = (!isStartChild && slotMainDips > bandDips + 24.0)
                            ? (std::max)(chromeDips, slotMainDips - 2.0 * chromeInsetDips)
                            : chromeDips;
                        const double r = (shape == ElementShapeKind::Square && mode == LayoutMode::IndividualElements)
                            ? 0.0
                            : (std::min)({ chromeRadiusDips, chromeDips * 0.5, mainDips * 0.5 });
                        wux::CornerRadius cr{ r, r, r, r };
                        set_dim_prop_if_changed(h, fe, chromeCrossProp, chromeDips);
                        set_dim_prop_if_changed(h, fe, chromeMainProp, mainDips);
                        set_center_align_if_changed(h, fe);
                        set_corner_radius_if_changed(h, fe, cr);
                    };

                    auto fit_tray_chrome = [&](uint64_t h, const wux::FrameworkElement& fe, const ElementStyleParams& st, bool isChevronChild) {
                        const auto shape = static_cast<ElementShapeKind>(st.shape);
                        bool btDiff = !m_rollback.has_property(h, kPropBorderThickness);
                        if (!btDiff) {
                            if (auto b = fe.try_as<wux::Controls::Border>()) {
                                const auto bt = b.BorderThickness();
                                if (bt.Left > 0.01 || bt.Top > 0.01 || bt.Right > 0.01 || bt.Bottom > 0.01) {
                                    btDiff = true;
                                }
                            }
                        }
                        if (btDiff) {
                            anyLayoutPropWritten = true;
                            m_rollback.set_property(h, kPropBorderThickness, PropertyValue::from(winrt::box_value(zeroThickness)));
                        }
                        set_zero_margin_if_changed(h, fe);

                        if (isChevronChild && chevDips > 4.0) {
                            const double chevR = (shape == ElementShapeKind::Square && mode == LayoutMode::IndividualElements)
                                ? 0.0
                                : (chevDips * 0.5);
                            wux::CornerRadius cr{ chevR, chevR, chevR, chevR };
                            set_dim_prop_if_changed(h, fe, kPropWidth, chevDips);
                            set_dim_prop_if_changed(h, fe, kPropHeight, chevDips);
                            set_center_align_if_changed(h, fe);
                            set_corner_radius_if_changed(h, fe, cr);
                            return;
                        }

                        const auto obj = fe.try_as<wux::DependencyObject>();
                        const double slotMainDips = obj ? find_ancestor_outer_main_dips(obj, true) : 0.0;
                        const double trayMainDips = (slotMainDips > 2.0 * trayMainInsetDips + 4.0)
                            ? (std::max)(8.0, slotMainDips - 2.0 * trayMainInsetDips)
                            : 0.0;
                        const double rBase = (shape == ElementShapeKind::Square && mode == LayoutMode::IndividualElements)
                            ? 0.0
                            : chromeRadiusDips;
                        const double r = (trayMainDips > 0.0)
                            ? (std::min)({ rBase, sysChromeDips * 0.5, trayMainDips * 0.5 })
                            : (std::min)(rBase, sysChromeDips * 0.5);
                        wux::CornerRadius cr{ r, r, r, r };
                        set_dim_prop_if_changed(h, fe, chromeCrossProp, sysChromeDips);
                        if (trayMainDips > 0.0) {
                            set_dim_prop_if_changed(h, fe, chromeMainProp, trayMainDips);
                        }
                        set_center_align_if_changed(h, fe);
                        set_corner_radius_if_changed(h, fe, cr);
                    };

                    for (const auto& [h, fe] : appChromeTargets) {
                        const auto obj = fe.try_as<wux::DependencyObject>();
                        const bool isStartChild = obj && has_ancestor_by_name(obj, L"LaunchListButton");
                        fit_app_chrome(h, fe, isStartChild ? cfg.baseLayout.startButton : cfg.baseLayout.appButtons, isStartChild);
                    }
                    for (const auto& [h, fe] : trayChromeTargets) {
                        const auto obj = fe.try_as<wux::DependencyObject>();
                        const bool isClockChild = obj && has_ancestor_by_name(obj, L"NotificationCenterButton");
                        bool isChevronChild = false;
                        if (!is_synthetic_handle(h)) {
                            for (uint64_t anc : treeSnap.ancestor_handles(h, false)) {
                                const auto* ni = treeSnap.find(anc);
                                if (ni && (ni->type.find(L"ChevronIconView") != std::wstring::npos)) {
                                    isChevronChild = true;
                                    break;
                                }
                            }
                        }
                        if (!isChevronChild && obj) {
                            try {
                                wux::DependencyObject cur = wux::Media::VisualTreeHelper::GetParent(obj);
                                for (int depth = 0; cur && depth < 6; ++depth) {
                                    const std::wstring clsName = std::wstring(winrt::get_class_name(cur));
                                    if (clsName.find(L"ChevronIconView") != std::wstring::npos) {
                                        isChevronChild = true;
                                        break;
                                    }
                                    cur = wux::Media::VisualTreeHelper::GetParent(cur);
                                }
                            } catch (...) {
                            }
                        }
                        fit_tray_chrome(h, fe, isClockChild ? cfg.baseLayout.notificationArea : cfg.baseLayout.trayArea, isChevronChild);
                    }

                    const int pipFromEdgePx = isCircleApps ? fitPlan.pipFromCirclePx : fitPlan.pipFromChromePx;
                    const int fittedButtonPx = isCircleApps ? fitPlan.circlePx : fitPlan.chromePx;
                    const uint32_t safeDpi = bgCalcInput.dpi;
                    const std::wstring& pipMaxMainProp = vertical ? kPropMaxHeight : kPropMaxWidth;
                    const std::wstring& pipMaxCrossProp = vertical ? kPropMaxWidth : kPropMaxHeight;
                    const std::wstring& pipMainProp = vertical ? kPropHeight : kPropWidth;
                    const std::wstring& pipThickProp = vertical ? kPropWidth : kPropHeight;
                    const float bgCrossPx = vertical ? bgWidthPx : bgHeightPx;
                    const float bandCrossStart = (bgCrossPx - static_cast<float>(fitPlan.bandPx)) * 0.5f;
                    const float bandCrossEnd = (bgCrossPx + static_cast<float>(fitPlan.bandPx)) * 0.5f;
                    bool anyPipImpossibleOverlap = false;

                    for (const auto& pipTarget : runningIndicatorTargets) {
                        const uint64_t h = pipTarget.handle;
                        const wux::FrameworkElement& fe = pipTarget.fe;

                        wux::DependencyObject pObj{ nullptr };
                        wux::FrameworkElement pFe{ nullptr };
                        try {
                            pObj = wux::Media::VisualTreeHelper::GetParent(fe);
                            if (pObj) pFe = pObj.try_as<wux::FrameworkElement>();
                        } catch (...) {
                        }
                        const void* parentId = pObj ? com_identity(pObj) : nullptr;
                        const Box parentBox = pFe ? measure_box_in_ref(pFe) : Box{};

                        auto edge_dist = [&](const Box& box) noexcept -> float {
                            switch (edge) {
                                case TaskbarEdge::Left:   return box.x - parentBox.x;
                                case TaskbarEdge::Right:  return (parentBox.x + parentBox.w) - (box.x + box.w);
                                case TaskbarEdge::Top:    return box.y - parentBox.y;
                                case TaskbarEdge::Bottom:
                                default:                  return (parentBox.y + parentBox.h) - (box.y + box.h);
                            }
                        };

                        // Invalidate origin cache on edge, DPI, or parent COM identity change
                        if (auto itOrigin = m_pipOriginByHandle.find(h); itOrigin != m_pipOriginByHandle.end()) {
                            if (itOrigin->second.edge != edge ||
                                itOrigin->second.dpi != safeDpi ||
                                itOrigin->second.parentComId != parentId) {
                                m_pipOriginByHandle.erase(itOrigin);
                                if (m_rollback.has_element(h)) {
                                    m_rollback.rollback_element(h);
                                    schedule_layout_refresh(20);
                                    continue;
                                }
                            }
                        }

                        // Clear stale MaxWidth/MaxHeight or thickness overrides when mode/edge changed
                        if ((!isCircleApps && (m_rollback.has_property(h, kPropMaxWidth) || m_rollback.has_property(h, kPropMaxHeight))) ||
                            m_rollback.has_property(h, pipMaxCrossProp)) {
                            m_rollback.rollback_element(h);
                            m_pipOriginByHandle.erase(h);
                            schedule_layout_refresh(20);
                            continue;
                        }

                        if (!parentBox.valid() || !is_effectively_visible(fe)) {
                            continue;
                        }

                        // Capture native origin BEFORE first Margin write (never cache 0 on invalid measurement)
                        auto itOrigin = m_pipOriginByHandle.find(h);
                        if (itOrigin == m_pipOriginByHandle.end()) {
                            if (m_rollback.has_property(h, kPropMargin)) {
                                m_rollback.rollback_element(h);
                                schedule_layout_refresh(20);
                                continue;
                            }
                            const Box curPip = measure_box_in_ref(fe);
                            if (!curPip.valid()) {
                                continue;
                            }
                            const auto curM = fe.Margin();
                            double nativeMarginDip = 0.0;
                            switch (edge) {
                                case TaskbarEdge::Left:   nativeMarginDip = curM.Left; break;
                                case TaskbarEdge::Right:  nativeMarginDip = curM.Right; break;
                                case TaskbarEdge::Top:    nativeMarginDip = curM.Top; break;
                                case TaskbarEdge::Bottom:
                                default:                  nativeMarginDip = curM.Bottom; break;
                            }
                            const int originPx = static_cast<int>(std::lround(
                                edge_dist(curPip) - static_cast<float>(nativeMarginDip) * dpiScale));
                            double nativeMainDips = -1.0;
                            try {
                                const double measuredMain = (pipMainProp == kPropHeight) ? fe.Height() : fe.Width();
                                if (std::isfinite(measuredMain) && measuredMain > 0.5) nativeMainDips = measuredMain;
                            } catch (...) {
                            }
                            const int nativeThickPx = (std::max)(1, static_cast<int>(std::lround(vertical ? curPip.w : curPip.h)));
                            itOrigin = m_pipOriginByHandle.emplace(
                                h, PipOriginEntry{ originPx, nativeThickPx, nativeMainDips, -1.0, edge, safeDpi, parentId, curM }).first;
                        }

                        const int originPx = itOrigin->second.originPx;
                        const wux::Thickness baseMargin = itOrigin->second.nativeMargin;
                        const Box curPip = measure_box_in_ref(fe);
                        const int pipThickPx = (std::max)(1, itOrigin->second.nativeThickPx);

                        // Locate owning TaskListButton entry (for chrome & actual Icon without badge)
                        const MeasuredElement* ownerMe = (pipTarget.ownerElemIndex < bgCalcInput.elements.size())
                            ? &bgCalcInput.elements[pipTarget.ownerElemIndex]
                            : nullptr;
                        Box iconBox{};
                        if (!is_synthetic_handle(h)) {
                            for (uint64_t anc : treeSnap.ancestor_handles(h, false)) {
                                if (!ownerMe) {
                                    auto itEl = bgElemByHandle.find(anc);
                                    if (itEl != bgElemByHandle.end()) {
                                        ownerMe = &bgCalcInput.elements[itEl->second];
                                    }
                                }
                                const auto* ni = treeSnap.find(anc);
                                if (ni && ni->type.find(L"TaskListButton") != std::wstring::npos) {
                                    auto itBtn = liveSnap.find(anc);
                                    if (itBtn != liveSnap.end() && itBtn->second) {
                                        iconBox = find_descendant_content(itBtn->second, false);
                                    }
                                    break;
                                }
                            }
                        }
                        if (!ownerMe || !iconBox.valid()) {
                            try {
                                wux::DependencyObject cur = wux::Media::VisualTreeHelper::GetParent(fe);
                                for (int depth = 0; cur && depth < 6; ++depth) {
                                    if (!ownerMe) {
                                        if (const void* cid = com_identity(cur)) {
                                            if (auto itCid = comIdToElemIndex.find(cid); itCid != comIdToElemIndex.end()) {
                                                ownerMe = &bgCalcInput.elements[itCid->second];
                                            }
                                        }
                                    }
                                    if (!iconBox.valid()) {
                                        const std::wstring clsName = std::wstring(winrt::get_class_name(cur));
                                        bool isBtn = (clsName.find(L"TaskListButton") != std::wstring::npos);
                                        if (!isBtn) {
                                            if (auto cfe = cur.try_as<wux::FrameworkElement>()) {
                                                isBtn = (cfe.Name() == L"TaskListButton");
                                            }
                                        }
                                        if (isBtn) {
                                            iconBox = find_descendant_content(cur, false);
                                        }
                                    }
                                    if (ownerMe && iconBox.valid()) break;
                                    cur = wux::Media::VisualTreeHelper::GetParent(cur);
                                }
                            } catch (...) {
                            }
                        }
                        if (!iconBox.valid() && pObj) {
                            iconBox = find_descendant_content(pObj, false);
                        }

                        const float parentCrossPx = vertical ? parentBox.w : parentBox.h;
                        const float btnCrossCenter = ownerMe
                            ? (vertical ? (ownerMe->x + ownerMe->w * 0.5f) : (ownerMe->y + ownerMe->h * 0.5f))
                            : (bgCrossPx * 0.5f);
                        const float fittedChromeStart = btnCrossCenter - static_cast<float>(fittedButtonPx) * 0.5f;
                        const float fittedChromeEnd = btnCrossCenter + static_cast<float>(fittedButtonPx) * 0.5f;
                        float dFittedChrome = (parentCrossPx - static_cast<float>(fittedButtonPx)) * 0.5f;
                        float dVisualBand = (parentCrossPx - static_cast<float>(fitPlan.bandPx)) * 0.5f;
                        switch (edge) {
                            case TaskbarEdge::Left:
                                dFittedChrome = fittedChromeStart - parentBox.x;
                                dVisualBand = bandCrossStart - parentBox.x;
                                break;
                            case TaskbarEdge::Right:
                                dFittedChrome = (parentBox.x + parentBox.w) - fittedChromeEnd;
                                dVisualBand = (parentBox.x + parentBox.w) - bandCrossEnd;
                                break;
                            case TaskbarEdge::Top:
                                dFittedChrome = fittedChromeStart - parentBox.y;
                                dVisualBand = bandCrossStart - parentBox.y;
                                break;
                            case TaskbarEdge::Bottom:
                                dFittedChrome = (parentBox.y + parentBox.h) - fittedChromeEnd;
                                dVisualBand = (parentBox.y + parentBox.h) - bandCrossEnd;
                                break;
                        }

                        const int ideal = static_cast<int>(std::lround(dFittedChrome)) + pipFromEdgePx;
                        const int minBandInsetPx = static_cast<int>(std::ceil(1.5f * dpiScale));
                        const int lower = static_cast<int>(std::floor(dVisualBand)) + minBandInsetPx;
                        const int iconClearPx = static_cast<int>(std::ceil(roundly::kPipIconClearanceDips * dpiScale));
                        const int upper = iconBox.valid()
                            ? (static_cast<int>(std::floor(edge_dist(iconBox))) - iconClearPx - pipThickPx)
                            : 0x3fffffff;

                        int finalThickPx = pipThickPx;
                        bool applyReducedThick = false;
                        int target = ideal;
                        bool impossibleOverlap = false;

                        if (iconBox.valid() && lower > upper) {
                            // Priority 1: zero icon overlap — relax band edge inset toward 0 px first
                            const int relaxedLower = static_cast<int>(std::floor(dVisualBand));
                            if (relaxedLower <= upper) {
                                target = std::clamp(ideal, relaxedLower, upper);
                            } else {
                                // Priority 2: try thinner pip (down to min 2 DIP) to preserve 2 DIP icon clearance
                                const int minThickPx = (std::max)(1, static_cast<int>(std::lround(2.0f * dpiScale)));
                                const int upperThin = static_cast<int>(std::floor(edge_dist(iconBox))) - iconClearPx - minThickPx;
                                if (relaxedLower <= upperThin) {
                                    applyReducedThick = true;
                                    finalThickPx = (std::max)(minThickPx, static_cast<int>(std::floor(edge_dist(iconBox))) - iconClearPx - relaxedLower);
                                    finalThickPx = (std::min)(pipThickPx, finalThickPx);
                                    const int adjUpper = static_cast<int>(std::floor(edge_dist(iconBox))) - iconClearPx - finalThickPx;
                                    target = std::clamp(ideal, relaxedLower, adjUpper);
                                } else {
                                    impossibleOverlap = true;
                                }
                            }
                        } else if (iconBox.valid()) {
                            target = std::clamp(ideal, lower, upper);
                        } else {
                            target = (std::max)(ideal, lower);
                        }

                        if (impossibleOverlap) {
                            anyPipImpossibleOverlap = true;
                            if (m_rollback.has_element(h)) {
                                m_rollback.rollback_element(h);
                            }
                            m_pipOriginByHandle.erase(h);
                            if (m_loggedPipOverlapHandles.insert(h).second) {
                                queue_tap_log("[PIP] Rolled back RunningIndicator h=" + std::to_string(h) +
                                    " due to lower > upper (" + std::to_string(lower) + " > " + std::to_string(upper) + ")");
                            }
                            continue;
                        }
                        m_loggedPipOverlapHandles.erase(h);

                        const int marginPx = (std::max)(0, target - originPx);
                        const double edgeMarginDips = static_cast<double>(marginPx) / dpiScale;
                        wux::Thickness pipMargin = baseMargin;
                        switch (edge) {
                            case TaskbarEdge::Left:   pipMargin.Left = edgeMarginDips; break;
                            case TaskbarEdge::Right:  pipMargin.Right = edgeMarginDips; break;
                            case TaskbarEdge::Top:    pipMargin.Top = edgeMarginDips; break;
                            case TaskbarEdge::Bottom: pipMargin.Bottom = edgeMarginDips; break;
                        }
                        bool marginDiff = true;
                        try {
                            const auto curM = fe.Margin();
                            marginDiff =
                                (std::fabs(curM.Left - pipMargin.Left) > 0.05) ||
                                (std::fabs(curM.Top - pipMargin.Top) > 0.05) ||
                                (std::fabs(curM.Right - pipMargin.Right) > 0.05) ||
                                (std::fabs(curM.Bottom - pipMargin.Bottom) > 0.05) ||
                                !m_rollback.has_property(h, kPropMargin);
                        } catch (...) {
                            marginDiff = true;
                        }
                        if (marginDiff) {
                            anyLayoutPropWritten = true;
                            m_rollback.set_property(h, kPropMargin, PropertyValue::from(winrt::box_value(pipMargin)));
                        }

                        if (applyReducedThick) {
                            const double thickDips = static_cast<double>(finalThickPx) / dpiScale;
                            double curThick = -1.0;
                            try {
                                curThick = (pipThickProp == kPropWidth) ? fe.Width() : fe.Height();
                            } catch (...) {
                            }
                            if (!m_rollback.has_property(h, pipThickProp) || !std::isfinite(curThick) || std::fabs(curThick - thickDips) > 0.05) {
                                anyLayoutPropWritten = true;
                                m_rollback.set_property(
                                    h, pipThickProp,
                                    PropertyValue::from(winrt::box_value(thickDips)));
                            }
                        } else if (m_rollback.has_property(h, pipThickProp)) {
                            // Space became available again: release our thickness cap
                            // instead of feeding the compressed value back into the solver.
                            m_rollback.rollback_element(h);
                            m_pipOriginByHandle.erase(h);
                            schedule_layout_refresh(20);
                            continue;
                        }

                        if (isCircleApps) {
                            const Box chromeBox = (ownerMe && ownerMe->chrome.valid()) ? ownerMe->chrome : Box{};
                            const int plannedFromCircle = (std::max)(0, target - static_cast<int>(std::lround(dFittedChrome)));
                            int actualFromCircle = plannedFromCircle;
                            if (curPip.valid() && chromeBox.valid()) {
                                float measEdge = static_cast<float>(plannedFromCircle);
                                switch (edge) {
                                    case TaskbarEdge::Left:   measEdge = curPip.x - chromeBox.x; break;
                                    case TaskbarEdge::Right:  measEdge = (chromeBox.x + chromeBox.w) - (curPip.x + curPip.w); break;
                                    case TaskbarEdge::Top:    measEdge = curPip.y - chromeBox.y; break;
                                    case TaskbarEdge::Bottom: measEdge = (chromeBox.y + chromeBox.h) - (curPip.y + curPip.h); break;
                                }
                                actualFromCircle = (std::max)(0, (std::min)(
                                    plannedFromCircle, static_cast<int>(std::floor(measEdge))));
                            }
                            const int chordMaxPx = roundly::compute_circle_pip_max_len_px(
                                fitPlan.circlePx, actualFromCircle, finalThickPx, fitPlan.pipLenPx, dpiScale);
                            float deltaCenter = 0.0f;
                            float scaleFactor = 1.0f;
                            if (curPip.valid()) {
                                const Box& refCenterBox = chromeBox.valid() ? chromeBox : parentBox;
                                const float pipCenterMain = vertical ? (curPip.y + curPip.h * 0.5f) : (curPip.x + curPip.w * 0.5f);
                                const float refCenterMain = vertical ? (refCenterBox.y + refCenterBox.h * 0.5f) : (refCenterBox.x + refCenterBox.w * 0.5f);
                                deltaCenter = std::fabs(pipCenterMain - refCenterMain);
                                const float rawMainPx = static_cast<float>(vertical ? fe.ActualHeight() : fe.ActualWidth()) * dpiScale;
                                const float renderedMainPx = vertical ? curPip.h : curPip.w;
                                if (rawMainPx > 0.5f && renderedMainPx > rawMainPx * 1.05f) {
                                    scaleFactor = renderedMainPx / rawMainPx;
                                }
                            }
                            int targetLenPx = chordMaxPx;
                            if (deltaCenter > 0.5f) {
                                const float rOuter = static_cast<float>(fitPlan.circlePx) * 0.5f;
                                const float rTarget = (std::max)(2.0f, rOuter - 0.5f * dpiScale);
                                const float dxOuter = (std::max)(0.0f, rOuter - static_cast<float>(actualFromCircle));
                                const float halfChordOuter = (rTarget > dxOuter) ? std::sqrt(rTarget * rTarget - dxOuter * dxOuter) : 0.0f;
                                const int safeSpan = (std::max)(4, static_cast<int>(std::floor(2.0f * (std::max)(2.0f, halfChordOuter - deltaCenter))));
                                targetLenPx = (std::min)(targetLenPx, safeSpan);
                            }
                            const double maxMainDips = (std::max)(
                                2.0,
                                (static_cast<double>(targetLenPx) / dpiScale) / static_cast<double>(scaleFactor));
                            double curMaxMain = -1.0;
                            double curExplicitMain = -1.0;
                            double curActualMain = 0.0;
                            try {
                                curMaxMain = (pipMaxMainProp == kPropMaxHeight) ? fe.MaxHeight() : fe.MaxWidth();
                                curExplicitMain = (pipMainProp == kPropHeight) ? fe.Height() : fe.Width();
                                curActualMain = (pipMainProp == kPropHeight) ? fe.ActualHeight() : fe.ActualWidth();
                            } catch (...) {
                            }
                            if (!m_rollback.has_property(h, pipMaxMainProp) || !std::isfinite(curMaxMain) || std::fabs(curMaxMain - maxMainDips) > 0.05) {
                                anyLayoutPropWritten = true;
                                m_rollback.set_property(
                                    h, pipMaxMainProp,
                                    PropertyValue::from(winrt::box_value(maxMainDips)));
                            }
                            if ((std::isfinite(curActualMain) && curActualMain > maxMainDips + 0.05) ||
                                (std::isfinite(curExplicitMain) && curExplicitMain > maxMainDips + 0.05) ||
                                m_rollback.has_property(h, pipMainProp)) {
                                const double targetExplicitDips = anim_sync::resolve_running_indicator_main_limit(
                                    anim_sync::RunningIndicatorLimitState{
                                        0, itOrigin->second.nativeMainDips, itOrigin->second.appliedMainDips },
                                    curExplicitMain, maxMainDips);
                                if (!anim_sync::dip_values_equal(curExplicitMain, targetExplicitDips)) {
                                    anyLayoutPropWritten = true;
                                    if (m_rollback.set_property(
                                            h, pipMainProp,
                                            PropertyValue::from(winrt::box_value(targetExplicitDips)))) {
                                        itOrigin->second.appliedMainDips = targetExplicitDips;
                                    }
                                }
                            }
                        }
                    }
                    {
                        FitSettleState& retrySt = m_fitSettleByMonitor[monitorKey];
                        if (anyPipImpossibleOverlap) {
                            if (retrySt.pipRetryCount < 4) {
                                ++retrySt.pipRetryCount;
                                schedule_layout_refresh(60);
                            }
                        } else {
                            retrySt.pipRetryCount = 0;
                        }
                        if (hasUnarrangedElement) {
                            if (!cdRes.needStabilizationCheck && retrySt.unarrangedRetryCount < 6) {
                                ++retrySt.unarrangedRetryCount;
                                schedule_layout_refresh(40);
                            }
                        } else {
                            retrySt.unarrangedRetryCount = 0;
                        }
                    }
                    if (mode == LayoutMode::Docked && !cdRes.needStabilizationCheck &&
                        (cdRes.transformsWritten || anyLayoutPropWritten)) {
                        schedule_layout_refresh(24);
                    }
                } else {
                    for (const auto& [h, fe] : appChromeTargets) {
                        (void)fe;
                        if (m_rollback.has_element(h)) m_rollback.rollback_element(h);
                    }
                    for (const auto& [h, fe] : trayChromeTargets) {
                        (void)fe;
                        if (m_rollback.has_element(h)) m_rollback.rollback_element(h);
                    }
                    for (const auto& pipTarget : runningIndicatorTargets) {
                        if (m_rollback.has_element(pipTarget.handle)) m_rollback.rollback_element(pipTarget.handle);
                        m_pipOriginByHandle.erase(pipTarget.handle);
                        m_loggedPipOverlapHandles.erase(pipTarget.handle);
                    }
                    apply_element_corner_radius(appChromeTargets, cfg.baseLayout.appButtons);
                    apply_element_corner_radius(get_role_elements(rolesMap, TaskbarNodeRole::StartButton), cfg.baseLayout.startButton);
                    apply_element_corner_radius(get_role_elements(rolesMap, TaskbarNodeRole::ControlCenterButton), cfg.baseLayout.trayArea);
                    apply_element_corner_radius(get_role_elements(rolesMap, TaskbarNodeRole::NotificationCenterButton), cfg.baseLayout.notificationArea);
                }

                // [FITCHECK] lightweight geometry, VSM border, real 2 DIP clearance & circle containment check
                // Emit only once XAML Arrange & implicit transitions have settled after property writes.
                if (mode != LayoutMode::Docked) {
                    std::string boxSig;
                    boxSig.reserve(1024);
                    append_fit_elements_sig(boxSig, bgCalcInput.elements, TaskbarElementKind::ShowDesktop);
                    for (const auto& pipTarget : runningIndicatorTargets) {
                        const auto& fe = pipTarget.fe;
                        if (!is_effectively_visible(fe)) continue;
                        const Box pb = measure_box_in_ref(fe);
                        if (!pb.valid()) continue;
                        char sbuf[48]{};
                        std::snprintf(sbuf, sizeof(sbuf), "p:%ld,%ld,%ld,%ld;",
                            std::lround(pb.x), std::lround(pb.y),
                            std::lround(pb.w), std::lround(pb.h));
                        boxSig += sbuf;
                    }
                    FitSettleState& fitSettle = m_fitSettleByMonitor[monitorKey];
                    FitSettleInput settleIn{};
                    settleIn.configRev = configRev;
                    settleIn.mode = static_cast<uint32_t>(mode);
                    settleIn.shapeCount = layoutFrame.shapeCount;
                    settleIn.mutatingState = cdRes.transformsWritten || anyLayoutPropWritten || cdRes.needStabilizationCheck;
                    settleIn.nowTickMs = static_cast<uint64_t>(GetTickCount64());
                    settleIn.boxSig = std::move(boxSig);
                    settleIn.sampleFirstFrame = animNewTransition;
                    settleIn.firstFrameOk = animFirstFrameOk;
                    const FitSettleDecision settleDec = evaluate_fitcheck_settle(fitSettle, settleIn);
                    if (settleDec.needRefresh && !cdRes.needStabilizationCheck) {
                        schedule_layout_refresh(settleDec.refreshDelayMs);
                    }
                    const bool readyForFitcheck = settleDec.readyForFitcheck;
                    if (readyForFitcheck) {
                    int viol = 0;
                    int vsmBorderOverride = 0;
                    std::string firstViolDiag;
                    auto record_viol = [&](const char* what, int kind, const Box& b, const Box& refB) {
                        ++viol;
                        if (firstViolDiag.empty()) {
                            char buf[160]{};
                            std::snprintf(
                                buf, sizeof(buf),
                                "%s(k=%d box=[%.0f,%.0f %.0fx%.0f] ref=[%.0f,%.0f %.0fx%.0f])",
                                what, kind, b.x, b.y, b.w, b.h, refB.x, refB.y, refB.w, refB.h);
                            firstViolDiag = buf;
                        }
                    };
                    auto check_border_vsm = [&](const std::vector<std::pair<uint64_t, wux::FrameworkElement>>& list) {
                        for (const auto& [h, fe] : list) {
                            (void)h;
                            if (auto b = fe.try_as<wux::Controls::Border>()) {
                                const auto bt = b.BorderThickness();
                                if (bt.Left > 0.01 || bt.Top > 0.01 || bt.Right > 0.01 || bt.Bottom > 0.01) {
                                    ++vsmBorderOverride;
                                }
                            }
                        }
                    };
                    check_border_vsm(appChromeTargets);
                    check_border_vsm(trayChromeTargets);

                    auto find_shape_for_box = [&](const Box& b) -> const RoundlyShapeRect* {
                        const float cx = b.x + b.w * 0.5f;
                        const float cy = b.y + b.h * 0.5f;
                        const RoundlyShapeRect* best = nullptr;
                        float bestDist = 1e30f;
                        for (uint32_t si = 0; si < layoutFrame.shapeCount; ++si) {
                            const auto& s = layoutFrame.shapes[si];
                            const float scx = s.x + s.w * 0.5f;
                            const float scy = s.y + s.h * 0.5f;
                            const float d2 = (cx - scx) * (cx - scx) + (cy - scy) * (cy - scy);
                            if (cx >= s.x - 4.0f && cx <= s.x + s.w + 4.0f &&
                                cy >= s.y - 4.0f && cy <= s.y + s.h + 4.0f) {
                                if (d2 < bestDist) {
                                    bestDist = d2;
                                    best = &s;
                                }
                            }
                        }
                        return best;
                    };

                    for (const auto& me : bgCalcInput.elements) {
                        if (me.kind == TaskbarElementKind::ShowDesktop) {
                            continue;
                        }
                        if (me.chrome.valid()) {
                            if (const auto* sh = find_shape_for_box(me.chrome)) {
                                if (me.chrome.x < sh->x - 1.5f || me.chrome.y < sh->y - 1.5f ||
                                    me.chrome.x + me.chrome.w > sh->x + sh->w + 1.5f ||
                                    me.chrome.y + me.chrome.h > sh->y + sh->h + 1.5f) {
                                    record_viol("ch", static_cast<int>(me.kind), me.chrome, Box{ sh->x, sh->y, sh->w, sh->h });
                                }
                            }
                        }
                        if (me.content.valid()) {
                            if (const auto* sh = find_shape_for_box(me.content)) {
                                if (me.content.x < sh->x - 1.0f || me.content.y < sh->y - 1.0f ||
                                    me.content.x + me.content.w > sh->x + sh->w + 1.0f ||
                                    me.content.y + me.content.h > sh->y + sh->h + 1.0f) {
                                    record_viol("cnt", static_cast<int>(me.kind), me.content, Box{ sh->x, sh->y, sh->w, sh->h });
                                }
                            }
                        }
                    }

                    const float minPipClearPx = roundly::kPipIconClearanceDips * dpiScale;
                    for (const auto& pipTarget : runningIndicatorTargets) {
                        const uint64_t h = pipTarget.handle;
                        const auto& fe = pipTarget.fe;
                        if (!is_effectively_visible(fe)) continue;
                        const Box pb = measure_box_in_ref(fe);
                        if (!pb.valid()) continue;

                        if (const auto* sh = find_shape_for_box(pb)) {
                            const Box sb{ sh->x, sh->y, sh->w, sh->h };
                            if (pb.x < sh->x - 1.0f || pb.y < sh->y - 1.0f ||
                                pb.x + pb.w > sh->x + sh->w + 1.0f ||
                                pb.y + pb.h > sh->y + sh->h + 1.0f) {
                                record_viol("pip", -1, pb, sb);
                            } else if (sh->squircleExp <= 2.01f &&
                                       std::fabs(sh->w - sh->h) <= 2.0f &&
                                       std::fabs(sh->cornerRadius - (std::min)(sh->w, sh->h) * 0.5f) <= 2.0f) {
                                const float cx = sh->x + sh->w * 0.5f;
                                const float cy = sh->y + sh->h * 0.5f;
                                const float rCircle = (std::min)(sh->w, sh->h) * 0.5f + 1.0f;
                                const float corners[4][2] = {
                                    { pb.x, pb.y },
                                    { pb.x + pb.w, pb.y },
                                    { pb.x, pb.y + pb.h },
                                    { pb.x + pb.w, pb.y + pb.h }
                                };
                                for (const auto& c : corners) {
                                    const float dx = c[0] - cx;
                                    const float dy = c[1] - cy;
                                    if (dx * dx + dy * dy > rCircle * rCircle) {
                                        record_viol("pip_circle", -1, pb, sb);
                                        break;
                                    }
                                }
                            }
                        }

                        // Verify 2 DIP icon clearance without badge overlap
                        const MeasuredElement* pipBtnMe = (pipTarget.ownerElemIndex < bgCalcInput.elements.size())
                            ? &bgCalcInput.elements[pipTarget.ownerElemIndex]
                            : nullptr;
                        if (!pipBtnMe && !is_synthetic_handle(h)) {
                            for (uint64_t anc : treeSnap.ancestor_handles(h, false)) {
                                auto itEl = bgElemByHandle.find(anc);
                                if (itEl != bgElemByHandle.end()) {
                                    pipBtnMe = &bgCalcInput.elements[itEl->second];
                                    break;
                                }
                            }
                        }
                        if (!pipBtnMe) {
                            try {
                                wux::DependencyObject cur = wux::Media::VisualTreeHelper::GetParent(fe);
                                for (int depth = 0; cur && depth < 6; ++depth) {
                                    if (const void* cid = com_identity(cur)) {
                                        if (auto itCid = comIdToElemIndex.find(cid); itCid != comIdToElemIndex.end()) {
                                            pipBtnMe = &bgCalcInput.elements[itCid->second];
                                            break;
                                        }
                                    }
                                    cur = wux::Media::VisualTreeHelper::GetParent(cur);
                                }
                            } catch (...) {
                            }
                        }
                        if (pipBtnMe && pipBtnMe->content.valid()) {
                            float clr = minPipClearPx;
                            switch (edge) {
                                case TaskbarEdge::Left:   clr = pipBtnMe->content.x - (pb.x + pb.w); break;
                                case TaskbarEdge::Right:  clr = pb.x - (pipBtnMe->content.x + pipBtnMe->content.w); break;
                                case TaskbarEdge::Top:    clr = pipBtnMe->content.y - (pb.y + pb.h); break;
                                case TaskbarEdge::Bottom: clr = pb.y - (pipBtnMe->content.y + pipBtnMe->content.h); break;
                            }
                            if (clr < minPipClearPx - 1.0f) {
                                record_viol("pip_clr", static_cast<int>(std::lround(clr)), pb, pipBtnMe->content);
                            }
                        }
                    }

                    std::string fitKey =
                        "m=" + std::to_string(static_cast<uint32_t>(mode)) +
                        " n=" + std::to_string(layoutFrame.shapeCount) +
                        " band=" + std::to_string(fitPlan.bandPx) +
                        " ch=" + std::to_string(fitPlan.chromePx) +
                        " cir=" + std::to_string(fitPlan.circlePx) +
                        " mg=" + std::to_string(fitPlan.marginPx) +
                        " viol=" + std::to_string(viol) +
                        " vsm=" + std::to_string(vsmBorderOverride) +
                        " ff=" + std::to_string(settleDec.firstFrameViolation ? 1 : 0);
                    auto itFit = m_lastFitcheckByMonitor.find(monitorKey);
                    if (itFit == m_lastFitcheckByMonitor.end() || itFit->second != fitKey) {
                        m_lastFitcheckByMonitor[monitorKey] = fitKey;
                        std::string line = "[FITCHECK] mon=" + std::to_string(monitorKey) + " " + fitKey;
                        if (!firstViolDiag.empty()) {
                            line += " diag=" + firstViolDiag;
                        }
                        queue_tap_log(line);
                    }
                    }
                } else {
                    m_lastFitcheckByMonitor.erase(monitorKey);
                    m_fitSettleByMonitor.erase(monitorKey);
                }

                // 8. Queue updated RoundlyLayoutFrame per monitorKey if changed
                bool changed = false;
                {
                    std::lock_guard<std::mutex> lock(m_outboundMutex);
                    auto lastIt = m_lastSentLayoutsByMonitor.find(layoutFrame.monitorIndex);
                    if (lastIt == m_lastSentLayoutsByMonitor.end() ||
                        std::memcmp(&lastIt->second, &layoutFrame, sizeof(RoundlyLayoutFrame)) != 0) {
                        bool replaced = false;
                        for (auto& queued : m_pendingLayoutFrames) {
                            if (queued.monitorIndex == layoutFrame.monitorIndex) {
                                queued = layoutFrame;
                                replaced = true;
                                break;
                            }
                        }
                        if (!replaced) {
                            if (m_pendingLayoutFrames.size() >= 16) m_pendingLayoutFrames.pop_front();
                            m_pendingLayoutFrames.push_back(layoutFrame);
                        }
                        m_retryLayoutsByMonitor.erase(layoutFrame.monitorIndex);
                        m_traceMetaByMonitor[layoutFrame.monitorIndex] = TraceMeta{ animTid, static_cast<uint32_t>(treeGen) };
                        changed = true;
                    }
                }
                if (changed) {
                    roundly::transition_trace().record(
                        roundly::TransitionStage::LayoutQueued,
                        monitorKey, static_cast<uint32_t>(treeGen), animTid, tap_qpc_now(),
                        static_cast<float>(layoutFrame.shapeCount), roundly::kTraceFlagLocal);
                    if (m_sendEvent) SetEvent(m_sendEvent);
                }
            }

            if (!m_syntheticObjects.empty()) {
                std::vector<uint64_t> staleSynth;
                {
                    std::lock_guard<std::mutex> lock(m_syntheticMutex);
                    for (const auto& [sh, obj] : m_syntheticObjects) {
                        (void)obj;
                        if (seenSyntheticThisPass.find(sh) == seenSyntheticThisPass.end()) {
                            staleSynth.push_back(sh);
                        }
                    }
                }
                for (uint64_t sh : staleSynth) {
                    if (!rollback_synthetic_handle(sh)) continue;
                    m_pipOriginByHandle.erase(sh);
                    m_loggedPipOverlapHandles.erase(sh);
                }
            }

            // 7. SystemTray.NotificationAreaOverflow flyout styling
            apply_overflow_styling(cfg, animEnabled);
        } catch (...) {
        }
    }

    void apply_element_corner_radius(
        const std::vector<std::pair<uint64_t, wux::FrameworkElement>>& elements,
        const ElementStyleParams& style) noexcept {
        try {
            const auto shape = static_cast<ElementShapeKind>(style.shape);
            for (const auto& [h, fe] : elements) {
                const double minDim = std::min(fe.ActualWidth(), fe.ActualHeight());
                double radius = style.cornerRadius;
                if (shape == ElementShapeKind::Circle || shape == ElementShapeKind::Capsule) {
                    radius = minDim > 0.0 ? minDim * 0.5 : style.cornerRadius;
                } else if (shape == ElementShapeKind::Square) {
                    radius = 0.0;
                }
                wux::CornerRadius cr{ radius, radius, radius, radius };
                if (fe.try_as<wux::Controls::Border>()) {
                    m_rollback.set_property(h, kPropBorderCornerRadius, PropertyValue::from(winrt::box_value(cr)));
                } else if (fe.try_as<wux::Controls::Control>()) {
                    m_rollback.set_property(h, kPropControlCornerRadius, PropertyValue::from(winrt::box_value(cr)));
                }
            }
        } catch (...) {
        }
    }

    void apply_overflow_styling(const RoundlyConfigSnapshot&, bool) noexcept {
        // Overflow background replacement & custom visual attachment remain permanently disabled
        // for Windows 11 system flyout safety; unwind ONLY previously tracked journal entries if present.
        try {
            for (const auto& [h, fe] : get_all_elements(TaskbarNodeRole::OverflowBackgroundBorder)) {
                (void)fe;
                cleanup_persistent_tree_for_handle(h);
                if (m_rollback.has_element(h)) {
                    m_rollback.rollback_element(h);
                }
            }
        } catch (...) {
        }
    }

    // =========================================================================
    // Inbound Overlapped Named Pipe Server on kTapPipeName (0% CPU idle)
    // =========================================================================
    void inbound_server_main() noexcept {
        try {
            CurrentUserSecurityAttributes secAttrs;
            if (!secAttrs.init()) return;

            HANDLE ovEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!ovEvent) return;

            std::wstring tapPipeName;
            {
                std::lock_guard<std::mutex> lock(m_comMutex);
                tapPipeName = m_tapPipeName.empty() ? std::wstring(roundly::kTapPipeName) : m_tapPipeName;
            }

            auto make_pipe = [&]() -> HANDLE {
                return CreateNamedPipeW(
                    tapPipeName.c_str(),
                    PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                    PIPE_UNLIMITED_INSTANCES,
                    65536,
                    65536,
                    0,
                    &secAttrs.sa);
            };

            HANDLE pipe = make_pipe();
            if (pipe == INVALID_HANDLE_VALUE) {
                CloseHandle(ovEvent);
                return;
            }

            while (!m_stopping.load(std::memory_order_acquire)) {
                if (pipe == INVALID_HANDLE_VALUE) {
                    pipe = make_pipe();
                    if (pipe == INVALID_HANDLE_VALUE) {
                        if (WaitForSingleObject(m_stopEvent, 200) == WAIT_OBJECT_0) break;
                        continue;
                    }
                }

                ResetEvent(ovEvent);
                OVERLAPPED ov{};
                ov.hEvent = ovEvent;
                BOOL connected = ConnectNamedPipe(pipe, &ov);
                if (!connected) {
                    DWORD err = GetLastError();
                    if (err == ERROR_PIPE_CONNECTED) {
                        connected = TRUE;
                    } else if (err == ERROR_IO_PENDING) {
                        HANDLE waits[2] = { m_stopEvent, ovEvent };
                        DWORD wres = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                        if (wres == WAIT_OBJECT_0) {
                            CancelIoEx(pipe, &ov);
                            DWORD dummy = 0;
                            GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                            break;
                        }
                        DWORD dummy = 0;
                        connected = GetOverlappedResult(pipe, &ov, &dummy, FALSE);
                    }
                }

                if (connected) {
                    // Pre-create next listening instance before handling/closing current one
                    HANDLE nextPipe = make_pipe();
                    DWORD clientPid = 0;
                    const bool clientOk = ipc_verify_client_same_user_and_session(pipe, &clientPid);
                    RoundlyIpcHeader hdr{};
                    std::vector<uint8_t> payload;
                    const ULONGLONG recvDeadline = GetTickCount64() + 3000ull;
                    if (clientOk && ov_recv_msg(pipe, hdr, payload, m_stopEvent, ovEvent, recvDeadline)) {
                        handle_ipc_message(pipe, hdr, payload, ovEvent, clientPid);
                    } else if (!clientOk) {
                        ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ovEvent, GetTickCount64() + 500ull);
                    }
                    ipc_flush_pipe_bounded(pipe, m_stopEvent, kIpcFlushTimeoutMs);
                    DisconnectNamedPipe(pipe);
                    CloseHandle(pipe);
                    pipe = nextPipe;
                } else {
                    CloseHandle(pipe);
                    pipe = INVALID_HANDLE_VALUE;
                }
            }

            if (pipe != INVALID_HANDLE_VALUE) {
                CloseHandle(pipe);
            }
            CloseHandle(ovEvent);
        } catch (...) {
        }
    }

    // =========================================================================
    // Outbound Event-Driven Client Thread to kDaemonPipeName (0% CPU idle)
    // =========================================================================
    enum class TapSendOutcome {
        Ack,
        Rejected,
        TransportError
    };

    TapSendOutcome send_one_daemon_request(const std::wstring& pipeName, RoundlyIpcMsgType type, const void* payload, uint32_t payloadSize, std::vector<uint8_t>* outError = nullptr, std::vector<uint8_t>* outPayload = nullptr) noexcept {
        DWORD expectedDaemonPid = 0;
        {
            std::lock_guard<std::mutex> lock(m_daemonMutex);
            expectedDaemonPid = m_daemonPid;
        }
        if (expectedDaemonPid == 0) {
            return TapSendOutcome::TransportError;
        }
        const ULONGLONG deadline = GetTickCount64() + 300ull;
        HANDLE pipe = INVALID_HANDLE_VALUE;
        while (true) {
            if (m_stopping.load(std::memory_order_acquire)) return TapSendOutcome::TransportError;
            if (m_stopEvent && WaitForSingleObject(m_stopEvent, 0) == WAIT_OBJECT_0) {
                return TapSendOutcome::TransportError;
            }
            pipe = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (pipe != INVALID_HANDLE_VALUE) break;
            const DWORD err = GetLastError();
            if (err != ERROR_PIPE_BUSY) return TapSendOutcome::TransportError;
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) return TapSendOutcome::TransportError;
            DWORD rem = static_cast<DWORD>(deadline - now);
            if (rem > 100u) rem = 100u;
            WaitNamedPipeW(pipeName.c_str(), rem);
        }
        DWORD serverPid = 0;
        if (!ipc_get_named_pipe_server_pid(pipe, serverPid) ||
            serverPid != expectedDaemonPid ||
            !ipc_process_same_user_and_session(serverPid)) {
            CloseHandle(pipe);
            return TapSendOutcome::TransportError;
        }
        HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ioEvent) {
            CloseHandle(pipe);
            return TapSendOutcome::TransportError;
        }
        RoundlyIpcHeader respHdr{};
        std::vector<uint8_t> respPayload;
        const bool sent = ipc_send_message_overlapped(pipe, type, payload, payloadSize, ioEvent, deadline, m_stopEvent);
        const bool received = sent && ipc_recv_message_overlapped(pipe, respHdr, respPayload, ioEvent, deadline, m_stopEvent);
        CloseHandle(ioEvent);
        CloseHandle(pipe);
        if (!received) {
            return TapSendOutcome::TransportError;
        }
        if (respHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack)) {
            if (outPayload) *outPayload = respPayload;
            return TapSendOutcome::Ack;
        }
        if (respHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error)) {
            if (outError) *outError = respPayload;
            return TapSendOutcome::Rejected;
        }
        return TapSendOutcome::Rejected;
    }

    void outbound_client_main() noexcept {
        try {
            HANDLE waitHandles[2] = { m_stopEvent, m_sendEvent };
            while (!m_stopping.load(std::memory_order_acquire)) {
                std::wstring pipeName;
                {
                    std::lock_guard<std::mutex> lock(m_comMutex);
                    pipeName = m_daemonPipeName;
                }
                DWORD daemonPid = 0;
                {
                    std::lock_guard<std::mutex> lock(m_daemonMutex);
                    daemonPid = m_daemonPid;
                }

                bool negotiateCaps = false;
                {
                    std::lock_guard<std::mutex> lock(m_outboundMutex);
                    if (m_needMotionCaps) {
                        if (daemonPid == 0) {
                            // Daemon PID not known yet; keep request pending without per-frame retries.
                        } else if (m_motionChannel.begin_negotiation()) {
                            negotiateCaps = true;
                            m_needMotionCaps = false;
                        } else {
                            m_needMotionCaps = false;
                        }
                    }
                }
                if (negotiateCaps) {
                    std::vector<uint8_t> capsPayload;
                    const TapSendOutcome outcome = send_one_daemon_request(
                        pipeName, RoundlyIpcMsgType::MotionCaps, nullptr, 0, nullptr, &capsPayload);
                    RoundlyMotionCapsPayload caps{};
                    bool validCaps = false;
                    if (outcome == TapSendOutcome::Ack && capsPayload.size() == sizeof(caps)) {
                        std::memcpy(&caps, capsPayload.data(), sizeof(caps));
                        validCaps = is_valid_motion_caps_payload(caps);
                    }
                    bool failed = false;
                    {
                        std::lock_guard<std::mutex> lock(m_outboundMutex);
                        m_motionChannel.on_caps_response(
                            outcome != TapSendOutcome::TransportError, validCaps, caps);
                        failed = !m_motionChannel.enabled();
                        m_motionPlanResync.store(true, std::memory_order_release);
                        if (failed) {
                            m_pendingMotionPlans.clear();
                            m_pendingSurfaceStates.clear();
                            m_pointerMailbox.reset();
                            m_pointerMonitors.clear();
                        }
                    }
                    if (failed) {
                        clear_local_motion_state();
                    }
                }

                bool sendHb = false;
                std::vector<RoundlyLayoutFrame> toSendLayouts;
                std::vector<RoundlyMonitorAppearancePayload> toSendApplied;
                std::optional<RoundlyRoleHealthPayload> toSendHealth;
                std::vector<std::string> logChunks;
                std::vector<PendingMotionPlan> toSendPlans;
                std::vector<RoundlySurfaceStatePayload> toSendSurfaceStates;
                std::vector<RoundlyMotionPointerPayload> toSendPointers;
                DWORD waitTimeoutMs = INFINITE;
                {
                    std::lock_guard<std::mutex> lock(m_outboundMutex);
                    const ULONGLONG now = GetTickCount64();
                    if (!m_retryLayoutsByMonitor.empty() || !m_retryAppliedsByMonitor.empty()) {
                        if (now >= m_outboundRetryAfterTick) {
                            for (const auto& [mon, frame] : m_retryLayoutsByMonitor) {
                                bool hasPending = false;
                                for (const auto& queued : m_pendingLayoutFrames) {
                                    if (queued.monitorIndex == mon) {
                                        hasPending = true;
                                        break;
                                    }
                                }
                                if (!hasPending) m_pendingLayoutFrames.push_back(frame);
                            }
                            m_retryLayoutsByMonitor.clear();
                            for (const auto& [mon, ap] : m_retryAppliedsByMonitor) {
                                bool hasPending = false;
                                for (const auto& queued : m_pendingAppliedAppearances) {
                                    if (queued.analysis.monitorKey == mon) {
                                        hasPending = true;
                                        break;
                                    }
                                }
                                if (!hasPending) m_pendingAppliedAppearances.push_back(ap);
                            }
                            m_retryAppliedsByMonitor.clear();
                        } else {
                            const ULONGLONG remaining = m_outboundRetryAfterTick - now;
                            waitTimeoutMs = (remaining > 250ull) ? 250u : static_cast<DWORD>(remaining);
                            if (waitTimeoutMs < 10u) waitTimeoutMs = 10u;
                        }
                    }
                    if (m_sendHeartbeat) {
                        sendHb = true;
                        m_sendHeartbeat = false;
                    }
                    while (!m_pendingLayoutFrames.empty()) {
                        toSendLayouts.push_back(m_pendingLayoutFrames.front());
                        m_pendingLayoutFrames.pop_front();
                    }
                    while (!m_pendingAppliedAppearances.empty()) {
                        toSendApplied.push_back(m_pendingAppliedAppearances.front());
                        m_pendingAppliedAppearances.pop_front();
                    }
                    if (m_hasPendingRoleHealth) {
                        toSendHealth = m_pendingRoleHealth;
                        m_hasPendingRoleHealth = false;
                    }
                    if (m_motionChannel.can_send_plan()) {
                        for (auto& [mon, plan] : m_pendingMotionPlans) {
                            (void)mon;
                            toSendPlans.push_back(std::move(plan));
                        }
                    }
                    m_pendingMotionPlans.clear();
                    if (m_motionChannel.can_send_surface()) {
                        for (const auto& [mon, st] : m_pendingSurfaceStates) {
                            (void)mon;
                            toSendSurfaceStates.push_back(st);
                        }
                    }
                    m_pendingSurfaceStates.clear();
                    if (m_motionChannel.can_send_pointer()) {
                        for (auto it = m_pointerMonitors.begin(); it != m_pointerMonitors.end();) {
                            RoundlyMotionPointerPayload ptr{};
                            if (m_pointerMailbox.take_latest(*it, ptr)) {
                                toSendPointers.push_back(ptr);
                            }
                            if (!m_pointerMailbox.has_pending(*it)) {
                                it = m_pointerMonitors.erase(it);
                            } else {
                                ++it;
                            }
                        }
                    } else {
                        m_pointerMailbox.reset();
                        m_pointerMonitors.clear();
                    }
                    if (!m_logQueue.empty()) {
                        std::string cur;
                        for (const auto& entry : m_logQueue) {
                            if (!cur.empty() && cur.size() + 1 + entry.size() > 16384u) {
                                logChunks.push_back(std::move(cur));
                                cur.clear();
                            }
                            if (!cur.empty()) cur.push_back('\n');
                            cur += entry;
                        }
                        if (!cur.empty()) {
                            logChunks.push_back(std::move(cur));
                        }
                        m_logQueue.clear();
                    }
                }

                if (!sendHb && toSendLayouts.empty() && toSendApplied.empty() && !toSendHealth.has_value() &&
                    logChunks.empty() && toSendPlans.empty() && toSendSurfaceStates.empty() && toSendPointers.empty()) {
                    DWORD wr = WaitForMultipleObjects(2, waitHandles, FALSE, waitTimeoutMs);
                    if (wr == WAIT_OBJECT_0) break;
                    continue;
                }

                if (sendHb) {
                    uint32_t pid = GetCurrentProcessId();
                    send_one_daemon_request(pipeName, RoundlyIpcMsgType::TapHeartbeat, &pid, sizeof(pid));
                }
                if (toSendHealth.has_value()) {
                    send_one_daemon_request(pipeName, RoundlyIpcMsgType::RoleHealth, &(*toSendHealth), sizeof(RoundlyRoleHealthPayload));
                }
                for (const auto& ap : toSendApplied) {
                    const auto outcome = send_one_daemon_request(pipeName, RoundlyIpcMsgType::SetMonitorAppearance, &ap, sizeof(RoundlyMonitorAppearancePayload));
                    if (outcome == TapSendOutcome::TransportError) {
                        std::lock_guard<std::mutex> lock(m_outboundMutex);
                        m_retryAppliedsByMonitor[ap.analysis.monitorKey] = ap;
                        m_outboundRetryAfterTick = GetTickCount64() + 250ull;
                    }
                }
                for (const auto& frame : toSendLayouts) {
                    const auto outcome = send_one_daemon_request(pipeName, RoundlyIpcMsgType::LayoutUpdate, &frame, sizeof(RoundlyLayoutFrame));
                    if (outcome == TapSendOutcome::Ack) {
                        TraceMeta tm{};
                        bool hasMeta = false;
                        {
                            std::lock_guard<std::mutex> lock(m_outboundMutex);
                            m_lastSentLayoutsByMonitor[frame.monitorIndex] = frame;
                            auto mit = m_traceMetaByMonitor.find(frame.monitorIndex);
                            if (mit != m_traceMetaByMonitor.end()) {
                                tm = mit->second;
                                hasMeta = true;
                            }
                        }
                        if (hasMeta) {
                            roundly::transition_trace().record(
                                roundly::TransitionStage::LayoutSent,
                                frame.monitorIndex, tm.generation, tm.transitionId, tap_qpc_now(),
                                static_cast<float>(frame.shapeCount), roundly::kTraceFlagLocal);
                        }
                    } else if (outcome == TapSendOutcome::TransportError) {
                        std::lock_guard<std::mutex> lock(m_outboundMutex);
                        m_retryLayoutsByMonitor[frame.monitorIndex] = frame;
                        m_outboundRetryAfterTick = GetTickCount64() + 250ull;
                    }
                }

                bool motionFailed = false;
                for (const auto& plan : toSendPlans) {
                    if (motionFailed) break;
                    const auto outcome = send_one_daemon_request(
                        pipeName,
                        RoundlyIpcMsgType::MotionPlan,
                        plan.bytes.data(),
                        static_cast<uint32_t>(plan.bytes.size()));
                    if (outcome != TapSendOutcome::Ack) {
                        motionFailed = true;
                        break;
                    }
                    if (motion_surface_enabled()) {
                        RoundlySurfaceStatePayload prepare{};
                        prepare.monitorKey = plan.header.monitorKey;
                        prepare.epoch = plan.header.epoch;
                        prepare.generation = plan.header.generation;
                        prepare.state = static_cast<uint32_t>(SurfaceStateKind::Prepare);
                        prepare.transitionId = plan.header.transitionId;
                        const auto prepOutcome = send_one_daemon_request(
                            pipeName, RoundlyIpcMsgType::SurfaceState, &prepare, sizeof(prepare));
                        if (prepOutcome != TapSendOutcome::Ack) {
                            motionFailed = true;
                            break;
                        }
                    }
                }
                for (const auto& st : toSendSurfaceStates) {
                    if (motionFailed) break;
                    const auto outcome = send_one_daemon_request(
                        pipeName, RoundlyIpcMsgType::SurfaceState, &st, sizeof(st));
                    if (outcome == TapSendOutcome::TransportError) {
                        motionFailed = true;
                        break;
                    }
                    // Rejected Released for an already-finished transition is benign; other states are not.
                    if (outcome != TapSendOutcome::Ack &&
                        st.state != static_cast<uint32_t>(SurfaceStateKind::Released)) {
                        motionFailed = true;
                        break;
                    }
                }
                for (const auto& ptr : toSendPointers) {
                    if (motionFailed) break;
                    const auto outcome = send_one_daemon_request(
                        pipeName, RoundlyIpcMsgType::MotionPointer, &ptr, sizeof(ptr));
                    if (outcome != TapSendOutcome::Ack) {
                        motionFailed = true;
                        break;
                    }
                }
                if (motionFailed) {
                    {
                        std::lock_guard<std::mutex> lock(m_outboundMutex);
                        m_motionChannel.on_send_failure();
                        m_motionPlanResync.store(true, std::memory_order_release);
                        m_pendingMotionPlans.clear();
                        m_pendingSurfaceStates.clear();
                        m_pointerMailbox.reset();
                        m_pointerMonitors.clear();
                    }
                    clear_local_motion_state();
                }

                for (const auto& logBatch : logChunks) {
                    if (!logBatch.empty() && logBatch.size() <= kMaxLogBatchPayloadBytes) {
                        send_one_daemon_request(
                            pipeName,
                            RoundlyIpcMsgType::LogBatch,
                            logBatch.data(),
                            static_cast<uint32_t>(logBatch.size()));
                    }
                }
            }
        } catch (...) {
        }
    }

    bool is_authorized_daemon_pid(DWORD clientPid) noexcept {
        DWORD expectedDaemon = 0;
        {
            std::lock_guard<std::mutex> lock(m_daemonMutex);
            expectedDaemon = m_daemonPid;
        }
        return expectedDaemon != 0 && clientPid != 0 && clientPid == expectedDaemon;
    }

    bool is_authorized_detach_client(DWORD clientPid) noexcept {
        DWORD expectedDaemon = 0;
        {
            std::lock_guard<std::mutex> lock(m_daemonMutex);
            expectedDaemon = m_daemonPid;
        }
        return ipc_detach_client_allowed(clientPid, expectedDaemon);
    }

    void handle_ipc_message(HANDLE pipe, const RoundlyIpcHeader& hdr, const std::vector<uint8_t>& payload, HANDLE ioEvent, DWORD clientPid) noexcept {
        try {
            const auto msgType = static_cast<RoundlyIpcMsgType>(hdr.type);
            switch (msgType) {
                case RoundlyIpcMsgType::MotionCaps: {
                    bool ok = is_authorized_daemon_pid(clientPid);
                    if (ok && !payload.empty()) {
                        if (payload.size() == sizeof(RoundlyMotionCapsPayload)) {
                            RoundlyMotionCapsPayload peerCaps{};
                            std::memcpy(&peerCaps, payload.data(), sizeof(peerCaps));
                            ok = is_valid_motion_caps_payload(peerCaps);
                        } else {
                            ok = false;
                        }
                    }
                    if (ok) {
                        RoundlyMotionCapsPayload caps{};
                        caps.version = kMotionCapsVersion;
                        caps.flags = kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface;
                        ov_send_msg(pipe, RoundlyIpcMsgType::Ack, &caps, sizeof(caps), m_stopEvent, ioEvent);
                    } else {
                        ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                    }
                    break;
                }

                case RoundlyIpcMsgType::SurfaceState: {
                    bool ok = false;
                    bool releaseAfterFailed = false;
                    RoundlySurfaceStatePayload releasedAfterFailed{};
                    if (is_authorized_daemon_pid(clientPid) &&
                        payload.size() == sizeof(RoundlySurfaceStatePayload)) {
                        RoundlySurfaceStatePayload st{};
                        std::memcpy(&st, payload.data(), sizeof(st));
                        if (is_valid_surface_state(st)) {
                            const auto kind = static_cast<SurfaceStateKind>(st.state);
                            ok = true;
                            if (kind == SurfaceStateKind::Ready) {
                                bool acceptedReady = false;
                                {
                                    std::lock_guard<std::mutex> lock(m_motionMutex);
                                    const uint64_t lastTid = m_motionPlanState.last_transition_for(st.monitorKey);
                                    if (lastTid == 0ull || lastTid == st.transitionId) {
                                        auto& sw = m_sourceSwitchByMonitor[st.monitorKey];
                                        if (sw.transitionId != st.transitionId ||
                                            sw.phase == SourceSwitchPhase::Idle ||
                                            sw.phase == SourceSwitchPhase::Failed) {
                                            source_switch_begin(sw, st.monitorKey, st.epoch, st.generation,
                                                st.transitionId, tap_qpc_now());
                                        }
                                        if (source_switch_on_ready(sw, st.epoch, st.generation,
                                                st.transitionId, true, tap_qpc_now())) {
                                            RoundlySurfaceStatePayload ready = st;
                                            m_readySurfaceByMonitor[st.monitorKey] = ready;
                                            acceptedReady = true;
                                        }
                                    }
                                }
                                roundly::transition_trace().record(
                                    roundly::TransitionStage::SurfaceReady,
                                    st.monitorKey, st.generation, st.transitionId, tap_qpc_now(),
                                    acceptedReady ? 1.0f : 0.0f, roundly::kTraceFlagLocal);
                            } else if (kind == SurfaceStateKind::Failed) {
                                {
                                    std::lock_guard<std::mutex> lock(m_motionMutex);
                                    auto sit = m_sourceSwitchByMonitor.find(st.monitorKey);
                                    if (sit != m_sourceSwitchByMonitor.end()) {
                                        source_switch_on_failed(sit->second, st.transitionId);
                                    }
                                    auto rit = m_readySurfaceByMonitor.find(st.monitorKey);
                                    if (rit != m_readySurfaceByMonitor.end() &&
                                        rit->second.transitionId == st.transitionId) {
                                        releasedAfterFailed = rit->second;
                                        releasedAfterFailed.state = static_cast<uint32_t>(SurfaceStateKind::Released);
                                        m_readySurfaceByMonitor.erase(rit);
                                        releaseAfterFailed = true;
                                    }
                                    m_motionSamplers.erase(st.monitorKey);
                                }
                            } else if (kind == SurfaceStateKind::Released) {
                                std::lock_guard<std::mutex> lock(m_motionMutex);
                                auto rit = m_readySurfaceByMonitor.find(st.monitorKey);
                                if (rit != m_readySurfaceByMonitor.end() &&
                                    rit->second.transitionId == st.transitionId) {
                                    m_readySurfaceByMonitor.erase(rit);
                                }
                                auto sit = m_sourceSwitchByMonitor.find(st.monitorKey);
                                if (sit != m_sourceSwitchByMonitor.end() &&
                                    sit->second.transitionId == st.transitionId) {
                                    m_sourceSwitchByMonitor.erase(sit);
                                }
                                auto smp = m_motionSamplers.find(st.monitorKey);
                                if (smp != m_motionSamplers.end()) {
                                    smp->second.clear();
                                }
                            }
                        }
                    }
                    ov_send_msg(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error,
                        nullptr, 0, m_stopEvent, ioEvent);
                    if (releaseAfterFailed) {
                        queue_surface_state(releasedAfterFailed);
                    }
                    break;
                }

                case RoundlyIpcMsgType::Ping:
                    ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                    break;

                case RoundlyIpcMsgType::Hello: {
                    // FIX-LIVE-2: a restarted daemon (new roundlyd.exe PID) reattaches to a live TAP
                    // via Hello. Rebind the authorized daemon PID and watcher only for a same-user
                    // roundlyd.exe process; the visual tree/session stays intact.
                    if (ipc_hello_can_rebind_daemon(clientPid)) {
                        DWORD currentDaemonPid = 0;
                        {
                            std::lock_guard<std::mutex> lock(m_daemonMutex);
                            currentDaemonPid = m_daemonPid;
                        }
                        if (currentDaemonPid != clientPid) {
                            start_daemon_watcher(clientPid);
                            queue_tap_log("Hello reattached daemon pid=" + std::to_string(clientPid));
                        }
                    }
                    RoundlyTapHelloPayload hello{};
                    hello.protocolVersion = kProtocolVersion;
                    hello.tapPid = GetCurrentProcessId();
                    strncpy_s(hello.tapVersion, sizeof(hello.tapVersion), ROUNDLY_VERSION_STR, _TRUNCATE);
                    ov_send_msg(pipe, RoundlyIpcMsgType::Hello, &hello, sizeof(hello), m_stopEvent, ioEvent);
                    break;
                }

                case RoundlyIpcMsgType::Detach: {
                    if (!is_authorized_detach_client(clientPid)) {
                        ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                        break;
                    }
                    {
                        std::lock_guard<std::mutex> lock(m_configMutex);
                        m_config.enabled = 0;
                    }
                    clear_daemon_watcher();
                    auto uiDone = std::shared_ptr<void>(
                        CreateEventW(nullptr, TRUE, FALSE, nullptr),
                        [](HANDLE h) noexcept { if (h) CloseHandle(h); });
                    const bool queued = dispatch_to_ui([this, uiDone]() {
                        perform_ui_teardown_on_current_thread();
                        winrt::com_ptr<IVisualTreeService3> localVts;
                        {
                            std::lock_guard<std::mutex> lock(m_comMutex);
                            localVts = std::move(m_vts);
                            m_vts = nullptr;
                            m_diag = nullptr;
                            m_site = nullptr;
                        }
                        if (localVts && !m_unadvised.exchange(true, std::memory_order_acq_rel)) {
                            localVts->UnadviseVisualTreeChange(this);
                        }
                        if (uiDone) SetEvent(uiDone.get());
                    }, true);
                    if (queued && uiDone && m_stopEvent) {
                        const HANDLE waits[2] = { uiDone.get(), m_stopEvent };
                        const DWORD wr = WaitForMultipleObjects(2, waits, FALSE, 5000);
                        if (wr == WAIT_OBJECT_0 + 1) {
                            ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                            break;
                        }
                        if (wr != WAIT_OBJECT_0) {
                            ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                            break;
                        }
                    } else if (!queued || !uiDone) {
                        ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                        break;
                    }
                    ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                    {
                        std::lock_guard<std::mutex> tlock(m_timerMutex);
                        m_stopping.store(true, std::memory_order_release);
                    }
                    if (m_stopEvent) SetEvent(m_stopEvent);
                    if (m_sendEvent) SetEvent(m_sendEvent);
                    break;
                }

                case RoundlyIpcMsgType::SetConfig:
                    if (is_authorized_daemon_pid(clientPid) &&
                        payload.size() == sizeof(RoundlyConfigSnapshot)) {
                        RoundlyConfigSnapshot incoming{};
                        std::memcpy(&incoming, payload.data(), sizeof(incoming));
                        if (incoming.protocolVersion == kProtocolVersion) {
                            migrate_config_snapshot(incoming);
                            if (validate_config_snapshot(incoming)) {
                                {
                                    std::lock_guard<std::mutex> lock(m_configMutex);
                                    m_config = incoming;
                                    ++m_configRevision;
                                }
                                dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                                ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                                return;
                            }
                        }
                    }
                    ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                    break;

                case RoundlyIpcMsgType::ApplyPreset:
                    if (is_authorized_daemon_pid(clientPid) && payload.size() == sizeof(uint32_t)) {
                        uint32_t idx = 0;
                        std::memcpy(&idx, payload.data(), sizeof(idx));
                        if (is_valid_apply_preset_code(idx)) {
                            const uint32_t schema = preset_schema(idx);
                            const DecodedMaterialCode dm = decode_material_code(idx);
                            {
                                std::lock_guard<std::mutex> lock(m_configMutex);
                                LayoutMode targetMode = LayoutMode::Islands;
                                if (schema >= kPresetSchemaV4) {
                                    if (m_config.protocolVersion == kProtocolVersion && m_config.enabled != 0u) {
                                        targetMode = static_cast<LayoutMode>(m_config.baseLayout.mode);
                                    }
                                } else {
                                    targetMode = legacy_preset_default_layout(idx);
                                }
                                m_config = make_material_config(dm.materialId, targetMode, dm.variant, dm.compactPref, dm.adaptiveWallpaperColor);
                                ++m_configRevision;
                            }
                            {
                                std::lock_guard<std::mutex> alock(m_appearanceMutex);
                                m_appearanceCache.clear_payloads_keep_watermarks();
                            }
                            dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                            ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                            return;
                        }
                    }
                    ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                    break;

                case RoundlyIpcMsgType::SetMonitorAppearance:
                    if (payload.size() == sizeof(RoundlyMonitorAppearancePayload)) {
                        RoundlyMonitorAppearancePayload incoming{};
                        std::memcpy(&incoming, payload.data(), sizeof(incoming));

                        const bool callerAuthorized = is_authorized_daemon_pid(clientPid);

                        if (callerAuthorized &&
                            is_valid_monitor_appearance_payload(incoming) &&
                            incoming.phase == static_cast<uint32_t>(AppearancePhase::ApplyTap) &&
                            incoming.daemonEpoch != 0ull &&
                            incoming.serial != 0ull) {
                            bool accepted = false;
                            {
                                std::lock_guard<std::mutex> alock(m_appearanceMutex);
                                accepted = (m_appearanceCache.offer(incoming) !=
                                            TapAppearanceEpochCache::OfferResult::Rejected);
                            }
                            if (accepted) {
                                dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                                ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                                return;
                            }
                        }
                    }
                    ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                    break;

                case RoundlyIpcMsgType::ResetTaskbar:
                    if (!is_authorized_daemon_pid(clientPid)) {
                        ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                        break;
                    }
                    {
                        std::lock_guard<std::mutex> lock(m_configMutex);
                        m_config.enabled = 0;
                        ++m_configRevision;
                    }
                    dispatch_to_ui([this]() { apply_reset_on_ui_thread(); });
                    ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                    break;

                case RoundlyIpcMsgType::TransferSurfaceHandle:
                    if (is_authorized_daemon_pid(clientPid) &&
                        payload.size() == sizeof(RoundlySurfaceTransferPayload)) {
                        RoundlySurfaceTransferPayload stp{};
                        std::memcpy(&stp, payload.data(), sizeof(stp));
                        HANDLE candidate = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(stp.surfaceHandleValue));
                        const bool sizeOk = stp.surfaceHandleValue != 0 &&
                            stp.reserved == GetCurrentProcessId() &&
                            (stp.widthPx == 0 || stp.widthPx <= kMaxLayoutDimensionPx) &&
                            (stp.heightPx == 0 || stp.heightPx <= kMaxLayoutDimensionPx);
                        bool alreadyAccepted = false;
                        bool samePending = false;
                        if (sizeOk) {
                            std::lock_guard<std::mutex> lock(m_surfaceMutex);
                            auto pendingIt = m_pendingSurfacesByMonitor.find(stp.monitorIndex);
                            if (pendingIt != m_pendingSurfacesByMonitor.end() && pendingIt->second == candidate) {
                                samePending = true;
                            } else {
                                auto acceptedIt = m_lastAcceptedSurfaceHandleByMonitor.find(stp.monitorIndex);
                                if (acceptedIt != m_lastAcceptedSurfaceHandleByMonitor.end() &&
                                    acceptedIt->second == stp.surfaceHandleValue) {
                                    alreadyAccepted = true;
                                }
                            }
                        }
                        DWORD handleFlags = 0;
                        const bool handleValid = samePending || alreadyAccepted ||
                            (sizeOk && GetHandleInformation(candidate, &handleFlags) != FALSE);
                        if (sizeOk && handleValid) {
                            if (samePending || alreadyAccepted) {
                                ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                                return;
                            }
                            {
                                std::lock_guard<std::mutex> lock(m_surfaceMutex);
                                auto it = m_pendingSurfacesByMonitor.find(stp.monitorIndex);
                                if (it != m_pendingSurfacesByMonitor.end() && it->second) {
                                    CloseHandle(it->second);
                                }
                                m_pendingSurfacesByMonitor.insert_or_assign(stp.monitorIndex, candidate);
                                m_lastAcceptedSurfaceHandleByMonitor[stp.monitorIndex] = stp.surfaceHandleValue;
                            }
                            dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                            ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                            return;
                        }
                    }
                    ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                    break;

                case RoundlyIpcMsgType::TransferSurfaceCancel:
                    if (is_authorized_daemon_pid(clientPid) &&
                        payload.size() == sizeof(RoundlySurfaceTransferPayload)) {
                        RoundlySurfaceTransferPayload stp{};
                        std::memcpy(&stp, payload.data(), sizeof(stp));
                        bool ownedAndReleased = false;
                        bool matchedPending = false;
                        {
                            std::lock_guard<std::mutex> lock(m_surfaceMutex);
                            auto it = m_pendingSurfacesByMonitor.find(stp.monitorIndex);
                            if (it != m_pendingSurfacesByMonitor.end() &&
                                reinterpret_cast<uint64_t>(it->second) == stp.surfaceHandleValue) {
                                if (it->second) CloseHandle(it->second);
                                m_pendingSurfacesByMonitor.erase(it);
                                m_lastAcceptedSurfaceHandleByMonitor.erase(stp.monitorIndex);
                                matchedPending = true;
                                ownedAndReleased = true;
                            } else {
                                auto acceptedIt = m_lastAcceptedSurfaceHandleByMonitor.find(stp.monitorIndex);
                                if (acceptedIt != m_lastAcceptedSurfaceHandleByMonitor.end() &&
                                    acceptedIt->second == stp.surfaceHandleValue) {
                                    m_lastAcceptedSurfaceHandleByMonitor.erase(acceptedIt);
                                    ownedAndReleased = true;
                                }
                            }
                        }
                        if (matchedPending || ownedAndReleased) {
                            ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                        } else {
                            ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                        }
                        break;
                    }
                    ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                    break;

                case RoundlyIpcMsgType::SetSelectorProfile:
                    if (is_authorized_daemon_pid(clientPid) &&
                        payload.size() == sizeof(RoundlySelectorProfile)) {
                        RoundlySelectorProfile incoming{};
                        std::memcpy(&incoming, payload.data(), sizeof(incoming));
                        if (is_valid_selector_profile_payload(incoming)) {
                            bool signalHealth = false;
                            RoundlyRoleHealthPayload newHealth{};
                            {
                                std::lock_guard<std::mutex> lock(m_treeMutex);
                                m_selectorProfile = incoming;
                                std::unordered_set<uint64_t> departed;
                                for (const auto& [h, oldRole] : m_handleRole) {
                                    (void)oldRole;
                                    departed.insert(h);
                                }
                                m_roleHandles.clear();
                                m_handleRole.clear();
                                for (const auto& [h, nodeInfo] : m_treeIndex.nodes()) {
                                    TaskbarNodeRole r = SelectorEngine::classify_node_with_profile(nodeInfo, m_treeIndex, m_selectorProfile);
                                    if (r != TaskbarNodeRole::Unknown) {
                                        departed.erase(h);
                                        m_roleHandles[r].insert(h);
                                        m_handleRole[h] = r;
                                    }
                                }
                                m_profileDepartedHandles.swap(departed);
                                signalHealth = queue_role_health_if_changed_locked(newHealth, true);
                            }
                            if (signalHealth && m_sendEvent) {
                                SetEvent(m_sendEvent);
                            }
                            m_loggedObserveHold.store(false, std::memory_order_release);
                            m_needResyncLiveObjects.store(true, std::memory_order_release);
                            queue_tap_log(std::string("Applied selector profile ") + ipc_fixed_string(incoming.profileId) +
                                " (rules=" + std::to_string(incoming.ruleCount) +
                                ", observe=" + std::to_string(newHealth.observationOnly) +
                                ", allowStyle=" + std::to_string(newHealth.stylingAllowed) + ")");
                            dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                            ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                            return;
                        }
                    }
                    ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                    break;

                default:
                    ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                    break;
            }
        } catch (...) {
        }
    }

    std::atomic<long> m_refCount{ 1 };
    std::atomic<bool> m_stopping{ false };
    std::atomic<bool> m_shutdownDone{ false };
    std::atomic<bool> m_unadvised{ false };
    std::atomic<bool> m_finalReleaseQueued{ false };
    std::atomic<DWORD> m_uiThreadId{ 0 };

    std::mutex m_comMutex;
    winrt::com_ptr<IUnknown> m_site;
    winrt::com_ptr<IXamlDiagnostics> m_diag;
    winrt::com_ptr<IVisualTreeService3> m_vts;
    winrt::Windows::UI::Core::CoreDispatcher m_coreDisp{ nullptr };
    winrt::Windows::System::DispatcherQueue m_dq{ nullptr };
    std::wstring m_daemonPipeName = roundly::kDaemonPipeName;
    std::wstring m_tapPipeName = roundly::kTapPipeName;

    std::mutex m_subclassMutex;
    std::unordered_set<HWND> m_subclassedHwnds;

    std::mutex m_timerMutex;
    PTP_TIMER m_timer = nullptr;
    std::atomic<DWORD> m_timerThreadId{ 0 };

    struct PipOriginEntry {
        int originPx = 0;
        int nativeThickPx = 0;
        double nativeMainDips = -1.0;
        double appliedMainDips = -1.0;
        TaskbarEdge edge = TaskbarEdge::Bottom;
        uint32_t dpi = 96;
        const void* parentComId = nullptr;
        wux::Thickness nativeMargin{};
    };
    uint32_t m_configRevision = 1;

    std::mutex m_treeMutex;
    XamlTreeIndex m_treeIndex;
    std::unordered_map<uint64_t, HWND> m_rootToHwnd;
    RoundlySelectorProfile m_selectorProfile = SelectorEngine::make_builtin_default_profile();
    std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>> m_roleHandles;
    std::unordered_map<uint64_t, TaskbarNodeRole> m_handleRole;
    std::unordered_map<uint64_t, PipOriginEntry> m_pipOriginByHandle;
    std::unordered_set<uint64_t> m_loggedPipOverlapHandles;
    std::unordered_set<uint64_t> m_loggedUnconfirmedRoots;
    std::unordered_map<uint64_t, wux::DependencyObject> m_liveObjects;
    std::unordered_map<uint64_t, wux::DependencyObject> m_syntheticObjects;
    std::mutex m_syntheticMutex;
    std::unordered_set<uint64_t> m_profileDepartedHandles;
    uint64_t m_treeGeneration = 1;
    std::atomic<bool> m_loggedObserveHold{ false };
    std::atomic<bool> m_loggedVisualDump{ false };
    std::atomic<bool> m_loggedT1Caps{ false };
    std::atomic<bool> m_loggedRgnGuard{ false };
    std::atomic<bool> m_needResyncLiveObjects{ false };
    std::atomic<bool> m_needRefreshWallpaperBrush{ false };

    std::mutex m_appearanceMutex;
    TapAppearanceEpochCache m_appearanceCache;

    XamlPropertyRollbackBackend m_xamlBackend;
    PropertyRollbackJournal m_rollback;
    HwndRgnDeduplicator m_rgnDedup;
    CompactDockController m_compactController;

    // Stream A (anim-sync): per-root/HWND/instance/generation geometry store,
    // reveal lifecycle trackers, and local transition trace state. UI-thread only
    // except m_traceMetaByMonitor (guarded by m_outboundMutex).
    anim_sync::GeometryStore m_animGeometry;
    std::unordered_map<uint64_t, anim_sync::RevealTracker> m_animRevealByToken;
    struct AnimTransitionKey {
        uint32_t rev = 0;
        uint32_t mode = 0;
        uint32_t dpi = 0;
        uint64_t treeGen = 0;
    };
    std::unordered_map<uint32_t, AnimTransitionKey> m_animTransitionKeyByMonitor;
    std::unordered_map<uint32_t, uint64_t> m_animTransitionIdByMonitor;
    struct TraceMeta {
        uint64_t transitionId = 0;
        uint32_t generation = 0;
    };
    std::unordered_map<uint32_t, TraceMeta> m_traceMetaByMonitor;

    uint64_t ensure_anim_transition_id(
        uint32_t monitorKey, uint32_t configRev, uint32_t mode, uint64_t treeGen, uint32_t dpi) noexcept {
        try {
            const AnimTransitionKey key{ configRev, mode, dpi, treeGen };
            auto it = m_animTransitionKeyByMonitor.find(monitorKey);
            const bool changed = (it == m_animTransitionKeyByMonitor.end()) ||
                it->second.rev != key.rev || it->second.mode != key.mode ||
                it->second.dpi != key.dpi || it->second.treeGen != key.treeGen;
            if (changed) {
                m_animTransitionKeyByMonitor[monitorKey] = key;
                m_animTransitionIdByMonitor[monitorKey] = next_anim_transition_id();
            }
            return m_animTransitionIdByMonitor[monitorKey];
        } catch (...) {
            return 0;
        }
    }

    void flush_transition_trace_log() noexcept {
        try {
            const std::string tail = roundly::transition_trace().format_tail(64);
            size_t pos = 0;
            while (pos < tail.size()) {
                const size_t nl = tail.find('\n', pos);
                const size_t end = (nl == std::string::npos) ? tail.size() : nl;
                if (end > pos) {
                    queue_tap_log(tail.substr(pos, end - pos));
                }
                if (nl == std::string::npos) break;
                pos = nl + 1;
            }
        } catch (...) {
        }
    }

    void reset_anim_sync_state() noexcept {
        try {
            m_animGeometry.invalidate_all();
            m_animRevealByToken.clear();
            m_animTransitionKeyByMonitor.clear();
            m_animTransitionIdByMonitor.clear();
            {
                std::lock_guard<std::mutex> olock(m_outboundMutex);
                m_traceMetaByMonitor.clear();
            }
        } catch (...) {
        }
    }

    struct PersistentTreeSlot {
        PersistentGlassVisualTree tree;
        bool childVisualAttached = false;
        bool isHovered = false;
        bool usingFallbackPointer = false;
        bool hoverEligible = false;
        bool lastAnimEnabled = true;
        float lastSpecular = 0.0f;
        uint32_t monitorKey = 0;
        float dpiScale = 1.0f;
        uint64_t hoverHostHandle = 0;
        wuc::CompositionPropertySet pointerPropSet{ nullptr };
        winrt::weak_ref<wux::UIElement> hoverHost;
        winrt::event_token enteredToken{};
        winrt::event_token exitedToken{};
        winrt::event_token canceledToken{};
        winrt::event_token movedToken{};
        winrt::event_token pressedToken{};
        winrt::event_token releasedToken{};
        winrt::event_token captureLostToken{};

        void detach_hover_events() noexcept {
            try {
                if (auto el = hoverHost.get()) {
                    if (enteredToken.value != 0) el.PointerEntered(enteredToken);
                    if (exitedToken.value != 0) el.PointerExited(exitedToken);
                    if (canceledToken.value != 0) el.PointerCanceled(canceledToken);
                    if (movedToken.value != 0) el.PointerMoved(movedToken);
                    if (pressedToken.value != 0) el.PointerPressed(pressedToken);
                    if (releasedToken.value != 0) el.PointerReleased(releasedToken);
                    if (captureLostToken.value != 0) el.PointerCaptureLost(captureLostToken);
                }
            } catch (...) {
            }
            enteredToken = {};
            exitedToken = {};
            canceledToken = {};
            movedToken = {};
            pressedToken = {};
            releasedToken = {};
            captureLostToken = {};
            hoverHost = nullptr;
            pointerPropSet = nullptr;
            usingFallbackPointer = false;
        }
    };
    std::unordered_map<uint64_t, PersistentTreeSlot> m_persistentTrees;

    std::mutex m_configMutex;
    RoundlyConfigSnapshot m_config{};

    std::mutex m_surfaceMutex;
    std::unordered_map<uint32_t, HANDLE> m_pendingSurfacesByMonitor;
    std::unordered_map<uint32_t, wuc::ICompositionSurface> m_boundSurfacesByMonitor;
    std::unordered_map<uint32_t, uint64_t> m_lastAcceptedSurfaceHandleByMonitor;

    std::mutex m_outboundMutex;
    bool m_sendHeartbeat = false;
    std::deque<RoundlyLayoutFrame> m_pendingLayoutFrames;
    std::deque<RoundlyMonitorAppearancePayload> m_pendingAppliedAppearances;
    struct SentAppliedKey {
        uint64_t daemonEpoch = 0;
        uint64_t serial = 0;
        uint32_t tier = 0;
        uint32_t flags = 0;
        uint32_t reason = 0;
    };
    std::unordered_map<uint32_t, SentAppliedKey> m_lastQueuedAppliedByMonitor;
    std::unordered_map<uint32_t, RoundlyLayoutFrame> m_lastSentLayoutsByMonitor;
    std::unordered_map<uint32_t, RoundlyLayoutFrame> m_retryLayoutsByMonitor;
    std::unordered_map<uint32_t, RoundlyMonitorAppearancePayload> m_retryAppliedsByMonitor;
    ULONGLONG m_outboundRetryAfterTick = 0;
    std::unordered_map<uint32_t, FitSettleState> m_fitSettleByMonitor;
    std::unordered_map<uint32_t, std::string> m_lastFitcheckByMonitor;
    std::unordered_map<uint32_t, std::string> m_lastStateLogByMonitor;
    RoundlyRoleHealthPayload m_pendingRoleHealth{};
    bool m_hasPendingRoleHealth = false;
    bool m_hasReportedRoleHealth = false;
    uint32_t m_lastReportedRoleMask = 0;
    uint32_t m_lastReportedObservationOnly = 0;
    uint32_t m_lastReportedStylingAllowed = 0;
    char m_lastReportedProfileId[32]{};
    std::deque<std::string> m_logQueue;

    // v1.2 D motion channel (TAP -> daemon). Plan state/samplers are UI-thread owned;
    // outbound queues are guarded by m_outboundMutex, shared sampler/source state by m_motionMutex.
    std::mutex m_motionMutex;
    TapMotionPlanState m_motionPlanState{ 1u };
    std::unordered_map<uint32_t, MotionSampler> m_motionSamplers;
    std::unordered_map<uint32_t, SourceSwitchState> m_sourceSwitchByMonitor;
    std::unordered_map<uint32_t, RoundlySurfaceStatePayload> m_readySurfaceByMonitor;
    std::unordered_map<uint32_t, uint64_t> m_lastMotionSigByMonitor;
    TapMotionChannel m_motionChannel;
    bool m_needMotionCaps = false;
    std::atomic<bool> m_motionPlanResync{ false };
    struct PendingMotionPlan {
        RoundlyMotionPlanHeader header{};
        std::vector<uint8_t> bytes;
    };
    std::unordered_map<uint32_t, PendingMotionPlan> m_pendingMotionPlans;
    std::unordered_map<uint32_t, RoundlySurfaceStatePayload> m_pendingSurfaceStates;
    MotionPointerMailbox m_pointerMailbox;
    std::unordered_set<uint32_t> m_pointerMonitors;

    std::mutex m_daemonMutex;
    DWORD m_daemonPid = 0;
    HANDLE m_daemonHandle = nullptr;
    HANDLE m_daemonWait = nullptr;

    HANDLE m_stopEvent = nullptr;
    HANDLE m_sendEvent = nullptr;
    std::thread m_inboundServerThread;
    std::thread m_outboundThread;
};

class RoundlyTapClassFactory final : public IClassFactory {
public:
    RoundlyTapClassFactory() { g_dllRefCount.fetch_add(1, std::memory_order_relaxed); }
    ~RoundlyTapClassFactory() { g_dllRefCount.fetch_sub(1, std::memory_order_relaxed); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() noexcept override {
        return static_cast<ULONG>(m_refCount.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() noexcept override {
        long count = m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (count == 0) {
            delete this;
            return 0;
        }
        return static_cast<ULONG>(count);
    }

    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppv) noexcept override {
        if (pUnkOuter) return CLASS_E_NOAGGREGATION;
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        try {
            auto* obj = new RoundlyTapSite();
            HRESULT hr = obj->QueryInterface(riid, ppv);
            obj->Release();
            return hr;
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL fLock) noexcept override {
        if (fLock) g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
        else g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
        return S_OK;
    }

private:
    std::atomic<long> m_refCount{ 1 };
};

} // namespace

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hInst);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (rclsid != roundly::tap::CLSID_RoundlyTap) {
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    try {
        auto* factory = new RoundlyTapClassFactory();
        HRESULT hr = factory->QueryInterface(riid, ppv);
        factory->Release();
        return hr;
    } catch (...) {
        return E_OUTOFMEMORY;
    }
}

STDAPI DllCanUnloadNow() {
    return (g_dllRefCount.load(std::memory_order_acquire) == 0) ? S_OK : S_FALSE;
}

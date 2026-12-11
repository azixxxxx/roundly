#include <Unknwn.h>
#include <Windows.h>
#include <CommCtrl.h>
#include <shellapi.h>
#include <olectl.h>
#include <ocidl.h>
#include <xamlom.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.Xaml.Media.h>

#include <windows.ui.composition.interop.h>

#include "roundly_ipc.h"
#include "roundly_presets.h"
#include "roundly_types.h"

#include "property_rollback.h"
#include "rgn_calculator.h"
#include "selector_engine.h"
#include "squircle_geometry.h"
#include "tap_clsid.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>

#ifndef ROUNDLY_VERSION_STR
#define ROUNDLY_VERSION_STR "1.0.0.0"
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

bool ov_wait_io(HANDLE h, OVERLAPPED& ov, HANDLE stopEvent, DWORD& outBytes, DWORD timeoutMs = INFINITE) noexcept {
    HANDLE waits[2] = { stopEvent, ov.hEvent };
    DWORD res = WaitForMultipleObjects(2, waits, FALSE, timeoutMs);
    if (res == WAIT_OBJECT_0 + 1) {
        return GetOverlappedResult(h, &ov, &outBytes, FALSE) != FALSE;
    }
    CancelIoEx(h, &ov);
    DWORD dummy = 0;
    GetOverlappedResult(h, &ov, &dummy, TRUE);
    outBytes = 0;
    return false;
}

bool ov_read_exact(HANDLE h, void* dst, uint32_t bytes, HANDLE stopEvent, HANDLE ioEvent) noexcept {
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
            if (!ov_wait_io(h, ov, stopEvent, rd, 5000)) return false;
        }
        if (rd == 0) return false;
        total += rd;
    }
    return true;
}

bool ov_write_exact(HANDLE h, const void* src, uint32_t bytes, HANDLE stopEvent, HANDLE ioEvent) noexcept {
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
            if (!ov_wait_io(h, ov, stopEvent, wr, 5000)) return false;
        }
        if (wr == 0) return false;
        total += wr;
    }
    return true;
}

bool ov_recv_msg(HANDLE h, RoundlyIpcHeader& hdr, std::vector<uint8_t>& payload, HANDLE stopEvent, HANDLE ioEvent) noexcept {
    if (!ov_read_exact(h, &hdr, sizeof(hdr), stopEvent, ioEvent)) return false;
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
    if (hdr.payloadSize > 0 && !ov_read_exact(h, payload.data(), hdr.payloadSize, stopEvent, ioEvent)) {
        return false;
    }
    return true;
}

bool ov_send_msg(HANDLE h, RoundlyIpcMsgType type, const void* payload, uint32_t payloadSize, HANDLE stopEvent, HANDLE ioEvent) noexcept {
    if (payloadSize > kMaxIpcPayloadBytes) return false;
    if (payloadSize > 0 && !payload) return false;
    RoundlyIpcHeader hdr{ kIpcMagic, kProtocolVersion, static_cast<uint32_t>(type), payloadSize };
    if (!ov_write_exact(h, &hdr, sizeof(hdr), stopEvent, ioEvent)) return false;
    if (payloadSize > 0 && !ov_write_exact(h, payload, payloadSize, stopEvent, ioEvent)) return false;
    return true;
}

const std::wstring kPropOpacity             = L"UIElement.Opacity";
const std::wstring kPropWidth               = L"FrameworkElement.Width";
const std::wstring kPropHeight              = L"FrameworkElement.Height";
const std::wstring kPropBorderCornerRadius  = L"Border.CornerRadius";
const std::wstring kPropControlCornerRadius = L"Control.CornerRadius";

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
        m_config = make_preset_config(0);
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

            DWORD parsedDaemonPid = 0;
            {
                std::lock_guard<std::mutex> lock(m_comMutex);
                m_site.copy_from(pUnkSite);
                pUnkSite->QueryInterface(IID_PPV_ARGS(m_diag.put()));
                pUnkSite->QueryInterface(IID_PPV_ARGS(m_vts.put()));

                m_daemonPipeName = roundly::kDaemonPipeName;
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

            if (m_stopEvent) ResetEvent(m_stopEvent);
            m_shutdownDone.store(false, std::memory_order_release);
            m_unadvised.store(false, std::memory_order_release);
            {
                std::lock_guard<std::mutex> tlock(m_timerMutex);
                m_stopping.store(false, std::memory_order_release);
            }
            {
                std::lock_guard<std::mutex> olock(m_outboundMutex);
                m_sendHeartbeat = true;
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
            if (m_stopping.load(std::memory_order_acquire)) {
                return S_OK;
            }

            if (mutationType == Add) {
                XamlNodeInfo info{};
                info.handle = static_cast<uint64_t>(element.Handle);
                info.parentHandle = static_cast<uint64_t>(relation.Parent);
                if (element.Type) info.type.assign(element.Type, SysStringLen(element.Type));
                if (element.Name) info.name.assign(element.Name, SysStringLen(element.Name));

                winrt::com_ptr<IInspectable> inspAbi;
                wux::DependencyObject depObj{ nullptr };
                if (m_diag && SUCCEEDED(m_diag->GetIInspectableFromHandle(element.Handle, inspAbi.put())) && inspAbi) {
                    try {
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
                bool signalHealth = false;
                {
                    std::lock_guard<std::mutex> lock(m_treeMutex);
                    m_treeIndex.upsert(info);
                    role = SelectorEngine::classify_node_with_profile(info, m_treeIndex, m_selectorProfile);
                    if (role != TaskbarNodeRole::Unknown) {
                        m_roleHandles[role].insert(info.handle);
                        m_handleRole[info.handle] = role;
                    }
                    RoundlyRoleHealthPayload dummyHealth{};
                    signalHealth = queue_role_health_if_changed_locked(dummyHealth, false);
                }
                if (signalHealth && m_sendEvent) {
                    SetEvent(m_sendEvent);
                }

                if (depObj && role != TaskbarNodeRole::Unknown) {
                    m_xamlBackend.register_element(info.handle, depObj);
                    std::lock_guard<std::mutex> lock(m_treeMutex);
                    m_liveObjects.insert_or_assign(info.handle, depObj);
                }

                if (role != TaskbarNodeRole::Unknown) {
                    schedule_layout_refresh(35);
                }
            } else if (mutationType == Remove) {
                const uint64_t h = static_cast<uint64_t>(element.Handle);
                m_rollback.forget_element(h);
                m_xamlBackend.unregister_element(h);

                bool wasTracked = false;
                bool signalHealth = false;
                {
                    std::lock_guard<std::mutex> lock(m_treeMutex);
                    m_treeIndex.remove(h);
                    m_liveObjects.erase(h);
                    auto it = m_handleRole.find(h);
                    if (it != m_handleRole.end()) {
                        wasTracked = true;
                        auto rit = m_roleHandles.find(it->second);
                        if (rit != m_roleHandles.end()) {
                            rit->second.erase(h);
                        }
                        m_handleRole.erase(it);
                    }
                    RoundlyRoleHealthPayload dummyHealth{};
                    signalHealth = queue_role_health_if_changed_locked(dummyHealth, false);
                }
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
            m_xamlBackend.register_property(kPropBorderCornerRadius, wux::Controls::Border::CornerRadiusProperty());
            m_xamlBackend.register_property(kPropControlCornerRadius, wux::Controls::Control::CornerRadiusProperty());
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
                    SetWindowRgn(hwnd, nullptr, TRUE);
                }
            }
        } catch (...) {
        }
    }

    void restore_all_window_rgns() noexcept {
        try {
            std::vector<HWND> hwnds;
            {
                std::lock_guard<std::mutex> lock(m_subclassMutex);
                hwnds.assign(m_subclassedHwnds.begin(), m_subclassedHwnds.end());
            }
            for (HWND hwnd : hwnds) {
                if (IsWindow(hwnd)) {
                    SetWindowRgn(hwnd, nullptr, TRUE);
                }
            }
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
    void dispatch_to_ui(Fn&& fn, bool allowWhenStopping = false) noexcept {
        try {
            if (!allowWhenStopping && m_stopping.load(std::memory_order_acquire)) return;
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
                    return;
                } catch (...) {
                }
            } else if (dq) {
                try {
                    dq.TryEnqueue(std::move(wrapped));
                    return;
                } catch (...) {
                }
            }
        } catch (...) {
        }
    }

    void close_external_surface_handle() noexcept {
        std::lock_guard<std::mutex> lock(m_surfaceMutex);
        if (m_pendingSurfaceHandle) {
            CloseHandle(m_pendingSurfaceHandle);
            m_pendingSurfaceHandle = nullptr;
        }
        m_boundExternalSurface = nullptr;
    }

    void perform_ui_teardown_on_current_thread() noexcept {
        remove_all_subclasses_and_restore_rgn();
        m_rollback.rollback_all();
        m_xamlBackend.clear_elements();
        close_external_surface_handle();
    }

    void queue_tap_log(const std::string& line) noexcept {
        try {
            {
                std::lock_guard<std::mutex> lock(m_outboundMutex);
                if (m_logQueue.size() >= 64) {
                    m_logQueue.pop_front();
                }
                m_logQueue.push_back(line);
            }
            if (m_sendEvent) SetEvent(m_sendEvent);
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
        if (!hProc) return;

        HANDLE hWait = nullptr;
        if (!RegisterWaitForSingleObject(
                &hWait,
                hProc,
                &RoundlyTapSite::daemon_exit_wait_cb,
                this,
                INFINITE,
                WT_EXECUTEONLYONCE)) {
            CloseHandle(hProc);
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
                HANDLE doneEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                dispatch_to_ui([this, doneEvt]() {
                    perform_ui_teardown_on_current_thread();
                    if (doneEvt) SetEvent(doneEvt);
                }, true);
                if (doneEvt) {
                    WaitForSingleObject(doneEvt, 500);
                    CloseHandle(doneEvt);
                }
            }

            {
                std::lock_guard<std::mutex> lock(m_treeMutex);
                m_treeIndex.clear();
                m_roleHandles.clear();
                m_handleRole.clear();
                m_liveObjects.clear();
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

    void bind_pending_external_surface(const wuc::Compositor& compositor) noexcept {
        try {
            HANDLE hToBind = nullptr;
            {
                std::lock_guard<std::mutex> lock(m_surfaceMutex);
                if (!m_pendingSurfaceHandle) return;
                hToBind = m_pendingSurfaceHandle;
                m_pendingSurfaceHandle = nullptr;
            }
            if (!hToBind) return;

            auto interop = compositor.try_as<ABI::Windows::UI::Composition::ICompositorInterop>();
            if (interop) {
                wuc::ICompositionSurface surf{ nullptr };
                HRESULT hr = interop->CreateCompositionSurfaceForHandle(
                    hToBind,
                    reinterpret_cast<ABI::Windows::UI::Composition::ICompositionSurface**>(winrt::put_abi(surf)));
                if (SUCCEEDED(hr) && surf) {
                    std::lock_guard<std::mutex> lock(m_surfaceMutex);
                    m_boundExternalSurface = surf;
                }
            }
            CloseHandle(hToBind);
        } catch (...) {
        }
    }

    void apply_reset_on_ui_thread() noexcept {
        try {
            m_rollback.rollback_all();
            restore_all_window_rgns();
        } catch (...) {
        }
    }

    void apply_current_config_on_ui_thread() noexcept {
        try {
            if (m_stopping.load(std::memory_order_acquire)) return;

            RoundlyConfigSnapshot cfg{};
            {
                std::lock_guard<std::mutex> lock(m_configMutex);
                cfg = m_config;
            }

            if (cfg.enabled == 0) {
                apply_reset_on_ui_thread();
                return;
            }

            RoundlyRoleHealthPayload health{};
            {
                std::lock_guard<std::mutex> lock(m_treeMutex);
                health = SelectorEngine::compute_role_health(m_roleHandles, m_treeIndex.size(), m_selectorProfile);
            }
            if (health.observationOnly != 0 && health.stylingAllowed == 0) {
                apply_reset_on_ui_thread();
                if (!m_loggedObserveHold.exchange(true, std::memory_order_acq_rel)) {
                    queue_tap_log(std::string("Observation mode holding style on profile ") +
                        health.profileId + " (foundMask=" + std::to_string(health.foundRoleMask) +
                        ", criticalMask=" + std::to_string(health.criticalRoleMask) + ")");
                }
                return;
            }
            m_loggedObserveHold.store(false, std::memory_order_release);

            // Pick primary taskbar window
            HWND primaryHwnd = nullptr;
            {
                std::lock_guard<std::mutex> lock(m_subclassMutex);
                for (HWND h : m_subclassedHwnds) {
                    wchar_t cls[64]{};
                    if (IsWindow(h) && GetClassNameW(h, cls, 64) > 0 && wcscmp(cls, L"Shell_TrayWnd") == 0) {
                        primaryHwnd = h;
                        break;
                    }
                }
                if (!primaryHwnd && !m_subclassedHwnds.empty()) {
                    primaryHwnd = *m_subclassedHwnds.begin();
                }
            }

            const TaskbarEdge edge = detect_taskbar_edge(primaryHwnd);
            const bool vertical = RgnCalculator::is_vertical_edge(edge);
            const UINT dpi = primaryHwnd ? GetDpiForWindow(primaryHwnd) : 96u;
            const float dpiScale = static_cast<float>(dpi > 0 ? dpi : 96u) / 96.0f;

            uint64_t frameHandle = 0;
            auto taskbarFrame = get_first_element(TaskbarNodeRole::TaskbarFrame, &frameHandle);
            if (!taskbarFrame) return;

            // 1. Apply TaskbarSizeMode (Compact / Standard / Spacious / Custom)
            const auto sizeMode = static_cast<TaskbarSizeMode>(cfg.baseLayout.sizeMode);
            const float targetThicknessDips = RgnCalculator::compute_taskbar_thickness_dips(sizeMode, cfg.baseLayout.customThicknessPx);
            const std::wstring& thicknessProp = vertical ? kPropWidth : kPropHeight;
            if (sizeMode != TaskbarSizeMode::Standard) {
                m_rollback.set_property(frameHandle, thicknessProp, PropertyValue::from(winrt::box_value(static_cast<double>(targetThicknessDips))));
            } else if (m_rollback.has_property(frameHandle, thicknessProp)) {
                m_rollback.rollback_element(frameHandle);
            }

            // 2. Suppress native solid/stroke fills via Opacity property (never deleting elements!)
            const auto mode = static_cast<LayoutMode>(cfg.baseLayout.mode);
            const bool suppressNativeChrome = (mode != LayoutMode::Docked) ||
                (static_cast<MaterialKind>(cfg.baseMaterial.material) != MaterialKind::Solid);
            auto hide_or_restore_role = [&](TaskbarNodeRole role, bool hide) {
                for (const auto& [h, fe] : get_all_elements(role)) {
                    (void)fe;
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

            // 3. Measure live XAML elements in physical pixels relative to TaskbarFrame
            RECT winRc{};
            uint32_t winW = static_cast<uint32_t>(std::lround(taskbarFrame.ActualWidth() * dpiScale));
            uint32_t winH = static_cast<uint32_t>(std::lround(taskbarFrame.ActualHeight() * dpiScale));
            if (primaryHwnd && GetWindowRect(primaryHwnd, &winRc)) {
                winW = static_cast<uint32_t>(std::max<LONG>(0, winRc.right - winRc.left));
                winH = static_cast<uint32_t>(std::max<LONG>(0, winRc.bottom - winRc.top));
            }

            LayoutCalcInput calcInput{};
            calcInput.monitorIndex = 0;
            calcInput.edge = edge;
            calcInput.dpi = dpi > 0 ? dpi : 96u;
            calcInput.widthPx = winW;
            calcInput.heightPx = winH;
            calcInput.autoHideActive = detect_auto_hide_active();
            calcInput.layout = cfg.baseLayout;

            POINT pt{};
            if (primaryHwnd && GetCursorPos(&pt)) {
                ScreenToClient(primaryHwnd, &pt);
                calcInput.cursorX = static_cast<float>(pt.x);
                calcInput.cursorY = static_cast<float>(pt.y);
            }

            auto append_measured = [&](TaskbarNodeRole role, TaskbarElementKind kind) {
                for (const auto& [h, fe] : get_all_elements(role)) {
                    (void)h;
                    try {
                        if (fe.Visibility() != wux::Visibility::Visible) continue;
                        const double aw = fe.ActualWidth();
                        const double ah = fe.ActualHeight();
                        if (aw <= 0.0 || ah <= 0.0) continue;
                        auto xform = fe.TransformToVisual(taskbarFrame);
                        wf::Point origin = xform.TransformPoint(wf::Point{ 0.0f, 0.0f });
                        MeasuredElement me{};
                        me.kind = kind;
                        me.x = origin.X * dpiScale;
                        me.y = origin.Y * dpiScale;
                        me.w = static_cast<float>(aw) * dpiScale;
                        me.h = static_cast<float>(ah) * dpiScale;
                        me.visible = true;
                        calcInput.elements.push_back(me);
                    } catch (...) {
                    }
                }
            };

            append_measured(TaskbarNodeRole::WidgetsButton, TaskbarElementKind::Widgets);
            append_measured(TaskbarNodeRole::StartButton, TaskbarElementKind::StartButton);
            append_measured(TaskbarNodeRole::SearchOrSystemButton, TaskbarElementKind::SearchOrSystem);
            append_measured(TaskbarNodeRole::AppButton, TaskbarElementKind::AppButton);
            append_measured(TaskbarNodeRole::TrayChevronButton, TaskbarElementKind::TrayArea);
            append_measured(TaskbarNodeRole::ControlCenterButton, TaskbarElementKind::TrayArea);
            append_measured(TaskbarNodeRole::NotificationCenterButton, TaskbarElementKind::NotificationArea);

            // If ControlCenter/NotificationCenter weren't found individually, fall back to whole SystemTrayFrame
            bool hasTrayMeasured = false;
            for (const auto& e : calcInput.elements) {
                if (e.kind == TaskbarElementKind::TrayArea || e.kind == TaskbarElementKind::NotificationArea) {
                    hasTrayMeasured = true;
                    break;
                }
            }
            if (!hasTrayMeasured) {
                append_measured(TaskbarNodeRole::SystemTrayFrame, TaskbarElementKind::TrayArea);
            }

            const RoundlyLayoutFrame layoutFrame = RgnCalculator::compute_layout_frame(calcInput);

            // 4. Apply HRGN click-through region to Shell_TrayWnd
            if (primaryHwnd && IsWindow(primaryHwnd)) {
                RgnResult rgn = RgnCalculator::compute_window_rgn(calcInput, layoutFrame);
                if (rgn.useCustomRgn && rgn.hrgn) {
                    HRGN owned = rgn.release_hrgn();
                    if (!SetWindowRgn(primaryHwnd, owned, TRUE)) {
                        DeleteObject(owned);
                    }
                } else {
                    SetWindowRgn(primaryHwnd, nullptr, TRUE);
                }
            }

            // 5. Attach Composition backdrop visual under Taskbar.TaskbarBackground#BackgroundControl
            uint64_t bgHandle = 0;
            auto bgControl = get_first_element(TaskbarNodeRole::BackgroundControl, &bgHandle);
            if (bgControl) {
                auto elemVis = wux::Hosting::ElementCompositionPreview::GetElementVisual(bgControl);
                auto compositor = elemVis.Compositor();
                bind_pending_external_surface(compositor);

                const float widthDips = static_cast<float>(winW) / dpiScale;
                const float heightDips = static_cast<float>(winH) / dpiScale;

                wuc::ICompositionSurface extSurface{ nullptr };
                {
                    std::lock_guard<std::mutex> lock(m_surfaceMutex);
                    extSurface = m_boundExternalSurface;
                }

                const auto prefTier = static_cast<RenderTier>(cfg.baseMaterial.preferredTier);
                const bool useExternalSurface = extSurface &&
                    (prefTier == RenderTier::Auto || prefTier == RenderTier::T2_BakedExact || prefTier == RenderTier::T3_LiveExact);

                if (useExternalSurface) {
                    // T2 / T3 out-of-process DComp surface path
                    auto surfBrush = compositor.CreateSurfaceBrush(extSurface);
                    surfBrush.Stretch(wuc::CompositionStretch::Fill);
                    auto sprite = compositor.CreateSpriteVisual();
                    sprite.Size(wfn::float2{ widthDips, heightDips });
                    sprite.Brush(surfBrush);
                    m_rollback.set_child_visual(bgHandle, std::any(wuc::Visual(sprite)));
                } else {
                    // T0 / T1 Composition Live path:
                    // NEVER pass HostBackdropBrush into CompositionMaskBrush.Source (0x80070057)!
                    // Use CompositionGeometricClip with SquircleGeometrySource instead.
                    auto rootVis = compositor.CreateContainerVisual();
                    rootVis.Size(wfn::float2{ widthDips, heightDips });

                    std::vector<SquircleRect> clipRects;
                    clipRects.reserve(layoutFrame.shapeCount);
                    for (uint32_t i = 0; i < layoutFrame.shapeCount; ++i) {
                        const auto& s = layoutFrame.shapes[i];
                        clipRects.push_back(SquircleRect{
                            s.x / dpiScale,
                            s.y / dpiScale,
                            s.w / dpiScale,
                            s.h / dpiScale,
                            s.cornerRadius / dpiScale,
                            s.squircleExp
                        });
                    }

                    if (!clipRects.empty() && mode != LayoutMode::Docked) {
                        if (auto geoClip = create_squircle_geometric_clip(compositor, clipRects)) {
                            rootVis.Clip(geoClip);
                        }
                    }

                    const auto matKind = static_cast<MaterialKind>(cfg.baseMaterial.material);
                    if (matKind != MaterialKind::Clear) {
                        if (matKind != MaterialKind::Solid) {
                            auto backdropSprite = compositor.CreateSpriteVisual();
                            backdropSprite.Size(wfn::float2{ widthDips, heightDips });
                            backdropSprite.Brush(compositor.CreateHostBackdropBrush());
                            rootVis.Children().InsertAtTop(backdropSprite);
                        }

                        if (cfg.baseMaterial.tintOpacity > 0.001f || matKind == MaterialKind::Solid) {
                            auto tintSprite = compositor.CreateSpriteVisual();
                            tintSprite.Size(wfn::float2{ widthDips, heightDips });
                            const float alpha = (matKind == MaterialKind::Solid && cfg.baseMaterial.tintOpacity <= 0.0f)
                                ? 1.0f : cfg.baseMaterial.tintOpacity;
                            winrt::Windows::UI::Color tintCol{
                                float_to_byte(alpha),
                                float_to_byte(cfg.baseMaterial.tintR),
                                float_to_byte(cfg.baseMaterial.tintG),
                                float_to_byte(cfg.baseMaterial.tintB)
                            };
                            tintSprite.Brush(compositor.CreateColorBrush(tintCol));
                            rootVis.Children().InsertAtTop(tintSprite);
                        }
                    }

                    m_rollback.set_child_visual(bgHandle, std::any(wuc::Visual(rootVis)));
                }
            }

            // 6. Per-element CornerRadius styling
            apply_element_corner_radius(TaskbarNodeRole::AppButtonBackground, cfg.baseLayout.appButtons);
            apply_element_corner_radius(TaskbarNodeRole::StartButton, cfg.baseLayout.startButton);
            apply_element_corner_radius(TaskbarNodeRole::ControlCenterButton, cfg.baseLayout.trayArea);
            apply_element_corner_radius(TaskbarNodeRole::NotificationCenterButton, cfg.baseLayout.notificationArea);

            // 7. SystemTray.NotificationAreaOverflow flyout styling
            apply_overflow_styling(cfg);

            // 8. Queue updated RoundlyLayoutFrame for IPC delivery to daemon only if changed
            bool changed = false;
            {
                std::lock_guard<std::mutex> lock(m_outboundMutex);
                if (!m_hasLastSentLayout ||
                    std::memcmp(&m_lastSentLayoutFrame, &layoutFrame, sizeof(RoundlyLayoutFrame)) != 0) {
                    m_pendingLayoutFrame = layoutFrame;
                    m_hasPendingLayoutFrame = true;
                    changed = true;
                }
            }
            if (changed && m_sendEvent) SetEvent(m_sendEvent);
        } catch (...) {
        }
    }

    void apply_element_corner_radius(TaskbarNodeRole role, const ElementStyleParams& style) noexcept {
        try {
            const auto shape = static_cast<ElementShapeKind>(style.shape);
            for (const auto& [h, fe] : get_all_elements(role)) {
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

    void apply_overflow_styling(const RoundlyConfigSnapshot& cfg) noexcept {
        try {
            for (const auto& [h, fe] : get_all_elements(TaskbarNodeRole::OverflowBackgroundBorder)) {
                if (cfg.baseLayout.styleTrayOverflow == 0) {
                    m_rollback.rollback_element(h);
                    continue;
                }

                const float radius = std::max(cfg.baseLayout.trayArea.cornerRadius, cfg.baseLayout.capsuleCornerRadius);
                wux::CornerRadius cr{ radius, radius, radius, radius };
                m_rollback.set_property(h, kPropBorderCornerRadius, PropertyValue::from(winrt::box_value(cr)));

                const float w = static_cast<float>(fe.ActualWidth());
                const float hDips = static_cast<float>(fe.ActualHeight());
                if (w > 1.0f && hDips > 1.0f) {
                    auto vis = wux::Hosting::ElementCompositionPreview::GetElementVisual(fe);
                    auto compositor = vis.Compositor();
                    auto container = compositor.CreateContainerVisual();
                    container.Size(wfn::float2{ w, hDips });

                    std::vector<SquircleRect> clipRects = {
                        SquircleRect{ 0.0f, 0.0f, w, hDips, radius, cfg.baseLayout.squircleExp }
                    };
                    if (auto clip = create_squircle_geometric_clip(compositor, clipRects)) {
                        container.Clip(clip);
                    }

                    auto backdrop = compositor.CreateSpriteVisual();
                    backdrop.Size(wfn::float2{ w, hDips });
                    backdrop.Brush(compositor.CreateHostBackdropBrush());
                    container.Children().InsertAtTop(backdrop);

                    if (cfg.baseMaterial.tintOpacity > 0.001f) {
                        auto tint = compositor.CreateSpriteVisual();
                        tint.Size(wfn::float2{ w, hDips });
                        tint.Brush(compositor.CreateColorBrush(winrt::Windows::UI::Color{
                            float_to_byte(cfg.baseMaterial.tintOpacity),
                            float_to_byte(cfg.baseMaterial.tintR),
                            float_to_byte(cfg.baseMaterial.tintG),
                            float_to_byte(cfg.baseMaterial.tintB)
                        }));
                        container.Children().InsertAtTop(tint);
                    }

                    m_rollback.set_child_visual(h, std::any(wuc::Visual(container)));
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

            auto make_pipe = [&]() -> HANDLE {
                return CreateNamedPipeW(
                    roundly::kTapPipeName,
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
                    RoundlyIpcHeader hdr{};
                    std::vector<uint8_t> payload;
                    if (ov_recv_msg(pipe, hdr, payload, m_stopEvent, ovEvent)) {
                        handle_ipc_message(pipe, hdr, payload, ovEvent);
                    }
                    FlushFileBuffers(pipe);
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
    bool send_one_daemon_request(const std::wstring& pipeName, RoundlyIpcMsgType type, const void* payload, uint32_t payloadSize) noexcept {
        for (int attempt = 0; attempt < 5 && !m_stopping.load(std::memory_order_acquire); ++attempt) {
            HANDLE pipe = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (pipe == INVALID_HANDLE_VALUE) {
                DWORD err = GetLastError();
                if (err == ERROR_PIPE_BUSY) {
                    WaitNamedPipeW(pipeName.c_str(), 200);
                    continue;
                }
                if (WaitForSingleObject(m_stopEvent, 150) == WAIT_OBJECT_0) return false;
                continue;
            }
            DWORD mode = PIPE_READMODE_BYTE;
            SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr);
            RoundlyIpcHeader respHdr{};
            std::vector<uint8_t> respPayload;
            bool ok = ipc_send_message(pipe, type, payload, payloadSize) &&
                      ipc_recv_message(pipe, respHdr, respPayload);
            CloseHandle(pipe);
            if (ok) return true;
        }
        return false;
    }

    void outbound_client_main() noexcept {
        try {
            HANDLE waitHandles[2] = { m_stopEvent, m_sendEvent };
            while (!m_stopping.load(std::memory_order_acquire)) {
                bool sendHb = false;
                std::optional<RoundlyLayoutFrame> toSend;
                std::optional<RoundlyRoleHealthPayload> toSendHealth;
                std::string logBatch;
                {
                    std::lock_guard<std::mutex> lock(m_outboundMutex);
                    if (m_sendHeartbeat) {
                        sendHb = true;
                        m_sendHeartbeat = false;
                    }
                    if (m_hasPendingLayoutFrame) {
                        toSend = m_pendingLayoutFrame;
                        m_hasPendingLayoutFrame = false;
                    }
                    if (m_hasPendingRoleHealth) {
                        toSendHealth = m_pendingRoleHealth;
                        m_hasPendingRoleHealth = false;
                    }
                    if (!m_logQueue.empty()) {
                        for (const auto& entry : m_logQueue) {
                            if (!logBatch.empty()) logBatch.push_back('\n');
                            logBatch += entry;
                        }
                        m_logQueue.clear();
                    }
                }

                if (!sendHb && !toSend.has_value() && !toSendHealth.has_value() && logBatch.empty()) {
                    DWORD wr = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
                    if (wr == WAIT_OBJECT_0) break;
                    continue;
                }

                std::wstring pipeName;
                {
                    std::lock_guard<std::mutex> lock(m_comMutex);
                    pipeName = m_daemonPipeName;
                }

                if (sendHb) {
                    uint32_t pid = GetCurrentProcessId();
                    send_one_daemon_request(pipeName, RoundlyIpcMsgType::TapHeartbeat, &pid, sizeof(pid));
                }
                if (toSendHealth.has_value()) {
                    send_one_daemon_request(pipeName, RoundlyIpcMsgType::RoleHealth, &(*toSendHealth), sizeof(RoundlyRoleHealthPayload));
                }
                if (toSend.has_value()) {
                    if (send_one_daemon_request(pipeName, RoundlyIpcMsgType::LayoutUpdate, &(*toSend), sizeof(RoundlyLayoutFrame))) {
                        std::lock_guard<std::mutex> lock(m_outboundMutex);
                        m_lastSentLayoutFrame = *toSend;
                        m_hasLastSentLayout = true;
                    }
                }
                if (!logBatch.empty() && logBatch.size() <= 32768u) {
                    send_one_daemon_request(
                        pipeName,
                        RoundlyIpcMsgType::LogBatch,
                        logBatch.data(),
                        static_cast<uint32_t>(logBatch.size()));
                }
            }
        } catch (...) {
        }
    }

    void handle_ipc_message(HANDLE pipe, const RoundlyIpcHeader& hdr, const std::vector<uint8_t>& payload, HANDLE ioEvent) noexcept {
        try {
            const auto msgType = static_cast<RoundlyIpcMsgType>(hdr.type);
            switch (msgType) {
                case RoundlyIpcMsgType::Ping:
                    ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                    break;

                case RoundlyIpcMsgType::Hello: {
                    RoundlyTapHelloPayload hello{};
                    hello.protocolVersion = kProtocolVersion;
                    hello.tapPid = GetCurrentProcessId();
                    strncpy_s(hello.tapVersion, sizeof(hello.tapVersion), ROUNDLY_VERSION_STR, _TRUNCATE);
                    ov_send_msg(pipe, RoundlyIpcMsgType::Hello, &hello, sizeof(hello), m_stopEvent, ioEvent);
                    break;
                }

                case RoundlyIpcMsgType::Detach: {
                    {
                        std::lock_guard<std::mutex> lock(m_configMutex);
                        m_config.enabled = 0;
                    }
                    ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                    {
                        std::lock_guard<std::mutex> tlock(m_timerMutex);
                        m_stopping.store(true, std::memory_order_release);
                    }
                    clear_daemon_watcher();
                    if (m_stopEvent) SetEvent(m_stopEvent);
                    if (m_sendEvent) SetEvent(m_sendEvent);
                    dispatch_to_ui([this]() {
                        perform_ui_teardown_on_current_thread();
                        winrt::com_ptr<IVisualTreeService3> localVts;
                        {
                            std::lock_guard<std::mutex> lock(m_comMutex);
                            localVts = std::move(m_vts);
                            m_vts = nullptr;
                        }
                        if (localVts && !m_unadvised.exchange(true, std::memory_order_acq_rel)) {
                            localVts->UnadviseVisualTreeChange(this);
                        }
                    }, true);
                    break;
                }

                case RoundlyIpcMsgType::SetConfig:
                    if (payload.size() == sizeof(RoundlyConfigSnapshot)) {
                        RoundlyConfigSnapshot incoming{};
                        std::memcpy(&incoming, payload.data(), sizeof(incoming));
                        if (incoming.protocolVersion == kProtocolVersion) {
                            {
                                std::lock_guard<std::mutex> lock(m_configMutex);
                                m_config = incoming;
                            }
                            dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                            ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                            return;
                        }
                    }
                    ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                    break;

                case RoundlyIpcMsgType::ApplyPreset:
                    if (payload.size() == sizeof(uint32_t)) {
                        uint32_t idx = 0;
                        std::memcpy(&idx, payload.data(), sizeof(idx));
                        {
                            std::lock_guard<std::mutex> lock(m_configMutex);
                            m_config = make_preset_config(idx);
                        }
                        dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                        ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                        return;
                    }
                    ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                    break;

                case RoundlyIpcMsgType::ResetTaskbar:
                    {
                        std::lock_guard<std::mutex> lock(m_configMutex);
                        m_config.enabled = 0;
                    }
                    dispatch_to_ui([this]() { apply_reset_on_ui_thread(); });
                    ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                    break;

                case RoundlyIpcMsgType::TransferSurfaceHandle:
                    if (payload.size() == sizeof(RoundlySurfaceTransferPayload)) {
                        RoundlySurfaceTransferPayload stp{};
                        std::memcpy(&stp, payload.data(), sizeof(stp));

                        ULONG clientPid = 0;
                        const bool gotClientPid = (GetNamedPipeClientProcessId(pipe, &clientPid) != FALSE);
                        DWORD expectedDaemon = 0;
                        {
                            std::lock_guard<std::mutex> lock(m_daemonMutex);
                            expectedDaemon = m_daemonPid;
                        }
                        const bool callerAuthorized =
                            (expectedDaemon == 0) || (gotClientPid && clientPid == expectedDaemon);

                        HANDLE candidate = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(stp.surfaceHandleValue));
                        DWORD handleFlags = 0;
                        if (callerAuthorized &&
                            stp.surfaceHandleValue != 0 &&
                            stp.reserved == GetCurrentProcessId() &&
                            GetHandleInformation(candidate, &handleFlags) != FALSE) {
                            {
                                std::lock_guard<std::mutex> lock(m_surfaceMutex);
                                if (m_pendingSurfaceHandle) {
                                    CloseHandle(m_pendingSurfaceHandle);
                                }
                                m_pendingSurfaceHandle = candidate;
                            }
                            dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                            ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                            return;
                        }
                    }
                    ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                    break;

                case RoundlyIpcMsgType::SetSelectorProfile:
                    if (payload.size() == sizeof(RoundlySelectorProfile)) {
                        RoundlySelectorProfile incoming{};
                        std::memcpy(&incoming, payload.data(), sizeof(incoming));
                        if (incoming.protocolVersion == kProtocolVersion &&
                            incoming.ruleCount <= kMaxProfileSelectorRules) {
                            bool signalHealth = false;
                            RoundlyRoleHealthPayload newHealth{};
                            {
                                std::lock_guard<std::mutex> lock(m_treeMutex);
                                m_selectorProfile = incoming;
                                m_roleHandles.clear();
                                m_handleRole.clear();
                                for (const auto& [h, nodeInfo] : m_treeIndex.nodes()) {
                                    TaskbarNodeRole r = SelectorEngine::classify_node_with_profile(nodeInfo, m_treeIndex, m_selectorProfile);
                                    if (r != TaskbarNodeRole::Unknown) {
                                        m_roleHandles[r].insert(h);
                                        m_handleRole[h] = r;
                                    }
                                }
                                signalHealth = queue_role_health_if_changed_locked(newHealth, true);
                            }
                            if (signalHealth && m_sendEvent) {
                                SetEvent(m_sendEvent);
                            }
                            m_loggedObserveHold.store(false, std::memory_order_release);
                            queue_tap_log(std::string("Applied selector profile ") + incoming.profileId +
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
    std::atomic<DWORD> m_uiThreadId{ 0 };

    std::mutex m_comMutex;
    winrt::com_ptr<IUnknown> m_site;
    winrt::com_ptr<IXamlDiagnostics> m_diag;
    winrt::com_ptr<IVisualTreeService3> m_vts;
    winrt::Windows::UI::Core::CoreDispatcher m_coreDisp{ nullptr };
    winrt::Windows::System::DispatcherQueue m_dq{ nullptr };
    std::wstring m_daemonPipeName = roundly::kDaemonPipeName;

    std::mutex m_subclassMutex;
    std::unordered_set<HWND> m_subclassedHwnds;

    std::mutex m_timerMutex;
    PTP_TIMER m_timer = nullptr;
    std::atomic<DWORD> m_timerThreadId{ 0 };

    std::mutex m_treeMutex;
    XamlTreeIndex m_treeIndex;
    RoundlySelectorProfile m_selectorProfile = SelectorEngine::make_builtin_default_profile();
    std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>> m_roleHandles;
    std::unordered_map<uint64_t, TaskbarNodeRole> m_handleRole;
    std::unordered_map<uint64_t, wux::DependencyObject> m_liveObjects;
    std::atomic<bool> m_loggedObserveHold{ false };

    XamlPropertyRollbackBackend m_xamlBackend;
    PropertyRollbackJournal m_rollback;

    std::mutex m_configMutex;
    RoundlyConfigSnapshot m_config{};

    std::mutex m_surfaceMutex;
    HANDLE m_pendingSurfaceHandle = nullptr;
    wuc::ICompositionSurface m_boundExternalSurface{ nullptr };

    std::mutex m_outboundMutex;
    bool m_sendHeartbeat = false;
    RoundlyLayoutFrame m_pendingLayoutFrame{};
    bool m_hasPendingLayoutFrame = false;
    RoundlyLayoutFrame m_lastSentLayoutFrame{};
    bool m_hasLastSentLayout = false;
    RoundlyRoleHealthPayload m_pendingRoleHealth{};
    bool m_hasPendingRoleHealth = false;
    bool m_hasReportedRoleHealth = false;
    uint32_t m_lastReportedRoleMask = 0;
    uint32_t m_lastReportedObservationOnly = 0;
    uint32_t m_lastReportedStylingAllowed = 0;
    char m_lastReportedProfileId[32]{};
    std::deque<std::string> m_logQueue;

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

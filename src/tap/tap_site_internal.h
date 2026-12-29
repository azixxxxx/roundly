#pragma once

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
#include <winrt/Windows.UI.Xaml.Documents.h>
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
#include "composition_tree.h"
#include "appearance_epoch_cache.h"
#include "fitcheck_settle.h"
#include "hwnd_region.h"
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
#define ROUNDLY_VERSION_STR "1.3.0.0"
#endif
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace roundly::tap::detail {

namespace wf = winrt::Windows::Foundation;
namespace wfn = winrt::Windows::Foundation::Numerics;
namespace wuc = winrt::Windows::UI::Composition;
namespace wux = winrt::Windows::UI::Xaml;

constexpr UINT_PTR kTaskbarSubclassId = 0x524E4459u; // "RNDY"
constexpr uint8_t kTraceFlagHrgnRejected = 1u << 1;
constexpr uint8_t kTraceFlagHrgnApplyFailed = 1u << 2;
constexpr uint64_t kSyntheticHandleBit = (1ULL << 63);

extern const std::wstring kPropOpacity;
extern const std::wstring kPropWidth;
extern const std::wstring kPropHeight;
extern const std::wstring kPropMaxWidth;
extern const std::wstring kPropMaxHeight;
extern const std::wstring kPropMargin;
extern const std::wstring kPropHAlign;
extern const std::wstring kPropVAlign;
extern const std::wstring kPropBorderCornerRadius;
extern const std::wstring kPropControlCornerRadius;
extern const std::wstring kPropBorderThickness;

extern std::atomic<long> g_dllRefCount;

// Debug-only log gate (opt-in via ROUNDLY_TAP_DEBUG_LOG=1). High-volume diagnostics
// ([TRACE], [TAPDUMP], duplicate PresentedSurface) stay out of Info logs by default.
bool tap_debug_log_enabled() noexcept;

std::string format_shape_rect_diag(const RoundlyShapeRect& rect) noexcept;
std::string format_layout_frame_diag(const RoundlyLayoutFrame& frame) noexcept;
std::string format_motion_plan_diag(
    const RoundlyMotionPlanHeader& header,
    const RoundlyMotionPlanRecord* records) noexcept;
std::string format_rgn_rects_diag(const std::vector<RECT>& rects) noexcept;
uint64_t next_anim_transition_id() noexcept;
uint64_t make_synthetic_handle(const void* comId) noexcept;
bool is_synthetic_handle(uint64_t h) noexcept;
bool query_system_uses_light_theme() noexcept;
const void* com_identity(const wux::DependencyObject& obj) noexcept;
uint8_t float_to_byte(float v) noexcept;
TaskbarEdge detect_taskbar_edge(HWND hwnd) noexcept;
bool detect_auto_hide_active() noexcept;
bool is_valid_taskbar_hwnd_for_current_process(HWND hwnd) noexcept;
std::vector<HWND> enumerate_process_taskbars() noexcept;
bool has_ancestor_by_name(const wux::DependencyObject& start, const wchar_t* targetName);
bool is_descendant_of(const XamlTreeIndex& treeSnap, uint64_t h, uint64_t ancHandle);

struct RunningIndicatorTarget {
    uint64_t handle = 0;
    wux::FrameworkElement fe{ nullptr };
    size_t ownerElemIndex = static_cast<size_t>(-1);
};

struct TapApplyPassContext {
    RoundlyConfigSnapshot cfg{};
    uint32_t configRev = 1;
    TaskbarSizeMode sizeMode = TaskbarSizeMode::Standard;
    LayoutMode mode = LayoutMode::Docked;
    bool autoHideActive = false;
    bool batterySaverActive = false;
    bool animEnabled = true;
    SelectorEngine::RootRoleMap rootRoles;
    std::unordered_map<uint64_t, wux::DependencyObject> liveSnap;
    XamlTreeIndex treeSnap;
    uint64_t treeGen = 1;
    std::unordered_map<const void*, uint64_t> comIdToRealHandle;
    std::unordered_set<uint64_t> seenSyntheticThisPass;

    std::vector<std::pair<uint64_t, wux::FrameworkElement>> get_role_elements(
        const std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>>& rolesMap,
        TaskbarNodeRole role);
    wux::FrameworkElement first_role_element(
        const std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>>& rolesMap,
        TaskbarNodeRole role,
        uint64_t* outHandle);
};

struct TapRootApplyContext {
    TapApplyPassContext* pass = nullptr;
    uint64_t rootH = 0;
    const std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>>* rolesMap = nullptr;
    uint64_t frameHandle = 0;
    wux::FrameworkElement taskbarFrame{ nullptr };
    HWND tbHwnd = nullptr;
    bool hasConfirmedHwndBinding = false;
    bool isPrimary = false;
    uint32_t monitorKey = 0u;
    std::optional<RoundlyMonitorAppearancePayload> optApp;
    bool rootEffectsDisabled = false;
    bool suppressNativeChrome = false;
    TaskbarEdge edge = TaskbarEdge::Bottom;
    bool vertical = false;
    UINT dpi = 96u;
    float dpiScale = 1.0f;
    uint32_t winW = 0u;
    uint32_t winH = 0u;
    RECT monitorRect{};
    RECT winRect{};
    bool hasMonitorRect = false;
    bool autoHideTucked = false;
    bool dpiScaleMismatch = false;
    uint64_t bgHandle = 0;
    wux::FrameworkElement bgControl{ nullptr };
    float bgOriginX = 0.0f;
    float bgOriginY = 0.0f;
    float bgWidthPx = 0.0f;
    float bgHeightPx = 0.0f;
    bool hasCursor = false;
    float cursorWinX = -1.0f;
    float cursorWinY = -1.0f;
    wux::UIElement refEl{ nullptr };
    wux::DependencyObject frameObj{ nullptr };
    bool isRtl = false;
    bool hasNativeOverflow = false;
    bool hasUnarrangedElement = false;
    uint64_t repeaterHandle = 0;
    wux::FrameworkElement repeaterEl{ nullptr };
    uint64_t trayFrameHandle = 0;
    wux::FrameworkElement trayFrameEl{ nullptr };
    uint64_t showDesktopHandle = 0;
    wux::FrameworkElement showDesktopEl{ nullptr };
    uint64_t clockHandle = 0;
    wux::FrameworkElement clockEl{ nullptr };
    std::vector<MeasuredElement> winElements;
    std::vector<std::pair<uint64_t, wux::FrameworkElement>> startGroupElements;
    std::vector<std::pair<uint64_t, wux::FrameworkElement>> appGroupElements;
    std::unordered_set<uint64_t> inRepeaterHandles;
    LayoutCalcInput bgCalcInput;
    ChromeFitPlan fitPlan{};
    RoundlyLayoutFrame layoutFrame{};
    TapLayoutCommitDecision layoutCommit{};
    uint64_t animTid = 0;
    bool animNewTransition = false;
    bool animFirstFrameOk = false;
    std::unordered_set<uint64_t> animReadyTokens;
    bool externalTierRequested = false;
    bool prepareSurface = false;
    RenderTier prefTier = RenderTier::Auto;
    RenderTier appReqTier = RenderTier::Auto;
    wuc::ICompositionSurface extSurface{ nullptr };
    bool useExternalSurface = false;
    bool nativeMicaActive = false;
    std::unordered_map<uint64_t, size_t> bgElemByHandle;
    std::unordered_map<const void*, size_t> comIdToElemIndex;
    std::vector<std::pair<uint64_t, wux::FrameworkElement>> appChromeTargets;
    std::vector<std::pair<uint64_t, wux::FrameworkElement>> trayChromeTargets;
    std::vector<RunningIndicatorTarget> runningIndicatorTargets;
    bool anyLayoutPropWritten = false;
    MotionProfile motionProfile = MotionProfile::Fluid;
    std::unordered_map<uint64_t, anim_sync::GlyphVisibility> glyphProbeByHandle;
    std::unordered_map<uint64_t, anim_sync::SlotMotionDirection> slotDirectionByHandle;

    bool belongs_to_taskbar_frame(uint64_t h);
    bool is_effectively_visible(const wux::FrameworkElement& fe);
    Box measure_box_in_ref(const wux::FrameworkElement& fe);
    Box find_descendant_chrome(const wux::DependencyObject& rootObj);
    Box find_descendant_content(const wux::DependencyObject& rootObj, bool preferText);
    Box find_descendant_content_with_element(
        const wux::DependencyObject& rootObj,
        bool preferText,
        wux::FrameworkElement& outElement);
};

class RoundlyTapSite final : public IObjectWithSite, public IVisualTreeServiceCallback2 {
public:
    RoundlyTapSite();
    ~RoundlyTapSite() noexcept;

    static std::wstring make_active_mutex_name(DWORD pid = GetCurrentProcessId()) noexcept;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override;
    ULONG STDMETHODCALLTYPE AddRef() noexcept override;
    ULONG STDMETHODCALLTYPE Release() noexcept override;
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* pUnkSite) noexcept override;
    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** ppvSite) noexcept override;
    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(
        ParentChildRelation relation,
        VisualElement element,
        VisualMutationType mutationType) noexcept override;
    HRESULT STDMETHODCALLTYPE OnElementStateChanged(
        InstanceHandle,
        VisualElementState,
        LPCWSTR) noexcept override;

private:
    enum class TapSendOutcome {
        Ack,
        Rejected,
        TransportError
    };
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
    struct AnimTransitionKey {
        uint32_t rev = 0;
        uint32_t mode = 0;
        uint32_t dpi = 0;
        uint64_t treeGen = 0;
    };
    struct TraceMeta {
        uint64_t transitionId = 0;
        uint32_t generation = 0;
    };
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
        float bgOriginX = 0.0f;
        float bgOriginY = 0.0f;
        uint64_t hoverHostHandle = 0;
        wuc::CompositionPropertySet pointerPropSet{ nullptr };
        winrt::weak_ref<wux::UIElement> hoverHost;
        TapPointerState pointerState;
        MotionLocalPointerState localPointerState;
        std::vector<MotionLocalTarget> localTargets;
        wux::Input::PointerEventHandler enteredHandler{};
        wux::Input::PointerEventHandler exitedHandler{};
        wux::Input::PointerEventHandler canceledHandler{};
        wux::Input::PointerEventHandler movedHandler{};
        wux::Input::PointerEventHandler pressedHandler{};
        wux::Input::PointerEventHandler releasedHandler{};
        wux::Input::PointerEventHandler captureLostHandler{};

        void detach_hover_events() noexcept {
            try {
                if (auto el = hoverHost.get()) {
                    if (enteredHandler) el.RemoveHandler(wux::UIElement::PointerEnteredEvent(), winrt::box_value(enteredHandler));
                    if (exitedHandler) el.RemoveHandler(wux::UIElement::PointerExitedEvent(), winrt::box_value(exitedHandler));
                    if (canceledHandler) el.RemoveHandler(wux::UIElement::PointerCanceledEvent(), winrt::box_value(canceledHandler));
                    if (movedHandler) el.RemoveHandler(wux::UIElement::PointerMovedEvent(), winrt::box_value(movedHandler));
                    if (pressedHandler) el.RemoveHandler(wux::UIElement::PointerPressedEvent(), winrt::box_value(pressedHandler));
                    if (releasedHandler) el.RemoveHandler(wux::UIElement::PointerReleasedEvent(), winrt::box_value(releasedHandler));
                    if (captureLostHandler) el.RemoveHandler(wux::UIElement::PointerCaptureLostEvent(), winrt::box_value(captureLostHandler));
                }
            } catch (...) {
            }
            enteredHandler = {};
            exitedHandler = {};
            canceledHandler = {};
            movedHandler = {};
            pressedHandler = {};
            releasedHandler = {};
            captureLostHandler = {};
            hoverHost = nullptr;
            pointerPropSet = nullptr;
            usingFallbackPointer = false;
            pointerState.reset();
            localPointerState.reset();
            localTargets.clear();
            isHovered = false;
        }
    };
    using LastAppliedHrgnKey = roundly::tap::LastAppliedHrgnKey;
    struct XamlRootChangedSub {
        winrt::weak_ref<wux::XamlRoot> xamlRoot;
        winrt::event_token token{};
        bool subscribed = false;

        bool revoke() noexcept {
            bool revoked = true;
            try {
                if (subscribed) {
                    if (auto xr = xamlRoot.get()) {
                        xr.Changed(token);
                    }
                }
            } catch (...) {
                revoked = false;
            }
            if (revoked) {
                xamlRoot = nullptr;
                token = {};
                subscribed = false;
            }
            return revoked;
        }
    };
    struct SentAppliedKey {
        uint64_t daemonEpoch = 0;
        uint64_t serial = 0;
        uint32_t tier = 0;
        uint32_t flags = 0;
        uint32_t reason = 0;
    };
    struct PendingMotionPlan {
        RoundlyMotionPlanHeader header{};
        std::vector<RoundlyMotionPlanRecord> records;
        std::vector<uint8_t> bytes;
        uint32_t rejectAttempts = 0u;
        bool prepareSurface = false;
    };
    using PendingSurfaceState = TapSurfaceStateQueue::PendingState;

    static LRESULT CALLBACK taskbar_subclass_proc(
        HWND hwnd,
        UINT uMsg,
        WPARAM wParam,
        LPARAM lParam,
        UINT_PTR uIdSubclass,
        DWORD_PTR dwRefData) noexcept;
    void register_xaml_properties() noexcept;
    void install_taskbar_subclasses() noexcept;
    void ensure_taskbar_subclassed(HWND hwnd) noexcept;
    void remove_all_subclasses_and_restore_rgn() noexcept;
    void restore_all_window_rgns() noexcept;
    void cleanup_timer() noexcept;
    void schedule_layout_refresh(DWORD delayMs) noexcept;
    void schedule_settle_refresh(DWORD settleDelayMs) noexcept;
    void ensure_xaml_root_subscription_ui(uint64_t rootH, const wux::FrameworkElement& taskbarFrame) noexcept;
    void revoke_xaml_root_subscription_ui(uint64_t rootH) noexcept;
    void revoke_all_xaml_root_subscriptions_ui() noexcept;
    void cleanup_removed_monitor_state_ui(uint32_t monitorKey) noexcept;
    static void CALLBACK debounce_timer_cb(PTP_CALLBACK_INSTANCE, PVOID ctx, PTP_TIMER) noexcept;
    void close_external_surface_handle() noexcept;
    winrt::com_ptr<IXamlDiagnostics> local_diag() noexcept;
    bool acquire_singleton_mutex() noexcept;
    void release_singleton_mutex() noexcept;
    bool rollback_synthetic_handle(uint64_t handle) noexcept;
    void perform_ui_teardown_on_current_thread(bool drainSurfaceStates = false, bool releaseSingleton = true) noexcept;
    void queue_applied_appearance_if_changed(const RoundlyMonitorAppearancePayload& payload) noexcept;
    void queue_tap_log(const std::string& line) noexcept;
    void queue_tap_log_debug(const std::string& line) noexcept;
    void queue_motion_log(const std::string& line, uint32_t monitorKey = 0u) noexcept;
    bool motion_plan_enabled() noexcept;
    bool motion_surface_enabled() noexcept;
    void queue_motion_plan(const RoundlyMotionPlanHeader& header,
                           const std::vector<RoundlyMotionPlanRecord>& records,
                           bool prepareSurface) noexcept;
    void queue_surface_state(const RoundlySurfaceStatePayload& st) noexcept;
    bool daemon_process_available() noexcept;
    void signal_surface_drain_if_idle_locked() noexcept;
    void begin_surface_state_drain() noexcept;
    void wait_surface_state_drain(DWORD timeoutMs) noexcept;
    void release_finished_motion_plans() noexcept;
    void clear_local_motion_state() noexcept;
    void release_all_motion_and_clear(bool resetEpoch) noexcept;
    void queue_pointer_event(uint32_t monitorKey, MotionPointerPhase phase, float xPx, float yPx) noexcept;
    bool surface_handoff_pending(uint32_t monitorKey) noexcept;
    std::vector<TapMotionElement> build_ready_motion_elements(
        uint64_t rootH,
        const std::vector<MeasuredElement>& elements,
        const std::unordered_set<uint64_t>& readyTokens);
    bool clear_departed_external_source_ui(uint32_t monitorKey) noexcept;
    void maybe_emit_motion_plan(
        uint32_t monitorKey,
        uint64_t rootH,
        uint64_t animTid,
        bool animNewTransition,
        const RoundlyLayoutFrame& layoutFrame,
        const std::vector<MeasuredElement>& elements,
        const std::unordered_set<uint64_t>& readyTokens,
        bool docked,
        bool surfaceRequested,
        bool prepareSurface,
        MotionProfile motionProfile,
        bool staticAppearance = false) noexcept;
    void maybe_emit_static_surface_plan(
        uint32_t monitorKey,
        const RoundlyLayoutFrame& layoutFrame) noexcept;
    bool queue_role_health_if_changed_locked(RoundlyRoleHealthPayload& outHealth, bool forceQueue) noexcept;
    static void CALLBACK daemon_exit_wait_cb(PVOID lpParameter, BOOLEAN /*timerOrWaitFired*/) noexcept;
    void clear_daemon_watcher() noexcept;
    void start_daemon_watcher(DWORD daemonPid) noexcept;
    void shutdown_internal() noexcept;
    wux::FrameworkElement get_first_element(TaskbarNodeRole role, uint64_t* outHandle = nullptr) noexcept;
    std::vector<std::pair<uint64_t, wux::FrameworkElement>> get_all_elements(TaskbarNodeRole role) noexcept;
    void bind_pending_external_surfaces(
        const wuc::Compositor& compositor,
        uint32_t monitorKey = 0u,
        bool isPrimaryTaskbar = false) noexcept;
    wuc::ICompositionSurface get_bound_surface_for_monitor(uint32_t monitorKey, bool isPrimaryTaskbar) noexcept;
    std::optional<TapReadyBinding> get_usable_ready_surface_ui(
        uint32_t monitorKey, bool externalRequested) noexcept;
    void queue_surface_release_ui(uint32_t monitorKey, uint64_t transitionId) noexcept;
    void release_completed_tree_surfaces_ui(uint32_t monitorKey) noexcept;
    void sync_persistent_tree_source_ui(
        PersistentTreeSlot& slot,
        uint32_t monitorKey,
        bool externalRequested,
        const wuc::ICompositionSurface& externalSurface,
        uint64_t nowQpc,
        bool surfaceV2Ready = false) noexcept;
    bool query_surface_v2_readiness_ui(
        uint32_t monitorKey,
        uint32_t widthPx,
        uint32_t heightPx,
        bool* outTracked = nullptr) noexcept;
    void update_active_surface_state_ui(uint32_t monitorKey) noexcept;
    void cleanup_persistent_tree_for_handle(uint64_t h) noexcept;
    void cleanup_all_persistent_trees() noexcept;
    void apply_reset_on_ui_thread() noexcept;
    void dump_visual_tree_snapshot_once(
        HWND tbHwnd,
        const wux::FrameworkElement& taskbarFrame,
        const wux::FrameworkElement& bgControl,
        float dpiScale,
        const std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>>& rolesMap,
        const std::unordered_map<uint64_t, wux::DependencyObject>& liveSnap) noexcept;
    static bool isPrimaryWindow(HWND hwnd) noexcept;
    void apply_current_config_on_ui_thread() noexcept;
    void apply_root_size_and_suppress_ui(TapRootApplyContext& ctx);
    void measure_root_elements_ui(TapRootApplyContext& ctx);
    void solve_root_layout_and_anim_sync_ui(TapRootApplyContext& ctx);
    void queue_root_layout_frame_ui(TapRootApplyContext& ctx);
    void apply_root_hrgn_ui(TapRootApplyContext& ctx);
    void apply_root_surface_backdrop_ui(TapRootApplyContext& ctx);
    void apply_root_chrome_fit_ui(TapRootApplyContext& ctx);
    void run_root_fitcheck_ui(TapRootApplyContext& ctx);
    uint64_t resolve_or_register_live_handle(
        const wux::DependencyObject& depObj,
        const std::unordered_map<const void*, uint64_t>& comIdToRealHandle,
        std::unordered_set<uint64_t>& seenSyntheticThisPass) noexcept;

    template <typename Fn>
    bool dispatch_to_ui(Fn&& fn, bool allowWhenStopping = false) noexcept {
        try {
            if (!allowWhenStopping && m_stopping.load(std::memory_order_acquire)) return false;
            winrt::com_ptr<RoundlyTapSite> selfRef;
            selfRef.copy_from(this);
            auto sharedFn = std::make_shared<std::decay_t<Fn>>(std::forward<Fn>(fn));
            auto wrapped = [selfRef, allowWhenStopping, sharedFn]() mutable noexcept {
                try {
                    if (allowWhenStopping || !selfRef->m_stopping.load(std::memory_order_acquire)) {
                        (*sharedFn)();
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
                    coreDisp.RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Normal, wrapped);
                    return true;
                } catch (...) {
                }
            }
            if (dq) {
                try {
                    if (dq.TryEnqueue(wrapped)) {
                        return true;
                    }
                } catch (...) {
                }
            }
            if (!coreDisp && !dq && allowWhenStopping) {
                // No XAML dispatcher exists in isolated mocks. Teardown has no UI work to queue.
                wrapped();
                return true;
            }
        } catch (...) {
        }
        return false;
    }

    void apply_element_corner_radius(
        const std::vector<std::pair<uint64_t, wux::FrameworkElement>>& elements,
        const ElementStyleParams& style) noexcept;
    void apply_overflow_styling(const RoundlyConfigSnapshot&, bool) noexcept;
    void inbound_server_main() noexcept;
    TapSendOutcome send_one_daemon_request(const std::wstring& pipeName, RoundlyIpcMsgType type, const void* payload, uint32_t payloadSize, std::vector<uint8_t>* outError = nullptr, std::vector<uint8_t>* outPayload = nullptr) noexcept;
    void outbound_client_main() noexcept;
    bool is_authorized_daemon_pid(DWORD clientPid) noexcept;
    bool is_authorized_detach_client(DWORD clientPid) noexcept;
    void handle_ipc_message(HANDLE pipe, const RoundlyIpcHeader& hdr, const std::vector<uint8_t>& payload, HANDLE ioEvent, DWORD clientPid) noexcept;
    uint64_t ensure_anim_transition_id(
        uint32_t monitorKey, uint32_t configRev, uint32_t mode, uint64_t treeGen, uint32_t dpi) noexcept;
    void flush_transition_trace_log() noexcept;
    void reset_anim_sync_state() noexcept;
    void update_local_pointer_phase(
        PersistentTreeSlot& slot,
        MotionPointerPhase phase,
        float xPx,
        float yPx) noexcept;

    std::atomic<long> m_refCount{ 1 };
    std::atomic<bool> m_stopping{ false };
    std::atomic<bool> m_shutdownDone{ false };
    std::atomic<bool> m_unadvised{ false };
    std::atomic<bool> m_finalReleaseQueued{ false };
    std::atomic<bool> m_detachInProgress{ false };
    std::atomic<bool> m_stoodDown{ false };
    std::atomic<DWORD> m_uiThreadId{ 0 };

    std::mutex m_singletonMutex;
    HANDLE m_activeMutex = nullptr;
    DWORD m_activeMutexOwnerTid = 0u;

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
    std::atomic<bool> m_needSubclassScan{ true };

    std::mutex m_timerMutex;
    PTP_TIMER m_timer = nullptr;
    TapRefreshScheduleState m_refreshSchedule;
    anim_sync::TransitionPollBurst m_transitionPollBurst;
    std::atomic<DWORD> m_timerThreadId{ 0 };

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
    std::unordered_map<uint32_t, std::pair<uint64_t, uint64_t>> m_removedAppearanceWatermarkByMonitor;

    XamlPropertyRollbackBackend m_xamlBackend;
    PropertyRollbackJournal m_rollback;
    HwndRgnDeduplicator m_rgnDedup;
    HrgnTransitionEnvelope m_hrgnEnvelope;
    TapDockedRegionGuard m_dockedRegionGuard;

    // Stream A (anim-sync): per-root/HWND/instance/generation geometry store,
    // reveal lifecycle trackers, directional slot presence history, and local transition trace state.
    // UI-thread only except m_traceMetaByMonitor (guarded by m_outboundMutex).
    anim_sync::GeometryStore m_animGeometry;
    std::unordered_map<uint64_t, anim_sync::SlotPresenceHistory> m_slotPresenceByHandle;
    std::unordered_map<uint64_t, anim_sync::RevealTracker> m_animRevealByToken;
    std::unordered_map<uint32_t, AnimTransitionKey> m_animTransitionKeyByMonitor;
    std::unordered_map<uint32_t, uint64_t> m_animTransitionIdByMonitor;
    std::unordered_map<uint32_t, TraceMeta> m_traceMetaByMonitor;




    std::unordered_map<uint64_t, PersistentTreeSlot> m_persistentTrees;
    std::unordered_map<uint64_t, XamlRootChangedSub> m_xamlRootSubsByRoot;
    std::shared_ptr<std::atomic<RoundlyTapSite*>> m_xamlRootCallbackOwner =
        std::make_shared<std::atomic<RoundlyTapSite*>>(this);
    std::unordered_map<uint64_t, uint32_t> m_rootToMonitorKey;

    std::unordered_map<HWND, LastAppliedHrgnKey> m_lastHrgnKeyByHwnd;


    std::mutex m_configMutex;
    RoundlyConfigSnapshot m_config{};

    std::mutex m_surfaceMutex;
    std::unordered_map<uint32_t, HANDLE> m_pendingSurfacesByMonitor;
    std::unordered_map<uint32_t, uint64_t> m_pendingSurfaceBindingSerialByMonitor;
    std::unordered_map<uint32_t, wuc::ICompositionSurface> m_boundSurfacesByMonitor;
    std::unordered_map<uint32_t, uint64_t> m_lastAcceptedSurfaceHandleByMonitor;
    TapSurfaceV2Tracker m_surfaceV2Tracker;

    std::mutex m_outboundMutex;
    bool m_sendHeartbeat = false;
    std::deque<RoundlyLayoutFrame> m_pendingLayoutFrames;
    std::deque<RoundlyMonitorAppearancePayload> m_pendingAppliedAppearances;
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

    // v1.3 S3 motion channel (TAP -> daemon). Plan state/samplers are UI-thread owned;
    // outbound queues are guarded by m_outboundMutex, shared sampler/source state by m_motionMutex.
    std::mutex m_motionMutex;
    TapMotionPlanState m_motionPlanState{ 1u };
    std::unordered_map<uint32_t, MotionSampler> m_motionSamplers;
    std::unordered_map<uint32_t, TapSourceSwitchState> m_sourceSwitchByMonitor;
    std::unordered_map<uint32_t, TapSurfaceBindingState> m_surfaceBindingByMonitor;
    std::unordered_map<uint32_t, TapReadyBinding> m_readySurfaceByMonitor;
    std::unordered_map<uint64_t, RoundlySurfaceStatePayload> m_surfaceStateByTransitionId;
    std::unordered_map<uint32_t, RoundlySurfaceStatePayload> m_activeSurfaceStateByMonitor;
    std::unordered_map<uint32_t, TapLayoutSnapshot> m_lastMotionLayoutByMonitor;
    std::unordered_map<uint32_t, TapLayoutCommitGate> m_layoutCommitGates;
    std::unordered_map<uint32_t, RoundlyLayoutFrame> m_lastValidLayoutByMonitor;
    std::unordered_map<uint32_t, uint64_t> m_lastMotionSigByMonitor;
    TapStaticSurfacePlanGate m_staticSurfacePlanGate;
    TapMotionLogLimiter m_motionLogLimiter;
    TapMotionChannel m_motionChannel;
    bool m_needMotionCaps = false;
    std::atomic<bool> m_motionPlanResync{ false };
    std::unordered_map<uint32_t, PendingMotionPlan> m_pendingMotionPlans;
    std::unordered_map<uint32_t, PendingMotionPlan> m_retryMotionPlans;
    TapSurfaceStateQueue m_surfaceStateQueue;
    ULONGLONG m_motionRetryAfterTick = 0u;
    std::atomic<bool> m_surfaceDrainMode{ false };
    size_t m_surfaceStatesInFlight = 0u;
    TapPointerFifo m_pointerMailbox;
    std::unordered_set<uint32_t> m_pointerMonitors;

    std::mutex m_daemonMutex;
    DWORD m_daemonPid = 0;
    HANDLE m_daemonHandle = nullptr;
    HANDLE m_daemonWait = nullptr;
    std::atomic<uint64_t> m_daemonWatcherGen{ 0 };

    HANDLE m_stopEvent = nullptr;
    HANDLE m_sendEvent = nullptr;
    HANDLE m_surfaceDrainEvent = nullptr;
    std::thread m_inboundServerThread;
    std::thread m_outboundThread;
};

} // namespace roundly::tap::detail

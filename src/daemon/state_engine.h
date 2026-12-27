#pragma once

#include "roundly_ipc.h"
#include "roundly_types.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace roundly::daemon {

struct StateSignals {
    bool fullscreenApp = false;
    bool batterySaver = false;
    bool startOpen = false;
    bool searchOpen = false;
    bool maximizedWindow = false;
    bool visibleWindow = false;
    TaskbarEdge taskbarEdge = TaskbarEdge::Bottom;
    bool liveWallpaperDetected = false;
    bool systemUsesLightTheme = false;
    bool transparencyEnabled = true;
    bool highContrast = false;
    // Per-monitor fullscreen & live wallpaper canonical monitor keys (sorted, deduplicated).
    // Empty means single-monitor/global fallback using fullscreenApp / liveWallpaperDetected.
    std::vector<uint32_t> fullscreenMonitors;
    std::vector<uint32_t> liveWallpaperMonitors;

    bool is_monitor_fullscreen(uint32_t monitorKey) const noexcept {
        if (!fullscreenMonitors.empty()) {
            if (monitorKey == 0u) return fullscreenApp;
            return std::binary_search(fullscreenMonitors.begin(), fullscreenMonitors.end(), monitorKey);
        }
        return fullscreenApp;
    }

    bool is_monitor_live_wallpaper(uint32_t monitorKey) const noexcept {
        if (!liveWallpaperMonitors.empty()) {
            if (monitorKey == 0u) return liveWallpaperDetected;
            return std::binary_search(liveWallpaperMonitors.begin(), liveWallpaperMonitors.end(), monitorKey);
        }
        return liveWallpaperDetected;
    }

    bool operator==(const StateSignals& other) const = default;
};

struct ShellThemeSignals {
    bool systemUsesLightTheme = false;
    bool transparencyEnabled = true;
    bool highContrast = false;

    bool operator==(const ShellThemeSignals& other) const noexcept = default;
};

struct EffectiveConfig {
    DynamicStateId state = DynamicStateId::Desktop;
    bool enabled = true;
    GlassMaterialParams material{};
    LayoutGeometryParams layout{};
};

// Pure deterministic priority resolver:
// FullscreenApp -> BatterySaver -> StartOpen -> SearchOpen -> MaximizedWindow -> VisibleWindow -> Desktop
DynamicStateId resolve_dynamic_state(const StateSignals& signals) noexcept;

// Pure deterministic config resolver applying state override if enabled.
EffectiveConfig resolve_effective_config(const RoundlyConfigSnapshot& cfg, const StateSignals& signals) noexcept;

// Effective style comparison: equal styles must produce zero material/layout rebuilds.
bool materials_effectively_equal(const GlassMaterialParams& a, const GlassMaterialParams& b) noexcept;
bool layouts_effectively_equal(const LayoutGeometryParams& a, const LayoutGeometryParams& b) noexcept;
bool effective_configs_style_equal(const EffectiveConfig& a, const EffectiveConfig& b) noexcept;
// True when two raw snapshots resolve to the same effective visual style for render push.
bool config_snapshots_style_equal(const RoundlyConfigSnapshot& a, const RoundlyConfigSnapshot& b) noexcept;
// Dedupe gate for SetConfig forwarding: repeated signals with unchanged effective style do not push.
bool effective_config_push_needed(
    bool hasPrevious,
    const EffectiveConfig& previous,
    const EffectiveConfig& next) noexcept;
bool config_snapshot_push_needed(
    bool hasPrevious,
    const RoundlyConfigSnapshot& previous,
    const RoundlyConfigSnapshot& next) noexcept;

// SetConfig forwarding dedupe gate for the daemon's effective config.
// Repeated signals with unchanged effective style must not re-push SetConfig,
// while a TAP attach/reattach starts from the TAP default disabled config and
// therefore requires the current effective style to be pushed again.
struct ConfigPushGate {
    bool hasPushed = false;
    RoundlyConfigSnapshot lastPushed{};

    bool should_push(const RoundlyConfigSnapshot& next) const noexcept {
        return config_snapshot_push_needed(hasPushed, lastPushed, next);
    }

    void mark_pushed(const RoundlyConfigSnapshot& next) noexcept {
        lastPushed = next;
        hasPushed = true;
    }

    void invalidate() noexcept {
        hasPushed = false;
    }

    void reset_for_attach() noexcept {
        hasPushed = false;
        lastPushed = RoundlyConfigSnapshot{};
    }
};

struct StateMotionPlan {
    bool styleChanged = false;
    bool stopDecorations = false;
    bool motionAllowed = true;
    bool useSpring = false;
    bool useSmoothstep = true;
    uint32_t delayMs = 0u;
    uint32_t durationMs = 0u;
    DynamicStateId fromState = DynamicStateId::Desktop;
    DynamicStateId toState = DynamicStateId::Desktop;
};

// Pure state transition motion policy:
// - equal effective styles -> no rebuild, duration 0
// - Start/Search light-tone change 120-160 ms
// - Maximized full-width expansion 180-220 ms without spring
// - Fullscreen/BatterySaver/HighContrast/system motion off -> stop decorations immediately
StateMotionPlan plan_state_motion(
    const EffectiveConfig& previous,
    const EffectiveConfig& next,
    const StateSignals& nextSignals,
    bool systemAnimationsEnabled) noexcept;

enum class MotionPeer : uint32_t {
    Tap = 0,
    Render = 1
};

enum class MotionRejectReason : uint32_t {
    None = 0,
    Invalid = 1,
    NoCaps = 2,
    StaleEpoch = 3,
    StaleGeneration = 4,
    DuplicateTransition = 5,
    Expired = 6,
    StaleReady = 7,
    SurfaceNotPrepared = 8,
    DuplicateReady = 9,
    SurfaceNotInUse = 10,
    StaleQpc = 11,
    StalePress = 12,
    FutureGeneration = 13,
    FutureEpoch = 14,
    PrepareTimeout = 15
};

struct MotionPeerCapsState {
    bool negotiated = false;
    bool queryFailed = false;
    uint32_t version = 0u;
    uint32_t flags = 0u;
    uint32_t notReadyAttempts = 0u;
    uint32_t readinessGeneration = 0u;
};

// Bounded retries for peers that are simply not ready yet (worker still starting).
inline constexpr uint32_t kMotionCapsMaxNotReadyAttempts = 3u;

// Per-peer exponential backoff for MotionCaps re-probes and delivery-failure warning logs.
struct CapsRetryBackoff {
    static constexpr uint32_t kInitialMs = 250u;
    static constexpr uint32_t kMaxMs = 2000u;
    static constexpr uint64_t kLogThrottleMs = 2000ull;

    uint64_t nextRetryTick[2] = { 0ull, 0ull };
    uint32_t backoffMs[2] = { 0u, 0u };
    uint64_t lastWarnTick[2] = { 0ull, 0ull };

    static constexpr size_t peer_index(MotionPeer peer) noexcept {
        return (peer == MotionPeer::Render) ? 1u : 0u;
    }

    // Returns true if a caps re-probe is allowed now; when allowed, advances the backoff deadline.
    bool try_arm_retry(MotionPeer peer, uint64_t nowTick) noexcept {
        const size_t idx = peer_index(peer);
        if (nowTick < nextRetryTick[idx]) {
            return false;
        }
        const uint32_t nextDelay = (backoffMs[idx] == 0u)
            ? kInitialMs
            : ((backoffMs[idx] * 2u > kMaxMs) ? kMaxMs : (backoffMs[idx] * 2u));
        backoffMs[idx] = nextDelay;
        nextRetryTick[idx] = nowTick + nextDelay;
        return true;
    }

    void reset_peer(MotionPeer peer) noexcept {
        const size_t idx = peer_index(peer);
        nextRetryTick[idx] = 0ull;
        backoffMs[idx] = 0u;
    }

    void reset_all() noexcept {
        reset_peer(MotionPeer::Tap);
        reset_peer(MotionPeer::Render);
    }

    bool should_log_warn(MotionPeer peer, uint64_t nowTick) noexcept {
        const size_t idx = peer_index(peer);
        if (lastWarnTick[idx] != 0ull && nowTick >= lastWarnTick[idx] &&
            (nowTick - lastWarnTick[idx]) < kLogThrottleMs) {
            return false;
        }
        lastWarnTick[idx] = nowTick;
        return true;
    }
};

struct MotionMonitorState {
    uint32_t epoch = 0u;
    uint32_t generation = 0u;
    uint64_t lastTransitionId = 0u;
    bool hasPlan = false;
    bool hasPreparedSurface = false;
    uint64_t preparedTransitionId = 0u;
    bool surfaceReady = false;
    uint64_t readyTransitionId = 0u;
    bool surfaceInUse = false;
    // Legacy diagnostic flag for the active/prepared surface. Ready/Prepare gating uses
    // releasedTransitionIds so a retired surface release cannot invalidate a newer one.
    bool surfaceReleased = false;
    uint64_t releasedTransitionId = 0u;
    // Bounded per-epoch history makes duplicate Released idempotent and keeps can_release_surface
    // valid when active and retired releases arrive in either order.
    static constexpr uint32_t kReleasedTransitionHistoryCapacity = 16u;
    std::array<uint64_t, kReleasedTransitionHistoryCapacity> releasedTransitionIds{};
    uint32_t releasedTransitionCount = 0u;
    // v1.3 pointer/press tracking independent from plan progression (static layout initial pair).
    bool hasPointer = false;
    uint32_t pointerEpoch = 0u;
    uint32_t pointerGeneration = 0u;
    uint64_t lastPointerQpc = 0u;
    bool pressActive = false;
    uint32_t pressEpoch = 0u;
    uint32_t pressGeneration = 0u;
    // v1.3 surface lifecycle: prepare deadline, retired surface awaiting Released.
    uint64_t prepareQpc = 0u;
    bool hasRetiredSurface = false;
    uint64_t retiredTransitionId = 0u;
    // R14-W2: Ready delivery confirmation. When set, the Ready was validated and forwarded
    // but TAP has not Acked it yet; surfaceReady stays false until confirm_surface_ready_delivered.
    bool readyDeliveryPending = false;
    uint64_t pendingReadyTransitionId = 0u;
};

struct MotionRouteDecision {
    bool accepted = false;
    bool forward = false;
    bool staticFallback = false;
    MotionRejectReason reason = MotionRejectReason::None;
};

// Daemon-side motion router: caps negotiation, epoch/generation ordering, duplicate suppression,
// surface Prepare/Ready/Released gate. Pure logic (no IPC, no threads) for deterministic tests.
class MotionRouter {
public:
    void reset_all() noexcept;
    // Connection/session break: caps and epochs must be renegotiated; in-use surface guard remains.
    void reset_connection() noexcept;

    void note_peer_caps(MotionPeer peer, bool ok, const RoundlyMotionCapsPayload& caps) noexcept;
    // Transport failure / peer not listening yet: retry is bounded per readiness generation.
    void note_peer_not_ready(MotionPeer peer) noexcept;
    // Readiness signal (heartbeat, worker analysis event, successful status/prep):
    // advances generation and re-enables bounded retries for a not-ready peer.
    void note_peer_ready(MotionPeer peer) noexcept;
    // Forwarding to the peer failed or was refused: drop caps until renegotiation.
    void note_delivery_failure(MotionPeer peer) noexcept;
    bool should_query_caps(MotionPeer peer) const noexcept;
    MotionPeerCapsState peer_caps(MotionPeer peer) const noexcept;
    bool can_forward_plan() const noexcept;
    bool can_forward_pointer() const noexcept;
    bool can_forward_surface_state() const noexcept;

    MotionRouteDecision route_plan(
        const RoundlyMotionPlanHeader& header,
        const RoundlyMotionPlanRecord* records,
        size_t payloadBytes,
        uint64_t nowQpc,
        uint64_t qpcHz = kMotionQpcHzDefault) noexcept;
    MotionRouteDecision route_pointer(const RoundlyMotionPointerPayload& pointer) noexcept;
    bool note_surface_prepare(
        uint32_t monitorKey,
        uint32_t epoch,
        uint32_t generation,
        uint64_t transitionId,
        uint64_t nowQpc = 0u) noexcept;
    MotionRouteDecision route_surface_state(
        const RoundlySurfaceStatePayload& state,
        uint64_t nowQpc = 0u,
        uint64_t qpcHz = kMotionQpcHzDefault,
        bool requireDeliveryConfirm = false) noexcept;
    // R14-W2: TAP Acked the forwarded Ready: commit the surface as ready/in-use.
    bool confirm_surface_ready_delivered(uint32_t monitorKey, uint64_t transitionId) noexcept;
    // R14-W2: TAP delivery of Ready failed: roll back any unconfirmed Ready so a retry
    // forwards cleanly instead of being rejected as DuplicateReady.
    void note_surface_ready_delivery_failed(uint32_t monitorKey, uint64_t transitionId) noexcept;
    bool expire_prepared_surface(
        uint32_t monitorKey,
        uint64_t nowQpc,
        uint64_t qpcHz = kMotionQpcHzDefault) noexcept;
    bool can_release_surface(uint32_t monitorKey, uint64_t transitionId) const noexcept;
    bool has_monitor(uint32_t monitorKey) const noexcept;
    MotionMonitorState monitor_state(uint32_t monitorKey) const noexcept;
    void prune_to_known_monitors(const std::vector<uint32_t>& activeKeys) noexcept;

private:
    MotionPeerCapsState& peer_slot(MotionPeer peer) noexcept;
    const MotionPeerCapsState& peer_slot(MotionPeer peer) const noexcept;
    static bool caps_allow(const MotionPeerCapsState& c, uint32_t flag) noexcept;

    MotionPeerCapsState tapCaps_{};
    MotionPeerCapsState renderCaps_{};
    std::unordered_map<uint32_t, MotionMonitorState> monitors_;
};

// Query current taskbar edge via SHAppBarMessage.
TaskbarEdge query_taskbar_edge() noexcept;

// Detect known live wallpaper hosts (Wallpaper Engine, Lively, etc.) attached to WorkerW/Progman.
bool detect_live_wallpaper() noexcept;

// Query SystemUsesLightTheme (not AppsUseLightTheme) and EnableTransparency from an open Personalize registry key.
ShellThemeSignals query_personalize_key_signals(HKEY personalizeKey) noexcept;

// Query Windows shell theme (SystemUsesLightTheme), EnableTransparency, and High Contrast (SPI_GETHIGHCONTRAST).
ShellThemeSignals query_shell_theme_signals() noexcept;

// Snapshot current window/power state on demand (called only on events, never on a timer).
StateSignals collect_current_state_signals(bool batterySaverActive) noexcept;

// Strictly event-driven monitor:
// - Targeted top-level SetWinEventHook (NO EVENT_OBJECT_LOCATIONCHANGE / SHOW / HIDE / DESTROY storm)
// - RegisterShellHookWindow for top-level window lifecycle notifications
// - RegisterPowerSettingNotification (GUID_POWER_SAVING_STATUS)
// - TaskbarCreated message support
class EventDrivenStateMonitor {
public:
    using StateCallback = std::function<void(const StateSignals&, DynamicStateId)>;
    using TaskbarCreatedCallback = std::function<void()>;
    using WallpaperChangedCallback = std::function<void()>;

    EventDrivenStateMonitor() = default;
    ~EventDrivenStateMonitor();

    EventDrivenStateMonitor(const EventDrivenStateMonitor&) = delete;
    EventDrivenStateMonitor& operator=(const EventDrivenStateMonitor&) = delete;

    bool start(
        HWND hostHwnd,
        StateCallback onStateChanged,
        TaskbarCreatedCallback onTaskbarCreated = nullptr,
        WallpaperChangedCallback onWallpaperChanged = nullptr);
    void stop();

    // Forward host window messages here from WndProc. Returns true if handled.
    bool handle_window_message(UINT msg, WPARAM wParam, LPARAM lParam);

    // Manually trigger a re-evaluation (e.g., on startup or after explorer restart).
    void refresh();

    StateSignals current_signals() const;
    DynamicStateId current_state() const;
    UINT taskbar_created_msg() const noexcept { return taskbarCreatedMsg_; }
    bool should_refresh_env_on_window_event(uint64_t nowTick) const noexcept;
    bool has_cached_taskbar_edge() const noexcept;
    TaskbarEdge cached_taskbar_edge() const noexcept;
    void set_cached_taskbar_edge_for_test(TaskbarEdge edge, uint64_t lastEnvRefreshTick = 0ull) noexcept;

    static constexpr UINT_PTR kStateEvalDebounceTimerId = 0x53544154u; // "STAT"
    static constexpr UINT kStateEvalDebounceMs = 50u;
    static constexpr uint64_t kEnvRefreshThrottleMs = 2000ull;

private:
    static void CALLBACK win_event_proc(
        HWINEVENTHOOK hook,
        DWORD event,
        HWND hwnd,
        LONG idObject,
        LONG idChild,
        DWORD eventThread,
        DWORD eventTime);

    void on_win_event(DWORD event, HWND hwnd, LONG idObject, LONG idChild);
    void schedule_debounced_eval(bool refreshEnvironment, bool refreshTheme = false);
    void evaluate_and_notify(bool forceNotify, bool refreshEnvironment, bool refreshTheme = false);

    HWND hostHwnd_ = nullptr;
    UINT taskbarCreatedMsg_ = 0;
    UINT shellHookMsg_ = 0;
    bool shellHookRegistered_ = false;
    HPOWERNOTIFY powerNotify_ = nullptr;
    std::vector<HWINEVENTHOOK> hooks_;

    mutable std::mutex mutex_;
    bool batterySaver_ = false;
    bool cachedLiveWallpaper_ = false;
    std::vector<uint32_t> cachedLiveWallpaperMonitors_;
    ShellThemeSignals cachedTheme_{};
    TaskbarEdge cachedTaskbarEdge_ = TaskbarEdge::Bottom;
    bool hasCachedTaskbarEdge_ = false;
    uint64_t lastEnvRefreshTick_ = 0ull;
    bool pendingRefreshEnv_ = false;
    bool pendingRefreshTheme_ = false;
    bool debounceTimerActive_ = false;
    StateSignals lastSignals_{};
    DynamicStateId lastState_ = DynamicStateId::Desktop;
    bool initialized_ = false;

    StateCallback onStateChanged_;
    TaskbarCreatedCallback onTaskbarCreated_;
    WallpaperChangedCallback onWallpaperChanged_;

    static EventDrivenStateMonitor* activeInstance_;
};

struct MonitorAppearanceEntry {
    uint32_t monitorKey = 0;
    uint32_t widthPx = 0;
    uint32_t heightPx = 0;
    bool hasLayoutSize = false;
    bool hasAnalysis = false;
    bool analysisDirty = false;
    uint64_t expectedMinGeneration = 0;
    bool hasRequestedAppearance = false;
    bool hasAppliedAppearance = false;
    bool surfaceTransferred = false;
    bool surfaceRetryUsedForRevision = false;
    uint32_t lastSurfaceRetryRevision = 0;
    // R14-W2 Surface v2: last transferred SurfaceKey and last forwarded PresentedSurface.
    bool hasTransferredSurfaceKey = false;
    SurfaceKey transferredSurfaceKey{};
    bool hasForwardedPresented = false;
    RoundlyPresentedSurfacePayload forwardedPresented{};
    // R14-W2: honest T1 fallback latched by the SurfaceTruthWatchdog after repeated
    // recovery failures; cleared on config change / explorer reattach / power resume.
    bool t1FallbackLatched = false;
    RoundlyWallpaperAnalysisPayload analysis{};
    RoundlyMonitorAppearancePayload requestedAppearance{};
    RoundlyMonitorAppearancePayload appliedAppearance{};
};

struct SurfaceTransferArgs {
    uint32_t targetPid = 0;
    uint32_t monitorKey = 0;
    uint32_t widthPx = 0;
    uint32_t heightPx = 0;
    uint64_t epoch = 0;
    int maxRetries = 10;
    uint32_t configRevision = 0;
    uint64_t serial = 0;
};

inline RoundlySurfaceRequestPayload build_surface_request_payload(const SurfaceTransferArgs& args) noexcept {
    RoundlySurfaceRequestPayload req{};
    req.targetPid = args.targetPid;
    req.monitorKey = args.monitorKey;
    req.widthPx = args.widthPx;
    req.heightPx = args.heightPx;
    return req;
}

struct MonitorRoutingDecision {
    bool valid = false;
    bool needsRenderPrep = false;
    bool needSurfaceTransfer = false;
    uint32_t monitorKey = 0;
    uint32_t widthPx = 0;
    uint32_t heightPx = 0;
    RoundlyMonitorAppearancePayload payload{};
};

struct AppliedAppearanceAction {
    bool accepted = false;
    bool rerouteMonitorToT2 = false;
    bool retrySurfaceTransfer = false;
    uint32_t monitorKey = 0;
};

// Query canonical FNV-1a key of the primary monitor (or 0 if unavailable).
uint32_t query_primary_monitor_key() noexcept;

// Enumerate active monitor topology keys (FNV-1a of monitor rect) and validate keys against it.
std::vector<uint32_t> query_active_monitor_keys() noexcept;
bool is_active_monitor_key(uint32_t monitorKey) noexcept;

// D01: immutable registration gate for explorer exit wait callbacks.
// A late exit message from an old registration must never clear a newer watch.
class ExplorerWatchGate {
public:
    uint64_t begin_watch(DWORD pid) noexcept;
    void clear_watch() noexcept;
    bool is_current(uint64_t generation, DWORD pid) const noexcept;
    uint64_t generation() const noexcept { return generation_; }
    DWORD watched_pid() const noexcept { return watchedPid_; }

private:
    uint64_t generation_ = 0;
    DWORD watchedPid_ = 0;
};

// D01: true when an attach observes a different explorer PID and must drop stale attach state.
bool explorer_pid_transition_requires_reattach(uint32_t prevPid, DWORD newPid) noexcept;

// D02: bounded render restart budget (max restarts per sliding window) with one delayed retry.
class RenderRestartBudget {
public:
    static constexpr size_t kMaxRestarts = 3;
    static constexpr uint64_t kWindowMs = 60000;

    bool record_restart(uint64_t nowMs) noexcept;
    bool can_restart(uint64_t nowMs) noexcept;
    std::optional<uint64_t> next_retry_delay_ms(uint64_t nowMs) noexcept;
    size_t recent_count(uint64_t nowMs) noexcept;
    void reset() noexcept { timestamps_.clear(); }

private:
    void prune(uint64_t nowMs) noexcept;
    std::deque<uint64_t> timestamps_;
};

// P0-G2: true when fullscreen gaming/app covers every tracked monitor (or legacy global fullscreen).
bool all_monitors_fullscreen(
    const StateSignals& signals,
    const std::vector<uint32_t>& trackedMonitorKeys) noexcept;

// R13/GA-10: pure lazy-render decision helper. True when a render worker is required
// either because wallpaper analysis is pending or because the effective material
// routes to T2_BakedExact / T3_LiveExact (needsRenderPrep), respecting fullscreen pause.
bool config_needs_render_worker(
    const RoundlyConfigSnapshot& cfg,
    const StateSignals& signals,
    bool sessionMicaBrushUnavailable,
    bool analysisPending) noexcept;

bool config_needs_render_worker(
    const RoundlyConfigSnapshot& cfg,
    const StateSignals& signals,
    bool sessionMicaBrushUnavailable,
    bool analysisPending,
    const std::vector<uint32_t>& trackedMonitorKeys) noexcept;

// Query monotonic unbiased time in milliseconds (excludes S0ix/standby sleep time).
uint64_t query_unbiased_time_ms() noexcept;

struct SessionPowerState {
    bool displayOff = false;
    bool suspended = false;
    bool sessionLocked = false;
    bool rdpDisconnected = false;

    bool is_paused() const noexcept {
        return displayOff || suspended || sessionLocked || rdpDisconnected;
    }
};

// R13: lazy render worker lifecycle state machine (30s idle stop, intentional vs crash exit).
class RenderLifecycleController {
public:
    static constexpr uint64_t kIdleStopDelayMs = 30000ull;
    static constexpr DWORD kDeviceLostExitCode = 3u;

    enum class LifecycleAction {
        None = 0,
        StartRender = 1,
        ScheduleIdleStop = 2,
        CancelIdleStop = 3,
        StopRenderIdle = 4
    };

    enum class ExitClassification {
        IntentionalStop = 0,
        UnexpectedCrash = 1,
        CleanExit = 2,
        DeviceLost = 3,
        // F2: duplicate render instance exited because another roundly_render holds the
        // single-instance mutex (exitCode == 2). Non-crash: must NOT consume restart
        // budget and must NOT tear down an active sibling worker.
        DuplicateInstance = 4
    };

    static constexpr DWORD kDuplicateInstanceExitCode = 2u;

    LifecycleAction evaluate(
        bool needed,
        bool running,
        uint64_t nowMs,
        uint64_t* outRemainingMs = nullptr) noexcept;

    void mark_intentional_stop_started() noexcept;
    void note_process_started() noexcept;
    ExitClassification classify_exit() noexcept;
    ExitClassification classify_exit(DWORD exitCode) noexcept;

    bool idle_timer_armed() const noexcept { return idleTimerArmed_; }
    bool intentional_stop_in_flight() const noexcept { return intentionalStopInFlight_; }

private:
    bool running_ = false;
    bool idleTimerArmed_ = false;
    uint64_t idleSinceMs_ = 0;
    bool intentionalStopInFlight_ = false;
};

// R13: daemon CLI parsing (pure) and --try safe preview helpers.
struct DaemonCliOptions {
    bool selfCheck = false;
    bool detachTap = false;
    bool installAutostart = false;
    bool uninstallAutostart = false;
    bool tryMode = false;
};

DaemonCliOptions parse_daemon_cli_args(const std::vector<std::wstring>& args) noexcept;
RoundlyConfigSnapshot make_try_mode_config() noexcept;

class IpcClientPool;

bool execute_try_mode_teardown_ipc(
    IpcClientPool& pool,
    const std::wstring& tapPipeName,
    const std::wstring& renderPipeName,
    bool tapAttached,
    bool renderRunning,
    IpcExpectedServer tapExpected = IpcExpectedServer::Tap,
    IpcExpectedServer renderExpected = IpcExpectedServer::Render) noexcept;

// D09: separate monitoring from ownership for an already running render worker peer.
enum class RenderPeerAction {
    None = 0,
    AdoptMonitorOnly = 1,
    SpawnOwned = 2
};

struct RenderPeerFacts {
    bool pingOk = false;
    bool verifiedSameUserSession = false;
    bool verifiedImageName = false;
    bool alreadyOwned = false;
};

RenderPeerAction decide_render_peer_action(const RenderPeerFacts& facts) noexcept;

// F2/P1-2: pure Start-menu host classification. Recognizes both the classic
// StartMenuExperienceHost.exe host and the Windows 11 26H2 ShellHost.exe host
// (window class ShellUXFrameWindowClass). Used for StartOpen detection and for
// excluding shell host windows from is_user_app_window().
bool is_start_menu_host_process(const std::wstring& procBasename, const std::wstring& windowClass) noexcept;
bool is_search_host_process(const std::wstring& procBasename) noexcept;
bool is_shell_host_window_class(const std::wstring& windowClass) noexcept;

// D11: pure foreground fullscreen candidate classification (filters hidden, cloaked and service windows).
struct FullscreenWindowTraits {
    bool visible = false;
    bool iconic = false;
    bool cloaked = false;
    bool shellDesktopClass = false;
    bool coversMonitor = false;
    bool hasCaption = false;
    bool hasBorder = false;
    bool toolWindow = false;
    bool noActivate = false;
    bool hasOwnerWithoutAppWindow = false;
    bool ownerSameProcess = false;
};

bool is_fullscreen_window_candidate(const FullscreenWindowTraits& traits) noexcept;

// D04: analysis response validation helpers for explicit monitor keys and wildcard requests.
bool analysis_response_matches_request(uint32_t requestedKey, uint32_t responseKey) noexcept;
bool analysis_response_is_primary(
    uint32_t responseKey,
    uint32_t requestedKey,
    uint32_t coordinatorPrimaryKey,
    uint32_t osPrimaryKey) noexcept;

enum class DispatchKind {
    PushConfig,
    PushSelectorProfile,
    ForwardLayout,
    ForwardSurface,
    RequestAndForwardSurface,
    NotifyWallpaperChanged,
    SyncMonitorAnalysis,
    PushMonitorAppearance,
    RemoveMonitorAppearance,
    ResetAll,
    NegotiateMotionCaps,
    ForwardMotionPlan,
    ForwardMotionPointer,
    ForwardSurfaceState,
    RefreshRenderStatus,
    SyncPresentedSurface,
    InvalidateTapSurface
};

struct DispatchItem {
    DispatchKind kind = DispatchKind::PushConfig;
    RoundlyConfigSnapshot config{};
    RoundlySelectorProfile selectorProfile{};
    RoundlyLayoutFrame layout{};
    RoundlySurfaceTransferPayload surface{};
    std::vector<uint8_t> motionPlanBytes;
    RoundlySurfaceStatePayload surfaceState{};
    uint32_t targetPid = 0;
    uint32_t monitorKey = 0;
    uint32_t widthPx = 0;
    uint32_t heightPx = 0;
    uint32_t retryAttempt = 0;
    bool renderOnly = false;
    uint64_t invalidationWorkerEpoch = 0ull;
    uint64_t invalidationSurfaceGen = 0ull;
};

// Bounded coalescing dispatch queue: replaceable per-kind/per-key jobs are merged,
// control commands are never evicted by capacity pressure.
class DaemonDispatchQueue {
public:
    static constexpr size_t kMaxItems = 64u;

    void clear() noexcept { items_.clear(); }
    bool empty() const noexcept { return items_.empty(); }
    size_t size() const noexcept { return items_.size(); }
    bool contains(DispatchKind kind, uint32_t monitorKey) const noexcept;
    void push_front(const DispatchItem& item);
    void enqueue(const DispatchItem& item, uint32_t* evictedWakeMonitor = nullptr);
    bool pop_front(DispatchItem& out);
    auto begin() const noexcept { return items_.begin(); }
    auto end() const noexcept { return items_.end(); }

    static bool is_replaceable(DispatchKind kind) noexcept;
    static bool is_control(DispatchKind kind) noexcept;

private:
    static uint32_t item_key(const DispatchItem& item) noexcept;
    std::deque<DispatchItem> items_;
};

// Per-monitor Astra Material-First routing matrix, epoch/serial tracking, and appearance cache.
class MonitorAppearanceCoordinator {
public:
    explicit MonitorAppearanceCoordinator(uint64_t daemonEpoch = 1) noexcept;

    void set_daemon_epoch(uint64_t epoch) noexcept;
    uint64_t daemon_epoch() const noexcept { return daemonEpoch_; }
    uint64_t next_serial() const noexcept { return nextSerial_; }
    uint32_t primary_monitor_key() const noexcept { return primaryMonitorKey_; }
    bool session_mica_brush_unavailable() const noexcept { return sessionMicaBrushUnavailable_; }

    void reset_all(bool clearSessionMicaFallback = true) noexcept;
    void on_explorer_session_changed() noexcept;
    void on_theme_or_transparency_changed(const StateSignals& prevSignals, const StateSignals& nextSignals) noexcept;

    // Track known monitor layout dimensions; returns true if dimensions changed on a previously transferred monitor.
    bool note_layout_frame(uint32_t monitorKey, uint32_t widthPx, uint32_t heightPx) noexcept;
    void set_known_monitor_keys(const std::vector<uint32_t>& keys) noexcept;
    bool is_known_monitor_key(uint32_t monitorKey) const noexcept;
    void prune_unknown_monitors() noexcept;
    size_t entry_count() const noexcept { return entries_.size(); }
    static constexpr size_t kMaxMonitoredKeys = 32u;
    void mark_surface_transferred(uint32_t monitorKey, bool transferred) noexcept;
    void remove_monitor(uint32_t monitorKey) noexcept;

    // R14-W2 Surface v2 transfer/presented tracking.
    void note_surface_v2_transferred(uint32_t monitorKey, const SurfaceKey& key) noexcept;
    bool transferred_surface_key(uint32_t monitorKey, SurfaceKey& outKey) const noexcept;
    void note_presented_surface_forwarded(uint32_t monitorKey, const RoundlyPresentedSurfacePayload& presented) noexcept;
    bool forwarded_presented_surface(uint32_t monitorKey, RoundlyPresentedSurfacePayload& outPresented) const noexcept;
    // Worker epoch of the recorded analysis (0 when unknown): presented payloads from a
    // strictly older epoch belong to a retired worker and must be rejected.
    uint64_t analysis_worker_epoch(uint32_t monitorKey) const noexcept;

    // R14-W2 honest T1 fallback latch (SurfaceTruthWatchdog escalation exhaustion).
    bool latch_t1_fallback(uint32_t monitorKey) noexcept;
    void clear_t1_fallback(uint32_t monitorKey) noexcept;
    void clear_all_t1_fallbacks() noexcept;
    bool t1_fallback_latched(uint32_t monitorKey) const noexcept;
    bool all_tracked_monitors_t1_latched() const noexcept;
    void record_device_lost_fallback() noexcept;

    bool record_wallpaper_analysis(const RoundlyWallpaperAnalysisPayload& payload, bool requestedAsPrimary = false) noexcept;
    void mark_analysis_dirty(uint32_t monitorKey, uint64_t minGeneration = 0) noexcept;
    bool needs_analysis_sync(uint32_t monitorKey) const noexcept;
    bool has_analysis(uint32_t monitorKey) const noexcept;
    std::vector<uint32_t> analyzed_monitor_keys() const;
    // D04: expand a wildcard (0) or explicit monitor event into concrete keys to sync.
    std::vector<uint32_t> analysis_sync_targets(uint32_t monitorKey) const;
    std::vector<uint32_t> tracked_monitor_keys() const;

    MonitorRoutingDecision evaluate_monitor(
        uint32_t monitorKey,
        const RoundlyConfigSnapshot& cfg,
        const StateSignals& signals,
        bool globalEnabled) noexcept;

    AppliedAppearanceAction on_tap_applied(const RoundlyMonitorAppearancePayload& applied) noexcept;

    bool query_monitor_appearance(
        uint32_t requestedMonitorKey,
        uint32_t osPrimaryMonitorKey,
        RoundlyMonitorAppearancePayload& outAppearance,
        std::string& outError) const;

private:
    uint32_t resolve_target_key(uint32_t monitorKey) const noexcept;

    uint64_t daemonEpoch_ = 1;
    uint64_t nextSerial_ = 0;
    uint32_t primaryMonitorKey_ = 0;
    bool sessionMicaBrushUnavailable_ = false;
    bool topologyFilterEnabled_ = false;
    std::unordered_set<uint32_t> knownMonitorKeys_;
    std::unordered_map<uint32_t, MonitorAppearanceEntry> entries_;
};

struct PendingAnalysisRetry {
    uint32_t monitorKey = 0;
    uint64_t resetEpoch = 0;
    uint32_t nextAttemptIndex = 1;
    std::chrono::steady_clock::time_point nextAttemptAt{};
};

// Bounded non-blocking retry & debounce state for IPC 17 SyncMonitorAnalysis / PrepareRender.
class MonitorAnalysisRetryTracker {
public:
    static constexpr uint32_t kMaxRetries = 8u;
    static constexpr std::chrono::milliseconds kRetryInterval{ 350 };

    explicit MonitorAnalysisRetryTracker(
        uint32_t maxRetries = kMaxRetries,
        std::chrono::milliseconds interval = kRetryInterval) noexcept
        : maxRetries_(maxRetries), interval_(interval) {}

    uint32_t max_retries() const noexcept { return maxRetries_; }
    std::chrono::milliseconds interval() const noexcept { return interval_; }

    bool schedule_retry(
        uint32_t monitorKey,
        uint64_t resetEpoch,
        uint32_t nextAttemptIndex,
        std::chrono::steady_clock::time_point now) noexcept;

    bool has_pending(uint32_t monitorKey, uint64_t currentEpoch) const noexcept;
    void cancel_for_monitor(uint32_t monitorKey, bool alsoCancelPrimaryWildcard = false) noexcept;
    void cancel_all() noexcept;

    std::optional<std::chrono::steady_clock::time_point> next_due_time(uint64_t currentEpoch) noexcept;
    std::vector<std::pair<uint32_t, uint32_t>> pop_due(
        uint64_t currentEpoch,
        std::chrono::steady_clock::time_point now);

    size_t pending_count() const noexcept { return pending_.size(); }

private:
    void purge_stale_epochs(uint64_t currentEpoch) noexcept;

    uint32_t maxRetries_ = kMaxRetries;
    std::chrono::milliseconds interval_{ kRetryInterval };
    std::unordered_map<uint32_t, PendingAnalysisRetry> pending_;
};

// R14-W2: per-monitor full-scene cache {config, appearance, RoundlyLayoutFrame} plus the
// latest transferred SurfaceKey and forwarded PresentedSurface. Pure data store (no IPC,
// no threads); the daemon records every valid layout/config/appearance/transfer/presented
// event here so a started/restarted/recovered render worker can always receive the full
// effective scene replay (SetConfig + PrepareRender + every cached layout frame).
class MonitorSceneCache {
public:
    static constexpr size_t kMaxMonitors = 32u;

    void note_layout_frame(const RoundlyLayoutFrame& frame) noexcept;
    void note_config(const RoundlyConfigSnapshot& cfg) noexcept;
    void note_appearance(uint32_t monitorKey, const RoundlyMonitorAppearancePayload& appearance) noexcept;
    void note_transferred_key(uint32_t monitorKey, const SurfaceKey& key) noexcept;
    void note_presented(uint32_t monitorKey, const RoundlyPresentedSurfacePayload& presented) noexcept;

    bool layout_frame(uint32_t monitorKey, RoundlyLayoutFrame& outFrame) const noexcept;
    bool config(RoundlyConfigSnapshot& outCfg) const noexcept;
    bool appearance(uint32_t monitorKey, RoundlyMonitorAppearancePayload& outAppearance) const noexcept;
    bool transferred_key(uint32_t monitorKey, SurfaceKey& outKey) const noexcept;
    bool presented(uint32_t monitorKey, RoundlyPresentedSurfacePayload& outPresented) const noexcept;

    std::vector<uint32_t> monitors_with_layout() const;
    void remove_monitor(uint32_t monitorKey) noexcept;
    void prune_to_known_monitors(const std::vector<uint32_t>& activeKeys) noexcept;
    void clear() noexcept;
    size_t monitor_count() const noexcept { return records_.size(); }

private:
    struct Record {
        bool hasLayout = false;
        RoundlyLayoutFrame layout{};
        bool hasAppearance = false;
        RoundlyMonitorAppearancePayload appearance{};
        bool hasTransferredKey = false;
        SurfaceKey transferredKey{};
        bool hasPresented = false;
        RoundlyPresentedSurfacePayload presented{};
    };

    Record& record_for(uint32_t monitorKey) noexcept;

    bool hasConfig_ = false;
    RoundlyConfigSnapshot config_{};
    std::unordered_map<uint32_t, Record> records_;
};

// R14-W2: pure deterministic 250 ms surface-truth watchdog. Tracks per-monitor desired
// tier (T2_BakedExact / T3_LiveExact while globalEnabled && needsRenderPrep) vs the actual
// tier TAP confirmed via Applied (kAppearanceSurfaceReady). While any monitor is
// unconverged the daemon runs a 250 ms WM_TIMER; each tick steps the bounded backoff
// schedule (100, 250, 500, 1000, 2000 ms) and, after > 1500 ms without convergence,
// escalates through up to 3 recovery cycles before latching an honest T1 fallback.
// Zero idle CPU: once every monitor converged (or disabled/T0/T1/latched), any_unconverged()
// returns false and the daemon kills the timer immediately.
class SurfaceTruthWatchdog {
public:
    static constexpr uint64_t kTickIntervalMs = 250ull;
    static constexpr uint64_t kRecoveryWindowMs = 1500ull;
    static constexpr uint64_t kStartupGraceMs = 12000ull;
    static constexpr uint32_t kMaxRecoveryCycles = 3u;
    static constexpr uint32_t kBackoffStepCount = 5u;
    static constexpr uint64_t kBackoffStepsMs[kBackoffStepCount] =
        { 100ull, 250ull, 500ull, 1000ull, 2000ull };

    enum class Action : uint32_t {
        None = 0,
        // Step a due backoff attempt: ensure worker, sync analysis/PrepareRender, replay
        // cached layout, transfer surface if missing, run SyncPresentedSurface.
        RetrySync = 1,
        // Recovery cycle 1: full scene replay + force re-transfer + SyncPresentedSurface.
        RecoveryReplay = 2,
        // Recovery cycle 2: restart owned render worker (budget permitting) + full replay.
        RecoveryRestart = 3,
        // Recovery cycle 3: final recovery attempt (full replay + re-transfer + sync).
        RecoveryFinal = 4,
        // 3 failed recovery cycles without TAP confirmation: honest T1 fallback.
        FallbackT1 = 5
    };

    struct TickAction {
        Action action = Action::None;
        uint32_t monitorKey = 0u;
        uint32_t recoveryCycle = 0u;
    };

    void reset() noexcept;
    // Freeze/unfreeze during DisplayOff / S0ix Standby / Session Lock / RDP Disconnect.
    // While paused, tick() produces no recovery actions and any_unconverged() is false.
    // On unpause, anchors shift by the paused duration so sleep never triggers escalation.
    void set_paused(bool paused, uint64_t nowMs) noexcept;
    bool is_paused() const noexcept { return paused_; }
    // Startup/prep grace (12s): suppresses escalation/kill while the worker is starting
    // or preparing backdrop resources, while still allowing bounded RetrySync steps.
    void note_worker_starting(uint32_t monitorKey, uint64_t nowMs) noexcept;
    // Progress-aware suppression: advancing analysis.generation or (surfaceGeneration, presentCount)
    // resets the escalation anchor independently so resize/reset presentCount reset never hides progress.
    void note_progress(uint32_t monitorKey, uint64_t progressToken, uint64_t nowMs) noexcept;
    void note_analysis_progress(uint32_t monitorKey, uint64_t analysisGeneration, uint64_t nowMs) noexcept;
    void note_present_progress(
        uint32_t monitorKey,
        uint64_t surfaceGeneration,
        uint64_t presentCount,
        uint64_t nowMs) noexcept;
    // desiredTier == 0 clears the T2/T3 desire (disabled / SafeMode / T0 / T1 / latched).
    // A changed or newly-desired tier starts a fresh desire phase (backoff + cycles reset).
    void note_desired_tier(uint32_t monitorKey, uint32_t desiredTier, uint64_t nowMs) noexcept;
    // TAP Applied confirmation: effective tier + kAppearanceSurfaceReady flag.
    void note_tap_applied(uint32_t monitorKey, uint32_t effectiveTier, bool surfaceReady, uint64_t nowMs) noexcept;
    void note_t1_fallback_latched(uint32_t monitorKey) noexcept;
    void clear_t1_fallback(uint32_t monitorKey) noexcept;
    void clear_all_t1_fallbacks() noexcept;
    void remove_monitor(uint32_t monitorKey) noexcept;
    void prune_to_known_monitors(const std::vector<uint32_t>& activeKeys) noexcept;

    bool monitor_unconverged(uint32_t monitorKey) const noexcept;
    bool any_unconverged() const noexcept;
    bool converged(uint32_t monitorKey) const noexcept;
    uint32_t recovery_cycles(uint32_t monitorKey) const noexcept;
    uint32_t backoff_attempts(uint32_t monitorKey) const noexcept;
    bool t1_fallback_latched(uint32_t monitorKey) const noexcept;

    // Advances every tracked monitor to nowMs and returns at most one action per monitor
    // (highest priority wins: FallbackT1 > Recovery* > RetrySync).
    std::vector<TickAction> tick(uint64_t nowMs) noexcept;

private:
    struct MonitorTruth {
        bool desiring = false;
        uint32_t desiredTier = 0u;
        uint32_t actualTier = 0u;
        bool tapSurfaceReady = false;
        bool hasTapApplied = false;
        bool t1Latched = false;
        // Desire start or last recovery-cycle start: the > 1500 ms escalation window
        // is measured from here.
        uint64_t escalationAnchorMs = 0u;
        // Desire start: the bounded backoff schedule (cumulative 100/250/500/1000/2000 ms
        // inter-attempt delays) is anchored here and is NOT reset by recovery cycles, so
        // every backoff step observably fires across the unconverged timeline.
        uint64_t backoffStartMs = 0u;
        uint64_t startupGraceUntilMs = 0u;
        uint64_t lastProgressToken = 0ull;
        uint64_t lastAnalysisGeneration = 0ull;
        uint64_t lastPresentSurfaceGen = 0ull;
        uint64_t lastPresentCount = 0ull;
        uint32_t nextBackoffIndex = 0u;
        uint32_t recoveryCycles = 0u;
    };

    static bool tier_desires_exact(uint32_t tier) noexcept;
    bool monitor_converged(const MonitorTruth& st) const noexcept;

    bool paused_ = false;
    uint64_t pausedAtMs_ = 0ull;
    std::unordered_map<uint32_t, MonitorTruth> monitors_;
};

} // namespace roundly::daemon

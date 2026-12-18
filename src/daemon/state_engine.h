#pragma once

#include "roundly_ipc.h"
#include "roundly_types.h"

#include <Windows.h>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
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

    bool operator==(const StateSignals& other) const noexcept = default;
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

struct StateMotionPlan {
    bool styleChanged = false;
    bool stopDecorations = false;
    bool motionAllowed = true;
    bool useSpring = false;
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
    SurfaceNotInUse = 10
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
    bool surfaceReleased = false;
    uint64_t releasedTransitionId = 0u;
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
        uint64_t transitionId) noexcept;
    MotionRouteDecision route_surface_state(const RoundlySurfaceStatePayload& state) noexcept;
    bool can_release_surface(uint32_t monitorKey, uint64_t transitionId) const noexcept;
    bool has_monitor(uint32_t monitorKey) const noexcept;
    MotionMonitorState monitor_state(uint32_t monitorKey) const noexcept;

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
    void evaluate_and_notify(bool forceNotify, bool refreshEnvironment);

    HWND hostHwnd_ = nullptr;
    UINT taskbarCreatedMsg_ = 0;
    UINT shellHookMsg_ = 0;
    bool shellHookRegistered_ = false;
    HPOWERNOTIFY powerNotify_ = nullptr;
    std::vector<HWINEVENTHOOK> hooks_;

    mutable std::mutex mutex_;
    bool batterySaver_ = false;
    bool cachedLiveWallpaper_ = false;
    ShellThemeSignals cachedTheme_{};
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
    void mark_surface_transferred(uint32_t monitorKey, bool transferred) noexcept;
    void remove_monitor(uint32_t monitorKey) noexcept;

    bool record_wallpaper_analysis(const RoundlyWallpaperAnalysisPayload& payload, bool requestedAsPrimary = false) noexcept;
    void mark_analysis_dirty(uint32_t monitorKey, uint64_t minGeneration = 0) noexcept;
    bool needs_analysis_sync(uint32_t monitorKey) const noexcept;
    bool has_analysis(uint32_t monitorKey) const noexcept;
    std::vector<uint32_t> analyzed_monitor_keys() const;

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

} // namespace roundly::daemon

#pragma once

#include "roundly_types.h"

#include <Windows.h>
#include <functional>
#include <mutex>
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

    bool operator==(const StateSignals& other) const noexcept = default;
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

// Query current taskbar edge via SHAppBarMessage.
TaskbarEdge query_taskbar_edge() noexcept;

// Detect known live wallpaper hosts (Wallpaper Engine, Lively, etc.) attached to WorkerW/Progman.
bool detect_live_wallpaper() noexcept;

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
    void evaluate_and_notify(bool forceNotify, bool refreshLiveWallpaper);

    HWND hostHwnd_ = nullptr;
    UINT taskbarCreatedMsg_ = 0;
    UINT shellHookMsg_ = 0;
    bool shellHookRegistered_ = false;
    HPOWERNOTIFY powerNotify_ = nullptr;
    std::vector<HWINEVENTHOOK> hooks_;

    mutable std::mutex mutex_;
    bool batterySaver_ = false;
    bool cachedLiveWallpaper_ = false;
    StateSignals lastSignals_{};
    DynamicStateId lastState_ = DynamicStateId::Desktop;
    bool initialized_ = false;

    StateCallback onStateChanged_;
    TaskbarCreatedCallback onTaskbarCreated_;
    WallpaperChangedCallback onWallpaperChanged_;

    static EventDrivenStateMonitor* activeInstance_;
};

} // namespace roundly::daemon

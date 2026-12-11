#include "state_engine.h"

#include <dwmapi.h>
#include <powrprof.h>
#include <shellapi.h>

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <string>

#pragma comment(lib, "dwmapi.lib")

namespace roundly::daemon {

namespace {

// Custom message posted from WinEvent callbacks if needed, or handled directly on UI thread
// (SetWinEventHook with WINEVENT_OUTOFCONTEXT delivers callbacks directly on the thread
// that installed the hook when pumping messages).

std::wstring get_window_class(HWND hwnd) {
    wchar_t buf[128]{};
    int len = GetClassNameW(hwnd, buf, static_cast<int>(std::size(buf)));
    return (len > 0) ? std::wstring(buf, static_cast<size_t>(len)) : std::wstring{};
}

std::wstring get_process_basename(DWORD pid) {
    if (pid == 0) return {};
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return {};
    wchar_t buf[MAX_PATH]{};
    DWORD size = static_cast<DWORD>(std::size(buf));
    std::wstring result;
    if (QueryFullProcessImageNameW(hProc, 0, buf, &size) && size > 0) {
        std::wstring full(buf, size);
        auto pos = full.find_last_of(L"\\/");
        result = (pos == std::wstring::npos) ? full : full.substr(pos + 1);
        std::transform(result.begin(), result.end(), result.begin(),
            [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    }
    CloseHandle(hProc);
    return result;
}

bool is_cloaked_window(HWND hwnd) {
    DWORD cloaked = 0;
    HRESULT hr = DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return SUCCEEDED(hr) && cloaked != 0;
}

bool is_shell_desktop_class(const std::wstring& cls) {
    return cls == L"Progman" ||
           cls == L"WorkerW" ||
           cls == L"Shell_TrayWnd" ||
           cls == L"Shell_SecondaryTrayWnd" ||
           cls == L"NotifyIconOverflowWindow" ||
           cls == L"TopLevelWindowForOverflowXamlIsland";
}

bool is_user_app_window(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd)) return false;
    if (IsIconic(hwnd)) return false;
    if (is_cloaked_window(hwnd)) return false;

    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TOOLWINDOW) != 0) return false;
    if ((exStyle & WS_EX_NOACTIVATE) != 0) return false;

    HWND owner = GetWindow(hwnd, GW_OWNER);
    if (owner != nullptr && (exStyle & WS_EX_APPWINDOW) == 0) return false;

    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return false;
    if ((rc.right - rc.left) < 40 || (rc.bottom - rc.top) < 40) return false;

    std::wstring cls = get_window_class(hwnd);
    if (is_shell_desktop_class(cls)) return false;

    // Exclude UWP invisible host shells that are not real app windows
    if (cls == L"Windows.UI.Core.CoreWindow") {
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        std::wstring proc = get_process_basename(pid);
        if (proc == L"startmenuexperiencehost.exe" ||
            proc == L"searchhost.exe" ||
            proc == L"searchapp.exe" ||
            proc == L"shellexperiencehost.exe") {
            return false;
        }
    }
    return true;
}

bool is_window_fullscreen(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    std::wstring cls = get_window_class(hwnd);
    if (is_shell_desktop_class(cls)) return false;

    HMONITOR hMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (!hMon) return false;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hMon, &mi)) return false;

    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return false;

    // A fullscreen window covers the entire monitor rect (not just work area)
    // and typically lacks caption/thickframe (borderless fullscreen or exclusive).
    const bool coversMonitor =
        rc.left <= mi.rcMonitor.left &&
        rc.top <= mi.rcMonitor.top &&
        rc.right >= mi.rcMonitor.right &&
        rc.bottom >= mi.rcMonitor.bottom;
    if (!coversMonitor) return false;

    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const bool hasCaption = (style & WS_CAPTION) == WS_CAPTION;
    const bool hasBorder = (style & WS_THICKFRAME) != 0;
    return !hasCaption || !hasBorder;
}

struct WindowScanContext {
    bool hasVisible = false;
    bool hasMaximized = false;
};

BOOL CALLBACK enum_windows_for_state(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<WindowScanContext*>(lParam);
    if (!is_user_app_window(hwnd)) return TRUE;

    ctx->hasVisible = true;
    if (IsZoomed(hwnd)) {
        ctx->hasMaximized = true;
        return FALSE; // Found highest of visible/maximized; can stop early
    }
    return TRUE;
}

bool query_initial_battery_saver() noexcept {
    SYSTEM_POWER_STATUS sps{};
    if (GetSystemPowerStatus(&sps)) {
        return (sps.SystemStatusFlag & 1u) != 0;
    }
    return false;
}

struct LiveWallpaperScanCtx {
    bool found = false;
};

BOOL CALLBACK enum_worker_children(HWND child, LPARAM lParam) {
    auto* ctx = reinterpret_cast<LiveWallpaperScanCtx*>(lParam);
    if (!IsWindowVisible(child)) return TRUE;

    std::wstring cls = get_window_class(child);
    if (cls == L"SHELLDLL_DefView" || cls == L"SysListView32" || cls == L"FolderView") {
        return TRUE;
    }
    if (cls == L"WPEVideoWallpaper") {
        ctx->found = true;
        return FALSE;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(child, &pid);
    std::wstring proc = get_process_basename(pid);
    if (proc.find(L"wallpaper") != std::wstring::npos ||
        proc.find(L"lively") != std::wstring::npos ||
        proc.find(L"webwallpaper") != std::wstring::npos ||
        proc.find(L"mpv") != std::wstring::npos) {
        ctx->found = true;
        return FALSE;
    }
    return TRUE;
}

BOOL CALLBACK enum_top_for_live_wallpaper(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<LiveWallpaperScanCtx*>(lParam);
    std::wstring cls = get_window_class(hwnd);
    if (cls == L"WorkerW" || cls == L"Progman") {
        EnumChildWindows(hwnd, enum_worker_children, lParam);
        if (ctx->found) return FALSE;
    }
    return TRUE;
}

} // namespace

DynamicStateId resolve_dynamic_state(const StateSignals& signals) noexcept {
    if (signals.fullscreenApp) return DynamicStateId::FullscreenApp;
    if (signals.batterySaver) return DynamicStateId::BatterySaver;
    if (signals.startOpen) return DynamicStateId::StartOpen;
    if (signals.searchOpen) return DynamicStateId::SearchOpen;
    if (signals.maximizedWindow) return DynamicStateId::MaximizedWindow;
    if (signals.visibleWindow) return DynamicStateId::VisibleWindow;
    return DynamicStateId::Desktop;
}

EffectiveConfig resolve_effective_config(const RoundlyConfigSnapshot& cfg, const StateSignals& signals) noexcept {
    EffectiveConfig eff{};
    eff.state = resolve_dynamic_state(signals);
    eff.enabled = (cfg.enabled != 0);
    eff.material = cfg.baseMaterial;
    eff.layout = cfg.baseLayout;

    const size_t idx = static_cast<size_t>(eff.state);
    if (eff.enabled && idx < static_cast<size_t>(DynamicStateId::Count)) {
        const StateRuleOverride& rule = cfg.states[idx];
        if (rule.enabled != 0) {
            eff.material = rule.material;
            eff.layout = rule.layout;
        }
    }
    return eff;
}

TaskbarEdge query_taskbar_edge() noexcept {
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    if (SHAppBarMessage(ABM_GETTASKBARPOS, &abd)) {
        switch (abd.uEdge) {
            case ABE_LEFT:   return TaskbarEdge::Left;
            case ABE_TOP:    return TaskbarEdge::Top;
            case ABE_RIGHT:  return TaskbarEdge::Right;
            case ABE_BOTTOM:
            default:         return TaskbarEdge::Bottom;
        }
    }
    return TaskbarEdge::Bottom;
}

bool detect_live_wallpaper() noexcept {
    LiveWallpaperScanCtx ctx{};
    EnumWindows(enum_top_for_live_wallpaper, reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

namespace {

StateSignals collect_signals_impl(
    bool batterySaverActive,
    bool refreshLiveWallpaper,
    bool cachedLiveWallpaper) noexcept {
    StateSignals s{};
    s.batterySaver = batterySaverActive;
    s.taskbarEdge = query_taskbar_edge();
    s.liveWallpaperDetected = refreshLiveWallpaper ? detect_live_wallpaper() : cachedLiveWallpaper;

    // Check foreground window for Start / Search / Fullscreen
    HWND fg = GetForegroundWindow();
    if (fg && IsWindow(fg)) {
        DWORD fgPid = 0;
        GetWindowThreadProcessId(fg, &fgPid);
        std::wstring proc = get_process_basename(fgPid);
        if (proc == L"startmenuexperiencehost.exe") {
            s.startOpen = true;
        } else if (proc == L"searchhost.exe" || proc == L"searchapp.exe") {
            s.searchOpen = true;
        } else if (is_window_fullscreen(fg)) {
            s.fullscreenApp = true;
        }
    }

    // Check Shell notification state for exclusive D3D / presentation fullscreen
    if (!s.fullscreenApp) {
        QUERY_USER_NOTIFICATION_STATE quns = QUNS_ACCEPTS_NOTIFICATIONS;
        if (SUCCEEDED(SHQueryUserNotificationState(&quns))) {
            if (quns == QUNS_RUNNING_D3D_FULL_SCREEN || quns == QUNS_PRESENTATION_MODE) {
                s.fullscreenApp = true;
            }
        }
    }

    // Scan user windows for maximized / visible state
    WindowScanContext wctx{};
    EnumWindows(enum_windows_for_state, reinterpret_cast<LPARAM>(&wctx));
    s.visibleWindow = wctx.hasVisible;
    s.maximizedWindow = wctx.hasMaximized;

    return s;
}

} // namespace

StateSignals collect_current_state_signals(bool batterySaverActive) noexcept {
    return collect_signals_impl(batterySaverActive, true, false);
}

EventDrivenStateMonitor* EventDrivenStateMonitor::activeInstance_ = nullptr;

EventDrivenStateMonitor::~EventDrivenStateMonitor() {
    stop();
}

bool EventDrivenStateMonitor::start(
    HWND hostHwnd,
    StateCallback onStateChanged,
    TaskbarCreatedCallback onTaskbarCreated,
    WallpaperChangedCallback onWallpaperChanged) {
    stop();

    if (!hostHwnd || !IsWindow(hostHwnd)) {
        return false;
    }

    hostHwnd_ = hostHwnd;
    onStateChanged_ = std::move(onStateChanged);
    onTaskbarCreated_ = std::move(onTaskbarCreated);
    onWallpaperChanged_ = std::move(onWallpaperChanged);
    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");
    shellHookMsg_ = RegisterWindowMessageW(L"SHELLHOOK");
    shellHookRegistered_ = (RegisterShellHookWindow(hostHwnd_) != FALSE);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        batterySaver_ = query_initial_battery_saver();
    }

    activeInstance_ = this;

    // Register power setting notification for Battery Saver (event-driven, zero polling)
    powerNotify_ = RegisterPowerSettingNotification(
        hostHwnd_,
        &GUID_POWER_SAVING_STATUS,
        DEVICE_NOTIFY_WINDOW_HANDLE);

    // Install targeted top-level system WinEvent hooks ONLY.
    // Explicitly exclude EVENT_OBJECT_* ranges (LOCATIONCHANGE, STATECHANGE, SHOW/HIDE/DESTROY)
    // because global out-of-context object hooks flood the message loop with child control/DOM noise.
    const std::pair<DWORD, DWORD> hookRanges[] = {
        { EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND },
        { EVENT_SYSTEM_SWITCHSTART, EVENT_SYSTEM_SWITCHEND },
        { EVENT_SYSTEM_MOVESIZEEND, EVENT_SYSTEM_MOVESIZEEND },
        { EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND }
    };

    const DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    for (const auto& [evMin, evMax] : hookRanges) {
        HWINEVENTHOOK h = SetWinEventHook(
            evMin,
            evMax,
            nullptr,
            &EventDrivenStateMonitor::win_event_proc,
            0,
            0,
            flags);
        if (h) {
            hooks_.push_back(h);
        }
    }

    evaluate_and_notify(true, true);
    return !hooks_.empty();
}

void EventDrivenStateMonitor::stop() {
    for (HWINEVENTHOOK h : hooks_) {
        if (h) UnhookWinEvent(h);
    }
    hooks_.clear();

    if (shellHookRegistered_ && hostHwnd_) {
        DeregisterShellHookWindow(hostHwnd_);
    }
    shellHookRegistered_ = false;
    shellHookMsg_ = 0;

    if (powerNotify_) {
        UnregisterPowerSettingNotification(powerNotify_);
        powerNotify_ = nullptr;
    }

    if (activeInstance_ == this) {
        activeInstance_ = nullptr;
    }

    hostHwnd_ = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        initialized_ = false;
    }
}

bool EventDrivenStateMonitor::handle_window_message(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (shellHookMsg_ != 0 && msg == shellHookMsg_) {
        const WORD shellEvent = LOWORD(wParam);
        const bool isWindowLifecycle =
            shellEvent == HSHELL_WINDOWCREATED ||
            shellEvent == HSHELL_WINDOWDESTROYED ||
            shellEvent == HSHELL_WINDOWACTIVATED ||
            shellEvent == static_cast<WORD>(HSHELL_RUDEAPPACTIVATED) ||
            shellEvent == HSHELL_WINDOWREPLACED
#ifdef HSHELL_MONITORCHANGED
            || shellEvent == HSHELL_MONITORCHANGED
#endif
            ;
        if (isWindowLifecycle) {
            const bool refreshLiveWallpaper =
                (shellEvent == HSHELL_WINDOWCREATED || shellEvent == HSHELL_WINDOWDESTROYED);
            evaluate_and_notify(false, refreshLiveWallpaper);
        }
        return true;
    }

    if (taskbarCreatedMsg_ != 0 && msg == taskbarCreatedMsg_) {
        if (onTaskbarCreated_) {
            onTaskbarCreated_();
        }
        evaluate_and_notify(true, true);
        return true;
    }

    if (msg == WM_POWERBROADCAST && wParam == PBT_POWERSETTINGCHANGE && lParam != 0) {
        auto* pbs = reinterpret_cast<const POWERBROADCAST_SETTING*>(lParam);
        if (IsEqualGUID(pbs->PowerSetting, GUID_POWER_SAVING_STATUS) && pbs->DataLength >= sizeof(DWORD)) {
            DWORD val = 0;
            std::memcpy(&val, pbs->Data, sizeof(DWORD));
            {
                std::lock_guard<std::mutex> lock(mutex_);
                batterySaver_ = (val != 0);
            }
            evaluate_and_notify(false, false);
            return true;
        }
    }

    if (msg == WM_DISPLAYCHANGE || msg == WM_SETTINGCHANGE) {
        evaluate_and_notify(false, true);
        if (msg == WM_SETTINGCHANGE && onWallpaperChanged_) {
            bool wallpaperOrThemeChanged =
                (wParam == SPI_SETDESKWALLPAPER) ||
                (wParam == 0 && lParam == 0);
            if (!wallpaperOrThemeChanged && static_cast<uintptr_t>(lParam) >= 0x10000u) {
                const wchar_t* area = reinterpret_cast<const wchar_t*>(lParam);
                wallpaperOrThemeChanged =
                    (_wcsicmp(area, L"ImmersiveColorSet") == 0) ||
                    (_wcsicmp(area, L"WindowsThemeElement") == 0);
            }
            if (wallpaperOrThemeChanged) {
                onWallpaperChanged_();
            }
        }
        return false; // Allow other handlers (e.g. main WndProc) to see it too
    }

    return false;
}

void EventDrivenStateMonitor::refresh() {
    evaluate_and_notify(true, true);
}

StateSignals EventDrivenStateMonitor::current_signals() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastSignals_;
}

DynamicStateId EventDrivenStateMonitor::current_state() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastState_;
}

void CALLBACK EventDrivenStateMonitor::win_event_proc(
    HWINEVENTHOOK /*hook*/,
    DWORD event,
    HWND hwnd,
    LONG idObject,
    LONG idChild,
    DWORD /*eventThread*/,
    DWORD /*eventTime*/) {
    if (activeInstance_) {
        activeInstance_->on_win_event(event, hwnd, idObject, idChild);
    }
}

void EventDrivenStateMonitor::on_win_event(DWORD /*event*/, HWND /*hwnd*/, LONG /*idObject*/, LONG /*idChild*/) {
    evaluate_and_notify(false, false);
}

void EventDrivenStateMonitor::evaluate_and_notify(bool forceNotify, bool refreshLiveWallpaper) {
    bool batterySaver = false;
    bool cachedLive = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        batterySaver = batterySaver_;
        cachedLive = cachedLiveWallpaper_;
    }

    StateSignals nextSignals = collect_signals_impl(batterySaver, refreshLiveWallpaper, cachedLive);
    DynamicStateId nextState = resolve_dynamic_state(nextSignals);

    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (refreshLiveWallpaper) {
            cachedLiveWallpaper_ = nextSignals.liveWallpaperDetected;
        }
        if (!initialized_ || forceNotify || nextSignals != lastSignals_ || nextState != lastState_) {
            lastSignals_ = nextSignals;
            lastState_ = nextState;
            initialized_ = true;
            changed = true;
        }
    }

    if (changed && onStateChanged_) {
        onStateChanged_(nextSignals, nextState);
    }
}

} // namespace roundly::daemon

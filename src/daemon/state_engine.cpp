#include "state_engine.h"
#include "ipc_server.h"
#include "roundly_appearance.h"
#include "roundly_live_wallpaper.h"
#include "roundly_preset_codec.h"
#include "roundly_presets.h"

#include <dwmapi.h>
#include <powrprof.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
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

    // F2/P1-2: Win11 26H2 Start menu host (ShellHost.exe / ShellUXFrameWindowClass)
    // must never be misclassified as a maximized user app window.
    if (is_shell_host_window_class(cls)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        std::wstring proc = get_process_basename(pid);
        if (proc == L"shellhost.exe") {
            return false;
        }
    }
    return true;
}

bool is_window_fullscreen(HWND hwnd, uint32_t* outMonitorKey = nullptr) {
    if (outMonitorKey) *outMonitorKey = 0u;
    if (!hwnd || !IsWindow(hwnd)) return false;

    FullscreenWindowTraits traits{};
    traits.visible = IsWindowVisible(hwnd) != FALSE;
    traits.iconic = IsIconic(hwnd) != FALSE;
    if (!traits.visible || traits.iconic) return false;
    std::wstring cls = get_window_class(hwnd);
    traits.shellDesktopClass = is_shell_desktop_class(cls);
    if (traits.shellDesktopClass) return false;

    traits.cloaked = is_cloaked_window(hwnd);
    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    traits.toolWindow = (exStyle & WS_EX_TOOLWINDOW) != 0;
    traits.noActivate = (exStyle & WS_EX_NOACTIVATE) != 0;
    HWND owner = GetWindow(hwnd, GW_OWNER);
    traits.hasOwnerWithoutAppWindow = (owner != nullptr && (exStyle & WS_EX_APPWINDOW) == 0);
    if (owner != nullptr && traits.hasOwnerWithoutAppWindow) {
        DWORD pid = 0;
        DWORD ownerPid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        GetWindowThreadProcessId(owner, &ownerPid);
        traits.ownerSameProcess = (pid != 0 && pid == ownerPid);
    }

    HMONITOR hMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
    if (!hMon) return false;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hMon, &mi)) return false;

    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return false;

    // A fullscreen window covers the entire monitor rect (not just work area)
    // and typically lacks caption/thickframe (borderless fullscreen or exclusive).
    traits.coversMonitor =
        rc.left <= mi.rcMonitor.left &&
        rc.top <= mi.rcMonitor.top &&
        rc.right >= mi.rcMonitor.right &&
        rc.bottom >= mi.rcMonitor.bottom;

    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    traits.hasCaption = (style & WS_CAPTION) == WS_CAPTION;
    traits.hasBorder = (style & WS_THICKFRAME) != 0;

    if (!is_fullscreen_window_candidate(traits)) {
        return false;
    }
    if (outMonitorKey) {
        *outMonitorKey = roundly::compute_monitor_rect_key(mi.rcMonitor);
    }
    return true;
}

struct WindowScanContext {
    bool hasVisible = false;
    bool hasMaximized = false;
    std::vector<uint32_t> fullscreenMonitors;
};

BOOL CALLBACK enum_windows_for_state(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<WindowScanContext*>(lParam);
    if (!is_user_app_window(hwnd)) return TRUE;

    ctx->hasVisible = true;
    if (IsZoomed(hwnd)) {
        ctx->hasMaximized = true;
    }
    uint32_t fsMonKey = 0u;
    if (is_window_fullscreen(hwnd, &fsMonKey) && fsMonKey != 0u) {
        ctx->fullscreenMonitors.push_back(fsMonKey);
    }
    return TRUE;
}

bool detect_live_wallpaper_per_monitor(std::vector<uint32_t>& outLiveMonitors) noexcept {
    outLiveMonitors.clear();
    try {
        struct MonEnumCtx {
            std::vector<uint32_t>* liveKeys;
        } ctx{ &outLiveMonitors };

        EnumDisplayMonitors(
            nullptr,
            nullptr,
            [](HMONITOR hMon, HDC, LPRECT, LPARAM lp) -> BOOL {
                auto* c = reinterpret_cast<MonEnumCtx*>(lp);
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                if (c && c->liveKeys && hMon && GetMonitorInfoW(hMon, &mi)) {
                    if (roundly::find_live_wallpaper_hwnd_for_rect(mi.rcMonitor) != nullptr) {
                        const uint32_t key = roundly::compute_monitor_rect_key(mi.rcMonitor);
                        if (key != 0u) {
                            c->liveKeys->push_back(key);
                        }
                    }
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&ctx));

        if (!outLiveMonitors.empty()) {
            std::sort(outLiveMonitors.begin(), outLiveMonitors.end());
            outLiveMonitors.erase(std::unique(outLiveMonitors.begin(), outLiveMonitors.end()), outLiveMonitors.end());
            return true;
        }
    } catch (...) {
    }
    // Fallback to global process/empty-registry detection when no per-monitor HWND matched.
    return detect_live_wallpaper();
}

bool query_initial_battery_saver() noexcept {
    SYSTEM_POWER_STATUS sps{};
    if (GetSystemPowerStatus(&sps)) {
        return (sps.SystemStatusFlag & 1u) != 0;
    }
    return false;
}

bool query_high_contrast() noexcept {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0)) {
        return (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
    }
    return false;
}

bool read_reg_dword(HKEY key, const wchar_t* valueName, DWORD& outVal) noexcept {
    if (!key || !valueName) return false;
    DWORD type = 0;
    DWORD val = 0;
    DWORD sz = sizeof(val);
    if (RegQueryValueExW(key, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(&val), &sz) == ERROR_SUCCESS &&
        type == REG_DWORD &&
        sz == sizeof(DWORD)) {
        outVal = val;
        return true;
    }
    return false;
}

} // namespace

// F2/P1-2: Windows 11 26H2 hosts the native Start menu in ShellHost.exe with window
// class ShellUXFrameWindowClass (previously StartMenuExperienceHost.exe).
bool is_shell_host_window_class(const std::wstring& windowClass) noexcept {
    return windowClass == L"ShellUXFrameWindowClass";
}

bool is_start_menu_host_process(const std::wstring& procBasename, const std::wstring& windowClass) noexcept {
    if (procBasename == L"startmenuexperiencehost.exe") {
        return true;
    }
    // Win11 26H2: Start menu foreground window is hosted by ShellHost.exe.
    if (procBasename == L"shellhost.exe" && is_shell_host_window_class(windowClass)) {
        return true;
    }
    return false;
}

bool is_search_host_process(const std::wstring& procBasename) noexcept {
    return procBasename == L"searchhost.exe" || procBasename == L"searchapp.exe";
}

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

namespace {

bool motion_near_eq(float a, float b, float eps = 1e-4f) noexcept {
    return std::fabs(a - b) <= eps;
}

bool motion_surface_was_released(const MotionMonitorState& st, uint64_t transitionId) noexcept {
    if (transitionId == 0u) {
        return false;
    }
    for (uint32_t i = 0u; i < st.releasedTransitionCount; ++i) {
        if (st.releasedTransitionIds[i] == transitionId) {
            return true;
        }
    }
    return false;
}

void motion_record_surface_release(MotionMonitorState& st, uint64_t transitionId) noexcept {
    if (motion_surface_was_released(st, transitionId)) {
        return;
    }
    if (st.releasedTransitionCount < static_cast<uint32_t>(st.releasedTransitionIds.size())) {
        st.releasedTransitionIds[st.releasedTransitionCount++] = transitionId;
    } else {
        for (size_t i = 1u; i < st.releasedTransitionIds.size(); ++i) {
            st.releasedTransitionIds[i - 1u] = st.releasedTransitionIds[i];
        }
        st.releasedTransitionIds.back() = transitionId;
    }
    st.releasedTransitionId = transitionId;
}

bool element_style_equal(const ElementStyleParams& a, const ElementStyleParams& b) noexcept {
    return a.shape == b.shape &&
           motion_near_eq(a.cornerRadius, b.cornerRadius) &&
           motion_near_eq(a.squircleExp, b.squircleExp) &&
           motion_near_eq(a.padding, b.padding) &&
           motion_near_eq(a.margin, b.margin) &&
           a.showOwnBackdrop == b.showOwnBackdrop;
}

} // namespace

bool materials_effectively_equal(const GlassMaterialParams& a, const GlassMaterialParams& b) noexcept {
    return a.material == b.material &&
           a.preferredTier == b.preferredTier &&
           motion_near_eq(a.refraction, b.refraction) &&
           motion_near_eq(a.edgeWidth, b.edgeWidth) &&
           motion_near_eq(a.dispersion, b.dispersion) &&
           motion_near_eq(a.blur, b.blur) &&
           motion_near_eq(a.saturation, b.saturation) &&
           motion_near_eq(a.smoothK, b.smoothK) &&
           motion_near_eq(a.tintR, b.tintR) &&
           motion_near_eq(a.tintG, b.tintG) &&
           motion_near_eq(a.tintB, b.tintB) &&
           motion_near_eq(a.tintOpacity, b.tintOpacity) &&
           motion_near_eq(a.rimDarkening, b.rimDarkening) &&
           motion_near_eq(a.specularIntensity, b.specularIntensity) &&
           motion_near_eq(a.specularSharpness, b.specularSharpness) &&
           motion_near_eq(a.fresnel, b.fresnel) &&
           motion_near_eq(a.lightDirX, b.lightDirX) &&
           motion_near_eq(a.lightDirY, b.lightDirY) &&
           a.aeroReflections == b.aeroReflections;
}

bool layouts_effectively_equal(const LayoutGeometryParams& a, const LayoutGeometryParams& b) noexcept {
    return a.mode == b.mode &&
           a.sizeMode == b.sizeMode &&
           motion_near_eq(a.customThicknessPx, b.customThicknessPx) &&
           motion_near_eq(a.outerMarginEdge, b.outerMarginEdge) &&
           motion_near_eq(a.outerMarginEnds, b.outerMarginEnds) &&
           motion_near_eq(a.islandGap, b.islandGap) &&
           motion_near_eq(a.capsuleCornerRadius, b.capsuleCornerRadius) &&
           motion_near_eq(a.squircleExp, b.squircleExp) &&
           a.clickThroughBetweenIslands == b.clickThroughBetweenIslands &&
           a.clickThroughBetweenIcons == b.clickThroughBetweenIcons &&
           a.fittsEdgeExtend == b.fittsEdgeExtend &&
           a.styleTrayOverflow == b.styleTrayOverflow &&
           element_style_equal(a.startButton, b.startButton) &&
           element_style_equal(a.appButtons, b.appButtons) &&
           element_style_equal(a.trayArea, b.trayArea) &&
           element_style_equal(a.notificationArea, b.notificationArea);
}

bool effective_configs_style_equal(const EffectiveConfig& a, const EffectiveConfig& b) noexcept {
    return a.enabled == b.enabled &&
           materials_effectively_equal(a.material, b.material) &&
           layouts_effectively_equal(a.layout, b.layout);
}

bool config_snapshots_style_equal(const RoundlyConfigSnapshot& a, const RoundlyConfigSnapshot& b) noexcept {
    return a.enabled == b.enabled &&
           a.activePresetIndex == b.activePresetIndex &&
           materials_effectively_equal(a.baseMaterial, b.baseMaterial) &&
           layouts_effectively_equal(a.baseLayout, b.baseLayout);
}

bool effective_config_push_needed(
    bool hasPrevious,
    const EffectiveConfig& previous,
    const EffectiveConfig& next) noexcept {
    return !hasPrevious || !effective_configs_style_equal(previous, next);
}

bool config_snapshot_push_needed(
    bool hasPrevious,
    const RoundlyConfigSnapshot& previous,
    const RoundlyConfigSnapshot& next) noexcept {
    return !hasPrevious || !config_snapshots_style_equal(previous, next);
}

StateMotionPlan plan_state_motion(
    const EffectiveConfig& previous,
    const EffectiveConfig& next,
    const StateSignals& nextSignals,
    bool systemAnimationsEnabled) noexcept {
    StateMotionPlan out{};
    out.fromState = previous.state;
    out.toState = next.state;
    out.styleChanged = !effective_configs_style_equal(previous, next);
    const MotionStateTransitionPolicy policy = motion_state_transition_policy(
        previous.state,
        next.state,
        out.styleChanged,
        systemAnimationsEnabled,
        nextSignals.batterySaver,
        nextSignals.highContrast,
        nextSignals.fullscreenApp,
        nextSignals.transparencyEnabled);
    out.motionAllowed = policy.motionAllowed;
    out.stopDecorations = policy.stopDecorations;
    out.useSpring = policy.useSpring;
    out.useSmoothstep = policy.useSmoothstep;
    out.delayMs = 0u;
    out.durationMs = policy.durationMs;
    return out;
}

void MotionRouter::reset_all() noexcept {
    tapCaps_ = MotionPeerCapsState{};
    renderCaps_ = MotionPeerCapsState{};
    monitors_.clear();
}

void MotionRouter::reset_connection() noexcept {
    tapCaps_ = MotionPeerCapsState{};
    renderCaps_ = MotionPeerCapsState{};
    for (auto& [key, st] : monitors_) {
        (void)key;
        st.epoch = 0u;
        st.generation = 0u;
        st.lastTransitionId = 0u;
        st.hasPlan = false;
        st.hasPreparedSurface = false;
        st.preparedTransitionId = 0u;
        st.surfaceReady = false;
        st.readyDeliveryPending = false;
        st.pendingReadyTransitionId = 0u;
        st.prepareQpc = 0u;
        st.hasPointer = false;
        st.pointerEpoch = 0u;
        st.pointerGeneration = 0u;
        st.lastPointerQpc = 0u;
        st.pressActive = false;
        st.pressEpoch = 0u;
        st.pressGeneration = 0u;
        // Keep surfaceInUse / readyTransitionId / release history / retired surface until Released arrives.
    }
}

MotionPeerCapsState& MotionRouter::peer_slot(MotionPeer peer) noexcept {
    return (peer == MotionPeer::Tap) ? tapCaps_ : renderCaps_;
}

const MotionPeerCapsState& MotionRouter::peer_slot(MotionPeer peer) const noexcept {
    return (peer == MotionPeer::Tap) ? tapCaps_ : renderCaps_;
}

bool MotionRouter::caps_allow(const MotionPeerCapsState& c, uint32_t flag) noexcept {
    return c.negotiated && !c.queryFailed && c.version == kMotionCapsVersion && ((c.flags & flag) != 0u);
}

void MotionRouter::note_peer_caps(MotionPeer peer, bool ok, const RoundlyMotionCapsPayload& caps) noexcept {
    MotionPeerCapsState& slot = peer_slot(peer);
    if (ok && is_valid_motion_caps_payload(caps)) {
        slot.negotiated = true;
        slot.queryFailed = false;
        slot.version = caps.version;
        slot.flags = caps.flags;
        slot.notReadyAttempts = 0u;
    } else {
        slot.negotiated = false;
        slot.queryFailed = true; // answered but incompatible/legacy: no retries until reconnect
        slot.version = 0u;
        slot.flags = 0u;
        slot.notReadyAttempts = 0u;
    }
}

void MotionRouter::note_peer_not_ready(MotionPeer peer) noexcept {
    MotionPeerCapsState& slot = peer_slot(peer);
    if (slot.negotiated || slot.queryFailed) {
        return;
    }
    if (slot.notReadyAttempts < kMotionCapsMaxNotReadyAttempts) {
        ++slot.notReadyAttempts;
    }
    slot.version = 0u;
    slot.flags = 0u;
}

void MotionRouter::note_peer_ready(MotionPeer peer) noexcept {
    MotionPeerCapsState& slot = peer_slot(peer);
    ++slot.readinessGeneration;
    if (slot.negotiated || slot.queryFailed) {
        return;
    }
    slot.notReadyAttempts = 0u;
}

void MotionRouter::note_delivery_failure(MotionPeer peer) noexcept {
    MotionPeerCapsState& slot = peer_slot(peer);
    slot.negotiated = false;
    slot.queryFailed = false;
    slot.version = 0u;
    slot.flags = 0u;
    // Stop forwarding until the next readiness signal or reconnect re-negotiates caps.
    slot.notReadyAttempts = kMotionCapsMaxNotReadyAttempts;
}

bool MotionRouter::should_query_caps(MotionPeer peer) const noexcept {
    const MotionPeerCapsState& slot = peer_slot(peer);
    return !slot.negotiated && !slot.queryFailed &&
           slot.notReadyAttempts < kMotionCapsMaxNotReadyAttempts;
}

MotionPeerCapsState MotionRouter::peer_caps(MotionPeer peer) const noexcept {
    return peer_slot(peer);
}

bool MotionRouter::can_forward_plan() const noexcept {
    return caps_allow(tapCaps_, kMotionCapsFlagPlan) && caps_allow(renderCaps_, kMotionCapsFlagPlan);
}

bool MotionRouter::can_forward_pointer() const noexcept {
    return caps_allow(tapCaps_, kMotionCapsFlagPointer) && caps_allow(renderCaps_, kMotionCapsFlagPointer);
}

bool MotionRouter::can_forward_surface_state() const noexcept {
    return caps_allow(tapCaps_, kMotionCapsFlagSurface) && caps_allow(renderCaps_, kMotionCapsFlagSurface);
}

MotionRouteDecision MotionRouter::route_plan(
    const RoundlyMotionPlanHeader& header,
    const RoundlyMotionPlanRecord* records,
    size_t payloadBytes,
    uint64_t nowQpc,
    uint64_t qpcHz) noexcept {
    MotionRouteDecision out{};
    if (!is_valid_motion_plan(header, records, payloadBytes)) {
        out.reason = MotionRejectReason::Invalid;
        return out;
    }
    if (!can_forward_plan()) {
        out.reason = MotionRejectReason::NoCaps;
        out.staticFallback = true;
        return out;
    }
    const uint64_t maxLead = motion_ms_to_qpc(5000u, qpcHz);
    if (header.startQpc > nowQpc && (header.startQpc - nowQpc) > maxLead) {
        out.reason = MotionRejectReason::Invalid;
        return out;
    }
    const uint64_t deadline = motion_plan_deadline_with_records_qpc(header, records, header.count, qpcHz);
    if (nowQpc >= deadline) {
        out.reason = MotionRejectReason::Expired;
        out.staticFallback = true;
        return out;
    }
    MotionMonitorState& st = monitors_[header.monitorKey];
    const uint32_t knownEpoch = (st.epoch != 0u) ? st.epoch : (st.hasPointer ? st.pointerEpoch : 0u);
    if (knownEpoch != 0u && header.epoch < knownEpoch) {
        out.reason = MotionRejectReason::StaleEpoch;
        return out;
    }
    if (st.epoch != 0u && header.epoch == st.epoch) {
        if (st.lastTransitionId != 0u && header.transitionId == st.lastTransitionId) {
            out.reason = MotionRejectReason::DuplicateTransition;
            return out;
        }
        if (st.hasPlan && header.generation <= st.generation) {
            out.reason = MotionRejectReason::StaleGeneration;
            return out;
        }
    } else if (knownEpoch != 0u && header.epoch > knownEpoch) {
        // New epoch: reset plan progression and pointer/press tracking; keep active surface identity.
        st.epoch = header.epoch;
        st.generation = 0u;
        st.lastTransitionId = 0u;
        st.hasPlan = false;
        st.hasPreparedSurface = false;
        st.preparedTransitionId = 0u;
        st.prepareQpc = 0u;
        st.surfaceReady = false;
        st.readyDeliveryPending = false;
        st.pendingReadyTransitionId = 0u;
        st.surfaceReleased = false;
        st.releasedTransitionId = 0u;
        st.releasedTransitionIds = {};
        st.releasedTransitionCount = 0u;
        st.hasPointer = false;
        st.pointerEpoch = 0u;
        st.pointerGeneration = 0u;
        st.lastPointerQpc = 0u;
        st.pressActive = false;
        st.pressEpoch = 0u;
        st.pressGeneration = 0u;
    } else {
        // First plan for this monitor (possibly after an initial static-layout pointer pair).
        st.epoch = header.epoch;
        if (st.hasPointer && st.pointerEpoch != header.epoch) {
            st.hasPointer = false;
            st.pointerEpoch = 0u;
            st.pointerGeneration = 0u;
            st.lastPointerQpc = 0u;
            st.pressActive = false;
        }
    }
    if (st.lastTransitionId != 0u && header.transitionId == st.lastTransitionId) {
        out.reason = MotionRejectReason::DuplicateTransition;
        return out;
    }
    if (st.hasPointer && st.pointerEpoch == header.epoch && st.pointerGeneration > header.generation) {
        // Future-generation pointer was never allowed to modify this surface; reset the pair.
        st.hasPointer = false;
        st.pointerGeneration = 0u;
        st.lastPointerQpc = 0u;
    }
    st.generation = header.generation;
    st.lastTransitionId = header.transitionId;
    st.hasPlan = true;
    if (st.pressActive && (st.pressEpoch != header.epoch || st.pressGeneration != header.generation)) {
        st.pressActive = false; // target/generation changed: reset press; old Up is rejected
    }
    if (st.readyTransitionId != header.transitionId) {
        st.hasPreparedSurface = false;
        st.preparedTransitionId = 0u;
        st.prepareQpc = 0u;
        st.surfaceReady = false;
        st.readyDeliveryPending = false;
        st.pendingReadyTransitionId = 0u;
    }
    out.accepted = true;
    out.forward = true;
    out.reason = MotionRejectReason::None;
    return out;
}

MotionRouteDecision MotionRouter::route_pointer(const RoundlyMotionPointerPayload& pointer) noexcept {
    MotionRouteDecision out{};
    if (!is_valid_motion_pointer(pointer)) {
        out.reason = MotionRejectReason::Invalid;
        return out;
    }
    if (!can_forward_pointer()) {
        out.reason = MotionRejectReason::NoCaps;
        out.staticFallback = true;
        return out;
    }
    MotionMonitorState& st = monitors_[pointer.monitorKey];
    const uint32_t knownEpoch = (st.epoch != 0u) ? st.epoch : (st.hasPointer ? st.pointerEpoch : 0u);
    if (knownEpoch != 0u && pointer.epoch < knownEpoch) {
        out.reason = MotionRejectReason::StaleEpoch;
        return out;
    }
    if (pointer.epoch > knownEpoch) {
        // Initial valid pair on a static layout (no plan yet) is allowed; a future epoch is
        // never applied to the old surface and must be confirmed by a plan.
        if (!(knownEpoch == 0u && !st.hasPlan && !st.hasPointer)) {
            out.reason = MotionRejectReason::FutureEpoch;
            return out;
        }
    }
    if (st.hasPointer && pointer.epoch == st.pointerEpoch && pointer.generation < st.pointerGeneration) {
        out.reason = MotionRejectReason::StaleGeneration;
        return out;
    }
    if (st.hasPlan) {
        if (pointer.epoch != st.epoch) {
            out.reason = MotionRejectReason::FutureEpoch;
            return out;
        }
        if (pointer.generation < st.generation) {
            out.reason = MotionRejectReason::StaleGeneration;
            return out;
        }
        if (pointer.generation > st.generation) {
            out.reason = MotionRejectReason::FutureGeneration;
            return out;
        }
    }
    if (st.hasPointer && pointer.qpc < st.lastPointerQpc) {
        out.reason = MotionRejectReason::StaleQpc;
        return out;
    }
    const MotionPointerPhase phase = static_cast<MotionPointerPhase>(pointer.phase);
    if (phase == MotionPointerPhase::Up) {
        if (!st.pressActive) {
            out.reason = MotionRejectReason::StalePress;
            return out;
        }
        if (st.pressEpoch != pointer.epoch || st.pressGeneration != pointer.generation) {
            out.reason = MotionRejectReason::StalePress; // old Up never applies to a new target
            return out;
        }
    }
    st.hasPointer = true;
    st.pointerEpoch = pointer.epoch;
    st.pointerGeneration = pointer.generation;
    st.lastPointerQpc = pointer.qpc;
    if (phase == MotionPointerPhase::Down) {
        st.pressActive = true;
        st.pressEpoch = pointer.epoch;
        st.pressGeneration = pointer.generation;
    } else if (phase == MotionPointerPhase::Up ||
               phase == MotionPointerPhase::Leave ||
               phase == MotionPointerPhase::Cancel ||
               phase == MotionPointerPhase::CaptureLost) {
        st.pressActive = false;
    }
    out.accepted = true;
    out.forward = true;
    return out;
}

bool MotionRouter::note_surface_prepare(
    uint32_t monitorKey,
    uint32_t epoch,
    uint32_t generation,
    uint64_t transitionId,
    uint64_t nowQpc) noexcept {
    if (monitorKey == 0u || epoch == 0u || generation == 0u || transitionId == 0u) {
        return false;
    }
    auto it = monitors_.find(monitorKey);
    if (it == monitors_.end()) {
        return false;
    }
    MotionMonitorState& st = it->second;
    if (!st.hasPlan || st.epoch != epoch || st.generation != generation ||
        st.lastTransitionId != transitionId) {
        return false;
    }
    if (motion_surface_was_released(st, transitionId)) {
        return false;
    }
    st.hasPreparedSurface = true;
    st.preparedTransitionId = transitionId;
    st.prepareQpc = nowQpc;
    st.surfaceReady = false;
    st.surfaceReleased = false;
    return true;
}

bool MotionRouter::expire_prepared_surface(
    uint32_t monitorKey,
    uint64_t nowQpc,
    uint64_t qpcHz) noexcept {
    auto it = monitors_.find(monitorKey);
    if (it == monitors_.end()) {
        return false;
    }
    MotionMonitorState& st = it->second;
    if (!st.hasPreparedSurface || st.prepareQpc == 0u || st.readyDeliveryPending) {
        return false;
    }
    const uint64_t timeoutQpc = motion_ms_to_qpc(kMotionSourcePrepareTimeoutMs, qpcHz);
    if (nowQpc > st.prepareQpc && (nowQpc - st.prepareQpc) >= timeoutQpc) {
        st.hasPreparedSurface = false;
        st.preparedTransitionId = 0u;
        st.prepareQpc = 0u;
        st.surfaceReady = false;
        st.readyDeliveryPending = false;
        st.pendingReadyTransitionId = 0u;
        return true;
    }
    return false;
}

MotionRouteDecision MotionRouter::route_surface_state(
    const RoundlySurfaceStatePayload& state,
    uint64_t nowQpc,
    uint64_t qpcHz,
    bool requireDeliveryConfirm) noexcept {
    MotionRouteDecision out{};
    if (!is_valid_surface_state(state)) {
        out.reason = MotionRejectReason::Invalid;
        return out;
    }
    const SurfaceStateKind kind = static_cast<SurfaceStateKind>(state.state);
    // Prepare/Released are forwarded to render; Ready/Failed are forwarded to TAP.
    // Require caps only from the peer that must actually handle the message, so a
    // transient render delivery timeout cannot swallow a Ready that TAP needs.
    const bool needsRenderCaps = (kind == SurfaceStateKind::Prepare || kind == SurfaceStateKind::Released);
    if (!caps_allow(tapCaps_, kMotionCapsFlagSurface) ||
        (needsRenderCaps && !caps_allow(renderCaps_, kMotionCapsFlagSurface))) {
        out.reason = MotionRejectReason::NoCaps;
        out.staticFallback = true;
        return out;
    }
    auto it = monitors_.find(state.monitorKey);
    if (it == monitors_.end()) {
        out.reason = MotionRejectReason::StaleReady;
        return out;
    }
    MotionMonitorState& st = it->second;
    if (kind == SurfaceStateKind::Prepare) {
        if (!motion_surface_was_released(st, state.transitionId) &&
            ((st.hasPreparedSurface && st.preparedTransitionId == state.transitionId) ||
             (st.surfaceReady && st.readyTransitionId == state.transitionId))) {
            // Duplicate Prepare is acknowledged but not forwarded. Re-arming an already
            // ready transition would clear surfaceReady in the router while the worker
            // correctly refuses to emit a second Ready. EXCEPTION (R14-W2): while a Ready
            // delivery is unconfirmed, re-forward the duplicate Prepare so the worker
            // re-arms and re-emits Ready instead of the Ready being lost permanently.
            out.accepted = true;
            out.forward = st.readyDeliveryPending &&
                st.pendingReadyTransitionId == state.transitionId;
            return out;
        }
        if (!note_surface_prepare(state.monitorKey, state.epoch, state.generation, state.transitionId, nowQpc)) {
            out.reason = MotionRejectReason::StaleReady;
            return out;
        }
        out.accepted = true;
        out.forward = true;
        return out;
    }
    if (kind == SurfaceStateKind::Ready) {
        // Duplicate Ready must stay idempotent even after the prepare timeout window:
        // a late retry of an already accepted Ready must not expire the active surface.
        if (state.transitionId == st.readyTransitionId && st.surfaceReady) {
            out.reason = MotionRejectReason::DuplicateReady;
            return out;
        }
        if (requireDeliveryConfirm && st.readyDeliveryPending &&
            st.pendingReadyTransitionId == state.transitionId) {
            // R14-W2: this Ready was already validated and forwarded, but TAP has not
            // confirmed delivery yet (or the delivery failed). Accept the retry and
            // forward it again instead of losing Ready permanently to DuplicateReady.
            out.accepted = true;
            out.forward = true;
            return out;
        }
        if (nowQpc != 0u && expire_prepared_surface(state.monitorKey, nowQpc, qpcHz)) {
            out.reason = MotionRejectReason::PrepareTimeout;
            return out;
        }
        if (!st.hasPreparedSurface) {
            out.reason = MotionRejectReason::SurfaceNotPrepared;
            return out;
        }
        if (st.preparedTransitionId != state.transitionId) {
            out.reason = MotionRejectReason::StaleReady;
            return out;
        }
        if (st.epoch != state.epoch || st.generation != state.generation ||
            st.lastTransitionId != state.transitionId ||
            motion_surface_was_released(st, state.transitionId)) {
            out.reason = MotionRejectReason::StaleReady;
            return out;
        }
        if (requireDeliveryConfirm) {
            // R14-W2: mark delivery pending. surfaceReady/readyTransitionId/surfaceInUse
            // commit only when TAP Acks the forward (confirm_surface_ready_delivered);
            // hasPreparedSurface stays set so a retry of the same Ready keeps validating
            // while delivery is unconfirmed.
            st.readyDeliveryPending = true;
            st.pendingReadyTransitionId = state.transitionId;
            out.accepted = true;
            out.forward = true;
            return out;
        }
        if (st.readyTransitionId != 0u && st.readyTransitionId != state.transitionId &&
            !motion_surface_was_released(st, st.readyTransitionId)) {
            // Previous active surface is superseded; it stays releasable via Released without
            // freeing the just-shown surface.
            st.hasRetiredSurface = true;
            st.retiredTransitionId = st.readyTransitionId;
        }
        st.surfaceReady = true;
        st.readyTransitionId = state.transitionId;
        st.surfaceInUse = true;
        st.surfaceReleased = false;
        st.hasPreparedSurface = false;
        st.preparedTransitionId = 0u;
        st.prepareQpc = 0u;
        out.accepted = true;
        out.forward = true;
        return out;
    }
    if (kind == SurfaceStateKind::Failed) {
        if (st.hasPreparedSurface && st.preparedTransitionId == state.transitionId) {
            st.hasPreparedSurface = false;
            st.preparedTransitionId = 0u;
            st.prepareQpc = 0u;
            st.surfaceReady = false;
            if (st.readyDeliveryPending && st.pendingReadyTransitionId == state.transitionId) {
                st.readyDeliveryPending = false;
                st.pendingReadyTransitionId = 0u;
            }
            out.accepted = true;
            out.forward = true;
            return out;
        }
        if (st.readyTransitionId == state.transitionId) {
            // Failure after ready: fall back to T1 but keep in-use flag until Released.
            st.surfaceReady = false;
            out.accepted = true;
            out.forward = true;
            return out;
        }
        out.reason = MotionRejectReason::StaleReady;
        return out;
    }
    if (kind == SurfaceStateKind::Released) {
        if (motion_surface_was_released(st, state.transitionId)) {
            // Released is idempotent. A duplicate must not be forwarded or mutate the
            // release state of a newer active/prepared surface.
            out.accepted = true;
            out.forward = false;
            return out;
        }
        if (st.hasRetiredSurface && state.transitionId == st.retiredTransitionId) {
            // Old superseded surface is released after its last use; the new surface stays in use.
            // The render worker already switched its active transition id to the new surface, so a
            // forwarded stale release would be refused (Error) and poison render caps. This is
            // daemon-state cleanup only and must not mark the current surface released.
            st.hasRetiredSurface = false;
            st.retiredTransitionId = 0u;
            motion_record_surface_release(st, state.transitionId);
            out.accepted = true;
            out.forward = false;
            return out;
        }
        if (st.surfaceInUse && state.transitionId == st.readyTransitionId) {
            // Releasing active B while C is preparing ends B only. C remains prepared and can
            // become Ready; B stays releasable through the per-transition release history.
            st.surfaceInUse = false;
            st.surfaceReady = false;
            st.surfaceReleased = true;
            motion_record_surface_release(st, state.transitionId);
            if (st.hasPreparedSurface && st.preparedTransitionId == state.transitionId) {
                st.hasPreparedSurface = false;
                st.preparedTransitionId = 0u;
                st.prepareQpc = 0u;
            }
            out.accepted = true;
            out.forward = true;
            return out;
        }
        if (st.hasPreparedSurface && state.transitionId == st.preparedTransitionId) {
            st.hasPreparedSurface = false;
            st.preparedTransitionId = 0u;
            st.prepareQpc = 0u;
            st.surfaceReleased = true;
            if (st.readyDeliveryPending && st.pendingReadyTransitionId == state.transitionId) {
                st.readyDeliveryPending = false;
                st.pendingReadyTransitionId = 0u;
            }
            motion_record_surface_release(st, state.transitionId);
            out.accepted = true;
            out.forward = true;
            return out;
        }
        out.reason = st.surfaceInUse ? MotionRejectReason::StaleReady : MotionRejectReason::SurfaceNotInUse;
        return out;
    }
    out.reason = MotionRejectReason::Invalid;
    return out;
}

bool MotionRouter::confirm_surface_ready_delivered(uint32_t monitorKey, uint64_t transitionId) noexcept {
    auto it = monitors_.find(monitorKey);
    if (it == monitors_.end()) {
        return false;
    }
    MotionMonitorState& st = it->second;
    if (st.readyDeliveryPending && st.pendingReadyTransitionId == transitionId) {
        // TAP Acked the forwarded Ready: commit the surface as ready/in-use and retire
        // any previous active surface (it stays releasable via Released).
        if (st.readyTransitionId != 0u && st.readyTransitionId != transitionId &&
            !motion_surface_was_released(st, st.readyTransitionId)) {
            st.hasRetiredSurface = true;
            st.retiredTransitionId = st.readyTransitionId;
        }
        st.surfaceReady = true;
        st.readyTransitionId = transitionId;
        st.surfaceInUse = true;
        st.surfaceReleased = false;
        st.hasPreparedSurface = false;
        st.preparedTransitionId = 0u;
        st.prepareQpc = 0u;
        st.readyDeliveryPending = false;
        st.pendingReadyTransitionId = 0u;
        return true;
    }
    // Idempotent for Ready committed without delivery confirmation.
    return st.surfaceReady && st.readyTransitionId == transitionId;
}

void MotionRouter::note_surface_ready_delivery_failed(uint32_t monitorKey, uint64_t transitionId) noexcept {
    auto it = monitors_.find(monitorKey);
    if (it == monitors_.end()) {
        return;
    }
    MotionMonitorState& st = it->second;
    if (st.readyDeliveryPending && st.pendingReadyTransitionId == transitionId) {
        // Delivery failed while unconfirmed: drop the pending mark so a retry of the same
        // Ready re-validates and forwards cleanly (hasPreparedSurface is still set).
        st.readyDeliveryPending = false;
        st.pendingReadyTransitionId = 0u;
        return;
    }
    if (st.surfaceReady && st.readyTransitionId == transitionId) {
        // Ready was committed optimistically (requireDeliveryConfirm == false) but the TAP
        // delivery failed: roll back so a retry forwards instead of hitting DuplicateReady.
        st.surfaceReady = false;
        st.surfaceInUse = false;
        st.readyTransitionId = 0u;
        st.hasPreparedSurface = true;
        st.preparedTransitionId = transitionId;
        st.prepareQpc = 0u;
    }
}

bool MotionRouter::can_release_surface(uint32_t monitorKey, uint64_t transitionId) const noexcept {
    auto it = monitors_.find(monitorKey);
    if (it == monitors_.end()) {
        return false;
    }
    const MotionMonitorState& st = it->second;
    if (!motion_surface_was_released(st, transitionId)) {
        return false;
    }
    return !(st.surfaceInUse && st.readyTransitionId == transitionId);
}

bool MotionRouter::has_monitor(uint32_t monitorKey) const noexcept {
    return monitors_.find(monitorKey) != monitors_.end();
}

MotionMonitorState MotionRouter::monitor_state(uint32_t monitorKey) const noexcept {
    auto it = monitors_.find(monitorKey);
    return (it == monitors_.end()) ? MotionMonitorState{} : it->second;
}

void MotionRouter::prune_to_known_monitors(const std::vector<uint32_t>& activeKeys) noexcept {
    if (activeKeys.empty()) {
        return;
    }
    for (auto it = monitors_.begin(); it != monitors_.end();) {
        if (std::find(activeKeys.begin(), activeKeys.end(), it->first) == activeKeys.end()) {
            it = monitors_.erase(it);
        } else {
            ++it;
        }
    }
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
    return roundly::detect_live_wallpaper_host();
}

ShellThemeSignals query_personalize_key_signals(HKEY personalizeKey) noexcept {
    ShellThemeSignals out{};
    out.highContrast = query_high_contrast();
    if (!personalizeKey) {
        return out;
    }

    // Intentionally read SystemUsesLightTheme (shell/taskbar), NEVER AppsUseLightTheme.
    DWORD systemLight = 0;
    if (read_reg_dword(personalizeKey, L"SystemUsesLightTheme", systemLight)) {
        out.systemUsesLightTheme = (systemLight != 0);
    }

    DWORD enableTransparency = 1;
    if (read_reg_dword(personalizeKey, L"EnableTransparency", enableTransparency)) {
        out.transparencyEnabled = (enableTransparency != 0);
    }
    return out;
}

ShellThemeSignals query_shell_theme_signals() noexcept {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0,
            KEY_READ,
            &hKey) == ERROR_SUCCESS) {
        ShellThemeSignals out = query_personalize_key_signals(hKey);
        RegCloseKey(hKey);
        return out;
    }
    ShellThemeSignals fallback{};
    fallback.highContrast = query_high_contrast();
    return fallback;
}

namespace {

StateSignals collect_signals_impl(
    bool batterySaverActive,
    bool refreshLiveEnvironment,
    bool refreshThemeAndEdge,
    bool cachedLiveWallpaper,
    const std::vector<uint32_t>& cachedLiveWallpaperMonitors,
    const ShellThemeSignals& cachedTheme,
    TaskbarEdge cachedTaskbarEdge,
    bool hasCachedTaskbarEdge) noexcept {
    StateSignals s{};
    s.batterySaver = batterySaverActive;
    const bool queryFastEnv = refreshLiveEnvironment || refreshThemeAndEdge;
    s.taskbarEdge = (queryFastEnv || !hasCachedTaskbarEdge)
        ? query_taskbar_edge()
        : cachedTaskbarEdge;
    if (refreshLiveEnvironment) {
        s.liveWallpaperDetected = detect_live_wallpaper_per_monitor(s.liveWallpaperMonitors);
    } else {
        s.liveWallpaperDetected = cachedLiveWallpaper;
        s.liveWallpaperMonitors = cachedLiveWallpaperMonitors;
    }
    const ShellThemeSignals theme = queryFastEnv ? query_shell_theme_signals() : cachedTheme;
    s.systemUsesLightTheme = theme.systemUsesLightTheme;
    s.transparencyEnabled = theme.transparencyEnabled;
    s.highContrast = theme.highContrast;

    // Check foreground window for Start / Search / Fullscreen
    HWND fg = GetForegroundWindow();
    if (fg && IsWindow(fg)) {
        DWORD fgPid = 0;
        GetWindowThreadProcessId(fg, &fgPid);
        std::wstring proc = get_process_basename(fgPid);
        const std::wstring fgClass = get_window_class(fg);
        if (is_start_menu_host_process(proc, fgClass)) {
            s.startOpen = true;
        } else if (is_search_host_process(proc)) {
            s.searchOpen = true;
        } else {
            uint32_t fgMonKey = 0u;
            if (is_window_fullscreen(fg, &fgMonKey)) {
                s.fullscreenApp = true;
                if (fgMonKey != 0u) {
                    s.fullscreenMonitors.push_back(fgMonKey);
                }
            }
        }
    }

    // Scan user windows for maximized / visible / per-monitor fullscreen state
    WindowScanContext wctx{};
    EnumWindows(enum_windows_for_state, reinterpret_cast<LPARAM>(&wctx));
    s.visibleWindow = wctx.hasVisible;
    s.maximizedWindow = wctx.hasMaximized;
    if (!wctx.fullscreenMonitors.empty()) {
        s.fullscreenApp = true;
        s.fullscreenMonitors.insert(
            s.fullscreenMonitors.end(),
            wctx.fullscreenMonitors.begin(),
            wctx.fullscreenMonitors.end());
    }
    if (!s.fullscreenMonitors.empty()) {
        std::sort(s.fullscreenMonitors.begin(), s.fullscreenMonitors.end());
        s.fullscreenMonitors.erase(
            std::unique(s.fullscreenMonitors.begin(), s.fullscreenMonitors.end()),
            s.fullscreenMonitors.end());
    }

    // Check Shell notification state for exclusive D3D / presentation fullscreen
    if (!s.fullscreenApp) {
        QUERY_USER_NOTIFICATION_STATE quns = QUNS_ACCEPTS_NOTIFICATIONS;
        if (SUCCEEDED(SHQueryUserNotificationState(&quns))) {
            if (quns == QUNS_RUNNING_D3D_FULL_SCREEN || quns == QUNS_PRESENTATION_MODE) {
                s.fullscreenApp = true;
                if (fg && IsWindow(fg) && is_user_app_window(fg)) {
                    HMONITOR hMon = MonitorFromWindow(fg, MONITOR_DEFAULTTONULL);
                    MONITORINFO mi{};
                    mi.cbSize = sizeof(mi);
                    if (hMon && GetMonitorInfoW(hMon, &mi)) {
                        const uint32_t fgMonKey = roundly::compute_monitor_rect_key(mi.rcMonitor);
                        if (fgMonKey != 0u) {
                            s.fullscreenMonitors.push_back(fgMonKey);
                        }
                    }
                }
            }
        }
    }

    return s;
}

} // namespace

StateSignals collect_current_state_signals(bool batterySaverActive) noexcept {
    return collect_signals_impl(
        batterySaverActive, true, true, false, {}, ShellThemeSignals{}, TaskbarEdge::Bottom, false);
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
        cachedTheme_ = query_shell_theme_signals();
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

    if (hostHwnd_) {
        KillTimer(hostHwnd_, kStateEvalDebounceTimerId);
    }

    if (powerNotify_) {
        UnregisterPowerSettingNotification(powerNotify_);
        powerNotify_ = nullptr;
    }

    if (activeInstance_ == this) {
        activeInstance_ = nullptr;
    }

    onStateChanged_ = nullptr;
    onTaskbarCreated_ = nullptr;
    onWallpaperChanged_ = nullptr;

    hostHwnd_ = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        initialized_ = false;
        debounceTimerActive_ = false;
        pendingRefreshEnv_ = false;
        pendingRefreshTheme_ = false;
        hasCachedTaskbarEdge_ = false;
        cachedLiveWallpaperMonitors_.clear();
    }
}

bool EventDrivenStateMonitor::handle_window_message(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_TIMER && wParam == kStateEvalDebounceTimerId) {
        if (hostHwnd_) {
            KillTimer(hostHwnd_, kStateEvalDebounceTimerId);
        }
        bool refreshEnv = false;
        bool refreshTheme = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            debounceTimerActive_ = false;
            refreshEnv = pendingRefreshEnv_;
            refreshTheme = pendingRefreshTheme_;
            pendingRefreshEnv_ = false;
            pendingRefreshTheme_ = false;
        }
        evaluate_and_notify(false, refreshEnv, refreshTheme);
        return true;
    }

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
#ifdef HSHELL_MONITORCHANGED
            if (shellEvent == HSHELL_MONITORCHANGED) {
                evaluate_and_notify(false, true, true);
                return true;
            }
#endif
            const bool wantEnvRefresh =
                (shellEvent == HSHELL_WINDOWCREATED || shellEvent == HSHELL_WINDOWDESTROYED) &&
                should_refresh_env_on_window_event(GetTickCount64());
            schedule_debounced_eval(wantEnvRefresh, false);
        }
        return true;
    }

    if (taskbarCreatedMsg_ != 0 && msg == taskbarCreatedMsg_) {
        if (onTaskbarCreated_) {
            onTaskbarCreated_();
        }
        evaluate_and_notify(true, true, true);
        return true;
    }

    if (msg == WM_POWERBROADCAST) {
        if (wParam == PBT_POWERSETTINGCHANGE && lParam != 0) {
            auto* pbs = reinterpret_cast<const POWERBROADCAST_SETTING*>(lParam);
            if (IsEqualGUID(pbs->PowerSetting, GUID_POWER_SAVING_STATUS) && pbs->DataLength >= sizeof(DWORD)) {
                DWORD val = 0;
                std::memcpy(&val, pbs->Data, sizeof(DWORD));
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    batterySaver_ = (val != 0);
                }
                evaluate_and_notify(false, false, false);
                return true;
            }
        } else if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                batterySaver_ = query_initial_battery_saver();
            }
            evaluate_and_notify(true, true, true);
            if (onWallpaperChanged_) {
                onWallpaperChanged_();
            }
            return false;
        }
    }

    if (msg == WM_DISPLAYCHANGE) {
        evaluate_and_notify(false, true, true);
        return false; // Allow other handlers (e.g. main WndProc) to see it too
    }

    if (msg == WM_SETTINGCHANGE) {
        // GA-13 P1-3: coalesce WM_SETTINGCHANGE bursts through debounce + 2s live-wallpaper
        // detection throttle so broadcast storms do not spam EnumWindows+OpenProcess.
        const bool wantLiveProbe = should_refresh_env_on_window_event(GetTickCount64());
        schedule_debounced_eval(wantLiveProbe, true);
        if (onWallpaperChanged_) {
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

    if (msg == WM_THEMECHANGED
#ifdef WM_DWMCOLORIZATIONCOLORCHANGED
        || msg == WM_DWMCOLORIZATIONCOLORCHANGED
#else
        || msg == 0x0320u
#endif
    ) {
        const bool wantLiveProbe = should_refresh_env_on_window_event(GetTickCount64());
        schedule_debounced_eval(wantLiveProbe, true);
        return false;
    }

    return false;
}

void EventDrivenStateMonitor::refresh() {
    evaluate_and_notify(true, true, true);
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

bool EventDrivenStateMonitor::should_refresh_env_on_window_event(uint64_t nowTick) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (lastEnvRefreshTick_ == 0ull || nowTick < lastEnvRefreshTick_) {
        return true;
    }
    return (nowTick - lastEnvRefreshTick_) >= kEnvRefreshThrottleMs;
}

bool EventDrivenStateMonitor::has_cached_taskbar_edge() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return hasCachedTaskbarEdge_;
}

TaskbarEdge EventDrivenStateMonitor::cached_taskbar_edge() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return cachedTaskbarEdge_;
}

void EventDrivenStateMonitor::set_cached_taskbar_edge_for_test(TaskbarEdge edge, uint64_t lastEnvRefreshTick) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    cachedTaskbarEdge_ = edge;
    hasCachedTaskbarEdge_ = true;
    lastEnvRefreshTick_ = lastEnvRefreshTick;
}

void EventDrivenStateMonitor::on_win_event(DWORD /*event*/, HWND /*hwnd*/, LONG /*idObject*/, LONG /*idChild*/) {
    schedule_debounced_eval(false, false);
}

void EventDrivenStateMonitor::schedule_debounced_eval(bool refreshEnvironment, bool refreshTheme) {
    if (!hostHwnd_ || !IsWindow(hostHwnd_)) {
        evaluate_and_notify(false, refreshEnvironment, refreshTheme);
        return;
    }
    bool needSetTimer = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pendingRefreshEnv_ = pendingRefreshEnv_ || refreshEnvironment;
        pendingRefreshTheme_ = pendingRefreshTheme_ || refreshTheme;
        if (!debounceTimerActive_) {
            debounceTimerActive_ = true;
            needSetTimer = true;
        }
    }
    if (needSetTimer && SetTimer(hostHwnd_, kStateEvalDebounceTimerId, kStateEvalDebounceMs, nullptr) == 0) {
        bool refreshEnv = false;
        bool refreshThm = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            debounceTimerActive_ = false;
            refreshEnv = pendingRefreshEnv_;
            refreshThm = pendingRefreshTheme_;
            pendingRefreshEnv_ = false;
            pendingRefreshTheme_ = false;
        }
        evaluate_and_notify(false, refreshEnv, refreshThm);
    }
}

void EventDrivenStateMonitor::evaluate_and_notify(bool forceNotify, bool refreshEnvironment, bool refreshTheme) {
    bool batterySaver = false;
    bool cachedLive = false;
    std::vector<uint32_t> cachedLiveMons;
    ShellThemeSignals cachedTheme{};
    TaskbarEdge cachedEdge = TaskbarEdge::Bottom;
    bool hasCachedEdge = false;
    const uint64_t nowTick = GetTickCount64();
    const bool allowLiveProbe = refreshEnvironment && (forceNotify || should_refresh_env_on_window_event(nowTick));
    {
        std::lock_guard<std::mutex> lock(mutex_);
        batterySaver = batterySaver_;
        cachedLive = cachedLiveWallpaper_;
        cachedLiveMons = cachedLiveWallpaperMonitors_;
        cachedTheme = cachedTheme_;
        cachedEdge = cachedTaskbarEdge_;
        hasCachedEdge = hasCachedTaskbarEdge_;
    }

    const bool refreshFastEnv = refreshEnvironment || refreshTheme;
    StateSignals nextSignals = collect_signals_impl(
        batterySaver,
        allowLiveProbe,
        refreshFastEnv,
        cachedLive,
        cachedLiveMons,
        cachedTheme,
        cachedEdge,
        hasCachedEdge);
    DynamicStateId nextState = resolve_dynamic_state(nextSignals);

    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cachedTaskbarEdge_ = nextSignals.taskbarEdge;
        hasCachedTaskbarEdge_ = true;
        if (refreshFastEnv) {
            cachedTheme_.systemUsesLightTheme = nextSignals.systemUsesLightTheme;
            cachedTheme_.transparencyEnabled = nextSignals.transparencyEnabled;
            cachedTheme_.highContrast = nextSignals.highContrast;
        }
        if (allowLiveProbe) {
            cachedLiveWallpaper_ = nextSignals.liveWallpaperDetected;
            cachedLiveWallpaperMonitors_ = nextSignals.liveWallpaperMonitors;
            lastEnvRefreshTick_ = GetTickCount64();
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

namespace {

bool material_tint_differs(const GlassMaterialParams& a, const GlassMaterialParams& b) noexcept {
    constexpr float kEps = 0.002f;
    return std::fabs(a.tintR - b.tintR) > kEps ||
           std::fabs(a.tintG - b.tintG) > kEps ||
           std::fabs(a.tintB - b.tintB) > kEps ||
           std::fabs(a.tintOpacity - b.tintOpacity) > kEps;
}

struct TierRoutingOutcome {
    RenderTier effectiveTier = RenderTier::T0_Static;
    AppearanceFallbackReason fallbackReason = AppearanceFallbackReason::None;
    bool needsRenderPrep = false;
    bool tryNativeMica = false;
};

TierRoutingOutcome route_material_tier(
    const GlassMaterialParams& material,
    const RoundlyWallpaperAnalysisPayload& analysis,
    const StateSignals& signals,
    bool effectiveEffectsEnabled,
    bool liveWallpaper,
    bool sessionMicaBrushUnavailable) noexcept {
    TierRoutingOutcome out{};
    if (!effectiveEffectsEnabled) {
        out.effectiveTier = RenderTier::T0_Static;
        out.fallbackReason = AppearanceFallbackReason::None;
        return out;
    }
    if (signals.highContrast) {
        out.effectiveTier = RenderTier::T0_Static;
        out.fallbackReason = AppearanceFallbackReason::HighContrast;
        return out;
    }
    if (!signals.transparencyEnabled) {
        out.effectiveTier = RenderTier::T0_Static;
        out.fallbackReason = AppearanceFallbackReason::TransparencyDisabled;
        return out;
    }
    // P0-G2 (GA-10 FS-1): pause live T3 WGC / T2 decorations immediately on any monitor
    // hosting an active fullscreen app or game; resumes immediately on fullscreen exit.
    if (signals.fullscreenApp) {
        out.effectiveTier = RenderTier::T0_Static;
        out.fallbackReason = AppearanceFallbackReason::GpuBudget;
        out.needsRenderPrep = false;
        out.tryNativeMica = false;
        return out;
    }

    const MaterialKind kind = static_cast<MaterialKind>(material.material);
    const RenderTier prefTier = static_cast<RenderTier>(material.preferredTier);
    const bool hasStaticMicaTex = ((analysis.flags & kAnalysisHasMica) != 0u) ||
                                  ((analysis.flags & kAnalysisValid) != 0u);

    switch (kind) {
        case MaterialKind::Clear:
        case MaterialKind::Solid:
            out.effectiveTier = RenderTier::T0_Static;
            out.fallbackReason = AppearanceFallbackReason::None;
            return out;

        case MaterialKind::LiquidGlassIos26:
        case MaterialKind::LiquidGlassIos27:
            if (prefTier == RenderTier::T0_Static) {
                out.effectiveTier = RenderTier::T0_Static;
                return out;
            }
            if (prefTier == RenderTier::T1_CompositionLive) {
                out.effectiveTier = RenderTier::T1_CompositionLive;
                return out;
            }
            if (signals.batterySaver) {
                out.effectiveTier = RenderTier::T1_CompositionLive;
                out.fallbackReason = AppearanceFallbackReason::BatterySaver;
                return out;
            }
            if (liveWallpaper) {
                out.effectiveTier = RenderTier::T3_LiveExact;
                out.fallbackReason = AppearanceFallbackReason::None;
                out.needsRenderPrep = true;
                return out;
            }
            out.effectiveTier = (prefTier == RenderTier::T3_LiveExact)
                ? RenderTier::T3_LiveExact
                : RenderTier::T2_BakedExact;
            out.needsRenderPrep = true;
            return out;

        case MaterialKind::MicaEmulated:
        case MaterialKind::MicaAltEmulated:
            if (prefTier == RenderTier::T0_Static) {
                out.effectiveTier = RenderTier::T0_Static;
                return out;
            }
            if (prefTier == RenderTier::T2_BakedExact || prefTier == RenderTier::T3_LiveExact) {
                if (signals.batterySaver) {
                    out.effectiveTier = RenderTier::T1_CompositionLive;
                    out.fallbackReason = AppearanceFallbackReason::BatterySaver;
                    return out;
                }
                if (liveWallpaper) {
                    out.effectiveTier = RenderTier::T3_LiveExact;
                    out.fallbackReason = AppearanceFallbackReason::None;
                    out.needsRenderPrep = true;
                    return out;
                }
                if (!hasStaticMicaTex) {
                    out.effectiveTier = RenderTier::T1_CompositionLive;
                    out.fallbackReason = AppearanceFallbackReason::NoStaticImage;
                    return out;
                }
                out.effectiveTier = (prefTier == RenderTier::T3_LiveExact)
                    ? RenderTier::T3_LiveExact
                    : RenderTier::T2_BakedExact;
                out.needsRenderPrep = true;
                return out;
            }
            if (prefTier == RenderTier::T1_CompositionLive) {
                if (sessionMicaBrushUnavailable) {
                    if (!signals.batterySaver && liveWallpaper) {
                        out.effectiveTier = RenderTier::T3_LiveExact;
                        out.fallbackReason = AppearanceFallbackReason::WallpaperBrushUnavailable;
                        out.needsRenderPrep = true;
                        return out;
                    }
                    if (!signals.batterySaver && hasStaticMicaTex) {
                        out.effectiveTier = RenderTier::T2_BakedExact;
                        out.fallbackReason = AppearanceFallbackReason::WallpaperBrushUnavailable;
                        out.needsRenderPrep = true;
                        return out;
                    }
                    out.effectiveTier = RenderTier::T1_CompositionLive;
                    out.fallbackReason = AppearanceFallbackReason::WallpaperBrushUnavailable;
                    return out;
                }
                out.effectiveTier = RenderTier::T1_CompositionLive;
                out.tryNativeMica = true;
                return out;
            }
            // Auto: live wallpaper routes to T3_LiveExact (WGC GPU mip blur), static wallpaper
            // routes to T2_BakedExact, and BatterySaver/NoStaticImage stay on T1 fallback.
            if (signals.batterySaver) {
                out.effectiveTier = RenderTier::T1_CompositionLive;
                out.fallbackReason = AppearanceFallbackReason::BatterySaver;
                out.tryNativeMica = !sessionMicaBrushUnavailable;
                return out;
            }
            if (liveWallpaper) {
                out.effectiveTier = RenderTier::T3_LiveExact;
                out.fallbackReason = AppearanceFallbackReason::None;
                out.needsRenderPrep = true;
                return out;
            }
            if (!hasStaticMicaTex) {
                out.effectiveTier = RenderTier::T1_CompositionLive;
                out.fallbackReason = AppearanceFallbackReason::NoStaticImage;
                out.tryNativeMica = !sessionMicaBrushUnavailable;
                return out;
            }
            out.effectiveTier = RenderTier::T2_BakedExact;
            out.fallbackReason = sessionMicaBrushUnavailable
                ? AppearanceFallbackReason::WallpaperBrushUnavailable
                : AppearanceFallbackReason::None;
            out.needsRenderPrep = true;
            return out;

        case MaterialKind::Acrylic:
        case MaterialKind::WindowsBlur:
        case MaterialKind::Aero7:
        default:
            if (prefTier == RenderTier::T0_Static) {
                out.effectiveTier = RenderTier::T0_Static;
                return out;
            }
            if (prefTier == RenderTier::T1_CompositionLive) {
                out.effectiveTier = RenderTier::T1_CompositionLive;
                return out;
            }
            if (prefTier == RenderTier::T2_BakedExact || prefTier == RenderTier::T3_LiveExact) {
                if (signals.batterySaver) {
                    out.effectiveTier = RenderTier::T1_CompositionLive;
                    out.fallbackReason = AppearanceFallbackReason::BatterySaver;
                    return out;
                }
                if (liveWallpaper) {
                    out.effectiveTier = RenderTier::T3_LiveExact;
                    out.fallbackReason = AppearanceFallbackReason::None;
                    out.needsRenderPrep = true;
                    return out;
                }
                out.effectiveTier = (prefTier == RenderTier::T3_LiveExact)
                    ? RenderTier::T3_LiveExact
                    : RenderTier::T2_BakedExact;
                out.needsRenderPrep = true;
                return out;
            }
            // Auto: live wallpaper routes to T3_LiveExact (WGC + GPU blur), static wallpaper
            // routes to T2_BakedExact; battery saver keeps the T1 fallback.
            if (signals.batterySaver) {
                out.effectiveTier = RenderTier::T1_CompositionLive;
                out.fallbackReason = AppearanceFallbackReason::BatterySaver;
                return out;
            }
            if (liveWallpaper) {
                out.effectiveTier = RenderTier::T3_LiveExact;
                out.fallbackReason = AppearanceFallbackReason::None;
                out.needsRenderPrep = true;
                return out;
            }
            out.effectiveTier = RenderTier::T2_BakedExact;
            out.needsRenderPrep = true;
            return out;
    }
}

} // namespace

uint32_t query_primary_monitor_key() noexcept {
    HMONITOR hPrimary = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    if (!hPrimary) {
        return 0;
    }
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hPrimary, &mi)) {
        return 0;
    }
    return roundly::compute_monitor_rect_key(mi.rcMonitor);
}

std::vector<uint32_t> query_active_monitor_keys() noexcept {
    std::vector<uint32_t> keys;
    try {
        EnumDisplayMonitors(
            nullptr,
            nullptr,
            [](HMONITOR hMon, HDC, LPRECT, LPARAM lp) -> BOOL {
                auto* out = reinterpret_cast<std::vector<uint32_t>*>(lp);
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                if (out && hMon && GetMonitorInfoW(hMon, &mi)) {
                    out->push_back(roundly::compute_monitor_rect_key(mi.rcMonitor));
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&keys));
    } catch (...) {
    }
    return keys;
}

bool is_active_monitor_key(uint32_t monitorKey) noexcept {
    if (monitorKey == 0) return false;
    if (monitorKey < 64u) return true;
    try {
        const std::vector<uint32_t> keys = query_active_monitor_keys();
        return std::find(keys.begin(), keys.end(), monitorKey) != keys.end();
    } catch (...) {
        return false;
    }
}

uint64_t ExplorerWatchGate::begin_watch(DWORD pid) noexcept {
    watchedPid_ = pid;
    ++generation_;
    if (generation_ == 0) generation_ = 1;
    return generation_;
}

void ExplorerWatchGate::clear_watch() noexcept {
    watchedPid_ = 0;
    ++generation_;
    if (generation_ == 0) generation_ = 1;
}

bool ExplorerWatchGate::is_current(uint64_t generation, DWORD pid) const noexcept {
    return pid != 0 && watchedPid_ == pid && generation == generation_;
}

bool explorer_pid_transition_requires_reattach(uint32_t prevPid, DWORD newPid) noexcept {
    return prevPid != 0 && newPid != 0 && prevPid != newPid;
}

void RenderRestartBudget::prune(uint64_t nowMs) noexcept {
    while (!timestamps_.empty() && nowMs >= timestamps_.front() &&
           (nowMs - timestamps_.front()) >= kWindowMs) {
        timestamps_.pop_front();
    }
    if (!timestamps_.empty() && nowMs < timestamps_.front()) {
        // Clock moved backwards; reset stale budget rather than blocking restarts forever.
        timestamps_.clear();
    }
}

bool RenderRestartBudget::can_restart(uint64_t nowMs) noexcept {
    prune(nowMs);
    return timestamps_.size() < kMaxRestarts;
}

bool RenderRestartBudget::record_restart(uint64_t nowMs) noexcept {
    prune(nowMs);
    if (timestamps_.size() >= kMaxRestarts) {
        return false;
    }
    timestamps_.push_back(nowMs);
    return true;
}

std::optional<uint64_t> RenderRestartBudget::next_retry_delay_ms(uint64_t nowMs) noexcept {
    prune(nowMs);
    if (timestamps_.size() < kMaxRestarts) {
        return std::nullopt;
    }
    const uint64_t expiry = timestamps_.front() + kWindowMs;
    const uint64_t delay = (expiry > nowMs) ? (expiry - nowMs) : 1ULL;
    return delay == 0 ? 1ULL : delay;
}

size_t RenderRestartBudget::recent_count(uint64_t nowMs) noexcept {
    prune(nowMs);
    return timestamps_.size();
}

bool all_monitors_fullscreen(
    const StateSignals& signals,
    const std::vector<uint32_t>& trackedMonitorKeys) noexcept {
    if (!signals.fullscreenApp) return false;
    if (signals.fullscreenMonitors.empty()) return true;
    if (trackedMonitorKeys.empty()) return true;
    bool hasAnyKey = false;
    for (uint32_t key : trackedMonitorKeys) {
        if (key == 0u) continue;
        hasAnyKey = true;
        if (!signals.is_monitor_fullscreen(key)) {
            return false;
        }
    }
    return hasAnyKey || signals.fullscreenApp;
}

bool config_needs_render_worker(
    const RoundlyConfigSnapshot& cfg,
    const StateSignals& signals,
    bool sessionMicaBrushUnavailable,
    bool analysisPending,
    const std::vector<uint32_t>& trackedMonitorKeys) noexcept {
    if (cfg.enabled == 0) return false;
    if (signals.highContrast) return false;
    if (!signals.transparencyEnabled) return false;
    // P0-G2 (GA-10 FS-1): stop forcing render worker wakeups when all monitors are in fullscreen.
    if (all_monitors_fullscreen(signals, trackedMonitorKeys)) return false;
    if (analysisPending) return true;

    // Evaluate per-monitor when tracked keys are provided so mixed fullscreen/desktop setups
    // keep the render worker running for any non-fullscreen monitor that needs T2/T3.
    if (!trackedMonitorKeys.empty() && !signals.fullscreenMonitors.empty()) {
        for (uint32_t key : trackedMonitorKeys) {
            if (key == 0u || signals.is_monitor_fullscreen(key)) continue;
            StateSignals monSig = signals;
            monSig.fullscreenApp = false;
            monSig.liveWallpaperDetected = signals.is_monitor_live_wallpaper(key);
            const EffectiveConfig eff = resolve_effective_config(cfg, monSig);
            if (!eff.enabled) continue;
            RoundlyWallpaperAnalysisPayload analysis{};
            analysis.flags = kAnalysisValid | kAnalysisHasMica;
            const TierRoutingOutcome outcome = route_material_tier(
                eff.material,
                analysis,
                monSig,
                eff.enabled,
                monSig.liveWallpaperDetected,
                sessionMicaBrushUnavailable);
            if (outcome.needsRenderPrep) return true;
        }
        return false;
    }

    const EffectiveConfig eff = resolve_effective_config(cfg, signals);
    if (!eff.enabled) return false;

    // Synthetic static-mica analysis: the decision asks whether the effective
    // material tier could require render prep once analysis is available.
    RoundlyWallpaperAnalysisPayload analysis{};
    analysis.flags = kAnalysisValid | kAnalysisHasMica;
    const bool liveWallpaper = signals.liveWallpaperDetected;
    const TierRoutingOutcome outcome = route_material_tier(
        eff.material,
        analysis,
        signals,
        eff.enabled,
        liveWallpaper,
        sessionMicaBrushUnavailable);
    return outcome.needsRenderPrep;
}

bool config_needs_render_worker(
    const RoundlyConfigSnapshot& cfg,
    const StateSignals& signals,
    bool sessionMicaBrushUnavailable,
    bool analysisPending) noexcept {
    return config_needs_render_worker(
        cfg, signals, sessionMicaBrushUnavailable, analysisPending, {});
}

RenderLifecycleController::LifecycleAction RenderLifecycleController::evaluate(
    bool needed,
    bool running,
    uint64_t nowMs,
    uint64_t* outRemainingMs) noexcept {
    if (outRemainingMs) *outRemainingMs = 0ull;
    running_ = running;

    if (needed && !running) {
        idleTimerArmed_ = false;
        idleSinceMs_ = 0ull;
        return LifecycleAction::StartRender;
    }
    if (needed && running) {
        const bool wasArmed = idleTimerArmed_;
        idleTimerArmed_ = false;
        idleSinceMs_ = 0ull;
        return wasArmed ? LifecycleAction::CancelIdleStop : LifecycleAction::None;
    }
    if (!needed && running) {
        if (!idleTimerArmed_) {
            idleTimerArmed_ = true;
            idleSinceMs_ = nowMs;
        }
        const uint64_t elapsed = (nowMs >= idleSinceMs_) ? (nowMs - idleSinceMs_) : 0ull;
        if (elapsed >= kIdleStopDelayMs) {
            return LifecycleAction::StopRenderIdle;
        }
        if (outRemainingMs) {
            *outRemainingMs = kIdleStopDelayMs - elapsed;
        }
        return LifecycleAction::ScheduleIdleStop;
    }
    // !needed && !running
    idleTimerArmed_ = false;
    idleSinceMs_ = 0ull;
    return LifecycleAction::None;
}

uint64_t query_unbiased_time_ms() noexcept {
    ULONGLONG ticks100ns = 0ull;
    if (QueryUnbiasedInterruptTime(&ticks100ns) && ticks100ns != 0ull) {
        return static_cast<uint64_t>(ticks100ns / 10000ull);
    }
    return static_cast<uint64_t>(GetTickCount64());
}

void RenderLifecycleController::mark_intentional_stop_started() noexcept {
    intentionalStopInFlight_ = true;
}

RenderLifecycleController::ExitClassification RenderLifecycleController::classify_exit() noexcept {
    const bool intentional = intentionalStopInFlight_;
    intentionalStopInFlight_ = false;
    idleTimerArmed_ = false;
    idleSinceMs_ = 0ull;
    running_ = false;
    return intentional ? ExitClassification::IntentionalStop : ExitClassification::UnexpectedCrash;
}

RenderLifecycleController::ExitClassification RenderLifecycleController::classify_exit(DWORD exitCode) noexcept {
    const bool intentional = intentionalStopInFlight_;
    intentionalStopInFlight_ = false;
    idleTimerArmed_ = false;
    idleSinceMs_ = 0ull;
    running_ = false;
    if (intentional) {
        return ExitClassification::IntentionalStop;
    }
    if (exitCode == 0u) {
        return ExitClassification::CleanExit;
    }
    if (exitCode == kDeviceLostExitCode) {
        return ExitClassification::DeviceLost;
    }
    // F2/P1-1B: exitCode == 2 means a duplicate roundly_render instance exited because
    // another instance already holds the single-instance mutex. This is NOT a crash:
    // it must not consume restart budget and must not tear down the active sibling.
    if (exitCode == kDuplicateInstanceExitCode) {
        return ExitClassification::DuplicateInstance;
    }
    return ExitClassification::UnexpectedCrash;
}

void RenderLifecycleController::note_process_started() noexcept {
    running_ = true;
    intentionalStopInFlight_ = false;
    idleTimerArmed_ = false;
    idleSinceMs_ = 0ull;
}

DaemonCliOptions parse_daemon_cli_args(const std::vector<std::wstring>& args) noexcept {
    DaemonCliOptions options{};
    for (const std::wstring& arg : args) {
        if (arg == L"--self-check") {
            options.selfCheck = true;
        } else if (arg == L"--detach-tap") {
            options.detachTap = true;
        } else if (arg == L"--install-autostart") {
            options.installAutostart = true;
        } else if (arg == L"--uninstall-autostart") {
            options.uninstallAutostart = true;
        } else if (arg == L"--try") {
            options.tryMode = true;
        }
    }
    if (options.tryMode) {
        // --try safe preview must never mutate autostart registry keys.
        options.installAutostart = false;
        options.uninstallAutostart = false;
    }
    return options;
}

RoundlyConfigSnapshot make_try_mode_config() noexcept {
    RoundlyConfigSnapshot cfg = make_material_config(
        MaterialId::LiquidGlass,
        LayoutMode::Islands,
        35u,
        CompactDockPref::ThemeDefault,
        false);
    cfg.protocolVersion = kProtocolVersion;
    cfg.revision = 1u;
    cfg.enabled = 1u;
    return cfg;
}

bool execute_try_mode_teardown_ipc(
    IpcClientPool& pool,
    const std::wstring& tapPipeName,
    const std::wstring& renderPipeName,
    bool tapAttached,
    bool renderRunning,
    IpcExpectedServer tapExpected,
    IpcExpectedServer renderExpected) noexcept {
    bool allOk = true;
    RoundlyIpcHeader hdr{};
    std::vector<uint8_t> payload;

    if (tapAttached) {
        payload.clear();
        const bool sent = pool.request(
            tapPipeName,
            RoundlyIpcMsgType::ResetTaskbar,
            nullptr,
            0,
            hdr,
            payload,
            500,
            tapExpected);
        allOk = allOk && sent && hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack);
    }
    if (renderRunning) {
        payload.clear();
        const bool sent = pool.request(
            renderPipeName,
            RoundlyIpcMsgType::ResetTaskbar,
            nullptr,
            0,
            hdr,
            payload,
            500,
            renderExpected);
        allOk = allOk && sent && hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack);
    }
    if (tapAttached) {
        payload.clear();
        const bool sent = pool.request(
            tapPipeName,
            RoundlyIpcMsgType::Detach,
            nullptr,
            0,
            hdr,
            payload,
            500,
            tapExpected);
        allOk = allOk && sent;
    }
    return allOk;
}

RenderPeerAction decide_render_peer_action(const RenderPeerFacts& facts) noexcept {
    if (facts.alreadyOwned) {
        return RenderPeerAction::None;
    }
    if (!facts.pingOk) {
        return RenderPeerAction::SpawnOwned;
    }
    if (facts.verifiedSameUserSession && facts.verifiedImageName) {
        return RenderPeerAction::AdoptMonitorOnly;
    }
    return RenderPeerAction::None;
}

bool is_fullscreen_window_candidate(const FullscreenWindowTraits& traits) noexcept {
    if (!traits.visible || traits.iconic) return false;
    if (traits.cloaked || traits.shellDesktopClass) return false;
    if (traits.toolWindow || traits.noActivate) return false;
    // Same-process owned popups (Chrome/Electron fullscreen windows) are real fullscreen apps;
    // only cross-process owned windows are shell popups/tooltips and must be ignored.
    if (traits.hasOwnerWithoutAppWindow && !traits.ownerSameProcess) return false;
    if (!traits.coversMonitor) return false;
    return !traits.hasCaption || !traits.hasBorder;
}

bool analysis_response_matches_request(uint32_t requestedKey, uint32_t responseKey) noexcept {
    if (responseKey == 0) return false;
    return requestedKey == 0 || requestedKey == responseKey;
}

bool analysis_response_is_primary(
    uint32_t responseKey,
    uint32_t requestedKey,
    uint32_t coordinatorPrimaryKey,
    uint32_t osPrimaryKey) noexcept {
    if (responseKey == 0) return false;
    if (coordinatorPrimaryKey != 0) return responseKey == coordinatorPrimaryKey;
    if (osPrimaryKey != 0) return responseKey == osPrimaryKey;
    if (requestedKey != 0) return responseKey == requestedKey;
    return true;
}

bool DaemonDispatchQueue::is_control(DispatchKind kind) noexcept {
    return kind == DispatchKind::ResetAll || kind == DispatchKind::NotifyWallpaperChanged;
}

bool DaemonDispatchQueue::is_replaceable(DispatchKind kind) noexcept {
    switch (kind) {
        case DispatchKind::PushConfig:
        case DispatchKind::PushSelectorProfile:
        case DispatchKind::ForwardLayout:
        case DispatchKind::ForwardSurface:
        case DispatchKind::RequestAndForwardSurface:
        case DispatchKind::SyncMonitorAnalysis:
        case DispatchKind::PushMonitorAppearance:
        case DispatchKind::RemoveMonitorAppearance:
        case DispatchKind::RefreshRenderStatus:
        case DispatchKind::SyncPresentedSurface:
        case DispatchKind::InvalidateTapSurface:
            return true;
        case DispatchKind::NotifyWallpaperChanged:
        case DispatchKind::ResetAll:
        default:
            return false;
    }
}

uint32_t DaemonDispatchQueue::item_key(const DispatchItem& item) noexcept {
    switch (item.kind) {
        case DispatchKind::ForwardLayout:
            return item.layout.monitorIndex;
        case DispatchKind::ForwardSurface:
            return item.surface.monitorIndex;
        case DispatchKind::SyncMonitorAnalysis:
        case DispatchKind::PushMonitorAppearance:
        case DispatchKind::RemoveMonitorAppearance:
        case DispatchKind::RequestAndForwardSurface:
        case DispatchKind::ForwardMotionPointer:
        case DispatchKind::SyncPresentedSurface:
        case DispatchKind::InvalidateTapSurface:
            return item.monitorKey;
        case DispatchKind::PushConfig:
        case DispatchKind::PushSelectorProfile:
        case DispatchKind::NotifyWallpaperChanged:
        case DispatchKind::ResetAll:
        default:
            return 0u;
    }
}

bool DaemonDispatchQueue::contains(DispatchKind kind, uint32_t monitorKey) const noexcept {
    for (const auto& existing : items_) {
        if (existing.kind == kind && item_key(existing) == monitorKey) {
            return true;
        }
    }
    return false;
}

void DaemonDispatchQueue::push_front(const DispatchItem& item) {
    items_.push_front(item);
}

bool DaemonDispatchQueue::pop_front(DispatchItem& out) {
    if (items_.empty()) return false;
    out = items_.front();
    items_.pop_front();
    return true;
}

void DaemonDispatchQueue::enqueue(const DispatchItem& item, uint32_t* evictedWakeMonitor) {
    if (evictedWakeMonitor) *evictedWakeMonitor = 0;
    if (item.kind == DispatchKind::ForwardMotionPointer) {
        // One wake per monitor is enough: the drain loop re-arms when a remainder stays pending.
        for (const auto& existing : items_) {
            if (existing.kind == DispatchKind::ForwardMotionPointer &&
                existing.monitorKey == item.monitorKey) {
                return;
            }
        }
    }
    if (is_replaceable(item.kind)) {
        const uint32_t key = item_key(item);
        for (auto it = items_.begin(); it != items_.end(); ++it) {
            if (it->kind == item.kind && item_key(*it) == key) {
                // Coalesce in place. Erase + push_back moved SyncMonitorAnalysis and
                // PushMonitorAppearance behind every newly arrived Ready, which could
                // starve surface transfer indefinitely during a motion burst.
                const bool keepTapPush =
                    (it->kind == DispatchKind::PushConfig) && !it->renderOnly;
                *it = item;
                if (keepTapPush) {
                    it->renderOnly = false;
                }
                return;
            }
        }
    }
    if (items_.size() >= kMaxItems) {
        bool evicted = false;
        if (item.kind == DispatchKind::ForwardMotionPointer) {
            // VD05: protect queued pointer wakeups; evict another job first.
            for (auto it = items_.begin(); it != items_.end(); ++it) {
                if (it->kind != DispatchKind::ForwardMotionPointer && !is_control(it->kind)) {
                    items_.erase(it);
                    evicted = true;
                    break;
                }
            }
        }
        if (!evicted) {
            for (auto it = items_.begin(); it != items_.end(); ++it) {
                if (!is_control(it->kind)) {
                    if (evictedWakeMonitor && it->kind == DispatchKind::ForwardMotionPointer) {
                        *evictedWakeMonitor = it->monitorKey;
                    }
                    items_.erase(it);
                    evicted = true;
                    break;
                }
            }
        }
        if (!evicted) {
            // All slots hold protected control commands: never evict them; drop the new item.
            return;
        }
    }
    items_.push_back(item);
}

MonitorAppearanceCoordinator::MonitorAppearanceCoordinator(uint64_t daemonEpoch) noexcept
    : daemonEpoch_(daemonEpoch != 0 ? daemonEpoch : 1) {}

void MonitorAppearanceCoordinator::set_daemon_epoch(uint64_t epoch) noexcept {
    daemonEpoch_ = (epoch != 0) ? epoch : 1;
}

void MonitorAppearanceCoordinator::reset_all(bool clearSessionMicaFallback) noexcept {
    entries_.clear();
    primaryMonitorKey_ = 0;
    if (clearSessionMicaFallback) {
        sessionMicaBrushUnavailable_ = false;
    }
}

void MonitorAppearanceCoordinator::on_explorer_session_changed() noexcept {
    sessionMicaBrushUnavailable_ = false;
    for (auto& [key, entry] : entries_) {
        (void)key;
        entry.surfaceTransferred = false;
        entry.surfaceRetryUsedForRevision = false;
        entry.lastSurfaceRetryRevision = 0;
        entry.hasTransferredSurfaceKey = false;
        entry.transferredSurfaceKey = SurfaceKey{};
        entry.hasForwardedPresented = false;
        entry.forwardedPresented = RoundlyPresentedSurfacePayload{};
        entry.t1FallbackLatched = false;
        if (entry.hasRequestedAppearance) {
            entry.requestedAppearance.flags &= ~kAppearanceSurfaceReady;
        }
    }
}

void MonitorAppearanceCoordinator::on_theme_or_transparency_changed(
    const StateSignals& prevSignals,
    const StateSignals& nextSignals) noexcept {
    if (prevSignals.transparencyEnabled != nextSignals.transparencyEnabled ||
        prevSignals.highContrast != nextSignals.highContrast) {
        sessionMicaBrushUnavailable_ = false;
    }
}

void MonitorAppearanceCoordinator::set_known_monitor_keys(const std::vector<uint32_t>& keys) noexcept {
    topologyFilterEnabled_ = true;
    knownMonitorKeys_.clear();
    for (uint32_t key : keys) {
        if (key != 0) knownMonitorKeys_.insert(key);
    }
    prune_unknown_monitors();
}

bool MonitorAppearanceCoordinator::is_known_monitor_key(uint32_t monitorKey) const noexcept {
    if (monitorKey == 0) return false;
    if (!topologyFilterEnabled_) return true;
    return knownMonitorKeys_.find(monitorKey) != knownMonitorKeys_.end();
}

void MonitorAppearanceCoordinator::prune_unknown_monitors() noexcept {
    if (!topologyFilterEnabled_) return;
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (knownMonitorKeys_.find(it->first) == knownMonitorKeys_.end()) {
            if (primaryMonitorKey_ == it->first) {
                primaryMonitorKey_ = 0;
            }
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }
}

bool MonitorAppearanceCoordinator::note_layout_frame(
    uint32_t monitorKey,
    uint32_t widthPx,
    uint32_t heightPx) noexcept {
    if (monitorKey == 0) {
        return false;
    }
    if (!is_known_monitor_key(monitorKey)) {
        return false;
    }
    auto it = entries_.find(monitorKey);
    if (it == entries_.end() && entries_.size() >= kMaxMonitoredKeys) {
        return false;
    }
    auto& entry = (it != entries_.end()) ? it->second : entries_[monitorKey];
    entry.monitorKey = monitorKey;
    const bool sizeChanged = entry.hasLayoutSize &&
                             (entry.widthPx != widthPx || entry.heightPx != heightPx);
    entry.widthPx = widthPx;
    entry.heightPx = heightPx;
    entry.hasLayoutSize = true;
    if (sizeChanged && entry.surfaceTransferred) {
        entry.surfaceTransferred = false;
        entry.hasTransferredSurfaceKey = false;
        entry.transferredSurfaceKey = SurfaceKey{};
        entry.hasForwardedPresented = false;
        entry.forwardedPresented = RoundlyPresentedSurfacePayload{};
        if (entry.hasRequestedAppearance) {
            entry.requestedAppearance.flags &= ~kAppearanceSurfaceReady;
        }
        return true;
    }
    return false;
}

void MonitorAppearanceCoordinator::mark_surface_transferred(uint32_t monitorKey, bool transferred) noexcept {
    const uint32_t targetKey = resolve_target_key(monitorKey);
    if (targetKey == 0) {
        return;
    }
    auto it = entries_.find(targetKey);
    if (it == entries_.end()) {
        return;
    }
    it->second.surfaceTransferred = transferred;
    if (!transferred) {
        // Surface invalidated (resize / worker stop / session change): the transferred
        // SurfaceKey and any forwarded PresentedSurface are stale and must be dropped.
        it->second.hasTransferredSurfaceKey = false;
        it->second.transferredSurfaceKey = SurfaceKey{};
        it->second.hasForwardedPresented = false;
        it->second.forwardedPresented = RoundlyPresentedSurfacePayload{};
    }
    if (it->second.hasRequestedAppearance) {
        if (transferred) {
            it->second.requestedAppearance.flags |= kAppearanceSurfaceReady;
        } else {
            it->second.requestedAppearance.flags &= ~kAppearanceSurfaceReady;
        }
    }
}

void MonitorAppearanceCoordinator::note_surface_v2_transferred(uint32_t monitorKey, const SurfaceKey& key) noexcept {
    const uint32_t targetKey = resolve_target_key(monitorKey);
    if (targetKey == 0 || !is_valid_surface_key(key)) {
        return;
    }
    auto it = entries_.find(targetKey);
    if (it == entries_.end()) {
        return;
    }
    it->second.surfaceTransferred = true;
    it->second.hasTransferredSurfaceKey = true;
    it->second.transferredSurfaceKey = key;
    if (it->second.hasRequestedAppearance) {
        it->second.requestedAppearance.flags |= kAppearanceSurfaceReady;
    }
}

bool MonitorAppearanceCoordinator::transferred_surface_key(uint32_t monitorKey, SurfaceKey& outKey) const noexcept {
    const uint32_t targetKey = resolve_target_key(monitorKey);
    if (targetKey == 0) {
        return false;
    }
    auto it = entries_.find(targetKey);
    if (it == entries_.end() || !it->second.hasTransferredSurfaceKey) {
        return false;
    }
    outKey = it->second.transferredSurfaceKey;
    return true;
}

void MonitorAppearanceCoordinator::note_presented_surface_forwarded(
    uint32_t monitorKey,
    const RoundlyPresentedSurfacePayload& presented) noexcept {
    if (monitorKey == 0 || !is_valid_presented_surface_payload(presented)) {
        return;
    }
    auto it = entries_.find(monitorKey);
    if (it == entries_.end()) {
        return;
    }
    it->second.hasForwardedPresented = true;
    it->second.forwardedPresented = presented;
}

bool MonitorAppearanceCoordinator::forwarded_presented_surface(
    uint32_t monitorKey,
    RoundlyPresentedSurfacePayload& outPresented) const noexcept {
    if (monitorKey == 0) {
        return false;
    }
    auto it = entries_.find(monitorKey);
    if (it == entries_.end() || !it->second.hasForwardedPresented) {
        return false;
    }
    outPresented = it->second.forwardedPresented;
    return true;
}

uint64_t MonitorAppearanceCoordinator::analysis_worker_epoch(uint32_t monitorKey) const noexcept {
    const uint32_t targetKey = resolve_target_key(monitorKey);
    if (targetKey == 0) {
        return 0u;
    }
    auto it = entries_.find(targetKey);
    if (it == entries_.end() || !it->second.hasAnalysis) {
        return 0u;
    }
    return it->second.analysis.workerEpoch;
}

bool MonitorAppearanceCoordinator::latch_t1_fallback(uint32_t monitorKey) noexcept {
    const uint32_t targetKey = resolve_target_key(monitorKey);
    if (targetKey == 0) {
        return false;
    }
    auto it = entries_.find(targetKey);
    if (it == entries_.end() || it->second.t1FallbackLatched) {
        return false;
    }
    MonitorAppearanceEntry& entry = it->second;
    entry.t1FallbackLatched = true;
    entry.surfaceTransferred = false;
    entry.hasTransferredSurfaceKey = false;
    entry.transferredSurfaceKey = SurfaceKey{};
    entry.hasForwardedPresented = false;
    entry.forwardedPresented = RoundlyPresentedSurfacePayload{};
    if (entry.hasRequestedAppearance) {
        entry.requestedAppearance.effectiveTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
        entry.requestedAppearance.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::SurfaceUnavailable);
        entry.requestedAppearance.flags &= ~kAppearanceSurfaceReady;
        entry.requestedAppearance.phase = static_cast<uint32_t>(AppearancePhase::ApplyTap);
    }
    return true;
}

void MonitorAppearanceCoordinator::clear_t1_fallback(uint32_t monitorKey) noexcept {
    auto it = entries_.find(monitorKey);
    if (it != entries_.end()) {
        it->second.t1FallbackLatched = false;
    }
}

void MonitorAppearanceCoordinator::clear_all_t1_fallbacks() noexcept {
    for (auto& [key, entry] : entries_) {
        (void)key;
        entry.t1FallbackLatched = false;
    }
}

bool MonitorAppearanceCoordinator::t1_fallback_latched(uint32_t monitorKey) const noexcept {
    const uint32_t targetKey = resolve_target_key(monitorKey);
    if (targetKey == 0) {
        return false;
    }
    auto it = entries_.find(targetKey);
    return it != entries_.end() && it->second.t1FallbackLatched;
}

bool MonitorAppearanceCoordinator::all_tracked_monitors_t1_latched() const noexcept {
    if (entries_.empty()) {
        return false;
    }
    for (const auto& [key, entry] : entries_) {
        (void)key;
        if (!entry.t1FallbackLatched) {
            return false;
        }
    }
    return true;
}

void MonitorAppearanceCoordinator::record_device_lost_fallback() noexcept {
    for (auto& [key, entry] : entries_) {
        (void)key;
        entry.surfaceTransferred = false;
        entry.hasTransferredSurfaceKey = false;
        entry.transferredSurfaceKey = SurfaceKey{};
        entry.hasForwardedPresented = false;
        entry.forwardedPresented = RoundlyPresentedSurfacePayload{};
        if (entry.hasRequestedAppearance) {
            entry.requestedAppearance.effectiveTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
            entry.requestedAppearance.fallbackReason =
                static_cast<uint32_t>(AppearanceFallbackReason::DeviceLost);
            entry.requestedAppearance.flags &= ~kAppearanceSurfaceReady;
            entry.requestedAppearance.phase = static_cast<uint32_t>(AppearancePhase::ApplyTap);
        }
    }
}

void MonitorAppearanceCoordinator::remove_monitor(uint32_t monitorKey) noexcept {
    if (monitorKey == 0) {
        return;
    }
    entries_.erase(monitorKey);
    if (primaryMonitorKey_ == monitorKey) {
        primaryMonitorKey_ = 0;
    }
}

bool MonitorAppearanceCoordinator::record_wallpaper_analysis(
    const RoundlyWallpaperAnalysisPayload& payload,
    bool requestedAsPrimary) noexcept {
    if (!roundly::is_valid_wallpaper_analysis_payload(payload) || payload.monitorKey == 0) {
        return false;
    }
    if (!is_known_monitor_key(payload.monitorKey)) {
        return false;
    }
    auto existingIt = entries_.find(payload.monitorKey);
    if (existingIt == entries_.end() && entries_.size() >= kMaxMonitoredKeys) {
        return false;
    }
    auto& entry = (existingIt != entries_.end()) ? existingIt->second : entries_[payload.monitorKey];
    bool epochChanged = false;
    if (entry.hasAnalysis) {
        if (payload.workerEpoch < entry.analysis.workerEpoch) {
            return false;
        }
        if (payload.workerEpoch > entry.analysis.workerEpoch) {
            epochChanged = true;
        } else if (payload.generation < entry.analysis.generation) {
            return false;
        }
    }
    entry.monitorKey = payload.monitorKey;
    entry.analysis = payload;
    entry.hasAnalysis = true;
    if (epochChanged || payload.generation >= entry.expectedMinGeneration) {
        entry.analysisDirty = false;
        entry.expectedMinGeneration = 0;
    }
    if (requestedAsPrimary) {
        primaryMonitorKey_ = payload.monitorKey;
    }
    return true;
}

void MonitorAppearanceCoordinator::mark_analysis_dirty(
    uint32_t monitorKey,
    uint64_t minGeneration) noexcept {
    if (monitorKey == 0) {
        for (auto& [key, entry] : entries_) {
            entry.analysisDirty = true;
            if (minGeneration > entry.expectedMinGeneration) {
                entry.expectedMinGeneration = minGeneration;
            }
        }
        return;
    }
    if (!is_known_monitor_key(monitorKey)) {
        return;
    }
    auto it = entries_.find(monitorKey);
    if (it == entries_.end() && entries_.size() >= kMaxMonitoredKeys) {
        return;
    }
    auto& entry = (it != entries_.end()) ? it->second : entries_[monitorKey];
    entry.monitorKey = monitorKey;
    entry.analysisDirty = true;
    if (minGeneration > entry.expectedMinGeneration) {
        entry.expectedMinGeneration = minGeneration;
    }
}

bool MonitorAppearanceCoordinator::needs_analysis_sync(uint32_t monitorKey) const noexcept {
    const uint32_t targetKey = resolve_target_key(monitorKey);
    if (targetKey == 0) {
        return true;
    }
    auto it = entries_.find(targetKey);
    if (it == entries_.end() || !it->second.hasAnalysis) {
        return true;
    }
    return it->second.analysisDirty;
}

bool MonitorAppearanceCoordinator::has_analysis(uint32_t monitorKey) const noexcept {
    const uint32_t targetKey = resolve_target_key(monitorKey);
    if (targetKey == 0) {
        return false;
    }
    auto it = entries_.find(targetKey);
    return it != entries_.end() && it->second.hasAnalysis;
}

std::vector<uint32_t> MonitorAppearanceCoordinator::analyzed_monitor_keys() const {
    std::vector<uint32_t> keys;
    keys.reserve(entries_.size());
    for (const auto& [key, entry] : entries_) {
        if (entry.hasAnalysis) {
            keys.push_back(key);
        }
    }
    return keys;
}

std::vector<uint32_t> MonitorAppearanceCoordinator::tracked_monitor_keys() const {
    std::vector<uint32_t> keys;
    keys.reserve(entries_.size() + knownMonitorKeys_.size());
    for (const auto& [key, entry] : entries_) {
        (void)entry;
        if (key != 0) keys.push_back(key);
    }
    for (uint32_t key : knownMonitorKeys_) {
        if (key != 0 && entries_.find(key) == entries_.end()) {
            keys.push_back(key);
        }
    }
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    return keys;
}

std::vector<uint32_t> MonitorAppearanceCoordinator::analysis_sync_targets(uint32_t monitorKey) const {
    if (monitorKey != 0) {
        return { monitorKey };
    }
    return tracked_monitor_keys();
}

MonitorRoutingDecision MonitorAppearanceCoordinator::evaluate_monitor(
    uint32_t monitorKey,
    const RoundlyConfigSnapshot& cfg,
    const StateSignals& signals,
    bool globalEnabled) noexcept {
    MonitorRoutingDecision decision{};
    const uint32_t targetKey = resolve_target_key(monitorKey);
    if (targetKey == 0) {
        return decision;
    }
    auto it = entries_.find(targetKey);
    if (it == entries_.end() || !it->second.hasAnalysis) {
        return decision;
    }

    MonitorAppearanceEntry& entry = it->second;
    const bool monFullscreen = signals.is_monitor_fullscreen(entry.monitorKey);
    const bool liveWallpaper =
        ((entry.analysis.flags & kAnalysisLive) != 0u) ||
        signals.is_monitor_live_wallpaper(entry.monitorKey);
    StateSignals monSignals = signals;
    monSignals.fullscreenApp = monFullscreen;
    monSignals.liveWallpaperDetected = liveWallpaper;

    const EffectiveConfig eff = resolve_effective_config(cfg, monSignals);
    const bool effectiveEffectsEnabled = eff.enabled && globalEnabled;

    TierRoutingOutcome tierOutcome = route_material_tier(
        eff.material,
        entry.analysis,
        monSignals,
        effectiveEffectsEnabled,
        liveWallpaper,
        sessionMicaBrushUnavailable_);
    if (entry.t1FallbackLatched && !monFullscreen) {
        // R14-W2: honest T1 fallback latched by the SurfaceTruthWatchdog after repeated
        // recovery failures; remains visible in appearance/status until cleared by a
        // config change, explorer reattach, or power resume.
        tierOutcome.effectiveTier = RenderTier::T1_CompositionLive;
        tierOutcome.fallbackReason = AppearanceFallbackReason::SurfaceUnavailable;
        tierOutcome.needsRenderPrep = false;
        tierOutcome.tryNativeMica = false;
    }

    const roundly::DecodedMaterialCode codeDec = roundly::decode_material_code(cfg.activePresetIndex);
    const MaterialKind effKind = static_cast<MaterialKind>(eff.material.material);
    const MaterialId effMatId = roundly::material_id_from_kind(effKind);
    const uint32_t refVariant = (effMatId == codeDec.materialId)
        ? codeDec.variant
        : roundly::kVariantDefault;
    const GlassMaterialParams factoryRef = roundly::make_material(effMatId, refVariant);
    const bool customOverride =
        (codeDec.variant == roundly::kVariantCustom) ||
        (effKind != MaterialKind::Clear && material_tint_differs(eff.material, factoryRef));

    roundly::AppearanceContext ctx{};
    ctx.systemLight = monSignals.systemUsesLightTheme;
    ctx.adaptiveWallpaperColor = codeDec.adaptiveWallpaperColor;
    ctx.highContrast = monSignals.highContrast;
    ctx.transparencyEnabled = monSignals.transparencyEnabled;
    ctx.batterySaver = monSignals.batterySaver;
    ctx.liveWallpaper = liveWallpaper;
    ctx.configRevision = cfg.revision;
    ctx.activeState = static_cast<uint32_t>(eff.state);
    ctx.effectiveTier = static_cast<uint32_t>(tierOutcome.effectiveTier);
    ctx.fallbackReason = static_cast<uint32_t>(tierOutcome.fallbackReason);
    ctx.customOverride = customOverride;
    ctx.effectsDisabled = !effectiveEffectsEnabled;
    ctx.nativeMica = tierOutcome.tryNativeMica;
    ctx.surfaceReady = tierOutcome.needsRenderPrep && entry.surfaceTransferred;

    const roundly::WallpaperAnalysis analysisView = roundly::analysis_from_payload(entry.analysis);
    const roundly::ResolvedMaterialAppearance resolved =
        roundly::resolve_material_appearance(eff.material, analysisView, ctx);

    RoundlyMonitorAppearancePayload payload{};
    payload.version = roundly::kAppearancePayloadVersion;
    payload.sizeBytes = sizeof(RoundlyMonitorAppearancePayload);
    payload.daemonEpoch = daemonEpoch_;
    payload.serial = ++nextSerial_;
    payload.configRevision = cfg.revision;
    payload.activeState = static_cast<uint32_t>(eff.state);
    payload.effectiveTier = static_cast<uint32_t>(tierOutcome.effectiveTier);
    payload.flags = resolved.flags;
    payload.fallbackReason = static_cast<uint32_t>(tierOutcome.fallbackReason);
    payload.phase = static_cast<uint32_t>(
        tierOutcome.needsRenderPrep ? AppearancePhase::PrepareRender : AppearancePhase::ApplyTap);
    payload.analysis = entry.analysis;
    payload.material = eff.material;
    payload.tintR = resolved.tint.r;
    payload.tintG = resolved.tint.g;
    payload.tintB = resolved.tint.b;
    payload.tintOpacity = resolved.tintOpacity;
    payload.luminosityOpacity = resolved.luminosityOpacity;
    payload.noiseOpacity = resolved.noiseOpacity;
    payload.strokeR = resolved.stroke.r;
    payload.strokeG = resolved.stroke.g;
    payload.strokeB = resolved.stroke.b;
    payload.strokeOpacity = resolved.strokeOpacity;
    payload.minBackgroundY = resolved.minBackgroundY;
    payload.maxBackgroundY = resolved.maxBackgroundY;

    entry.requestedAppearance = payload;
    entry.hasRequestedAppearance = true;

    decision.valid = true;
    decision.needsRenderPrep = tierOutcome.needsRenderPrep;
    decision.needSurfaceTransfer = tierOutcome.needsRenderPrep && !entry.surfaceTransferred;
    decision.monitorKey = entry.monitorKey;
    decision.widthPx = entry.widthPx;
    decision.heightPx = entry.heightPx;
    decision.payload = payload;
    return decision;
}

AppliedAppearanceAction MonitorAppearanceCoordinator::on_tap_applied(
    const RoundlyMonitorAppearancePayload& applied) noexcept {
    AppliedAppearanceAction action{};
    if (!roundly::is_valid_monitor_appearance_payload(applied)) {
        return action;
    }
    if (applied.phase != static_cast<uint32_t>(AppearancePhase::Applied)) {
        return action;
    }
    if (applied.daemonEpoch != daemonEpoch_) {
        return action;
    }

    auto it = entries_.find(applied.analysis.monitorKey);
    if (it == entries_.end()) {
        return action;
    }

    MonitorAppearanceEntry& entry = it->second;
    if (entry.hasAppliedAppearance && applied.serial < entry.appliedAppearance.serial) {
        return action;
    }

    entry.appliedAppearance = applied;
    entry.hasAppliedAppearance = true;
    action.accepted = true;
    action.monitorKey = entry.monitorKey;

    const bool matchesLatestRequest =
        entry.hasRequestedAppearance && (applied.serial >= entry.requestedAppearance.serial);
    const MaterialKind kind = static_cast<MaterialKind>(applied.material.material);
    const bool isMicaFamily =
        (kind == MaterialKind::MicaEmulated || kind == MaterialKind::MicaAltEmulated);

    if (matchesLatestRequest &&
        isMicaFamily &&
        applied.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::WallpaperBrushUnavailable) &&
        !sessionMicaBrushUnavailable_) {
        sessionMicaBrushUnavailable_ = true;
        action.rerouteMonitorToT2 = true;
    }

    const bool requestedT2 =
        entry.hasRequestedAppearance &&
        (entry.requestedAppearance.effectiveTier == static_cast<uint32_t>(RenderTier::T2_BakedExact) ||
         entry.requestedAppearance.effectiveTier == static_cast<uint32_t>(RenderTier::T3_LiveExact));
    if (matchesLatestRequest &&
        requestedT2 &&
        applied.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::SurfaceUnavailable)) {
        entry.surfaceTransferred = false;
        if (entry.hasRequestedAppearance) {
            entry.requestedAppearance.flags &= ~kAppearanceSurfaceReady;
        }
        if (!entry.surfaceRetryUsedForRevision || entry.lastSurfaceRetryRevision != applied.configRevision) {
            entry.lastSurfaceRetryRevision = applied.configRevision;
            entry.surfaceRetryUsedForRevision = true;
            action.retrySurfaceTransfer = true;
        }
    }
    return action;
}

bool MonitorAppearanceCoordinator::query_monitor_appearance(
    uint32_t requestedMonitorKey,
    uint32_t osPrimaryMonitorKey,
    RoundlyMonitorAppearancePayload& outAppearance,
    std::string& outError) const {
    outError.clear();
    if (entries_.empty()) {
        outError = "MONITOR_NOT_FOUND";
        return false;
    }

    const MonitorAppearanceEntry* target = nullptr;
    if (requestedMonitorKey == 0) {
        if (primaryMonitorKey_ != 0) {
            if (auto it = entries_.find(primaryMonitorKey_); it != entries_.end()) {
                target = &it->second;
            }
        }
        if (!target && osPrimaryMonitorKey != 0) {
            if (auto it = entries_.find(osPrimaryMonitorKey); it != entries_.end()) {
                target = &it->second;
            }
        }
        if (!target && entries_.size() == 1) {
            target = &entries_.begin()->second;
        }
    } else {
        if (auto it = entries_.find(requestedMonitorKey); it != entries_.end()) {
            target = &it->second;
        }
    }

    if (!target) {
        outError = "MONITOR_NOT_FOUND";
        return false;
    }
    if (!target->hasAnalysis || (!target->hasRequestedAppearance && !target->hasAppliedAppearance)) {
        outError = "ANALYSIS_PENDING";
        return false;
    }

    if (target->hasAppliedAppearance &&
        (!target->hasRequestedAppearance || target->appliedAppearance.serial >= target->requestedAppearance.serial)) {
        outAppearance = target->appliedAppearance;
    } else {
        outAppearance = target->requestedAppearance;
    }
    return true;
}

uint32_t MonitorAppearanceCoordinator::resolve_target_key(uint32_t monitorKey) const noexcept {
    if (monitorKey != 0) {
        return monitorKey;
    }
    if (primaryMonitorKey_ != 0) {
        return primaryMonitorKey_;
    }
    const uint32_t osPrimary = query_primary_monitor_key();
    if (osPrimary != 0 && entries_.find(osPrimary) != entries_.end()) {
        return osPrimary;
    }
    if (entries_.size() == 1) {
        return entries_.begin()->second.monitorKey;
    }
    return 0;
}

bool MonitorAnalysisRetryTracker::schedule_retry(
    uint32_t monitorKey,
    uint64_t resetEpoch,
    uint32_t nextAttemptIndex,
    std::chrono::steady_clock::time_point now) noexcept {
    purge_stale_epochs(resetEpoch);
    if (nextAttemptIndex == 0u || nextAttemptIndex > maxRetries_) {
        pending_.erase(monitorKey);
        return false;
    }
    if (pending_.find(monitorKey) != pending_.end()) {
        return true;
    }
    PendingAnalysisRetry entry{};
    entry.monitorKey = monitorKey;
    entry.resetEpoch = resetEpoch;
    entry.nextAttemptIndex = nextAttemptIndex;
    entry.nextAttemptAt = now + interval_;
    pending_.emplace(monitorKey, entry);
    return true;
}

bool MonitorAnalysisRetryTracker::has_pending(uint32_t monitorKey, uint64_t currentEpoch) const noexcept {
    auto it = pending_.find(monitorKey);
    return it != pending_.end() && it->second.resetEpoch == currentEpoch;
}

void MonitorAnalysisRetryTracker::cancel_for_monitor(
    uint32_t monitorKey,
    bool alsoCancelPrimaryWildcard) noexcept {
    pending_.erase(monitorKey);
    if (alsoCancelPrimaryWildcard && monitorKey != 0u) {
        pending_.erase(0u);
    }
}

void MonitorAnalysisRetryTracker::cancel_all() noexcept {
    pending_.clear();
}

void MonitorAnalysisRetryTracker::purge_stale_epochs(uint64_t currentEpoch) noexcept {
    for (auto it = pending_.begin(); it != pending_.end(); ) {
        if (it->second.resetEpoch != currentEpoch) {
            it = pending_.erase(it);
        } else {
            ++it;
        }
    }
}

std::optional<std::chrono::steady_clock::time_point> MonitorAnalysisRetryTracker::next_due_time(
    uint64_t currentEpoch) noexcept {
    purge_stale_epochs(currentEpoch);
    if (pending_.empty()) {
        return std::nullopt;
    }
    auto earliest = pending_.begin()->second.nextAttemptAt;
    for (const auto& [key, entry] : pending_) {
        if (entry.nextAttemptAt < earliest) {
            earliest = entry.nextAttemptAt;
        }
    }
    return earliest;
}

std::vector<std::pair<uint32_t, uint32_t>> MonitorAnalysisRetryTracker::pop_due(
    uint64_t currentEpoch,
    std::chrono::steady_clock::time_point now) {
    purge_stale_epochs(currentEpoch);
    std::vector<std::pair<uint32_t, uint32_t>> due;
    for (auto it = pending_.begin(); it != pending_.end(); ) {
        if (it->second.nextAttemptAt <= now) {
            due.emplace_back(it->second.monitorKey, it->second.nextAttemptIndex);
            it = pending_.erase(it);
        } else {
            ++it;
        }
    }
    return due;
}

// ============================================================================
// R14-W2: MonitorSceneCache (full-scene per-monitor cache & replay source)
// ============================================================================

MonitorSceneCache::Record& MonitorSceneCache::record_for(uint32_t monitorKey) noexcept {
    auto it = records_.find(monitorKey);
    if (it != records_.end()) {
        return it->second;
    }
    if (records_.size() >= kMaxMonitors) {
        // Bounded: evict an arbitrary existing record rather than growing without limit.
        records_.erase(records_.begin());
    }
    return records_[monitorKey];
}

void MonitorSceneCache::note_layout_frame(const RoundlyLayoutFrame& frame) noexcept {
    Record& rec = record_for(frame.monitorIndex);
    rec.hasLayout = true;
    rec.layout = frame;
}

void MonitorSceneCache::note_config(const RoundlyConfigSnapshot& cfg) noexcept {
    hasConfig_ = true;
    config_ = cfg;
}

void MonitorSceneCache::note_appearance(
    uint32_t monitorKey,
    const RoundlyMonitorAppearancePayload& appearance) noexcept {
    if (monitorKey == 0u) {
        return;
    }
    Record& rec = record_for(monitorKey);
    rec.hasAppearance = true;
    rec.appearance = appearance;
}

void MonitorSceneCache::note_transferred_key(uint32_t monitorKey, const SurfaceKey& key) noexcept {
    if (monitorKey == 0u || !is_valid_surface_key(key)) {
        return;
    }
    Record& rec = record_for(monitorKey);
    rec.hasTransferredKey = true;
    rec.transferredKey = key;
}

void MonitorSceneCache::note_presented(
    uint32_t monitorKey,
    const RoundlyPresentedSurfacePayload& presented) noexcept {
    if (monitorKey == 0u || !is_valid_presented_surface_payload(presented)) {
        return;
    }
    Record& rec = record_for(monitorKey);
    rec.hasPresented = true;
    rec.presented = presented;
}

bool MonitorSceneCache::layout_frame(uint32_t monitorKey, RoundlyLayoutFrame& outFrame) const noexcept {
    auto it = records_.find(monitorKey);
    if (it == records_.end() || !it->second.hasLayout) {
        return false;
    }
    outFrame = it->second.layout;
    return true;
}

bool MonitorSceneCache::config(RoundlyConfigSnapshot& outCfg) const noexcept {
    if (!hasConfig_) {
        return false;
    }
    outCfg = config_;
    return true;
}

bool MonitorSceneCache::appearance(
    uint32_t monitorKey,
    RoundlyMonitorAppearancePayload& outAppearance) const noexcept {
    auto it = records_.find(monitorKey);
    if (it == records_.end() || !it->second.hasAppearance) {
        return false;
    }
    outAppearance = it->second.appearance;
    return true;
}

bool MonitorSceneCache::transferred_key(uint32_t monitorKey, SurfaceKey& outKey) const noexcept {
    auto it = records_.find(monitorKey);
    if (it == records_.end() || !it->second.hasTransferredKey) {
        return false;
    }
    outKey = it->second.transferredKey;
    return true;
}

bool MonitorSceneCache::presented(
    uint32_t monitorKey,
    RoundlyPresentedSurfacePayload& outPresented) const noexcept {
    auto it = records_.find(monitorKey);
    if (it == records_.end() || !it->second.hasPresented) {
        return false;
    }
    outPresented = it->second.presented;
    return true;
}

std::vector<uint32_t> MonitorSceneCache::monitors_with_layout() const {
    std::vector<uint32_t> keys;
    keys.reserve(records_.size());
    for (const auto& [key, rec] : records_) {
        if (rec.hasLayout) {
            keys.push_back(key);
        }
    }
    std::sort(keys.begin(), keys.end());
    return keys;
}

void MonitorSceneCache::remove_monitor(uint32_t monitorKey) noexcept {
    records_.erase(monitorKey);
}

void MonitorSceneCache::prune_to_known_monitors(const std::vector<uint32_t>& activeKeys) noexcept {
    if (activeKeys.empty()) {
        return;
    }
    for (auto it = records_.begin(); it != records_.end();) {
        if (it->first != 0u &&
            std::find(activeKeys.begin(), activeKeys.end(), it->first) == activeKeys.end()) {
            it = records_.erase(it);
        } else {
            ++it;
        }
    }
}

void MonitorSceneCache::clear() noexcept {
    records_.clear();
    hasConfig_ = false;
    config_ = RoundlyConfigSnapshot{};
}

// ============================================================================
// R14-W2: SurfaceTruthWatchdog (250 ms truth watchdog, bounded backoff, recovery)
// ============================================================================

bool SurfaceTruthWatchdog::tier_desires_exact(uint32_t tier) noexcept {
    return tier == static_cast<uint32_t>(RenderTier::T2_BakedExact) ||
           tier == static_cast<uint32_t>(RenderTier::T3_LiveExact);
}

bool SurfaceTruthWatchdog::monitor_converged(const MonitorTruth& st) const noexcept {
    if (!st.desiring || st.t1Latched) {
        return true;
    }
    return st.hasTapApplied && st.tapSurfaceReady && st.actualTier == st.desiredTier;
}

void SurfaceTruthWatchdog::reset() noexcept {
    monitors_.clear();
}

void SurfaceTruthWatchdog::set_paused(bool paused, uint64_t nowMs) noexcept {
    if (paused == paused_) {
        return;
    }
    if (paused) {
        paused_ = true;
        pausedAtMs_ = nowMs;
        return;
    }
    const uint64_t pausedDelta = (nowMs >= pausedAtMs_) ? (nowMs - pausedAtMs_) : 0ull;
    for (auto& [key, st] : monitors_) {
        (void)key;
        st.escalationAnchorMs += pausedDelta;
        st.backoffStartMs += pausedDelta;
        if (st.startupGraceUntilMs != 0ull) {
            st.startupGraceUntilMs += pausedDelta;
        }
    }
    paused_ = false;
    pausedAtMs_ = 0ull;
}

void SurfaceTruthWatchdog::note_worker_starting(uint32_t monitorKey, uint64_t nowMs) noexcept {
    auto applyGrace = [nowMs](MonitorTruth& st) noexcept {
        const uint64_t until = nowMs + kStartupGraceMs;
        if (until > st.startupGraceUntilMs) {
            st.startupGraceUntilMs = until;
        }
        if (nowMs > st.escalationAnchorMs) {
            st.escalationAnchorMs = nowMs;
        }
    };
    if (monitorKey == 0u) {
        for (auto& [key, st] : monitors_) {
            (void)key;
            applyGrace(st);
        }
        return;
    }
    auto it = monitors_.find(monitorKey);
    if (it != monitors_.end()) {
        applyGrace(it->second);
    }
}

void SurfaceTruthWatchdog::note_progress(uint32_t monitorKey, uint64_t progressToken, uint64_t nowMs) noexcept {
    if (monitorKey == 0u || progressToken == 0ull) {
        return;
    }
    auto it = monitors_.find(monitorKey);
    if (it == monitors_.end()) {
        return;
    }
    MonitorTruth& st = it->second;
    if (progressToken > st.lastProgressToken) {
        st.lastProgressToken = progressToken;
        if (nowMs > st.escalationAnchorMs) {
            st.escalationAnchorMs = nowMs;
        }
    }
}

void SurfaceTruthWatchdog::note_analysis_progress(
    uint32_t monitorKey,
    uint64_t analysisGeneration,
    uint64_t nowMs) noexcept {
    if (monitorKey == 0u || analysisGeneration == 0ull) {
        return;
    }
    auto it = monitors_.find(monitorKey);
    if (it == monitors_.end()) {
        return;
    }
    MonitorTruth& st = it->second;
    if (analysisGeneration > st.lastAnalysisGeneration) {
        st.lastAnalysisGeneration = analysisGeneration;
        if (nowMs > st.escalationAnchorMs) {
            st.escalationAnchorMs = nowMs;
        }
    }
}

void SurfaceTruthWatchdog::note_present_progress(
    uint32_t monitorKey,
    uint64_t surfaceGeneration,
    uint64_t presentCount,
    uint64_t nowMs) noexcept {
    if (monitorKey == 0u || (surfaceGeneration == 0ull && presentCount == 0ull)) {
        return;
    }
    auto it = monitors_.find(monitorKey);
    if (it == monitors_.end()) {
        return;
    }
    MonitorTruth& st = it->second;
    bool progressed = false;
    if (surfaceGeneration > st.lastPresentSurfaceGen) {
        st.lastPresentSurfaceGen = surfaceGeneration;
        st.lastPresentCount = presentCount;
        progressed = true;
    } else if (surfaceGeneration == st.lastPresentSurfaceGen && presentCount > st.lastPresentCount) {
        st.lastPresentCount = presentCount;
        progressed = true;
    }
    if (progressed && nowMs > st.escalationAnchorMs) {
        st.escalationAnchorMs = nowMs;
    }
}

void SurfaceTruthWatchdog::clear_t1_fallback(uint32_t monitorKey) noexcept {
    auto it = monitors_.find(monitorKey);
    if (it != monitors_.end()) {
        it->second.t1Latched = false;
    }
}

void SurfaceTruthWatchdog::clear_all_t1_fallbacks() noexcept {
    for (auto& [key, st] : monitors_) {
        (void)key;
        st.t1Latched = false;
    }
}

void SurfaceTruthWatchdog::prune_to_known_monitors(const std::vector<uint32_t>& activeKeys) noexcept {
    if (activeKeys.empty()) {
        return;
    }
    for (auto it = monitors_.begin(); it != monitors_.end();) {
        if (std::find(activeKeys.begin(), activeKeys.end(), it->first) == activeKeys.end()) {
            it = monitors_.erase(it);
        } else {
            ++it;
        }
    }
}

void SurfaceTruthWatchdog::note_desired_tier(uint32_t monitorKey, uint32_t desiredTier, uint64_t nowMs) noexcept {
    if (monitorKey == 0u) {
        return;
    }
    auto it = monitors_.find(monitorKey);
    if (!tier_desires_exact(desiredTier)) {
        // No longer desiring T2/T3 (disabled / SafeMode / T0 / T1 / latched fallback).
        if (it != monitors_.end()) {
            it->second.desiring = false;
            it->second.desiredTier = 0u;
            it->second.hasTapApplied = false;
            it->second.tapSurfaceReady = false;
            it->second.actualTier = 0u;
        }
        return;
    }
    if (it == monitors_.end()) {
        MonitorTruth st{};
        st.desiring = true;
        st.desiredTier = desiredTier;
        st.escalationAnchorMs = nowMs;
        st.backoffStartMs = nowMs;
        monitors_.emplace(monitorKey, st);
        return;
    }
    MonitorTruth& st = it->second;
    if (!st.desiring || st.desiredTier != desiredTier || st.t1Latched) {
        // Fresh desire (or re-desire after a latched fallback was cleared): restart the
        // backoff schedule and the recovery-cycle budget for the new phase.
        st.desiring = true;
        st.desiredTier = desiredTier;
        st.t1Latched = false;
        st.hasTapApplied = false;
        st.tapSurfaceReady = false;
        st.actualTier = 0u;
        st.escalationAnchorMs = nowMs;
        st.backoffStartMs = nowMs;
        st.nextBackoffIndex = 0u;
        st.recoveryCycles = 0u;
    }
}

void SurfaceTruthWatchdog::note_tap_applied(
    uint32_t monitorKey,
    uint32_t effectiveTier,
    bool surfaceReady,
    uint64_t nowMs) noexcept {
    if (monitorKey == 0u) {
        return;
    }
    auto it = monitors_.find(monitorKey);
    if (it == monitors_.end()) {
        return;
    }
    MonitorTruth& st = it->second;
    const bool wasConverged = monitor_converged(st);
    st.hasTapApplied = true;
    st.actualTier = effectiveTier;
    st.tapSurfaceReady = surfaceReady;
    if (wasConverged && !monitor_converged(st)) {
        // New failure after a converged period: fresh backoff schedule and a fresh
        // recovery-cycle budget for the new unconverged phase.
        st.escalationAnchorMs = nowMs;
        st.backoffStartMs = nowMs;
        st.nextBackoffIndex = 0u;
        st.recoveryCycles = 0u;
    }
}

void SurfaceTruthWatchdog::note_t1_fallback_latched(uint32_t monitorKey) noexcept {
    auto it = monitors_.find(monitorKey);
    if (it != monitors_.end()) {
        it->second.t1Latched = true;
        it->second.desiring = false;
    }
}

void SurfaceTruthWatchdog::remove_monitor(uint32_t monitorKey) noexcept {
    monitors_.erase(monitorKey);
}

bool SurfaceTruthWatchdog::monitor_unconverged(uint32_t monitorKey) const noexcept {
    auto it = monitors_.find(monitorKey);
    if (it == monitors_.end()) {
        return false;
    }
    return !monitor_converged(it->second);
}

bool SurfaceTruthWatchdog::any_unconverged() const noexcept {
    if (paused_) {
        return false;
    }
    for (const auto& [key, st] : monitors_) {
        (void)key;
        if (!monitor_converged(st)) {
            return true;
        }
    }
    return false;
}

bool SurfaceTruthWatchdog::converged(uint32_t monitorKey) const noexcept {
    auto it = monitors_.find(monitorKey);
    if (it == monitors_.end()) {
        return false;
    }
    return monitor_converged(it->second);
}

uint32_t SurfaceTruthWatchdog::recovery_cycles(uint32_t monitorKey) const noexcept {
    auto it = monitors_.find(monitorKey);
    return (it == monitors_.end()) ? 0u : it->second.recoveryCycles;
}

uint32_t SurfaceTruthWatchdog::backoff_attempts(uint32_t monitorKey) const noexcept {
    auto it = monitors_.find(monitorKey);
    return (it == monitors_.end()) ? 0u : it->second.nextBackoffIndex;
}

bool SurfaceTruthWatchdog::t1_fallback_latched(uint32_t monitorKey) const noexcept {
    auto it = monitors_.find(monitorKey);
    return it != monitors_.end() && it->second.t1Latched;
}

std::vector<SurfaceTruthWatchdog::TickAction> SurfaceTruthWatchdog::tick(uint64_t nowMs) noexcept {
    std::vector<TickAction> actions;
    if (paused_) {
        return actions;
    }
    for (auto& [key, st] : monitors_) {
        if (monitor_converged(st)) {
            continue;
        }
        const bool inStartupGrace =
            st.startupGraceUntilMs != 0ull && nowMs < st.startupGraceUntilMs;
        const uint64_t sinceAnchor =
            (nowMs >= st.escalationAnchorMs) ? (nowMs - st.escalationAnchorMs) : 0ull;

        // > 1500 ms without TAP confirmation (measured from the desire start or the last
        // recovery cycle start): escalate to the next recovery cycle, or latch the honest
        // T1 fallback once all kMaxRecoveryCycles cycles have failed. Suppressed while
        // the worker is within its startup/prep grace window.
        if (!inStartupGrace && sinceAnchor > kRecoveryWindowMs) {
            TickAction action{};
            action.monitorKey = key;
            if (st.recoveryCycles < kMaxRecoveryCycles) {
                ++st.recoveryCycles;
                action.recoveryCycle = st.recoveryCycles;
                action.action = (st.recoveryCycles == 1u)
                    ? Action::RecoveryReplay
                    : ((st.recoveryCycles == 2u) ? Action::RecoveryRestart : Action::RecoveryFinal);
                st.escalationAnchorMs = nowMs;
            } else {
                action.action = Action::FallbackT1;
                action.recoveryCycle = st.recoveryCycles;
                st.t1Latched = true;
                st.desiring = false;
            }
            actions.push_back(action);
            continue;
        }

        // Bounded backoff attempts: cumulative inter-attempt delays 100, 250, 500, 1000,
        // 2000 ms anchored at the desire start (not reset by recovery cycles), so the
        // due times are 100, 350, 850, 1850, 3850 ms across the unconverged timeline.
        if (st.nextBackoffIndex < kBackoffStepCount) {
            uint64_t cumulative = 0ull;
            for (uint32_t i = 0u; i <= st.nextBackoffIndex; ++i) {
                cumulative += kBackoffStepsMs[i];
            }
            const uint64_t elapsed =
                (nowMs >= st.backoffStartMs) ? (nowMs - st.backoffStartMs) : 0ull;
            if (elapsed >= cumulative) {
                TickAction action{};
                action.action = Action::RetrySync;
                action.monitorKey = key;
                action.recoveryCycle = st.recoveryCycles;
                ++st.nextBackoffIndex;
                actions.push_back(action);
            }
        }
    }
    return actions;
}

} // namespace roundly::daemon

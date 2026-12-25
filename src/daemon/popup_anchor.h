#pragma once

#include "roundly_ipc.h"
#include "roundly_types.h"

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

namespace roundly::daemon {

enum class PopupKind : uint32_t {
    None = 0,
    StartMenu = 1,
    TaskbarPopup = 2
};

// Pure classification of shell popup windows that should be anchored to the
// compact dock islands. Process basename comparison is case-insensitive.
PopupKind classify_taskbar_popup_window(
    const std::wstring& className,
    const std::wstring& processBasename) noexcept;

struct MonitorDockSnapshot {
    uint32_t monitorKey = 0;
    TaskbarEdge edge = TaskbarEdge::Bottom;
    uint32_t dpi = 96;
    RECT rcMonitor{};
    RECT rcWork{};
    RECT taskbarRect{};
    RECT startIslandRect{};
    bool hasStartIsland = false;
    RECT appsIslandRect{};
    bool hasAppsIsland = false;
    RECT trayIslandRect{};
    bool hasTrayIsland = false;
    RECT dockUnionRect{};
    bool hasDockUnion = false;
    bool compactDockActive = false;
    POINT lastCursorScreenPt{};
    bool hasCursorPt = false;
};

// Translate taskbar-local RoundlyShapeRect coordinates into physical screen
// coordinates for all 4 taskbar edges (int64 intermediate math for negative
// multi-monitor virtual desktop coordinates).
MonitorDockSnapshot extract_monitor_dock_snapshot(
    const RoundlyLayoutFrame& frame,
    const RECT& monitorRect,
    const RECT& workArea,
    bool compactDockActive) noexcept;

// Choose the dock island rect that a popup should visually anchor to.
RECT select_popup_anchor_rect(const MonitorDockSnapshot& snap, bool isStartMenu, POINT cursorPt) noexcept;

// Compute the anchored popup top-left while preserving exact popup size and
// strictly clamping inside workArea.
RECT compute_anchored_popup_rect(
    const RECT& popupRect,
    const RECT& anchorRect,
    const RECT& workArea,
    TaskbarEdge edge,
    bool isStartMenu,
    POINT cursorPt) noexcept;

struct PopupAnchorDecision {
    bool shouldReposition = false;
    RECT targetRect{};
    int32_t deltaX = 0;
    int32_t deltaY = 0;
};

inline constexpr int32_t kPopupDeviationThresholdPx = 24;

PopupAnchorDecision evaluate_popup_reposition(
    const RECT& popupRect,
    const RECT& anchorRect,
    const RECT& workArea,
    TaskbarEdge edge,
    bool isStartMenu,
    POINT cursorPt,
    bool compactDockActive) noexcept;

// Thread-safe per-monitor cache of dock snapshots + event-driven repositioning.
// Zero timers: driven solely by WinEvent callbacks forwarded from the state monitor.
class CompactPopupAnchor {
public:
    void set_compact_dock_active(bool active) noexcept;
    bool compact_dock_active() const noexcept;

    void update_layout_frame(
        const RoundlyLayoutFrame& frame,
        const RECT& monitorRect,
        const RECT& workArea,
        bool compactDockActive);

    void clear();

    void handle_popup_win_event(DWORD event, HWND hwnd, LONG idObject, LONG idChild);

private:
    struct AppliedPopupEntry {
        RECT target{};
        ULONGLONG tickMs = 0;
    };

    std::atomic<bool> compactDockActive_{ false };
    mutable std::mutex mutex_;
    std::unordered_map<uint32_t, MonitorDockSnapshot> snapshots_;
    std::unordered_map<HWND, AppliedPopupEntry> recentApplied_;
};

} // namespace roundly::daemon

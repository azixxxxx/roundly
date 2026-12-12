#pragma once

#include "roundly_types.h"

#include <cstdint>

namespace roundly::tap {

enum class CompactDockFallbackReason : uint32_t {
    None = 0,
    Disabled = 1,
    AutoHide = 2,
    NativeOverflow = 3,
    WidgetsCollision = 4,
    InsufficientSpace = 5,
    HysteresisWaiting = 6,
    AmbiguousHwnd = 7,
    ForeignTransform = 8,
    UnsafeClip = 9,
    InvalidGeometry = 10
};

const char* compact_fallback_reason_name(CompactDockFallbackReason reason) noexcept;

struct CompactDockInput {
    float windowMainPx = 0.0f;          // L (windowWidth on Bottom/Top, windowHeight on Left/Right)
    float appsStartPx = 0.0f;           // Natural a0 (union of visible Start/Search/Apps slots)
    float appsEndPx = 0.0f;             // Natural a1
    bool hasApps = false;

    float trayStartPx = 0.0f;           // Natural t0 (SystemTrayFrame outer bounds incl. visible ShowDesktop)
    float trayEndPx = 0.0f;             // Natural t1
    bool hasTray = false;

    float gapPx = 0.0f;                 // islandGap * dpiScale
    float endMarginPx = 0.0f;           // outerMarginEnds * dpiScale
    float dpiScale = 1.0f;
    bool isRtl = false;                 // Horizontal RTL layout mirror

    float widgetsReservedSpanPx = 0.0f; // Reserved span for unmoved outer Widgets
    bool hasWidgets = false;
    float widgetsStartPx = 0.0f;        // Natural Widgets start on main axis
    float widgetsEndPx = 0.0f;          // Natural Widgets end on main axis

    bool autoHideActive = false;
    bool hasNativeOverflow = false;
    bool wasInFallback = false;
    uint32_t agreeingFramesSinceFallback = 0;

    // Islands mode: safe relative gap adjustment between Start/Search group and Apps group.
    // Facing edges are physical max of Start/Search and min of Apps in LTR (swapped in RTL).
    bool isIslandsMode = false;
    bool hasStartGroup = false;
    bool hasAppButtons = false;
    bool canShiftStartSafely = true;
    float startProtectedEndPx = 0.0f;
    float appsProtectedStartPx = 0.0f;

    // Linux Islands horizontal mode: optional safe relative split for Clock island.
    bool allowClockSplit = false;
    bool hasClockGroup = false;
    bool canShiftClockSafely = false;
    float trayGroupProtectedEndPx = 0.0f;
    float clockProtectedStartPx = 0.0f;
};

struct CompactDockSolution {
    bool active = false;
    bool inFallback = false;
    CompactDockFallbackReason fallbackReason = CompactDockFallbackReason::None;
    bool startShiftBlocked = false;

    float freePx = 0.0f;
    float weight = 0.0f;
    float rawAppsOffsetPx = 0.0f;
    float rawTrayOffsetPx = 0.0f;
    float rawStartRelOffsetPx = 0.0f;
    float rawClockRelOffsetPx = 0.0f;

    int32_t appliedAppsOffsetPx = 0;
    int32_t appliedTrayOffsetPx = 0;
    int32_t appliedStartRelOffsetPx = 0;
    int32_t appliedClockRelOffsetPx = 0;

    float effectiveGroupStartPx = 0.0f;
    float effectiveGroupSpanPx = 0.0f;
    uint32_t nextAgreeingFramesSinceFallback = 0;
};

// Pure geometry solver for Compact Dock centering, smoothstep expansion, RTL mirroring,
// fallback hysteresis, and Islands relative group spacing (zero WinRT/UI dependencies).
class CompactDockSolver {
public:
    static CompactDockSolution solve(const CompactDockInput& input) noexcept;
};

} // namespace roundly::tap

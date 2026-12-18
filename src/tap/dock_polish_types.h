#pragma once

#include "roundly_types.h"

#include <cstdint>
#include <vector>

namespace roundly::tap {

// E flow (v1.2/dock-polish): isolated, off-by-default test-stand experiment.
// Produces numeric proposals for visual properties only. It never touches
// XAML/Composition objects, hit-testing, focus, system windows, config or storage.
inline constexpr uint32_t kDockPolishDefaultStaggerMs    = 20u;
inline constexpr uint32_t kDockPolishMinStaggerMs        = 18u;
inline constexpr uint32_t kDockPolishMaxStaggerMs        = 24u;
inline constexpr uint32_t kDockPolishMaxTotalStaggerMs   = 72u;
inline constexpr float    kDockPolishNormalMaxScale      = 1.06f;
inline constexpr float    kDockPolishEnhancedMaxScale    = 1.08f;
inline constexpr float    kDockPolishMaxNeighborShiftDip = 2.0f;
inline constexpr float    kDockPolishMinBounceDip        = 2.0f;
inline constexpr float    kDockPolishMaxBounceDip        = 3.0f;
inline constexpr uint32_t kDockPolishMinBounceMs         = 220u;
inline constexpr uint32_t kDockPolishMaxBounceMs         = 280u;
inline constexpr float    kDockPolishHoverRadiusSteps    = 2.0f;
inline constexpr uint64_t kDockPolishNoToken             = 0ull;

enum class DockPolishRole : uint32_t {
    AppButton = 0,
    Start = 1,
    Search = 2,
    TaskbarFrame = 3,
    Clock = 4,
    SystemTray = 5,
    RunningIndicator = 6,
    Badge = 7,
    Other = 8
};

enum class DockPolishSuppress : uint32_t {
    None = 0,
    SystemMotionOff = 1u << 0,      // Reduced Motion / SPI_GETCLIENTAREAANIMATION off
    HighContrast = 1u << 1,
    BatterySaver = 1u << 2,
    FullscreenOcclusion = 1u << 3,
    Drag = 1u << 4,
    Overflow = 1u << 5,
    TightSpace = 1u << 6,
    Touch = 1u << 7,
    KeyboardNav = 1u << 8,
    ForeignTransform = 1u << 9,
    UnknownProfile = 1u << 10,
    PrimaryBinding = 1u << 11,
    Reorder = 1u << 12,
    DpiChanged = 1u << 13,
    WakeFromSleep = 1u << 14
};

constexpr DockPolishSuppress operator|(DockPolishSuppress a, DockPolishSuppress b) noexcept {
    return static_cast<DockPolishSuppress>(
        static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

constexpr DockPolishSuppress operator&(DockPolishSuppress a, DockPolishSuppress b) noexcept {
    return static_cast<DockPolishSuppress>(
        static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}

inline constexpr bool has_dock_polish_suppress(
    DockPolishSuppress flags,
    DockPolishSuppress bit) noexcept {
    return (static_cast<uint32_t>(flags) & static_cast<uint32_t>(bit)) != 0u;
}

enum class DockPolishLaunchKind : uint32_t {
    None = 0,
    PointerPressed = 1,       // insufficient evidence
    PinnedWindowRestore = 2,  // insufficient evidence
    RepeaterMutation = 3,     // insufficient evidence
    TouchPress = 4,           // insufficient evidence
    KeyboardInvoke = 5,       // insufficient evidence
    ConfirmedShellLaunch = 6  // only accepted launch evidence
};

struct DockPolishSettings {
    bool enabled = false;  // local test-stand switch, off by default
    bool enhanced = false; // separate opt-in: 1.08 instead of 1.06 max hover scale
    uint32_t staggerPerButtonMs = kDockPolishDefaultStaggerMs;
    float bounceAmplitudeDip = 2.5f;
    uint32_t bounceDurationMs = 250u;
};

struct DockPolishElement {
    uint64_t token = kDockPolishNoToken;
    DockPolishRole role = DockPolishRole::Other;
    float startDip = 0.0f; // physical main-axis bounds in DIP
    float endDip = 0.0f;
    bool identityVerified = false;
    bool foreignTransform = false;
    bool isNewButton = false;
    int32_t newButtonRank = 0; // 0-based reading-order rank among new buttons
};

struct DockPolishLaunch {
    DockPolishLaunchKind kind = DockPolishLaunchKind::None;
    uint64_t launchId = 0; // strictly increasing shell launch id
    uint64_t targetToken = kDockPolishNoToken;
    double elapsedMs = 0.0; // time since confirmed launch, for the bounce envelope
    bool allowBounce = false; // one-shot grant issued by DockPolishController
};

struct DockPolishInput {
    DockPolishSettings settings{};
    TaskbarEdge edge = TaskbarEdge::Bottom;
    bool isRtl = false;
    bool hasPanelBounds = false;
    float panelStartDip = 0.0f;
    float panelEndDip = 0.0f;
    float minGapDip = 0.0f;

    uint64_t targetToken = kDockPolishNoToken;
    std::vector<DockPolishElement> buttons; // any order; physical main-axis coords
    bool hoverActive = false;
    uint64_t hoveredToken = kDockPolishNoToken;
    float pitchDip = 0.0f; // center-to-center pitch in DIP

    DockPolishSuppress suppress = DockPolishSuppress::None;
    DockPolishLaunch launch{};
};

struct DockPolishOutput {
    // Contract fields; defaults are (1.0, 0.0, 0, 0.0).
    float scale = 1.0f;
    float offsetDip = 0.0f;
    uint32_t delayMs = 0u;
    float bounceDip = 0.0f;

    // Diagnostics (never consumed by the visual pipeline).
    float weight = 0.0f;
    bool hoverApplied = false;
    bool bounceActive = false;
    bool bounceStarted = false;
};

inline constexpr DockPolishOutput dock_polish_default_output() noexcept {
    return DockPolishOutput{};
}

} // namespace roundly::tap

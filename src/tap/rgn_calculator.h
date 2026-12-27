#pragma once

#include "roundly_chrome_fit.h"
#include "roundly_types.h"
#include "roundly_visual_constants.h"

#include <Windows.h>
#include <cstdint>
#include <utility>
#include <vector>

namespace roundly::tap {

inline constexpr uint32_t kShapeFlagIsland   = 1u << 0;
inline constexpr uint32_t kShapeFlagElement  = 1u << 1;
inline constexpr uint32_t kShapeFlagHovered  = 1u << 2;
inline constexpr uint32_t kShapeFlagActive   = 1u << 3;
inline constexpr uint32_t kShapeFlagOverflow = 1u << 4;
inline constexpr uint32_t kShapeFlagNoBleed  = roundly::kShapeFlagNoBleed;
inline constexpr uint32_t kShapeFlagTextCorridor = roundly::kShapeFlagTextCorridor;

enum class TaskbarElementKind : uint32_t {
    Widgets = 0,
    StartButton = 1,
    SearchOrSystem = 2,
    AppButton = 3,
    TrayArea = 4,
    NotificationArea = 5,
    TrayIcon = 6,
    InputIndicator = 7,
    Clock = 8,
    ShowDesktop = 9,
    TrayChevron = 10
};

struct Box {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    bool valid() const noexcept { return w > 0.5f && h > 0.5f; }
};

struct MeasuredElement {
    TaskbarElementKind kind = TaskbarElementKind::AppButton;
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    bool visible = true;
    bool hovered = false;
    bool active = false;
    Box chrome{};
    Box content{};
    bool isText = false;
    uint64_t handle = 0;
};

struct LayoutCalcInput {
    uint32_t monitorIndex = 0;
    TaskbarEdge edge = TaskbarEdge::Bottom;
    uint32_t dpi = 96;
    uint32_t widthPx = 0;
    uint32_t heightPx = 0;
    float cursorX = -1.0f;
    float cursorY = -1.0f;
    bool autoHideActive = false;
    float shadowExpandPx = 4.0f;
    LayoutGeometryParams layout{};
    std::vector<MeasuredElement> elements;
};

struct RgnResult {
    bool useCustomRgn = false;
    HRGN hrgn = nullptr;
    std::vector<RECT> rgnRects;

    RgnResult() = default;
    ~RgnResult() { reset(); }

    RgnResult(const RgnResult&) = delete;
    RgnResult& operator=(const RgnResult&) = delete;

    RgnResult(RgnResult&& other) noexcept
        : useCustomRgn(other.useCustomRgn)
        , hrgn(other.hrgn)
        , rgnRects(std::move(other.rgnRects)) {
        other.useCustomRgn = false;
        other.hrgn = nullptr;
    }

    RgnResult& operator=(RgnResult&& other) noexcept {
        if (this != &other) {
            reset();
            useCustomRgn = other.useCustomRgn;
            hrgn = other.hrgn;
            rgnRects = std::move(other.rgnRects);
            other.useCustomRgn = false;
            other.hrgn = nullptr;
        }
        return *this;
    }

    void reset() noexcept {
        if (hrgn) {
            DeleteObject(hrgn);
            hrgn = nullptr;
        }
        useCustomRgn = false;
        rgnRects.clear();
    }

    // Transfers HRGN ownership to caller (e.g., SetWindowRgn).
    HRGN release_hrgn() noexcept {
        HRGN h = hrgn;
        hrgn = nullptr;
        return h;
    }
};

class RgnCalculator {
public:
    static bool is_vertical_edge(TaskbarEdge edge) noexcept {
        return edge == TaskbarEdge::Left || edge == TaskbarEdge::Right;
    }

    // Returns taskbar thickness in DIPs for the requested TaskbarSizeMode.
    static float compute_taskbar_thickness_dips(TaskbarSizeMode mode, float customThicknessPx) noexcept;

    // Maps an element kind to its semantic island group id (0..4, forming 3-4 islands in standard layouts).
    static uint32_t element_group_id(TaskbarElementKind kind) noexcept;

    // Resolves element/group visual style parameters consistently (including TrayChevron & group 4 Clock).
    static const ElementStyleParams& style_for_kind(
        const LayoutGeometryParams& layout,
        TaskbarElementKind kind) noexcept;
    static const ElementStyleParams& style_for_group(
        const LayoutGeometryParams& layout,
        uint32_t groupId) noexcept;

    // Computes protected outer main-axis span [lo, hi] matching RoundlyLayoutFrame islands/caps/chords.
    static std::pair<float, float> compute_protected_main_span(
        const MeasuredElement& el,
        const LayoutGeometryParams& layout,
        const ChromeFitPlan& plan,
        bool vertical,
        float pillCrossCenter = -1.0f,
        float pillCrossHalfBand = -1.0f) noexcept;

    // Computes shared ChromeFitPlan matching RoundlyLayoutFrame geometry.
    static ChromeFitPlan compute_chrome_fit_plan(const LayoutCalcInput& input);

    // Computes RoundlyLayoutFrame (clamped to kMaxShapes == 64).
    static RoundlyLayoutFrame compute_layout_frame(const LayoutCalcInput& input);

    // Fail-open coverage invariant: ensures every structurally visible StartButton,
    // AppButton, and SystemTray element is covered by at least one shape in frame
    // so SetWindowRgn can never clip away live apps, Start, or the system tray.
    // Returns true if frame was modified to recover uncovered element(s).
    static bool rgn_ensure_covers_required_elements(
        const LayoutCalcInput& input,
        RoundlyLayoutFrame& frame) noexcept;

    // Computes window HRGN for click-through + shadow margin + Fitts's Law edge extension across all 4 edges.
    static RgnResult compute_window_rgn(const LayoutCalcInput& input, const RoundlyLayoutFrame& frame);

    // Verifies that every clickable HRGN rectangle stays inside the allowed
    // visual bounds (frame shapes + guard bleed + Fitts edge strip + visible
    // ShowDesktop sliver). Compensation must never expand HRGN into gaps.
    static bool rgn_within_allowed_bounds(
        const RgnResult& rgn,
        const LayoutCalcInput& input,
        const RoundlyLayoutFrame& frame) noexcept;

    // Evaluates whether a window-local pixel (x, y) is clickable (true) or click-through (false).
    static bool hit_test(const RgnResult& rgn, int x, int y, uint32_t widthPx, uint32_t heightPx) noexcept;
};

inline bool rgn_ensure_covers_required_elements(
    const LayoutCalcInput& input,
    RoundlyLayoutFrame& frame) noexcept {
    return RgnCalculator::rgn_ensure_covers_required_elements(input, frame);
}

} // namespace roundly::tap

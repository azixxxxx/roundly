#pragma once

// Roundly v1.3 stream C integration adapters for TAP. Pure planning/state helpers
// plus the Docked HRGN guard used by tap_site.cpp and covered by tap_tests.
// Builds MotionPlan records from anim-sync geometry, tracks epoch/generation/transition
// uniqueness, gates the motion channel on negotiated caps and maps samples to T1 own-layer
// visual parameters. Used by tap_site.cpp and covered by tap_tests.

#include "roundly_motion.h"
#include "roundly_ipc.h"
#include "anim_sync.h"
#include "composition_tree.h"
#include "hwnd_region.h"
#include "rgn_calculator.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace roundly::tap {

inline uint32_t motion_role_for_element_kind(TaskbarElementKind kind) noexcept {
    switch (kind) {
        case TaskbarElementKind::StartButton:
            return static_cast<uint32_t>(MotionRole::StartButton);
        case TaskbarElementKind::SearchOrSystem:
            return static_cast<uint32_t>(MotionRole::SearchButton);
        case TaskbarElementKind::AppButton:
        case TaskbarElementKind::Widgets:
        case TaskbarElementKind::ShowDesktop:
            return static_cast<uint32_t>(MotionRole::AppButton);
        case TaskbarElementKind::TrayArea:
        case TaskbarElementKind::NotificationArea:
        case TaskbarElementKind::TrayIcon:
        case TaskbarElementKind::InputIndicator:
        case TaskbarElementKind::TrayChevron:
            return static_cast<uint32_t>(MotionRole::SystemTray);
        case TaskbarElementKind::Clock:
            return static_cast<uint32_t>(MotionRole::Clock);
        default:
            return static_cast<uint32_t>(MotionRole::Unknown);
    }
}

inline uint32_t motion_group_id_for_role(uint32_t role) noexcept {
    switch (static_cast<MotionRole>(role)) {
        case MotionRole::Background: return 0u;
        case MotionRole::StartButton:
        case MotionRole::SearchButton: return 1u;
        case MotionRole::AppButton:
        case MotionRole::RunningIndicator: return 2u;
        case MotionRole::SystemTray:
        case MotionRole::Clock: return 3u;
        default: return 0u;
    }
}

struct TapMotionElement {
    uint64_t token = 0u;
    uint32_t role = 0u;
    anim_sync::RectF from{};
    anim_sync::RectF to{};
    bool hasFrom = false;
    MotionAction action = MotionAction::Move;
    float cornerRadius = 0.0f;
    float squircleExp = 2.0f;
    RoundlyShapeRect fromShape{};
    RoundlyShapeRect toShape{};
    bool hasFromShape = false;
    bool hasToShape = false;
};

inline bool motion_rect_valid_for_plan(const anim_sync::RectF& r) noexcept {
    return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.w) && std::isfinite(r.h) &&
           r.w > 0.5f && r.h > 0.5f;
}

inline RoundlyShapeRect motion_shape_from_rect(
    const anim_sync::RectF& r,
    float cornerRadius,
    float squircleExp,
    uint32_t groupId = 0u,
    uint32_t flags = 0u) noexcept {
    const float w = std::max(1.0f, r.w);
    const float h = std::max(1.0f, r.h);
    const float minSide = std::min(w, h);
    RoundlyShapeRect s{};
    s.x = r.x;
    s.y = r.y;
    s.w = w;
    s.h = h;
    s.cornerRadius = std::clamp(std::isfinite(cornerRadius) ? cornerRadius : 0.0f, 0.0f, minSide * 0.5f);
    s.squircleExp = std::clamp(std::isfinite(squircleExp) ? squircleExp : 2.0f, 2.0f, 16.0f);
    s.groupId = groupId;
    s.flags = flags;
    return s;
}

inline anim_sync::RectF motion_rect_scaled_about_center(
    const anim_sync::RectF& r,
    float scale) noexcept {
    const float k = std::clamp(scale, 0.5f, 1.5f);
    const float cx = r.x + r.w * 0.5f;
    const float cy = r.y + r.h * 0.5f;
    const float hw = r.w * 0.5f * k;
    const float hh = r.h * 0.5f * k;
    return anim_sync::RectF{ cx - hw, cy - hh, hw * 2.0f, hh * 2.0f };
}

inline std::vector<RoundlyMotionPlanRecord> build_tap_motion_plan_records(
    const std::vector<TapMotionElement>& elements) {
    std::vector<RoundlyMotionPlanRecord> out;
    out.reserve(std::min<size_t>(elements.size(), kMotionMaxPlanRecords));
    for (const auto& el : elements) {
        if (out.size() >= kMotionMaxPlanRecords) break;
        if (el.token == 0u) continue;
        if (el.role == 0u || el.role >= static_cast<uint32_t>(MotionRole::Count)) continue;
        if (!motion_rect_valid_for_plan(el.to)) continue;
        MotionAction action = el.action;
        if (action == MotionAction::None || action == MotionAction::Count) {
            action = el.hasFrom ? MotionAction::Move : MotionAction::Appear;
        }
        anim_sync::RectF from = (el.hasFrom && motion_rect_valid_for_plan(el.from)) ? el.from : el.to;
        if (action == MotionAction::Appear) {
            from = motion_rect_scaled_about_center(el.to, kMotionBackdropScaleFrom);
        }
        const uint32_t groupId = motion_group_id_for_role(el.role);
        RoundlyMotionPlanRecord rec{};
        rec.token = el.token;
        rec.role = el.role;
        rec.action = static_cast<uint32_t>(action);
        if (el.hasToShape && motion_shape_is_valid(el.toShape) && el.toShape.w > 0.5f && el.toShape.h > 0.5f) {
            rec.to = el.toShape;
        } else {
            rec.to = motion_shape_from_rect(el.to, el.cornerRadius, el.squircleExp, groupId, 0u);
        }
        if (el.hasFromShape && motion_shape_is_valid(el.fromShape) && el.fromShape.w > 0.5f && el.fromShape.h > 0.5f) {
            rec.from = el.fromShape;
        } else {
            rec.from = motion_shape_from_rect(from, el.cornerRadius, el.squircleExp,
                rec.to.groupId, rec.to.flags);
        }
        if (action == MotionAction::Appear && !el.hasFromShape) {
            rec.from = motion_shape_from_rect(
                motion_rect_scaled_about_center(el.to, kMotionBackdropScaleFrom),
                rec.to.cornerRadius, rec.to.squircleExp, rec.to.groupId, rec.to.flags);
        }
        if (is_valid_motion_plan_record(rec)) {
            out.push_back(rec);
        }
    }
    return out;
}

struct TapLayoutShape {
    RoundlyShapeRect shape{};
    uint64_t token = 0u;
    uint32_t role = static_cast<uint32_t>(MotionRole::Unknown);
};

struct TapLayoutSnapshot {
    RoundlyLayoutFrame frame{};
    std::vector<TapLayoutShape> shapes;
};

inline bool tap_layout_frames_equal(
    const RoundlyLayoutFrame& a,
    const RoundlyLayoutFrame& b,
    float tolerancePx = 0.5f) noexcept {
    if (a.protocolVersion != b.protocolVersion || a.monitorIndex != b.monitorIndex ||
        a.edge != b.edge || a.dpi != b.dpi || a.widthPx != b.widthPx ||
        a.heightPx != b.heightPx || a.shapeCount != b.shapeCount) {
        return false;
    }
    const uint32_t count = (std::min)(a.shapeCount, static_cast<uint32_t>(kMaxShapes));
    for (uint32_t i = 0; i < count; ++i) {
        const auto& sa = a.shapes[i];
        const auto& sb = b.shapes[i];
        if (sa.groupId != sb.groupId || sa.flags != sb.flags ||
            std::fabs(sa.x - sb.x) > tolerancePx ||
            std::fabs(sa.y - sb.y) > tolerancePx ||
            std::fabs(sa.w - sb.w) > tolerancePx ||
            std::fabs(sa.h - sb.h) > tolerancePx ||
            std::fabs(sa.cornerRadius - sb.cornerRadius) > tolerancePx ||
            std::fabs(sa.squircleExp - sb.squircleExp) > tolerancePx) {
            return false;
        }
    }
    return true;
}

inline bool tap_layout_snapshots_equal(
    const TapLayoutSnapshot& a,
    const TapLayoutSnapshot& b,
    float tolerancePx = 0.5f) noexcept {
    if (!tap_layout_frames_equal(a.frame, b.frame, tolerancePx) ||
        a.shapes.size() != b.shapes.size()) {
        return false;
    }
    for (size_t i = 0; i < a.shapes.size(); ++i) {
        const auto& sa = a.shapes[i];
        const auto& sb = b.shapes[i];
        if (sa.token != sb.token || sa.role != sb.role ||
            !motion_shape_rect_equal(sa.shape, sb.shape, tolerancePx)) {
            return false;
        }
    }
    return true;
}

inline bool tap_should_emit_layout_motion_plan(
    const TapLayoutSnapshot* previous,
    const TapLayoutSnapshot& current,
    bool animNewTransition) noexcept {
    return previous == nullptr || animNewTransition ||
        !tap_layout_snapshots_equal(*previous, current);
}

inline bool tap_visible_elements_have_valid_boxes(
    const std::vector<MeasuredElement>& elements) noexcept {
    for (const auto& element : elements) {
        if (!element.visible) continue;
        if (!std::isfinite(element.x) || !std::isfinite(element.y) ||
            !std::isfinite(element.w) || !std::isfinite(element.h) ||
            element.w <= 0.5f || element.h <= 0.5f) {
            return false;
        }
        // ShowDesktop is a thin outer hit target and may not expose chrome/content.
        if (element.kind != TaskbarElementKind::ShowDesktop &&
            !element.chrome.valid() && !element.content.valid()) {
            return false;
        }
    }
    return true;
}

struct TapLayoutTransitionState {
    bool initialized = false;
    uint32_t configRevision = 0u;
    uint32_t layoutMode = 0u;

    bool changed_from(
        uint32_t newConfigRevision,
        uint32_t newLayoutMode) const noexcept {
        if (!initialized) return false;
        return configRevision != newConfigRevision ||
               layoutMode != newLayoutMode;
    }

    void update(
        uint32_t newConfigRevision,
        uint32_t newLayoutMode) noexcept {
        initialized = true;
        configRevision = newConfigRevision;
        layoutMode = newLayoutMode;
    }
};

struct TapLayoutCommitInput {
    // Informational: an unstable/unarranged newcomer is omitted from the candidate
    // frame (Circles) while existing neighbors keep updating. It never stalls commit.
    bool hasUnarrangedElement = false;
    // Retained for callers/diagnostics; coverage is no longer a commit blocker.
    bool animFirstFrameOk = true;
    bool needStabilizationCheck = false;
    bool allVisibleBoxesValid = true;
    bool resizeJitter = false;
    // Style/layout transition: apply the new style immediately to valid geometry,
    // or to the last valid geometry when the new candidate geometry is invalid.
    bool forceImmediateCommit = false;
};

struct TapLayoutCommitDecision {
    bool accepted = false;
    bool changed = false;
    bool hasCommitted = false;
    RoundlyLayoutFrame committedFrame{};
    uint32_t refreshDelayMs = 24u;
    const char* rejectReason = "unstable";
    bool stopRefresh = false;
    bool usedFallback = false;
    uint32_t consecutiveRejects = 0u;
    bool geometryValid = true;
    bool appliedToLastValidGeometry = false;
    uint32_t omittedUnarranged = 0u;
};

// Geometry validity: reuse the shared wire validator (finite cursor/shape coords,
// edge, DPI and monitor bounds). Invalid geometry never passes a commit, including
// on a style/theme transition.
inline bool tap_layout_frame_geometry_valid(const RoundlyLayoutFrame& frame) noexcept {
    if (frame.monitorIndex == 0u || !roundly::is_valid_layout_frame_geometry(frame)) return false;
    // The calculator rounds the origin and extent independently to whole pixels.
    for (uint32_t i = 0; i < frame.shapeCount; ++i) {
        const auto& shape = frame.shapes[i];
        if (shape.x < -1.0f || shape.y < -1.0f ||
            shape.x + shape.w > static_cast<float>(frame.widthPx) + 1.0f ||
            shape.y + shape.h > static_cast<float>(frame.heightPx) + 1.0f) return false;
    }
    return true;
}

// R14-W3 TapLayoutCommitGate: geometry validity is the only hard gate.
//  - Valid native frames always commit immediately (0-frame pass-through), even
//    right after an invalid frame or a resize/DPI change. No two-frame agreement.
//  - Unarranged newcomers were already omitted from the candidate frame; missing
//    child chrome in a visible element box is not a reject.
//  - A style/theme transition applies the new style to valid geometry, or to the
//    last valid geometry when the candidate is invalid (never raw invalid data).
//  - Interaction safety (HRGN) stays independent via tap_build_interaction_region.
class TapLayoutCommitGate {
public:
    static constexpr uint32_t kMaxConsecutiveRejects = 8u;
    static constexpr uint32_t kGeometryRetryDelayMs = 24u;

    struct Checkpoint {
        bool hasCommitted = false;
        RoundlyLayoutFrame committedFrame{};
        uint32_t consecutiveRejects = 0u;
        bool refreshStopped = false;
    };

    Checkpoint checkpoint() const noexcept {
        Checkpoint out{};
        out.hasCommitted = hasCommitted_;
        out.committedFrame = committedFrame_;
        out.consecutiveRejects = consecutiveRejects_;
        out.refreshStopped = refreshStopped_;
        return out;
    }

    void restore(const Checkpoint& state) noexcept {
        hasCommitted_ = state.hasCommitted;
        committedFrame_ = state.committedFrame;
        consecutiveRejects_ = state.consecutiveRejects;
        refreshStopped_ = state.refreshStopped;
    }

    bool update_interaction_frame(const RoundlyLayoutFrame& frame) noexcept {
        if (tap_layout_frames_equal(interactionFrame_, frame, 0.0f)) return false;
        interactionFrame_ = frame;
        return true;
    }

    TapLayoutTransitionState& transition_state() noexcept { return transitionState_; }
    const TapLayoutTransitionState& transition_state() const noexcept { return transitionState_; }

    TapLayoutCommitDecision observe(
        const RoundlyLayoutFrame& candidate,
        const TapLayoutCommitInput& input,
        const RoundlyLayoutFrame* fallbackFrame = nullptr) noexcept {
        TapLayoutCommitDecision out{};
        out.hasCommitted = hasCommitted_;
        out.committedFrame = committedFrame_;
        out.consecutiveRejects = consecutiveRejects_;
        out.omittedUnarranged = input.hasUnarrangedElement ? 1u : 0u;
        const bool styleTransition = input.forceImmediateCommit;

        const RoundlyLayoutFrame* lastValid = nullptr;
        if (hasCommitted_ && committedFrame_.monitorIndex == candidate.monitorIndex &&
            tap_layout_frame_geometry_valid(committedFrame_)) {
            lastValid = &committedFrame_;
        } else if (fallbackFrame && fallbackFrame->monitorIndex == candidate.monitorIndex &&
                   tap_layout_frame_geometry_valid(*fallbackFrame)) {
            lastValid = fallbackFrame;
        }

        if (!tap_layout_frame_geometry_valid(candidate)) {
            out.geometryValid = false;
            if (styleTransition && lastValid != nullptr) {
                // Never pass an invalid candidate on theme/shape switch: apply the new
                // style to the last valid geometry and refresh for the real frame.
                consecutiveRejects_ = 0u;
                refreshStopped_ = false;
                out.changed = !hasCommitted_ || !tap_layout_frames_equal(*lastValid, committedFrame_);
                committedFrame_ = *lastValid;
                hasCommitted_ = true;
                out.accepted = true;
                out.hasCommitted = true;
                out.committedFrame = committedFrame_;
                out.refreshDelayMs = kGeometryRetryDelayMs;
                out.rejectReason = nullptr;
                out.usedFallback = true;
                out.appliedToLastValidGeometry = true;
                out.consecutiveRejects = 0u;
                return out;
            }
            return reject("geometry", lastValid);
        }

        // Valid native frame: commit immediately (0-frame pass-through), regardless
        // of prior invalid frames, resize/DPI change, unarranged omissions or style.
        consecutiveRejects_ = 0u;
        refreshStopped_ = false;
        out.changed = !hasCommitted_ || !tap_layout_frames_equal(candidate, committedFrame_);
        committedFrame_ = candidate;
        hasCommitted_ = true;
        out.accepted = true;
        out.hasCommitted = true;
        out.committedFrame = committedFrame_;
        out.refreshDelayMs = 0u;
        out.rejectReason = nullptr;
        out.consecutiveRejects = 0u;
        return out;
    }

    void reset() noexcept {
        hasCommitted_ = false;
        committedFrame_ = {};
        consecutiveRejects_ = 0u;
        refreshStopped_ = false;
        transitionState_ = {};
        interactionFrame_ = {};
    }

private:
    TapLayoutCommitDecision reject(
        const char* reason,
        const RoundlyLayoutFrame* fallbackFrame) noexcept {
        TapLayoutCommitDecision out{};
        out.hasCommitted = hasCommitted_;
        out.committedFrame = committedFrame_;
        out.rejectReason = reason;
        out.refreshDelayMs = kGeometryRetryDelayMs;
        out.geometryValid = false;
        if (!refreshStopped_) {
            consecutiveRejects_ = (std::min)(kMaxConsecutiveRejects, consecutiveRejects_ + 1u);
        }
        out.consecutiveRejects = consecutiveRejects_;
        if (!refreshStopped_ && consecutiveRejects_ >= kMaxConsecutiveRejects) {
            refreshStopped_ = true;
        }
        if (refreshStopped_) {
            out.stopRefresh = true;
            out.refreshDelayMs = 0u;
            if (fallbackFrame != nullptr) {
                hasCommitted_ = true;
                committedFrame_ = *fallbackFrame;
                out.hasCommitted = true;
                out.committedFrame = committedFrame_;
                out.usedFallback = true;
            } else {
                out.usedFallback = hasCommitted_;
            }
        }
        return out;
    }

    bool hasCommitted_ = false;
    RoundlyLayoutFrame committedFrame_{};
    uint32_t consecutiveRejects_ = 0u;
    bool refreshStopped_ = false;
    TapLayoutTransitionState transitionState_{};
    RoundlyLayoutFrame interactionFrame_{};
};

inline uint32_t tap_motion_role_for_group(uint32_t groupId) noexcept {
    switch (groupId) {
        case 0u: return static_cast<uint32_t>(MotionRole::Background);
        case 1u: return static_cast<uint32_t>(MotionRole::StartButton);
        case 2u: return static_cast<uint32_t>(MotionRole::AppButton);
        case 3u: return static_cast<uint32_t>(MotionRole::SystemTray);
        case 4u: return static_cast<uint32_t>(MotionRole::AppButton);
        default: return static_cast<uint32_t>(MotionRole::Unknown);
    }
}

inline uint64_t tap_layout_group_token(uint32_t monitorKey, uint32_t groupId) noexcept {
    return 0x8000000000000000ull | (static_cast<uint64_t>(monitorKey) << 32u) |
        (static_cast<uint64_t>(groupId) & 0xFFFFFFFFull);
}

inline bool tap_layout_token_is_group(uint64_t token) noexcept {
    return (token & 0x8000000000000000ull) != 0u;
}

struct TapBackgroundGeometry {
    float widthPx = 0.0f;
    float heightPx = 0.0f;
    float originX = 0.0f;
    float originY = 0.0f;
};

// Docked is the full HWND backdrop. BackgroundControl.ActualWidth/ActualHeight can
// still describe the previous Arrange pass during a shape switch; never let that
// transient shrink the Docked layout or its hit region.
inline TapBackgroundGeometry tap_background_geometry_for_mode(
    LayoutMode mode,
    uint32_t windowWidthPx,
    uint32_t windowHeightPx,
    float measuredWidthPx,
    float measuredHeightPx,
    float measuredOriginX,
    float measuredOriginY) noexcept {
    if (mode == LayoutMode::Docked) {
        return TapBackgroundGeometry{
            static_cast<float>(windowWidthPx),
            static_cast<float>(windowHeightPx),
            0.0f,
            0.0f
        };
    }
    return TapBackgroundGeometry{
        measuredWidthPx,
        measuredHeightPx,
        measuredOriginX,
        measuredOriginY
    };
}

inline float tap_rect_overlap_ratio(
    float ax, float ay, float aw, float ah,
    float bx, float by, float bw, float bh) noexcept {
    const float x0 = std::max(ax, bx);
    const float y0 = std::max(ay, by);
    const float x1 = std::min(ax + aw, bx + bw);
    const float y1 = std::min(ay + ah, by + bh);
    if (x1 <= x0 || y1 <= y0 || aw <= 0.0f || ah <= 0.0f || bw <= 0.0f || bh <= 0.0f) {
        return 0.0f;
    }
    const float intersection = (x1 - x0) * (y1 - y0);
    const float minArea = std::min(aw * ah, bw * bh);
    return (minArea > 0.0f) ? intersection / minArea : 0.0f;
}

inline TapLayoutSnapshot make_tap_layout_snapshot(
    const RoundlyLayoutFrame& frame,
    const std::vector<TapMotionElement>& readyElements,
    uint32_t monitorKey,
    bool docked) {
    TapLayoutSnapshot out{};
    out.frame = frame;
    out.shapes.reserve(frame.shapeCount);
    for (uint32_t i = 0; i < frame.shapeCount && i < kMaxShapes; ++i) {
        const RoundlyShapeRect& shape = frame.shapes[i];
        TapLayoutShape item{};
        item.shape = shape;
        item.role = tap_motion_role_for_group(shape.groupId);
        if (docked) {
            item.token = tap_layout_group_token(monitorKey, 0u);
            item.role = static_cast<uint32_t>(MotionRole::Background);
            out.shapes.push_back(item);
            continue;
        }

        float bestOverlap = 0.0f;
        const TapMotionElement* bestElement = nullptr;
        for (const auto& element : readyElements) {
            if (element.token == 0u || element.role == 0u ||
                element.role >= static_cast<uint32_t>(MotionRole::Count) ||
                !motion_rect_valid_for_plan(element.to)) {
                continue;
            }
            const float overlap = tap_rect_overlap_ratio(
                shape.x, shape.y, shape.w, shape.h,
                element.to.x, element.to.y, element.to.w, element.to.h);
            if (overlap > bestOverlap) {
                bestOverlap = overlap;
                bestElement = &element;
            }
        }
        if (bestOverlap < 0.20f || bestElement == nullptr) {
            out.shapes.push_back(item);
            continue;
        }

        if ((shape.flags & kShapeFlagElement) != 0u) {
            item.token = bestElement->token;
            item.role = bestElement->role;
        } else {
            item.token = tap_layout_group_token(monitorKey, shape.groupId);
            item.role = tap_motion_role_for_group(shape.groupId);
        }
        out.shapes.push_back(item);
    }
    return out;
}

inline bool tap_layout_snapshot_has_tokenless_shape(const TapLayoutSnapshot& snapshot) noexcept {
    for (const auto& shape : snapshot.shapes) {
        if (shape.token == 0u) return true;
    }
    return false;
}

inline RoundlyShapeRect tap_layout_union_shape(const RoundlyLayoutFrame& frame) noexcept {
    RoundlyShapeRect out{};
    if (frame.shapeCount == 0u) return out;
    float x0 = std::numeric_limits<float>::max();
    float y0 = std::numeric_limits<float>::max();
    float x1 = std::numeric_limits<float>::lowest();
    float y1 = std::numeric_limits<float>::lowest();
    for (uint32_t i = 0; i < frame.shapeCount && i < kMaxShapes; ++i) {
        const auto& s = frame.shapes[i];
        x0 = std::min(x0, s.x);
        y0 = std::min(y0, s.y);
        x1 = std::max(x1, s.x + s.w);
        y1 = std::max(y1, s.y + s.h);
    }
    out.x = x0;
    out.y = y0;
    out.w = std::max(0.0f, x1 - x0);
    out.h = std::max(0.0f, y1 - y0);
    out.cornerRadius = 0.0f;
    out.squircleExp = 2.0f;
    out.groupId = 0u;
    out.flags = kShapeFlagIsland;
    return out;
}

inline std::vector<RoundlyMotionPlanRecord> build_tap_static_surface_records(
    const RoundlyLayoutFrame& frame,
    uint32_t monitorKey) {
    std::vector<RoundlyMotionPlanRecord> out;
    if (monitorKey == 0u) return out;
    out.reserve(std::min<uint32_t>(frame.shapeCount, kMaxShapes));
    for (uint32_t i = 0u; i < frame.shapeCount && i < kMaxShapes; ++i) {
        const RoundlyShapeRect& shape = frame.shapes[i];
        if (!motion_shape_is_valid(shape) || shape.w <= 0.5f || shape.h <= 0.5f) continue;
        RoundlyMotionPlanRecord rec{};
        // Static readiness plans do not depend on glyph tokens. The identity only has
        // to be unique and stable for this monitor/layout while the plan is retried.
        rec.token = 0x4000000000000000ull | (static_cast<uint64_t>(monitorKey) << 32u) |
            static_cast<uint64_t>(i + 1u);
        rec.role = tap_motion_role_for_group(shape.groupId);
        if (rec.role == static_cast<uint32_t>(MotionRole::Unknown)) {
            rec.role = static_cast<uint32_t>(MotionRole::Background);
        }
        rec.action = static_cast<uint32_t>(MotionAction::Move);
        rec.from = shape;
        rec.to = shape;
        if (is_valid_motion_plan_record(rec)) out.push_back(rec);
    }
    return out;
}

inline constexpr uint32_t kTapStaticSurfacePlanDurationMs = 50u;
inline constexpr uint32_t kTapMotionRejectMaxAttempts = 8u;
inline constexpr uint32_t kTapStaticSurfacePlanRetryMaxAttempts = 8u;
inline constexpr uint32_t kTapStaticSurfacePlanRetryDelayMs = 500u;
inline constexpr uint32_t kTapSurfaceDrainTimeoutMs = 750u;
inline constexpr uint32_t kTapUiThreadDrainCapMs = 50u;

inline uint32_t tap_surface_drain_wait_ms(bool requested, bool daemonAvailable) noexcept {
    return requested && daemonAvailable ? kTapSurfaceDrainTimeoutMs : 0u;
}

inline uint32_t tap_surface_drain_wait_ms_for_thread(
    bool requested,
    bool daemonAvailable,
    bool onUiThread) noexcept {
    const uint32_t base = tap_surface_drain_wait_ms(requested, daemonAvailable);
    if (base == 0u) return 0u;
    return onUiThread ? (std::min)(base, kTapUiThreadDrainCapMs) : base;
}

inline bool tap_motion_retry_allowed(uint32_t rejectedAttempts) noexcept {
    return rejectedAttempts < kTapMotionRejectMaxAttempts;
}

inline uint32_t tap_motion_reject_retry_delay_ms(uint32_t rejectedAttempts) noexcept {
    const uint32_t shift = std::min(rejectedAttempts, 4u);
    return 50u << shift;
}

// Binding-scoped Ready gate. A Ready belongs to the exact surface transfer that
// produced its Prepare; a new handle invalidates both Ready and the old switch.
class TapSurfaceBindingState {
public:
    uint64_t begin_transfer(uint64_t handleValue) noexcept {
        handleValue_ = handleValue;
        ++serial_;
        pending_ = true;
        valid_ = false;
        return serial_;
    }

    bool bind(uint64_t serial) noexcept {
        if (serial == 0u || serial != serial_ || handleValue_ == 0u) return false;
        pending_ = false;
        valid_ = true;
        return true;
    }

    void invalidate() noexcept {
        pending_ = false;
        valid_ = false;
    }

    bool accepts_ready() const noexcept { return serial_ != 0u && (pending_ || valid_); }
    bool valid() const noexcept { return valid_ && serial_ != 0u && handleValue_ != 0u; }
    bool pending() const noexcept { return pending_; }
    uint64_t serial() const noexcept { return serial_; }
    uint64_t handle_value() const noexcept { return handleValue_; }

private:
    uint64_t handleValue_ = 0u;
    uint64_t serial_ = 0u;
    bool pending_ = false;
    bool valid_ = false;
};

struct TapReadyBinding {
    RoundlySurfaceStatePayload state{};
    uint64_t bindingSerial = 0u;
};

// Protocol-side source state kept separately from the Composition tree. Leaving
// External resets the Ready-gated switch so a later T2 request on the same
// layout signature can emit a fresh static plan.
struct TapSourceSwitchState {
    static constexpr uint32_t kFailedTtlMs = 1500u;

    SourceSwitchState source{};
    T1SourceKind target = T1SourceKind::InProcess;
    uint64_t bindingSerial = 0u;
    uint64_t failedAtMs = 0u;
    uint64_t failedAtQpc = 0u;

    bool begin_external(
        uint32_t monitorKey,
        uint32_t epoch,
        uint32_t generation,
        uint64_t transitionId,
        uint64_t nowQpc,
        uint64_t prepareBindingSerial) noexcept {
        failedAtMs = 0u;
        failedAtQpc = 0u;
        if (!source_switch_begin(source, monitorKey, epoch, generation, transitionId, nowQpc)) {
            depart_to_t1();
            return false;
        }
        target = T1SourceKind::External;
        bindingSerial = prepareBindingSerial;
        return true;
    }

    void depart_to_t1() noexcept {
        source = {};
        target = T1SourceKind::InProcess;
        bindingSerial = 0u;
        failedAtMs = 0u;
        failedAtQpc = 0u;
    }

    bool fail(uint64_t transitionId, uint64_t nowMs = 0u, uint64_t nowQpc = 0u) noexcept {
        if (transitionId != 0u && source.transitionId != transitionId) return false;
        // source_switch_on_failed intentionally rejects Settled. TAP still has
        // to tombstone a Failed for the already-active external transition.
        bool failed = false;
        if (source.phase == SourceSwitchPhase::Settled && source.transitionId != 0u) {
            source.phase = SourceSwitchPhase::Failed;
            failed = true;
        } else {
            failed = source_switch_on_failed(source, transitionId);
        }
        if (failed) {
            failedAtMs = nowMs;
            failedAtQpc = nowQpc;
        }
        return failed;
    }

    // A Failed tombstone must not become a permanent absorbing state. Once the
    // finite TTL elapses, reset the switch state so a later Prepare can retry.
    bool expire_failed_if_due(
        uint64_t nowMs,
        uint64_t nowQpc = 0u,
        uint64_t qpcFrequency = tap_qpc_frequency()) noexcept {
        if (source.phase != SourceSwitchPhase::Failed) return false;
        bool due = false;
        if (failedAtMs != 0u && nowMs != 0u &&
            nowMs >= failedAtMs + static_cast<uint64_t>(kFailedTtlMs)) {
            due = true;
        }
        if (!due && failedAtQpc != 0u && nowQpc != 0u && qpcFrequency != 0u &&
            nowQpc >= failedAtQpc + motion_ms_to_qpc(kFailedTtlMs, qpcFrequency)) {
            due = true;
        }
        if (!due) return false;
        depart_to_t1();
        return true;
    }

    bool blocks_static_plan() const noexcept {
        if (target == T1SourceKind::InProcess) return false;
        return source.phase != SourceSwitchPhase::Idle &&
            source.phase != SourceSwitchPhase::Failed;
    }

    bool active() const noexcept {
        return source.phase == SourceSwitchPhase::Preparing ||
            source.phase == SourceSwitchPhase::Ready ||
            source.phase == SourceSwitchPhase::Blending;
    }
};

enum class TapExternalReadySyncAction : uint32_t {
    None = 0,
    NotifyReady = 1,
    BeginExternal = 2
};

inline TapExternalReadySyncAction tap_external_ready_sync_action(
    bool treeSwitching,
    T1SourceKind pendingSource,
    uint64_t treeTransitionId,
    uint64_t readyTransitionId,
    SourceSwitchPhase treePhase) noexcept {
    if (!treeSwitching) return TapExternalReadySyncAction::BeginExternal;
    if (pendingSource == T1SourceKind::External && treeTransitionId == readyTransitionId) {
        return treePhase == SourceSwitchPhase::Preparing
            ? TapExternalReadySyncAction::NotifyReady
            : TapExternalReadySyncAction::None;
    }
    return TapExternalReadySyncAction::BeginExternal;
}

// SurfaceState is transition-scoped, not monitor-scoped: one monitor can have
// several unsent Released records after rapid A->B->C retargeting.
class TapSurfaceStateQueue {
public:
    struct PendingState {
        RoundlySurfaceStatePayload payload{};
        uint32_t rejectAttempts = 0u;
    };

    void queue(const RoundlySurfaceStatePayload& state) noexcept {
        try {
            pending_[state.transitionId] = PendingState{ state, 0u };
        } catch (...) {
        }
    }

    void erase_prepare_except(uint32_t monitorKey, uint64_t transitionId) noexcept {
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (it->second.payload.state == static_cast<uint32_t>(SurfaceStateKind::Prepare) &&
                it->second.payload.monitorKey == monitorKey &&
                it->second.payload.transitionId != transitionId) {
                it = pending_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = retry_.begin(); it != retry_.end();) {
            if (it->second.payload.state == static_cast<uint32_t>(SurfaceStateKind::Prepare) &&
                it->second.payload.monitorKey == monitorKey &&
                it->second.payload.transitionId != transitionId) {
                it = retry_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void erase_all_prepares() noexcept {
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (it->second.payload.state == static_cast<uint32_t>(SurfaceStateKind::Prepare)) {
                it = pending_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = retry_.begin(); it != retry_.end();) {
            if (it->second.payload.state == static_cast<uint32_t>(SurfaceStateKind::Prepare)) {
                it = retry_.erase(it);
            } else {
                ++it;
            }
        }
    }

    bool pending_empty() const noexcept { return pending_.empty(); }
    bool retry_empty() const noexcept { return retry_.empty(); }
    size_t pending_size() const noexcept { return pending_.size(); }
    size_t retry_size() const noexcept { return retry_.size(); }

    void clear() noexcept {
        pending_.clear();
        retry_.clear();
    }

    void promote_retries() noexcept {
        for (auto& [transitionId, state] : retry_) {
            (void)transitionId;
            pending_[state.payload.transitionId] = std::move(state);
        }
        retry_.clear();
    }

    std::vector<PendingState> drain_pending() {
        std::vector<PendingState> out;
        out.reserve(pending_.size());
        for (auto& [transitionId, state] : pending_) {
            (void)transitionId;
            out.push_back(std::move(state));
        }
        pending_.clear();
        return out;
    }

    void retry(const PendingState& state, uint32_t rejectAttempts) noexcept {
        try {
            PendingState next = state;
            next.rejectAttempts = rejectAttempts;
            retry_[next.payload.transitionId] = std::move(next);
        } catch (...) {
        }
    }

    // A protocol rejection of another motion message must not destroy Released
    // records already removed from pending_ by the outbound sender.
    void restore_released(const std::vector<PendingState>& states, size_t begin) noexcept {
        try {
            for (size_t i = begin; i < states.size(); ++i) {
                const PendingState& state = states[i];
                if (state.payload.state == static_cast<uint32_t>(SurfaceStateKind::Released)) {
                    pending_[state.payload.transitionId] = state;
                }
            }
        } catch (...) {
        }
    }

private:
    std::unordered_map<uint64_t, PendingState> pending_;
    std::unordered_map<uint64_t, PendingState> retry_;
};

inline bool tap_accept_surface_ready(
    TapSurfaceBindingState& binding,
    TapReadyBinding& ready,
    SourceSwitchState& source,
    uint64_t prepareBindingSerial,
    const RoundlySurfaceStatePayload& state,
    uint64_t nowQpc,
    uint64_t qpcFrequency) noexcept {
    if (prepareBindingSerial == 0u || prepareBindingSerial != binding.serial() ||
        !binding.accepts_ready() || source.phase != SourceSwitchPhase::Preparing) {
        return false;
    }
    if (!source_switch_on_ready(source, state.epoch, state.generation, state.transitionId,
            true, nowQpc, qpcFrequency)) {
        return false;
    }
    ready.state = state;
    ready.bindingSerial = binding.serial();
    return true;
}

inline bool tap_ready_binding_usable(
    const TapSurfaceBindingState& binding,
    const TapReadyBinding& ready,
    uint32_t currentEpoch,
    bool switchFailed) noexcept {
    const auto& state = ready.state;
    return binding.valid() && ready.bindingSerial != 0u &&
        ready.bindingSerial == binding.serial() &&
        state.monitorKey != 0u && state.epoch != 0u && state.generation != 0u &&
        state.transitionId != 0u && state.epoch == currentEpoch && !switchFailed;
}

inline bool tap_ready_matches_state(
    const TapReadyBinding& ready,
    const RoundlySurfaceStatePayload& state) noexcept {
    return ready.bindingSerial != 0u &&
        ready.state.monitorKey == state.monitorKey &&
        ready.state.epoch == state.epoch &&
        ready.state.generation == state.generation &&
        ready.state.transitionId == state.transitionId;
}

// One static readiness plan per monitor/layout, with bounded backoff only after a real
// failure. An accepted Ready closes the gate for that layout until the layout changes.
// This keeps TransferSurfaceHandle/ApplyTap time to arrive without Prepare/Ready spam.
class TapStaticSurfacePlanGate {
public:
    static constexpr uint64_t kLockoutTtlMs = 8000ull;

    bool should_attempt(
        uint32_t monitorKey,
        uint64_t layoutSignature,
        uint64_t nowMs,
        bool readyPending) noexcept {
        if (monitorKey == 0u || readyPending) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        State& state = states_[monitorKey];
        if (state.signature != layoutSignature) {
            state = State{};
            state.signature = layoutSignature;
        }
        if (state.ready) {
            // Callers only ask when no usable ready surface exists (first activation,
            // source-switch failure/timeout or release). A previously noted Ready must
            // not block recovery on the same layout signature forever.
            state.ready = false;
            state.attempts = 0u;
            state.nextAttemptMs = 0u;
            state.exhaustedAtMs = 0u;
        }
        if (state.attempts >= kTapStaticSurfacePlanRetryMaxAttempts) {
            if (state.exhaustedAtMs != 0u && nowMs >= state.exhaustedAtMs + kLockoutTtlMs) {
                // Retry exhaustion is not absorbing: after the cooldown the gate
                // reopens so a transient failure can self-heal.
                state.attempts = 0u;
                state.nextAttemptMs = 0u;
                state.exhaustedAtMs = 0u;
            } else {
                return false;
            }
        }
        if (state.attempts != 0u && nowMs < state.nextAttemptMs) return false;
        ++state.attempts;
        state.nextAttemptMs = nowMs + kTapStaticSurfacePlanRetryDelayMs;
        if (state.attempts >= kTapStaticSurfacePlanRetryMaxAttempts) {
            state.exhaustedAtMs = nowMs;
        }
        return true;
    }

    void note_new_surface(uint32_t monitorKey) noexcept {
        if (monitorKey == 0u) return;
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = states_.find(monitorKey);
        if (it == states_.end()) return;
        State& state = it->second;
        state.attempts = 0u;
        state.nextAttemptMs = 0u;
        state.exhaustedAtMs = 0u;
        state.ready = false;
    }

    void note_ready(uint32_t monitorKey) noexcept {
        if (monitorKey == 0u) return;
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = states_.find(monitorKey);
        if (it != states_.end()) it->second.ready = true;
    }

    void reset(uint32_t monitorKey = 0u) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (monitorKey == 0u) states_.clear();
        else states_.erase(monitorKey);
    }

private:
    struct State {
        uint64_t signature = 0u;
        uint64_t nextAttemptMs = 0u;
        uint64_t exhaustedAtMs = 0u;
        uint32_t attempts = 0u;
        bool ready = false;
    };

    std::mutex mutex_;
    std::unordered_map<uint32_t, State> states_;
};

// Diagnostic motion logs are useful only while a defect is being reproduced. Cap each
// monitor's burst so a protocol loop cannot rotate the main log or hide other evidence.
class TapMotionLogLimiter {
public:
    static constexpr uint32_t kWindowMs = 5000u;
    static constexpr uint32_t kMaxLinesPerWindow = 24u;

    bool allow(uint32_t monitorKey, uint64_t nowMs) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        Window& window = windows_[monitorKey];
        if (window.startMs == 0u || nowMs >= window.startMs + kWindowMs) {
            window = Window{};
            window.startMs = nowMs;
        }
        if (window.count >= kMaxLinesPerWindow) return false;
        ++window.count;
        return true;
    }

    void reset() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        windows_.clear();
    }

private:
    struct Window {
        uint64_t startMs = 0u;
        uint32_t count = 0u;
    };

    std::mutex mutex_;
    std::unordered_map<uint32_t, Window> windows_;
};

inline bool tap_shape_is_start_button(const TapLayoutShape& shape) noexcept {
    return shape.role == static_cast<uint32_t>(MotionRole::StartButton) || shape.shape.groupId == 1u;
}

inline bool tap_rect_overlaps_start_button(
    const RoundlyShapeRect& departing,
    const std::vector<RoundlyShapeRect>& presentStartButtons) noexcept {
    for (const auto& start : presentStartButtons) {
        if (motion_rect_intersection_area(departing, start) > 0.01f) {
            return true;
        }
    }
    return false;
}

inline RoundlyShapeRect tap_island_droplet_segment(
    const RoundlyShapeRect& island,
    size_t index,
    size_t count,
    uint32_t flags) noexcept {
    RoundlyShapeRect out = island;
    out.flags = flags;
    if (count <= 1u) {
        return out;
    }
    const bool horizontal = island.w >= island.h;
    const float start = horizontal ? island.x : island.y;
    const float span = horizontal ? island.w : island.h;
    const float seg = std::max(1.0f, span / static_cast<float>(count));
    const float s = start + seg * static_cast<float>(index);
    if (horizontal) {
        out.x = s;
        out.w = seg;
    } else {
        out.y = s;
        out.h = seg;
    }
    out.cornerRadius = std::min(island.cornerRadius, std::min(out.w, out.h) * 0.5f);
    return out;
}

inline bool tap_shape_is_individual_element(const RoundlyShapeRect& shape) noexcept {
    return (shape.flags & kShapeFlagElement) != 0u;
}

inline bool tap_shape_is_island_boundary(const RoundlyShapeRect& shape) noexcept {
    return (shape.flags & kShapeFlagIsland) != 0u && (shape.flags & kShapeFlagElement) == 0u;
}

// Direct-follow contract: individual element records carry kShapeFlagElement on
// both endpoints and are followed natively by the compositor (no trailing spring).
inline bool tap_motion_record_is_direct_follow(const RoundlyMotionPlanRecord& record) noexcept {
    return tap_shape_is_individual_element(record.from) &&
        tap_shape_is_individual_element(record.to) &&
        record.action != static_cast<uint32_t>(MotionAction::Remove);
}

// Island morph contract: a shared island boundary record (kShapeFlagIsland, no
// element flag) or a Circles <-> Islands droplet morph touching the island flag.
inline bool tap_motion_record_is_island_morph(const RoundlyMotionPlanRecord& record) noexcept {
    if (record.action != static_cast<uint32_t>(MotionAction::Morph)) return false;
    return tap_shape_is_island_boundary(record.from) || tap_shape_is_island_boundary(record.to);
}

inline std::vector<RoundlyMotionPlanRecord> build_tap_layout_motion_records(
    const TapLayoutSnapshot* previous,
    const TapLayoutSnapshot& current,
    uint32_t monitorKey,
    bool staticGeometry = false) {
    std::vector<TapMotionElement> candidates;
    candidates.reserve(current.shapes.size() + (previous ? previous->shapes.size() : 0u));
    std::vector<bool> previousUsed(previous ? previous->shapes.size() : 0u, false);
    std::vector<RoundlyShapeRect> presentStartButtons;
    for (const auto& shape : current.shapes) {
        if (tap_shape_is_start_button(shape) &&
            motion_shape_is_valid(shape.shape) && shape.shape.w > 0.5f && shape.shape.h > 0.5f) {
            presentStartButtons.push_back(shape.shape);
        }
    }

    // Circles <-> Islands droplet coalescing/splitting (groupId = 2). All N app
    // contours survive the transition so the GPU sminBlend can coalesce droplets
    // instead of destroying N-1 shapes.
    auto is_group2_circle = [](const TapLayoutShape& s) noexcept {
        return s.shape.groupId == 2u && (s.shape.flags & kShapeFlagElement) != 0u &&
            (s.shape.flags & kShapeFlagIsland) == 0u;
    };
    auto is_group2_island = [](const TapLayoutShape& s) noexcept {
        return s.shape.groupId == 2u && (s.shape.flags & kShapeFlagIsland) != 0u &&
            (s.shape.flags & kShapeFlagElement) == 0u;
    };
    std::vector<size_t> prevGroup2Circles;
    std::vector<size_t> prevGroup2Islands;
    std::vector<size_t> curGroup2Circles;
    std::vector<size_t> curGroup2Islands;
    if (previous != nullptr) {
        for (size_t i = 0; i < previous->shapes.size(); ++i) {
            const auto& s = previous->shapes[i];
            if (!motion_shape_is_valid(s.shape) || s.shape.w <= 0.5f || s.shape.h <= 0.5f) continue;
            if (is_group2_circle(s)) prevGroup2Circles.push_back(i);
            else if (is_group2_island(s)) prevGroup2Islands.push_back(i);
        }
    }
    for (size_t i = 0; i < current.shapes.size(); ++i) {
        const auto& s = current.shapes[i];
        if (!motion_shape_is_valid(s.shape) || s.shape.w <= 0.5f || s.shape.h <= 0.5f) continue;
        if (is_group2_circle(s)) curGroup2Circles.push_back(i);
        else if (is_group2_island(s)) curGroup2Islands.push_back(i);
    }
    const bool coalesceCirclesToIsland = previous != nullptr &&
        prevGroup2Circles.size() >= 2u && curGroup2Islands.size() == 1u;
    const bool splitIslandToCircles = previous != nullptr &&
        prevGroup2Islands.size() == 1u && curGroup2Circles.size() >= 2u;

    int skipCurrentIslandIndex = -1;
    std::vector<int> splitOrderForCurrent(current.shapes.size(), -1);
    if (coalesceCirclesToIsland) {
        const size_t islandIdx = curGroup2Islands[0];
        skipCurrentIslandIndex = static_cast<int>(islandIdx);
        const RoundlyShapeRect& island = current.shapes[islandIdx].shape;
        const bool horizontal = island.w >= island.h;
        std::vector<size_t> ordered = prevGroup2Circles;
        std::sort(ordered.begin(), ordered.end(), [&](size_t a, size_t b) {
            const auto& sa = previous->shapes[a].shape;
            const auto& sb = previous->shapes[b].shape;
            const float ca = horizontal ? (sa.x + sa.w * 0.5f) : (sa.y + sa.h * 0.5f);
            const float cb = horizontal ? (sb.x + sb.w * 0.5f) : (sb.y + sb.h * 0.5f);
            return ca < cb;
        });
        const uint32_t toFlags = island.flags & ~kShapeFlagElement;
        for (size_t k = 0; k < ordered.size(); ++k) {
            const size_t pi = ordered[k];
            previousUsed[pi] = true;
            const TapLayoutShape& prevShape = previous->shapes[pi];
            TapMotionElement element{};
            element.token = prevShape.token;
            element.role = prevShape.role != 0u ? prevShape.role
                : static_cast<uint32_t>(MotionRole::AppButton);
            element.fromShape = prevShape.shape;
            element.hasFromShape = true;
            const RoundlyShapeRect target = tap_island_droplet_segment(
                island, k, ordered.size(), toFlags);
            element.toShape = target;
            element.hasToShape = true;
            element.to = anim_sync::RectF{ target.x, target.y, target.w, target.h };
            element.cornerRadius = target.cornerRadius;
            element.squircleExp = target.squircleExp;
            element.action = MotionAction::Morph;
            candidates.push_back(element);
        }
    } else if (splitIslandToCircles) {
        const size_t islandIdx = prevGroup2Islands[0];
        previousUsed[islandIdx] = true;
        const RoundlyShapeRect& island = previous->shapes[islandIdx].shape;
        const bool horizontal = island.w >= island.h;
        std::vector<size_t> ordered = curGroup2Circles;
        std::sort(ordered.begin(), ordered.end(), [&](size_t a, size_t b) {
            const auto& sa = current.shapes[a].shape;
            const auto& sb = current.shapes[b].shape;
            const float ca = horizontal ? (sa.x + sa.w * 0.5f) : (sa.y + sa.h * 0.5f);
            const float cb = horizontal ? (sb.x + sb.w * 0.5f) : (sb.y + sb.h * 0.5f);
            return ca < cb;
        });
        for (size_t k = 0; k < ordered.size(); ++k) {
            splitOrderForCurrent[ordered[k]] = static_cast<int>(k);
        }
    }

    for (size_t curIndex = 0; curIndex < current.shapes.size(); ++curIndex) {
        if (static_cast<int>(curIndex) == skipCurrentIslandIndex) continue;
        const auto& cur = current.shapes[curIndex];
        if (cur.token == 0u || cur.role == 0u ||
            cur.role >= static_cast<uint32_t>(MotionRole::Count) ||
            !motion_shape_is_valid(cur.shape) || cur.shape.w <= 0.5f || cur.shape.h <= 0.5f) {
            continue;
        }
        const int splitOrder = splitOrderForCurrent[curIndex];
        if (splitOrder >= 0 && splitIslandToCircles) {
            const size_t islandIdx = prevGroup2Islands[0];
            const RoundlyShapeRect& island = previous->shapes[islandIdx].shape;
            TapMotionElement element{};
            element.token = cur.token;
            element.role = cur.role;
            element.to = anim_sync::RectF{ cur.shape.x, cur.shape.y, cur.shape.w, cur.shape.h };
            element.toShape = cur.shape;
            element.hasToShape = true;
            element.fromShape = tap_island_droplet_segment(
                island, static_cast<size_t>(splitOrder), curGroup2Circles.size(), island.flags);
            element.hasFromShape = true;
            element.cornerRadius = cur.shape.cornerRadius;
            element.squircleExp = cur.shape.squircleExp;
            element.action = MotionAction::Morph;
            candidates.push_back(element);
            continue;
        }
        int exact = -1;
        if (previous != nullptr) {
            for (size_t i = 0; i < previous->shapes.size(); ++i) {
                if (!previousUsed[i] && previous->shapes[i].token == cur.token) {
                    exact = static_cast<int>(i);
                    break;
                }
            }
        }
        int best = -1;
        float bestOverlap = 0.0f;
        float secondOverlap = 0.0f;
        if (exact < 0 && previous != nullptr) {
            for (size_t i = 0; i < previous->shapes.size(); ++i) {
                if (previousUsed[i] || previous->shapes[i].token == 0u ||
                    previous->shapes[i].role != cur.role) {
                    continue;
                }
                const auto& prevShape = previous->shapes[i].shape;
                const float overlap = tap_rect_overlap_ratio(
                    prevShape.x, prevShape.y, prevShape.w, prevShape.h,
                    cur.shape.x, cur.shape.y, cur.shape.w, cur.shape.h);
                if (overlap > bestOverlap) {
                    secondOverlap = bestOverlap;
                    bestOverlap = overlap;
                    best = static_cast<int>(i);
                } else if (overlap > secondOverlap) {
                    secondOverlap = overlap;
                }
            }
        }

        TapMotionElement element{};
        element.token = cur.token;
        element.role = cur.role;
        element.to = anim_sync::RectF{ cur.shape.x, cur.shape.y, cur.shape.w, cur.shape.h };
        element.toShape = cur.shape;
        element.hasToShape = true;
        element.cornerRadius = cur.shape.cornerRadius;
        element.squircleExp = cur.shape.squircleExp;
        if (exact >= 0) {
            previousUsed[static_cast<size_t>(exact)] = true;
            const RoundlyShapeRect& prevShape = previous->shapes[static_cast<size_t>(exact)].shape;
            element.fromShape = prevShape;
            element.hasFromShape = true;
            const bool boundaryMorph =
                tap_shape_is_island_boundary(prevShape) && tap_shape_is_island_boundary(cur.shape) &&
                !motion_shape_rect_equal(prevShape, cur.shape);
            element.action = boundaryMorph ? MotionAction::Morph : MotionAction::Move;
        } else if (best >= 0 && bestOverlap >= 0.20f) {
            previousUsed[static_cast<size_t>(best)] = true;
            const RoundlyShapeRect& prevShape = previous->shapes[static_cast<size_t>(best)].shape;
            element.fromShape = prevShape;
            element.hasFromShape = true;
            const bool crossElementIsland =
                tap_shape_is_individual_element(prevShape) != tap_shape_is_individual_element(cur.shape) ||
                tap_shape_is_island_boundary(prevShape) != tap_shape_is_island_boundary(cur.shape);
            if (crossElementIsland) {
                element.action = MotionAction::Morph;
            } else {
                element.action = (secondOverlap > 0.0f && std::fabs(secondOverlap - bestOverlap) <= 0.05f)
                    ? MotionAction::Dissolve : MotionAction::Move;
            }
        } else {
            element.action = MotionAction::Appear;
        }
        candidates.push_back(element);
    }

    if (previous != nullptr) {
        for (size_t i = 0; i < previous->shapes.size(); ++i) {
            const auto& prev = previous->shapes[i];
            if (previousUsed[i] || prev.token == 0u || prev.role == 0u ||
                prev.role >= static_cast<uint32_t>(MotionRole::Count) ||
                !motion_shape_is_valid(prev.shape) || prev.shape.w <= 0.5f || prev.shape.h <= 0.5f) {
                continue;
            }
            // R14-W3: individual element contours (Circles) close synchronously with
            // glyph loss / slot collapse. Never emit a trailing element Remove record
            // that would keep an empty orb alive after the glyph is gone.
            if (tap_shape_is_individual_element(prev.shape)) {
                continue;
            }
            // A departing contour must never overlap or slice StartButton.
            if (tap_rect_overlaps_start_button(prev.shape, presentStartButtons)) {
                continue;
            }
            // Island/background group removal: anchored at the last valid slot center.
            const RoundlyShapeRect scaledTo = motion_shape_scaled_about_center(
                prev.shape, anim_sync::kT1RemoveScaleTo);
            TapMotionElement element{};
            element.token = prev.token;
            element.role = prev.role;
            element.to = anim_sync::RectF{ scaledTo.x, scaledTo.y, scaledTo.w, scaledTo.h };
            element.fromShape = prev.shape;
            element.toShape = scaledTo;
            element.hasFromShape = true;
            element.hasToShape = true;
            element.cornerRadius = scaledTo.cornerRadius;
            element.squircleExp = scaledTo.squircleExp;
            element.action = MotionAction::Remove;
            candidates.push_back(element);
        }
    }

    if (candidates.size() > kMotionMaxPlanRecords) {
        const RoundlyShapeRect from = previous ? tap_layout_union_shape(previous->frame) : RoundlyShapeRect{};
        const RoundlyShapeRect to = tap_layout_union_shape(current.frame);
        TapMotionElement fallback{};
        fallback.token = tap_layout_group_token(monitorKey, 0u);
        fallback.role = static_cast<uint32_t>(MotionRole::Background);
        fallback.from = anim_sync::RectF{ from.x, from.y, from.w, from.h };
        fallback.to = anim_sync::RectF{ to.x, to.y, to.w, to.h };
        fallback.fromShape = from;
        fallback.toShape = to;
        fallback.hasFromShape = previous != nullptr && previous->frame.shapeCount > 0u;
        fallback.hasToShape = true;
        fallback.action = fallback.hasFromShape ? MotionAction::Dissolve
            : ((to.w > 0.5f && to.h > 0.5f) ? MotionAction::Appear : MotionAction::None);
        candidates.clear();
        if (fallback.action != MotionAction::None) candidates.push_back(fallback);
    }
    std::vector<RoundlyMotionPlanRecord> records = build_tap_motion_plan_records(candidates);
    if (staticGeometry) {
        // T2/T3 silhouette must match the TAP clip immediately. Presence still
        // animates through MotionAction, but geometry has zero delta.
        for (auto& record : records) {
            record.from = record.to;
        }
    }
    return records;
}

inline uint64_t motion_plan_records_signature(const std::vector<RoundlyMotionPlanRecord>& records) noexcept {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&h](uint64_t v) noexcept {
        for (int i = 0; i < 8; ++i) {
            h ^= (v >> (i * 8)) & 0xFFu;
            h *= 1099511628211ull;
        }
    };
    for (const auto& r : records) {
        mix(r.token);
        mix(r.role);
        mix(r.action);
        const float vals[] = {
            r.from.x, r.from.y, r.from.w, r.from.h, r.from.cornerRadius, r.from.squircleExp,
            r.to.x, r.to.y, r.to.w, r.to.h, r.to.cornerRadius, r.to.squircleExp
        };
        for (float f : vals) {
            uint32_t bits = 0u;
            static_assert(sizeof(bits) == sizeof(f), "float size");
            std::memcpy(&bits, &f, sizeof(bits));
            mix(bits);
        }
        mix(r.from.groupId);
        mix(r.from.flags);
        mix(r.to.groupId);
        mix(r.to.flags);
    }
    return h;
}

// P2-3: true when every record is already at its final geometry (from == to within
// 0.25 px on x/y/w/h/cornerRadius) and no shape appears or disappears.
inline bool motion_shape_rect_close(
    const RoundlyShapeRect& a,
    const RoundlyShapeRect& b,
    float tolerancePx = 0.25f) noexcept {
    return std::fabs(a.x - b.x) < tolerancePx &&
           std::fabs(a.y - b.y) < tolerancePx &&
           std::fabs(a.w - b.w) < tolerancePx &&
           std::fabs(a.h - b.h) < tolerancePx &&
           std::fabs(a.cornerRadius - b.cornerRadius) < tolerancePx;
}

inline bool motion_plan_records_are_static_noop(
    const std::vector<RoundlyMotionPlanRecord>& records) noexcept {
    if (records.empty()) {
        return true;
    }
    for (const auto& r : records) {
        if (r.action == static_cast<uint32_t>(MotionAction::Appear) ||
            r.action == static_cast<uint32_t>(MotionAction::Remove)) {
            return false;
        }
        if (!motion_shape_rect_close(r.from, r.to, 0.25f)) {
            return false;
        }
    }
    return true;
}

inline std::vector<anim_sync::RectF> tap_collect_protected_boxes(
    const std::vector<MeasuredElement>& elements,
    const RoundlyLayoutFrame* clipFrame = nullptr) {
    auto inside_window = [&](const anim_sync::RectF& box) {
        if (clipFrame == nullptr || !box.valid()) return true;
        const float winW = static_cast<float>(clipFrame->widthPx);
        const float winH = static_cast<float>(clipFrame->heightPx);
        if (!(winW > 0.0f && winH > 0.0f)) return true;
        // Visible but parked far offscreen (e.g. XAML recycle pool) or transiently
        // sliding past the taskbar window edge (Win11 native icon open/close) is not
        // part of the settled taskbar layout and must not fail protected-span coverage.
        // On-window boxes stay protected even if they fall between island shapes.
        constexpr float kEdgeTolerancePx = 1.5f;
        return box.x >= -kEdgeTolerancePx && box.y >= -kEdgeTolerancePx &&
               box.x + box.w <= winW + kEdgeTolerancePx &&
               box.y + box.h <= winH + kEdgeTolerancePx;
    };
    std::vector<anim_sync::RectF> boxes;
    boxes.reserve(elements.size() * 2u);
    for (const auto& element : elements) {
        if (!element.visible) continue;
        // ShowDesktop is a full-width window-edge strip without content/chrome; its
        // rectangle is not an island-contained glyph and is skipped like FITCHECK.
        if (element.kind == TaskbarElementKind::ShowDesktop) continue;
        if (element.content.valid()) {
            const anim_sync::RectF box{
                element.content.x, element.content.y, element.content.w, element.content.h };
            if (inside_window(box)) boxes.push_back(box);
        }
        if (element.chrome.valid()) {
            const anim_sync::RectF box{
                element.chrome.x, element.chrome.y, element.chrome.w, element.chrome.h };
            if (inside_window(box)) boxes.push_back(box);
        }
    }
    return boxes;
}

inline const RoundlyShapeRect* tap_best_shape_for_protected_box(
    const RoundlyShapeRect* shapes,
    size_t count,
    const anim_sync::RectF& box) noexcept {
    if (shapes == nullptr || !box.valid()) return nullptr;
    const RoundlyShapeRect* best = nullptr;
    float bestOverlap = 0.0f;
    float bestDistance = std::numeric_limits<float>::max();
    const float boxCx = box.x + box.w * 0.5f;
    const float boxCy = box.y + box.h * 0.5f;
    for (size_t i = 0; i < count; ++i) {
        const auto& shape = shapes[i];
        if (!motion_shape_is_valid(shape) || shape.w <= 0.5f || shape.h <= 0.5f) continue;
        const float overlap = tap_rect_overlap_ratio(
            shape.x, shape.y, shape.w, shape.h, box.x, box.y, box.w, box.h);
        const float dx = boxCx - (shape.x + shape.w * 0.5f);
        const float dy = boxCy - (shape.y + shape.h * 0.5f);
        const float distance = dx * dx + dy * dy;
        if (overlap > bestOverlap || (overlap == bestOverlap && distance < bestDistance)) {
            bestOverlap = overlap;
            bestDistance = distance;
            best = &shapes[i];
        }
    }
    return bestOverlap > 0.0f ? best : nullptr;
}

inline bool tap_motion_sample_covers_protected_boxes(
    const MotionSample& sample,
    const RoundlyLayoutFrame& clipFrame,
    const std::vector<anim_sync::RectF>& protectedBoxes,
    float tolerancePx = 1.5f) noexcept {
    RoundlyShapeRect sampledShapes[kMotionMaxPlanRecords]{};
    const uint32_t sampledCount = (std::min)(sample.count, static_cast<uint32_t>(kMotionMaxPlanRecords));
    for (uint32_t i = 0; i < sampledCount; ++i) {
        sampledShapes[i] = sample.shapes[i].shape;
    }
    for (const auto& box : protectedBoxes) {
        const auto* sampled = tap_best_shape_for_protected_box(
            sampledShapes, sampledCount, box);
        const auto* clipped = tap_best_shape_for_protected_box(
            clipFrame.shapes, (std::min)(clipFrame.shapeCount, static_cast<uint32_t>(kMaxShapes)), box);
        if (sampled == nullptr || clipped == nullptr ||
            !anim_sync::fitcheck_box_within_shape(
                box, anim_sync::RectF{ sampled->x, sampled->y, sampled->w, sampled->h },
                tolerancePx, 1.0f) ||
            !anim_sync::fitcheck_box_within_shape(
                box, anim_sync::RectF{ clipped->x, clipped->y, clipped->w, clipped->h },
                tolerancePx, 1.0f)) {
            return false;
        }
    }
    return true;
}

inline bool tap_motion_plan_covers_protected_boxes(
    const std::vector<RoundlyMotionPlanRecord>& records,
    uint32_t durationMs,
    const RoundlyLayoutFrame& clipFrame,
    const std::vector<anim_sync::RectF>& protectedBoxes,
    float tolerancePx = 1.5f,
    bool finalOnly = false) {
    if (protectedBoxes.empty()) return true;
    if (records.empty() || records.size() > kMotionMaxPlanRecords) return false;
    RoundlyMotionPlanHeader header{};
    header.monitorKey = clipFrame.monitorIndex != 0u ? clipFrame.monitorIndex : 1u;
    header.epoch = 1u;
    header.generation = 1u;
    header.durationMs = (std::max)(1u, durationMs);
    header.count = static_cast<uint32_t>(records.size());
    header.transitionId = 1u;
    header.startQpc = 0u;
    auto sampler = std::make_unique<MotionSampler>();
    const uint64_t qpcHz = 1000u;
    if (!sampler->submit(header, records.data(), 0u, qpcHz, true)) return false;
    const uint32_t totalMs = motion_plan_total_duration_ms(header, records.data(), header.count);
    auto sampleBuf = std::make_unique<MotionSample>();
    if (finalOnly) {
        const uint64_t nowQpc = motion_ms_to_qpc(totalMs, qpcHz);
        *sampleBuf = sampler->sample(nowQpc);
        return tap_motion_sample_covers_protected_boxes(
            *sampleBuf, clipFrame, protectedBoxes, tolerancePx);
    }
    for (uint32_t percent : { 0u, 25u, 50u, 75u, 100u }) {
        const uint64_t nowQpc = motion_ms_to_qpc(
            (totalMs * percent) / 100u, qpcHz);
        *sampleBuf = sampler->sample(nowQpc);
        if (!tap_motion_sample_covers_protected_boxes(
                *sampleBuf, clipFrame, protectedBoxes, tolerancePx)) {
            return false;
        }
    }
    return true;
}

// Interaction safety (HRGN): conservative protected hit-test region built only from
// committed geometry plus protected element boxes. It is independent of transient
// visual fade/morph, so hit-testing never follows an intermediate sampled contour.
inline RoundlyLayoutFrame tap_build_interaction_region(
    const RoundlyLayoutFrame& committed,
    const std::vector<anim_sync::RectF>& protectedBoxes) noexcept {
    RoundlyLayoutFrame region = committed;
    for (const auto& box : protectedBoxes) {
        if (!box.valid()) continue;
        const float x = (std::max)(box.x, 0.0f);
        const float y = (std::max)(box.y, 0.0f);
        const float right = (std::min)(box.x + box.w, static_cast<float>(region.widthPx));
        const float bottom = (std::min)(box.y + box.h, static_cast<float>(region.heightPx));
        if (right <= x || bottom <= y) continue;
        bool covered = false;
        for (uint32_t i = 0; i < region.shapeCount; ++i) {
            const auto& s = region.shapes[i];
            if (x >= s.x && y >= s.y && right <= s.x + s.w && bottom <= s.y + s.h) {
                covered = true;
                break;
            }
        }
        if (covered) continue;
        // Keep disjoint controls separate. At the wire cap expand the closest
        // existing contour, never discard an already committed target.
        if (region.shapeCount < kMaxShapes) {
            const uint32_t i = region.shapeCount++;
            region.shapes[i] = { x, y, right - x, bottom - y, 0.0f, 2.0f,
                                 0x80000000u + i, kShapeFlagNoBleed | kShapeFlagElement };
        } else {
            auto* best = region.shapes;
            float cost = (std::numeric_limits<float>::max)();
            for (auto& s : region.shapes) {
                const float extra = ((std::max)(s.x + s.w, right) - (std::min)(s.x, x)) *
                                    ((std::max)(s.y + s.h, bottom) - (std::min)(s.y, y)) - s.w * s.h;
                if (extra < cost) { cost = extra; best = &s; }
            }
            const float x1 = (std::max)(best->x + best->w, right);
            const float y1 = (std::max)(best->y + best->h, bottom);
            best->x = (std::min)(best->x, x);
            best->y = (std::min)(best->y, y);
            best->w = x1 - best->x;
            best->h = y1 - best->y;
        }
    }
    return region;
}

inline bool tap_element_ready_for_layout(
    const MeasuredElement& element, bool circles, anim_sync::GlyphVisibility glyph) noexcept {
    return anim_sync::element_visible_for_layout(
        element.visible,
        element.w > 0.5f && element.h > 0.5f,
        element.content.valid(),
        element.kind == TaskbarElementKind::AppButton,
        circles,
        glyph);
}

// Per-monitor epoch/generation/transition ordering for MotionPlan emission.
class TapMotionPlanState {
public:
    struct MonitorPlanState {
        uint32_t generation = 0u;
        uint64_t lastTransitionId = 0u;
        uint64_t lastSignature = 0u;
        uint64_t lastStartQpc = 0u;
        bool hasPlan = false;
    };

    explicit TapMotionPlanState(uint32_t epoch = 1u) noexcept
        : epoch_(epoch == 0u ? 1u : epoch) {}

    void reset(uint32_t epoch = 1u) noexcept {
        epoch_ = (epoch == 0u) ? 1u : epoch;
        monitors_.clear();
    }

    void new_epoch() noexcept {
        ++epoch_;
        if (epoch_ == 0u) epoch_ = 1u;
        monitors_.clear();
    }

    uint32_t epoch() const noexcept { return epoch_; }

    uint32_t generation_for(uint32_t monitorKey) const noexcept {
        auto it = monitors_.find(monitorKey);
        return (it == monitors_.end()) ? 0u : it->second.generation;
    }

    uint64_t last_transition_for(uint32_t monitorKey) const noexcept {
        auto it = monitors_.find(monitorKey);
        return (it == monitors_.end()) ? 0ull : it->second.lastTransitionId;
    }

    uint64_t last_start_qpc_for(uint32_t monitorKey) const noexcept {
        auto it = monitors_.find(monitorKey);
        return (it == monitors_.end()) ? 0ull : it->second.lastStartQpc;
    }

    bool plan_needed(uint32_t monitorKey, uint64_t transitionId,
                     const std::vector<RoundlyMotionPlanRecord>& records) const noexcept {
        if (monitorKey == 0u || transitionId == 0u || records.empty() ||
            records.size() > kMotionMaxPlanRecords) {
            return false;
        }
        auto it = monitors_.find(monitorKey);
        if (it == monitors_.end() || !it->second.hasPlan) return true;
        if (transitionId == it->second.lastTransitionId) return false;
        return true;
    }

    bool build_plan(
        uint32_t monitorKey,
        uint64_t transitionId,
        uint32_t durationMs,
        uint64_t startQpc,
        const std::vector<RoundlyMotionPlanRecord>& records,
        RoundlyMotionPlanHeader& outHeader,
        std::vector<RoundlyMotionPlanRecord>& outRecords,
        uint32_t planFlags = 0u) noexcept {
        outRecords.clear();
        if (!plan_needed(monitorKey, transitionId, records)) return false;
        MonitorPlanState& st = monitors_[monitorKey];
        if (st.hasPlan && transitionId == st.lastTransitionId) return false;
        const uint64_t sig = motion_plan_records_signature(records);
        RoundlyMotionPlanHeader h{};
        h.monitorKey = monitorKey;
        h.epoch = epoch_;
        h.generation = st.generation + 1u;
        if (h.generation == 0u) h.generation = 1u;
        h.durationMs = std::clamp(durationMs, kMotionPlanDurationMinMs, kMotionPlanDurationMaxMs);
        h.count = static_cast<uint32_t>(std::min<size_t>(records.size(), kMotionMaxPlanRecords));
        h.flags = planFlags & kMotionPlanKnownFlags;
        h.transitionId = transitionId;
        h.startQpc = startQpc;
        outRecords.assign(records.begin(), records.begin() + h.count);
        if (!is_valid_motion_plan(h, outRecords.data(), motion_plan_wire_size(h.count))) {
            return false;
        }
        st.generation = h.generation;
        st.lastTransitionId = transitionId;
        st.lastSignature = sig;
        st.lastStartQpc = startQpc;
        st.hasPlan = true;
        outHeader = h;
        return true;
    }

private:
    uint32_t epoch_ = 1u;
    std::unordered_map<uint32_t, MonitorPlanState> monitors_;
};

// Capability gate for TAP -> daemon motion traffic. Failures disable the channel until
// the next explicit reconnect/attach signal, with a finite cooldown so a transient
// negotiation failure self-heals instead of becoming an absorbing lockout.
class TapMotionChannel {
public:
    static constexpr uint32_t kMaxNegotiationAttempts = 4u;
    static constexpr uint64_t kFailureCooldownMs = 2000ull;

    void reset_for_reconnect() noexcept {
        enabled_ = false;
        failed_ = false;
        negotiating_ = false;
        flags_ = 0u;
        attempts_ = 0u;
        lastFailureMs_ = 0u;
    }

    bool begin_negotiation(uint64_t nowMs = 0u) noexcept {
        if (enabled_ || negotiating_) return false;
        if (attempts_ >= kMaxNegotiationAttempts) {
            if (!recover_if_cooldown_elapsed(nowMs)) return false;
        }
        failed_ = false;
        negotiating_ = true;
        return true;
    }

    bool negotiation_pending() const noexcept { return negotiating_; }
    bool failed() const noexcept { return failed_; }
    bool enabled() const noexcept { return enabled_; }
    uint32_t flags() const noexcept { return flags_; }
    uint32_t attempts() const noexcept { return attempts_; }
    uint64_t last_failure_ms() const noexcept { return lastFailureMs_; }
    bool can_retry(uint64_t nowMs = 0u) noexcept {
        if (enabled_ || negotiating_) return false;
        if (attempts_ >= kMaxNegotiationAttempts) {
            return recover_if_cooldown_elapsed(nowMs);
        }
        return true;
    }

    void on_caps_response(
        bool transportOk,
        bool validCaps,
        const RoundlyMotionCapsPayload& caps,
        uint64_t nowMs = 0u) noexcept {
        negotiating_ = false;
        if (transportOk && validCaps && is_valid_motion_caps_payload(caps) &&
            (caps.flags & kMotionCapsKnownFlags) != 0u) {
            enabled_ = true;
            failed_ = false;
            flags_ = caps.flags;
            attempts_ = 0u;
            lastFailureMs_ = 0u;
            return;
        }
        enabled_ = false;
        failed_ = true;
        flags_ = 0u;
        lastFailureMs_ = nowMs;
        if (attempts_ < kMaxNegotiationAttempts) ++attempts_;
    }

    void on_send_failure(uint64_t nowMs = 0u) noexcept {
        enabled_ = false;
        failed_ = true;
        negotiating_ = false;
        flags_ = 0u;
        lastFailureMs_ = nowMs;
        if (attempts_ < kMaxNegotiationAttempts) ++attempts_;
    }

    bool can_send_plan() const noexcept { return enabled_ && (flags_ & kMotionCapsFlagPlan) != 0u; }
    bool can_send_pointer() const noexcept { return enabled_ && (flags_ & kMotionCapsFlagPointer) != 0u; }
    bool can_send_surface() const noexcept { return enabled_ && (flags_ & kMotionCapsFlagSurface) != 0u; }

private:
    bool recover_if_cooldown_elapsed(uint64_t nowMs) noexcept {
        if (nowMs == 0u || lastFailureMs_ == 0u) return false;
        if (nowMs < lastFailureMs_ + kFailureCooldownMs) return false;
        attempts_ = 0u;
        failed_ = false;
        lastFailureMs_ = 0u;
        return true;
    }

    bool enabled_ = false;
    bool failed_ = false;
    bool negotiating_ = false;
    uint32_t flags_ = 0u;
    uint32_t attempts_ = 0u;
    uint64_t lastFailureMs_ = 0u;
};

// Surface v2 delivery state machine. Bound (TransferSurfaceV2) and presented
// (PresentedSurface) records are tracked independently per monitor so the two
// messages may arrive in any order. Dedup is strictly by
// (workerEpoch, monitorKey, surfaceGeneration, transferSerial); a raw numeric
// HANDLE is never used for identity because Windows reuses handle values after
// CloseHandle. Readiness is independent of MotionCaps/MotionPlan/Animations.
enum class TapSurfaceV2TransferDisposition : uint32_t {
    AcceptedPending = 0u,
    DuplicateSameSerial = 1u,
    RedundantNewHandle = 2u,
    RejectedStale = 3u,
    RejectedInvalid = 4u,
    AlreadyReleased = 5u
};

struct TapSurfaceV2TransferResult {
    TapSurfaceV2TransferDisposition disposition = TapSurfaceV2TransferDisposition::RejectedInvalid;
    bool closeCandidate = false;
    bool closePreviousPending = false;
    uint64_t previousPendingHandleValue = 0ull;
    bool epochChanged = false;
    bool stateChanged = false;
};

enum class TapSurfaceV2PresentResult : uint32_t {
    Accepted = 0u,
    Duplicate = 1u,
    RejectedStale = 2u,
    RejectedInvalid = 3u
};

struct TapSurfaceV2CancelResult {
    bool owned = false;
    bool closePendingHandle = false;
    bool unbindActiveSurface = false;
    uint64_t pendingHandleValue = 0ull;
};

class TapSurfaceV2Tracker {
public:
    static constexpr size_t kRetiredEpochCapacity = 16u;
    static constexpr size_t kRecentTransferCapacity = 32u;
    static constexpr size_t kClosedHandleCapacity = 32u;

    void reset() noexcept {
        activeWorkerEpoch_ = 0u;
        retiredEpochs_.clear();
        retiredEpochSet_.clear();
        closedOwnedHandles_.clear();
        monitors_.clear();
    }

    bool has_monitor(uint32_t monitorKey) const noexcept {
        if (monitorKey == 0u) return false;
        auto it = monitors_.find(monitorKey);
        return it != monitors_.end() && it->second.tracked;
    }

    uint64_t active_worker_epoch() const noexcept { return activeWorkerEpoch_; }

    bool bound_key(
        uint32_t monitorKey,
        SurfaceKey& outKey,
        uint32_t* outWidthPx = nullptr,
        uint32_t* outHeightPx = nullptr) const noexcept {
        auto it = monitors_.find(monitorKey);
        if (it == monitors_.end() || !it->second.tracked || it->second.epoch != activeWorkerEpoch_ ||
            !it->second.hasBound) {
            return false;
        }
        outKey = it->second.boundKey;
        if (outWidthPx) *outWidthPx = it->second.boundWidthPx;
        if (outHeightPx) *outHeightPx = it->second.boundHeightPx;
        return true;
    }

    bool pending_transfer(
        uint32_t monitorKey,
        SurfaceKey* outKey = nullptr,
        uint64_t* outTransferSerial = nullptr,
        uint64_t* outHandleValue = nullptr,
        uint32_t* outWidthPx = nullptr,
        uint32_t* outHeightPx = nullptr) const noexcept {
        auto it = monitors_.find(monitorKey);
        if (it == monitors_.end() || !it->second.tracked || it->second.epoch != activeWorkerEpoch_ ||
            !it->second.hasPendingTransfer) {
            return false;
        }
        const MonitorState& s = it->second;
        if (outKey) *outKey = s.pendingKey;
        if (outTransferSerial) *outTransferSerial = s.pendingTransferSerial;
        if (outHandleValue) *outHandleValue = s.pendingHandleValue;
        if (outWidthPx) *outWidthPx = s.pendingWidthPx;
        if (outHeightPx) *outHeightPx = s.pendingHeightPx;
        return true;
    }

    bool has_presented(uint32_t monitorKey) const noexcept {
        auto it = monitors_.find(monitorKey);
        return it != monitors_.end() && it->second.tracked &&
            it->second.epoch == activeWorkerEpoch_ && it->second.hasPresented;
    }

    bool is_ready_for_display(
        uint32_t monitorKey,
        uint32_t expectedWidthPx = 0u,
        uint32_t expectedHeightPx = 0u) const noexcept {
        if (monitorKey == 0u) return false;
        auto it = monitors_.find(monitorKey);
        if (it == monitors_.end()) return false;
        const MonitorState& s = it->second;
        if (!s.tracked || s.epoch != activeWorkerEpoch_ || !s.hasBound || !s.hasPresented) {
            return false;
        }
        return are_surface_v2_records_compatible(
            s.boundKey, s.boundWidthPx, s.boundHeightPx, s.presented,
            expectedWidthPx, expectedHeightPx);
    }

    TapSurfaceV2TransferResult on_transfer_v2(
        const RoundlySurfaceTransferV2Payload& p,
        bool hasLiveBoundSurface) noexcept {
        TapSurfaceV2TransferResult out{};
        if (!is_valid_surface_transfer_v2_payload(p)) {
            out.disposition = TapSurfaceV2TransferDisposition::RejectedInvalid;
            return out;
        }
        const EpochAdmit admit = admit_epoch(p.key.workerEpoch);
        if (admit == EpochAdmit::RejectedRetired || admit == EpochAdmit::RejectedStale) {
            if (has_closed_owned_handle(p.key.monitorKey, p.surfaceHandleValue)) {
                out.disposition = TapSurfaceV2TransferDisposition::AlreadyReleased;
                return out;
            }
            out.disposition = TapSurfaceV2TransferDisposition::RejectedStale;
            return out;
        }
        out.epochChanged = (admit == EpochAdmit::AcceptedNew);
        MonitorState& s = ensure_monitor(p.key.monitorKey);
        const TransferTuple tuple{ p.key, p.transferSerial };
        if (contains_tuple(s.acceptedTransfers, tuple)) {
            out.disposition = TapSurfaceV2TransferDisposition::DuplicateSameSerial;
            return out;
        }
        if (contains_tuple(s.staleTransfers, tuple)) {
            if (has_closed_owned_handle(p.key.monitorKey, p.surfaceHandleValue)) {
                out.disposition = TapSurfaceV2TransferDisposition::AlreadyReleased;
                return out;
            }
            out.disposition = TapSurfaceV2TransferDisposition::RejectedStale;
            return out;
        }
        const bool staleGen = p.key.surfaceGeneration < s.highestKnownGeneration;
        const bool staleSerial =
            p.key.surfaceGeneration == s.highestKnownGeneration &&
            s.highestTransferSerial != 0ull &&
            p.transferSerial <= s.highestTransferSerial;
        if (staleGen || staleSerial) {
            if (has_closed_owned_handle(p.key.monitorKey, p.surfaceHandleValue)) {
                out.disposition = TapSurfaceV2TransferDisposition::AlreadyReleased;
                return out;
            }
            record_tuple(s.staleTransfers, tuple);
            out.disposition = TapSurfaceV2TransferDisposition::RejectedStale;
            return out;
        }
        if (p.key.surfaceGeneration > s.highestKnownGeneration) {
            s.highestKnownGeneration = p.key.surfaceGeneration;
        }
        if (p.transferSerial > s.highestTransferSerial) {
            s.highestTransferSerial = p.transferSerial;
        }

        if (s.hasBound && surface_keys_equal(s.boundKey, p.key) &&
            s.boundWidthPx == p.widthPx && s.boundHeightPx == p.heightPx &&
            hasLiveBoundSurface) {
            record_tuple(s.acceptedTransfers, tuple);
            out.disposition = TapSurfaceV2TransferDisposition::RedundantNewHandle;
            const bool candidateIsPending =
                s.hasPendingTransfer && s.pendingHandleValue == p.surfaceHandleValue;
            out.closeCandidate = !candidateIsPending;
            if (out.closeCandidate) {
                record_closed_owned_handle(p.key.monitorKey, p.surfaceHandleValue);
            }
            out.stateChanged = false;
            return out;
        }

        if (s.hasPendingTransfer && s.pendingHandleValue != 0ull &&
            s.pendingHandleValue != p.surfaceHandleValue) {
            out.closePreviousPending = true;
            out.previousPendingHandleValue = s.pendingHandleValue;
            record_closed_owned_handle(p.key.monitorKey, s.pendingHandleValue);
        }
        s.hasPendingTransfer = true;
        s.pendingKey = p.key;
        s.pendingTransferSerial = p.transferSerial;
        s.pendingHandleValue = p.surfaceHandleValue;
        s.pendingWidthPx = p.widthPx;
        s.pendingHeightPx = p.heightPx;
        record_tuple(s.acceptedTransfers, tuple);
        out.disposition = TapSurfaceV2TransferDisposition::AcceptedPending;
        out.stateChanged = true;
        return out;
    }

    bool on_invalidated(const RoundlyPresentedSurfacePayload& p, bool* outEpochChanged = nullptr) noexcept {
        if (outEpochChanged) *outEpochChanged = false;
        if (!is_presented_surface_invalidated(p)) {
            return false;
        }
        if (activeWorkerEpoch_ != 0ull) {
            if (p.key.workerEpoch < activeWorkerEpoch_ ||
                retiredEpochSet_.find(p.key.workerEpoch) != retiredEpochSet_.end()) {
                return false;
            }
            if (p.key.workerEpoch > activeWorkerEpoch_) {
                const EpochAdmit admit = admit_epoch(p.key.workerEpoch);
                if (outEpochChanged) *outEpochChanged = (admit == EpochAdmit::AcceptedNew);
            }
        }
        auto it = monitors_.find(p.key.monitorKey);
        if (it == monitors_.end() || !it->second.tracked) {
            return true;
        }
        MonitorState& s = it->second;
        if (p.key.surfaceGeneration == 0ull || p.key.surfaceGeneration >= s.highestKnownGeneration) {
            s.hasPresented = false;
            s.presented = {};
            if (p.key.surfaceGeneration == 0ull ||
                (s.hasBound && p.key.surfaceGeneration >= s.boundKey.surfaceGeneration)) {
                if (s.hasBound && s.boundHandleValue != 0ull) {
                    record_closed_owned_handle(p.key.monitorKey, s.boundHandleValue);
                }
                s.hasBound = false;
                s.boundKey = {};
                s.boundWidthPx = 0u;
                s.boundHeightPx = 0u;
                s.boundTransferSerial = 0ull;
                s.boundHandleValue = 0ull;
            }
        }
        return true;
    }

    TapSurfaceV2PresentResult on_presented(
        const RoundlyPresentedSurfacePayload& p,
        bool* outEpochChanged = nullptr) noexcept {
        if (outEpochChanged) *outEpochChanged = false;
        if (!is_valid_presented_surface_payload(p)) {
            return TapSurfaceV2PresentResult::RejectedInvalid;
        }
        const EpochAdmit admit = admit_epoch(p.key.workerEpoch);
        if (admit == EpochAdmit::RejectedRetired || admit == EpochAdmit::RejectedStale) {
            return TapSurfaceV2PresentResult::RejectedStale;
        }
        if (outEpochChanged) *outEpochChanged = (admit == EpochAdmit::AcceptedNew);
        MonitorState& s = ensure_monitor(p.key.monitorKey);
        if (p.key.surfaceGeneration < s.highestKnownGeneration) {
            return TapSurfaceV2PresentResult::RejectedStale;
        }
        if (s.hasPresented) {
            if (is_presented_surface_stale(s.presented, p)) {
                return TapSurfaceV2PresentResult::RejectedStale;
            }
            if (surface_keys_equal(s.presented.key, p.key) &&
                s.presented.presentCount == p.presentCount &&
                s.presented.widthPx == p.widthPx &&
                s.presented.heightPx == p.heightPx &&
                s.presented.layoutSignature == p.layoutSignature &&
                s.presented.configRevision == p.configRevision &&
                s.presented.backdropSource == p.backdropSource &&
                s.presented.flags == p.flags) {
                return TapSurfaceV2PresentResult::Duplicate;
            }
        }
        if (p.key.surfaceGeneration > s.highestKnownGeneration) {
            s.highestKnownGeneration = p.key.surfaceGeneration;
        }
        s.hasPresented = true;
        s.presented = p;
        return TapSurfaceV2PresentResult::Accepted;
    }

    bool mark_bound(
        uint32_t monitorKey,
        const SurfaceKey& key,
        uint64_t transferSerial,
        uint64_t handleValue,
        uint32_t widthPx,
        uint32_t heightPx) noexcept {
        auto it = monitors_.find(monitorKey);
        if (it == monitors_.end()) return false;
        MonitorState& s = it->second;
        if (!s.tracked || s.epoch != activeWorkerEpoch_ || !s.hasPendingTransfer) return false;
        if (!surface_keys_equal(s.pendingKey, key) ||
            s.pendingTransferSerial != transferSerial ||
            s.pendingHandleValue != handleValue) {
            return false;
        }
        s.hasPendingTransfer = false;
        s.pendingKey = {};
        s.pendingTransferSerial = 0ull;
        s.pendingHandleValue = 0ull;
        s.pendingWidthPx = 0u;
        s.pendingHeightPx = 0u;
        if (s.hasBound && s.boundHandleValue != 0ull && s.boundHandleValue != handleValue) {
            record_closed_owned_handle(monitorKey, s.boundHandleValue);
        }
        s.hasBound = true;
        s.boundKey = key;
        s.boundWidthPx = widthPx;
        s.boundHeightPx = heightPx;
        s.boundTransferSerial = transferSerial;
        s.boundHandleValue = handleValue;
        // bind_pending_external_surfaces closes the Win32 HANDLE right after
        // CreateCompositionSurfaceForHandle; record it so stale replays hit AlreadyReleased.
        record_closed_owned_handle(monitorKey, handleValue);
        return true;
    }

    void mark_bind_failed(
        uint32_t monitorKey,
        const SurfaceKey& key,
        uint64_t transferSerial) noexcept {
        auto it = monitors_.find(monitorKey);
        if (it == monitors_.end()) return;
        MonitorState& s = it->second;
        if (!s.hasPendingTransfer || !surface_keys_equal(s.pendingKey, key) ||
            s.pendingTransferSerial != transferSerial) {
            return;
        }
        const uint64_t closedHandle = s.pendingHandleValue;
        s.hasPendingTransfer = false;
        s.pendingKey = {};
        s.pendingTransferSerial = 0ull;
        s.pendingHandleValue = 0ull;
        s.pendingWidthPx = 0u;
        s.pendingHeightPx = 0u;
        record_closed_owned_handle(monitorKey, closedHandle);
        // Keep (key, transferSerial) in acceptedTransfers: bind_pending_external_surfaces
        // closes the Win32 HANDLE on failure, so a lost-Ack retry of the exact same serial
        // must hit DuplicateSameSerial (no double CloseHandle on a potentially reused value),
        // while a new recovery transfer from Render advances transferSerial and binds cleanly.
    }

    TapSurfaceV2CancelResult on_cancel(uint32_t monitorKey, uint64_t handleValue) noexcept {
        TapSurfaceV2CancelResult out{};
        if (monitorKey == 0u || handleValue == 0ull) return out;
        auto it = monitors_.find(monitorKey);
        if (it != monitors_.end() && it->second.tracked &&
            it->second.epoch == activeWorkerEpoch_) {
            MonitorState& s = it->second;
            const bool matchesPending = s.hasPendingTransfer && s.pendingHandleValue == handleValue;
            const bool matchesBound = s.hasBound && s.boundHandleValue == handleValue;
            if (matchesPending || matchesBound) {
                out.owned = true;
                if (matchesPending) {
                    out.closePendingHandle = true;
                    out.pendingHandleValue = s.pendingHandleValue;
                    s.hasPendingTransfer = false;
                    s.pendingKey = {};
                    s.pendingTransferSerial = 0ull;
                    s.pendingHandleValue = 0ull;
                    s.pendingWidthPx = 0u;
                    s.pendingHeightPx = 0u;
                }
                if (matchesBound) {
                    out.unbindActiveSurface = true;
                    s.hasBound = false;
                    s.boundKey = {};
                    s.boundWidthPx = 0u;
                    s.boundHeightPx = 0u;
                    s.boundTransferSerial = 0ull;
                    s.boundHandleValue = 0ull;
                    s.hasPresented = false;
                    s.presented = {};
                }
                consume_closed_owned_handle(monitorKey, handleValue);
                return out;
            }
        }
        // Handle was already accepted and closed by TAP (bind failed, redundant serial, or
        // superseded epoch): confirm single ownership release so Daemon never calls
        // DUPLICATE_CLOSE_SOURCE on a potentially reused handle value in explorer.exe.
        if (consume_closed_owned_handle(monitorKey, handleValue)) {
            out.owned = true;
        }
        return out;
    }

private:
    struct TransferTuple {
        SurfaceKey key{};
        uint64_t transferSerial = 0ull;
    };

    struct MonitorState {
        bool tracked = false;
        uint64_t epoch = 0ull;
        uint64_t highestKnownGeneration = 0ull;
        uint64_t highestTransferSerial = 0ull;

        bool hasPendingTransfer = false;
        SurfaceKey pendingKey{};
        uint64_t pendingTransferSerial = 0ull;
        uint64_t pendingHandleValue = 0ull;
        uint32_t pendingWidthPx = 0u;
        uint32_t pendingHeightPx = 0u;

        bool hasBound = false;
        SurfaceKey boundKey{};
        uint32_t boundWidthPx = 0u;
        uint32_t boundHeightPx = 0u;
        uint64_t boundTransferSerial = 0ull;
        uint64_t boundHandleValue = 0ull;

        bool hasPresented = false;
        RoundlyPresentedSurfacePayload presented{};

        std::deque<TransferTuple> acceptedTransfers;
        std::deque<TransferTuple> staleTransfers;
    };

    enum class EpochAdmit {
        AcceptedSame = 0,
        AcceptedNew = 1,
        RejectedRetired = 2,
        RejectedStale = 3
    };

    static bool tuples_equal(const TransferTuple& a, const TransferTuple& b) noexcept {
        return a.transferSerial == b.transferSerial && surface_keys_equal(a.key, b.key);
    }

    static bool contains_tuple(const std::deque<TransferTuple>& list, const TransferTuple& t) noexcept {
        for (const auto& item : list) {
            if (tuples_equal(item, t)) return true;
        }
        return false;
    }

    static void erase_tuple(std::deque<TransferTuple>& list, const TransferTuple& t) noexcept {
        for (auto it = list.begin(); it != list.end(); ++it) {
            if (tuples_equal(*it, t)) {
                list.erase(it);
                return;
            }
        }
    }

    static void record_tuple(std::deque<TransferTuple>& list, const TransferTuple& t) noexcept {
        if (contains_tuple(list, t)) return;
        list.push_back(t);
        while (list.size() > kRecentTransferCapacity) {
            list.pop_front();
        }
    }

    EpochAdmit admit_epoch(uint64_t workerEpoch) noexcept {
        if (workerEpoch == 0ull) return EpochAdmit::RejectedStale;
        if (activeWorkerEpoch_ == 0ull) {
            activeWorkerEpoch_ = workerEpoch;
            return EpochAdmit::AcceptedNew;
        }
        if (workerEpoch == activeWorkerEpoch_) return EpochAdmit::AcceptedSame;
        if (retiredEpochSet_.find(workerEpoch) != retiredEpochSet_.end()) {
            return EpochAdmit::RejectedRetired;
        }
        if (workerEpoch < activeWorkerEpoch_) return EpochAdmit::RejectedStale;
        retire_active_epoch();
        activeWorkerEpoch_ = workerEpoch;
        for (auto& [monitorKey, state] : monitors_) {
            if (state.hasPendingTransfer && state.pendingHandleValue != 0ull) {
                record_closed_owned_handle(monitorKey, state.pendingHandleValue);
            }
            if (state.hasBound && state.boundHandleValue != 0ull) {
                record_closed_owned_handle(monitorKey, state.boundHandleValue);
            }
            reset_monitor_epoch_state(state, activeWorkerEpoch_);
        }
        return EpochAdmit::AcceptedNew;
    }

    void record_closed_owned_handle(uint32_t monitorKey, uint64_t handleValue) noexcept {
        if (monitorKey == 0u || handleValue == 0ull) return;
        for (const auto& entry : closedOwnedHandles_) {
            if (entry.first == monitorKey && entry.second == handleValue) return;
        }
        closedOwnedHandles_.emplace_back(monitorKey, handleValue);
        while (closedOwnedHandles_.size() > kClosedHandleCapacity) {
            closedOwnedHandles_.pop_front();
        }
    }

    bool has_closed_owned_handle(uint32_t monitorKey, uint64_t handleValue) const noexcept {
        if (monitorKey == 0u || handleValue == 0ull) return false;
        for (const auto& entry : closedOwnedHandles_) {
            if (entry.first == monitorKey && entry.second == handleValue) return true;
        }
        return false;
    }

    bool consume_closed_owned_handle(uint32_t monitorKey, uint64_t handleValue) noexcept {
        for (auto it = closedOwnedHandles_.begin(); it != closedOwnedHandles_.end(); ++it) {
            if (it->first == monitorKey && it->second == handleValue) {
                closedOwnedHandles_.erase(it);
                return true;
            }
        }
        return false;
    }

    void retire_active_epoch() noexcept {
        if (activeWorkerEpoch_ == 0ull) return;
        if (retiredEpochSet_.insert(activeWorkerEpoch_).second) {
            retiredEpochs_.push_back(activeWorkerEpoch_);
            while (retiredEpochs_.size() > kRetiredEpochCapacity) {
                retiredEpochSet_.erase(retiredEpochs_.front());
                retiredEpochs_.pop_front();
            }
        }
    }

    static void reset_monitor_epoch_state(MonitorState& s, uint64_t newEpoch) noexcept {
        const bool wasTracked = s.tracked;
        s = MonitorState{};
        s.tracked = wasTracked;
        s.epoch = newEpoch;
    }

    MonitorState& ensure_monitor(uint32_t monitorKey) noexcept {
        MonitorState& s = monitors_[monitorKey];
        if (!s.tracked || s.epoch != activeWorkerEpoch_) {
            const bool wasTracked = s.tracked;
            s = MonitorState{};
            s.tracked = wasTracked;
            s.epoch = activeWorkerEpoch_;
        }
        s.tracked = true;
        return s;
    }

    uint64_t activeWorkerEpoch_ = 0ull;
    std::deque<uint64_t> retiredEpochs_;
    std::unordered_set<uint64_t> retiredEpochSet_;
    std::deque<std::pair<uint32_t, uint64_t>> closedOwnedHandles_;
    std::unordered_map<uint32_t, MonitorState> monitors_;
};

// TAP-owned bounded pointer FIFO. The shared v1.2 mailbox intentionally keeps only
// the latest payload; v1.3 must preserve phase barriers. Only adjacent Move records
// for the same monitor/epoch/generation may coalesce.
class TapPointerFifo {
public:
    static constexpr size_t kCapacityPerMonitor = 32u;
    static constexpr size_t kDrainBatch = 8u;

    struct Slot {
        std::deque<RoundlyMotionPointerPayload> pending;
        bool wakeQueued = false;
        bool waitingForDown = false;
        uint32_t dropped = 0u;
    };

    void reset() noexcept {
        slots_.clear();
        stopped_ = false;
        wakes_ = 0u;
        overflowCount_ = 0u;
    }

    void stop() noexcept {
        slots_.clear();
        stopped_ = true;
    }

    bool stopped() const noexcept { return stopped_; }
    uint32_t wake_count() const noexcept { return wakes_; }
    uint32_t overflow_count() const noexcept { return overflowCount_; }

    bool post(const RoundlyMotionPointerPayload& p) noexcept {
        if (stopped_ || !is_valid_motion_pointer(p)) return false;
        Slot& slot = slots_[p.monitorKey];
        const auto phase = static_cast<MotionPointerPhase>(p.phase);
        if (slot.waitingForDown && phase != MotionPointerPhase::Down) return false;

        if (!slot.pending.empty() && phase == MotionPointerPhase::Move &&
            static_cast<MotionPointerPhase>(slot.pending.back().phase) == MotionPointerPhase::Move &&
            slot.pending.back().monitorKey == p.monitorKey &&
            slot.pending.back().epoch == p.epoch &&
            slot.pending.back().generation == p.generation) {
            slot.pending.back() = p;
            return false;
        }

        if (slot.pending.size() >= kCapacityPerMonitor) {
            auto middleMove = slot.pending.end();
            for (auto it = slot.pending.begin() + 1; it != slot.pending.end(); ++it) {
                if (static_cast<MotionPointerPhase>(it->phase) == MotionPointerPhase::Move) {
                    middleMove = it;
                    break;
                }
            }
            if (middleMove != slot.pending.end()) {
                slot.pending.erase(middleMove);
                ++slot.dropped;
            } else {
                slot.pending.clear();
                slot.waitingForDown = true;
                ++slot.dropped;
                ++overflowCount_;
                RoundlyMotionPointerPayload cancel = p;
                cancel.phase = static_cast<uint32_t>(MotionPointerPhase::Cancel);
                cancel.xPx = 0.0f;
                cancel.yPx = 0.0f;
                slot.pending.push_back(cancel);
                if (phase != MotionPointerPhase::Down) {
                    if (!slot.wakeQueued) {
                        slot.wakeQueued = true;
                        ++wakes_;
                        return true;
                    }
                    return false;
                }
            }
        }

        if (phase == MotionPointerPhase::Down) slot.waitingForDown = false;
        slot.pending.push_back(p);
        if (!slot.wakeQueued) {
            slot.wakeQueued = true;
            ++wakes_;
            return true;
        }
        return false;
    }

    bool has_pending(uint32_t monitorKey) const noexcept {
        auto it = slots_.find(monitorKey);
        return it != slots_.end() && !it->second.pending.empty();
    }

    size_t take_batch(uint32_t monitorKey, RoundlyMotionPointerPayload* out, size_t capacity) noexcept {
        auto it = slots_.find(monitorKey);
        if (it == slots_.end() || it->second.pending.empty() || out == nullptr || capacity == 0u) {
            return 0u;
        }
        Slot& slot = it->second;
        const size_t count = std::min(capacity, slot.pending.size());
        for (size_t i = 0; i < count; ++i) {
            out[i] = slot.pending.front();
            slot.pending.pop_front();
        }
        if (slot.pending.empty()) slot.wakeQueued = false;
        return count;
    }

    bool rearm_wake(uint32_t monitorKey) noexcept {
        auto it = slots_.find(monitorKey);
        if (it == slots_.end() || it->second.pending.empty()) {
            if (it != slots_.end()) it->second.wakeQueued = false;
            return false;
        }
        it->second.wakeQueued = false;
        return true;
    }

    size_t pending_count(uint32_t monitorKey) const noexcept {
        auto it = slots_.find(monitorKey);
        return (it == slots_.end()) ? 0u : it->second.pending.size();
    }

    bool waiting_for_down(uint32_t monitorKey) const noexcept {
        auto it = slots_.find(monitorKey);
        return it != slots_.end() && it->second.waitingForDown;
    }

    uint32_t dropped_count(uint32_t monitorKey) const noexcept {
        auto it = slots_.find(monitorKey);
        return (it == slots_.end()) ? 0u : it->second.dropped;
    }

    size_t pending_monitor_count() const noexcept {
        size_t count = 0u;
        for (const auto& [monitorKey, slot] : slots_) {
            (void)monitorKey;
            if (!slot.pending.empty()) ++count;
        }
        return count;
    }

private:
    std::unordered_map<uint32_t, Slot> slots_;
    bool stopped_ = false;
    uint32_t wakes_ = 0u;
    uint32_t overflowCount_ = 0u;
};

// v1.1 Docked cleared the window region. v1.2 HwndRgnDeduplicator started
// restoring the saved original HRGN for a non-custom result, which can reintroduce
// a partial stock region after Circles/Islands. Keep the generic deduplicator
// unchanged for floating layouts and explicitly normalize only Docked.
class TapDockedRegionGuard {
public:
    bool apply(HwndRgnDeduplicator& dedup, HWND hwnd, bool docked) noexcept {
        if (!docked) {
            active_.erase(hwnd);
            return true;
        }
        if (!hwnd || !IsWindow(hwnd)) return false;
        if (active_.find(hwnd) != active_.end()) return true;
        dedup.restore_hwnd(hwnd);
        if (SetWindowRgn(hwnd, nullptr, TRUE) == 0) return false;
        active_.insert(hwnd);
        return true;
    }

    void forget(HWND hwnd) noexcept { active_.erase(hwnd); }
    void reset() noexcept { active_.clear(); }

private:
    std::unordered_set<HWND> active_;
};

// Native BackgroundElement fill must be suppressed in ALL layout modes (including Docked)
// so active apps never show a muddy native circle or sharp square on top of Roundly glass.
inline constexpr double kNativeBackgroundFillOpacity = 0.0;

inline bool native_background_fill_needs_sanitize(
    LayoutMode mode,
    bool rollbackTracksOpacity,
    double currentOpacity) noexcept {
    (void)mode;
    if (!rollbackTracksOpacity) return true;
    return !std::isfinite(currentOpacity) || currentOpacity > 0.01;
}

inline bool tap_pointer_to_background_px(
    float hostXDip,
    float hostYDip,
    float backgroundOriginXPx,
    float backgroundOriginYPx,
    float dpiScale,
    float& outXPx,
    float& outYPx) noexcept {
    if (!std::isfinite(hostXDip) || !std::isfinite(hostYDip) ||
        !std::isfinite(backgroundOriginXPx) || !std::isfinite(backgroundOriginYPx) ||
        !std::isfinite(dpiScale) || dpiScale < 0.5f) {
        return false;
    }
    outXPx = hostXDip * dpiScale - backgroundOriginXPx;
    outYPx = hostYDip * dpiScale - backgroundOriginYPx;
    return std::isfinite(outXPx) && std::isfinite(outYPx);
}

inline bool tap_pointer_to_background_dip(
    float hostXDip,
    float hostYDip,
    float backgroundOriginXPx,
    float backgroundOriginYPx,
    float dpiScale,
    float& outXDip,
    float& outYDip) noexcept {
    float xPx = 0.0f;
    float yPx = 0.0f;
    if (!tap_pointer_to_background_px(hostXDip, hostYDip, backgroundOriginXPx,
            backgroundOriginYPx, dpiScale, xPx, yPx)) {
        return false;
    }
    outXDip = xPx / dpiScale;
    outYDip = yPx / dpiScale;
    return std::isfinite(outXDip) && std::isfinite(outYDip);
}

// Local pointer identity and physical hold. Move never clears press; only the
// terminal phase for the same pointer or a panel-level cancel does.
class TapPointerState {
public:
    bool on_enter(uint32_t pointerId, bool primary) noexcept {
        if (!accepts(pointerId, primary)) return false;
        hovered_ = true;
        return true;
    }

    bool on_press(uint32_t pointerId, bool primary, bool rightButton, bool middleButton) noexcept {
        if (rightButton || middleButton || !accepts(pointerId, primary)) return false;
        activePointerId_ = pointerId;
        pressed_ = true;
        hovered_ = true;
        return true;
    }

    bool on_move(uint32_t pointerId, bool primary) noexcept {
        if (!accepts(pointerId, primary)) return false;
        hovered_ = true;
        return true;
    }

    bool on_release(uint32_t pointerId) noexcept {
        if (activePointerId_ == 0u || activePointerId_ != pointerId) return false;
        activePointerId_ = 0u;
        pressed_ = false;
        return true;
    }

    bool on_leave() noexcept {
        activePointerId_ = 0u;
        pressed_ = false;
        hovered_ = false;
        return true;
    }

    bool on_cancel() noexcept { return on_leave(); }
    bool on_capture_lost() noexcept { return on_leave(); }
    void reset() noexcept { on_leave(); }

    uint32_t active_pointer_id() const noexcept { return activePointerId_; }
    bool pressed() const noexcept { return pressed_; }
    bool hovered() const noexcept { return hovered_; }

private:
    bool accepts(uint32_t pointerId, bool primary) const noexcept {
        if (pointerId == 0u) return false;
        if (activePointerId_ != 0u) return activePointerId_ == pointerId;
        return primary;
    }

    uint32_t activePointerId_ = 0u;
    bool pressed_ = false;
    bool hovered_ = false;
};

struct TapVisualMotion {
    float offsetX = 0.0f;
    float offsetY = 0.0f;
    float scale = 1.0f;
    float opacity = 1.0f;
};

struct TapHandoffSample {
    bool externalVisible = false;
    bool pressActive = false;
    float oldAlpha = 1.0f;
    float newAlpha = 0.0f;
    float totalAlpha = 1.0f;
    HighlightSource highlightSource = HighlightSource::None;
};

inline TapHandoffSample sample_tap_handoff(
    SourceSwitchState& source,
    bool wucAvailable,
    bool shaderGlintEnabled,
    bool pressActive,
    float oldAlpha,
    float newAlpha,
    uint64_t nowQpc,
    uint64_t qpcFrequency = tap_qpc_frequency()) noexcept {
    TapHandoffSample out{};
    out.pressActive = pressActive;
    const SourceBlendSample blend = source_switch_sample(source, nowQpc, qpcFrequency);
    out.externalVisible = (source.phase == SourceSwitchPhase::Ready ||
        source.phase == SourceSwitchPhase::Blending ||
        source.phase == SourceSwitchPhase::Settled);
    if (out.externalVisible) {
        const PremultipliedBlend alpha = source_blend_premultiplied(oldAlpha, newAlpha, blend.progress);
        out.oldAlpha = alpha.oldAlpha;
        out.newAlpha = alpha.newAlpha;
        out.totalAlpha = alpha.totalAlpha;
    } else {
        out.oldAlpha = motion_clamp01(oldAlpha);
        out.newAlpha = 0.0f;
        out.totalAlpha = out.oldAlpha;
    }
    out.highlightSource = select_highlight_source(
        wucAvailable && !out.externalVisible,
        shaderGlintEnabled && source.phase == SourceSwitchPhase::Settled);
    return out;
}

// Maps a sampled MotionPlan to the legacy shared T1 layer. This remains the fallback
// only when per-shape identities are unavailable; normal TAP updates use local states.
inline TapVisualMotion motion_sample_to_t1_visual(const MotionSample& sample) noexcept {
    TapVisualMotion out{};
    if (sample.count == 0u || sample.progress >= 1.0f) {
        return out;
    }
    const MotionSampledShape* dominant = nullptr;
    for (uint32_t i = 0; i < sample.count && i < kMotionMaxPlanRecords; ++i) {
        const auto& s = sample.shapes[i];
        if (!dominant) {
            dominant = &s;
            continue;
        }
        if (s.role == static_cast<uint32_t>(MotionRole::Background) &&
            dominant->role != static_cast<uint32_t>(MotionRole::Background)) {
            dominant = &s;
            continue;
        }
        if (dominant->role == static_cast<uint32_t>(MotionRole::Background)) {
            continue;
        }
        const float area = s.to.w * s.to.h;
        const float domArea = dominant->to.w * dominant->to.h;
        if (area > domArea) dominant = &s;
    }
    if (!dominant) return out;

    if (dominant->role == static_cast<uint32_t>(MotionRole::Background)) {
        const float curCx = dominant->shape.x + dominant->shape.w * 0.5f;
        const float curCy = dominant->shape.y + dominant->shape.h * 0.5f;
        const float tgtCx = dominant->to.x + dominant->to.w * 0.5f;
        const float tgtCy = dominant->to.y + dominant->to.h * 0.5f;
        out.offsetX = curCx - tgtCx;
        out.offsetY = curCy - tgtCy;
        if (dominant->to.w > 0.5f) {
            out.scale = std::clamp(dominant->shape.w / dominant->to.w, 0.5f, 1.5f);
        }
    }
    if (dominant->action == static_cast<uint32_t>(MotionAction::Appear)) {
        out.opacity = motion_appear_opacity(sample.progress);
        out.scale *= motion_appear_scale(sample.progress);
    } else if (dominant->action == static_cast<uint32_t>(MotionAction::Remove)) {
        out.opacity = 1.0f - motion_ease_out_cubic(sample.progress);
    }
    return out;
}

// Remove -> Appear keeps the scale reached by the removal. The Appear record's
// from-shape may be the decorative 0.94 scale, so a carried presence must recover
// the visible scale from the Remove curve instead of trusting that geometry.
inline float t1_local_scale_from_presence(float fromPresence) noexcept {
    const float presence = motion_clamp01(fromPresence);
    if (presence <= 1e-6f) return kT1RemoveScaleTo;
    if (presence >= 0.999f) return 1.0f;
    float lo = 0.0f;
    float hi = 1.0f;
    for (int i = 0; i < 16; ++i) {
        const float mid = (lo + hi) * 0.5f;
        const float removePresence = motion_action_presence_from(
            static_cast<uint32_t>(MotionAction::Remove), 1.0f, mid);
        if (removePresence > presence) lo = mid;
        else hi = mid;
    }
    return t1_presence_scale(false, (lo + hi) * 0.5f, 1.0f);
}

inline const MotionSampledShape* t1_local_sample_for_shape(
    const MotionSample& sample,
    const TapLayoutShape& target) noexcept {
    if (target.token != 0u) {
        for (uint32_t i = 0; i < sample.count && i < kMotionMaxPlanRecords; ++i) {
            if (sample.shapes[i].token == target.token) return &sample.shapes[i];
        }
    }

    const MotionSampledShape* roleMatch = nullptr;
    uint32_t roleMatches = 0u;
    for (uint32_t i = 0; i < sample.count && i < kMotionMaxPlanRecords; ++i) {
        const auto& candidate = sample.shapes[i];
        if (candidate.role != target.role || candidate.action == static_cast<uint32_t>(MotionAction::Remove)) continue;
        roleMatch = &candidate;
        ++roleMatches;
    }
    if (roleMatches == 1u) {
        // A tokenless shape is not ready. Role identity alone must not animate it;
        // only an actually overlapping sampled contour may supply local state.
        if (target.token != 0u) return roleMatch;
        const float overlap = tap_rect_overlap_ratio(
            target.shape.x, target.shape.y, target.shape.w, target.shape.h,
            roleMatch->to.x, roleMatch->to.y, roleMatch->to.w, roleMatch->to.h);
        return overlap > 0.0f ? roleMatch : nullptr;
    }
    if (roleMatches == 0u) return nullptr;

    // Repeated roles (AppButton, SystemTray) need geometry to disambiguate a token
    // change. Static readiness plans use synthetic tokens, so their from == to records
    // resolve to the overlapping contour without introducing motion.
    const MotionSampledShape* best = nullptr;
    float bestScore = -std::numeric_limits<float>::max();
    for (uint32_t i = 0; i < sample.count && i < kMotionMaxPlanRecords; ++i) {
        const auto& candidate = sample.shapes[i];
        if (candidate.role != target.role || candidate.action == static_cast<uint32_t>(MotionAction::Remove)) continue;
        const float overlap = tap_rect_overlap_ratio(
            target.shape.x, target.shape.y, target.shape.w, target.shape.h,
            candidate.to.x, candidate.to.y, candidate.to.w, candidate.to.h);
        if (target.token == 0u && overlap <= 0.0f) continue;
        const float targetCx = target.shape.x + target.shape.w * 0.5f;
        const float targetCy = target.shape.y + target.shape.h * 0.5f;
        const float candidateCx = candidate.to.x + candidate.to.w * 0.5f;
        const float candidateCy = candidate.to.y + candidate.to.h * 0.5f;
        const float distance = std::hypot(targetCx - candidateCx, targetCy - candidateCy);
        const float score = overlap * 1000.0f - distance;
        if (best == nullptr || score > bestScore) {
            best = &candidate;
            bestScore = score;
        }
    }
    return best;
}

inline MotionLocalTarget tap_local_target_for_shape(
    const TapLayoutShape& shape,
    const MotionSample& sample,
    bool ready) noexcept {
    MotionLocalTarget target{};
    target.token = shape.token;
    target.role = shape.role;
    target.groupId = shape.shape.groupId;
    target.action = static_cast<uint32_t>(MotionAction::Move);
    target.ready = ready;
    target.visible = true;
    target.presence = 1.0f;
    target.rect = shape.shape;
    if (const MotionSampledShape* sampled = t1_local_sample_for_shape(sample, shape)) {
        target.action = sampled->action;
        target.presence = motion_clamp01(sampled->presence);
    }
    return target;
}

// The committed layout owns hit-test and HRGN. T1 additionally keeps active Remove
// contours in its visual list until their own 90 ms endpoint, so the last outline can
// fade without keeping the removed shape clickable. A current contour with the same
// token or identical geometry already represents the returning instance and wins.
inline std::vector<TapLayoutShape> tap_t1_visual_shapes_with_removals(
    const TapLayoutSnapshot& current,
    const MotionSample& sample) {
    std::vector<TapLayoutShape> out = current.shapes;
    std::vector<RoundlyShapeRect> presentStartButtons;
    for (const auto& shape : out) {
        if (tap_shape_is_start_button(shape) &&
            motion_shape_is_valid(shape.shape) && shape.shape.w > 0.5f && shape.shape.h > 0.5f) {
            presentStartButtons.push_back(shape.shape);
        }
    }
    for (uint32_t i = 0; i < sample.count && i < kMotionMaxPlanRecords; ++i) {
        const MotionSampledShape& sampled = sample.shapes[i];
        if (sampled.action != static_cast<uint32_t>(MotionAction::Remove) ||
            sampled.progress >= 1.0f || !(sampled.presence > 0.0001f) ||
            sampled.token == 0u || !motion_shape_is_valid(sampled.shape) ||
            sampled.shape.w <= 0.5f || sampled.shape.h <= 0.5f) {
            continue;
        }
        // R14-W3: individual element contours close synchronously with glyph loss.
        // Never resurrect an element as a lingering removal outline in T1.
        if (tap_shape_is_individual_element(sampled.shape) ||
            tap_shape_is_individual_element(sampled.to)) {
            continue;
        }
        // Departing contours never overlap or slice StartButton.
        if (tap_rect_overlaps_start_button(sampled.shape, presentStartButtons)) {
            continue;
        }
        bool alreadyRepresented = false;
        for (const auto& present : out) {
            if (present.token == sampled.token) {
                alreadyRepresented = true;
                break;
            }
            if (present.role == sampled.role &&
                tap_rect_overlap_ratio(
                    present.shape.x, present.shape.y, present.shape.w, present.shape.h,
                    sampled.shape.x, sampled.shape.y, sampled.shape.w, sampled.shape.h) >= 0.999f) {
                alreadyRepresented = true;
                break;
            }
        }
        if (alreadyRepresented || out.size() >= kMaxShapes) continue;
        TapLayoutShape removed{};
        removed.token = sampled.token;
        removed.role = sampled.role;
        removed.shape = sampled.shape;
        out.push_back(removed);
    }
    return out;
}

// Shared by RoundlyTapSite::update_local_pointer_phase and its offline regression.
// Holding is observed only by the frame sample in update(); sampling here would
// consume the fast Down->Up impulse before the next rendered frame.
inline bool tap_update_local_pointer_phase(
    MotionLocalPointerState& state,
    bool hoverEligible,
    bool animationsEnabled,
    MotionPointerPhase phase,
    float xPx,
    float yPx,
    uint64_t nowQpc,
    uint64_t qpcFrequency,
    const MotionLocalTarget* targets,
    size_t targetCount) noexcept {
    state.set_qpc_frequency(qpcFrequency);
    if (!hoverEligible || !animationsEnabled) {
        state.set_motion_allowed(false, nowQpc);
        return false;
    }
    return state.on_phase(phase, xPx, yPx, nowQpc, targets, targetCount);
}

// Builds one T1LocalShapeState per clipRects entry, in the same order as the layout.
// Exact token identity wins; a unique role or overlapping geometry covers synthetic
// readiness tokens. Hover/press always use the layout token and never move to a neighbor.
inline std::vector<T1LocalShapeState> motion_sample_to_t1_local_states(
    const MotionSample& sample,
    const std::vector<TapLayoutShape>& shapes,
    const std::vector<SquircleRect>& clipRects,
    const std::unordered_set<uint64_t>& glyphReadyTokens,
    const MotionLocalSample& interaction = {}) {
    if (shapes.empty() || shapes.size() != clipRects.size()) return {};
    std::vector<T1LocalShapeState> out;
    out.reserve(shapes.size());
    for (size_t i = 0; i < shapes.size(); ++i) {
        const TapLayoutShape& target = shapes[i];
        T1LocalShapeState state{};
        state.hasGlyph = target.token != 0u &&
            glyphReadyTokens.find(target.token) != glyphReadyTokens.end();
        const MotionSampledShape* sampled = t1_local_sample_for_shape(sample, target);
        if (sampled != nullptr) {
            state.presence = motion_clamp01(sampled->presence);
            const float geometryScale = (sampled->to.w > 0.5f && sampled->from.w > 0.5f)
                ? std::clamp(sampled->from.w / sampled->to.w, 0.5f, 1.5f)
                : 1.0f;
            if (sampled->action == static_cast<uint32_t>(MotionAction::Appear)) {
                const float currentScale = sampled->carriedPresence
                    ? t1_local_scale_from_presence(sampled->fromPresence)
                    : geometryScale;
                if (!state.hasGlyph && target.shape.groupId == 2u &&
                    (target.shape.flags & kShapeFlagElement) != 0u) {
                    // Circles App Open: hold presence = 0 (no empty orb) until the
                    // native glyph is confirmed visible; then reveal cleanly.
                    state.presence = 0.0f;
                    state.scale = kT1PresenceScaleFrom;
                } else {
                    state.scale = t1_presence_scale(true, sampled->progress, currentScale);
                }
            } else if (sampled->action == static_cast<uint32_t>(MotionAction::Remove)) {
                // Clean exit records already carry the 1.00 -> 0.94 scale in their
                // from/to geometry; legacy equal-rect records scale via presence.
                const bool geometryCarriesScale =
                    sampled->from.w > 0.5f && sampled->to.w > 0.5f &&
                    sampled->to.w < sampled->from.w * 0.999f;
                if (geometryCarriesScale) {
                    state.scale = 1.0f;
                } else {
                    const float currentScale = sampled->fromPresence < 0.999f
                        ? (geometryScale < 0.999f
                            ? geometryScale
                            : t1_local_scale_from_presence(sampled->fromPresence))
                        : geometryScale;
                    state.scale = t1_presence_scale(false, sampled->progress, currentScale);
                }
            } else if (sampled->to.w > 0.5f) {
                state.scale = std::clamp(sampled->shape.w / sampled->to.w, 0.5f, 1.5f);
            }
        }
        motion_local_weights_for_token(interaction, target.token, state.hover, state.press);
        out.push_back(state);
    }
    return out;
}

// Applies local T1 motion to VisualUpdateParams and explicitly neutralizes the legacy
// shared transform. Returns false when clip/shape identity is incomplete so TAP can keep
// the dominant-record fallback without inventing per-shape state.
inline bool apply_motion_sample_to_t1_local_states(
    VisualUpdateParams& vp,
    const MotionSample& sample,
    const std::vector<TapLayoutShape>& shapes,
    const std::unordered_set<uint64_t>& glyphReadyTokens,
    const MotionLocalSample& interaction = {}) {
    std::vector<T1LocalShapeState> states = motion_sample_to_t1_local_states(
        sample, shapes, vp.clipRects, glyphReadyTokens, interaction);
    if (states.empty() || states.size() != vp.clipRects.size()) return false;
    vp.useLocalShapeStates = true;
    vp.localShapeStates = std::move(states);
    vp.motionOffsetX = 0.0f;
    vp.motionOffsetY = 0.0f;
    vp.motionScale = 1.0f;
    vp.motionOpacity = 1.0f;
    vp.motionClipTransition = false;
    return true;
}

// ============================================================================
// GA-3B: Auto-Hide HRGN key/tucking, Multi-Monitor isolation, Mixed-DPI gating,
// and guaranteed settle refresh scheduling helpers.
// ============================================================================

struct LastAppliedHrgnKey {
    uint32_t mode = 0u;
    uint32_t winW = 0u;
    uint32_t winH = 0u;
    bool autoHideActive = false;
    bool autoHideTucked = false;
    TaskbarEdge edge = TaskbarEdge::Bottom;
    float dpiScale = 1.0f;
    uint32_t clickThroughBetweenIslands = 0u;
    uint32_t clickThroughBetweenIcons = 0u;
    uint32_t fittsEdgeExtend = 0u;

    bool operator==(const LastAppliedHrgnKey& other) const noexcept {
        return mode == other.mode &&
               winW == other.winW &&
               winH == other.winH &&
               autoHideActive == other.autoHideActive &&
               autoHideTucked == other.autoHideTucked &&
               edge == other.edge &&
               std::fabs(dpiScale - other.dpiScale) <= 1e-4f &&
               clickThroughBetweenIslands == other.clickThroughBetweenIslands &&
               clickThroughBetweenIcons == other.clickThroughBetweenIcons &&
               fittsEdgeExtend == other.fittsEdgeExtend;
    }

    bool operator!=(const LastAppliedHrgnKey& other) const noexcept {
        return !(*this == other);
    }
};

// Detects when Windows Auto-Hide (ABS_AUTOHIDE) is active and the taskbar window is
// tucked/collapsed to <= tuckedThresholdPx inside its monitor edge (or off-screen).
inline bool tap_is_autohide_taskbar_tucked(
    bool autoHideActive,
    TaskbarEdge edge,
    const RECT& winRc,
    const RECT& monRc,
    int tuckedThresholdPx = 4) noexcept {
    if (!autoHideActive) return false;
    const LONG w = winRc.right - winRc.left;
    const LONG h = winRc.bottom - winRc.top;
    if (w <= 0 || h <= 0) return true;
    const LONG thresh = static_cast<LONG>((std::max)(1, tuckedThresholdPx));
    RECT inter{};
    if (!IntersectRect(&inter, &winRc, &monRc)) {
        return true;
    }
    switch (edge) {
        case TaskbarEdge::Bottom: {
            const LONG visibleInMon = monRc.bottom - winRc.top;
            return visibleInMon <= thresh || h <= thresh;
        }
        case TaskbarEdge::Top: {
            const LONG visibleInMon = winRc.bottom - monRc.top;
            return visibleInMon <= thresh || h <= thresh;
        }
        case TaskbarEdge::Left: {
            const LONG visibleInMon = winRc.right - monRc.left;
            return visibleInMon <= thresh || w <= thresh;
        }
        case TaskbarEdge::Right: {
            const LONG visibleInMon = monRc.right - winRc.left;
            return visibleInMon <= thresh || w <= thresh;
        }
    }
    return false;
}

// When Auto-Hide is active and tucked, restores the full window region (SetWindowRgn(hwnd, nullptr, TRUE))
// and cancels any pending HrgnTransitionEnvelope so Windows' 2px edge reveal strip works on all 4 edges.
inline bool tap_apply_autohide_tucked_rgn(
    HwndRgnDeduplicator& dedup,
    HrgnTransitionEnvelope& envelope,
    TapDockedRegionGuard& fullWindowGuard,
    HWND hwnd,
    bool autoHideTucked,
    bool* outApplied = nullptr) noexcept {
    if (!autoHideTucked) return false;
    envelope.clear(hwnd);
    const bool ok = fullWindowGuard.apply(dedup, hwnd, true);
    if (outApplied) *outApplied = ok;
    return true;
}

// Verifies that a taskbar window rect intersects its monitor rect (rejects
// dying/offscreen Shell_SecondaryTrayWnd colliding with primary's monitorKey).
inline bool tap_window_rect_intersects_monitor(
    const RECT& winRc,
    const RECT& monRc) noexcept {
    if (winRc.right <= winRc.left || winRc.bottom <= winRc.top ||
        monRc.right <= monRc.left || monRc.bottom <= monRc.top) {
        return false;
    }
    RECT inter{};
    return IntersectRect(&inter, &winRc, &monRc) != FALSE;
}

struct TapRootMonitorCandidate {
    uint64_t rootHandle = 0u;
    uint32_t monitorKey = 0u;
    bool isPrimary = false;
};

// Selects at most one root per non-zero monitorKey in a single pass:
// - Rejects monitorKey == 0.
// - On duplicate monitorKey, prioritizes Shell_TrayWnd (isPrimary == true), then lower rootHandle.
inline std::vector<uint64_t> tap_select_unique_monitor_roots(
    const std::vector<TapRootMonitorCandidate>& candidates) {
    std::unordered_map<uint32_t, TapRootMonitorCandidate> winnerByMonitor;
    for (const auto& c : candidates) {
        if (c.rootHandle == 0u || c.monitorKey == 0u) continue;
        auto it = winnerByMonitor.find(c.monitorKey);
        if (it == winnerByMonitor.end()) {
            winnerByMonitor.emplace(c.monitorKey, c);
        } else {
            const bool incomingWins =
                (c.isPrimary && !it->second.isPrimary) ||
                (c.isPrimary == it->second.isPrimary && c.rootHandle < it->second.rootHandle);
            if (incomingWins) {
                it->second = c;
            }
        }
    }
    std::vector<TapRootMonitorCandidate> ordered;
    ordered.reserve(winnerByMonitor.size());
    for (const auto& [monKey, cand] : winnerByMonitor) {
        (void)monKey;
        ordered.push_back(cand);
    }
    std::sort(ordered.begin(), ordered.end(), [](const TapRootMonitorCandidate& a, const TapRootMonitorCandidate& b) {
        if (a.isPrimary != b.isPrimary) return a.isPrimary > b.isPrimary;
        return a.rootHandle < b.rootHandle;
    });
    std::vector<uint64_t> winners;
    winners.reserve(ordered.size());
    for (const auto& c : ordered) {
        winners.push_back(c.rootHandle);
    }
    return winners;
}

inline constexpr float kTapDpiScaleMismatchEpsilon = 0.01f;
inline constexpr uint32_t kTapDpiRescaleRetryMs = 30u;
inline constexpr uint32_t kTapDpiDisplaySettleDelayMs = 60u;

// True when XAML Island's RasterizationScale has not yet caught up with GetDpiForWindow/96.
inline bool tap_xaml_dpi_scale_mismatched(
    double rasterizationScale,
    float windowDpiScale) noexcept {
    if (!std::isfinite(rasterizationScale) || rasterizationScale <= 0.1 ||
        !std::isfinite(windowDpiScale) || windowDpiScale <= 0.1f) {
        return false;
    }
    return std::fabs(static_cast<float>(rasterizationScale) - windowDpiScale) >
           kTapDpiScaleMismatchEpsilon;
}

// Pure timer deadline coordinator guaranteeing that a delayed settle pass (e.g. 60 ms
// after WM_DPICHANGED / WM_DISPLAYCHANGE) is never dropped when an earlier 8 ms burst
// tick is already armed.
struct TapRefreshScheduleState {
    uint64_t timerDueTick = 0ull;
    uint64_t settleDueTick = 0ull;

    // Requests an immediate/debounced refresh. Preserves an earlier armed timer.
    // Returns true if the OS timer must be (re)armed to timerDueTick.
    bool request_refresh(uint64_t nowTick, uint32_t delayMs) noexcept {
        const uint64_t requestedDue = nowTick + static_cast<uint64_t>(delayMs);
        if (timerDueTick != 0ull && timerDueTick > nowTick && timerDueTick <= requestedDue) {
            return false;
        }
        timerDueTick = requestedDue;
        return true;
    }

    // Requests a guaranteed settle pass at nowTick + settleDelayMs even if an earlier
    // 8 ms tick is currently armed. Returns true if the OS timer must be armed now.
    bool request_settle(uint64_t nowTick, uint32_t settleDelayMs) noexcept {
        const uint64_t settleDue = nowTick + static_cast<uint64_t>(settleDelayMs);
        if (settleDue > settleDueTick) {
            settleDueTick = settleDue;
        }
        return request_refresh(nowTick, settleDelayMs);
    }

    // Called when the timer fires at nowTick. Returns remaining settle delay (> 0) if a
    // guaranteed settle pass is still pending in the future, or 0 if settle has arrived.
    uint32_t on_timer_fired(uint64_t nowTick) noexcept {
        timerDueTick = 0ull;
        if (settleDueTick == 0ull) return 0u;
        if (nowTick >= settleDueTick) {
            settleDueTick = 0ull;
            return 0u;
        }
        const uint64_t remaining = settleDueTick - nowTick;
        return static_cast<uint32_t>((std::min)(remaining, 60000ull));
    }

    void clear() noexcept {
        timerDueTick = 0ull;
        settleDueTick = 0ull;
    }
};

} // namespace roundly::tap

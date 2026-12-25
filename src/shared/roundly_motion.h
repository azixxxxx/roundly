#pragma once

// Roundly v1.2 motion contract (stream D).
// Pure header: wire types (messages 25..28), validation, sampling and policy helpers.
// No Windows headers, no process state, no XAML or native button handles cross this boundary.

#include "roundly_types.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace roundly {

inline constexpr uint32_t kMotionCapsVersion = 1u;
inline constexpr uint32_t kMotionCapsFlagPlan = 1u << 0;
inline constexpr uint32_t kMotionCapsFlagPointer = 1u << 1;
inline constexpr uint32_t kMotionCapsFlagSurface = 1u << 2;
inline constexpr uint32_t kMotionCapsKnownFlags =
    kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface;

inline constexpr uint32_t kMotionMaxPlanRecords = 64u;
inline constexpr uint32_t kMotionPlanDurationMinMs = 1u;
inline constexpr uint32_t kMotionPlanDurationMaxMs = 2000u;
inline constexpr uint32_t kMotionPlanKnownFlags = (1u << 0) | (1u << 1) | (1u << 2);
inline constexpr uint64_t kMotionQpcHzDefault = 10000000ull; // Windows QPC 10 MHz default

enum class MotionAction : uint32_t {
    None = 0,
    Appear = 1,
    Move = 2,
    Remove = 3,
    Morph = 4,
    Dissolve = 5,
    Count = 6
};

enum class MotionRole : uint32_t {
    Unknown = 0,
    StartButton = 1,
    SearchButton = 2,
    AppButton = 3,
    SystemTray = 4,
    Clock = 5,
    RunningIndicator = 6,
    Background = 7,
    Count = 8
};

enum class MotionPointerPhase : uint32_t {
    None = 0,
    Move = 1,
    Down = 2,
    Up = 3,
    Leave = 4,
    Cancel = 5,
    CaptureLost = 6,
    Count = 7
};

enum class SurfaceStateKind : uint32_t {
    None = 0,
    Prepare = 1,
    Ready = 2,
    Released = 3,
    Failed = 4,
    Count = 5
};

#pragma pack(push, 4)

struct RoundlyMotionCapsPayload {
    uint32_t version;
    uint32_t flags;
};
static_assert(sizeof(RoundlyMotionCapsPayload) == 8, "RoundlyMotionCapsPayload size mismatch");

struct RoundlyMotionPlanHeader {
    uint32_t monitorKey;
    uint32_t epoch;
    uint32_t generation;
    uint32_t durationMs;
    uint32_t count;
    uint32_t flags;
    uint64_t transitionId;
    uint64_t startQpc;
};
static_assert(sizeof(RoundlyMotionPlanHeader) == 40, "RoundlyMotionPlanHeader size mismatch");
static_assert(offsetof(RoundlyMotionPlanHeader, transitionId) == 24, "RoundlyMotionPlanHeader transitionId offset mismatch");
static_assert(offsetof(RoundlyMotionPlanHeader, startQpc) == 32, "RoundlyMotionPlanHeader startQpc offset mismatch");

struct RoundlyMotionPlanRecord {
    uint64_t token;
    uint32_t role;
    uint32_t action;
    RoundlyShapeRect from;
    RoundlyShapeRect to;
};
static_assert(sizeof(RoundlyMotionPlanRecord) == 80, "RoundlyMotionPlanRecord size mismatch");
static_assert(offsetof(RoundlyMotionPlanRecord, role) == 8, "RoundlyMotionPlanRecord role offset mismatch");
static_assert(offsetof(RoundlyMotionPlanRecord, from) == 16, "RoundlyMotionPlanRecord from offset mismatch");
static_assert(offsetof(RoundlyMotionPlanRecord, to) == 48, "RoundlyMotionPlanRecord to offset mismatch");

struct RoundlyMotionPointerPayload {
    uint32_t monitorKey;
    uint32_t epoch;
    uint32_t generation;
    uint32_t phase;
    float xPx;
    float yPx;
    uint64_t qpc;
};
static_assert(sizeof(RoundlyMotionPointerPayload) == 32, "RoundlyMotionPointerPayload size mismatch");
static_assert(offsetof(RoundlyMotionPointerPayload, qpc) == 24, "RoundlyMotionPointerPayload qpc offset mismatch");

struct RoundlySurfaceStatePayload {
    uint32_t monitorKey;
    uint32_t epoch;
    uint32_t generation;
    uint32_t state;
    uint64_t transitionId;
};
static_assert(sizeof(RoundlySurfaceStatePayload) == 24, "RoundlySurfaceStatePayload size mismatch");
static_assert(offsetof(RoundlySurfaceStatePayload, transitionId) == 16, "RoundlySurfaceStatePayload transitionId offset mismatch");

#pragma pack(pop)

inline constexpr uint32_t kMotionPlanMaxWireBytes =
    static_cast<uint32_t>(sizeof(RoundlyMotionPlanHeader) +
                          kMotionMaxPlanRecords * sizeof(RoundlyMotionPlanRecord));

inline uint32_t motion_plan_wire_size(uint32_t count) noexcept {
    if (count > kMotionMaxPlanRecords) {
        return 0u;
    }
    return static_cast<uint32_t>(sizeof(RoundlyMotionPlanHeader) +
                                 static_cast<size_t>(count) * sizeof(RoundlyMotionPlanRecord));
}

inline bool motion_plan_wire_size_exact(const RoundlyMotionPlanHeader& header, size_t payloadBytes) noexcept {
    if (header.count > kMotionMaxPlanRecords) {
        return false;
    }
    const uint32_t expected = motion_plan_wire_size(header.count);
    return expected != 0u && payloadBytes == expected;
}

inline bool motion_is_finite_float(float v) noexcept {
    return std::isfinite(v);
}

inline bool motion_shape_is_valid(const RoundlyShapeRect& s) noexcept {
    if (!std::isfinite(s.x) || !std::isfinite(s.y) || !std::isfinite(s.w) || !std::isfinite(s.h) ||
        !std::isfinite(s.cornerRadius) || !std::isfinite(s.squircleExp)) {
        return false;
    }
    return s.w >= 0.0f && s.h >= 0.0f && s.cornerRadius >= 0.0f && s.squircleExp >= 0.0f;
}

inline bool is_valid_motion_caps_payload(const RoundlyMotionCapsPayload& caps) noexcept {
    return caps.version == kMotionCapsVersion && (caps.flags & ~kMotionCapsKnownFlags) == 0u;
}

inline bool is_valid_motion_plan_header(const RoundlyMotionPlanHeader& h) noexcept {
    if (h.monitorKey == 0u || h.epoch == 0u || h.generation == 0u || h.transitionId == 0u) {
        return false;
    }
    if (h.durationMs < kMotionPlanDurationMinMs || h.durationMs > kMotionPlanDurationMaxMs) {
        return false;
    }
    if (h.count > kMotionMaxPlanRecords) {
        return false;
    }
    if ((h.flags & ~kMotionPlanKnownFlags) != 0u) {
        return false;
    }
    return true;
}

inline bool is_valid_motion_plan_record(const RoundlyMotionPlanRecord& r) noexcept {
    if (r.token == 0u) {
        return false;
    }
    if (r.role >= static_cast<uint32_t>(MotionRole::Count)) {
        return false;
    }
    if (r.action >= static_cast<uint32_t>(MotionAction::Count) ||
        r.action == static_cast<uint32_t>(MotionAction::None)) {
        return false;
    }
    return motion_shape_is_valid(r.from) && motion_shape_is_valid(r.to);
}

inline bool is_valid_motion_plan(
    const RoundlyMotionPlanHeader& h,
    const RoundlyMotionPlanRecord* records,
    size_t payloadBytes) noexcept {
    if (!is_valid_motion_plan_header(h) || !motion_plan_wire_size_exact(h, payloadBytes)) {
        return false;
    }
    if (h.count > 0u && records == nullptr) {
        return false;
    }
    for (uint32_t i = 0; i < h.count; ++i) {
        if (!is_valid_motion_plan_record(records[i])) {
            return false;
        }
    }
    return true;
}

inline bool is_valid_motion_pointer(const RoundlyMotionPointerPayload& p) noexcept {
    if (p.monitorKey == 0u || p.epoch == 0u || p.generation == 0u) {
        return false;
    }
    if (p.phase == static_cast<uint32_t>(MotionPointerPhase::None) ||
        p.phase >= static_cast<uint32_t>(MotionPointerPhase::Count)) {
        return false;
    }
    return std::isfinite(p.xPx) && std::isfinite(p.yPx);
}

inline bool is_valid_surface_state(const RoundlySurfaceStatePayload& s) noexcept {
    if (s.monitorKey == 0u || s.epoch == 0u || s.generation == 0u || s.transitionId == 0u) {
        return false;
    }
    if (s.state == static_cast<uint32_t>(SurfaceStateKind::None) ||
        s.state >= static_cast<uint32_t>(SurfaceStateKind::Count)) {
        return false;
    }
    return true;
}

inline uint64_t motion_ms_to_qpc(uint32_t ms, uint64_t qpcHz = kMotionQpcHzDefault) noexcept {
    if (qpcHz == 0u) {
        qpcHz = kMotionQpcHzDefault;
    }
    const long double ticks = static_cast<long double>(ms) * static_cast<long double>(qpcHz) / 1000.0L;
    if (ticks <= 0.0L) {
        return 0u;
    }
    if (ticks >= static_cast<long double>(std::numeric_limits<uint64_t>::max())) {
        return std::numeric_limits<uint64_t>::max();
    }
    return static_cast<uint64_t>(ticks);
}

inline uint64_t motion_plan_deadline_qpc(
    const RoundlyMotionPlanHeader& h,
    uint64_t qpcHz = kMotionQpcHzDefault) noexcept {
    const uint64_t dur = motion_ms_to_qpc(h.durationMs, qpcHz);
    if (h.startQpc > std::numeric_limits<uint64_t>::max() - dur) {
        return std::numeric_limits<uint64_t>::max();
    }
    return h.startQpc + dur;
}

inline uint32_t motion_record_delay_ms(
    uint32_t action,
    uint32_t appearOrderIndex,
    const RoundlyShapeRect& from,
    const RoundlyShapeRect& to) noexcept;
inline uint32_t motion_record_duration_ms(
    uint32_t action,
    const RoundlyShapeRect& from,
    const RoundlyShapeRect& to,
    uint32_t headerDurationMs) noexcept;

// Plan duration is max(delay + duration) across records (Appear stagger included);
// falls back to header.durationMs when the plan has no records.
inline uint32_t motion_plan_total_duration_ms(
    const RoundlyMotionPlanHeader& h,
    const RoundlyMotionPlanRecord* records,
    uint32_t count) noexcept {
    if (records == nullptr || count == 0u || h.count == 0u) {
        return h.durationMs;
    }
    if (count > h.count) {
        count = h.count;
    }
    uint32_t appearIndex = 0u;
    uint32_t maxMs = 0u;
    for (uint32_t i = 0; i < count; ++i) {
        const RoundlyMotionPlanRecord& r = records[i];
        const uint32_t delay = motion_record_delay_ms(r.action, appearIndex, r.from, r.to);
        if (static_cast<MotionAction>(r.action) == MotionAction::Appear) {
            ++appearIndex;
        }
        const uint32_t dur = motion_record_duration_ms(r.action, r.from, r.to, h.durationMs);
        maxMs = std::max(maxMs, delay + dur);
    }
    return (maxMs == 0u) ? h.durationMs : maxMs;
}

inline uint64_t motion_plan_deadline_with_records_qpc(
    const RoundlyMotionPlanHeader& h,
    const RoundlyMotionPlanRecord* records,
    uint32_t count,
    uint64_t qpcHz = kMotionQpcHzDefault) noexcept {
    const uint64_t dur = motion_ms_to_qpc(motion_plan_total_duration_ms(h, records, count), qpcHz);
    if (h.startQpc > std::numeric_limits<uint64_t>::max() - dur) {
        return std::numeric_limits<uint64_t>::max();
    }
    return h.startQpc + dur;
}

inline float motion_clamp01(float v) noexcept {
    return (v < 0.0f) ? 0.0f : ((v > 1.0f) ? 1.0f : v);
}

inline float motion_lerp(float a, float b, float t) noexcept {
    return a + (b - a) * t;
}

inline float motion_ease_out_cubic(float t) noexcept {
    const float u = 1.0f - motion_clamp01(t);
    return 1.0f - u * u * u;
}

// v1.3 unified curves: E(t) = 1 - (1 - t)^3 and S(t) = t^2 * (3 - 2t).
inline float motion_ease_smoothstep(float t) noexcept {
    const float x = motion_clamp01(t);
    return x * x * (3.0f - 2.0f * x);
}

inline float motion_smoothstep_edges(float edge0, float edge1, float x) noexcept {
    if (edge1 <= edge0) {
        return (x >= edge1) ? 1.0f : 0.0f;
    }
    return motion_ease_smoothstep((x - edge0) / (edge1 - edge0));
}

enum class MotionCurve : uint32_t {
    EaseOutCubic = 0,
    Smoothstep = 1
};

inline float motion_apply_curve(float t, MotionCurve curve) noexcept {
    return (curve == MotionCurve::Smoothstep) ? motion_ease_smoothstep(t) : motion_ease_out_cubic(t);
}

// Single QPC time scale: t = clamp((QPC - start - delay) / duration, 0, 1).
// Subtraction-based to stay safe near uint64 limits; returns exact 0 and 1 endpoints.
inline float motion_qpc_progress(
    uint64_t nowQpc,
    uint64_t startQpc,
    uint64_t delayQpc,
    uint64_t durationQpc) noexcept {
    if (nowQpc <= startQpc) {
        return 0.0f;
    }
    const uint64_t elapsed = nowQpc - startQpc;
    if (elapsed <= delayQpc) {
        return 0.0f;
    }
    const uint64_t active = elapsed - delayQpc;
    if (durationQpc == 0u || active >= durationQpc) {
        return 1.0f;
    }
    const long double ratio = static_cast<long double>(active) / static_cast<long double>(durationQpc);
    return motion_clamp01(static_cast<float>(ratio));
}

// v1.3 shared state transition policy for TAP and worker via activeState and previous style
// (no new wire fields). Priority itself lives in resolve_dynamic_state().
inline constexpr uint32_t kMotionStateStartDurationMs = 140u;
inline constexpr uint32_t kMotionStateMaximizeDurationMs = 200u;
inline constexpr uint32_t kMotionStateDefaultDurationMs = 160u;

struct MotionStateTransitionPolicy {
    bool styleChanged = false;
    bool stopDecorations = false;
    bool motionAllowed = true;
    bool useSpring = false;
    bool useSmoothstep = true;
    uint32_t durationMs = 0u;
    DynamicStateId fromState = DynamicStateId::Desktop;
    DynamicStateId toState = DynamicStateId::Desktop;
};

inline MotionStateTransitionPolicy motion_state_transition_policy(
    DynamicStateId previousState,
    DynamicStateId activeState,
    bool styleChanged,
    bool systemAnimationsEnabled,
    bool batterySaver,
    bool highContrast,
    bool fullscreenApp,
    bool transparencyEnabled) noexcept {
    MotionStateTransitionPolicy out{};
    out.styleChanged = styleChanged;
    out.fromState = previousState;
    out.toState = activeState;
    out.motionAllowed = systemAnimationsEnabled && !batterySaver && !highContrast &&
                        !fullscreenApp && transparencyEnabled;
    out.stopDecorations = fullscreenApp || batterySaver || highContrast ||
                          !systemAnimationsEnabled || !transparencyEnabled;
    out.useSpring = false;
    out.useSmoothstep = true;
    if (!styleChanged || !out.motionAllowed || out.stopDecorations) {
        out.durationMs = 0u;
        return out;
    }
    // Start/Search entry wins when several conditions match in one tick.
    if (activeState == DynamicStateId::StartOpen || activeState == DynamicStateId::SearchOpen) {
        out.durationMs = kMotionStateStartDurationMs;
    } else if (activeState == DynamicStateId::MaximizedWindow ||
               previousState == DynamicStateId::MaximizedWindow) {
        // Maximize and restore.
        out.durationMs = kMotionStateMaximizeDurationMs;
    } else {
        out.durationMs = kMotionStateDefaultDurationMs;
    }
    return out;
}

inline RoundlyShapeRect motion_interpolate_shape(
    const RoundlyShapeRect& from,
    const RoundlyShapeRect& to,
    float progress) noexcept {
    const float t = motion_clamp01(progress);
    const float fromCx = from.x + from.w * 0.5f;
    const float fromCy = from.y + from.h * 0.5f;
    const float toCx = to.x + to.w * 0.5f;
    const float toCy = to.y + to.h * 0.5f;
    const float cx = motion_lerp(fromCx, toCx, t);
    const float cy = motion_lerp(fromCy, toCy, t);
    const float hw = motion_lerp(from.w * 0.5f, to.w * 0.5f, t);
    const float hh = motion_lerp(from.h * 0.5f, to.h * 0.5f, t);
    RoundlyShapeRect out{};
    out.x = cx - hw;
    out.y = cy - hh;
    out.w = hw * 2.0f;
    out.h = hh * 2.0f;
    out.cornerRadius = motion_lerp(from.cornerRadius, to.cornerRadius, t);
    out.squircleExp = motion_lerp(from.squircleExp, to.squircleExp, t);
    out.groupId = to.groupId;
    out.flags = to.flags;
    return out;
}

// Appear/backdrop parameters (proposal P1: 0.94 -> 1 scale, opacity 0 -> 1 over 140-180 ms).
inline constexpr float kMotionBackdropScaleFrom = 0.94f;
inline constexpr uint32_t kMotionAppearDurationMinMs = 140u;
inline constexpr uint32_t kMotionAppearDurationMaxMs = 180u;
inline constexpr uint32_t kMotionAppearDurationMs = 160u;
inline constexpr uint32_t kMotionStaggerPerItemMinMs = 18u;
inline constexpr uint32_t kMotionStaggerPerItemMaxMs = 24u;
inline constexpr uint32_t kMotionStaggerTotalMaxMs = 72u;

inline uint32_t motion_appear_duration_ms(uint32_t requestedMs) noexcept {
    return std::clamp(requestedMs, kMotionAppearDurationMinMs, kMotionAppearDurationMaxMs);
}

inline float motion_appear_scale(float progress) noexcept {
    return motion_lerp(kMotionBackdropScaleFrom, 1.0f, motion_ease_out_cubic(progress));
}

inline float motion_appear_opacity(float progress) noexcept {
    return motion_ease_out_cubic(progress);
}

inline uint32_t motion_stagger_delay_ms(uint32_t index, uint32_t perItemMs = 20u) noexcept {
    const uint32_t perItem = std::clamp(perItemMs, kMotionStaggerPerItemMinMs, kMotionStaggerPerItemMaxMs);
    const uint64_t raw = static_cast<uint64_t>(index) * static_cast<uint64_t>(perItem);
    return (raw > kMotionStaggerTotalMaxMs) ? kMotionStaggerTotalMaxMs : static_cast<uint32_t>(raw);
}

inline constexpr uint32_t kMotionStaggerPerItemMs = 20u;
inline constexpr uint32_t kMotionRemoveDurationMs = 90u;
inline constexpr uint32_t kMotionMorphExpandDurationMs = 200u;
inline constexpr uint32_t kMotionMorphCompressDurationMs = 160u;
inline constexpr uint32_t kMotionPressReleaseDurationMs = 130u;

inline float motion_rect_area(const RoundlyShapeRect& r) noexcept {
    if (r.w <= 0.0f || r.h <= 0.0f) {
        return 0.0f;
    }
    return r.w * r.h;
}

inline bool motion_shape_rect_equal(const RoundlyShapeRect& a, const RoundlyShapeRect& b, float eps = 1e-3f) noexcept {
    return std::fabs(a.x - b.x) <= eps && std::fabs(a.y - b.y) <= eps &&
           std::fabs(a.w - b.w) <= eps && std::fabs(a.h - b.h) <= eps &&
           std::fabs(a.cornerRadius - b.cornerRadius) <= eps &&
           std::fabs(a.squircleExp - b.squircleExp) <= eps &&
           a.groupId == b.groupId && a.flags == b.flags;
}

// Deterministic per-record timeline (same derivation in TAP, daemon router and worker/preview).
// Appear stagger: delay = min(20 * index, 72) ms in visual/record order; already shown glyph
// (from == to) has zero delay. Remove: 90 ms. Morph: expand 200 ms E, compress 160 ms S,
// equal size 160 ms E. Move/Dissolve: 160 ms (Move honours header duration override).
inline uint32_t motion_record_delay_ms(
    uint32_t action,
    uint32_t appearOrderIndex,
    const RoundlyShapeRect& from,
    const RoundlyShapeRect& to) noexcept {
    if (action != static_cast<uint32_t>(MotionAction::Appear)) {
        return 0u;
    }
    if (motion_shape_rect_equal(from, to)) {
        return 0u;
    }
    return motion_stagger_delay_ms(appearOrderIndex, kMotionStaggerPerItemMs);
}

inline uint32_t motion_record_duration_ms(
    uint32_t action,
    const RoundlyShapeRect& from,
    const RoundlyShapeRect& to,
    uint32_t headerDurationMs) noexcept {
    switch (static_cast<MotionAction>(action)) {
        case MotionAction::Appear:
            return kMotionAppearDurationMs;
        case MotionAction::Remove:
            return kMotionRemoveDurationMs;
        case MotionAction::Move:
            return (headerDurationMs == 0u) ? kMotionAppearDurationMs : headerDurationMs;
        case MotionAction::Morph: {
            const float fromArea = motion_rect_area(from);
            const float toArea = motion_rect_area(to);
            if (toArea > fromArea * 1.0001f) {
                return kMotionMorphExpandDurationMs;
            }
            return kMotionMorphCompressDurationMs;
        }
        case MotionAction::Dissolve:
            return kMotionAppearDurationMs;
        default:
            return (headerDurationMs == 0u) ? kMotionAppearDurationMs : headerDurationMs;
    }
}

inline MotionCurve motion_record_curve(
    uint32_t action,
    const RoundlyShapeRect& from,
    const RoundlyShapeRect& to) noexcept {
    switch (static_cast<MotionAction>(action)) {
        case MotionAction::Appear:
        case MotionAction::Move:
            return MotionCurve::EaseOutCubic;
        case MotionAction::Remove:
        case MotionAction::Dissolve:
            return MotionCurve::Smoothstep;
        case MotionAction::Morph: {
            const float fromArea = motion_rect_area(from);
            const float toArea = motion_rect_area(to);
            return (toArea < fromArea * 0.9999f) ? MotionCurve::Smoothstep : MotionCurve::EaseOutCubic;
        }
        default:
            return MotionCurve::EaseOutCubic;
    }
}

// Local action presence: Appear p = E(t), Remove p = 1 - S(t), other actions stay present.
inline float motion_action_presence_from(uint32_t action, float fromPresence, float progress) noexcept {
    const float t = motion_clamp01(progress);
    const float from = motion_clamp01(fromPresence);
    switch (static_cast<MotionAction>(action)) {
        case MotionAction::Appear:
            return from + (1.0f - from) * motion_ease_out_cubic(t);
        case MotionAction::Remove:
            return from * (1.0f - motion_ease_smoothstep(t));
        default:
            return 1.0f;
    }
}

inline float motion_action_presence(uint32_t action, float progress) noexcept {
    const float from = (static_cast<MotionAction>(action) == MotionAction::Remove) ? 1.0f : 0.0f;
    return motion_action_presence_from(action, from, progress);
}

// Presence coverage: separate S(0, 0.15, p) only when no glyph is present; glyph -> full coverage.
inline float motion_presence_coverage(float presence, bool hasGlyph) noexcept {
    if (hasGlyph) {
        return 1.0f;
    }
    return motion_smoothstep_edges(0.0f, 0.15f, motion_clamp01(presence));
}

// Press parameters (proposal P1: scale 0.96 over 60-80 ms, reflection -20%).
inline constexpr float kMotionPressScale = 0.96f;
inline constexpr float kMotionPressReflectionGain = 0.8f;
inline constexpr uint32_t kMotionPressDurationMinMs = 60u;
inline constexpr uint32_t kMotionPressDurationMaxMs = 80u;
inline constexpr uint32_t kMotionPressDurationMs = 70u;

inline uint32_t motion_press_duration_ms(uint32_t requestedMs) noexcept {
    return std::clamp(requestedMs, kMotionPressDurationMinMs, kMotionPressDurationMaxMs);
}

inline float motion_press_scale(bool pressed, float elapsedMs, uint32_t durationMs = kMotionPressDurationMs) noexcept {
    if (!pressed) {
        return 1.0f;
    }
    const float dur = static_cast<float>(motion_press_duration_ms(durationMs));
    const float t = motion_clamp01(elapsedMs / dur);
    return motion_lerp(1.0f, kMotionPressScale, motion_ease_out_cubic(t));
}

// Hover spring parameters (proposal P1: damping 0.82-0.90, period 180-220 ms, exit 120-160 ms).
inline constexpr float kMotionHoverScaleTarget = 1.06f;
inline constexpr float kMotionHoverDampingMin = 0.82f;
inline constexpr float kMotionHoverDampingMax = 0.90f;
inline constexpr float kMotionHoverDampingDefault = 0.86f;
inline constexpr float kMotionHoverPeriodMinMs = 180.0f;
inline constexpr float kMotionHoverPeriodMaxMs = 220.0f;
inline constexpr float kMotionHoverPeriodDefaultMs = 200.0f;
inline constexpr uint32_t kMotionHoverExitMinMs = 120u;
inline constexpr uint32_t kMotionHoverExitMaxMs = 160u;
inline constexpr uint32_t kMotionHoverExitDefaultMs = 140u;

struct MotionHoverSpring {
    float dampingRatio = kMotionHoverDampingDefault;
    float periodMs = kMotionHoverPeriodDefaultMs;
};

inline MotionHoverSpring motion_hover_spring_clamped(MotionHoverSpring p) noexcept {
    p.dampingRatio = std::clamp(p.dampingRatio, kMotionHoverDampingMin, kMotionHoverDampingMax);
    p.periodMs = std::clamp(p.periodMs, kMotionHoverPeriodMinMs, kMotionHoverPeriodMaxMs);
    return p;
}

inline uint32_t motion_hover_exit_duration_ms(uint32_t requestedMs) noexcept {
    return std::clamp(requestedMs, kMotionHoverExitMinMs, kMotionHoverExitMaxMs);
}

// Normalized underdamped step response in [0, 1], zero slope at t=0, settles at 1.
inline float motion_spring_response(float elapsedMs, MotionHoverSpring params) noexcept {
    if (elapsedMs <= 0.0f) {
        return 0.0f;
    }
    const MotionHoverSpring p = motion_hover_spring_clamped(params);
    const float omega = 6.28318530718f / p.periodMs;
    const float zeta = p.dampingRatio;
    const float omegaD = omega * std::sqrt(std::max(1e-6f, 1.0f - zeta * zeta));
    const float env = std::exp(-zeta * omega * elapsedMs);
    const float osc = std::cos(omegaD * elapsedMs) + (zeta / std::sqrt(std::max(1e-6f, 1.0f - zeta * zeta))) * std::sin(omegaD * elapsedMs);
    const float v = 1.0f - env * osc;
    return motion_clamp01(v);
}

inline float motion_hover_scale(float elapsedMs, MotionHoverSpring params) noexcept {
    return motion_lerp(1.0f, kMotionHoverScaleTarget, motion_spring_response(elapsedMs, params));
}

inline float motion_hover_exit_scale(float elapsedMs, uint32_t durationMs = kMotionHoverExitDefaultMs) noexcept {
    const float dur = static_cast<float>(motion_hover_exit_duration_ms(durationMs));
    const float t = motion_clamp01(elapsedMs / dur);
    return motion_lerp(kMotionHoverScaleTarget, 1.0f, motion_ease_out_cubic(t));
}

// sRGB <-> linear mixing for material tint transitions.
struct MotionRgb {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
};

inline float motion_srgb_to_linear(float c) noexcept {
    const float v = motion_clamp01(c);
    return (v <= 0.04045f) ? (v / 12.92f) : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

inline float motion_linear_to_srgb(float c) noexcept {
    const float v = motion_clamp01(c);
    return (v <= 0.0031308f) ? (v * 12.92f) : (1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f);
}

inline MotionRgb motion_mix_color_linear(const MotionRgb& a, const MotionRgb& b, float t) noexcept {
    const float k = motion_clamp01(t);
    MotionRgb out{};
    out.r = motion_linear_to_srgb(motion_lerp(motion_srgb_to_linear(a.r), motion_srgb_to_linear(b.r), k));
    out.g = motion_linear_to_srgb(motion_lerp(motion_srgb_to_linear(a.g), motion_srgb_to_linear(b.g), k));
    out.b = motion_linear_to_srgb(motion_lerp(motion_srgb_to_linear(a.b), motion_srgb_to_linear(b.b), k));
    return out;
}

// Exactly one highlight source at a time: WUC compositor highlight wins and disables shader glint.
enum class HighlightSource : uint32_t {
    None = 0,
    Wuc = 1,
    Shader = 2
};

inline HighlightSource select_highlight_source(bool wucAvailable, bool shaderGlintEnabled) noexcept {
    if (wucAvailable) {
        return HighlightSource::Wuc;
    }
    if (shaderGlintEnabled) {
        return HighlightSource::Shader;
    }
    return HighlightSource::None;
}

// Reduced motion / system constraints: motion effects are disabled immediately.
inline bool should_enable_motion_effects(
    bool systemAnimationsEnabled,
    bool batterySaverActive,
    bool highContrast) noexcept {
    return systemAnimationsEnabled && !batterySaverActive && !highContrast;
}

// Split/merge matching by role and overlap; ambiguous or cross-role cases dissolve instead of morphing.
struct MotionShapeCandidate {
    uint64_t token = 0u;
    uint32_t role = 0u;
    RoundlyShapeRect rect{};
};

struct MotionShapePair {
    uint64_t fromToken = 0u;
    uint64_t toToken = 0u;
    uint32_t role = 0u;
    MotionAction action = MotionAction::None;
    float overlap = 0.0f;
};

inline float motion_rect_intersection_area(const RoundlyShapeRect& a, const RoundlyShapeRect& b) noexcept {
    const float x0 = std::max(a.x, b.x);
    const float y0 = std::max(a.y, b.y);
    const float x1 = std::min(a.x + a.w, b.x + b.w);
    const float y1 = std::min(a.y + a.h, b.y + b.h);
    if (x1 <= x0 || y1 <= y0) {
        return 0.0f;
    }
    return (x1 - x0) * (y1 - y0);
}

inline float motion_rect_overlap_ratio(const RoundlyShapeRect& a, const RoundlyShapeRect& b) noexcept {
    const float inter = motion_rect_intersection_area(a, b);
    if (inter <= 0.0f) {
        return 0.0f;
    }
    const float minArea = std::min(motion_rect_area(a), motion_rect_area(b));
    return (minArea > 0.0f) ? (inter / minArea) : 0.0f;
}

inline std::vector<MotionShapePair> match_motion_shapes(
    const std::vector<MotionShapeCandidate>& previous,
    const std::vector<MotionShapeCandidate>& next,
    float overlapThreshold = 0.2f) noexcept {
    std::vector<MotionShapePair> out;
    out.reserve(previous.size() + next.size());
    std::vector<bool> prevUsed(previous.size(), false);
    std::vector<bool> nextUsed(next.size(), false);

    struct Candidate {
        size_t prevIdx;
        size_t nextIdx;
        float overlap;
        bool ambiguous;
    };
    std::vector<Candidate> candidates;

    for (size_t ni = 0; ni < next.size(); ++ni) {
        for (size_t pi = 0; pi < previous.size(); ++pi) {
            if (next[ni].role != previous[pi].role) {
                continue;
            }
            if (next[ni].role == static_cast<uint32_t>(MotionRole::Unknown)) {
                continue;
            }
            const float overlap = motion_rect_overlap_ratio(previous[pi].rect, next[ni].rect);
            if (overlap >= overlapThreshold) {
                candidates.push_back(Candidate{ pi, ni, overlap, false });
            }
        }
    }
    // Flag near-tied alternatives for the same target as ambiguous (dissolve, no morph).
    for (auto& c : candidates) {
        float bestOther = 0.0f;
        for (const auto& other : candidates) {
            if (&other == &c) continue;
            if (other.nextIdx == c.nextIdx && other.prevIdx != c.prevIdx) {
                bestOther = std::max(bestOther, other.overlap);
            }
        }
        if (bestOther > 0.0f && std::fabs(bestOther - c.overlap) <= 0.05f) {
            c.ambiguous = true;
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.overlap != b.overlap) return a.overlap > b.overlap;
        if (a.nextIdx != b.nextIdx) return a.nextIdx < b.nextIdx;
        return a.prevIdx < b.prevIdx;
    });

    for (const auto& c : candidates) {
        if (prevUsed[c.prevIdx] || nextUsed[c.nextIdx]) {
            continue;
        }
        prevUsed[c.prevIdx] = true;
        nextUsed[c.nextIdx] = true;
        MotionShapePair p{};
        p.role = next[c.nextIdx].role;
        p.overlap = c.overlap;
        if (c.ambiguous) {
            p.fromToken = 0u;
            p.toToken = next[c.nextIdx].token;
            p.action = MotionAction::Dissolve;
        } else {
            p.fromToken = previous[c.prevIdx].token;
            p.toToken = next[c.nextIdx].token;
            p.action = MotionAction::Move;
        }
        out.push_back(p);
    }
    for (size_t ni = 0; ni < next.size(); ++ni) {
        if (!nextUsed[ni]) {
            MotionShapePair p{};
            p.toToken = next[ni].token;
            p.role = next[ni].role;
            p.action = MotionAction::Appear;
            out.push_back(p);
        }
    }
    for (size_t pi = 0; pi < previous.size(); ++pi) {
        if (!prevUsed[pi]) {
            MotionShapePair p{};
            p.fromToken = previous[pi].token;
            p.role = previous[pi].role;
            p.action = MotionAction::Remove;
            out.push_back(p);
        }
    }
    return out;
}

// Pure sampler state machine. Legacy retarget continues from the current sample;
// TAP opts into preferCommittedFrom so a new generation starts from the last
// committed target supplied in r.from. TAP also opts into retainActiveRemovals so
// outgoing contours keep their original clock across a replacement plan. A zero-delta
// Move/Dissolve is an explicit static-geometry barrier and always keeps r.from == r.to,
// even for legacy callers. Speed limiting and presence carry-over remain.
inline constexpr float kMotionMaxSpeedPxPerMs = 6.0f;

struct MotionSampledShape {
    uint64_t token = 0u;
    uint32_t role = 0u;
    uint32_t action = 0u;
    RoundlyShapeRect from{};
    RoundlyShapeRect to{};
    RoundlyShapeRect shape{};
    float progress = 0.0f;
    float presence = 1.0f;
    float fromPresence = 1.0f;
    bool carriedPresence = false;
    uint32_t delayMs = 0u;
    uint32_t durationMs = 0u;
    uint32_t curve = 0u; // MotionCurve
};

struct MotionSample {
    uint32_t monitorKey = 0u;
    uint32_t epoch = 0u;
    uint32_t generation = 0u;
    uint64_t transitionId = 0u;
    bool active = false;
    float progress = 0.0f;
    uint32_t count = 0u;
    MotionSampledShape shapes[kMotionMaxPlanRecords]{};
};

inline RoundlyShapeRect motion_limit_start_for_speed(
    const RoundlyShapeRect& current,
    const RoundlyShapeRect& target,
    uint32_t durationMs) noexcept {
    const float curCx = current.x + current.w * 0.5f;
    const float curCy = current.y + current.h * 0.5f;
    const float tgtCx = target.x + target.w * 0.5f;
    const float tgtCy = target.y + target.h * 0.5f;
    const float dx = curCx - tgtCx;
    const float dy = curCy - tgtCy;
    const float dist = std::hypot(dx, dy);
    const float maxDist = kMotionMaxSpeedPxPerMs * static_cast<float>(std::max(1u, durationMs));
    if (dist <= maxDist || dist <= 1e-6f) {
        return current;
    }
    const float k = maxDist / dist;
    RoundlyShapeRect out = current;
    const float newCx = tgtCx + dx * k;
    const float newCy = tgtCy + dy * k;
    out.x = newCx - out.w * 0.5f;
    out.y = newCy - out.h * 0.5f;
    return out;
}

class MotionSampler {
public:
    bool submit(
        const RoundlyMotionPlanHeader& header,
        const RoundlyMotionPlanRecord* records,
        uint64_t nowQpc,
        uint64_t qpcHz = kMotionQpcHzDefault,
        bool preferCommittedFrom = false,
        bool retainActiveRemovals = false) noexcept {
        if (!is_valid_motion_plan_header(header) || (header.count > 0u && records == nullptr)) {
            return false;
        }
        for (uint32_t i = 0; i < header.count; ++i) {
            if (!is_valid_motion_plan_record(records[i])) {
                return false;
            }
        }
        if (hasPlan_ && header.epoch == plan_.epoch && header.generation == plan_.generation &&
            header.transitionId == plan_.transitionId) {
            return false; // never apply the same target twice
        }
        if (qpcHz == 0u) {
            qpcHz = kMotionQpcHzDefault;
        }
        if (!retainActiveRemovals) {
            retainedRemovalCount_ = 0u;
        }
        const uint64_t previousQpcHz = qpcHz_;
        qpcHz_ = qpcHz;

        // Only an entirely static Move/Dissolve plan is a geometry barrier. A mixed
        // plan must keep plan_same_target semantics so moving records do not restart.
        bool hasStaticGeometryBarrier = header.count > 0u;
        for (uint32_t i = 0; i < header.count; ++i) {
            const MotionAction action = static_cast<MotionAction>(records[i].action);
            if (!motion_shape_rect_equal(records[i].from, records[i].to) ||
                (action != MotionAction::Move && action != MotionAction::Dissolve)) {
                hasStaticGeometryBarrier = false;
                break;
            }
        }

        // Repeated event for the same target: keep the running clock (do not restart it).
        // A static-geometry barrier is different: it must snap an in-flight prior plan
        // to the committed target even when that target is unchanged.
        if (!hasStaticGeometryBarrier && hasPlan_ && plan_.monitorKey == header.monitorKey &&
            plan_.epoch == header.epoch && plan_same_target(records, header.count)) {
            plan_ = header;
            return true;
        }

        const uint64_t previousStartQpc = startQpc_;
        const MotionSample current = hasPlan_ ? sample_at(nowQpc) : MotionSample{};
        RetainedRemoval nextRetained[kMotionMaxPlanRecords]{};
        uint32_t nextRetainedCount = 0u;
        if (retainActiveRemovals && hasPlan_) {
            for (uint32_t i = 0; i < count_ && nextRetainedCount < kMotionMaxPlanRecords; ++i) {
                const MotionSampledShape sampled = sample_shape_at(
                    shapes_[i], previousStartQpc, previousQpcHz, nowQpc);
                if (is_retained_removal(sampled)) {
                    nextRetained[nextRetainedCount++] = RetainedRemoval{
                        shapes_[i], previousStartQpc, previousQpcHz };
                }
            }
            for (uint32_t i = 0; i < retainedRemovalCount_ && nextRetainedCount < kMotionMaxPlanRecords; ++i) {
                const RetainedRemoval& retained = retainedRemovals_[i];
                const MotionSampledShape sampled = sample_shape_at(
                    retained.shape, retained.startQpc, retained.qpcHz, nowQpc);
                if (!is_retained_removal(sampled)) continue;
                bool duplicate = false;
                for (uint32_t j = 0; j < nextRetainedCount; ++j) {
                    if (nextRetained[j].shape.token == retained.shape.token) {
                        duplicate = true;
                        break;
                    }
                }
                if (!duplicate) nextRetained[nextRetainedCount++] = retained;
            }
        }
        hasPlan_ = true;
        plan_ = header;
        startQpc_ = header.startQpc;
        endQpc_ = motion_plan_deadline_with_records_qpc(header, records, header.count, qpcHz_);
        count_ = header.count;

        uint32_t appearIndex = 0u;
        // A single Remove contour may transfer its state to at most one returning
        // shape. Exact-token Appears reserve their Remove donors before any
        // geometric lookup, and a claimed donor leaves the retained set even when
        // it shifted.
        bool usedDonor[kMotionMaxPlanRecords]{};
        bool reservedExactDonor[kMotionMaxPlanRecords]{};
        uint64_t usedDonorTokens[kMotionMaxPlanRecords]{};
        uint32_t usedDonorCount = 0u;
        for (uint32_t i = 0; i < header.count; ++i) {
            if (static_cast<MotionAction>(records[i].action) != MotionAction::Appear) continue;
            for (uint32_t j = 0; j < current.count && j < kMotionMaxPlanRecords; ++j) {
                const MotionSampledShape& candidate = current.shapes[j];
                if (candidate.token == records[i].token &&
                    candidate.action == static_cast<uint32_t>(MotionAction::Remove) &&
                    candidate.progress < 1.0f && candidate.presence > 0.0001f) {
                    reservedExactDonor[j] = true;
                    break;
                }
            }
        }
        for (uint32_t i = 0; i < header.count; ++i) {
            const RoundlyMotionPlanRecord& r = records[i];
            const RoundlyShapeRect target = r.to;
            RoundlyShapeRect effectiveFrom = r.from;
            const MotionAction action = static_cast<MotionAction>(r.action);
            const bool staticGeometry = motion_shape_rect_equal(r.from, r.to) &&
                (action == MotionAction::Move || action == MotionAction::Dissolve);
            const MotionSampledShape* prior = nullptr;
            uint32_t priorIndex = kMotionMaxPlanRecords;
            for (uint32_t j = 0; j < current.count; ++j) {
                if (current.shapes[j].token == r.token) {
                    prior = &current.shapes[j];
                    priorIndex = j;
                    break;
                }
            }
            float fromPresence = 1.0f;
            bool carriedPresence = false;
            if (prior != nullptr) {
                carriedPresence = true;
                if (!preferCommittedFrom && !staticGeometry) {
                    effectiveFrom = prior->shape;
                }
                fromPresence = prior->presence;
                if (action == MotionAction::Appear && priorIndex < kMotionMaxPlanRecords &&
                    prior->action == static_cast<uint32_t>(MotionAction::Remove)) {
                    usedDonor[priorIndex] = true;
                    bool alreadyTracked = false;
                    for (uint32_t d = 0; d < usedDonorCount; ++d) {
                        if (usedDonorTokens[d] == prior->token) {
                            alreadyTracked = true;
                            break;
                        }
                    }
                    if (!alreadyTracked && usedDonorCount < kMotionMaxPlanRecords) {
                        usedDonorTokens[usedDonorCount++] = prior->token;
                    }
                }
            } else {
                // Token changed but same role: carry presence, and only the legacy
                // retarget mode carries the intermediate role geometry.
                uint32_t matches = 0u;
                const MotionSampledShape* rolePrior = nullptr;
                for (uint32_t j = 0; j < current.count; ++j) {
                    if (current.shapes[j].role == r.role) {
                        ++matches;
                        rolePrior = &current.shapes[j];
                    }
                }
                if (static_cast<MotionAction>(r.action) == MotionAction::Appear) {
                    // A new token is a fresh Appear unless it reverses an active Remove
                    // of the same role. A live neighbor (even a unique role) must never
                    // donate its presence to the appearing shape.
                    const MotionSampledShape* bestRemove = nullptr;
                    uint32_t bestRemoveIndex = kMotionMaxPlanRecords;
                    float bestOverlap = 0.0f;
                    float bestDistance = std::numeric_limits<float>::max();
                    for (uint32_t j = 0; j < current.count && j < kMotionMaxPlanRecords; ++j) {
                        const MotionSampledShape& candidate = current.shapes[j];
                        if (usedDonor[j] || reservedExactDonor[j]) continue;
                        if (candidate.role != r.role ||
                            candidate.action != static_cast<uint32_t>(MotionAction::Remove) ||
                            candidate.progress >= 1.0f || !(candidate.presence > 0.0001f)) {
                            continue;
                        }
                        const float overlap = motion_rect_overlap_ratio(candidate.shape, r.to);
                        if (overlap < 0.20f) continue;
                        const float candidateCx = candidate.shape.x + candidate.shape.w * 0.5f;
                        const float candidateCy = candidate.shape.y + candidate.shape.h * 0.5f;
                        const float targetCx = r.to.x + r.to.w * 0.5f;
                        const float targetCy = r.to.y + r.to.h * 0.5f;
                        const float distance = std::hypot(targetCx - candidateCx, targetCy - candidateCy);
                        if (bestRemove == nullptr || overlap > bestOverlap + 1e-4f ||
                            (std::fabs(overlap - bestOverlap) <= 1e-4f && distance < bestDistance)) {
                            bestRemove = &candidate;
                            bestRemoveIndex = j;
                            bestOverlap = overlap;
                            bestDistance = distance;
                        }
                    }
                    bool ambiguous = false;
                    if (bestRemove != nullptr) {
                        for (uint32_t j = 0; j < current.count && j < kMotionMaxPlanRecords; ++j) {
                            const MotionSampledShape& candidate = current.shapes[j];
                            if (&candidate == bestRemove || usedDonor[j] || reservedExactDonor[j] ||
                                candidate.role != r.role ||
                                candidate.action != static_cast<uint32_t>(MotionAction::Remove) ||
                                candidate.progress >= 1.0f || !(candidate.presence > 0.0001f)) {
                                continue;
                            }
                            const float overlap = motion_rect_overlap_ratio(candidate.shape, r.to);
                            if (overlap < 0.20f) continue;
                            const float candidateCx = candidate.shape.x + candidate.shape.w * 0.5f;
                            const float candidateCy = candidate.shape.y + candidate.shape.h * 0.5f;
                            const float targetCx = r.to.x + r.to.w * 0.5f;
                            const float targetCy = r.to.y + r.to.h * 0.5f;
                            const float distance = std::hypot(targetCx - candidateCx, targetCy - candidateCy);
                            if (std::fabs(overlap - bestOverlap) <= 0.05f &&
                                std::fabs(distance - bestDistance) <= 1.0f) {
                                ambiguous = true;
                                break;
                            }
                        }
                    }
                    if (bestRemove != nullptr && !ambiguous) {
                        carriedPresence = true;
                        if (!preferCommittedFrom && !staticGeometry) {
                            effectiveFrom = bestRemove->shape;
                        }
                        fromPresence = bestRemove->presence;
                        if (bestRemoveIndex < kMotionMaxPlanRecords) {
                            usedDonor[bestRemoveIndex] = true;
                            if (usedDonorCount < kMotionMaxPlanRecords) {
                                usedDonorTokens[usedDonorCount++] = bestRemove->token;
                            }
                        }
                    } else {
                        fromPresence = (!preferCommittedFrom && motion_shape_rect_equal(r.from, r.to))
                            ? 1.0f : 0.0f;
                    }
                } else if (matches == 1u && rolePrior != nullptr) {
                    // Unique role keeps identity across a synthetic readiness token for
                    // Move/Dissolve; Appear is handled above by the Remove-donor rule.
                    carriedPresence = true;
                    if (!preferCommittedFrom && !staticGeometry) {
                        effectiveFrom = rolePrior->shape;
                    }
                    fromPresence = rolePrior->presence;
                } else {
                    fromPresence = 1.0f;
                }
            }
            const uint32_t delayMs = motion_record_delay_ms(r.action, appearIndex, r.from, r.to);
            if (static_cast<MotionAction>(r.action) == MotionAction::Appear) {
                ++appearIndex;
            }
            const uint32_t durationMs = motion_record_duration_ms(r.action, r.from, r.to, header.durationMs);
            const MotionCurve curve = motion_record_curve(r.action, r.from, r.to);
            effectiveFrom = motion_limit_start_for_speed(effectiveFrom, target, durationMs);
            shapes_[i] = MotionSampledShape{};
            shapes_[i].token = r.token;
            shapes_[i].role = r.role;
            shapes_[i].action = r.action;
            shapes_[i].from = effectiveFrom;
            shapes_[i].to = target;
            shapes_[i].shape = effectiveFrom;
            shapes_[i].progress = 0.0f;
            shapes_[i].fromPresence = fromPresence;
            shapes_[i].carriedPresence = carriedPresence;
            shapes_[i].presence = fromPresence;
            shapes_[i].delayMs = delayMs;
            shapes_[i].durationMs = durationMs;
            shapes_[i].curve = static_cast<uint32_t>(curve);
        }

        retainedRemovalCount_ = 0u;
        for (uint32_t retainedIndex = 0; retainedIndex < nextRetainedCount; ++retainedIndex) {
            if (retainedRemovalCount_ >= kMotionMaxPlanRecords) break;
            const RetainedRemoval& candidate = nextRetained[retainedIndex];
            bool donorClaimed = false;
            for (uint32_t d = 0; d < usedDonorCount; ++d) {
                if (usedDonorTokens[d] == candidate.shape.token) {
                    donorClaimed = true;
                    break;
                }
            }
            if (donorClaimed) continue;
            const MotionSampledShape sampled = sample_shape_at(
                candidate.shape, candidate.startQpc, candidate.qpcHz, nowQpc);
            if (!is_retained_removal(sampled)) continue;
            bool represented = false;
            for (uint32_t i = 0; i < count_; ++i) {
                const MotionSampledShape& currentShape = shapes_[i];
                if (currentShape.token == candidate.shape.token ||
                    (currentShape.role == candidate.shape.role &&
                     motion_rect_overlap_ratio(currentShape.to, sampled.shape) >= 0.999f)) {
                    represented = true;
                    break;
                }
            }
            if (!represented) {
                retainedRemovals_[retainedRemovalCount_++] = candidate;
            }
        }
        return true;
    }

    MotionSample sample(uint64_t nowQpc) const noexcept {
        if (!hasPlan_) {
            return MotionSample{};
        }
        return sample_at(nowQpc);
    }

    bool active(uint64_t nowQpc) const noexcept {
        return hasPlan_ && (nowQpc < endQpc_ || has_active_retained_removal(nowQpc));
    }

    uint64_t next_deadline_qpc() const noexcept {
        if (!hasPlan_) return 0u;
        uint64_t deadline = endQpc_;
        for (uint32_t i = 0; i < retainedRemovalCount_; ++i) {
            const RetainedRemoval& retained = retainedRemovals_[i];
            const uint64_t delayQpc = motion_ms_to_qpc(retained.shape.delayMs, retained.qpcHz);
            const uint64_t durationQpc = motion_ms_to_qpc(retained.shape.durationMs, retained.qpcHz);
            const uint64_t retainedDeadline = motion_shape_deadline_qpc(
                retained.startQpc, delayQpc, durationQpc);
            deadline = (std::max)(deadline, retainedDeadline);
        }
        return deadline;
    }

    bool has_plan() const noexcept { return hasPlan_; }

    void clear() noexcept {
        hasPlan_ = false;
        plan_ = RoundlyMotionPlanHeader{};
        startQpc_ = 0u;
        endQpc_ = 0u;
        count_ = 0u;
        retainedRemovalCount_ = 0u;
    }

private:
    struct RetainedRemoval {
        MotionSampledShape shape{};
        uint64_t startQpc = 0u;
        uint64_t qpcHz = kMotionQpcHzDefault;
    };

    static uint64_t motion_shape_deadline_qpc(
        uint64_t startQpc, uint64_t delayQpc, uint64_t durationQpc) noexcept {
        const uint64_t offset = delayQpc > std::numeric_limits<uint64_t>::max() - durationQpc
            ? std::numeric_limits<uint64_t>::max() : delayQpc + durationQpc;
        return startQpc > std::numeric_limits<uint64_t>::max() - offset
            ? std::numeric_limits<uint64_t>::max() : startQpc + offset;
    }

    static MotionSampledShape sample_shape_at(
        const MotionSampledShape& shape, uint64_t startQpc, uint64_t qpcHz, uint64_t nowQpc) noexcept {
        MotionSampledShape out = shape;
        const uint64_t delayQpc = motion_ms_to_qpc(shape.delayMs, qpcHz);
        const uint64_t durationQpc = motion_ms_to_qpc(shape.durationMs, qpcHz);
        const float raw = motion_qpc_progress(nowQpc, startQpc, delayQpc, durationQpc);
        out.progress = raw;
        if (raw <= 0.0f) {
            out.shape = shape.from;
            out.presence = shape.fromPresence;
        } else if (raw >= 1.0f) {
            out.shape = shape.to;
            out.presence = motion_action_presence_from(shape.action, shape.fromPresence, 1.0f);
        } else {
            const float eased = motion_apply_curve(raw, static_cast<MotionCurve>(shape.curve));
            out.shape = motion_interpolate_shape(shape.from, shape.to, eased);
            out.presence = motion_action_presence_from(shape.action, shape.fromPresence, raw);
        }
        return out;
    }

    static bool is_retained_removal(const MotionSampledShape& shape) noexcept {
        return shape.action == static_cast<uint32_t>(MotionAction::Remove) &&
            shape.progress < 1.0f && shape.presence > 0.0001f && shape.token != 0u &&
            motion_shape_is_valid(shape.shape) && shape.shape.w > 0.5f && shape.shape.h > 0.5f;
    }

    bool has_active_retained_removal(uint64_t nowQpc) const noexcept {
        for (uint32_t i = 0; i < retainedRemovalCount_; ++i) {
            const RetainedRemoval& retained = retainedRemovals_[i];
            if (is_retained_removal(sample_shape_at(
                    retained.shape, retained.startQpc, retained.qpcHz, nowQpc))) {
                return true;
            }
        }
        return false;
    }

    bool plan_same_target(const RoundlyMotionPlanRecord* records, uint32_t count) const noexcept {
        if (count != count_) {
            return false;
        }
        for (uint32_t i = 0; i < count; ++i) {
            const RoundlyMotionPlanRecord& r = records[i];
            const MotionSampledShape& s = shapes_[i];
            if (r.token != s.token || r.role != s.role || r.action != s.action) {
                return false;
            }
            if (!motion_shape_rect_equal(r.to, s.to)) {
                return false;
            }
        }
        return true;
    }

    MotionSample sample_at(uint64_t nowQpc) const noexcept {
        MotionSample out{};
        out.monitorKey = plan_.monitorKey;
        out.epoch = plan_.epoch;
        out.generation = plan_.generation;
        out.transitionId = plan_.transitionId;
        out.count = count_;
        float maxRaw = 0.0f;
        for (uint32_t i = 0; i < count_; ++i) {
            const MotionSampledShape sampled = sample_shape_at(shapes_[i], startQpc_, qpcHz_, nowQpc);
            maxRaw = std::max(maxRaw, sampled.progress);
            out.shapes[i] = sampled;
        }
        if (count_ == 0u) {
            const uint64_t durQpc = motion_ms_to_qpc(plan_.durationMs, qpcHz_);
            maxRaw = motion_qpc_progress(nowQpc, startQpc_, 0u, durQpc);
        }
        for (uint32_t i = 0; i < retainedRemovalCount_ && out.count < kMotionMaxPlanRecords; ++i) {
            const RetainedRemoval& retained = retainedRemovals_[i];
            const MotionSampledShape sampled = sample_shape_at(
                retained.shape, retained.startQpc, retained.qpcHz, nowQpc);
            if (!is_retained_removal(sampled)) continue;
            bool duplicate = false;
            for (uint32_t j = 0; j < out.count; ++j) {
                const MotionSampledShape& present = out.shapes[j];
                if (present.token == sampled.token ||
                    (present.role == sampled.role &&
                     motion_rect_overlap_ratio(present.to, sampled.shape) >= 0.999f)) {
                    duplicate = true;
                    break;
                }
            }
            if (duplicate) continue;
            out.shapes[out.count++] = sampled;
            maxRaw = std::max(maxRaw, sampled.progress);
        }
        out.active = nowQpc < endQpc_ || has_active_retained_removal(nowQpc);
        out.progress = motion_clamp01(maxRaw);
        return out;
    }

    bool hasPlan_ = false;
    RoundlyMotionPlanHeader plan_{};
    MotionSampledShape shapes_[kMotionMaxPlanRecords]{};
    RetainedRemoval retainedRemovals_[kMotionMaxPlanRecords]{};
    uint64_t startQpc_ = 0u;
    uint64_t endQpc_ = 0u;
    uint64_t qpcHz_ = kMotionQpcHzDefault;
    uint32_t count_ = 0u;
    uint32_t retainedRemovalCount_ = 0u;
};

// Per-monitor pointer FIFO (v1.3): up to 32 phases per monitor, only adjacent Move for the
// same monitor/epoch/generation coalesces; Down/Up/Leave/Cancel/CaptureLost are barriers.
// Overflow drops an intermediate Move; when none exists it clears the queue with a guaranteed
// Cancel and waits for a new Down. One wake drains up to 8 events FIFO; the remainder re-arms.
class MotionPointerMailbox {
public:
    static constexpr uint32_t kMaxEventsPerMonitor = 32u;
    static constexpr uint32_t kMaxDrainPerWake = 8u;

    struct Slot {
        std::deque<RoundlyMotionPointerPayload> pending;
        bool wakeQueued = false;
        bool awaitingDown = false;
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

    // Returns true when consumer must be woken (a wake was armed for this monitor).
    bool post(const RoundlyMotionPointerPayload& p) noexcept {
        if (stopped_ || !is_valid_motion_pointer(p)) {
            return false;
        }
        Slot& slot = slots_[p.monitorKey];
        const MotionPointerPhase phase = static_cast<MotionPointerPhase>(p.phase);
        if (slot.awaitingDown && phase != MotionPointerPhase::Down) {
            return false;
        }

        if (!slot.pending.empty() && phase == MotionPointerPhase::Move &&
            static_cast<MotionPointerPhase>(slot.pending.back().phase) == MotionPointerPhase::Move &&
            slot.pending.back().monitorKey == p.monitorKey &&
            slot.pending.back().epoch == p.epoch &&
            slot.pending.back().generation == p.generation) {
            slot.pending.back() = p;
            if (!slot.wakeQueued) {
                slot.wakeQueued = true;
                ++wakes_;
                return true;
            }
            return false;
        }

        if (slot.pending.size() >= kMaxEventsPerMonitor) {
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
                slot.awaitingDown = true;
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

        if (phase == MotionPointerPhase::Down) {
            slot.awaitingDown = false;
        }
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

    size_t pending_count(uint32_t monitorKey) const noexcept {
        auto it = slots_.find(monitorKey);
        return (it == slots_.end()) ? 0u : it->second.pending.size();
    }

    bool awaiting_down(uint32_t monitorKey) const noexcept {
        auto it = slots_.find(monitorKey);
        return it != slots_.end() && it->second.awaitingDown;
    }

    uint32_t dropped_count(uint32_t monitorKey) const noexcept {
        auto it = slots_.find(monitorKey);
        return (it == slots_.end()) ? 0u : it->second.dropped;
    }

    // FIFO drain up to capacity events. If the queue empties, wakeQueued is cleared; if a
    // remainder stays pending, wakeQueued stays armed so the caller can re-enqueue one wake
    // under the same lock.
    uint32_t take_batch(uint32_t monitorKey, RoundlyMotionPointerPayload* out, uint32_t capacity) noexcept {
        auto it = slots_.find(monitorKey);
        if (it == slots_.end() || it->second.pending.empty() || out == nullptr || capacity == 0u) {
            return 0u;
        }
        Slot& slot = it->second;
        const uint32_t count = static_cast<uint32_t>(
            std::min<size_t>(static_cast<size_t>(capacity), slot.pending.size()));
        for (uint32_t i = 0; i < count; ++i) {
            out[i] = slot.pending.front();
            slot.pending.pop_front();
        }
        if (slot.pending.empty()) {
            slot.wakeQueued = false;
        }
        return count;
    }

    // Legacy single-event pop (FIFO front) kept for existing callers/tests.
    bool take_latest(uint32_t monitorKey, RoundlyMotionPointerPayload& out) noexcept {
        return take_batch(monitorKey, &out, 1u) == 1u;
    }

    // Called when a queued wake dispatch item is evicted by queue overflow: the pending
    // events must still be deliverable. Returns true when a wake should be re-enqueued.
    bool rearm_wake(uint32_t monitorKey) noexcept {
        auto it = slots_.find(monitorKey);
        if (it == slots_.end() || it->second.pending.empty()) {
            if (it != slots_.end()) {
                it->second.wakeQueued = false;
            }
            return false;
        }
        it->second.wakeQueued = false;
        return true;
    }

    // Connection break / delivery failure: drop queued phases for one monitor and wait for a
    // new Down; the old Down/Up pair must never be applied after reconnect.
    void drop_monitor(uint32_t monitorKey) noexcept {
        auto it = slots_.find(monitorKey);
        if (it != slots_.end()) {
            it->second.pending.clear();
            it->second.wakeQueued = false;
            it->second.awaitingDown = false;
        }
    }

    size_t pending_monitor_count() const noexcept {
        size_t n = 0u;
        for (const auto& kv : slots_) {
            if (!kv.second.pending.empty()) ++n;
        }
        return n;
    }

private:
    std::unordered_map<uint32_t, Slot> slots_;
    bool stopped_ = false;
    uint32_t wakes_ = 0u;
    uint32_t overflowCount_ = 0u;
};

// T1 <-> T2 source switch: PrepareRender -> first valid Ready -> 120-180 ms blend.
// Stale Ready or failure never switches the source; old T1 stays visible.
enum class SourceSwitchPhase : uint32_t {
    Idle = 0,
    Preparing = 1,
    Ready = 2,
    Blending = 3,
    Settled = 4,
    Failed = 5
};

struct SourceSwitchState {
    SourceSwitchPhase phase = SourceSwitchPhase::Idle;
    uint32_t monitorKey = 0u;
    uint32_t epoch = 0u;
    uint32_t generation = 0u;
    uint64_t transitionId = 0u;
    uint64_t prepareStartQpc = 0u;
    uint64_t readyQpc = 0u;
    uint32_t blendDurationMs = 150u;
};

inline constexpr uint32_t kMotionSourceBlendMinMs = 120u;
inline constexpr uint32_t kMotionSourceBlendMaxMs = 180u;
inline constexpr uint32_t kMotionSourceBlendDefaultMs = 150u;
inline constexpr uint32_t kMotionSourcePrepareTimeoutMs = 500u;

inline bool source_switch_begin(
    SourceSwitchState& st,
    uint32_t monitorKey,
    uint32_t epoch,
    uint32_t generation,
    uint64_t transitionId,
    uint64_t nowQpc,
    uint32_t blendDurationMs = kMotionSourceBlendDefaultMs) noexcept {
    if (monitorKey == 0u || epoch == 0u || generation == 0u || transitionId == 0u) {
        return false;
    }
    st = SourceSwitchState{};
    st.monitorKey = monitorKey;
    st.epoch = epoch;
    st.generation = generation;
    st.transitionId = transitionId;
    st.phase = SourceSwitchPhase::Preparing;
    st.prepareStartQpc = nowQpc;
    st.readyQpc = nowQpc;
    st.blendDurationMs = std::clamp(blendDurationMs, kMotionSourceBlendMinMs, kMotionSourceBlendMaxMs);
    return true;
}

inline bool source_switch_on_ready(
    SourceSwitchState& st,
    uint32_t epoch,
    uint32_t generation,
    uint64_t transitionId,
    bool firstFrameValid,
    uint64_t nowQpc,
    uint64_t qpcHz = kMotionQpcHzDefault) noexcept {
    if (st.phase != SourceSwitchPhase::Preparing) {
        return false;
    }
    const uint64_t timeoutQpc = motion_ms_to_qpc(kMotionSourcePrepareTimeoutMs, qpcHz);
    if (nowQpc > st.prepareStartQpc && (nowQpc - st.prepareStartQpc) >= timeoutQpc) {
        st.phase = SourceSwitchPhase::Failed; // prepare timeout: keep old T1, reject late Ready
        return false;
    }
    if (!firstFrameValid) {
        return false;
    }
    if (epoch != st.epoch || generation != st.generation || transitionId != st.transitionId) {
        return false; // late or stale Ready
    }
    st.phase = SourceSwitchPhase::Ready;
    st.readyQpc = nowQpc;
    return true;
}

inline bool source_switch_on_failed(
    SourceSwitchState& st,
    uint64_t transitionId) noexcept {
    if (st.phase != SourceSwitchPhase::Preparing &&
        st.phase != SourceSwitchPhase::Ready &&
        st.phase != SourceSwitchPhase::Blending) {
        return false;
    }
    if (transitionId != 0u && transitionId != st.transitionId) {
        return false;
    }
    st.phase = SourceSwitchPhase::Failed;
    return true;
}

// Device loss or system ban: fail the active switch immediately, keep old T1 visible.
inline bool source_switch_on_device_lost(SourceSwitchState& st) noexcept {
    if (st.phase == SourceSwitchPhase::Preparing ||
        st.phase == SourceSwitchPhase::Ready ||
        st.phase == SourceSwitchPhase::Blending) {
        st.phase = SourceSwitchPhase::Failed;
        return true;
    }
    return false;
}

struct SourceBlendSample {
    float progress = 0.0f;
    float oldWeight = 1.0f;
    float newWeight = 0.0f;
    bool active = false;
};

inline SourceBlendSample source_switch_sample(
    SourceSwitchState& st,
    uint64_t nowQpc,
    uint64_t qpcHz = kMotionQpcHzDefault) noexcept {
    SourceBlendSample out{};
    if (st.phase == SourceSwitchPhase::Preparing) {
        const uint64_t timeoutQpc = motion_ms_to_qpc(kMotionSourcePrepareTimeoutMs, qpcHz);
        if (nowQpc > st.prepareStartQpc && (nowQpc - st.prepareStartQpc) >= timeoutQpc) {
            st.phase = SourceSwitchPhase::Failed;
            out.active = false;
            return out; // timeout: old source remains fully visible
        }
        out.active = true; // switch in flight, old source fully visible until Ready
        return out;
    }
    if (st.phase == SourceSwitchPhase::Ready) {
        st.phase = SourceSwitchPhase::Blending;
    } else if (st.phase != SourceSwitchPhase::Blending) {
        return out; // idle/settled/failed: old source remains fully visible
    }
    const uint64_t dur = motion_ms_to_qpc(st.blendDurationMs, qpcHz);
    float t = 1.0f;
    if (dur > 0u && nowQpc < st.readyQpc + dur) {
        t = static_cast<float>(static_cast<long double>(nowQpc - st.readyQpc) /
                               static_cast<long double>(dur));
    }
    t = motion_clamp01(t);
    out.progress = t;
    out.oldWeight = 1.0f - t;
    out.newWeight = t;
    out.active = (t < 1.0f);
    if (t >= 1.0f) {
        st.phase = SourceSwitchPhase::Settled;
    }
    return out;
}

// Premultiplied edge blend: sum of weights is constant, no transparent dip, before shared mask.
struct PremultipliedBlend {
    float oldAlpha = 0.0f;
    float newAlpha = 0.0f;
    float totalAlpha = 0.0f;
};

inline PremultipliedBlend source_blend_premultiplied(float oldAlpha, float newAlpha, float t) noexcept {
    const float k = motion_clamp01(t);
    PremultipliedBlend out{};
    out.oldAlpha = motion_clamp01(oldAlpha) * (1.0f - k);
    out.newAlpha = motion_clamp01(newAlpha) * k;
    out.totalAlpha = out.oldAlpha + out.newAlpha;
    return out;
}

// ============================================================================
// v1.3 local target selection and pointer interaction (pure helper for worker/preview)
// ============================================================================

// Same contour test as GlassRenderer::HitTestShape: rounded rect with squircle corner
// extension. Input shapes must already be in renderer draw order (groups ascending).
struct MotionHitShape {
    uint64_t token = 0u;
    uint32_t role = 0u;
    uint32_t groupId = 0u;
    uint32_t action = 0u; // MotionAction; Remove is never a target
    bool ready = true;
    bool visible = true;
    float presence = 1.0f;
    RoundlyShapeRect rect{};
};

using MotionLocalTarget = MotionHitShape;

inline bool motion_shape_contains_point(const RoundlyShapeRect& s, float xPx, float yPx) noexcept {
    if (!std::isfinite(xPx) || !std::isfinite(yPx) ||
        !std::isfinite(s.x) || !std::isfinite(s.y) || !std::isfinite(s.w) || !std::isfinite(s.h) ||
        !std::isfinite(s.cornerRadius) || !std::isfinite(s.squircleExp)) {
        return false;
    }
    const float halfW = std::max(s.w * 0.5f, 0.5f);
    const float halfH = std::max(s.h * 0.5f, 0.5f);
    const float radius = std::clamp(s.cornerRadius, 0.0f, std::min(halfW, halfH));
    const float qx = std::fabs(xPx - (s.x + halfW)) - (halfW - radius);
    const float qy = std::fabs(yPx - (s.y + halfH)) - (halfH - radius);
    const float outside = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) - radius;
    if (outside <= 0.0f) {
        return true;
    }
    const float exponent = std::clamp(s.squircleExp, 2.0f, 16.0f);
    if (exponent > 2.01f && qx > 0.0f && qy > 0.0f) {
        const float nx = qx / std::max(radius, 0.5f);
        const float ny = qy / std::max(radius, 0.5f);
        if (std::pow(nx, exponent) + std::pow(ny, exponent) <= 1.0f) {
            return true;
        }
    }
    return false;
}

inline bool motion_hit_shape_is_target(const MotionHitShape& s) noexcept {
    if (s.token == 0u || !s.visible || !s.ready) {
        return false;
    }
    if (s.action == static_cast<uint32_t>(MotionAction::Remove)) {
        return false;
    }
    if (!(s.presence > 0.0001f)) {
        return false;
    }
    return true;
}

inline int motion_hit_test_shapes(const MotionHitShape* shapes, size_t count, float xPx, float yPx) noexcept {
    if (shapes == nullptr || count == 0u || !std::isfinite(xPx) || !std::isfinite(yPx)) {
        return -1;
    }
    for (size_t i = count; i-- > 0u;) {
        const MotionHitShape& s = shapes[i];
        if (!motion_hit_shape_is_target(s)) {
            continue;
        }
        if (motion_shape_contains_point(s.rect, xPx, yPx)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

inline uint64_t motion_select_target_token(const MotionHitShape* shapes, size_t count, float xPx, float yPx) noexcept {
    const int idx = motion_hit_test_shapes(shapes, count, xPx, yPx);
    return (idx >= 0) ? shapes[idx].token : 0u;
}

struct MotionLocalSample {
    bool pointerValid = false;
    float xPx = 0.0f;
    float yPx = 0.0f;
    uint64_t hoverToken = 0u;
    float hover = 0.0f;
    uint64_t hoverLeavingToken = 0u;
    float hoverLeaving = 0.0f;
    uint64_t pressToken = 0u;
    float press = 0.0f;
    uint64_t heldToken = 0u;
    bool impulse = false;
    bool active = false;
    bool dirty = false;
    uint64_t nextDeadlineQpc = 0u;
};

// Pure local interaction state for worker and preview:
// - hover spring 200 ms (damping 0.86) / exit 140 ms E;
// - press 70 ms E down, 130 ms E release to current hover;
// - Down fixes target, Move never clears physical hold and never transfers press to a neighbor;
// - leaving target fades press, returning before Up restores press on the original target only;
// - Leave/Cancel/CaptureLost/target removal clear hold; Cancel cancels the impulse immediately;
// - fast Down->Up before a frame keeps one short impulse on the same visible target;
// - motion ban / Reduced Motion clears hover and press immediately (no impulse).
class MotionLocalPointerState {
public:
    static constexpr float kMinImpulse = 0.15f;

    void set_qpc_frequency(uint64_t qpcHz) noexcept {
        qpcHz_ = (qpcHz == 0u) ? kMotionQpcHzDefault : qpcHz;
    }

    void reset() noexcept {
        pointerValid_ = false;
        xPx_ = 0.0f;
        yPx_ = 0.0f;
        lastQpc_ = 0u;
        hoverToken_ = 0u;
        hoverStartQpc_ = 0u;
        hoverFrom_ = 0.0f;
        hoverActive_ = false;
        hoverLeaveToken_ = 0u;
        hoverLeaveStartQpc_ = 0u;
        hoverLeaveFrom_ = 0.0f;
        heldToken_ = 0u;
        pressToken_ = 0u;
        pressStartQpc_ = 0u;
        pressFrom_ = 0.0f;
        pressTo_ = 0.0f;
        pressDurationMs_ = 0u;
        pressDownQpc_ = 0u;
        pressObserved_ = false;
        impulse_ = false;
        pressSegmentActive_ = false;
        dirty_ = false;
    }

    bool motion_allowed() const noexcept { return motionAllowed_; }

    void set_motion_allowed(bool allowed, uint64_t nowQpc) noexcept {
        if (!allowed) {
            const bool hadState = pointerValid_ || hoverToken_ != 0u || hoverLeaveToken_ != 0u ||
                                  pressToken_ != 0u || heldToken_ != 0u || impulse_ || pressSegmentActive_;
            clear_interaction(nowQpc);
            if (hadState || motionAllowed_) {
                dirty_ = true;
            }
            motionAllowed_ = false;
        } else {
            motionAllowed_ = true;
        }
    }

    bool consume_dirty() noexcept {
        const bool d = dirty_;
        dirty_ = false;
        return d;
    }

    bool on_phase(
        MotionPointerPhase phase,
        float xPx,
        float yPx,
        uint64_t qpc,
        const MotionLocalTarget* targets,
        size_t count) noexcept {
        if (phase == MotionPointerPhase::None || phase >= MotionPointerPhase::Count) {
            return false;
        }
        if (phase == MotionPointerPhase::Cancel || phase == MotionPointerPhase::CaptureLost) {
            clear_interaction(qpc);
            dirty_ = true;
            return true;
        }
        if (phase == MotionPointerPhase::Leave) {
            pointerValid_ = false;
            lastQpc_ = qpc;
            if (!motionAllowed_) {
                clear_interaction(qpc);
                dirty_ = true;
                return true;
            }
            set_hover_target(0u, qpc);
            if (heldToken_ != 0u) {
                const uint64_t target = heldToken_;
                const float current = (pressToken_ == target) ? press_value_at(qpc) : 0.0f;
                heldToken_ = 0u;
                impulse_ = false;
                begin_press_release(target, qpc, current, false);
            }
            dirty_ = true;
            return true;
        }
        if (!std::isfinite(xPx) || !std::isfinite(yPx)) {
            return false;
        }
        xPx_ = xPx;
        yPx_ = yPx;
        pointerValid_ = true;
        lastQpc_ = qpc;
        if (!motionAllowed_) {
            clear_interaction(qpc);
            pointerValid_ = true;
            xPx_ = xPx;
            yPx_ = yPx;
            dirty_ = true;
            return true;
        }
        if (phase == MotionPointerPhase::Down) {
            const uint64_t hit = motion_select_target_token(targets, count, xPx_, yPx_);
            set_hover_target(hit, qpc);
            pressObserved_ = false;
            impulse_ = false;
            if (hit != 0u) {
                heldToken_ = hit;
                pressDownQpc_ = qpc;
                begin_press_rise(hit, qpc);
            } else {
                heldToken_ = 0u;
                if (pressToken_ != 0u) {
                    begin_press_release(pressToken_, qpc);
                }
            }
            return true;
        }
        if (phase == MotionPointerPhase::Move) {
            const uint64_t hit = motion_select_target_token(targets, count, xPx_, yPx_);
            set_hover_target(hit, qpc);
            if (heldToken_ != 0u) {
                const MotionLocalTarget* held = find_target(targets, count, heldToken_);
                if (held == nullptr || !motion_hit_shape_is_target(*held)) {
                    heldToken_ = 0u;
                    pressToken_ = 0u;
                    pressSegmentActive_ = false;
                    impulse_ = false;
                    dirty_ = true;
                } else if (motion_shape_contains_point(held->rect, xPx_, yPx_)) {
                    if (pressToken_ != heldToken_ || pressTo_ < 0.5f) {
                        begin_press_rise(heldToken_, qpc);
                    }
                } else if (pressToken_ == heldToken_ && pressTo_ > 0.5f) {
                    begin_press_release(heldToken_, qpc);
                }
            }
            return true;
        }
        if (phase == MotionPointerPhase::Up) {
            const uint64_t hit = motion_select_target_token(targets, count, xPx_, yPx_);
            set_hover_target(hit, qpc);
            if (heldToken_ != 0u) {
                const uint64_t target = heldToken_;
                const bool fastImpulse = !pressObserved_;
                const float current = (pressToken_ == target) ? press_value_at(qpc) : 0.0f;
                heldToken_ = 0u;
                impulse_ = fastImpulse;
                begin_press_release(target, qpc, current, fastImpulse);
            }
            return true;
        }
        return false;
    }

    MotionLocalSample sample(uint64_t nowQpc, const MotionLocalTarget* targets, size_t count) noexcept {
        MotionLocalSample out{};
        if (!motionAllowed_) {
            out.dirty = dirty_;
            return out;
        }
        // Target removal / not-ready: clear hold and press immediately; hover exits or clears.
        if (heldToken_ != 0u) {
            const MotionLocalTarget* held = find_target(targets, count, heldToken_);
            if (held == nullptr || !motion_hit_shape_is_target(*held)) {
                heldToken_ = 0u;
                pressToken_ = 0u;
                pressSegmentActive_ = false;
                impulse_ = false;
                dirty_ = true;
            }
        }
        if (hoverToken_ != 0u) {
            const MotionLocalTarget* hv = find_target(targets, count, hoverToken_);
            if (hv == nullptr || !motion_hit_shape_is_target(*hv)) {
                hoverToken_ = 0u;
                hoverActive_ = false;
                dirty_ = true;
            }
        }
        if (hoverLeaveToken_ != 0u) {
            const MotionLocalTarget* lv = find_target(targets, count, hoverLeaveToken_);
            if (lv == nullptr || !motion_hit_shape_is_target(*lv)) {
                hoverLeaveToken_ = 0u;
                hoverLeaveFrom_ = 0.0f;
            }
        }
        if (pressToken_ != 0u) {
            const MotionLocalTarget* pt = find_target(targets, count, pressToken_);
            if (pt == nullptr || !motion_hit_shape_is_target(*pt)) {
                pressToken_ = 0u;
                pressSegmentActive_ = false;
                impulse_ = false;
                dirty_ = true;
            }
        }

        // Settle finished segments so idle waits with no deadline.
        if (hoverToken_ != 0u && hoverActive_ &&
            elapsed_ms(nowQpc, hoverStartQpc_) >= static_cast<float>(kMotionHoverPeriodDefaultMs)) {
            hoverActive_ = false;
        }
        if (hoverLeaveToken_ != 0u &&
            elapsed_ms(nowQpc, hoverLeaveStartQpc_) >= static_cast<float>(kMotionHoverExitDefaultMs)) {
            hoverLeaveToken_ = 0u;
            hoverLeaveFrom_ = 0.0f;
        }
        if (pressToken_ != 0u && pressSegmentActive_ &&
            elapsed_ms(nowQpc, pressStartQpc_) >= static_cast<float>(pressDurationMs_)) {
            pressSegmentActive_ = false;
            if (pressTo_ <= 0.0f && heldToken_ != pressToken_) {
                pressToken_ = 0u;
                impulse_ = false;
            }
        }
        if (heldToken_ != 0u) {
            pressObserved_ = true; // a frame observed the physical hold
        }

        out.pointerValid = pointerValid_;
        out.xPx = xPx_;
        out.yPx = yPx_;
        out.hoverToken = hoverToken_;
        out.hover = hover_value_at(nowQpc);
        out.hoverLeavingToken = hoverLeaveToken_;
        out.hoverLeaving = hover_leave_value_at(nowQpc);
        out.pressToken = pressToken_;
        out.press = press_value_at(nowQpc);
        out.heldToken = heldToken_;
        out.impulse = impulse_;
        out.dirty = dirty_;

        uint64_t next = 0u;
        auto consider = [&next](uint64_t deadline) {
            if (deadline != 0u && (next == 0u || deadline < next)) {
                next = deadline;
            }
        };
        if (hoverToken_ != 0u && hoverActive_) {
            consider(hoverStartQpc_ + ms_to_qpc(static_cast<uint32_t>(kMotionHoverPeriodDefaultMs)));
        }
        if (hoverLeaveToken_ != 0u) {
            consider(hoverLeaveStartQpc_ + ms_to_qpc(kMotionHoverExitDefaultMs));
        }
        if (pressToken_ != 0u && pressSegmentActive_) {
            consider(pressStartQpc_ + ms_to_qpc(pressDurationMs_));
        }
        out.nextDeadlineQpc = next;
        out.active = (next != 0u);
        return out;
    }

    bool active(uint64_t nowQpc, const MotionLocalTarget* targets, size_t count) noexcept {
        return sample(nowQpc, targets, count).active;
    }

    uint64_t next_deadline_qpc(uint64_t nowQpc, const MotionLocalTarget* targets, size_t count) noexcept {
        return sample(nowQpc, targets, count).nextDeadlineQpc;
    }

private:
    static const MotionLocalTarget* find_target(const MotionLocalTarget* targets, size_t count, uint64_t token) noexcept {
        if (targets == nullptr || token == 0u) {
            return nullptr;
        }
        for (size_t i = 0; i < count; ++i) {
            if (targets[i].token == token) {
                return &targets[i];
            }
        }
        return nullptr;
    }

    uint64_t ms_to_qpc(uint32_t ms) const noexcept {
        return motion_ms_to_qpc(ms, qpcHz_);
    }

    float elapsed_ms(uint64_t nowQpc, uint64_t startQpc) const noexcept {
        if (nowQpc <= startQpc) {
            return 0.0f;
        }
        return static_cast<float>(static_cast<long double>(nowQpc - startQpc) * 1000.0L /
                                  static_cast<long double>(qpcHz_));
    }

    float hover_value_at(uint64_t nowQpc) const noexcept {
        if (hoverToken_ == 0u) {
            return 0.0f;
        }
        const float elapsed = elapsed_ms(nowQpc, hoverStartQpc_);
        if (elapsed >= kMotionHoverPeriodDefaultMs) {
            return 1.0f;
        }
        const float response = motion_spring_response(elapsed, MotionHoverSpring{});
        return motion_clamp01(hoverFrom_ + (1.0f - hoverFrom_) * response);
    }

    float hover_leave_value_at(uint64_t nowQpc) const noexcept {
        if (hoverLeaveToken_ == 0u) {
            return 0.0f;
        }
        const float elapsed = elapsed_ms(nowQpc, hoverLeaveStartQpc_);
        if (elapsed >= static_cast<float>(kMotionHoverExitDefaultMs)) {
            return 0.0f;
        }
        return motion_clamp01(hoverLeaveFrom_ *
            (1.0f - motion_ease_out_cubic(elapsed / static_cast<float>(kMotionHoverExitDefaultMs))));
    }

    float press_value_at(uint64_t nowQpc) const noexcept {
        if (pressToken_ == 0u) {
            return 0.0f;
        }
        if (pressDurationMs_ == 0u) {
            return motion_clamp01(pressTo_);
        }
        const float elapsed = elapsed_ms(nowQpc, pressStartQpc_);
        const float t = motion_clamp01(elapsed / static_cast<float>(pressDurationMs_));
        return motion_clamp01(pressFrom_ + (pressTo_ - pressFrom_) * motion_ease_out_cubic(t));
    }

    void clear_interaction(uint64_t nowQpc) noexcept {
        pointerValid_ = false;
        lastQpc_ = nowQpc;
        hoverToken_ = 0u;
        hoverStartQpc_ = 0u;
        hoverFrom_ = 0.0f;
        hoverActive_ = false;
        hoverLeaveToken_ = 0u;
        hoverLeaveStartQpc_ = 0u;
        hoverLeaveFrom_ = 0.0f;
        heldToken_ = 0u;
        pressToken_ = 0u;
        pressStartQpc_ = 0u;
        pressFrom_ = 0.0f;
        pressTo_ = 0.0f;
        pressDurationMs_ = 0u;
        pressDownQpc_ = 0u;
        pressObserved_ = false;
        impulse_ = false;
        pressSegmentActive_ = false;
    }

    void set_hover_target(uint64_t newToken, uint64_t qpc) noexcept {
        if (newToken == hoverToken_) {
            return;
        }
        const float oldValue = hover_value_at(qpc);
        if (hoverToken_ != 0u && oldValue > 0.0f) {
            hoverLeaveToken_ = hoverToken_;
            hoverLeaveStartQpc_ = qpc;
            hoverLeaveFrom_ = oldValue;
        }
        hoverToken_ = newToken;
        hoverStartQpc_ = qpc;
        hoverFrom_ = 0.0f;
        hoverActive_ = (newToken != 0u);
        dirty_ = true;
    }

    void begin_press_rise(uint64_t token, uint64_t qpc) noexcept {
        if (token == 0u) {
            return;
        }
        const float current = (pressToken_ == token) ? press_value_at(qpc) : 0.0f;
        if (pressToken_ != token && pressToken_ != 0u) {
            // Never transfer press to another target; drop the old fading press.
            pressToken_ = 0u;
            pressSegmentActive_ = false;
        }
        pressToken_ = token;
        pressStartQpc_ = qpc;
        pressFrom_ = current;
        pressTo_ = 1.0f;
        pressDurationMs_ = kMotionPressDurationMs;
        pressSegmentActive_ = (current < 1.0f - 1e-6f);
        dirty_ = true;
    }

    void begin_press_release(
        uint64_t token,
        uint64_t qpc,
        float fromOverride = -1.0f,
        bool forceImpulseFloor = false) noexcept {
        if (token == 0u) {
            pressToken_ = 0u;
            pressSegmentActive_ = false;
            return;
        }
        float current = (pressToken_ == token) ? press_value_at(qpc) : 0.0f;
        if (fromOverride >= 0.0f) {
            current = fromOverride;
        }
        if (forceImpulseFloor && current < 1e-4f) {
            current = kMinImpulse;
        }
        pressToken_ = token;
        pressStartQpc_ = qpc;
        pressFrom_ = motion_clamp01(current);
        pressTo_ = 0.0f;
        pressDurationMs_ = kMotionPressReleaseDurationMs;
        pressSegmentActive_ = (pressFrom_ > 1e-4f);
        if (!pressSegmentActive_) {
            pressToken_ = 0u;
        }
        dirty_ = true;
    }

    uint64_t qpcHz_ = kMotionQpcHzDefault;
    bool motionAllowed_ = true;
    bool pointerValid_ = false;
    float xPx_ = 0.0f;
    float yPx_ = 0.0f;
    uint64_t lastQpc_ = 0u;

    uint64_t hoverToken_ = 0u;
    uint64_t hoverStartQpc_ = 0u;
    float hoverFrom_ = 0.0f;
    bool hoverActive_ = false;
    uint64_t hoverLeaveToken_ = 0u;
    uint64_t hoverLeaveStartQpc_ = 0u;
    float hoverLeaveFrom_ = 0.0f;

    uint64_t heldToken_ = 0u;
    uint64_t pressToken_ = 0u;
    uint64_t pressStartQpc_ = 0u;
    float pressFrom_ = 0.0f;
    float pressTo_ = 0.0f;
    uint32_t pressDurationMs_ = 0u;
    uint64_t pressDownQpc_ = 0u;
    bool pressObserved_ = false;
    bool impulse_ = false;
    bool pressSegmentActive_ = false;

    bool dirty_ = false;
};

inline void motion_local_weights_for_token(
    const MotionLocalSample& sample,
    uint64_t token,
    float& hover,
    float& press) noexcept {
    hover = 0.0f;
    press = 0.0f;
    if (token == 0u) {
        return;
    }
    if (token == sample.hoverToken) {
        hover = sample.hover;
    } else if (token == sample.hoverLeavingToken) {
        hover = sample.hoverLeaving;
    }
    if (token == sample.pressToken) {
        press = sample.press;
    }
}

// Wire helpers for constructing payload bytes (header + count records).
inline std::vector<uint8_t> motion_encode_plan(
    const RoundlyMotionPlanHeader& header,
    const RoundlyMotionPlanRecord* records) {
    const uint32_t bytes = motion_plan_wire_size(header.count);
    std::vector<uint8_t> out(bytes, 0u);
    if (bytes == 0u || (header.count > 0u && records == nullptr)) {
        return {};
    }
    std::memcpy(out.data(), &header, sizeof(header));
    if (header.count > 0u) {
        std::memcpy(out.data() + sizeof(header), records,
                    static_cast<size_t>(header.count) * sizeof(RoundlyMotionPlanRecord));
    }
    return out;
}

} // namespace roundly

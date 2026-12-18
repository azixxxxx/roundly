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

inline float motion_rect_area(const RoundlyShapeRect& r) noexcept {
    if (r.w <= 0.0f || r.h <= 0.0f) {
        return 0.0f;
    }
    return r.w * r.h;
}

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

// Pure sampler state machine: retarget cancels previous plan, continues from current position,
// limits speed against overshoot and never moves outside the from/to bounding box.
inline constexpr float kMotionMaxSpeedPxPerMs = 6.0f;

struct MotionSampledShape {
    uint64_t token = 0u;
    uint32_t role = 0u;
    uint32_t action = 0u;
    RoundlyShapeRect from{};
    RoundlyShapeRect to{};
    RoundlyShapeRect shape{};
    float progress = 0.0f;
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
        uint64_t qpcHz = kMotionQpcHzDefault) noexcept {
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
        qpcHz_ = qpcHz;

        const MotionSample current = hasPlan_ ? sample_at(nowQpc) : MotionSample{};
        hasPlan_ = true;
        plan_ = header;
        startQpc_ = header.startQpc;
        endQpc_ = motion_plan_deadline_qpc(header, qpcHz_);
        count_ = header.count;

        for (uint32_t i = 0; i < header.count; ++i) {
            const RoundlyMotionPlanRecord& r = records[i];
            const RoundlyShapeRect target = r.to;
            RoundlyShapeRect effectiveFrom = r.from;
            const MotionSampledShape* prior = nullptr;
            for (uint32_t j = 0; j < current.count; ++j) {
                if (current.shapes[j].token == r.token) {
                    prior = &current.shapes[j];
                    break;
                }
            }
            if (prior != nullptr) {
                effectiveFrom = prior->shape;
            } else {
                // Token changed but same role: continue from the current role shape when unique.
                uint32_t matches = 0u;
                const MotionSampledShape* rolePrior = nullptr;
                for (uint32_t j = 0; j < current.count; ++j) {
                    if (current.shapes[j].role == r.role) {
                        ++matches;
                        rolePrior = &current.shapes[j];
                    }
                }
                if (matches == 1u && rolePrior != nullptr) {
                    effectiveFrom = rolePrior->shape;
                }
            }
            effectiveFrom = motion_limit_start_for_speed(effectiveFrom, target, header.durationMs);
            shapes_[i] = MotionSampledShape{};
            shapes_[i].token = r.token;
            shapes_[i].role = r.role;
            shapes_[i].action = r.action;
            shapes_[i].from = effectiveFrom;
            shapes_[i].to = target;
            shapes_[i].shape = effectiveFrom;
            shapes_[i].progress = 0.0f;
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
        return hasPlan_ && nowQpc < endQpc_;
    }

    uint64_t next_deadline_qpc() const noexcept {
        return hasPlan_ ? endQpc_ : 0u;
    }

    bool has_plan() const noexcept { return hasPlan_; }

    void clear() noexcept {
        hasPlan_ = false;
        plan_ = RoundlyMotionPlanHeader{};
        startQpc_ = 0u;
        endQpc_ = 0u;
        count_ = 0u;
    }

private:
    MotionSample sample_at(uint64_t nowQpc) const noexcept {
        MotionSample out{};
        out.monitorKey = plan_.monitorKey;
        out.epoch = plan_.epoch;
        out.generation = plan_.generation;
        out.transitionId = plan_.transitionId;
        out.count = count_;
        const uint64_t span = (endQpc_ > startQpc_) ? (endQpc_ - startQpc_) : 0u;
        float raw = 1.0f;
        if (nowQpc <= startQpc_) {
            raw = 0.0f;
        } else if (span == 0u || nowQpc >= endQpc_) {
            raw = 1.0f;
        } else {
            raw = static_cast<float>(static_cast<long double>(nowQpc - startQpc_) /
                                     static_cast<long double>(span));
        }
        const float clamped = motion_clamp01(raw);
        const float eased = motion_ease_out_cubic(clamped);
        out.progress = clamped;
        out.active = (nowQpc < endQpc_);
        for (uint32_t i = 0; i < count_; ++i) {
            MotionSampledShape s = shapes_[i];
            s.progress = clamped;
            s.shape = motion_interpolate_shape(s.from, s.to, eased);
            out.shapes[i] = s;
        }
        return out;
    }

    bool hasPlan_ = false;
    RoundlyMotionPlanHeader plan_{};
    MotionSampledShape shapes_[kMotionMaxPlanRecords]{};
    uint64_t startQpc_ = 0u;
    uint64_t endQpc_ = 0u;
    uint64_t qpcHz_ = kMotionQpcHzDefault;
    uint32_t count_ = 0u;
};

// Per-monitor pointer mailbox: one latest coordinate, one wake on empty -> non-empty, stop on exit.
class MotionPointerMailbox {
public:
    struct Slot {
        bool hasPending = false;
        bool wakeQueued = false;
        RoundlyMotionPointerPayload payload{};
    };

    void reset() noexcept {
        slots_.clear();
        stopped_ = false;
        wakes_ = 0u;
    }

    void stop() noexcept {
        slots_.clear();
        stopped_ = true;
    }

    bool stopped() const noexcept { return stopped_; }
    uint32_t wake_count() const noexcept { return wakes_; }

    // Returns true when consumer must be woken (queue was empty for this monitor).
    bool post(const RoundlyMotionPointerPayload& p) noexcept {
        if (stopped_ || !is_valid_motion_pointer(p)) {
            return false;
        }
        Slot& slot = slots_[p.monitorKey];
        slot.payload = p;
        slot.hasPending = true;
        if (!slot.wakeQueued) {
            slot.wakeQueued = true;
            ++wakes_;
            return true;
        }
        return false;
    }

    bool has_pending(uint32_t monitorKey) const noexcept {
        auto it = slots_.find(monitorKey);
        return it != slots_.end() && it->second.hasPending;
    }

    bool take_latest(uint32_t monitorKey, RoundlyMotionPointerPayload& out) noexcept {
        auto it = slots_.find(monitorKey);
        if (it == slots_.end() || !it->second.hasPending) {
            return false;
        }
        out = it->second.payload;
        it->second.hasPending = false;
        it->second.wakeQueued = false;
        return true;
    }

    // Called when a queued wake dispatch item is evicted by queue overflow: the pending
    // coordinate must still be deliverable. Returns true when a wake should be re-enqueued.
    bool rearm_wake(uint32_t monitorKey) noexcept {
        auto it = slots_.find(monitorKey);
        if (it == slots_.end() || !it->second.hasPending) {
            if (it != slots_.end()) {
                it->second.wakeQueued = false;
            }
            return false;
        }
        it->second.wakeQueued = false;
        return true;
    }

    size_t pending_monitor_count() const noexcept {
        size_t n = 0u;
        for (const auto& kv : slots_) {
            if (kv.second.hasPending) ++n;
        }
        return n;
    }

private:
    std::unordered_map<uint32_t, Slot> slots_;
    bool stopped_ = false;
    uint32_t wakes_ = 0u;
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
    uint64_t readyQpc = 0u;
    uint32_t blendDurationMs = 150u;
};

inline constexpr uint32_t kMotionSourceBlendMinMs = 120u;
inline constexpr uint32_t kMotionSourceBlendMaxMs = 180u;
inline constexpr uint32_t kMotionSourceBlendDefaultMs = 150u;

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
    uint64_t nowQpc) noexcept {
    if (!firstFrameValid || st.phase != SourceSwitchPhase::Preparing) {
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
    if (st.phase != SourceSwitchPhase::Preparing && st.phase != SourceSwitchPhase::Ready) {
        return false;
    }
    if (transitionId != 0u && transitionId != st.transitionId) {
        return false;
    }
    st.phase = SourceSwitchPhase::Failed;
    return true;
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
    if (st.phase != SourceSwitchPhase::Ready && st.phase != SourceSwitchPhase::Blending) {
        return out; // old source remains fully visible
    }
    if (st.phase == SourceSwitchPhase::Ready) {
        st.phase = SourceSwitchPhase::Blending;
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

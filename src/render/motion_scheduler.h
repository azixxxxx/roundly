#pragma once

// Roundly v1.2 render motion cadence scheduler (stream D).
// Pure timing policy: no immediate context, no Present, no OS handles.
// Deadlines are skipped instead of queued; after settle the wait returns INFINITE.

#include "roundly_motion.h"
#include "roundly_ipc.h"
#include "roundly_appearance.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <vector>

namespace roundly {

inline constexpr uint32_t kMotionSchedulerInfiniteTimeoutMs = 0xFFFFFFFFu;
inline constexpr uint32_t kMotionSchedulerDefaultRefreshMs = 8u; // 120 Hz step 8.33 ms rounded down for wait

// True when a submitted plan has settled and still needs its final settled frame:
// the deadline was not yet consumed (final frame not presented) and the plan is inactive.
// Once the final frame clears the plan and deadline, this returns false and the loop waits INFINITE.
inline bool motion_plan_should_clear_after_frame(
    bool active,
    bool hasPlan,
    uint64_t deadlineQpc) noexcept {
    return hasPlan && !active && deadlineQpc != 0u;
}

// The render loop submits the exact committed target for its final Present. Keep that frame
// armed until Present succeeds; otherwise an expired plan can clear pending Ready first.
class WorkerMotionFinalFrame {
public:
    void arm() noexcept { pending_ = true; }
    bool pending() const noexcept { return pending_; }
    bool needed(bool active, bool hasPlan, uint64_t deadlineQpc) const noexcept {
        return pending_ || motion_plan_should_clear_after_frame(active, hasPlan, deadlineQpc);
    }
    bool consume_after_present() noexcept {
        const bool wasPending = pending_;
        pending_ = false;
        return wasPending;
    }
    void reset() noexcept { pending_ = false; }

private:
    bool pending_ = false;
};

// Returns the wait timeout in ms for the render loop:
// - inactive: INFINITE (no periodic timer, no Present)
// - due or overdue: 0 (serve now, skip missed ticks)
// - active: ceil(remaining ms), bounded by refresh
// Deadline semantics for motion_scheduler_timeout_ms:
// - returns wait until the precomputed nearest frame deadline (caller caps by frame cadence);
// - due/overdue returns 0 so missed ticks are skipped rather than queued;
// - inactive returns INFINITE (no periodic timer, no Present).
// All late/remaining arithmetic is subtraction-based to stay safe near uint64 limits.
inline uint32_t motion_scheduler_timeout_ms(
    uint64_t nowQpc,
    uint64_t deadlineQpc,
    bool active,
    uint64_t qpcHz = kMotionQpcHzDefault) noexcept {
    if (!active) {
        return kMotionSchedulerInfiniteTimeoutMs;
    }
    if (deadlineQpc <= nowQpc) {
        return 0u;
    }
    if (qpcHz == 0u) {
        qpcHz = kMotionQpcHzDefault;
    }
    const uint64_t delta = deadlineQpc - nowQpc;
    const long double ms = static_cast<long double>(delta) * 1000.0L / static_cast<long double>(qpcHz);
    if (ms <= 0.0L) {
        return 0u;
    }
    if (ms >= static_cast<long double>(kMotionSchedulerInfiniteTimeoutMs - 1u)) {
        return kMotionSchedulerInfiniteTimeoutMs - 1u;
    }
    const uint64_t rounded = static_cast<uint64_t>(std::ceil(ms));
    return static_cast<uint32_t>(rounded);
}

// Advances the next deadline after a wake: if several ticks were missed, skip them all
// and continue from now + refresh (never a catch-up burst of Present calls).
inline uint64_t motion_scheduler_next_deadline(
    uint64_t nowQpc,
    uint64_t deadlineQpc,
    bool active,
    uint64_t qpcHz = kMotionQpcHzDefault,
    uint32_t refreshMs = kMotionSchedulerDefaultRefreshMs) noexcept {
    if (!active) {
        return 0u;
    }
    if (qpcHz == 0u) {
        qpcHz = kMotionQpcHzDefault;
    }
    const uint64_t refresh = std::max<uint64_t>(1u, motion_ms_to_qpc(refreshMs, qpcHz));
    if (deadlineQpc > nowQpc) {
        return deadlineQpc;
    }
    if (nowQpc > std::numeric_limits<uint64_t>::max() - refresh) {
        return std::numeric_limits<uint64_t>::max();
    }
    return nowQpc + refresh;
}

// True when a wake at nowQpc is late by more than one full refresh interval.
inline bool motion_scheduler_skipped_missed_tick(
    uint64_t nowQpc,
    uint64_t deadlineQpc,
    uint64_t qpcHz = kMotionQpcHzDefault,
    uint32_t refreshMs = kMotionSchedulerDefaultRefreshMs) noexcept {
    if (qpcHz == 0u) {
        qpcHz = kMotionQpcHzDefault;
    }
    const uint64_t refresh = std::max<uint64_t>(1u, motion_ms_to_qpc(refreshMs, qpcHz));
    // Safe late amount: never add refresh to a deadline near UINT64_MAX.
    if (nowQpc < deadlineQpc) {
        return false;
    }
    return (nowQpc - deadlineQpc) >= refresh;
}

// T2 crossfade permission: system animations off, Battery Saver and High Contrast forbid
// a timed transition, so the renderer must swap immediately without extra frames.
inline bool motion_crossfade_allowed(
    bool systemAnimationsEnabled,
    bool batterySaverActive,
    bool highContrast) noexcept {
    return should_enable_motion_effects(systemAnimationsEnabled, batterySaverActive, highContrast);
}

// True when an in-flight crossfade must complete immediately (no additional fade frames).
inline bool motion_crossfade_should_complete(
    bool systemAnimationsEnabled,
    bool batterySaverActive,
    bool highContrast,
    bool renderEnabled,
    bool tierSupportsCrossfade,
    uint32_t elapsedMs,
    uint32_t durationMs) noexcept {
    if (!renderEnabled || !tierSupportsCrossfade || durationMs == 0u) {
        return true;
    }
    if (!motion_crossfade_allowed(systemAnimationsEnabled, batterySaverActive, highContrast)) {
        return true;
    }
    return elapsedMs >= durationMs;
}

struct MotionCadenceStats {
    size_t count = 0u;
    double avgIntervalMs = 0.0;
    double p95IntervalMs = 0.0;
    double maxIntervalMs = 0.0;
    double over150PeriodRatio = 0.0;
    size_t missedDeadlineSkips = 0u;
};

// Offline metric helper for the 120 Hz goal: p95 <= 10 ms, share of intervals > 1.5 period < 1%.
inline MotionCadenceStats compute_motion_cadence_stats(
    const std::vector<uint64_t>& timestampsQpc,
    double displayPeriodMs = 8.33,
    uint64_t qpcHz = kMotionQpcHzDefault) {
    MotionCadenceStats out{};
    if (timestampsQpc.size() < 2u || qpcHz == 0u || displayPeriodMs <= 0.0) {
        return out;
    }
    std::vector<double> intervals;
    intervals.reserve(timestampsQpc.size() - 1u);
    for (size_t i = 1; i < timestampsQpc.size(); ++i) {
        const uint64_t dt = (timestampsQpc[i] >= timestampsQpc[i - 1u])
            ? (timestampsQpc[i] - timestampsQpc[i - 1u])
            : 0u;
        const double ms = static_cast<double>(static_cast<long double>(dt) * 1000.0L /
                                              static_cast<long double>(qpcHz));
        intervals.push_back(ms);
    }
    out.count = intervals.size();
    double sum = 0.0;
    size_t over = 0u;
    const double threshold = displayPeriodMs * 1.5;
    for (double v : intervals) {
        sum += v;
        out.maxIntervalMs = std::max(out.maxIntervalMs, v);
        if (v > threshold) ++over;
    }
    out.avgIntervalMs = sum / static_cast<double>(intervals.size());
    std::vector<double> sorted = intervals;
    std::sort(sorted.begin(), sorted.end());
    const size_t idx = std::min(sorted.size() - 1u, static_cast<size_t>(std::ceil(0.95 * sorted.size())) - 1u);
    out.p95IntervalMs = sorted[idx];
    out.over150PeriodRatio = static_cast<double>(over) / static_cast<double>(intervals.size());
    return out;
}

// S2 worker timing and interaction state. Everything in this block is pure CPU code so
// the render runner can exercise input, readiness and idle behavior without a GPU.
inline constexpr uint32_t kWorkerInvalidShape = std::numeric_limits<uint32_t>::max();
inline constexpr uint32_t kWorkerSourceReadyTimeoutMs = 500u;

enum class WorkerFrameSource : uint32_t {
    None = 0u,
    Transparent = 1u,
    Wallpaper = 2u,
    WgcWindow = 3u,
    SolidFallback = 4u,
    SyntheticFallback = 5u,
};

// Identity of the exact surface/layout/source state that produced a first frame.
// Ready is allowed only while this snapshot is valid and unchanged across Present.
struct WorkerReadyFrameSnapshot {
    uint64_t surfaceIdentity = 0u;
    uint64_t layoutRevision = 0u;
    uint64_t sourceGeneration = 0u;
    uint64_t wallpaperGeneration = 0u;
    uint32_t widthPx = 0u;
    uint32_t heightPx = 0u;
    uint32_t shapeCount = 0u;
    bool layoutGeometryValid = false;
    bool prepPending = true;
    bool hasBackdrop = false;
    bool hasBlurredBackdrop = false;
    bool hasLiveBackdrop = false;
    bool syntheticFallback = false;
    WorkerFrameSource source = WorkerFrameSource::None;

    bool valid() const noexcept {
        if (surfaceIdentity == 0u || !layoutGeometryValid || shapeCount == 0u ||
            widthPx == 0u || heightPx == 0u || prepPending ||
            sourceGeneration != wallpaperGeneration) {
            return false;
        }
        if (source == WorkerFrameSource::WgcWindow) return hasLiveBackdrop;
        if (source != WorkerFrameSource::Wallpaper && source != WorkerFrameSource::SolidFallback) {
            return false;
        }
        return hasBackdrop && hasBlurredBackdrop && !syntheticFallback;
    }

    bool same_identity(const WorkerReadyFrameSnapshot& other) const noexcept {
        return surfaceIdentity == other.surfaceIdentity &&
               layoutRevision == other.layoutRevision &&
               sourceGeneration == other.sourceGeneration &&
               wallpaperGeneration == other.wallpaperGeneration &&
               widthPx == other.widthPx && heightPx == other.heightPx &&
               shapeCount == other.shapeCount &&
               layoutGeometryValid == other.layoutGeometryValid &&
               prepPending == other.prepPending &&
               hasBackdrop == other.hasBackdrop &&
               hasBlurredBackdrop == other.hasBlurredBackdrop &&
               hasLiveBackdrop == other.hasLiveBackdrop &&
               syntheticFallback == other.syntheticFallback &&
               source == other.source;
    }
};

enum class WorkerDirtyFlag : uint32_t {
    None = 0u,
    Motion = 1u << 0,
    Pointer = 1u << 1,
    Style = 1u << 2,
    Backdrop = 1u << 3,
    Crossfade = 1u << 4,
    Source = 1u << 5,
    Layout = 1u << 6,
    Accessibility = 1u << 7,
};

inline uint64_t worker_frame_period_qpc(uint64_t qpcHz, uint32_t refreshHz) noexcept {
    if (qpcHz == 0u) qpcHz = kMotionQpcHzDefault;
    const uint32_t hz = std::clamp(refreshHz == 0u ? 60u : refreshHz, 30u, 360u);
    const long double ticks = static_cast<long double>(qpcHz) / static_cast<long double>(hz);
    if (ticks >= static_cast<long double>(std::numeric_limits<uint64_t>::max())) {
        return std::numeric_limits<uint64_t>::max();
    }
    return std::max<uint64_t>(1u, static_cast<uint64_t>(ticks + 0.5L));
}

inline uint64_t worker_next_frame_deadline(
    uint64_t nowQpc,
    uint64_t previousDeadlineQpc,
    bool active,
    uint64_t qpcHz,
    uint32_t refreshHz) noexcept {
    if (!active) return 0u;
    const uint64_t period = worker_frame_period_qpc(qpcHz, refreshHz);
    if (previousDeadlineQpc > nowQpc) return previousDeadlineQpc;
    if (nowQpc > std::numeric_limits<uint64_t>::max() - period) {
        return std::numeric_limits<uint64_t>::max();
    }
    return nowQpc + period;
}

struct WorkerDeadlineSet {
    uint64_t motion = 0u;
    uint64_t pointer = 0u;
    uint64_t style = 0u;
    uint64_t source = 0u;
    uint64_t crossfade = 0u;
    uint64_t readyTimeout = 0u;
    uint64_t frameGate = 0u;

    uint64_t nearest() const noexcept {
        uint64_t out = 0u;
        const auto take = [&out](uint64_t value) {
            if (value != 0u && (out == 0u || value < out)) out = value;
        };
        take(motion);
        take(pointer);
        take(style);
        take(source);
        take(crossfade);
        take(readyTimeout);
        take(frameGate);
        return out;
    }

    void clear() noexcept {
        motion = pointer = style = source = crossfade = readyTimeout = frameGate = 0u;
    }
};

// Sign matches sdSquircleL2Fast in roundly_glass.hlsl: negative is inside.
inline float worker_shape_sdf(const RoundlyShapeRect& shape, float x, float y) noexcept {
    if (!std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(shape.x) || !std::isfinite(shape.y) ||
        !std::isfinite(shape.w) || !std::isfinite(shape.h) ||
        shape.w <= 0.0f || shape.h <= 0.0f) {
        return std::numeric_limits<float>::infinity();
    }
    const float minSide = std::min(shape.w, shape.h);
    const float radius = std::clamp(std::isfinite(shape.cornerRadius) ? shape.cornerRadius : 0.0f, 0.0f, minSide * 0.5f);
    const float halfX = std::max(shape.w * 0.5f, 0.5f);
    const float halfY = std::max(shape.h * 0.5f, 0.5f);
    const float innerX = std::max(halfX - radius, 0.0f);
    const float innerY = std::max(halfY - radius, 0.0f);
    const float qx = std::fabs(x - (shape.x + halfX)) - innerX;
    const float qy = std::fabs(y - (shape.y + halfY)) - innerY;
    if (qx > 0.0f && qy > 0.0f) {
        const float exponent = std::clamp(std::isfinite(shape.squircleExp) ? shape.squircleExp : 2.0f, 2.0f, 16.0f);
        if (exponent > 2.05f) {
            const float sx = std::max(qx, 1e-5f);
            const float sy = std::max(qy, 1e-5f);
            const float nx = std::pow(sx, exponent - 1.0f);
            const float ny = std::pow(sy, exponent - 1.0f);
            const float f = std::pow(std::max(nx * sx + ny * sy, 1e-5f), 1.0f / exponent);
            return f - radius;
        }
        return std::hypot(qx, qy) - radius;
    }
    return std::max(qx, qy) - radius;
}

inline uint32_t worker_hit_test(
    const RoundlyShapeRect* shapes,
    uint32_t count,
    float x,
    float y) noexcept {
    if (!shapes || count == 0u || count > kMotionMaxPlanRecords ||
        !std::isfinite(x) || !std::isfinite(y)) {
        return kWorkerInvalidShape;
    }
    std::vector<uint32_t> order;
    order.reserve(count);
    for (uint32_t i = 0u; i < count; ++i) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [shapes](uint32_t a, uint32_t b) {
        return shapes[a].groupId < shapes[b].groupId;
    });

    uint32_t best = kWorkerInvalidShape;
    uint32_t bestElement = kWorkerInvalidShape;
    float bestDistance = std::numeric_limits<float>::infinity();
    float bestElementDistance = std::numeric_limits<float>::infinity();
    for (uint32_t index : order) {
        const RoundlyShapeRect& shape = shapes[index];
        constexpr uint32_t kElement = 1u << 1;
        constexpr uint32_t kOverflow = 1u << 4;
        if ((shape.flags & kOverflow) != 0u) continue;
        const float distance = worker_shape_sdf(shape, x, y);
        if (distance > 0.0f) continue;
        if (distance < bestDistance) {
            bestDistance = distance;
            best = index;
        }
        if ((shape.flags & kElement) != 0u && distance < bestElementDistance) {
            bestElementDistance = distance;
            bestElement = index;
        }
    }
    return bestElement != kWorkerInvalidShape ? bestElement : best;
}

inline uint32_t worker_remap_shape(
    const RoundlyShapeRect& previous,
    const RoundlyShapeRect* shapes,
    uint32_t count) noexcept {
    if (!shapes || count == 0u || count > kMotionMaxPlanRecords) return kWorkerInvalidShape;
    uint32_t best = kWorkerInvalidShape;
    float bestScore = -1.0f;
    for (uint32_t i = 0u; i < count; ++i) {
        const RoundlyShapeRect& candidate = shapes[i];
        const float overlap = motion_rect_overlap_ratio(previous, candidate);
        if (overlap <= 0.01f) continue;
        float score = overlap * 4.0f;
        if (previous.groupId == candidate.groupId) score += 0.25f;
        if (previous.flags == candidate.flags) score += 0.125f;
        const float prevCx = previous.x + previous.w * 0.5f;
        const float prevCy = previous.y + previous.h * 0.5f;
        const float nextCx = candidate.x + candidate.w * 0.5f;
        const float nextCy = candidate.y + candidate.h * 0.5f;
        score += 1.0f / (1.0f + std::hypot(prevCx - nextCx, prevCy - nextCy));
        if (score > bestScore) {
            bestScore = score;
            best = i;
        }
    }
    return best;
}

struct WorkerPointerApplyResult {
    bool accepted = false;
    bool applied = false;
    bool dirty = false;
    bool impulse = false;
};

class WorkerPointerState {
public:
    WorkerPointerState() = default;

    void reset() noexcept {
        *this = WorkerPointerState{};
    }

    void note_present(uint64_t qpc) noexcept {
        if (qpc > lastPresentQpc_) lastPresentQpc_ = qpc;
    }

    void refresh_targets(const RoundlyShapeRect* shapes, uint32_t count) noexcept {
        store_targets(shapes, count);
    }

    bool confirm_generation(
        uint32_t epoch,
        uint32_t generation,
        const RoundlyShapeRect* shapes,
        uint32_t count,
        uint64_t nowQpc,
        uint64_t qpcHz) noexcept {
        if (epoch == 0u || generation == 0u) return false;
        if (appliedEpoch_ != 0u) {
            if (epoch < appliedEpoch_ ||
                (epoch == appliedEpoch_ && generation < appliedGeneration_)) {
                return false;
            }
            if (epoch == appliedEpoch_ && generation == appliedGeneration_) {
                return hasPending_;
            }
        }
        clear_transient();
        appliedEpoch_ = epoch;
        appliedGeneration_ = generation;
        if (hasPending_ && pending_.epoch == epoch && pending_.generation == generation) {
            const RoundlyMotionPointerPayload pending = pending_;
            hasPending_ = false;
            pending_ = {};
            return apply_confirmed(pending, shapes, count, nowQpc, qpcHz).applied;
        }
        return true;
    }

    WorkerPointerApplyResult apply(
        const RoundlyMotionPointerPayload& pointer,
        const RoundlyShapeRect* shapes,
        uint32_t count,
        uint64_t nowQpc,
        uint64_t qpcHz) noexcept {
        WorkerPointerApplyResult out{};
        if (!is_valid_motion_pointer(pointer) || nowQpc == 0u) return out;
        if (pointer.qpc != 0u && lastEventQpc_ != 0u && pointer.qpc < lastEventQpc_) return out;

        if (appliedEpoch_ == 0u) {
            appliedEpoch_ = pointer.epoch;
            appliedGeneration_ = pointer.generation;
        } else if (pointer.epoch < appliedEpoch_ ||
                   (pointer.epoch == appliedEpoch_ && pointer.generation < appliedGeneration_)) {
            return out;
        } else if (pointer.epoch > appliedEpoch_ || pointer.generation > appliedGeneration_) {
            pending_ = pointer;
            hasPending_ = true;
            out.accepted = true;
            return out;
        }

        out = apply_confirmed(pointer, shapes, count, nowQpc, qpcHz);
        out.accepted = out.applied;
        return out;
    }

    bool update(uint64_t nowQpc, uint64_t qpcHz, uint32_t refreshHz) noexcept {
        (void)refreshHz;
        local_.set_qpc_frequency(qpcHz);
        lastNowQpc_ = nowQpc;
        const float beforeFx = filter_x_unchecked();
        const float beforeFy = filter_y_unchecked();
        advance_filter(nowQpc, qpcHz);
        const float afterFx = filter_x_unchecked();
        const float afterFy = filter_y_unchecked();
        const bool filterMoved = filterInitialized_ &&
            (std::fabs(afterFx - beforeFx) > 1e-4f || std::fabs(afterFy - beforeFy) > 1e-4f);
        const bool filterActive = filterInitialized_ && pointerFilter_.active();
        const MotionLocalSample next = local_.sample(nowQpc, targets_.data(), targetCount_);
        const float nextHover = std::max(next.hover, next.hoverLeaving);
        const float previousHover = std::max(lastSample_.hover, lastSample_.hoverLeaving);
        const bool changed = local_.consume_dirty() ||
                             std::fabs(nextHover - previousHover) > 1e-6f ||
                             std::fabs(next.press - lastSample_.press) > 1e-6f ||
                             next.active != lastSample_.active ||
                             next.impulse != lastSample_.impulse ||
                             filterMoved || filterActive;
        lastSample_ = next;
        return changed;
    }

    bool valid() const noexcept { return sample().pointerValid; }
    float x() const noexcept {
        return filterInitialized_ ? pointerFilter_.x.value : sample().xPx;
    }
    float y() const noexcept {
        return filterInitialized_ ? pointerFilter_.y.value : sample().yPx;
    }
    float raw_x() const noexcept { return sample().xPx; }
    float raw_y() const noexcept { return sample().yPx; }
    float hover() const noexcept {
        const auto value = sample();
        return std::max(value.hover, value.hoverLeaving);
    }
    float hover_current() const noexcept { return sample().hover; }
    float hover_leaving() const noexcept { return sample().hoverLeaving; }
    float press() const noexcept { return sample().press; }
    uint32_t hovered_target() const noexcept { return token_to_index(sample().hoverToken); }
    uint32_t hover_leaving_target() const noexcept { return token_to_index(sample().hoverLeavingToken); }
    uint32_t down_target() const noexcept { return token_to_index(sample().heldToken); }
    uint32_t press_target() const noexcept { return token_to_index(sample().pressToken); }
    uint32_t pressed_target() const noexcept {
        const auto value = sample();
        if (value.heldToken == 0u) return kWorkerInvalidShape;
        const MotionLocalTarget* held = find_target(value.heldToken);
        if (!held || !motion_shape_contains_point(held->rect, value.xPx, value.yPx)) {
            return kWorkerInvalidShape;
        }
        return token_to_index(value.pressToken);
    }
    const RoundlyShapeRect* target_shape(uint32_t index) const noexcept {
        return index < targetCount_ ? &targets_[index].rect : nullptr;
    }
    const RoundlyShapeRect& down_shape() const noexcept {
        const auto value = sample();
        const MotionLocalTarget* held = find_target(value.heldToken);
        if (held) return held->rect;
        static const RoundlyShapeRect empty{};
        return empty;
    }
    bool impulse_active() const noexcept { return sample().impulse; }
    uint32_t applied_epoch() const noexcept { return appliedEpoch_; }
    uint32_t applied_generation() const noexcept { return appliedGeneration_; }

    bool active(uint64_t nowQpc) const noexcept {
        if (local_.sample(nowQpc, targets_.data(), targetCount_).active) return true;
        if (!filterInitialized_ || !pointerFilter_.active()) return false;
        return nowQpc < filter_deadline_qpc();
    }

    uint64_t next_deadline_qpc() const noexcept {
        uint64_t deadline = sample().nextDeadlineQpc;
        if (filterInitialized_ && pointerFilter_.active()) {
            const uint64_t filterDeadline = filter_deadline_qpc();
            if (filterDeadline != 0u && (deadline == 0u || filterDeadline < deadline)) {
                deadline = filterDeadline;
            }
        }
        return deadline;
    }

private:
    uint64_t filter_deadline_qpc() const noexcept {
        if (!filterInitialized_ || !pointerFilter_.active() || lastNowQpc_ == 0u) return 0u;
        const float remainSec = pointerFilter_.settle_time_sec(2.0f);
        if (!(remainSec > 0.0f)) return 0u;
        const uint64_t hz = (filterQpcHz_ != 0u) ? filterQpcHz_ : kMotionQpcHzDefault;
        const uint64_t ticks = static_cast<uint64_t>(
            static_cast<long double>(remainSec) * static_cast<long double>(hz));
        return lastNowQpc_ > std::numeric_limits<uint64_t>::max() - ticks
            ? std::numeric_limits<uint64_t>::max() : lastNowQpc_ + ticks;
    }

    float filter_x_unchecked() const noexcept {
        return filterInitialized_ ? pointerFilter_.x.value : 0.0f;
    }

    float filter_y_unchecked() const noexcept {
        return filterInitialized_ ? pointerFilter_.y.value : 0.0f;
    }

    void configure_filter(uint64_t qpcHz) noexcept {
        filterQpcHz_ = (qpcHz != 0u) ? qpcHz : kMotionQpcHzDefault;
        pointerFilter_.configure(
            kCalmPointerResponseMs,
            kCalmSpringDampingCritical,
            kCalmShapeSettlePosPx,
            kCalmShapeSettleVelPxPerSec);
    }

    void snap_filter(float xPx, float yPx, uint64_t qpcHz) noexcept {
        configure_filter(qpcHz);
        pointerFilter_.snap(xPx, yPx);
        filterInitialized_ = true;
    }

    void reset_filter() noexcept {
        pointerFilter_ = SpringDamper2D{};
        filterInitialized_ = false;
        filterNeedSnapOnNextValid_ = false;
        filterNowQpc_ = 0u;
    }

    void advance_filter(uint64_t nowQpc, uint64_t qpcHz) noexcept {
        if (!filterInitialized_) return;
        if (qpcHz == 0u) qpcHz = kMotionQpcHzDefault;
        filterQpcHz_ = qpcHz;
        if (filterNowQpc_ == 0u) {
            filterNowQpc_ = nowQpc;
            return;
        }
        if (nowQpc > filterNowQpc_ && pointerFilter_.active()) {
            const float dtSec = static_cast<float>(
                static_cast<long double>(nowQpc - filterNowQpc_) / static_cast<long double>(qpcHz));
            pointerFilter_.advance(dtSec);
        }
        filterNowQpc_ = nowQpc;
    }

    uint32_t token_to_index(uint64_t token) const noexcept {
        return token == 0u || token > targetCount_ ? kWorkerInvalidShape
                                                   : static_cast<uint32_t>(token - 1u);
    }

    const MotionLocalTarget* find_target(uint64_t token) const noexcept {
        for (size_t i = 0u; i < targetCount_; ++i) {
            if (targets_[i].token == token) return &targets_[i];
        }
        return nullptr;
    }

    MotionLocalSample sample() const noexcept {
        return local_.sample(lastNowQpc_, targets_.data(), targetCount_);
    }

    void clear_transient() noexcept {
        local_.reset();
        local_.set_motion_allowed(true, 0u);
        targets_ = {};
        targetCount_ = 0u;
        lastSample_ = {};
        lastNowQpc_ = 0u;
        lastPresentQpc_ = downQpc_ = 0u;
        nextToken_ = 1u;
        reset_filter();
    }

    void store_targets(const RoundlyShapeRect* shapes, uint32_t count) noexcept {
        const auto previous = targets_;
        const size_t previousCount = targetCount_;
        targetCount_ = shapes ? std::min<uint32_t>(count, kMotionMaxPlanRecords) : 0u;
        targets_ = {};
        std::array<uint64_t, kMotionMaxPlanRecords> assigned{};
        for (uint32_t i = 0u; i < targetCount_; ++i) {
            uint64_t token = 0u;
            float bestScore = -1.0f;
            for (size_t j = 0u; j < previousCount; ++j) {
                const MotionHitShape& old = previous[j];
                bool alreadyAssigned = false;
                for (uint32_t k = 0u; k < i; ++k) {
                    if (assigned[k] == old.token) {
                        alreadyAssigned = true;
                        break;
                    }
                }
                if (alreadyAssigned || old.groupId != shapes[i].groupId) continue;
                const float overlap = motion_rect_overlap_ratio(old.rect, shapes[i]);
                if (overlap < 0.05f) continue;
                float score = overlap * 4.0f;
                if (old.rect.flags == shapes[i].flags) score += 0.25f;
                const float oldCx = old.rect.x + old.rect.w * 0.5f;
                const float oldCy = old.rect.y + old.rect.h * 0.5f;
                const float newCx = shapes[i].x + shapes[i].w * 0.5f;
                const float newCy = shapes[i].y + shapes[i].h * 0.5f;
                score += 1.0f / (1.0f + std::hypot(oldCx - newCx, oldCy - newCy));
                if (score > bestScore) {
                    bestScore = score;
                    token = old.token;
                }
            }
            if (token == 0u) token = nextToken_++;
            assigned[i] = token;
            MotionHitShape& target = targets_[i];
            target.token = token;
            target.role = 0u;
            target.groupId = shapes[i].groupId;
            target.action = static_cast<uint32_t>(MotionAction::None);
            target.ready = true;
            target.visible = true;
            target.presence = 1.0f;
            target.rect = shapes[i];
        }
    }

    WorkerPointerApplyResult apply_confirmed(
        const RoundlyMotionPointerPayload& pointer,
        const RoundlyShapeRect* shapes,
        uint32_t count,
        uint64_t nowQpc,
        uint64_t qpcHz) noexcept {
        WorkerPointerApplyResult out{};
        out.accepted = true;
        out.applied = true;
        store_targets(shapes, count);
        local_.set_qpc_frequency(qpcHz);
        local_.set_motion_allowed(true, nowQpc);
        const auto phase = static_cast<MotionPointerPhase>(pointer.phase);
        const bool accepted = local_.on_phase(
            phase, pointer.xPx, pointer.yPx, nowQpc, targets_.data(), targetCount_);
        lastNowQpc_ = nowQpc;
        if (accepted) {
            if (phase == MotionPointerPhase::Cancel || phase == MotionPointerPhase::CaptureLost) {
                reset_filter();
            } else if (phase == MotionPointerPhase::Leave) {
                advance_filter(nowQpc, qpcHz);
                filterNeedSnapOnNextValid_ = true;
            } else if (std::isfinite(pointer.xPx) && std::isfinite(pointer.yPx)) {
                advance_filter(nowQpc, qpcHz);
                if (!filterInitialized_ || filterNeedSnapOnNextValid_) {
                    snap_filter(pointer.xPx, pointer.yPx, qpcHz);
                    filterNeedSnapOnNextValid_ = false;
                    filterNowQpc_ = nowQpc;
                } else {
                    pointerFilter_.retarget(pointer.xPx, pointer.yPx);
                }
            }
        }
        if (phase == MotionPointerPhase::Down) downQpc_ = nowQpc;
        if (accepted && phase == MotionPointerPhase::Up) {
            lastSample_ = local_.sample(nowQpc, targets_.data(), targetCount_);
            out.impulse = lastSample_.impulse;
        }
        if (pointer.qpc != 0u) lastEventQpc_ = pointer.qpc;
        out.dirty = accepted;
        out.applied = accepted;
        return out;
    }

    uint32_t appliedEpoch_ = 0u;
    uint32_t appliedGeneration_ = 0u;
    bool hasPending_ = false;
    RoundlyMotionPointerPayload pending_{};
    mutable MotionLocalPointerState local_{};
    std::array<MotionHitShape, kMotionMaxPlanRecords> targets_{};
    size_t targetCount_ = 0u;
    MotionLocalSample lastSample_{};
    uint64_t lastNowQpc_ = 0u;
    uint64_t lastEventQpc_ = 0u;
    uint64_t lastPresentQpc_ = 0u;
    uint64_t downQpc_ = 0u;
    uint64_t nextToken_ = 1u;
    SpringDamper2D pointerFilter_{};
    uint64_t filterNowQpc_ = 0u;
    uint64_t filterQpcHz_ = kMotionQpcHzDefault;
    bool filterInitialized_ = false;
    bool filterNeedSnapOnNextValid_ = false;
};

struct WorkerShapePointerWeights {
    float hover = 0.0f;
    float press = 0.0f;
};

// Maps local pointer targets to the currently rendered shape order. Static layouts use
// identical indices; motion layouts may omit Remove records, so geometry remapping is used.
inline void worker_pointer_weights_for_shapes(
    const WorkerPointerState& pointer,
    const RoundlyShapeRect* shapes,
    uint32_t count,
    WorkerShapePointerWeights* outWeights,
    uint32_t capacity) noexcept {
    if (!outWeights || !shapes || count == 0u || capacity < count) return;
    for (uint32_t i = 0u; i < count; ++i) outWeights[i] = {};
    const auto mapTarget = [&](uint32_t targetIndex) -> uint32_t {
        const RoundlyShapeRect* target = pointer.target_shape(targetIndex);
        if (!target) return kWorkerInvalidShape;
        if (targetIndex < count && motion_shape_rect_equal(*target, shapes[targetIndex])) {
            return targetIndex;
        }
        return worker_remap_shape(*target, shapes, count);
    };
    const auto addHover = [&](uint32_t targetIndex, float value) {
        if (value <= 0.0f) return;
        const uint32_t shapeIndex = mapTarget(targetIndex);
        if (shapeIndex < count) outWeights[shapeIndex].hover = std::max(outWeights[shapeIndex].hover, value);
    };
    addHover(pointer.hovered_target(), pointer.hover_current());
    addHover(pointer.hover_leaving_target(), pointer.hover_leaving());
    const uint32_t pressIndex = mapTarget(pointer.press_target());
    if (pressIndex < count) outWeights[pressIndex].press = pointer.press();
}

// Keep the last cursor position while hover/press fade out after Leave. Cancel and
// CaptureLost clear immediately because they leave no active deadline.
inline bool worker_pointer_cursor_visible(const WorkerPointerState& pointer) noexcept {
    return pointer.valid() || pointer.next_deadline_qpc() != 0u;
}

class WorkerGlintOwner {
public:
    void update(bool t2OwnsSurface, bool sourceReady, bool sourceBlending) noexcept {
        if (!t2OwnsSurface) {
            external_ = true;
            shader_ = false;
            suppressed_ = false;
        } else if (!sourceReady) {
            external_ = true;
            shader_ = false;
            suppressed_ = true;
        } else if (sourceBlending) {
            external_ = false;
            shader_ = false;
            suppressed_ = true;
        } else {
            external_ = false;
            shader_ = true;
            suppressed_ = false;
        }
    }

    bool external_active() const noexcept { return external_; }
    bool shader_enabled() const noexcept { return shader_; }
    bool suppressed() const noexcept { return suppressed_; }

private:
    bool external_ = true;
    bool shader_ = false;
    bool suppressed_ = false;
};

class WorkerSurfaceLifecycle {
public:
    enum class FirstFrameResult : uint32_t {
        NotPending = 0u,
        Waiting = 1u,
        Ready = 2u,
        Failed = 3u,
    };

    bool begin(
        uint32_t epoch,
        uint32_t generation,
        uint64_t transitionId,
        uint64_t nowQpc,
        uint64_t qpcHz) noexcept {
        if (!source_switch_begin(source_, 1u, epoch, generation, transitionId, nowQpc)) return false;
        qpcHz_ = qpcHz == 0u ? kMotionQpcHzDefault : qpcHz;
        pendingReady_ = false;
        readySent_ = false;
        failed_ = false;
        readyDeadlineQpc_ = add_timeout(nowQpc);
        return true;
    }

    bool prepare(uint64_t nowQpc, uint64_t qpcHz) noexcept {
        (void)qpcHz;
        if (source_.phase != SourceSwitchPhase::Preparing || pendingReady_ || readySent_) return false;
        pendingReady_ = true;
        failed_ = false;
        // The Ready budget starts at explicit Prepare, independently of motion.
        source_.prepareStartQpc = nowQpc;
        readyDeadlineQpc_ = add_timeout(nowQpc);
        return true;
    }

    bool complete_first_frame(uint64_t nowQpc, uint64_t qpcHz) noexcept {
        return complete_first_frame(nowQpc, qpcHz, true, true) == FirstFrameResult::Ready;
    }

    FirstFrameResult complete_first_frame(
        uint64_t nowQpc,
        uint64_t qpcHz,
        bool frameValid,
        bool presentSucceeded,
        bool skipBlendIfSameSource = false) noexcept {
        if (!pendingReady_) return FirstFrameResult::NotPending;
        if (!presentSucceeded) return fail_pending();
        if (nowQpc >= readyDeadlineQpc_) return fail_pending();
        if (!frameValid) return FirstFrameResult::Waiting;
        const bool skipBlend = skipBlendIfSameSource && activeTransitionId_ != 0u;
        if (!source_switch_on_ready(source_, source_.epoch, source_.generation,
                source_.transitionId, true, nowQpc, qpcHz)) {
            return fail_pending();
        }
        pendingReady_ = false;
        readySent_ = true;
        failed_ = false;
        activeEpoch_ = source_.epoch;
        activeGeneration_ = source_.generation;
        activeTransitionId_ = source_.transitionId;
        if (skipBlend) {
            source_.phase = SourceSwitchPhase::Settled;
        }
        return FirstFrameResult::Ready;
    }

    bool failed() noexcept {
        if (failed_) return true;
        if (!pendingReady_ && source_.phase != SourceSwitchPhase::Preparing &&
            source_.phase != SourceSwitchPhase::Ready) {
            return false;
        }
        pendingReady_ = false;
        failed_ = true;
        source_switch_on_failed(source_, source_.transitionId);
        return true;
    }

    bool release(uint64_t transitionId) noexcept {
        if (pendingReady_ && transitionId == source_.transitionId) {
            pendingReady_ = false;
            readyDeadlineQpc_ = 0u;
            source_switch_on_failed(source_, transitionId);
            return true;
        }
        if (activeTransitionId_ != 0u && activeTransitionId_ == transitionId) {
            activeEpoch_ = activeGeneration_ = 0u;
            activeTransitionId_ = 0u;
            return true;
        }
        return false;
    }

    SourceBlendSample sample(uint64_t nowQpc, uint64_t qpcHz) noexcept {
        return source_switch_sample(source_, nowQpc, qpcHz);
    }

    const SourceSwitchState& source() const noexcept { return source_; }
    bool pending_ready() const noexcept { return pendingReady_; }
    bool ready_sent() const noexcept { return readySent_; }
    bool is_failed() const noexcept { return failed_; }
    uint64_t ready_deadline_qpc() const noexcept { return readyDeadlineQpc_; }
    uint64_t next_deadline_qpc() const noexcept {
        if (pendingReady_ || source_.phase == SourceSwitchPhase::Preparing) return readyDeadlineQpc_;
        if (source_.phase == SourceSwitchPhase::Ready || source_.phase == SourceSwitchPhase::Blending) {
            const uint64_t duration = motion_ms_to_qpc(source_.blendDurationMs, qpcHz_);
            return source_.readyQpc > std::numeric_limits<uint64_t>::max() - duration
                ? std::numeric_limits<uint64_t>::max() : source_.readyQpc + duration;
        }
        return 0u;
    }
    uint32_t active_epoch() const noexcept { return activeEpoch_; }
    uint32_t active_generation() const noexcept { return activeGeneration_; }
    uint64_t active_transition_id() const noexcept { return activeTransitionId_; }
    SourceSwitchPhase phase() const noexcept { return source_.phase; }

private:
    uint64_t add_timeout(uint64_t nowQpc) const noexcept {
        const uint64_t timeout = motion_ms_to_qpc(kWorkerSourceReadyTimeoutMs, qpcHz_);
        return nowQpc > std::numeric_limits<uint64_t>::max() - timeout
            ? std::numeric_limits<uint64_t>::max() : nowQpc + timeout;
    }

    FirstFrameResult fail_pending() noexcept {
        pendingReady_ = false;
        failed_ = true;
        source_switch_on_failed(source_, source_.transitionId);
        return FirstFrameResult::Failed;
    }

    SourceSwitchState source_{};
    uint64_t qpcHz_ = kMotionQpcHzDefault;
    bool pendingReady_ = false;
    bool readySent_ = false;
    bool failed_ = false;
    uint64_t readyDeadlineQpc_ = 0u;
    uint32_t activeEpoch_ = 0u;
    uint32_t activeGeneration_ = 0u;
    uint64_t activeTransitionId_ = 0u;
};

class WorkerStyleTransition {
public:
    void begin(
        const GlassMaterialParams& from,
        const GlassMaterialParams& to,
        uint64_t nowQpc,
        uint32_t durationMs,
        uint64_t qpcHz,
        bool allowMotion = true) noexcept {
        from_ = from;
        to_ = to;
        startQpc_ = nowQpc;
        const uint64_t duration = motion_ms_to_qpc(durationMs, qpcHz);
        endQpc_ = nowQpc > std::numeric_limits<uint64_t>::max() - duration
            ? std::numeric_limits<uint64_t>::max() : nowQpc + duration;
        active_ = allowMotion && is_liquid(from.material) && is_liquid(to.material) && durationMs != 0u;
    }

    GlassMaterialParams sample(uint64_t nowQpc, uint64_t qpcHz) const noexcept {
        (void)qpcHz;
        if (!active_) return to_;
        const uint64_t span = endQpc_ > startQpc_ ? endQpc_ - startQpc_ : 0u;
        const float t = span == 0u ? 1.0f : motion_clamp01(static_cast<float>(
            static_cast<long double>((nowQpc > startQpc_ ? nowQpc - startQpc_ : 0u)) /
            static_cast<long double>(span)));
        const float eased = t * t * (3.0f - 2.0f * t);
        GlassMaterialParams out = to_;
        out.refraction = motion_lerp(from_.refraction, to_.refraction, eased);
        out.edgeWidth = motion_lerp(from_.edgeWidth, to_.edgeWidth, eased);
        out.dispersion = motion_lerp(from_.dispersion, to_.dispersion, eased);
        out.blur = motion_lerp(from_.blur, to_.blur, eased);
        out.saturation = motion_lerp(from_.saturation, to_.saturation, eased);
        out.smoothK = motion_lerp(from_.smoothK, to_.smoothK, eased);
        const MotionRgb tint = motion_mix_color_linear(
            MotionRgb{ from_.tintR, from_.tintG, from_.tintB },
            MotionRgb{ to_.tintR, to_.tintG, to_.tintB }, eased);
        out.tintR = tint.r;
        out.tintG = tint.g;
        out.tintB = tint.b;
        out.tintOpacity = motion_lerp(from_.tintOpacity, to_.tintOpacity, eased);
        out.rimDarkening = motion_lerp(from_.rimDarkening, to_.rimDarkening, eased);
        out.specularIntensity = motion_lerp(from_.specularIntensity, to_.specularIntensity, eased);
        out.specularSharpness = motion_lerp(from_.specularSharpness, to_.specularSharpness, eased);
        out.fresnel = motion_lerp(from_.fresnel, to_.fresnel, eased);
        out.lightDirX = motion_lerp(from_.lightDirX, to_.lightDirX, eased);
        out.lightDirY = motion_lerp(from_.lightDirY, to_.lightDirY, eased);
        return out;
    }

    bool active(uint64_t nowQpc) const noexcept { return active_ && nowQpc < endQpc_; }
    bool needs_final_frame(uint64_t nowQpc) const noexcept { return active_ && nowQpc >= endQpc_; }
    void clear() noexcept { active_ = false; startQpc_ = endQpc_ = 0u; }
    uint64_t next_deadline_qpc() const noexcept { return active_ ? endQpc_ : 0u; }
    const GlassMaterialParams& target() const noexcept { return to_; }

private:
    static bool is_liquid(uint32_t material) noexcept {
        return material == static_cast<uint32_t>(MaterialKind::LiquidGlassIos26) ||
               material == static_cast<uint32_t>(MaterialKind::LiquidGlassIos27);
    }

    GlassMaterialParams from_{};
    GlassMaterialParams to_{};
    uint64_t startQpc_ = 0u;
    uint64_t endQpc_ = 0u;
    bool active_ = false;
};

inline uint32_t worker_motion_render_shapes(
    const MotionSample& sample,
    RoundlyShapeRect* outShapes,
    uint32_t capacity) noexcept {
    if (!outShapes || capacity == 0u) return 0u;
    uint32_t count = 0u;
    for (uint32_t i = 0u; i < sample.count && i < kMotionMaxPlanRecords && count < capacity; ++i) {
        const MotionSampledShape& sampled = sample.shapes[i];
        if (!motion_shape_is_valid(sampled.shape)) continue;
        RoundlyShapeRect shape = sampled.shape;
        shape.groupId = sampled.to.groupId;
        shape.flags = sampled.to.flags;
        outShapes[count++] = shape;
    }
    return count;
}

inline uint32_t worker_motion_hit_shapes(
    const MotionSample& sample,
    RoundlyShapeRect* outShapes,
    uint32_t capacity) noexcept {
    if (!outShapes || capacity == 0u) return 0u;
    uint32_t count = 0u;
    for (uint32_t i = 0u; i < sample.count && i < kMotionMaxPlanRecords && count < capacity; ++i) {
        const MotionSampledShape& sampled = sample.shapes[i];
        if (sampled.action == static_cast<uint32_t>(MotionAction::Remove)) continue;
        if (!motion_shape_is_valid(sampled.shape)) continue;
        RoundlyShapeRect shape = sampled.shape;
        shape.groupId = sampled.to.groupId;
        shape.flags = sampled.to.flags;
        outShapes[count++] = shape;
    }
    return count;
}

static_assert(kMotionElementFlag == liquid_optics::kShapeFlagElement);

struct WorkerSceneFrame {
    RoundlyLayoutFrame geometry{};
    std::array<float, kMaxShapes> presence{};
    uint64_t revision = 0u;
    bool active = false;
};

// LayoutUpdate has no generation on the wire. A plan may annotate the
// committed slots only when its live endpoints match that layout. Delayed
// plans therefore cannot resurrect a removed slot or replace a newer target.
class SceneSnapshot {
public:
    uint64_t sceneRevision = 0u;
    RoundlyLayoutFrame committedLayout{};
    bool hasLayout = false;

    void queue_layout(const RoundlyLayoutFrame& layout) noexcept {
        pendingLayout_ = layout;
        layoutDirty_ = true;
    }

    void queue_plan(const RoundlyMotionPlanHeader& header,
                    std::vector<RoundlyMotionPlanRecord> records) noexcept {
        pendingHeader_ = header;
        pendingRecords_ = std::move(records);
    }

    void cancel_transition() noexcept {
        optionalTransition_.clear();
        pendingHeader_ = {};
        pendingRecords_.clear();
    }

    bool has_transition() const noexcept { return optionalTransition_.has_plan(); }
    uint64_t sample_count() const noexcept { return sampleCount_; }

    // Consume only after the presentation gate opens. Keep repeated layout
    // notifications (including cursor-only changes) on the original clock.
    void consume(uint32_t monitorKey, uint64_t now, uint64_t hz, bool animate) noexcept {
        if (!animate) cancel_transition();
        const auto& next = pendingLayout_;
        const bool compatible = hasLayout && committedLayout.widthPx == next.widthPx &&
            committedLayout.heightPx == next.heightPx && committedLayout.dpi == next.dpi &&
            committedLayout.edge == next.edge;
        const bool sameTarget = compatible && committedLayout.shapeCount == next.shapeCount &&
            std::memcmp(committedLayout.shapes, next.shapes,
                        next.shapeCount * sizeof(RoundlyShapeRect)) == 0;
        if (!layoutDirty_ || sameTarget) {
            // A plan may arrive before its layout, or after the corresponding
            // layout has already been presented. Neither case rewinds motion.
            if (layoutDirty_) committedLayout = next;
            if (hasLayout && plan_matches()) {
                if (pendingHeader_.flags & kMotionPlanFlagProfileInstant) optionalTransition_.clear();
                pendingHeader_ = {};
                pendingRecords_.clear();
            }
            layoutDirty_ = false;
            return;
        }
        layoutDirty_ = false;

        ++sceneRevision;
        if (!compatible || !animate || next.shapeCount == 0u) {
            cancel_transition();
            for (uint32_t i = 0; i < next.shapeCount; ++i) tokens_[i] = ++nextToken_;
        } else {
            retarget(monitorKey, now, hz);
        }
        committedLayout = next;
        hasLayout = true;
    }

    WorkerSceneFrame sample(uint64_t now) noexcept {
        WorkerSceneFrame frame{};
        frame.revision = sceneRevision;
        frame.geometry = committedLayout;
        frame.presence.fill(1.0f);
        if (!has_transition()) return frame;
        ++sampleCount_;
        const MotionSample visual = optionalTransition_.sample(now);
        // Keep the exact packed target on the final frame and all later
        // redraws. Floating point center/extent reconstruction is transient.
        if (!visual.active || visual.count != committedLayout.shapeCount) return frame;
        frame.active = true;
        for (uint32_t i = 0; i < visual.count; ++i) {
            if (!(committedLayout.shapes[i].flags & liquid_optics::kShapeFlagElement)) {
                frame.geometry.shapes[i] = visual.shapes[i].shape;
            }
            frame.presence[i] = visual.shapes[i].presence;
        }
        return frame;
    }

    void presented(const WorkerSceneFrame& frame) noexcept {
        if (frame.revision == sceneRevision && !frame.active) optionalTransition_.clear();
    }

private:
    bool plan_matches() const noexcept {
        if (!pendingHeader_.transitionId) return false;
        uint32_t index = 0u;
        for (const auto& record : pendingRecords_) {
            if (record.action == static_cast<uint32_t>(MotionAction::Remove)) continue;
            if (index >= pendingLayout_.shapeCount ||
                !motion_shape_rect_equal(record.to, pendingLayout_.shapes[index++], 0.0f)) return false;
        }
        return index == pendingLayout_.shapeCount;
    }

    void retarget(uint32_t monitorKey, uint64_t now, uint64_t hz) noexcept {
        const bool matched = plan_matches();
        RoundlyMotionPlanHeader header{};
        header.monitorKey = monitorKey;
        header.epoch = 1u;
        header.generation = 1u;
        header.transitionId = sceneRevision;
        header.startQpc = now;
        header.durationMs = kNativeRevealMs;
        header.count = pendingLayout_.shapeCount;
        if (matched) header.flags = pendingHeader_.flags;

        // Surface v2 also runs without MotionCaps. Use local identities for
        // both paths so a late plan cannot restart an inferred transition.
        std::array<RoundlyMotionPlanRecord, kMaxShapes> records{};
        std::array<bool, kMaxShapes> used{};
        std::array<bool, kMaxShapes> opening{};
        size_t planIndex = 0u;
        for (uint32_t i = 0; i < header.count; ++i) {
            auto& record = records[i];
            record.to = pendingLayout_.shapes[i];
            if (matched) {
                while (pendingRecords_[planIndex].action == static_cast<uint32_t>(MotionAction::Remove)) ++planIndex;
                opening[i] = pendingRecords_[planIndex++].action == static_cast<uint32_t>(MotionAction::Appear);
            }
            // Reserve unchanged slots before distance matching. Inserting a
            // new app at the front must not transfer its fade to the last app.
            if (opening[i]) continue;
            for (uint32_t j = 0; j < committedLayout.shapeCount; ++j) {
                if (used[j] || !motion_shape_rect_equal(committedLayout.shapes[j], record.to)) continue;
                used[j] = true;
                record.token = tokens_[j];
                record.from = record.to;
                break;
            }
        }
        for (uint32_t i = 0; i < header.count; ++i) {
            auto& record = records[i];
            const bool element = (record.to.flags & liquid_optics::kShapeFlagElement) != 0u;
            uint32_t best = kMaxShapes;
            float distance = std::numeric_limits<float>::max();
            for (uint32_t j = 0; !record.token && !opening[i] && j < committedLayout.shapeCount; ++j) {
                const auto& old = committedLayout.shapes[j];
                if (used[j] || old.groupId != record.to.groupId ||
                    ((old.flags ^ record.to.flags) & (liquid_optics::kShapeFlagElement | liquid_optics::kShapeFlagIsland))) continue;
                const float d = std::fabs(old.x - record.to.x) + std::fabs(old.y - record.to.y);
                if (d < distance) {
                    best = j;
                    distance = d;
                }
            }
            if (best != kMaxShapes) {
                used[best] = true;
                record.token = tokens_[best];
                record.from = element ? record.to : committedLayout.shapes[best];
            }
            const bool reveal = element && record.to.groupId == 2u && !record.token;
            if (!record.token) {
                record.token = ++nextToken_;
                record.from = record.to;
            }
            record.role = static_cast<uint32_t>(element ? MotionRole::AppButton : MotionRole::Background);
            record.action = static_cast<uint32_t>(reveal ? MotionAction::Appear :
                (element ? MotionAction::Move : MotionAction::Morph));
        }
        for (uint32_t i = 0; i < header.count; ++i) tokens_[i] = records[i].token;
        if (!optionalTransition_.submit_native(header, records.data(), now, hz)) {
            optionalTransition_.clear();
        }
        pendingHeader_ = {};
        pendingRecords_.clear();
    }

    RoundlyLayoutFrame pendingLayout_{};
    bool layoutDirty_ = false;
    RoundlyMotionPlanHeader pendingHeader_{};
    std::vector<RoundlyMotionPlanRecord> pendingRecords_;
    MotionSampler optionalTransition_;
    std::array<uint64_t, kMaxShapes> tokens_{};
    uint64_t nextToken_ = 0u;
    uint64_t sampleCount_ = 0u;
};

// Surface v2 publication helper (R14-W2).
// Maps WorkerFrameSource to PresentedBackdropSource (wire enum in roundly_ipc.h).
// None, Transparent, and SyntheticFallback map to PresentedBackdropSource::None and
// are never eligible for PresentedSurface publication.
inline constexpr PresentedBackdropSource worker_frame_source_to_presented_backdrop(
    WorkerFrameSource source) noexcept {
    switch (source) {
        case WorkerFrameSource::Wallpaper:     return PresentedBackdropSource::Wallpaper;
        case WorkerFrameSource::SolidFallback: return PresentedBackdropSource::SolidFallback;
        case WorkerFrameSource::WgcWindow:     return PresentedBackdropSource::LiveWindow;
        case WorkerFrameSource::None:
        case WorkerFrameSource::Transparent:
        case WorkerFrameSource::SyntheticFallback:
        default:                               return PresentedBackdropSource::None;
    }
}

struct WorkerPresentedSurfaceResult {
    bool published = false;
    bool shouldNotifyDaemon = false;
    RoundlyPresentedSurfacePayload payload{};
};

// Worker-level monotonic surfaceGeneration allocator (S2-02 / MM-01).
// Lives on RenderWorker (never on MonitorPipeline) so pipeline detach (>500ms) +
// recreate, hot-plug replug, DPMS/RDP resume, or resize within the same workerEpoch
// ALWAYS issues strictly increasing surfaceGeneration values per monitorKey.
class WorkerSurfaceGenerationRegistry {
public:
    uint64_t next_generation(uint32_t monitorKey) noexcept {
        uint64_t& gen = nextGenByMonitorKey_[monitorKey];
        ++gen;
        if (gen == 0ull) {
            gen = 1ull;
        }
        return gen;
    }

    uint64_t current_generation(uint32_t monitorKey) const noexcept {
        auto it = nextGenByMonitorKey_.find(monitorKey);
        return (it == nextGenByMonitorKey_.end()) ? 0ull : it->second;
    }

    void reset() noexcept {
        nextGenByMonitorKey_.clear();
    }

private:
    std::unordered_map<uint32_t, uint64_t> nextGenByMonitorKey_;
};

// Pure state tracker for sticky per-monitor Surface v2 PresentedSurface publication.
// Tracks surfaceGeneration (>= 1), incrementing on resize/reset and clearing sticky state
// so no stale pre-resize or pre-reset PresentedSurface can be served.
class WorkerPresentedSurfaceTracker {
public:
    uint64_t surface_generation() const noexcept { return surfaceGeneration_; }
    bool has_presented() const noexcept { return hasPresented_; }
    const RoundlyPresentedSurfacePayload& latest() const noexcept { return latest_; }

    void set_surface_generation(uint64_t nextGen) noexcept {
        surfaceGeneration_ = (nextGen == 0ull) ? 1ull : nextGen;
        hasPresented_ = false;
        presentCount_ = 0ull;
        latest_ = {};
        hasNotified_ = false;
        lastNotifiedKey_ = {};
        lastNotifiedWidthPx_ = 0u;
        lastNotifiedHeightPx_ = 0u;
        lastNotifiedBackdropSource_ = 0u;
    }

    uint64_t on_resize_or_reset() noexcept {
        ++surfaceGeneration_;
        if (surfaceGeneration_ == 0ull) {
            surfaceGeneration_ = 1ull;
        }
        hasPresented_ = false;
        presentCount_ = 0ull;
        latest_ = {};
        hasNotified_ = false;
        lastNotifiedKey_ = {};
        lastNotifiedWidthPx_ = 0u;
        lastNotifiedHeightPx_ = 0u;
        lastNotifiedBackdropSource_ = 0u;
        return surfaceGeneration_;
    }

    // Clears sticky state without bumping surfaceGeneration (e.g. disabled/T0/T1 clear).
    // Keeps presentCount monotonic within the current generation so a later re-enable
    // produces a strictly newer presentCount for the same SurfaceKey.
    void invalidate_without_bump() noexcept {
        hasPresented_ = false;
        latest_ = {};
        hasNotified_ = false;
        lastNotifiedKey_ = {};
        lastNotifiedWidthPx_ = 0u;
        lastNotifiedHeightPx_ = 0u;
        lastNotifiedBackdropSource_ = 0u;
    }

    WorkerPresentedSurfaceResult on_present_result(
        bool presentSucceeded,
        bool effectsEnabled,
        RenderTier effectiveTier,
        const WorkerReadyFrameSnapshot& snapBefore,
        const WorkerReadyFrameSnapshot& snapAfter,
        uint64_t workerEpoch,
        uint32_t monitorKey,
        uint64_t layoutSignature,
        uint32_t configRevision) noexcept {
        WorkerPresentedSurfaceResult res{};
        const bool tierEligible =
            effectiveTier == RenderTier::T2_BakedExact ||
            effectiveTier == RenderTier::T3_LiveExact;
        if (!presentSucceeded || !effectsEnabled || !tierEligible) {
            return res;
        }
        if (!snapBefore.valid() || !snapAfter.valid() || !snapBefore.same_identity(snapAfter)) {
            return res;
        }
        const PresentedBackdropSource backdrop =
            worker_frame_source_to_presented_backdrop(snapAfter.source);
        if (backdrop == PresentedBackdropSource::None) {
            return res;
        }
        const SurfaceKey key{ workerEpoch, monitorKey, surfaceGeneration_ };
        if (!is_valid_surface_key(key)) {
            return res;
        }
        if (snapAfter.widthPx == 0u || snapAfter.widthPx > kMaxLayoutDimensionPx ||
            snapAfter.heightPx == 0u || snapAfter.heightPx > kMaxLayoutDimensionPx) {
            return res;
        }

        const uint64_t nextCount = (presentCount_ == std::numeric_limits<uint64_t>::max())
            ? 1ull
            : (presentCount_ + 1ull);
        RoundlyPresentedSurfacePayload p{};
        p.version = kSurfaceV2PayloadVersion;
        p.sizeBytes = static_cast<uint32_t>(sizeof(RoundlyPresentedSurfacePayload));
        p.key = key;
        p.flags = kPresentedSurfaceAllFlags;
        p.presentCount = nextCount;
        p.layoutSignature = layoutSignature;
        p.widthPx = snapAfter.widthPx;
        p.heightPx = snapAfter.heightPx;
        p.configRevision = configRevision;
        p.backdropSource = static_cast<uint32_t>(backdrop);
        if (!is_valid_presented_surface_payload(p)) {
            return res;
        }

        presentCount_ = nextCount;
        latest_ = p;
        hasPresented_ = true;

        const bool notifyChanged =
            !hasNotified_ ||
            !surface_keys_equal(lastNotifiedKey_, key) ||
            lastNotifiedWidthPx_ != p.widthPx ||
            lastNotifiedHeightPx_ != p.heightPx ||
            lastNotifiedBackdropSource_ != p.backdropSource;
        if (notifyChanged) {
            hasNotified_ = true;
            lastNotifiedKey_ = key;
            lastNotifiedWidthPx_ = p.widthPx;
            lastNotifiedHeightPx_ = p.heightPx;
            lastNotifiedBackdropSource_ = p.backdropSource;
        }

        res.published = true;
        res.shouldNotifyDaemon = notifyChanged;
        res.payload = p;
        return res;
    }

private:
    uint64_t surfaceGeneration_ = 1ull;
    uint64_t presentCount_ = 0ull;
    bool hasPresented_ = false;
    RoundlyPresentedSurfacePayload latest_{};
    bool hasNotified_ = false;
    SurfaceKey lastNotifiedKey_{};
    uint32_t lastNotifiedWidthPx_ = 0u;
    uint32_t lastNotifiedHeightPx_ = 0u;
    uint32_t lastNotifiedBackdropSource_ = 0u;
};

} // namespace roundly

#pragma once

// Roundly v1.2 render motion cadence scheduler (stream D).
// Pure timing policy: no immediate context, no Present, no OS handles.
// Deadlines are skipped instead of queued; after settle the wait returns INFINITE.

#include "roundly_motion.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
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

} // namespace roundly

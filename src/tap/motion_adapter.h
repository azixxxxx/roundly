#pragma once

// Roundly v1.2 stream D integration adapters for TAP (pure, no WinRT/OS handles).
// Builds MotionPlan records from anim-sync geometry, tracks epoch/generation/transition
// uniqueness, gates the motion channel on negotiated caps and maps samples to T1 own-layer
// visual parameters. Used by tap_site.cpp and covered by tap_tests.

#include "roundly_motion.h"
#include "anim_sync.h"
#include "rgn_calculator.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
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
        rec.from = motion_shape_from_rect(from, el.cornerRadius, el.squircleExp, groupId, 0u);
        rec.to = motion_shape_from_rect(el.to, el.cornerRadius, el.squircleExp, groupId, 0u);
        if (is_valid_motion_plan_record(rec)) {
            out.push_back(rec);
        }
    }
    return out;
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
        mix(r.to.groupId);
        mix(r.to.flags);
    }
    return h;
}

// Per-monitor epoch/generation/transition ordering for MotionPlan emission.
class TapMotionPlanState {
public:
    struct MonitorPlanState {
        uint32_t generation = 0u;
        uint64_t lastTransitionId = 0u;
        uint64_t lastSignature = 0u;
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
        std::vector<RoundlyMotionPlanRecord>& outRecords) noexcept {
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
        h.flags = 0u;
        h.transitionId = transitionId;
        h.startQpc = startQpc;
        outRecords.assign(records.begin(), records.begin() + h.count);
        if (!is_valid_motion_plan(h, outRecords.data(), motion_plan_wire_size(h.count))) {
            return false;
        }
        st.generation = h.generation;
        st.lastTransitionId = transitionId;
        st.lastSignature = sig;
        st.hasPlan = true;
        outHeader = h;
        return true;
    }

private:
    uint32_t epoch_ = 1u;
    std::unordered_map<uint32_t, MonitorPlanState> monitors_;
};

// Capability gate for TAP -> daemon motion traffic. Failures disable the channel until
// the next explicit reconnect/attach signal; never retried per frame.
class TapMotionChannel {
public:
    static constexpr uint32_t kMaxNegotiationAttempts = 4u;

    void reset_for_reconnect() noexcept {
        enabled_ = false;
        failed_ = false;
        negotiating_ = false;
        flags_ = 0u;
        attempts_ = 0u;
    }

    bool begin_negotiation() noexcept {
        if (enabled_ || negotiating_ || attempts_ >= kMaxNegotiationAttempts) return false;
        failed_ = false;
        negotiating_ = true;
        return true;
    }

    bool negotiation_pending() const noexcept { return negotiating_; }
    bool failed() const noexcept { return failed_; }
    bool enabled() const noexcept { return enabled_; }
    uint32_t flags() const noexcept { return flags_; }
    uint32_t attempts() const noexcept { return attempts_; }
    bool can_retry() const noexcept {
        return !enabled_ && !negotiating_ && attempts_ < kMaxNegotiationAttempts;
    }

    void on_caps_response(bool transportOk, bool validCaps, const RoundlyMotionCapsPayload& caps) noexcept {
        negotiating_ = false;
        if (transportOk && validCaps && is_valid_motion_caps_payload(caps) &&
            (caps.flags & kMotionCapsKnownFlags) != 0u) {
            enabled_ = true;
            failed_ = false;
            flags_ = caps.flags;
            attempts_ = 0u;
            return;
        }
        enabled_ = false;
        failed_ = true;
        flags_ = 0u;
        if (attempts_ < kMaxNegotiationAttempts) ++attempts_;
    }

    void on_send_failure() noexcept {
        enabled_ = false;
        failed_ = true;
        negotiating_ = false;
        flags_ = 0u;
        if (attempts_ < kMaxNegotiationAttempts) ++attempts_;
    }

    bool can_send_plan() const noexcept { return enabled_ && (flags_ & kMotionCapsFlagPlan) != 0u; }
    bool can_send_pointer() const noexcept { return enabled_ && (flags_ & kMotionCapsFlagPointer) != 0u; }
    bool can_send_surface() const noexcept { return enabled_ && (flags_ & kMotionCapsFlagSurface) != 0u; }

private:
    bool enabled_ = false;
    bool failed_ = false;
    bool negotiating_ = false;
    uint32_t flags_ = 0u;
    uint32_t attempts_ = 0u;
};

struct TapVisualMotion {
    float offsetX = 0.0f;
    float offsetY = 0.0f;
    float scale = 1.0f;
    float opacity = 1.0f;
};

// Maps a sampled MotionPlan to T1 own-layer Offset/Scale/Opacity. Only the dominant
// record drives the shared glass layer; geometry-only moves of individual buttons stay
// neutral on T1 (the renderer owns per-shape interpolation in T2).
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

} // namespace roundly::tap

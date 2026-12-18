#pragma once

#include "dock_polish_types.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace roundly::tap {

namespace dock_polish_detail {

inline bool finite(float v) noexcept { return std::isfinite(v); }

inline bool finite(double v) noexcept { return std::isfinite(v); }

inline bool valid_bounds(const DockPolishElement& e) noexcept {
    return finite(e.startDip) && finite(e.endDip) && e.endDip > e.startDip;
}

inline double center_dip(const DockPolishElement& e) noexcept {
    return (static_cast<double>(e.startDip) + static_cast<double>(e.endDip)) * 0.5;
}

inline double half_dip(const DockPolishElement& e) noexcept {
    return (static_cast<double>(e.endDip) - static_cast<double>(e.startDip)) * 0.5;
}

inline bool layout_buttons_valid(const std::vector<DockPolishElement>& buttons) noexcept {
    for (size_t i = 0; i < buttons.size(); ++i) {
        const auto& a = buttons[i];
        if (a.token == kDockPolishNoToken || !valid_bounds(a)) {
            return false;
        }
        for (size_t j = i + 1; j < buttons.size(); ++j) {
            if (buttons[j].token == a.token) {
                return false;
            }
        }
    }
    return true;
}

inline const DockPolishElement* find_unique_token(
    const std::vector<DockPolishElement>& buttons,
    uint64_t token,
    size_t& outIndex) noexcept {
    if (token == kDockPolishNoToken) {
        return nullptr;
    }
    const DockPolishElement* found = nullptr;
    size_t foundIndex = 0;
    size_t count = 0;
    for (size_t i = 0; i < buttons.size(); ++i) {
        if (buttons[i].token == token) {
            found = &buttons[i];
            foundIndex = i;
            ++count;
        }
    }
    if (count != 1) {
        return nullptr;
    }
    outIndex = foundIndex;
    return found;
}

inline bool element_eligible(const DockPolishElement& e) noexcept {
    return e.role == DockPolishRole::AppButton && e.identityVerified && !e.foreignTransform;
}

} // namespace dock_polish_detail

// Gaussian neighbor weight inside a radius of two pitch steps.
inline float gaussian_weight(float distanceDip, float pitchDip) noexcept {
    if (!std::isfinite(distanceDip) || !std::isfinite(pitchDip) || pitchDip <= 0.0f) {
        return 0.0f;
    }
    const double d = std::fabs(static_cast<double>(distanceDip));
    const double p = static_cast<double>(pitchDip);
    if (d > static_cast<double>(kDockPolishHoverRadiusSteps) * p + 1e-6) {
        return 0.0f;
    }
    const double ratio = d / p;
    const double w = std::exp(-0.5 * ratio * ratio);
    if (!std::isfinite(w)) {
        return 0.0f;
    }
    return static_cast<float>(std::clamp(w, 0.0, 1.0));
}

// Signed physical offset (DIP) of the launch bounce, positive right/down.
// Left -> +x, Right -> -x, Top -> +y, Bottom -> -y. RTL never flips this sign.
inline float dock_polish_inward_sign(TaskbarEdge edge) noexcept {
    switch (edge) {
        case TaskbarEdge::Left:   return 1.0f;
        case TaskbarEdge::Right:  return -1.0f;
        case TaskbarEdge::Top:    return 1.0f;
        case TaskbarEdge::Bottom: return -1.0f;
        default:                  return 0.0f;
    }
}

inline uint32_t evaluate_stagger_delay(
    const DockPolishSettings& settings,
    bool isNewButton,
    int32_t rank,
    DockPolishSuppress suppress) noexcept {
    if (!settings.enabled || !isNewButton || suppress != DockPolishSuppress::None) {
        return 0u;
    }
    if (rank <= 0) {
        return 0u;
    }
    uint32_t per = settings.staggerPerButtonMs;
    if (per < kDockPolishMinStaggerMs) {
        per = kDockPolishMinStaggerMs;
    }
    if (per > kDockPolishMaxStaggerMs) {
        per = kDockPolishMaxStaggerMs;
    }
    const uint64_t raw =
        static_cast<uint64_t>(static_cast<uint32_t>(rank)) * static_cast<uint64_t>(per);
    return static_cast<uint32_t>((std::min)(raw, static_cast<uint64_t>(kDockPolishMaxTotalStaggerMs)));
}

// Assigns 0-based reading-order ranks to new buttons. LTR: ascending physical
// coordinate, RTL: descending. Returns (token, rank) pairs for new buttons only.
inline std::vector<std::pair<uint64_t, int32_t>> assign_stagger_ranks(
    const std::vector<DockPolishElement>& buttons,
    bool isRtl) noexcept {
    std::vector<const DockPolishElement*> fresh;
    fresh.reserve(buttons.size());
    for (const auto& b : buttons) {
        if (b.isNewButton) {
            fresh.push_back(&b);
        }
    }
    auto safe_center = [](const DockPolishElement& e) noexcept -> double {
        if (!dock_polish_detail::valid_bounds(e)) {
            return 0.0;
        }
        return dock_polish_detail::center_dip(e);
    };
    std::sort(fresh.begin(), fresh.end(), [&](const DockPolishElement* a, const DockPolishElement* b) {
        const double ca = safe_center(*a);
        const double cb = safe_center(*b);
        if (ca != cb) {
            return isRtl ? (ca > cb) : (ca < cb);
        }
        return a->token < b->token;
    });
    std::vector<std::pair<uint64_t, int32_t>> out;
    out.reserve(fresh.size());
    for (size_t i = 0; i < fresh.size(); ++i) {
        out.emplace_back(fresh[i]->token, static_cast<int32_t>(i));
    }
    return out;
}

inline void apply_stagger_ranks(std::vector<DockPolishElement>& buttons, bool isRtl) noexcept {
    const auto ranked = assign_stagger_ranks(buttons, isRtl);
    for (auto& b : buttons) {
        b.newButtonRank = 0;
    }
    for (const auto& entry : ranked) {
        for (auto& b : buttons) {
            if (b.token == entry.first) {
                b.newButtonRank = entry.second;
                break;
            }
        }
    }
}

// Pure single-button evaluation. Returns (scale, offsetDip, delayMs, bounceDip)
// with default (1.0, 0.0, 0, 0.0). Output units: DIP along the physical main
// axis for offsetDip and along the physical inward axis for bounceDip.
inline DockPolishOutput EvaluateDock(const DockPolishInput& in) noexcept {
    DockPolishOutput out{};

    if (!in.settings.enabled) {
        return out;
    }
    if (in.suppress != DockPolishSuppress::None) {
        return out;
    }

    size_t targetIndex = 0;
    const DockPolishElement* target =
        dock_polish_detail::find_unique_token(in.buttons, in.targetToken, targetIndex);
    (void)targetIndex;
    if (!target || !dock_polish_detail::valid_bounds(*target)) {
        return out;
    }
    if (!dock_polish_detail::element_eligible(*target)) {
        return out;
    }

    // Stagger applies to verified app buttons only; suppression already zeroes it.
    out.delayMs = evaluate_stagger_delay(
        in.settings, target->isNewButton, target->newButtonRank, in.suppress);

    // Launch bounce: requires a confirmed shell launch grant for this token.
    if (in.launch.kind == DockPolishLaunchKind::ConfirmedShellLaunch &&
        in.launch.allowBounce &&
        in.launch.launchId != 0 &&
        in.launch.targetToken == target->token &&
        std::isfinite(in.launch.elapsedMs)) {
        const float inward = dock_polish_inward_sign(in.edge);
        if (inward != 0.0f) {
            float amp = in.settings.bounceAmplitudeDip;
            if (!std::isfinite(amp)) {
                amp = 2.5f;
            }
            amp = std::clamp(amp, kDockPolishMinBounceDip, kDockPolishMaxBounceDip);
            uint32_t dur = in.settings.bounceDurationMs;
            dur = std::clamp(dur, kDockPolishMinBounceMs, kDockPolishMaxBounceMs);
            const double elapsed = in.launch.elapsedMs;
            if (elapsed >= 0.0 && elapsed < static_cast<double>(dur)) {
                out.bounceActive = true;
                if (elapsed > 0.0) {
                    const double t = elapsed / static_cast<double>(dur);
                    const double env = std::sin(3.14159265358979323846 * t);
                    const double magnitude = static_cast<double>(amp) * std::max(0.0, env);
                    out.bounceDip = static_cast<float>(static_cast<double>(inward) * magnitude);
                }
            }
        }
    }

    // Hover magnification and neighbor shift.
    if (!in.hoverActive || in.hoveredToken == kDockPolishNoToken) {
        return out;
    }
    if (!std::isfinite(in.pitchDip) || in.pitchDip <= 0.0f) {
        return out;
    }
    if (!std::isfinite(in.minGapDip) || in.minGapDip < 0.0f) {
        return out;
    }
    if (in.hasPanelBounds) {
        if (!std::isfinite(in.panelStartDip) || !std::isfinite(in.panelEndDip) ||
            in.panelEndDip <= in.panelStartDip) {
            return out;
        }
    }
    if (!dock_polish_detail::layout_buttons_valid(in.buttons)) {
        return out;
    }

    size_t hoveredIndex = 0;
    const DockPolishElement* hovered =
        dock_polish_detail::find_unique_token(in.buttons, in.hoveredToken, hoveredIndex);
    (void)hoveredIndex;
    if (!hovered || !dock_polish_detail::element_eligible(*hovered)) {
        return out;
    }

    const double maxScale = static_cast<double>(
        in.settings.enhanced ? kDockPolishEnhancedMaxScale : kDockPolishNormalMaxScale);

    // Keep the magnified hovered button inside the panel bounds when provided.
    if (in.hasPanelBounds) {
        const double hc = dock_polish_detail::center_dip(*hovered);
        const double half = dock_polish_detail::half_dip(*hovered) * maxScale;
        if (hc - half < static_cast<double>(in.panelStartDip) - 1e-4 ||
            hc + half > static_cast<double>(in.panelEndDip) + 1e-4) {
            return out;
        }
    }

    const size_t n = in.buttons.size();
    std::vector<size_t> order(n);
    for (size_t i = 0; i < n; ++i) {
        order[i] = i;
    }
    std::sort(order.begin(), order.end(), [&](size_t ia, size_t ib) {
        const double ca = dock_polish_detail::center_dip(in.buttons[ia]);
        const double cb = dock_polish_detail::center_dip(in.buttons[ib]);
        if (ca != cb) {
            return ca < cb;
        }
        if (in.buttons[ia].startDip != in.buttons[ib].startDip) {
            return in.buttons[ia].startDip < in.buttons[ib].startDip;
        }
        return in.buttons[ia].token < in.buttons[ib].token;
    });

    std::vector<double> centers(n, 0.0);
    std::vector<double> halves(n, 0.0);
    std::vector<double> scales(n, 1.0);
    std::vector<double> shifts(n, 0.0);
    std::vector<double> weights(n, 0.0);
    std::vector<bool> eligible(n, false);

    int h = -1;
    int t = -1;
    for (size_t i = 0; i < n; ++i) {
        const auto& e = in.buttons[order[i]];
        centers[i] = dock_polish_detail::center_dip(e);
        halves[i] = dock_polish_detail::half_dip(e);
        if (e.token == in.hoveredToken) {
            h = static_cast<int>(i);
        }
        if (e.token == in.targetToken) {
            t = static_cast<int>(i);
        }
    }
    if (h < 0 || t < 0) {
        return out;
    }

    const double pitch = static_cast<double>(in.pitchDip);
    const double radius = static_cast<double>(kDockPolishHoverRadiusSteps) * pitch + 1e-6;
    for (size_t i = 0; i < n; ++i) {
        const auto& e = in.buttons[order[i]];
        if (!dock_polish_detail::element_eligible(e)) {
            continue;
        }
        const double dist = std::fabs(centers[i] - centers[static_cast<size_t>(h)]);
        double w = 0.0;
        if (static_cast<int>(i) == h) {
            w = 1.0;
        } else if (dist <= radius) {
            w = static_cast<double>(gaussian_weight(static_cast<float>(dist), in.pitchDip));
        }
        if (w <= 0.0) {
            continue;
        }
        weights[i] = w;
        scales[i] = 1.0 + (maxScale - 1.0) * w;
        eligible[i] = true;
    }
    // Hovered button is always eligible here (validated above), weight exactly 1.
    weights[static_cast<size_t>(h)] = 1.0;
    scales[static_cast<size_t>(h)] = maxScale;
    eligible[static_cast<size_t>(h)] = true;

    const double minGap = static_cast<double>(in.minGapDip);
    const double maxShift = static_cast<double>(kDockPolishMaxNeighborShiftDip);

    // Right side of the hovered button: neighbors shift left (negative main-axis).
    for (size_t j = static_cast<size_t>(h) + 1; j < n; ++j) {
        const double dist = centers[j] - centers[static_cast<size_t>(h)];
        if (dist > radius) {
            break;
        }
        if (!eligible[j] || weights[j] <= 0.0) {
            continue;
        }
        const double desired = maxShift * weights[j];
        const size_t inner = j - 1;
        const double innerRight = centers[inner] + halves[inner] * scales[inner] + shifts[inner];
        const double targetLeft = centers[j] - halves[j] * scales[j];
        double available = targetLeft - innerRight - minGap;
        if (available < 0.0) {
            available = 0.0;
        }
        const double allowed = (std::max)(0.0, (std::min)({ desired, maxShift, available }));
        shifts[j] = -allowed;
    }

    // Left side of the hovered button: neighbors shift right (positive main-axis).
    for (int j = h - 1; j >= 0; --j) {
        const size_t ju = static_cast<size_t>(j);
        const double dist = centers[static_cast<size_t>(h)] - centers[ju];
        if (dist > radius) {
            break;
        }
        if (!eligible[ju] || weights[ju] <= 0.0) {
            continue;
        }
        const double desired = maxShift * weights[ju];
        const size_t inner = ju + 1;
        const double innerLeft = centers[inner] - halves[inner] * scales[inner] + shifts[inner];
        const double targetRight = centers[ju] + halves[ju] * scales[ju];
        double available = innerLeft - targetRight - minGap;
        if (available < 0.0) {
            available = 0.0;
        }
        const double allowed = (std::max)(0.0, (std::min)({ desired, maxShift, available }));
        shifts[ju] = allowed;
    }

    const size_t tu = static_cast<size_t>(t);
    if (eligible[tu] && weights[tu] > 0.0) {
        out.scale = static_cast<float>(scales[tu]);
        out.offsetDip = static_cast<float>(shifts[tu]);
        out.weight = static_cast<float>(weights[tu]);
        out.hoverApplied = true;
    }
    return out;
}

inline DockPolishOutput evaluate_dock(const DockPolishInput& in) noexcept {
    return EvaluateDock(in);
}

// Evaluates every button in input order; duplicate tokens get default output.
inline std::vector<DockPolishOutput> evaluate_dock_all(const DockPolishInput& in) noexcept {
    std::vector<DockPolishOutput> results;
    results.reserve(in.buttons.size());
    for (const auto& b : in.buttons) {
        DockPolishInput per = in;
        per.targetToken = b.token;
        results.push_back(EvaluateDock(per));
    }
    return results;
}

// Stateful one-shot launch bounce guard and suppression reset.
// Evaluate() must be called with a monotonic nowMs; it only ever grants
// allowBounce once per strictly increasing confirmed launch id.
class DockPolishController {
public:
    DockPolishOutput evaluate(const DockPolishInput& in, double nowMs) noexcept {
        DockPolishInput local = in;
        local.launch = DockPolishLaunch{};

        const bool timeValid = std::isfinite(nowMs);
        if (!timeValid) {
            active_ = false;
            return DockPolishOutput{};
        }
        const bool disabled =
            !in.settings.enabled || in.suppress != DockPolishSuppress::None;

        if (disabled) {
            active_ = false;
            if (in.launch.launchId != 0 && in.launch.targetToken == in.targetToken) {
                if (in.launch.launchId > lastSeenLaunchId_) {
                    lastSeenLaunchId_ = in.launch.launchId;
                }
            }
            return EvaluateDock(local);
        }

        uint32_t dur = in.settings.bounceDurationMs;
        dur = std::clamp(dur, kDockPolishMinBounceMs, kDockPolishMaxBounceMs);

        bool started = false;
        if (in.launch.launchId != 0 && in.launch.targetToken == in.targetToken) {
            if (in.launch.launchId > lastSeenLaunchId_) {
                lastSeenLaunchId_ = in.launch.launchId;
                if (in.launch.kind == DockPolishLaunchKind::ConfirmedShellLaunch &&
                    bounce_target_eligible(in)) {
                    active_ = true;
                    activeLaunchId_ = in.launch.launchId;
                    activeTargetToken_ = in.targetToken;
                    activeStartMs_ = nowMs;
                    lastStartedLaunchId_ = in.launch.launchId;
                    started = true;
                } else if (active_ && activeTargetToken_ == in.targetToken) {
                    active_ = false;
                }
            }
        }

        if (active_ && activeTargetToken_ == in.targetToken) {
            if (nowMs < activeStartMs_) {
                active_ = false;
            } else {
                const double elapsed = nowMs - activeStartMs_;
                if (elapsed >= static_cast<double>(dur)) {
                    active_ = false;
                } else {
                    local.launch.kind = DockPolishLaunchKind::ConfirmedShellLaunch;
                    local.launch.launchId = activeLaunchId_;
                    local.launch.targetToken = activeTargetToken_;
                    local.launch.elapsedMs = elapsed;
                    local.launch.allowBounce = true;
                }
            }
        }

        DockPolishOutput out = EvaluateDock(local);
        out.bounceStarted = started;
        return out;
    }

    void reset() noexcept {
        active_ = false;
        activeLaunchId_ = 0;
        activeTargetToken_ = 0;
        activeStartMs_ = 0.0;
        lastSeenLaunchId_ = 0;
        lastStartedLaunchId_ = 0;
    }

    void cancel_active() noexcept { active_ = false; }

    bool bounce_active() const noexcept { return active_; }
    uint64_t active_launch_id() const noexcept { return activeLaunchId_; }
    uint64_t active_target_token() const noexcept { return activeTargetToken_; }
    uint64_t last_seen_launch_id() const noexcept { return lastSeenLaunchId_; }
    uint64_t last_started_launch_id() const noexcept { return lastStartedLaunchId_; }

private:
    static bool bounce_target_eligible(const DockPolishInput& in) noexcept {
        if (dock_polish_inward_sign(in.edge) == 0.0f) {
            return false;
        }
        size_t idx = 0;
        const DockPolishElement* target =
            dock_polish_detail::find_unique_token(in.buttons, in.targetToken, idx);
        (void)idx;
        if (!target || !dock_polish_detail::valid_bounds(*target)) {
            return false;
        }
        return dock_polish_detail::element_eligible(*target);
    }

    bool active_ = false;
    uint64_t activeLaunchId_ = 0;
    uint64_t activeTargetToken_ = 0;
    double activeStartMs_ = 0.0;
    uint64_t lastSeenLaunchId_ = 0;
    uint64_t lastStartedLaunchId_ = 0;
};

} // namespace roundly::tap

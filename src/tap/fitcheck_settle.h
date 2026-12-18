#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace roundly::tap {

inline constexpr uint8_t  kFitSettleRequiredStableTicks = 3u;
inline constexpr uint64_t kFitSettleMinElapsedMs        = 600ull;
inline constexpr uint8_t  kFitSettleMaxRetries           = 14u;
inline constexpr uint32_t kFitSettleRefreshDelayMs       = 60u;

template <typename ElemRange, typename ShowDesktopKind>
inline void append_fit_elements_sig(
    std::string& sig,
    const ElemRange& elements,
    ShowDesktopKind showDesktopKind) {
    for (const auto& me : elements) {
        if (me.kind == showDesktopKind) continue;
        if (me.chrome.valid()) {
            char sbuf[48]{};
            std::snprintf(sbuf, sizeof(sbuf), "c%d:%ld,%ld,%ld,%ld;",
                static_cast<int>(me.kind),
                std::lround(me.chrome.x), std::lround(me.chrome.y),
                std::lround(me.chrome.w), std::lround(me.chrome.h));
            sig += sbuf;
        }
        if (me.content.valid()) {
            char sbuf[48]{};
            std::snprintf(sbuf, sizeof(sbuf), "n%d:%ld,%ld,%ld,%ld;",
                static_cast<int>(me.kind),
                std::lround(me.content.x), std::lround(me.content.y),
                std::lround(me.content.w), std::lround(me.content.h));
            sig += sbuf;
        }
    }
}

struct FitSettleState {
    uint32_t configRev = 0;
    uint32_t mode = 0;
    uint32_t shapeCount = 0;
    bool initialized = false;
    uint64_t transitionTickMs = 0;
    uint8_t stableTicks = 0;
    uint8_t retriesRemaining = 0;
    std::string lastBoxSig;
    uint8_t pipRetryCount = 0;
    uint8_t unarrangedRetryCount = 0;
    bool firstFrameChecked = false;
    bool firstFrameOk = true;
};

struct FitSettleInput {
    uint32_t configRev = 0;
    uint32_t mode = 0;
    uint32_t shapeCount = 0;
    bool mutatingState = false;
    uint64_t nowTickMs = 0;
    std::string boxSig;
    // v1.2 stream A: first-frame entry check captured on the first sample after
    // a structural transition and reported with the settled FITCHECK result.
    bool sampleFirstFrame = false;
    bool firstFrameOk = true;
};

struct FitSettleDecision {
    bool readyForFitcheck = false;
    bool needRefresh = false;
    uint32_t refreshDelayMs = kFitSettleRefreshDelayMs;
    bool firstFrameViolation = false;
};

// Gates [FITCHECK] until layout geometry stabilizes (>= 3 matching samples) AND
// the bounded entrance transition window (>= 600 ms, up to 14 refreshes) completes.
inline FitSettleDecision evaluate_fitcheck_settle(
    FitSettleState& state,
    const FitSettleInput& in) noexcept {
    FitSettleDecision out{};

    const bool structuralTransition =
        !state.initialized ||
        (state.configRev != in.configRev) ||
        (state.mode != in.mode) ||
        (state.shapeCount != in.shapeCount) ||
        in.mutatingState;

    if (structuralTransition) {
        state.initialized = true;
        state.configRev = in.configRev;
        state.mode = in.mode;
        state.shapeCount = in.shapeCount;
        state.transitionTickMs = in.nowTickMs;
        state.lastBoxSig = in.boxSig;
        state.stableTicks = 1u;
        state.retriesRemaining = kFitSettleMaxRetries;
        state.firstFrameChecked = in.sampleFirstFrame;
        state.firstFrameOk = in.sampleFirstFrame ? in.firstFrameOk : true;
        out.readyForFitcheck = false;
        out.needRefresh = true;
        out.refreshDelayMs = kFitSettleRefreshDelayMs;
        return out;
    }

    if (in.sampleFirstFrame && !state.firstFrameChecked) {
        state.firstFrameChecked = true;
        state.firstFrameOk = in.firstFrameOk;
    }

    if (in.boxSig != state.lastBoxSig) {
        state.lastBoxSig = in.boxSig;
        state.stableTicks = 1u;
        if (state.retriesRemaining > 0u) {
            --state.retriesRemaining;
            out.readyForFitcheck = false;
            out.needRefresh = true;
            out.refreshDelayMs = kFitSettleRefreshDelayMs;
            return out;
        }
        out.readyForFitcheck = true;
        out.needRefresh = false;
        out.firstFrameViolation = state.firstFrameChecked && !state.firstFrameOk;
        return out;
    }

    if (state.stableTicks < kFitSettleRequiredStableTicks) {
        ++state.stableTicks;
    }

    const uint64_t elapsedMs = (in.nowTickMs >= state.transitionTickMs)
        ? (in.nowTickMs - state.transitionTickMs)
        : kFitSettleMinElapsedMs;

    const bool settled =
        (state.stableTicks >= kFitSettleRequiredStableTicks) &&
        (elapsedMs >= kFitSettleMinElapsedMs);

    if (settled) {
        state.retriesRemaining = 0u;
        out.readyForFitcheck = true;
        out.needRefresh = false;
        out.firstFrameViolation = state.firstFrameChecked && !state.firstFrameOk;
        return out;
    }

    if (state.retriesRemaining > 0u) {
        --state.retriesRemaining;
        out.readyForFitcheck = false;
        out.needRefresh = true;
        out.refreshDelayMs = kFitSettleRefreshDelayMs;
        return out;
    }

    out.readyForFitcheck = true;
    out.needRefresh = false;
    out.firstFrameViolation = state.firstFrameChecked && !state.firstFrameOk;
    return out;
}

} // namespace roundly::tap

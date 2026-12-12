#include "compact_dock_solver.h"

#include <algorithm>
#include <cmath>

namespace roundly::tap {

const char* compact_fallback_reason_name(CompactDockFallbackReason reason) noexcept {
    switch (reason) {
        case CompactDockFallbackReason::None:              return "None";
        case CompactDockFallbackReason::Disabled:          return "Disabled";
        case CompactDockFallbackReason::AutoHide:          return "AutoHide";
        case CompactDockFallbackReason::NativeOverflow:    return "NativeOverflow";
        case CompactDockFallbackReason::WidgetsCollision:  return "WidgetsCollision";
        case CompactDockFallbackReason::InsufficientSpace: return "InsufficientSpace";
        case CompactDockFallbackReason::HysteresisWaiting: return "HysteresisWaiting";
        case CompactDockFallbackReason::AmbiguousHwnd:     return "AmbiguousHwnd";
        case CompactDockFallbackReason::ForeignTransform:  return "ForeignTransform";
        case CompactDockFallbackReason::UnsafeClip:        return "UnsafeClip";
        case CompactDockFallbackReason::InvalidGeometry:   return "InvalidGeometry";
        default:                                           return "Unknown";
    }
}

namespace {

float to_logical_pos(float p, float L, bool isRtl) noexcept {
    return isRtl ? (L - p) : p;
}

void to_logical_span(float p0, float p1, float L, bool isRtl, float& out0, float& out1) noexcept {
    if (isRtl) {
        out0 = L - p1;
        out1 = L - p0;
    } else {
        out0 = p0;
        out1 = p1;
    }
}

CompactDockSolution make_fallback(
    CompactDockFallbackReason reason,
    float freePx,
    uint32_t nextAgreeing) noexcept {
    CompactDockSolution sol{};
    sol.active = false;
    sol.inFallback = true;
    sol.fallbackReason = reason;
    sol.freePx = freePx;
    sol.weight = 0.0f;
    sol.nextAgreeingFramesSinceFallback = nextAgreeing;
    return sol;
}

} // namespace

CompactDockSolution CompactDockSolver::solve(const CompactDockInput& in) noexcept {
    const float safeScale = (std::isfinite(in.dpiScale) && in.dpiScale > 0.0f) ? in.dpiScale : 1.0f;
    const float L = in.windowMainPx;

    if (!std::isfinite(L) || L <= 1.0f || !in.hasApps ||
        !std::isfinite(in.appsStartPx) || !std::isfinite(in.appsEndPx) ||
        in.appsEndPx <= in.appsStartPx) {
        return make_fallback(CompactDockFallbackReason::InvalidGeometry, 0.0f, 0u);
    }
    if (in.hasTray &&
        (!std::isfinite(in.trayStartPx) || !std::isfinite(in.trayEndPx) ||
         in.trayEndPx <= in.trayStartPx)) {
        return make_fallback(CompactDockFallbackReason::InvalidGeometry, 0.0f, 0u);
    }
    if (!std::isfinite(in.gapPx) || !std::isfinite(in.endMarginPx) || !std::isfinite(in.widgetsReservedSpanPx)) {
        return make_fallback(CompactDockFallbackReason::InvalidGeometry, 0.0f, 0u);
    }

    if (in.autoHideActive) {
        return make_fallback(CompactDockFallbackReason::AutoHide, 0.0f, 0u);
    }
    if (in.hasNativeOverflow) {
        return make_fallback(CompactDockFallbackReason::NativeOverflow, 0.0f, 0u);
    }

    const float gapPx = (std::max)(0.0f, in.gapPx);
    const float endMarginPx = (std::max)(0.0f, in.endMarginPx);
    const float widgetsReserved = (std::max)(0.0f, in.widgetsReservedSpanPx);

    float a0Log = 0.0f;
    float a1Log = 0.0f;
    to_logical_span(in.appsStartPx, in.appsEndPx, L, in.isRtl, a0Log, a1Log);

    float t0Log = 0.0f;
    float t1Log = 0.0f;
    if (in.hasTray) {
        to_logical_span(in.trayStartPx, in.trayEndPx, L, in.isRtl, t0Log, t1Log);
    }

    bool startShiftBlocked = false;
    float rawStartRelLog = 0.0f;
    if (in.isIslandsMode && in.hasStartGroup && in.hasAppButtons &&
        std::isfinite(in.startProtectedEndPx) && std::isfinite(in.appsProtectedStartPx)) {
        const float sEndLog = to_logical_pos(in.startProtectedEndPx, L, in.isRtl);
        const float pStartLog = to_logical_pos(in.appsProtectedStartPx, L, in.isRtl);
        const float natGap = pStartLog - sEndLog;
        if (natGap < gapPx - 0.5f) {
            if (in.canShiftStartSafely) {
                const float extra = gapPx - natGap;
                a0Log -= extra;
                rawStartRelLog = -extra;
            } else {
                startShiftBlocked = true;
            }
        }
    }

    const float A = (std::max)(0.0f, a1Log - a0Log);
    float T = in.hasTray ? (std::max)(0.0f, t1Log - t0Log) : 0.0f;
    const float G = in.hasTray ? gapPx : 0.0f;

    float rawClockRelLog = 0.0f;
    if (in.allowClockSplit && in.hasTray && in.hasClockGroup && in.canShiftClockSafely &&
        std::isfinite(in.trayGroupProtectedEndPx) && std::isfinite(in.clockProtectedStartPx)) {
        const float trayEndLog = to_logical_pos(in.trayGroupProtectedEndPx, L, in.isRtl);
        const float clkStartLog = to_logical_pos(in.clockProtectedStartPx, L, in.isRtl);
        const float natClkGap = clkStartLog - trayEndLog;
        if (natClkGap < gapPx - 0.5f) {
            const float extraClk = gapPx - natClkGap;
            const float freeWithoutClk = L - ((A + G + T) + 2.0f * endMarginPx) - widgetsReserved;
            if (freeWithoutClk - extraClk >= 16.0f * safeScale) {
                t1Log += extraClk;
                T = (std::max)(0.0f, t1Log - t0Log);
                rawClockRelLog = extraClk;
            }
        }
    }

    const float C = A + G + T;
    const float SLog = std::floor((L - C) / 2.0f);
    const float rawAppsLog = SLog - a0Log;
    const float rawTrayLog = in.hasTray ? (SLog + A + G - t0Log) : 0.0f;

    const float free = L - (C + 2.0f * endMarginPx) - widgetsReserved;

    bool widgetsCollision = false;
    if (in.hasWidgets && std::isfinite(in.widgetsStartPx) && std::isfinite(in.widgetsEndPx) &&
        in.widgetsEndPx > in.widgetsStartPx) {
        float w0Log = 0.0f;
        float w1Log = 0.0f;
        to_logical_span(in.widgetsStartPx, in.widgetsEndPx, L, in.isRtl, w0Log, w1Log);
        widgetsCollision = (SLog < w1Log + gapPx) && (SLog + C + gapPx > w0Log);
    }

    if (widgetsCollision) {
        CompactDockSolution sol = make_fallback(CompactDockFallbackReason::WidgetsCollision, free, 0u);
        sol.startShiftBlocked = startShiftBlocked;
        return sol;
    }

    if (free <= 0.0f || C >= L) {
        CompactDockSolution sol = make_fallback(CompactDockFallbackReason::InsufficientSpace, free, 0u);
        sol.startShiftBlocked = startShiftBlocked;
        return sol;
    }

    const float reentryThreshold = 16.0f * safeScale;
    if (in.wasInFallback) {
        if (free < reentryThreshold) {
            CompactDockSolution sol = make_fallback(CompactDockFallbackReason::HysteresisWaiting, free, 0u);
            sol.startShiftBlocked = startShiftBlocked;
            return sol;
        }
        if (in.agreeingFramesSinceFallback < 2u) {
            CompactDockSolution sol = make_fallback(
                CompactDockFallbackReason::HysteresisWaiting,
                free,
                in.agreeingFramesSinceFallback);
            sol.startShiftBlocked = startShiftBlocked;
            return sol;
        }
    }

    const float expandWindow = 32.0f * safeScale;
    const float u = std::clamp(free / expandWindow, 0.0f, 1.0f);
    const float weight = u * u * (3.0f - 2.0f * u);

    const float sign = in.isRtl ? -1.0f : 1.0f;

    CompactDockSolution sol{};
    sol.active = true;
    sol.inFallback = false;
    sol.fallbackReason = CompactDockFallbackReason::None;
    sol.startShiftBlocked = startShiftBlocked;
    sol.freePx = free;
    sol.weight = weight;

    sol.rawAppsOffsetPx = sign * rawAppsLog;
    sol.rawTrayOffsetPx = in.hasTray ? (sign * rawTrayLog) : 0.0f;
    sol.rawStartRelOffsetPx = sign * rawStartRelLog;
    sol.rawClockRelOffsetPx = sign * rawClockRelLog;

    sol.appliedAppsOffsetPx = static_cast<int32_t>(std::lround(weight * sol.rawAppsOffsetPx));
    sol.appliedTrayOffsetPx = in.hasTray ? static_cast<int32_t>(std::lround(weight * sol.rawTrayOffsetPx)) : 0;
    sol.appliedStartRelOffsetPx = static_cast<int32_t>(std::lround(weight * sol.rawStartRelOffsetPx));
    sol.appliedClockRelOffsetPx = static_cast<int32_t>(std::lround(weight * sol.rawClockRelOffsetPx));

    sol.effectiveGroupStartPx = in.isRtl ? (L - (SLog + C)) : SLog;
    sol.effectiveGroupSpanPx = C;
    sol.nextAgreeingFramesSinceFallback = 2u;
    return sol;
}

} // namespace roundly::tap

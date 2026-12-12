#pragma once

#include "roundly_types.h"
#include "roundly_visual_constants.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace roundly {

// Self-contained ChromeFit DIP constants (kept out of roundly_visual_constants.h for header independence).
inline constexpr float kPipIconClearanceDips     = 2.0f;
inline constexpr float kTrayChevronDiameterDips  = 24.0f;

struct ChromeFitPlan {
    float scale = 1.0f;
    int crossPx = 48;
    int nativeSlotPx = 40;
    int marginPx = 5;
    int bandPx = 38;
    int insetPx = 3;
    int chromePx = 32;
    int sysChromePx = 34;
    int sysInsetPx = 2;
    int chevronChromePx = 24;
    int circlePx = 38;
    int islandRadiusPx = 16;
    int pillRadiusPx = 19;
    int chromeRadiusPx = 8;
    int trayMainInsetPx = 3;
    int pipLenPx = 16;
    int pipThickPx = 3;
    int pipFromChromePx = 1;
    int pipFromCirclePx = 4;
    int maxPipCircleMainPx = 18;
    bool usedImpossibleGeometryFallback = false;
};

namespace detail {

inline int match_parity_ceil(int targetParityOf, float value) noexcept {
    int v = static_cast<int>(std::ceil(value));
    if (((targetParityOf - v) & 1) != 0) {
        ++v;
    }
    return v;
}

inline int clamp_parity(int targetParityOf, int v, int lo, int hi) noexcept {
    if (lo > hi) {
        std::swap(lo, hi);
    }
    int c = std::clamp(v, lo, hi);
    if (((targetParityOf - c) & 1) != 0) {
        if (c + 1 <= hi) {
            ++c;
        } else if (c - 1 >= lo) {
            --c;
        }
    }
    return c;
}

} // namespace detail

// Concentric 24 DIP dome diameter for the system tray overflow chevron inside bandPx/chromePx.
inline int compute_tray_chevron_dome_px(int bandPx, int chromePx, float scale) noexcept {
    const float s = (std::isfinite(scale) && scale > 0.0f) ? scale : 1.0f;
    const int safeChrome = (std::max)(8, chromePx);
    const int lo = (std::min)(16, safeChrome);
    const int hi = (std::max)(lo, safeChrome);
    return detail::clamp_parity(
        bandPx,
        detail::match_parity_ceil(bandPx, kTrayChevronDiameterDips * s),
        lo,
        hi);
}

// Clamps running indicator length inside a circular button chord so endpoints stay within the rim clearance.
inline int compute_circle_pip_max_len_px(
    int circlePx,
    int pipFromCirclePx,
    int pipThickPx,
    int pipLenPx,
    float scale) noexcept {
    const float s = (std::isfinite(scale) && scale > 0.0f) ? scale : 1.0f;
    const int safeCircle = (std::max)(8, circlePx);
    const int safeThick = (std::max)(1, pipThickPx);
    const float rOuter = static_cast<float>(safeCircle) * 0.5f;
    const float rSafe = (std::max)(1.0f, rOuter - kPipCircleRimClearanceDips * s);
    const float rCap = static_cast<float>(safeThick) * 0.5f;
    const float dCenter = (std::max)(0.0f, rOuter - (static_cast<float>(pipFromCirclePx) + rCap));
    const float rInner = (std::max)(0.0f, rSafe - rCap);
    const float chordHalfStraight = (rInner > dCenter)
        ? std::sqrt(rInner * rInner - dCenter * dCenter)
        : 0.0f;
    const int capsuleMaxLenPx = static_cast<int>(std::floor(2.0f * (rCap + chordHalfStraight)));
    const int hi = (std::max)(4, (std::min)(pipLenPx, (std::max)(4, safeCircle - 6)));
    const int lo = (std::min)(hi, (std::max)(4, safeThick * 2));
    return std::clamp(capsuleMaxLenPx, lo, hi);
}

// Detects degenerate or non-finite input geometry that cannot physically satisfy normal icon/chrome clearances.
inline bool is_impossible_chrome_geometry(
    const LayoutGeometryParams& l,
    uint32_t dpi,
    int crossPx,
    float iconPx,
    float maxTextCrossPx) noexcept {
    if (dpi == 0u || crossPx < 24) {
        return true;
    }
    if (!std::isfinite(l.outerMarginEdge) || l.outerMarginEdge < 0.0f ||
        !std::isfinite(l.capsuleCornerRadius) || l.capsuleCornerRadius < 0.0f ||
        !std::isfinite(iconPx) || !std::isfinite(maxTextCrossPx)) {
        return true;
    }
    const float s = static_cast<float>(dpi) / 96.0f;
    const int requestedBand = crossPx - 2 * static_cast<int>(std::floor(l.outerMarginEdge * s));
    if (requestedBand < 16) {
        return true;
    }
    if (iconPx > static_cast<float>(crossPx) || maxTextCrossPx > static_cast<float>(crossPx)) {
        return true;
    }
    return false;
}

// Safe bounds fallback when taskbar cross dimension, margins, or icon sizes produce impossible constraints.
inline void apply_impossible_geometry_fallback(
    ChromeFitPlan& p,
    int crossPx,
    float effIcon,
    float scale) noexcept {
    const float s = (std::isfinite(scale) && scale > 0.0f) ? scale : 1.0f;
    p.scale = s;
    p.crossPx = (std::max)(24, crossPx);
    p.marginPx = std::clamp(p.marginPx, 0, (std::max)(0, (p.crossPx - 16) / 2));
    p.bandPx = std::clamp(p.crossPx - 2 * p.marginPx, 16, p.crossPx);
    p.insetPx = std::clamp(p.insetPx, 1, (std::max)(1, (p.bandPx - 8) / 2));
    p.chromePx = (std::max)(8, p.bandPx - 2 * p.insetPx);
    p.sysChromePx = std::clamp(p.sysChromePx, p.chromePx, p.bandPx);
    if (((p.bandPx - p.sysChromePx) & 1) != 0 && p.sysChromePx - 1 >= p.chromePx) {
        --p.sysChromePx;
    }
    p.sysInsetPx = (std::max)(0, (p.bandPx - p.sysChromePx) / 2);
    p.chevronChromePx = compute_tray_chevron_dome_px(p.bandPx, p.chromePx, s);
    p.circlePx = p.bandPx;
    p.islandRadiusPx = std::clamp(p.islandRadiusPx, 0, p.bandPx / 2);
    p.pillRadiusPx = p.bandPx / 2;
    p.chromeRadiusPx = std::clamp(p.chromeRadiusPx, 0, p.chromePx / 2);
    p.trayMainInsetPx = (std::max)(1, p.trayMainInsetPx);
    p.pipThickPx = std::clamp(p.pipThickPx, 1, (std::max)(1, p.bandPx / 6));
    p.pipLenPx = std::clamp(p.pipLenPx, 4, (std::max)(4, p.chromePx));
    p.pipFromChromePx = std::clamp(p.pipFromChromePx, 1, (std::max)(1, p.bandPx / 4));
    p.pipFromCirclePx = std::clamp(p.pipFromCirclePx, 1, (std::max)(1, p.circlePx / 2 - p.pipThickPx));
    p.maxPipCircleMainPx = compute_circle_pip_max_len_px(
        p.circlePx, p.pipFromCirclePx, p.pipThickPx, p.pipLenPx, s);
    if (effIcon >= static_cast<float>(p.circlePx)) {
        p.pipFromCirclePx = 1;
        p.maxPipCircleMainPx = (std::min)(p.maxPipCircleMainPx, (std::max)(4, p.circlePx - 6));
    }
    p.usedImpossibleGeometryFallback = true;
}

// Shared pure integer-pixel geometry contract consumed identically by RgnCalculator and TAP XAML fitting.
inline ChromeFitPlan compute_chrome_fit(
    const LayoutGeometryParams& l,
    uint32_t dpi,
    int crossPx,
    float iconPx,
    float maxTextCrossPx) noexcept {
    ChromeFitPlan p{};
    const bool impossibleInput = is_impossible_chrome_geometry(l, dpi, crossPx, iconPx, maxTextCrossPx);

    p.scale = static_cast<float>(dpi > 0 ? dpi : 96u) / 96.0f;
    const float s = p.scale;
    crossPx = (std::max)(24, crossPx);
    p.crossPx = crossPx;

    const int natPad = static_cast<int>(std::lround(kNativeChromeInsetDips * s));
    p.nativeSlotPx = (std::max)(16, crossPx - 2 * natPad);

    const float safeIconIn = std::isfinite(iconPx) ? iconPx : 0.0f;
    const float effIcon = (safeIconIn > 1.0f) ? (std::min)(safeIconIn, static_cast<float>(crossPx)) : (24.0f * s);
    const float safeTextIn = (std::isfinite(maxTextCrossPx) && maxTextCrossPx > 1.0f)
        ? (std::min)(maxTextCrossPx, static_cast<float>(crossPx))
        : 0.0f;

    constexpr float kSqrt2 = 1.4142135623730951f;
    const float dNeedRaw = effIcon * kSqrt2 + 2.0f * kIconRingClearanceDips * s;
    const int dNeed = (std::min)(crossPx, detail::match_parity_ceil(crossPx, dNeedRaw));

    const float safeOuterMargin = (std::isfinite(l.outerMarginEdge) && l.outerMarginEdge > 0.0f) ? l.outerMarginEdge : 0.0f;
    int m = (std::max)(
        static_cast<int>(std::floor(safeOuterMargin * s)),
        (std::max)(0, (crossPx - p.nativeSlotPx) / 2));

    const auto mode = static_cast<LayoutMode>(l.mode);
    const bool usesCircleButtons =
        (mode == LayoutMode::IndividualElements) &&
        (l.startButton.shape == static_cast<uint32_t>(ElementShapeKind::Circle) ||
         l.appButtons.shape == static_cast<uint32_t>(ElementShapeKind::Circle));
    if (usesCircleButtons) {
        m = (std::min)(m, (std::max)(0, (crossPx - dNeed) / 2));
    }
    m = std::clamp(m, 0, (std::max)(0, (crossPx - 16) / 2));
    p.marginPx = m;

    p.bandPx = (std::max)(16, crossPx - 2 * m);
    p.insetPx = (std::min)((std::max)(2, static_cast<int>(std::lround(kChromeInsetDips * s))), (std::max)(1, (p.bandPx - 8) / 2));
    p.chromePx = (std::max)(8, p.bandPx - 2 * p.insetPx);

    const int minTextPad = static_cast<int>(std::lround(kTextChromeMinInsetDips * s));
    const int sysHi = (std::max)(p.chromePx, p.bandPx - 2 * minTextPad);
    const float rawTextNeed = (safeTextIn > 1.0f)
        ? (safeTextIn + 2.0f * kTextChromePadDips * s)
        : static_cast<float>(p.chromePx);
    const int sysNeed = detail::match_parity_ceil(p.bandPx, rawTextNeed);
    p.sysChromePx = detail::clamp_parity(p.bandPx, sysNeed, p.chromePx, sysHi);
    p.sysInsetPx = (std::max)(0, (p.bandPx - p.sysChromePx) / 2);
    p.chevronChromePx = compute_tray_chevron_dome_px(p.bandPx, p.chromePx, s);

    const float safeCapRadius = (std::isfinite(l.capsuleCornerRadius) && l.capsuleCornerRadius > 0.0f)
        ? l.capsuleCornerRadius
        : 0.0f;
    p.islandRadiusPx = std::clamp(
        static_cast<int>(std::lround(safeCapRadius * s)),
        0,
        p.bandPx / 2);
    p.pillRadiusPx = p.bandPx / 2;

    p.pipLenPx = (std::max)(4, static_cast<int>(std::lround(kPipMaxLenDips * s)));
    p.pipThickPx = (std::max)(1, static_cast<int>(std::lround(kPipThicknessDips * s)));

    const int straightBound = (std::max)(0, (p.chromePx - p.pipLenPx) / 2);
    const int concentricBound = (std::max)(0, p.islandRadiusPx - p.insetPx);
    p.chromeRadiusPx = std::clamp((std::min)(concentricBound, straightBound), 0, p.chromePx / 2);

    p.trayMainInsetPx = (std::max)(1, static_cast<int>(std::lround(kTrayMainInsetDips * s)));
    p.circlePx = p.bandPx;
    p.pipFromChromePx = (std::max)(1, static_cast<int>(std::lround(kPipChromeEdgeDips * s)));

    const float rOuter = static_cast<float>(p.circlePx) * 0.5f;
    const float rSafe = (std::max)(1.0f, rOuter - kPipCircleRimClearanceDips * s);
    const float halfL = static_cast<float>(p.pipLenPx) * 0.5f;
    int chordOffset = p.circlePx / 2;
    if (rSafe > halfL) {
        const float chordHalfX = std::sqrt((std::max)(0.0f, rSafe * rSafe - halfL * halfL));
        chordOffset = static_cast<int>(std::ceil(rOuter - chordHalfX));
    }
    const int maxBeforeIcon = (std::max)(
        1,
        static_cast<int>(std::floor((static_cast<float>(p.circlePx) - effIcon) * 0.5f - kPipIconClearanceDips * s)) - p.pipThickPx);
    p.pipFromCirclePx = std::clamp(
        (std::max)(1, (std::min)(chordOffset, maxBeforeIcon)),
        1,
        (std::max)(1, p.circlePx / 2 - p.pipThickPx));

    p.maxPipCircleMainPx = compute_circle_pip_max_len_px(
        p.circlePx, p.pipFromCirclePx, p.pipThickPx, p.pipLenPx, s);

    if (impossibleInput) {
        apply_impossible_geometry_fallback(p, crossPx, effIcon, s);
    }

    return p;
}

} // namespace roundly

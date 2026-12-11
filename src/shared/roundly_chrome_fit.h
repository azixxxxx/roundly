#pragma once

#include "roundly_types.h"
#include "roundly_visual_constants.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace roundly {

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
    int circlePx = 38;
    int islandRadiusPx = 16;
    int pillRadiusPx = 19;
    int chromeRadiusPx = 8;
    int trayMainInsetPx = 3;
    int pipLenPx = 16;
    int pipThickPx = 3;
    int pipFromChromePx = 1;
    int pipFromCirclePx = 4;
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

// Shared pure integer-pixel geometry contract consumed identically by RgnCalculator and TAP XAML fitting.
inline ChromeFitPlan compute_chrome_fit(
    const LayoutGeometryParams& l,
    uint32_t dpi,
    int crossPx,
    float iconPx,
    float maxTextCrossPx) noexcept {
    ChromeFitPlan p{};
    p.scale = static_cast<float>(dpi > 0 ? dpi : 96u) / 96.0f;
    const float s = p.scale;
    crossPx = std::max(24, crossPx);
    p.crossPx = crossPx;

    const int natPad = static_cast<int>(std::lround(kNativeChromeInsetDips * s));
    p.nativeSlotPx = std::max(16, crossPx - 2 * natPad);

    const float effIcon = (iconPx > 1.0f) ? iconPx : (24.0f * s);
    constexpr float kSqrt2 = 1.4142135623730951f;
    const float dNeedRaw = effIcon * kSqrt2 + 2.0f * kIconRingClearanceDips * s;
    const int dNeed = std::min(crossPx, detail::match_parity_ceil(crossPx, dNeedRaw));

    int m = std::max(
        static_cast<int>(std::floor(std::max(0.0f, l.outerMarginEdge) * s)),
        std::max(0, (crossPx - p.nativeSlotPx) / 2));

    const auto mode = static_cast<LayoutMode>(l.mode);
    const bool usesCircleButtons =
        (mode == LayoutMode::IndividualElements) &&
        (l.startButton.shape == static_cast<uint32_t>(ElementShapeKind::Circle) ||
         l.appButtons.shape == static_cast<uint32_t>(ElementShapeKind::Circle));
    if (usesCircleButtons) {
        m = std::min(m, std::max(0, (crossPx - dNeed) / 2));
    }
    m = std::clamp(m, 0, std::max(0, (crossPx - 16) / 2));
    p.marginPx = m;

    p.bandPx = std::max(16, crossPx - 2 * m);
    p.insetPx = std::max(2, static_cast<int>(std::lround(kChromeInsetDips * s)));
    p.chromePx = std::max(8, p.bandPx - 2 * p.insetPx);

    const int minTextPad = static_cast<int>(std::lround(kTextChromeMinInsetDips * s));
    const int sysHi = std::max(p.chromePx, p.bandPx - 2 * minTextPad);
    const float rawTextNeed = (maxTextCrossPx > 1.0f)
        ? (maxTextCrossPx + 2.0f * kTextChromePadDips * s)
        : static_cast<float>(p.chromePx);
    const int sysNeed = detail::match_parity_ceil(p.bandPx, rawTextNeed);
    p.sysChromePx = detail::clamp_parity(p.bandPx, sysNeed, p.chromePx, sysHi);
    p.sysInsetPx = std::max(0, (p.bandPx - p.sysChromePx) / 2);

    p.islandRadiusPx = std::clamp(
        static_cast<int>(std::lround(std::max(0.0f, l.capsuleCornerRadius) * s)),
        0,
        p.bandPx / 2);
    p.pillRadiusPx = p.bandPx / 2;

    p.pipLenPx = std::max(4, static_cast<int>(std::lround(kPipMaxLenDips * s)));
    p.pipThickPx = std::max(1, static_cast<int>(std::lround(kPipThicknessDips * s)));

    const int straightBound = std::max(0, (p.chromePx - p.pipLenPx) / 2);
    const int concentricBound = std::max(0, p.islandRadiusPx - p.insetPx);
    p.chromeRadiusPx = std::clamp(std::min(concentricBound, straightBound), 0, p.chromePx / 2);

    p.trayMainInsetPx = std::max(1, static_cast<int>(std::lround(kTrayMainInsetDips * s)));
    p.circlePx = p.bandPx;
    p.pipFromChromePx = std::max(1, static_cast<int>(std::lround(kPipChromeEdgeDips * s)));

    const float rOuter = static_cast<float>(p.circlePx) * 0.5f;
    const float rSafe = std::max(1.0f, rOuter - kPipCircleRimClearanceDips * s);
    const float halfL = static_cast<float>(p.pipLenPx) * 0.5f;
    int chordOffset = p.circlePx / 2;
    if (rSafe > halfL) {
        const float chordHalfX = std::sqrt(std::max(0.0f, rSafe * rSafe - halfL * halfL));
        chordOffset = static_cast<int>(std::ceil(rOuter - chordHalfX));
    }
    const int maxBeforeIcon = std::max(
        1,
        static_cast<int>(std::floor((static_cast<float>(p.circlePx) - effIcon) * 0.5f)) - p.pipThickPx);
    p.pipFromCirclePx = std::clamp(
        std::max(1, std::min(chordOffset, maxBeforeIcon)),
        1,
        std::max(1, p.circlePx / 2 - p.pipThickPx));

    return p;
}

} // namespace roundly

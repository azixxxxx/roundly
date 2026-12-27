#pragma once

#include "roundly_ipc.h"
#include "roundly_types.h"
#include "roundly_visual_constants.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace roundly {

inline constexpr float kPi    = 3.14159265358979323846f;
inline constexpr float kTwoPi = 6.28318530717958647692f;

struct SrgbColor {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
};

struct OklabColor {
    float L = 0.0f;
    float a = 0.0f;
    float b = 0.0f;
};

struct OklchColor {
    float L = 0.0f;
    float C = 0.0f;
    float h = 0.0f; // radians in [0, 2*pi)
};

struct BgraImageView {
    const uint8_t* pixels = nullptr;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t strideBytes = 0u;
};

struct WallpaperAnalysis {
    uint32_t monitorKey = 0u;
    uint32_t flags = 0u;
    uint64_t workerEpoch = 0u;
    uint64_t generation = 0u;
    WallpaperColorSource colorSource = WallpaperColorSource::Unavailable;
    TaskbarEdge edge = TaskbarEdge::Bottom;
    OklabColor dominantOklab{};
    float confidence = 0.0f;
    float stripLumaP10 = 0.0f;
    float stripLumaP50 = 0.0f;
    float stripLumaP90 = 0.0f;
    float startupGpuMs = 0.0f;
};

struct AppearanceContext {
    bool systemLight = false;
    bool adaptiveWallpaperColor = false;
    bool highContrast = false;
    bool transparencyEnabled = true;
    bool batterySaver = false;
    bool liveWallpaper = false;
    uint32_t configRevision = 0u;
    uint32_t activeState = 0u;
    uint32_t effectiveTier = 0u;
    uint32_t fallbackReason = 0u;
    bool customOverride = false;
    bool effectsDisabled = false;
    bool nativeMica = false;
    bool surfaceReady = false;
};

struct ResolvedMaterialAppearance {
    SrgbColor tint{};
    float tintOpacity = 0.0f;
    float luminosityOpacity = 0.0f;
    float noiseOpacity = 0.0f;
    SrgbColor stroke{};
    float strokeOpacity = 0.0f;
    float minBackgroundY = 0.0f;
    float maxBackgroundY = 1.0f;
    uint32_t flags = 0u;
};

// v1.2 glass-optics constants (C1-C4). Pure optics helpers live here so the shader math and
// contract tests share the same bounded ranges without changing any snapshot or ABI layout.
inline constexpr float kLiquidLineEnergyScale       = 0.68f;  // 32% reduction of constant hairline energy (target 25-40%)
inline constexpr float kLiquidSoftLightMinDip       = 2.0f;   // soft reflected light width range (DIP)
inline constexpr float kLiquidSoftLightMaxDip       = 4.0f;
inline constexpr float kLiquidInnerShadowMin        = 0.03f;  // opposite-edge inner shadow range (3-6%)
inline constexpr float kLiquidInnerShadowMax        = 0.06f;
inline constexpr float kLiquidDispersionMaxPx       = 0.45f;  // bevel-only dispersion cap (physical px, down from 0.55)
inline constexpr float kLiquidDomeAmplitudeBaseDip  = 0.60f;  // broad dome displacement base at Frost 0-35%
inline constexpr float kLiquidDomeProfileMax        = 1.5396f;
inline constexpr float kLiquidDomePressFlatten      = 0.55f;
inline constexpr float kLiquidMotionParallaxMinDip  = 0.4f;
inline constexpr float kLiquidMotionParallaxMaxDip  = 0.8f;

// GA-2B coupled droplet & Light Mode inner rim optical constants (shared with roundly_glass.hlsl).
inline constexpr float kDropletMinScale             = 0.88f;
inline constexpr float kLiquidLightRimInsetPx       = 1.15f;
inline constexpr float kLiquidDarkRimInsetPx        = 0.15f;
inline constexpr float kLiquidLightRimAmplitude     = 0.22f;
inline constexpr float kLiquidDarkRimAmplitude      = 0.34f;
inline constexpr float kLiquidLightRimFloorScale    = 0.72f;
inline constexpr float kLiquidCubicSminSupportScale = 1.50f;

// Split contrast ceiling (Dark Mode): text corridors stay at WCAG AA (>= 4.5:1 against white ink)
// while non-text icon zones are allowed a deeper, richer luminance band (WCAG 1.4.11 >= 3.0:1).
// Payload maxBackgroundY carries the text-safe ceiling (0.175); the T2 HLSL lifts non-text icon
// zones to 0.30 internally while holding text corridors strictly at <= 0.175.
inline constexpr float kDarkTextCorridorMaxBackgroundY = 0.175f;
inline constexpr float kDarkIconZoneMaxBackgroundY     = 0.30f;

// Internal appearance flag bits for C3 strip-luma adaptation (bits 11..13 are free in roundly_ipc.h).
inline constexpr uint32_t kAppearanceLumaAdapted = 1u << 11;
inline constexpr uint32_t kAppearanceLumaLightBg = 1u << 12;
inline constexpr uint32_t kAppearanceLumaDarkBg  = 1u << 13;

struct LiquidLumaAdaptation {
    bool valid = false;
    bool lightBackground = false;
    bool darkBackground = false;
    float reflectionGain = 1.0f;
    float shadowGain = 1.0f;
    float noiseOpacity = 0.0f;
};

struct LiquidMotionOptics {
    float hover = 0.0f;
    float press = 0.0f;
    float parallaxDip = 0.0f;
    float shaderGlintEnabled = 0.0f;
};

inline float srgb_to_linear(float c) noexcept {
    c = std::clamp(c, 0.0f, 1.0f);
    return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

inline float linear_to_srgb(float c) noexcept {
    c = std::clamp(c, 0.0f, 1.0f);
    return (c <= 0.0031308f) ? (c * 12.92f) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
}

inline float relative_luminance(SrgbColor c) noexcept {
    return 0.2126f * srgb_to_linear(c.r) +
           0.7152f * srgb_to_linear(c.g) +
           0.0722f * srgb_to_linear(c.b);
}

inline OklabColor srgb_to_oklab(SrgbColor c) noexcept {
    const float r = srgb_to_linear(c.r);
    const float g = srgb_to_linear(c.g);
    const float b = srgb_to_linear(c.b);

    const float l = 0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b;
    const float m = 0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b;
    const float s = 0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b;

    const float l_ = std::cbrt((std::max)(0.0f, l));
    const float m_ = std::cbrt((std::max)(0.0f, m));
    const float s_ = std::cbrt((std::max)(0.0f, s));

    return {
        0.2104542553f * l_ + 0.7936177850f * m_ - 0.0040720468f * s_,
        1.9779984951f * l_ - 2.4285922050f * m_ + 0.4505937099f * s_,
        0.0259040371f * l_ + 0.7827717662f * m_ - 0.8086757660f * s_
    };
}

namespace appearance_detail {

struct LinearRgb {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
};

inline LinearRgb oklab_to_linear_rgb(OklabColor lab) noexcept {
    const float l_ = lab.L + 0.3963377774f * lab.a + 0.2158037573f * lab.b;
    const float m_ = lab.L - 0.1055613458f * lab.a - 0.0638541728f * lab.b;
    const float s_ = lab.L - 0.0894841775f * lab.a - 1.2914855480f * lab.b;

    const float l = l_ * l_ * l_;
    const float m = m_ * m_ * m_;
    const float s = s_ * s_ * s_;

    return {
        +4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s,
        -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s,
        -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s
    };
}

inline bool linear_in_gamut(LinearRgb rgb) noexcept {
    constexpr float kEps = 1e-4f;
    return rgb.r >= -kEps && rgb.r <= 1.0f + kEps &&
           rgb.g >= -kEps && rgb.g <= 1.0f + kEps &&
           rgb.b >= -kEps && rgb.b <= 1.0f + kEps;
}

inline float normalize_angle(float rad) noexcept {
    if (!std::isfinite(rad)) {
        return 0.0f;
    }
    float h = std::fmod(rad, kTwoPi);
    if (h < 0.0f) {
        h += kTwoPi;
    }
    if (h >= kTwoPi) {
        h = 0.0f;
    }
    return h;
}

inline const std::array<float, 256>& srgb_byte_to_linear_lut() noexcept {
    static const std::array<float, 256> kLut = []() {
        std::array<float, 256> t{};
        for (size_t i = 0; i < 256; ++i) {
            t[i] = srgb_to_linear(static_cast<float>(i) / 255.0f);
        }
        return t;
    }();
    return kLut;
}

inline bool is_valid_image_view(const BgraImageView& v) noexcept {
    if (!v.pixels || v.width == 0u || v.height == 0u) {
        return false;
    }
    // Compute minimum stride and full byte size in 64 bits before any row walk.
    const uint64_t minStride64 = static_cast<uint64_t>(v.width) * 4ull;
    if (minStride64 > 0xFFFFFFFFull) {
        return false;
    }
    const uint64_t stride64 = (v.strideBytes == 0u) ? minStride64 : static_cast<uint64_t>(v.strideBytes);
    if (stride64 < minStride64 || stride64 > 0xFFFFFFFFull) {
        return false;
    }
    const uint64_t totalBytes = stride64 * static_cast<uint64_t>(v.height);
    if (totalBytes / stride64 != static_cast<uint64_t>(v.height)) {
        return false;
    }
    if (totalBytes > static_cast<uint64_t>(static_cast<size_t>(-1)) - 4ull) {
        return false;
    }
    return true;
}

inline uint32_t effective_stride(const BgraImageView& v) noexcept {
    if (v.strideBytes != 0u) {
        return v.strideBytes;
    }
    const uint64_t minStride = static_cast<uint64_t>(v.width) * 4ull;
    return (minStride <= 0xFFFFFFFFull) ? static_cast<uint32_t>(minStride) : 0u;
}

inline uint32_t pick_sample_step(uint32_t w, uint32_t h) noexcept {
    const uint64_t pixels = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
    if (pixels <= 65536ull) {
        return 1u;
    }
    const double ratio = static_cast<double>(pixels) / 65536.0;
    const uint32_t s = static_cast<uint32_t>(std::floor(std::sqrt(ratio)));
    return std::clamp(s, 1u, 4u);
}

struct HistAccum {
    static constexpr size_t kHueSectors = 24u;
    static constexpr size_t kLBands     = 3u;
    static constexpr size_t kCBands     = 2u;
    static constexpr size_t kBuckets    = kHueSectors * kLBands * kCBands;

    std::array<double, kBuckets> w{};
    std::array<double, kBuckets> sumL{};
    std::array<double, kBuckets> sumA{};
    std::array<double, kBuckets> sumB{};
    double totalWeight = 0.0;
    double meanL = 0.0;
    uint64_t totalSamples = 0u;
    uint64_t chromaSamples = 0u;
    double paleWeight = 0.0;
    double paleSumL = 0.0;
    double paleSumA = 0.0;
    double paleSumB = 0.0;
    double paleUnitX = 0.0;
    double paleUnitY = 0.0;
    uint64_t paleSamples = 0u;
};

inline void accumulate_view(const BgraImageView& view, HistAccum& acc) noexcept {
    if (!is_valid_image_view(view)) {
        return;
    }
    const uint32_t stride = effective_stride(view);
    const uint32_t step = pick_sample_step(view.width, view.height);
    const auto& lut = srgb_byte_to_linear_lut();

    double sumMeanL = 0.0;
    for (uint32_t y = 0u; y < view.height; y += step) {
        const uint8_t* row = view.pixels + static_cast<size_t>(y) * stride;
        for (uint32_t x = 0u; x < view.width; x += step) {
            const uint8_t* px = row + static_cast<size_t>(x) * 4u;
            const float bLin = lut[px[0]];
            const float gLin = lut[px[1]];
            const float rLin = lut[px[2]];

            const float l = 0.4122214708f * rLin + 0.5363325363f * gLin + 0.0514459929f * bLin;
            const float m = 0.2119034982f * rLin + 0.6806995451f * gLin + 0.1073969566f * bLin;
            const float s = 0.0883024619f * rLin + 0.2817188376f * gLin + 0.6299787005f * bLin;

            const float l_ = std::cbrt((std::max)(0.0f, l));
            const float m_ = std::cbrt((std::max)(0.0f, m));
            const float s_ = std::cbrt((std::max)(0.0f, s));

            const float L = 0.2104542553f * l_ + 0.7936177850f * m_ - 0.0040720468f * s_;
            const float a = 1.9779984951f * l_ - 2.4285922050f * m_ + 0.4505937099f * s_;
            const float b = 0.0259040371f * l_ + 0.7827717662f * m_ - 0.8086757660f * s_;

            ++acc.totalSamples;
            sumMeanL += static_cast<double>(L);

            const float C = std::hypot(a, b);
            if (C >= 0.010f && C < 0.018f && L >= 0.75f && L <= 0.985f) {
                ++acc.paleSamples;
                const double pWt = static_cast<double>(C);
                acc.paleWeight += pWt;
                acc.paleSumL += pWt * static_cast<double>(L);
                acc.paleSumA += pWt * static_cast<double>(a);
                acc.paleSumB += pWt * static_cast<double>(b);
                acc.paleUnitX += pWt * static_cast<double>(a / C);
                acc.paleUnitY += pWt * static_cast<double>(b / C);
                continue;
            }
            if (C < 0.018f || L < 0.08f || L > 0.97f) {
                continue;
            }

            ++acc.chromaSamples;
            float rolloff = 1.0f;
            if (L < 0.20f) {
                rolloff = 0.35f + 0.65f * ((L - 0.08f) / 0.12f);
            } else if (L > 0.85f) {
                rolloff = 0.35f + 0.65f * ((0.97f - L) / 0.12f);
            }
            const double wt = static_cast<double>((std::min)(C, 0.12f) * std::clamp(rolloff, 0.2f, 1.0f));

            float h = std::atan2(b, a);
            if (h < 0.0f) {
                h += kTwoPi;
            }
            const size_t sector = (std::min)(
                HistAccum::kHueSectors - 1u,
                static_cast<size_t>(std::floor((h / kTwoPi) * static_cast<float>(HistAccum::kHueSectors))));
            const size_t lBand = (L < 0.38f) ? 0u : ((L < 0.70f) ? 1u : 2u);
            const size_t cBand = (C < 0.075f) ? 0u : 1u;
            const size_t idx = (sector * HistAccum::kLBands + lBand) * HistAccum::kCBands + cBand;

            acc.w[idx] += wt;
            acc.sumL[idx] += wt * static_cast<double>(L);
            acc.sumA[idx] += wt * static_cast<double>(a);
            acc.sumB[idx] += wt * static_cast<double>(b);
            acc.totalWeight += wt;
        }
    }
    if (acc.totalSamples > 0u) {
        acc.meanL = sumMeanL / static_cast<double>(acc.totalSamples);
    }
}

inline constexpr float lerpf(float a, float b, float t) noexcept {
    return a + (b - a) * t;
}

inline float smoothstep01(float e0, float e1, float x) noexcept {
    if (!std::isfinite(x)) {
        return 0.0f;
    }
    if (e1 <= e0) {
        return (x >= e1) ? 1.0f : 0.0f;
    }
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline float finite_clamp01(float v, float fallback = 0.0f) noexcept {
    return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : fallback;
}

inline float finite_or(float v, float fallback) noexcept {
    return std::isfinite(v) ? v : fallback;
}

} // namespace appearance_detail

inline SrgbColor oklab_to_srgb(OklabColor lab) noexcept {
    const appearance_detail::LinearRgb lin = appearance_detail::oklab_to_linear_rgb(lab);
    return {
        linear_to_srgb(lin.r),
        linear_to_srgb(lin.g),
        linear_to_srgb(lin.b)
    };
}

inline OklchColor oklab_to_oklch(OklabColor lab) noexcept {
    const float C = std::hypot(lab.a, lab.b);
    const float h = (C > 1e-6f) ? appearance_detail::normalize_angle(std::atan2(lab.b, lab.a)) : 0.0f;
    return { lab.L, C, h };
}

inline OklabColor oklch_to_oklab(OklchColor lch) noexcept {
    const float h = appearance_detail::normalize_angle(lch.h);
    return { lch.L, lch.C * std::cos(h), lch.C * std::sin(h) };
}

inline SrgbColor gamut_map_oklch(OklchColor lch) noexcept {
    OklchColor clamped{
        std::clamp(lch.L, 0.0f, 1.0f),
        (std::max)(0.0f, lch.C),
        appearance_detail::normalize_angle(lch.h)
    };
    const OklabColor fullLab = oklch_to_oklab(clamped);
    if (appearance_detail::linear_in_gamut(appearance_detail::oklab_to_linear_rgb(fullLab))) {
        return oklab_to_srgb(fullLab);
    }
    float lo = 0.0f;
    float hi = clamped.C;
    for (int iter = 0; iter < 8; ++iter) {
        const float mid = 0.5f * (lo + hi);
        const OklabColor probe = oklch_to_oklab({ clamped.L, mid, clamped.h });
        if (appearance_detail::linear_in_gamut(appearance_detail::oklab_to_linear_rgb(probe))) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return oklab_to_srgb(oklch_to_oklab({ clamped.L, lo, clamped.h }));
}

inline WallpaperAnalysis analyze_wallpaper(
    BgraImageView monitor,
    BgraImageView taskbarStrip) noexcept {
    WallpaperAnalysis out{};
    if (!appearance_detail::is_valid_image_view(monitor)) {
        return out;
    }

    out.flags = kAnalysisValid;
    out.colorSource = WallpaperColorSource::StaticWallpaper;

    appearance_detail::HistAccum monAcc{};
    appearance_detail::accumulate_view(monitor, monAcc);

    const bool hasStrip = appearance_detail::is_valid_image_view(taskbarStrip);
    appearance_detail::HistAccum stripAcc{};
    if (hasStrip) {
        appearance_detail::accumulate_view(taskbarStrip, stripAcc);

        std::array<uint64_t, 256> lumaHist{};
        const uint32_t stride = appearance_detail::effective_stride(taskbarStrip);
        const auto& lut = appearance_detail::srgb_byte_to_linear_lut();
        uint64_t totalStripPx = 0u;
        for (uint32_t y = 0u; y < taskbarStrip.height; ++y) {
            const uint8_t* row = taskbarStrip.pixels + static_cast<size_t>(y) * stride;
            for (uint32_t x = 0u; x < taskbarStrip.width; ++x) {
                const uint8_t* px = row + static_cast<size_t>(x) * 4u;
                const float yLin = 0.2126f * lut[px[2]] + 0.7152f * lut[px[1]] + 0.0722f * lut[px[0]];
                const size_t bin = static_cast<size_t>(std::clamp(static_cast<int>(std::lround(yLin * 255.0f)), 0, 255));
                ++lumaHist[bin];
                ++totalStripPx;
            }
        }

        if (totalStripPx > 0u) {
            auto percentile = [&](double q) -> float {
                const double target = q * static_cast<double>(totalStripPx);
                uint64_t cum = 0u;
                for (size_t b = 0; b < 256u; ++b) {
                    cum += lumaHist[b];
                    if (static_cast<double>(cum) >= target) {
                        return static_cast<float>(b) / 255.0f;
                    }
                }
                return 1.0f;
            };
            out.stripLumaP10 = percentile(0.10);
            out.stripLumaP50 = percentile(0.50);
            out.stripLumaP90 = percentile(0.90);
            out.flags |= kAnalysisHasStrip | kAnalysisHasLuma;
        }
    }

    const bool hasMonChroma = monAcc.totalWeight > 1e-9;
    const bool hasStripChroma = hasStrip && (stripAcc.totalWeight > 1e-9);
    const double monRatio = (monAcc.totalSamples > 0u)
        ? (static_cast<double>(monAcc.chromaSamples) / static_cast<double>(monAcc.totalSamples))
        : 0.0;
    const double stripRatio = (hasStrip && stripAcc.totalSamples > 0u)
        ? (static_cast<double>(stripAcc.chromaSamples) / static_cast<double>(stripAcc.totalSamples))
        : monRatio;
    const double combinedRatio = hasStrip ? (0.65 * monRatio + 0.35 * stripRatio) : monRatio;

    if (combinedRatio < 0.05 || (!hasMonChroma && !hasStripChroma)) {
        const double paleMonRatio = (monAcc.totalSamples > 0u)
            ? (static_cast<double>(monAcc.paleSamples) / static_cast<double>(monAcc.totalSamples))
            : 0.0;
        const double paleStripRatio = (hasStrip && stripAcc.totalSamples > 0u)
            ? (static_cast<double>(stripAcc.paleSamples) / static_cast<double>(stripAcc.totalSamples))
            : paleMonRatio;
        const double combinedPaleRatio = hasStrip ? (0.65 * paleMonRatio + 0.35 * paleStripRatio) : paleMonRatio;
        const bool hasMonPale = monAcc.paleWeight > 1e-9;
        const bool hasStripPale = hasStrip && (stripAcc.paleWeight > 1e-9);
        if (combinedPaleRatio >= 0.15 && (hasMonPale || hasStripPale)) {
            const double pWMon = hasStripPale ? (hasMonPale ? 0.65 : 0.0) : (hasMonPale ? 1.0 : 0.0);
            const double pWStrip = hasStripPale ? (hasMonPale ? 0.35 : 1.0) : 0.0;
            const double monNorm = hasMonPale ? (pWMon / monAcc.paleWeight) : 0.0;
            const double stripNorm = hasStripPale ? (pWStrip / stripAcc.paleWeight) : 0.0;
            const double totalW = (hasMonPale ? pWMon : 0.0) + (hasStripPale ? pWStrip : 0.0);
            const double sumL = (hasMonPale ? monAcc.paleSumL * monNorm : 0.0)
                              + (hasStripPale ? stripAcc.paleSumL * stripNorm : 0.0);
            const double sumA = (hasMonPale ? monAcc.paleSumA * monNorm : 0.0)
                              + (hasStripPale ? stripAcc.paleSumA * stripNorm : 0.0);
            const double sumB = (hasMonPale ? monAcc.paleSumB * monNorm : 0.0)
                              + (hasStripPale ? stripAcc.paleSumB * stripNorm : 0.0);
            const double ux = (hasMonPale ? monAcc.paleUnitX * monNorm : 0.0)
                            + (hasStripPale ? stripAcc.paleUnitX * stripNorm : 0.0);
            const double uy = (hasMonPale ? monAcc.paleUnitY * monNorm : 0.0)
                            + (hasStripPale ? stripAcc.paleUnitY * stripNorm : 0.0);
            const double coherence = (totalW > 1e-9) ? (std::hypot(ux, uy) / totalW) : 0.0;
            if (coherence >= 0.75) {
                out.dominantOklab = {
                    static_cast<float>(sumL / totalW),
                    static_cast<float>(sumA / totalW),
                    static_cast<float>(sumB / totalW)
                };
                const double ratioScore = (std::min)(1.0, combinedPaleRatio / 0.50);
                out.confidence = static_cast<float>(std::clamp(0.45 * ratioScore + 0.55 * coherence, 0.0, 1.0));
                out.flags |= kAnalysisHasHue;
                return out;
            }
        }
        out.dominantOklab = { static_cast<float>(monAcc.meanL), 0.0f, 0.0f };
        out.confidence = 0.0f;
        out.flags &= ~kAnalysisHasHue;
        return out;
    }

    const double wMon = hasStripChroma ? (hasMonChroma ? 0.65 : 0.0) : (hasMonChroma ? 1.0 : 0.0);
    const double wStrip = hasStripChroma ? (hasMonChroma ? 0.35 : 1.0) : 0.0;

    std::array<double, appearance_detail::HistAccum::kBuckets> combW{};
    std::array<double, appearance_detail::HistAccum::kBuckets> combL{};
    std::array<double, appearance_detail::HistAccum::kBuckets> combA{};
    std::array<double, appearance_detail::HistAccum::kBuckets> combB{};
    double totalCombW = 0.0;
    size_t bestBucket = 0u;
    double bestBucketW = -1.0;

    for (size_t i = 0; i < appearance_detail::HistAccum::kBuckets; ++i) {
        double cw = 0.0;
        double cl = 0.0;
        double ca = 0.0;
        double cb = 0.0;
        if (wMon > 0.0 && monAcc.w[i] > 0.0) {
            const double norm = wMon / monAcc.totalWeight;
            const double contrib = monAcc.w[i] * norm;
            cw += contrib;
            cl += monAcc.sumL[i] * norm;
            ca += monAcc.sumA[i] * norm;
            cb += monAcc.sumB[i] * norm;
        }
        if (wStrip > 0.0 && stripAcc.w[i] > 0.0) {
            const double norm = wStrip / stripAcc.totalWeight;
            const double contrib = stripAcc.w[i] * norm;
            cw += contrib;
            cl += stripAcc.sumL[i] * norm;
            ca += stripAcc.sumA[i] * norm;
            cb += stripAcc.sumB[i] * norm;
        }
        combW[i] = cw;
        combL[i] = cl;
        combA[i] = ca;
        combB[i] = cb;
        totalCombW += cw;
        if (cw > bestBucketW) {
            bestBucketW = cw;
            bestBucket = i;
        }
    }

    if (totalCombW <= 1e-9 || bestBucketW <= 1e-9) {
        out.dominantOklab = { static_cast<float>(monAcc.meanL), 0.0f, 0.0f };
        out.confidence = 0.0f;
        out.flags &= ~kAnalysisHasHue;
        return out;
    }

    const size_t strideSector = appearance_detail::HistAccum::kLBands * appearance_detail::HistAccum::kCBands;
    const size_t winSector = bestBucket / strideSector;
    const size_t prevSector = (winSector + appearance_detail::HistAccum::kHueSectors - 1u) % appearance_detail::HistAccum::kHueSectors;
    const size_t nextSector = (winSector + 1u) % appearance_detail::HistAccum::kHueSectors;

    double clusterW = 0.0;
    double clusterL = 0.0;
    double clusterA = 0.0;
    double clusterB = 0.0;
    for (size_t sec : { prevSector, winSector, nextSector }) {
        for (size_t sub = 0u; sub < strideSector; ++sub) {
            const size_t idx = sec * strideSector + sub;
            clusterW += combW[idx];
            clusterL += combL[idx];
            clusterA += combA[idx];
            clusterB += combB[idx];
        }
    }

    if (clusterW <= 1e-9) {
        out.dominantOklab = { static_cast<float>(monAcc.meanL), 0.0f, 0.0f };
        out.confidence = 0.0f;
        out.flags &= ~kAnalysisHasHue;
        return out;
    }

    out.dominantOklab = {
        static_cast<float>(clusterL / clusterW),
        static_cast<float>(clusterA / clusterW),
        static_cast<float>(clusterB / clusterW)
    };
    const double clusterShare = clusterW / totalCombW;
    const double ratioScore = (std::min)(1.0, combinedRatio / 0.35);
    out.confidence = static_cast<float>(std::clamp(0.45 * ratioScore + 0.55 * clusterShare, 0.0, 1.0));
    out.flags |= kAnalysisHasHue;
    return out;
}

inline WallpaperAnalysis analysis_from_payload(const RoundlyWallpaperAnalysisPayload& p) noexcept {
    WallpaperAnalysis a{};
    a.monitorKey = p.monitorKey;
    a.flags = p.flags;
    a.workerEpoch = p.workerEpoch;
    a.generation = p.generation;
    a.colorSource = (p.colorSource <= static_cast<uint32_t>(WallpaperColorSource::NeutralFallback))
        ? static_cast<WallpaperColorSource>(p.colorSource)
        : WallpaperColorSource::Unavailable;
    a.edge = (p.edge <= static_cast<uint32_t>(TaskbarEdge::Bottom))
        ? static_cast<TaskbarEdge>(p.edge)
        : TaskbarEdge::Bottom;
    a.dominantOklab = { p.dominantL, p.dominantA, p.dominantB };
    a.confidence = p.confidence;
    a.stripLumaP10 = p.stripLumaP10;
    a.stripLumaP50 = p.stripLumaP50;
    a.stripLumaP90 = p.stripLumaP90;
    a.startupGpuMs = p.startupGpuMs;
    return a;
}

inline RoundlyWallpaperAnalysisPayload analysis_to_payload(const WallpaperAnalysis& a) noexcept {
    RoundlyWallpaperAnalysisPayload p{};
    p.version = kAppearancePayloadVersion;
    p.sizeBytes = sizeof(RoundlyWallpaperAnalysisPayload);
    p.monitorKey = a.monitorKey;
    p.flags = a.flags;
    p.workerEpoch = a.workerEpoch;
    p.generation = a.generation;
    p.colorSource = static_cast<uint32_t>(a.colorSource);
    p.edge = static_cast<uint32_t>(a.edge);
    p.dominantL = a.dominantOklab.L;
    p.dominantA = a.dominantOklab.a;
    p.dominantB = a.dominantOklab.b;
    p.confidence = a.confidence;
    p.stripLumaP10 = a.stripLumaP10;
    p.stripLumaP50 = a.stripLumaP50;
    p.stripLumaP90 = a.stripLumaP90;
    p.startupGpuMs = a.startupGpuMs;
    return p;
}

inline ResolvedMaterialAppearance appearance_from_payload(const RoundlyMonitorAppearancePayload& p) noexcept {
    ResolvedMaterialAppearance r{};
    r.tint = { p.tintR, p.tintG, p.tintB };
    r.tintOpacity = p.tintOpacity;
    r.luminosityOpacity = p.luminosityOpacity;
    r.noiseOpacity = p.noiseOpacity;
    r.stroke = { p.strokeR, p.strokeG, p.strokeB };
    r.strokeOpacity = p.strokeOpacity;
    r.minBackgroundY = p.minBackgroundY;
    r.maxBackgroundY = p.maxBackgroundY;
    r.flags = p.flags;
    return r;
}

// Smooth appearance transition helper: sRGB tint/stroke interpolate in linear RGB, scalar optics
// interpolate linearly. Flags switch to the target only at t >= 1 so shader paths never flip mid-blend.
inline SrgbColor lerp_srgb_linear(SrgbColor from, SrgbColor to, float t) noexcept {
    const float k = std::isfinite(t) ? std::clamp(t, 0.0f, 1.0f) : 1.0f;
    if (k <= 0.0f) return from;
    if (k >= 1.0f) return to;
    return {
        linear_to_srgb(srgb_to_linear(from.r) + (srgb_to_linear(to.r) - srgb_to_linear(from.r)) * k),
        linear_to_srgb(srgb_to_linear(from.g) + (srgb_to_linear(to.g) - srgb_to_linear(from.g)) * k),
        linear_to_srgb(srgb_to_linear(from.b) + (srgb_to_linear(to.b) - srgb_to_linear(from.b)) * k)
    };
}

inline bool same_resolved_appearance(
    const ResolvedMaterialAppearance& a,
    const ResolvedMaterialAppearance& b) noexcept {
    return a.tint.r == b.tint.r && a.tint.g == b.tint.g && a.tint.b == b.tint.b &&
           a.tintOpacity == b.tintOpacity &&
           a.luminosityOpacity == b.luminosityOpacity &&
           a.noiseOpacity == b.noiseOpacity &&
           a.stroke.r == b.stroke.r && a.stroke.g == b.stroke.g && a.stroke.b == b.stroke.b &&
           a.strokeOpacity == b.strokeOpacity &&
           a.minBackgroundY == b.minBackgroundY &&
           a.maxBackgroundY == b.maxBackgroundY &&
           a.flags == b.flags;
}

inline ResolvedMaterialAppearance lerp_resolved_appearance_linear(
    const ResolvedMaterialAppearance& from,
    const ResolvedMaterialAppearance& to,
    float t) noexcept {
    const float k = std::isfinite(t) ? std::clamp(t, 0.0f, 1.0f) : 1.0f;
    if (k <= 0.0f) return from;
    if (k >= 1.0f) return to;
    ResolvedMaterialAppearance out{};
    out.tint = lerp_srgb_linear(from.tint, to.tint, k);
    out.stroke = lerp_srgb_linear(from.stroke, to.stroke, k);
    out.tintOpacity = from.tintOpacity + (to.tintOpacity - from.tintOpacity) * k;
    out.luminosityOpacity = from.luminosityOpacity + (to.luminosityOpacity - from.luminosityOpacity) * k;
    out.noiseOpacity = from.noiseOpacity + (to.noiseOpacity - from.noiseOpacity) * k;
    out.strokeOpacity = from.strokeOpacity + (to.strokeOpacity - from.strokeOpacity) * k;
    out.minBackgroundY = from.minBackgroundY + (to.minBackgroundY - from.minBackgroundY) * k;
    out.maxBackgroundY = from.maxBackgroundY + (to.maxBackgroundY - from.maxBackgroundY) * k;
    out.flags = (k >= 1.0f) ? to.flags : from.flags;
    return out;
}

inline LiquidLumaAdaptation compute_liquid_luma_adaptation(const WallpaperAnalysis& analysis) noexcept {
    LiquidLumaAdaptation out{};
    if ((analysis.flags & kAnalysisHasLuma) == 0u) {
        return out;
    }
    const float p10 = appearance_detail::finite_clamp01(analysis.stripLumaP10);
    const float p50 = appearance_detail::finite_clamp01(analysis.stripLumaP50);
    const float p90 = appearance_detail::finite_clamp01(analysis.stripLumaP90);
    const float lo = (std::min)(p10, (std::min)(p50, p90));
    const float hi = (std::max)(p10, (std::max)(p50, p90));
    const float spread = hi - lo;
    const float brightnessT = appearance_detail::smoothstep01(0.15f, 0.75f, p50);
    const float contrastT = appearance_detail::smoothstep01(0.05f, 0.50f, spread);

    out.valid = true;
    out.lightBackground = (p50 >= 0.55f);
    out.darkBackground = (p50 <= 0.15f);
    out.reflectionGain = appearance_detail::lerpf(1.15f, 0.62f, brightnessT) * (1.0f - 0.10f * contrastT);
    out.shadowGain = appearance_detail::lerpf(0.75f, 1.35f, brightnessT);
    // Static screen-space dither only on mid-tone gradients where banding can appear: +/-0.5 sRGB level max.
    out.noiseOpacity = (spread > 0.04f && spread < 0.85f && p50 > 0.03f && p50 < 0.97f)
        ? (1.0f / 255.0f)
        : 0.0f;
    return out;
}

inline ResolvedMaterialAppearance resolve_material_appearance(
    const GlassMaterialParams& material,
    const WallpaperAnalysis& analysis,
    const AppearanceContext& context) noexcept {
    ResolvedMaterialAppearance res{};
    // Light floor 0.238 guarantees >= 4.5:1 against dark ink (#1A1A1A) and 5.76:1 against #000000.
    // Dark payload ceiling stays at the text-safe 0.175 so T1 composition_tree never violates
    // WCAG AA; the T2 HLSL lifts only non-text icon zones to 0.30 (WCAG 1.4.11 >= 3.0:1).
    res.minBackgroundY = context.systemLight ? 0.238f : 0.0f;
    res.maxBackgroundY = !context.systemLight ? kDarkTextCorridorMaxBackgroundY : 1.0f;

    uint32_t flags = 0u;
    if (context.adaptiveWallpaperColor) flags |= kAppearanceAdaptive;
    if (context.systemLight)            flags |= kAppearanceLight;
    if (context.batterySaver)           flags |= kAppearanceSaver;
    if (context.nativeMica)             flags |= kAppearanceNativeMica;
    if (context.surfaceReady)           flags |= kAppearanceSurfaceReady;
    if (context.customOverride)         flags |= kAppearanceCustom;

    if (context.effectsDisabled) {
        res.flags = flags | kAppearanceDisabled;
        return res;
    }

    if (context.highContrast) {
        res.tint = context.systemLight ? SrgbColor{ 1.0f, 1.0f, 1.0f } : SrgbColor{ 0.0f, 0.0f, 0.0f };
        res.tintOpacity = 1.0f;
        res.luminosityOpacity = 1.0f;
        res.noiseOpacity = 0.0f;
        res.stroke = context.systemLight ? SrgbColor{ 0.0f, 0.0f, 0.0f } : SrgbColor{ 1.0f, 1.0f, 1.0f };
        res.strokeOpacity = 1.0f;
        res.flags = flags | kAppearanceHighContrast;
        return res;
    }

    const MaterialKind kind = static_cast<MaterialKind>(material.material);
    if (kind == MaterialKind::Clear) {
        res.tint = (material.tintOpacity > 0.001f)
            ? SrgbColor{ material.tintR, material.tintG, material.tintB }
            : SrgbColor{ 0.0f, 0.0f, 0.0f };
        res.tintOpacity = (material.tintOpacity > 0.001f) ? std::clamp(material.tintOpacity, 0.0f, 1.0f) : 0.0f;
        res.luminosityOpacity = 0.0f;
        res.noiseOpacity = 0.0f;
        res.stroke = { 0.0f, 0.0f, 0.0f };
        res.strokeOpacity = 0.0f;
        res.flags = flags;
        return res;
    }

    struct Recipe {
        SrgbColor baseTint{};
        float tintOpacity = 0.0f;
        float luminosityOpacity = 0.0f;
        float noiseOpacity = 0.0f;
        float cMax = 0.0f;
        float targetL = 0.5f;
        SrgbColor stroke{};
        float strokeOpacity = 0.0f;
        bool supportsAdaptive = true;
    };

    Recipe r{};
    const bool isLight = context.systemLight;
    switch (kind) {
        case MaterialKind::MicaEmulated:
            r.baseTint = isLight ? SrgbColor{ 0xED / 255.0f, 0xF0 / 255.0f, 0xF5 / 255.0f }
                                 : SrgbColor{ 0x2B / 255.0f, 0x30 / 255.0f, 0x3A / 255.0f };
            r.tintOpacity = isLight ? 0.48f : 0.56f;
            r.luminosityOpacity = isLight ? 0.80f : 0.72f;
            r.noiseOpacity = 0.0f;
            r.cMax = isLight ? 0.036f : 0.048f;
            r.targetL = isLight ? 0.93f : 0.34f;
            r.stroke = isLight ? SrgbColor{ 0.0f, 0.0f, 0.0f } : SrgbColor{ 1.0f, 1.0f, 1.0f };
            r.strokeOpacity = isLight ? 0.08f : 0.12f;
            break;

        case MaterialKind::MicaAltEmulated:
            r.baseTint = isLight ? SrgbColor{ 0xD8 / 255.0f, 0xDF / 255.0f, 0xE8 / 255.0f }
                                 : SrgbColor{ 0x1B / 255.0f, 0x20 / 255.0f, 0x28 / 255.0f };
            r.tintOpacity = isLight ? 0.36f : 0.44f;
            r.luminosityOpacity = isLight ? 0.74f : 0.68f;
            r.noiseOpacity = 0.0f;
            r.cMax = isLight ? 0.044f : 0.056f;
            r.targetL = isLight ? 0.86f : 0.26f;
            r.stroke = isLight ? SrgbColor{ 0.0f, 0.0f, 0.0f } : SrgbColor{ 1.0f, 1.0f, 1.0f };
            r.strokeOpacity = isLight ? 0.09f : 0.13f;
            break;

        case MaterialKind::Acrylic:
        case MaterialKind::Aero7:
            r.baseTint = isLight ? SrgbColor{ 0xF4 / 255.0f, 0xF7 / 255.0f, 0xFB / 255.0f }
                                 : SrgbColor{ 0x2A / 255.0f, 0x31 / 255.0f, 0x3C / 255.0f };
            r.tintOpacity = isLight ? 0.24f : 0.22f;
            r.luminosityOpacity = 0.74f;
            r.noiseOpacity = isLight ? 0.020f : 0.022f;
            r.cMax = isLight ? 0.032f : 0.044f;
            r.targetL = isLight ? 0.94f : 0.31f;
            r.stroke = isLight ? SrgbColor{ 0.0f, 0.0f, 0.0f } : SrgbColor{ 1.0f, 1.0f, 1.0f };
            r.strokeOpacity = isLight ? 0.12f : 0.16f;
            break;

        case MaterialKind::WindowsBlur:
            r.baseTint = isLight ? SrgbColor{ 0xF5 / 255.0f, 0xF8 / 255.0f, 0xFC / 255.0f }
                                 : SrgbColor{ 0x1E / 255.0f, 0x26 / 255.0f, 0x32 / 255.0f };
            r.tintOpacity = 0.14f;
            r.luminosityOpacity = 0.0f;
            r.noiseOpacity = 0.0f;
            r.cMax = isLight ? 0.028f : 0.036f;
            r.targetL = isLight ? 0.93f : 0.29f;
            r.stroke = isLight ? SrgbColor{ 0.0f, 0.0f, 0.0f } : SrgbColor{ 1.0f, 1.0f, 1.0f };
            r.strokeOpacity = isLight ? 0.10f : 0.12f;
            break;

        case MaterialKind::Solid: {
            const bool isDefaultDarkSolid =
                std::fabs(material.tintR - (0x18 / 255.0f)) <= (1.0f / 255.0f) &&
                std::fabs(material.tintG - (0x1B / 255.0f)) <= (1.0f / 255.0f) &&
                std::fabs(material.tintB - (0x22 / 255.0f)) <= (1.0f / 255.0f);
            r.baseTint = (!context.customOverride && isLight && isDefaultDarkSolid)
                ? SrgbColor{ 0xF3 / 255.0f, 0xF5 / 255.0f, 0xF8 / 255.0f }
                : SrgbColor{ std::clamp(material.tintR, 0.0f, 1.0f),
                             std::clamp(material.tintG, 0.0f, 1.0f),
                             std::clamp(material.tintB, 0.0f, 1.0f) };
            r.tintOpacity = std::clamp(material.tintOpacity, 0.0f, 1.0f);
            r.luminosityOpacity = 0.0f;
            r.noiseOpacity = 0.0f;
            r.cMax = 0.025f;
            r.targetL = isLight ? 0.90f : 0.24f;
            r.stroke = isLight ? SrgbColor{ 0.0f, 0.0f, 0.0f } : SrgbColor{ 1.0f, 1.0f, 1.0f };
            r.strokeOpacity = isLight ? 0.10f : 0.12f;
            r.supportsAdaptive = false;
            break;
        }

        case MaterialKind::LiquidGlassIos26:
        case MaterialKind::LiquidGlassIos27:
        default: {
            const float frostT = appearance_detail::finite_clamp01((material.blur - 1.2f) / 8.8f);
            const float manualTintOpacity = appearance_detail::finite_or(material.tintOpacity, 0.0f);
            r.baseTint = isLight ? SrgbColor{ 0xEB / 255.0f, 0xF3 / 255.0f, 0xFA / 255.0f }
                                 : SrgbColor{ 0x22 / 255.0f, 0x30 / 255.0f, 0x3D / 255.0f };
            r.tintOpacity = std::clamp(
                (manualTintOpacity > 0.001f) ? manualTintOpacity : appearance_detail::lerpf(0.08f, 0.38f, frostT),
                0.08f,
                0.38f);
            r.luminosityOpacity = appearance_detail::lerpf(0.06f, 0.42f, frostT);
            r.noiseOpacity = 0.0f;
            r.cMax = isLight ? 0.052f : 0.058f;
            r.targetL = isLight ? 0.88f : 0.34f;
            if (isLight) {
                const bool hasHue = context.adaptiveWallpaperColor &&
                    !context.liveWallpaper &&
                    ((analysis.flags & kAnalysisHasHue) != 0u);
                if (hasHue) {
                    const OklchColor src = oklab_to_oklch(analysis.dominantOklab);
                    const float strokeC = (std::min)(
                        0.055f,
                        std::clamp(0.85f * src.C, 0.018f, 0.055f) * std::clamp(analysis.confidence, 0.0f, 1.0f));
                    r.stroke = gamut_map_oklch({ 0.38f, strokeC, src.h });
                } else {
                    r.stroke = gamut_map_oklch({ 0.38f, 0.0f, 0.0f });
                }
                r.strokeOpacity = appearance_detail::lerpf(0.26f, 0.34f, frostT);
            } else {
                r.stroke = SrgbColor{ 1.0f, 1.0f, 1.0f };
                r.strokeOpacity = appearance_detail::lerpf(0.28f, 0.18f, frostT);
            }
            break;
        }
    }

    res.tint = r.baseTint;
    res.tintOpacity = r.tintOpacity;
    res.luminosityOpacity = r.luminosityOpacity;
    res.noiseOpacity = r.noiseOpacity;
    res.stroke = r.stroke;
    res.strokeOpacity = r.strokeOpacity;

    if (context.customOverride) {
        if (!context.adaptiveWallpaperColor) {
            res.tint = { appearance_detail::finite_clamp01(material.tintR),
                         appearance_detail::finite_clamp01(material.tintG),
                         appearance_detail::finite_clamp01(material.tintB) };
        }
        res.tintOpacity = appearance_detail::finite_clamp01(material.tintOpacity);
    }

    // Adaptive wallpaper selection owns tint hue only. Manual opacity remains independent in both modes.
    // When a live wallpaper host covers the desktop, the hidden static Windows wallpaper hue is stale
    // and must not bleed onto the live backdrop; keep a clean neutral zero-chroma tint instead.
    if (context.adaptiveWallpaperColor && r.supportsAdaptive) {
        if (!context.liveWallpaper && ((analysis.flags & kAnalysisHasHue) != 0u)) {
            const OklchColor src = oklab_to_oklch(analysis.dominantOklab);
            const float conf = std::clamp(analysis.confidence, 0.0f, 1.0f);
            const bool isLightLiquid = isLight &&
                (kind == MaterialKind::LiquidGlassIos26 || kind == MaterialKind::LiquidGlassIos27);
            const float C = isLightLiquid
                ? (std::clamp(0.85f * src.C, 0.018f, 0.052f) * conf)
                : ((std::min)(r.cMax, 0.65f * src.C) * conf);
            res.tint = gamut_map_oklch({ r.targetL, C, src.h });
            flags |= kAppearanceTintApplied;
            if (kind == MaterialKind::Acrylic && isLight && !context.customOverride) {
                res.tintOpacity = (std::max)(res.tintOpacity, 0.08f);
            }
        } else {
            // Neutral wallpaper (or live wallpaper without stale static hue): strictly zero chroma.
            res.tint = gamut_map_oklch({ r.targetL, 0.0f, 0.0f });
        }
    }

    if (!context.transparencyEnabled) {
        res.tintOpacity = 1.0f;
        res.luminosityOpacity = 1.0f;
        res.noiseOpacity = 0.0f;
        flags |= kAppearanceTransparencyOff;
    }

    if (!context.liveWallpaper &&
        (kind == MaterialKind::LiquidGlassIos26 || kind == MaterialKind::LiquidGlassIos27)) {
        const LiquidLumaAdaptation luma = compute_liquid_luma_adaptation(analysis);
        if (luma.valid) {
            res.strokeOpacity = std::clamp(res.strokeOpacity * luma.reflectionGain, 0.0f, 1.0f);
            if (res.noiseOpacity <= 0.0005f) {
                res.noiseOpacity = luma.noiseOpacity;
            }
            flags |= kAppearanceLumaAdapted;
            if (luma.lightBackground) flags |= kAppearanceLumaLightBg;
            if (luma.darkBackground)  flags |= kAppearanceLumaDarkBg;
        }
    }

    res.flags = flags;
    return res;
}

inline constexpr bool should_split_clock_island(
    const LayoutGeometryParams& l,
    TaskbarEdge edge) noexcept {
    return (edge == TaskbarEdge::Top || edge == TaskbarEdge::Bottom) &&
           l.mode == static_cast<uint32_t>(LayoutMode::Islands) &&
           l.capsuleCornerRadius <= 8.5f &&
           l.squircleExp >= 4.2f;
}

inline float compute_liquid_lens_shift_dip(
    float edgeDistDip,
    float minDimDip,
    bool isOrb,
    float opticalStrength,
    float n = 1.48f) noexcept {
    if (minDimDip <= 0.0f || opticalStrength == 0.0f || n <= 1e-4f) {
        return 0.0f;
    }
    const float w = std::clamp(minDimDip * (isOrb ? 0.18f : 0.20f), 6.0f, 9.5f);
    const float u = std::clamp(1.0f - edgeDistDip / w, 0.0f, 1.0f);
    if (u <= 0.0f) {
        return 0.0f;
    }
    const float q = (std::max)(1.0f - u * u * u, 1e-4f);
    const float r = std::cbrt(q);
    const float h = w * (0.15f + 0.85f * r);
    const float slope = 0.85f * u * u / (r * r);
    const float invLen = 1.0f / std::sqrt(slope * slope + 1.0f);
    const float nx = slope * invLen;
    const float nz = invLen;

    const float eta = 1.0f / n;
    const float cosI = -nz;
    const float k = 1.0f - eta * eta * (1.0f - cosI * cosI);
    if (k < 0.0f) {
        return 0.0f;
    }
    const float sqrtK = std::sqrt(k);
    const float tx = -(eta * cosI + sqrtK) * nx;
    const float tz = -eta - (eta * cosI + sqrtK) * nz;
    const float rawShift = (tx * h / (std::max)(-tz, 0.1f)) * opticalStrength;
    const float limit = 0.22f * minDimDip;
    return std::clamp(rawShift, -limit, limit);
}

// C1: broad dome amplitude (DIP) from current preset fields. 0.49 DIP at Frost 35%, 0.09 DIP at 100%.
inline float compute_liquid_frost_t(float blur, float tintOpacity) noexcept {
    return std::clamp(
        (std::max)((blur - 1.2f) / 8.8f, (tintOpacity - 0.08f) / 0.30f),
        0.0f,
        1.0f);
}

inline float compute_liquid_dome_amplitude_dip(float refraction, float blur, float tintOpacity) noexcept {
    const float opticalStrength = std::clamp(refraction, 0.0f, 1.0f);
    const float frostT = compute_liquid_frost_t(blur, tintOpacity);
    const float baseDip = kLiquidDomeAmplitudeBaseDip *
        (1.0f - kLiquidDomePressFlatten * appearance_detail::smoothstep01(0.45f, 1.0f, frostT));
    return baseDip * opticalStrength;
}

inline float liquid_dome_profile(float q) noexcept {
    q = std::clamp(q, 0.0f, 1.0f);
    return 4.0f * q * (1.0f - q * q);
}

inline float compute_liquid_dome_shift_dip(float q, float amplitudeDip) noexcept {
    const float prof = liquid_dome_profile(q) / kLiquidDomeProfileMax;
    return std::clamp(amplitudeDip, 0.0f, 1.0f) * prof;
}

inline float compute_liquid_dome_press_scale(float press) noexcept {
    return 1.0f - kLiquidDomePressFlatten * std::clamp(press, 0.0f, 1.0f);
}

// C2: normalized deviation of edgeWidth from preset range [8..12] DIP, bounded to +/-15%.
inline float normalize_liquid_edge_scale(float edgeWidth) noexcept {
    const float dev = std::clamp((std::clamp(edgeWidth, 8.0f, 12.0f) - 10.0f) / 2.0f, -1.0f, 1.0f);
    return 1.0f + 0.15f * dev;
}

// C2: normalized specular exponent from preset range [14..24].
inline float normalize_liquid_specular_exponent(float sharpness) noexcept {
    const float dev = std::clamp((sharpness - 19.0f) / 5.0f, -1.0f, 1.0f);
    return 19.0f + 5.0f * dev;
}

// C4: bevel-only dispersion in physical px, capped at 0.45 px (down from 0.55).
inline float compute_liquid_dispersion_px(float dispersion, float uLens) noexcept {
    const float mask = appearance_detail::smoothstep01(0.55f, 0.85f, std::clamp(uLens, 0.0f, 1.0f));
    return std::clamp(dispersion, 0.0f, kLiquidDispersionMaxPx) * mask;
}

// v1.3 motionOptics contract: continuous hover/press/parallax (x/y/z) are preserved regardless
// of external glint ownership; only the shader glint resolution w changes. When animation is
// forbidden (or there is no active target), reset every component explicitly.
inline LiquidMotionOptics compute_liquid_motion_optics(
    float hover,
    float press,
    bool externalGlintActive) noexcept {
    LiquidMotionOptics out{};
    out.hover = appearance_detail::finite_clamp01(hover);
    out.press = appearance_detail::finite_clamp01(press);
    out.parallaxDip = (out.hover > 0.001f)
        ? appearance_detail::lerpf(kLiquidMotionParallaxMinDip, kLiquidMotionParallaxMaxDip, out.hover)
        : 0.0f;
    out.shaderGlintEnabled = externalGlintActive ? 0.0f : 1.0f;
    return out;
}

// Owner switch (WUC <-> shader): changes only w, never rounds or clears x/y/z.
inline LiquidMotionOptics set_liquid_external_glint_active(
    LiquidMotionOptics optics,
    bool externalGlintActive) noexcept {
    optics.shaderGlintEnabled = externalGlintActive ? 0.0f : 1.0f;
    return optics;
}

inline LiquidMotionOptics reset_liquid_motion_optics() noexcept {
    return LiquidMotionOptics{};
}

// v1.3 liquid-glass (D1): independent CPU reference for the T2 lens, focus and RGB split
// described in TASKS-v1.3.md sections 3.2-3.3. It mirrors the specification (not the shader
// implementation) and is used by contract tests, fixtures and S1 GPU parity checks.
namespace liquid_optics {

inline constexpr float kIor = 1.48f;
inline constexpr float kFresnelF0 = 0.037461f;
inline constexpr float kBevelWidthFactor = 0.54f;
inline constexpr float kBevelWidthMaxDip = 13.0f;
inline constexpr float kBevelWidthEdgeGain = 0.12f;
inline constexpr float kPathRadiusFactor = 0.49f;
inline constexpr float kPathBevelFactor = 0.82f;        // v1.3: 0.82*w
inline constexpr float kPathBevelFactorLegacy = 0.90f;  // previous prototype 0.90*w
inline constexpr float kPathMaxDip = 11.0f;
inline constexpr float kDeltaCapRadiusFactor = 0.42f;
inline constexpr float kBodyGain = 0.78f;
inline constexpr float kBodyCubic = 0.28f;
inline constexpr float kBevelGain = 1.20f;
inline constexpr float kBevelDenomMin = 0.45f;
inline constexpr float kBevelDenomSlope = 0.55f;
inline constexpr float kHoverSlopeGain = 0.05f;
inline constexpr float kPressSlopeGain = 0.38f;
inline constexpr float kPressBevelGain = 0.16f;
inline constexpr float kIceBevelReduction = 0.48f;
inline constexpr float kPressDeltaGain = 0.24f;
inline constexpr float kDispersionMax = 0.55f;
inline constexpr float kSplitMaxPx = 0.85f;
inline constexpr float kSplitDispersionScale = 1.55f;
inline constexpr float kSplitIceReduction = 0.65f;
inline constexpr float kSplitPressGain = 0.30f;
inline constexpr float kBlurMaxPx = 26.0f;
inline constexpr float kBlurCenterBase = 0.62f;
inline constexpr float kBlurCenterFog = 0.38f;
inline constexpr float kBlurRingBase = 0.21f;
inline constexpr float kBlurRingFog = 0.53f;

// Coupled smooth droplet presence ramp (replaces 10 ms smoothstep(0, 0.15, p) alpha cliff).
inline float droplet_smooth_presence(float p) noexcept {
    const float t = appearance_detail::finite_clamp01(p);
    return t * t * (3.0f - 2.0f * t);
}

// Coupled droplet scale-about-center (0.88 -> 1.0) during appear/disappear transitions.
inline float droplet_shape_scale(float p) noexcept {
    return kDropletMinScale + (1.0f - kDropletMinScale) * droplet_smooth_presence(p);
}

// C2 cubic polynomial smooth-minimum matching the k/4 midpoint bridge sag of quadratic smin
// (support R = 1.5*k) with C1 blend weight outH = d(smin)/da so merged surface normals stay C1.
inline float smin_cubic(float a, float b, float k, float& outH) noexcept {
    if (!std::isfinite(k) || k <= 0.001f) {
        outH = (a <= b) ? 1.0f : 0.0f;
        return (std::min)(a, b);
    }
    const float radius = kLiquidCubicSminSupportScale * k;
    const float u = (std::max)(radius - std::fabs(a - b), 0.0f) / radius;
    outH = (a <= b) ? (1.0f - 0.5f * u * u) : (0.5f * u * u);
    return (std::min)(a, b) - u * u * u * radius * (1.0f / 6.0f);
}

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 1.0f;
};

enum class ShapeKind : uint32_t {
    RoundedRect = 0,
    Circle = 1,
    Capsule = 2,
    Superellipse = 3,
};

inline constexpr uint32_t kShapeFlagIsland = 1u << 0;
inline constexpr uint32_t kShapeFlagElement = 1u << 1; // no smooth-min
// kShapeFlagNoBleed (1u << 5) and kShapeFlagTextCorridor (1u << 6) live in roundly_visual_constants.h.

struct LensInput {
    float dPx = 0.0f;              // signed SDF distance, physical px, negative inside
    float gradX = 1.0f;
    float gradY = 0.0f;
    float gradWeight = 1.0f;       // opposing-gradient damping from smooth-min (0..1)
    float blendActivity = 0.0f;    // smooth-min blend activity h*(1-h), max 0.25
    float localUvX = 0.5f;
    float localUvY = 0.5f;
    float rectSizePxX = 38.0f;
    float rectSizePxY = 38.0f;
    float minSidePx = 38.0f;
    float cornerRadiusPx = 19.0f;
    float edgeWidth = 10.0f;
    float refraction = 1.0f;
    float dispersion = 0.55f;
    float blur = 1.2f;
    float dpiScale = 1.0f;
    float hover = 0.0f;            // H
    float press = 0.0f;            // P
    float presence = 1.0f;         // p
    float parallaxDipX = 0.0f;
    float parallaxDipY = 0.0f;
    bool hasBlurSrv = true;
    bool allowRgb = true;
    bool bothSourcesHavePyramid = true;
    bool crossfadeActive = false;
};

struct LensSample {
    float radiusDip = 0.5f;
    float depthDip = 0.0f;
    float bevelWidthDip = 0.0f;
    float pathDip = 0.0f;
    float effectivePathDip = 0.0f;
    float u = 0.0f;
    float frostF = 0.0f;
    float ice = 0.0f;
    float cornerAttenuation = 1.0f;
    Vec2 rawV{};
    float rawVLength = 0.0f;
    Vec2 v{};
    float vLength = 0.0f;
    Vec2 grad{};
    Vec2 slope{};
    Vec3 normal{};
    Vec2 deltaDip{};               // inward displacement from lens, DIP
    float deltaLengthDip = 0.0f;
    Vec2 parallaxDip{};
    Vec2 uvShiftDip{};             // delta + parallax, DIP
    float blurPx = 0.0f;
    float splitPx = 0.0f;          // full R..B sample separation, physical px
    bool rgbEnabled = false;
    Vec2 rSampleShiftDip{};        // uvShift - 0.5*splitPx/dpi * U(delta)
    Vec2 gSampleShiftDip{};        // uvShift
    Vec2 bSampleShiftDip{};        // uvShift + 0.5*splitPx/dpi * U(delta)
};

struct Shape {
    float centerX = 0.0f;
    float centerY = 0.0f;
    float widthPx = 48.0f;
    float heightPx = 48.0f;
    float cornerRadiusPx = 0.0f;
    float squircleExp = 2.0f;
    float groupId = 0.0f;
    uint32_t flags = 0u;
    ShapeKind kind = ShapeKind::RoundedRect;
    float hover = 0.0f;
    float press = 0.0f;
    float presence = 1.0f;
};

struct SceneHit {
    bool valid = false;
    float dPx = 1e6f;
    Vec2 grad{ 0.0f, -1.0f };
    float gradWeight = 1.0f;
    float blendActivity = 0.0f;
    float localUvX = 0.5f;
    float localUvY = 0.5f;
    float rectSizePxX = 48.0f;
    float rectSizePxY = 48.0f;
    float minSidePx = 48.0f;
    float cornerRadiusPx = 0.0f;
    float squircleExp = 2.0f;
    float groupId = 0.0f;
    uint32_t flags = 0u;
    float hover = 0.0f;
    float press = 0.0f;
    float presence = 1.0f;
    float h = 1.0f;
};

struct StraightSideInput {
    float radiusDip = 19.0f;
    float q = 0.0f;                // signed normalized short-side coordinate [-1..1]
    float dpi = 1.0f;
    float edgeWidth = 10.0f;
    float refraction = 1.0f;
    float dispersion = 0.55f;
    float blur = 1.2f;
    float hover = 0.0f;
    float press = 0.0f;
    float presence = 1.0f;
    float parallaxDipX = 0.0f;
    float parallaxDipY = 0.0f;
    bool hasBlurSrv = true;
    bool allowRgb = true;
    bool bothSourcesHavePyramid = true;
    bool crossfadeActive = false;
};

struct StraightSideMonotonicityResult {
    uint32_t sectionsEvaluated = 0u;
    uint32_t samplesPerSection = 0u;
    float maxDerivative = 0.0f;
    float maxDeltaDerivative = 0.0f;
    float maxRDerivative = 0.0f;
    float maxBDerivative = 0.0f;
    float argRadiusDip = 0.0f;
    float argDpi = 0.0f;
    float argEdgeScale = 0.0f;
    float argHover = 0.0f;
    float argPress = 0.0f;
    float argQ = 0.0f;
    uint32_t argChannel = 0u;      // 0 = delta, 1 = R, 2 = B
};

namespace detail {

inline float finite_clamp(float v, float lo, float hi, float fallback) noexcept {
    if (!std::isfinite(v)) {
        return fallback;
    }
    return std::clamp(v, lo, hi);
}

inline float smoothstep(float e0, float e1, float x) noexcept {
    if (!std::isfinite(x)) {
        return 0.0f;
    }
    if (e1 <= e0) {
        return (x >= e1) ? 1.0f : 0.0f;
    }
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline float length2(Vec2 v) noexcept {
    return std::hypot(v.x, v.y);
}

inline Vec2 cap_length(Vec2 v, float maxLength) noexcept {
    if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(maxLength) || maxLength <= 0.0f) {
        return Vec2{};
    }
    const float len = length2(v);
    if (len > maxLength && len > 1e-12f) {
        const float scale = maxLength / len;
        return Vec2{ v.x * scale, v.y * scale };
    }
    return v;
}

inline Vec3 normalize3(Vec3 v, Vec3 fallback = Vec3{ 0.0f, 0.0f, 1.0f }) noexcept {
    if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
        return fallback;
    }
    const float len = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (len <= 1e-12f) {
        return fallback;
    }
    return Vec3{ v.x / len, v.y / len, v.z / len };
}

inline Vec3 refract_incident(Vec3 incident, Vec3 normal, float eta) noexcept {
    const float dotNI = incident.x * normal.x + incident.y * normal.y + incident.z * normal.z;
    const float k = 1.0f - eta * eta * (1.0f - dotNI * dotNI);
    if (!(k >= 0.0f)) {
        return Vec3{ 0.0f, 0.0f, 0.0f };
    }
    const float c = eta * dotNI + std::sqrt(k);
    return Vec3{
        eta * incident.x - c * normal.x,
        eta * incident.y - c * normal.y,
        eta * incident.z - c * normal.z,
    };
}

inline LensSample evaluate_lens_with_path_factor(
    const LensInput& in,
    float pathFactor,
    bool dropletRamp = false) noexcept {
    LensSample out{};
    const float dpi = std::isfinite(in.dpiScale) ? std::max(in.dpiScale, 0.5f) : 1.0f;
    const float rectW = std::isfinite(in.rectSizePxX) ? std::max(in.rectSizePxX, 0.001f) : 38.0f;
    const float rectH = std::isfinite(in.rectSizePxY) ? std::max(in.rectSizePxY, 0.001f) : 38.0f;
    const float minSide = std::isfinite(in.minSidePx) ? std::max(in.minSidePx, 0.001f) : std::min(rectW, rectH);
    const float dPx = std::isfinite(in.dPx) ? in.dPx : 0.0f;
    const float hover = appearance_detail::finite_clamp01(in.hover);
    const float press = appearance_detail::finite_clamp01(in.press);
    const float rawPresence = appearance_detail::finite_clamp01(in.presence, 1.0f);
    const float presence = dropletRamp ? droplet_smooth_presence(rawPresence) : rawPresence;
    const float edgeWidth = finite_clamp(in.edgeWidth, 8.0f, 12.0f, 10.0f);
    const float refraction = finite_clamp(in.refraction, 0.0f, 1.0f, 0.0f);
    const float dispersion = finite_clamp(in.dispersion, 0.0f, kDispersionMax, 0.0f);
    const float blur = finite_clamp(in.blur, 0.0f, 128.0f, 1.2f);
    const float pathCoef = std::isfinite(pathFactor) ? pathFactor : kPathBevelFactor;
    const float gradWeight = appearance_detail::finite_clamp01(in.gradWeight, 1.0f);

    Vec2 grad{ in.gradX, in.gradY };
    const float gradLen = length2(grad);
    if (!std::isfinite(grad.x) || !std::isfinite(grad.y) || gradLen <= 1e-4f) {
        grad = Vec2{ 0.0f, -1.0f };
    } else {
        grad.x /= gradLen;
        grad.y /= gradLen;
    }

    const float R = std::max(0.5f, 0.5f * minSide / dpi);
    const float z = std::max(-dPx, 0.0f) / dpi;
    const Vec2 a{ std::max(0.5f, 0.5f * rectW / dpi), std::max(0.5f, 0.5f * rectH / dpi) };
    const Vec2 x{ (in.localUvX - 0.5f) * rectW / dpi, (in.localUvY - 0.5f) * rectH / dpi };
    const Vec2 axis{ std::max(a.x - R, 0.0f), std::max(a.y - R, 0.0f) };
    Vec2 rawV{
        (x.x - std::clamp(x.x, -axis.x, axis.x)) / R,
        (x.y - std::clamp(x.y, -axis.y, axis.y)) / R,
    };

    const float rDip = std::max(0.0f, finite_clamp(in.cornerRadiusPx / dpi, 0.0f, 1e6f, 0.0f));
    const float longAtten = smoothstep(0.0f, 1.0f, rDip / R);
    // Long-axis taper fades smoothly with aspect ratio so equal sides never switch axis abruptly.
    const float aspect = (rectW - rectH) / std::max(rectW, rectH);
    const float longXWeight = smoothstep(0.02f, 0.2f, aspect);
    const float longYWeight = smoothstep(0.02f, 0.2f, -aspect);
    rawV.x *= appearance_detail::lerpf(1.0f, longAtten, longXWeight);
    rawV.y *= appearance_detail::lerpf(1.0f, longAtten, longYWeight);
    const float rawVLength = length2(rawV);
    const Vec2 v = cap_length(rawV, 1.0f);
    const float vLen = length2(v);

    const float e = std::clamp((edgeWidth - 10.0f) * 0.5f, -1.0f, 1.0f);
    const float w = std::min(kBevelWidthMaxDip, kBevelWidthFactor * R * (1.0f + kBevelWidthEdgeGain * e));
    const float u = std::clamp(1.0f - z / std::max(w, 0.001f), 0.0f, 1.0f);
    const float pathRaw = std::min(kPathMaxDip, std::min(kPathRadiusFactor * R, pathCoef * w));
    const float frostF = std::clamp((blur - 1.2f) / 8.8f, 0.0f, 1.0f);
    const float ice = smoothstep(0.35f, 1.0f, frostF);

    // Small corner radii (r < w) attenuate the bevel gradient and optical path only inside
    // the corner zone (both local axes beyond halfSize - r); straight sides keep the calibrated
    // control profile unchanged.
    const float innerX = std::max(a.x - rDip, 0.0f);
    const float innerY = std::max(a.y - rDip, 0.0f);
    const float qShapeX = std::fabs(x.x) - innerX;
    const float qShapeY = std::fabs(x.y) - innerY;
    const float cornerZone = smoothstep(0.0f, std::max(rDip, 0.001f), std::min(qShapeX, qShapeY));
    const float smallRadius = 1.0f - smoothstep(0.0f, std::max(w, 0.001f), rDip);
    const float cornerGuard = 1.0f - 0.45f * smallRadius * cornerZone;
    const float effectivePath = pathRaw * cornerGuard;

    const float vv = v.x * v.x + v.y * v.y;
    const float bodyScale = 1.0f + kHoverSlopeGain * hover - kPressSlopeGain * press;
    // Continuous C2 meniscus dome: s(u) = u^3 * (3 - 2u) vanishes with zero first and second
    // derivatives at uDeep = 0 (z = wDeep), eliminating the flat interior shelf and z == w seam.
    const float wDeep = std::min(24.0f, 0.92f * R);
    const float uDeep = std::clamp(1.0f - z / std::max(wDeep, 0.001f), 0.0f, 1.0f);
    const float meniscus = uDeep * uDeep * uDeep * (3.0f - 2.0f * uDeep);
    const float bevel = kBevelGain * meniscus / std::max(kBevelDenomMin, 1.0f - kBevelDenomSlope * meniscus);
    const float blendDamp = 1.0f - 2.0f * std::clamp(in.blendActivity, 0.0f, 0.25f);
    const float bevelScale = blendDamp * (1.0f - kPressBevelGain * press) * gradWeight * cornerGuard;
    const Vec2 slope{
        kBodyGain * v.x * (1.0f - kBodyCubic * vv) * bodyScale + grad.x * bevel * bevelScale,
        kBodyGain * v.y * (1.0f - kBodyCubic * vv) * bodyScale + grad.y * bevel * bevelScale,
    };
    const Vec3 normal = normalize3(Vec3{ slope.x, slope.y, 1.0f });
    const Vec3 ray = refract_incident(Vec3{ 0.0f, 0.0f, -1.0f }, normal, 1.0f / kIor);

    const float deltaScale = presence * refraction * (1.0f - kIceBevelReduction * ice) *
        (1.0f - kPressDeltaGain * press) * effectivePath / std::max(-ray.z, 0.15f);
    const Vec2 delta = cap_length(Vec2{ deltaScale * ray.x, deltaScale * ray.y }, kDeltaCapRadiusFactor * R);
    const float deltaLen = length2(delta);

    Vec2 parallax{
        finite_clamp(in.parallaxDipX, -1e4f, 1e4f, 0.0f),
        finite_clamp(in.parallaxDipY, -1e4f, 1e4f, 0.0f),
    };
    if (refraction <= 0.0f) {
        parallax = Vec2{};
    }
    const Vec2 uvShift{ delta.x + parallax.x, delta.y + parallax.y };

    const float fog = smoothstep(0.25f, 1.0f, frostF);
    const float ring = smoothstep(0.20f, 0.78f, u);
    const float blurFactor = appearance_detail::lerpf(
        kBlurCenterBase + kBlurCenterFog * fog,
        kBlurRingBase + kBlurRingFog * fog,
        ring);
    const float blurPx = std::clamp(presence * blur * dpi * blurFactor, 0.0f, kBlurMaxPx);

    float s = std::min(kSplitMaxPx, kSplitDispersionScale * dispersion) * smoothstep(0.15f, 0.83f, u);
    s *= (1.0f - kSplitIceReduction * ice) * (1.0f - kSplitPressGain * press) *
         smoothstep(0.15f, 0.90f, deltaLen * dpi) *
         smoothstep(3.0f, 8.0f, w * dpi) * presence;
    float splitPx = s * smoothstep(0.06f, 0.12f, s);
    const bool rgbEnabled = in.allowRgb && in.hasBlurSrv &&
        (!in.crossfadeActive || in.bothSourcesHavePyramid);
    if (!rgbEnabled || !std::isfinite(splitPx)) {
        splitPx = 0.0f;
    }

    Vec2 dir{ 0.0f, 0.0f };
    if (deltaLen > 1e-6f) {
        dir = Vec2{ delta.x / deltaLen, delta.y / deltaLen };
    }
    const float halfOffsetDip = 0.5f * splitPx / dpi;
    const Vec2 rShift{ uvShift.x - dir.x * halfOffsetDip, uvShift.y - dir.y * halfOffsetDip };
    const Vec2 bShift{ uvShift.x + dir.x * halfOffsetDip, uvShift.y + dir.y * halfOffsetDip };

    out.radiusDip = R;
    out.depthDip = z;
    out.bevelWidthDip = w;
    out.pathDip = pathRaw;
    out.effectivePathDip = effectivePath;
    out.u = u;
    out.frostF = frostF;
    out.ice = ice;
    out.cornerAttenuation = cornerGuard;
    out.rawV = rawV;
    out.rawVLength = rawVLength;
    out.v = v;
    out.vLength = vLen;
    out.grad = grad;
    out.slope = slope;
    out.normal = normal;
    out.deltaDip = delta;
    out.deltaLengthDip = deltaLen;
    out.parallaxDip = parallax;
    out.uvShiftDip = uvShift;
    out.blurPx = blurPx;
    out.splitPx = splitPx;
    out.rgbEnabled = rgbEnabled;
    out.rSampleShiftDip = rShift;
    out.gSampleShiftDip = uvShift;
    out.bSampleShiftDip = bShift;
    return out;
}

inline float sd_squircle_l2(const Vec2& p, const Vec2& innerHalf, float radius, float expN, Vec2& outNrm) noexcept {
    const float sx = (p.x >= 0.0f) ? 1.0f : -1.0f;
    const float sy = (p.y >= 0.0f) ? 1.0f : -1.0f;
    const float qx = std::fabs(p.x) - innerHalf.x;
    const float qy = std::fabs(p.y) - innerHalf.y;
    float dist = 0.0f;
    if (qx > 0.0f && qy > 0.0f) {
        if (expN > 2.05f) {
            const float n = std::clamp(expN, 2.0f, 16.0f);
            const float qsx = std::max(qx, 1e-5f);
            const float qsy = std::max(qy, 1e-5f);
            const float qn1x = std::pow(qsx, n - 1.0f);
            const float qn1y = std::pow(qsy, n - 1.0f);
            const float sSafe = std::max(qn1x * qsx + qn1y * qsy, 1e-5f);
            const float f = std::pow(sSafe, 1.0f / n);
            const float fInv = f / sSafe;
            const float grx = qn1x * fInv;
            const float gry = qn1y * fInv;
            const float gl = std::max(std::hypot(grx, gry), 1e-4f);
            outNrm = Vec2{ sx * (grx / gl), sy * (gry / gl) };
            const float raw = f - radius;
            dist = (std::fabs(raw) < 0.5f * radius) ? (raw / gl) : raw;
        } else {
            const float l = std::hypot(qx, qy);
            outNrm = Vec2{ sx * (qx / std::max(l, 1e-4f)), sy * (qy / std::max(l, 1e-4f)) };
            dist = l - radius;
        }
    } else {
        outNrm = (qx > qy) ? Vec2{ sx, 0.0f } : Vec2{ 0.0f, sy };
        dist = std::max(qx, qy) - radius;
    }
    return dist;
}

inline Shape sdf_shape(const Shape& s) noexcept {
    Shape out = s;
    out.widthPx = std::isfinite(s.widthPx) ? std::max(s.widthPx, 1.0f) : 48.0f;
    out.heightPx = std::isfinite(s.heightPx) ? std::max(s.heightPx, 1.0f) : 48.0f;
    out.centerX = std::isfinite(s.centerX) ? s.centerX : 0.0f;
    out.centerY = std::isfinite(s.centerY) ? s.centerY : 0.0f;
    return out;
}

inline float evaluate_shape_sdf(
    const Shape& shape,
    float px,
    float py,
    float& outLocalUvX,
    float& outLocalUvY,
    float& outCornerRadiusPx,
    float& outSquircleExp,
    Vec2& outNrm) noexcept {
    const Shape s = sdf_shape(shape);
    const float halfW = 0.5f * s.widthPx;
    const float halfH = 0.5f * s.heightPx;
    float radius = std::isfinite(s.cornerRadiusPx) ? s.cornerRadiusPx : 0.0f;
    float expN = std::isfinite(s.squircleExp) ? std::clamp(s.squircleExp, 2.0f, 16.0f) : 2.0f;
    if (s.kind == ShapeKind::Circle || s.kind == ShapeKind::Capsule) {
        radius = std::min(halfW, halfH);
        expN = 2.0f;
    }
    radius = std::clamp(radius, 0.0f, std::min(halfW, halfH));
    const Vec2 inner{ halfW - radius, halfH - radius };
    const Vec2 p{ px - s.centerX, py - s.centerY };
    outCornerRadiusPx = radius;
    outSquircleExp = expN;
    outLocalUvX = std::clamp((px - (s.centerX - halfW)) / s.widthPx, 0.0f, 1.0f);
    outLocalUvY = std::clamp((py - (s.centerY - halfH)) / s.heightPx, 0.0f, 1.0f);
    return sd_squircle_l2(p, inner, radius, expN, outNrm);
}

} // namespace detail

inline LensSample evaluate_lens(const LensInput& in, bool dropletRamp = false) noexcept {
    return detail::evaluate_lens_with_path_factor(in, kPathBevelFactor, dropletRamp);
}

inline LensSample evaluate_straight_side(const StraightSideInput& in, float pathFactor = kPathBevelFactor) noexcept {
    const float R = std::isfinite(in.radiusDip) ? std::max(in.radiusDip, 0.5f) : 19.0f;
    const float dpi = std::isfinite(in.dpi) ? std::max(in.dpi, 0.5f) : 1.0f;
    const float qc = std::isfinite(in.q) ? std::clamp(in.q, -1.0f, 1.0f) : 0.0f;
    const float side = (qc >= 0.0f) ? 1.0f : -1.0f;
    const float qAbs = std::fabs(qc);

    LensInput li{};
    li.dPx = -(R * (1.0f - qAbs)) * dpi;
    li.gradX = side;
    li.gradY = 0.0f;
    li.gradWeight = 1.0f;
    li.localUvX = 0.5f + 0.5f * qc;
    li.localUvY = 0.5f;
    li.rectSizePxX = 2.0f * R * dpi;
    li.rectSizePxY = 2.0f * R * dpi;
    li.minSidePx = 2.0f * R * dpi;
    li.cornerRadiusPx = R * dpi;
    li.edgeWidth = in.edgeWidth;
    li.refraction = in.refraction;
    li.dispersion = in.dispersion;
    li.blur = in.blur;
    li.dpiScale = dpi;
    li.hover = in.hover;
    li.press = in.press;
    li.presence = in.presence;
    li.parallaxDipX = in.parallaxDipX;
    li.parallaxDipY = in.parallaxDipY;
    li.hasBlurSrv = in.hasBlurSrv;
    li.allowRgb = in.allowRgb;
    li.bothSourcesHavePyramid = in.bothSourcesHavePyramid;
    li.crossfadeActive = in.crossfadeActive;
    return detail::evaluate_lens_with_path_factor(li, pathFactor);
}

inline LensSample evaluate_straight_side(
    const GlassMaterialParams& material,
    float q,
    float radiusDip = 19.0f,
    float dpi = 1.0f) noexcept {
    StraightSideInput in{};
    in.radiusDip = radiusDip;
    in.q = q;
    in.dpi = dpi;
    in.edgeWidth = material.edgeWidth;
    in.refraction = material.refraction;
    in.dispersion = material.dispersion;
    in.blur = material.blur;
    return evaluate_straight_side(in);
}

inline StraightSideMonotonicityResult evaluate_straight_side_monotonicity(
    float pathFactor = kPathBevelFactor) noexcept {
    const float radii[] = { 6.0f, 8.0f, 12.0f, 16.0f, 19.0f, 22.0f, 24.0f, 32.0f, 48.0f, 60.0f };
    const float dpis[] = { 1.0f, 1.25f, 1.5f, 2.0f };
    const float edges[] = { -1.0f, 0.0f, 1.0f };
    const float hovers[] = { 0.0f, 1.0f };
    const float presses[] = { 0.0f, 1.0f };

    StraightSideMonotonicityResult out{};
    out.samplesPerSection = 1001u;
    for (float R : radii) {
        for (float dpi : dpis) {
            for (float e : edges) {
                for (float H : hovers) {
                    for (float P : presses) {
                        ++out.sectionsEvaluated;
                        float prev[3] = { 0.0f, 0.0f, 0.0f };
                        bool hasPrev = false;
                        for (int i = 0; i <= 1000; ++i) {
                            StraightSideInput in{};
                            in.radiusDip = R;
                            in.q = static_cast<float>(i) * 0.001f;
                            in.dpi = dpi;
                            in.edgeWidth = 10.0f + 2.0f * e;
                            in.refraction = 1.0f;
                            in.dispersion = 0.55f;
                            in.blur = 1.2f;
                            in.hover = H;
                            in.press = P;
                            in.presence = 1.0f;
                            const LensSample s = evaluate_straight_side(in, pathFactor);
                            const float d = s.deltaLengthDip;
                            const float half = 0.5f * s.splitPx / dpi;
                            const float cur[3] = { d, d - half, d + half };
                            if (hasPrev) {
                                const float denom = R * 0.001f;
                                for (int ch = 0; ch < 3; ++ch) {
                                    const float der = (cur[ch] - prev[ch]) / denom;
                                    if (der > out.maxDerivative) {
                                        out.maxDerivative = der;
                                        out.argRadiusDip = R;
                                        out.argDpi = dpi;
                                        out.argEdgeScale = e;
                                        out.argHover = H;
                                        out.argPress = P;
                                        out.argQ = in.q;
                                        out.argChannel = static_cast<uint32_t>(ch);
                                    }
                                    if (ch == 0 && der > out.maxDeltaDerivative) out.maxDeltaDerivative = der;
                                    if (ch == 1 && der > out.maxRDerivative) out.maxRDerivative = der;
                                    if (ch == 2 && der > out.maxBDerivative) out.maxBDerivative = der;
                                }
                            }
                            prev[0] = cur[0];
                            prev[1] = cur[1];
                            prev[2] = cur[2];
                            hasPrev = true;
                        }
                    }
                }
            }
        }
    }
    return out;
}

inline SceneHit evaluate_scene(
    const Shape* shapes,
    uint32_t count,
    float px,
    float py,
    float smoothK = 0.0f,
    float cullLimitPx = 1e6f,
    bool cubicSmin = false,
    bool dropletMorph = false) noexcept {
    SceneHit hit{};
    if (!shapes || count == 0u || !std::isfinite(px) || !std::isfinite(py)) {
        return hit;
    }
    const uint32_t n = std::min(count, 64u);
    const float k = std::isfinite(smoothK) ? std::max(smoothK, 0.0f) : 0.0f;
    const float cull = std::isfinite(cullLimitPx) ? cullLimitPx : 1e6f;

    struct Acc {
        bool has = false;
        float d = 1e6f;
        Vec2 nrm{ 0.0f, -1.0f };
        float gradWeight = 1.0f;
        float blendActivity = 0.0f;
        float localUvX = 0.5f;
        float localUvY = 0.5f;
        float rectSizePxX = 48.0f;
        float rectSizePxY = 48.0f;
        float minSidePx = 48.0f;
        float cornerRadiusPx = 0.0f;
        float squircleExp = 2.0f;
        float groupId = 0.0f;
        uint32_t flags = 0u;
        float hover = 0.0f;
        float press = 0.0f;
        float presence = 1.0f;
        float h = 1.0f;
    };
    Acc cur{};
    bool hasBest = false;

    const auto flush = [&]() {
        if (!cur.has) {
            return;
        }
        if (!hasBest || cur.d < hit.dPx) {
            hit.valid = true;
            hit.dPx = cur.d;
            hit.grad = cur.nrm;
            hit.gradWeight = cur.gradWeight;
            hit.blendActivity = cur.blendActivity;
            hit.localUvX = cur.localUvX;
            hit.localUvY = cur.localUvY;
            hit.rectSizePxX = cur.rectSizePxX;
            hit.rectSizePxY = cur.rectSizePxY;
            hit.minSidePx = cur.minSidePx;
            hit.cornerRadiusPx = cur.cornerRadiusPx;
            hit.squircleExp = cur.squircleExp;
            hit.groupId = cur.groupId;
            hit.flags = cur.flags;
            hit.hover = cur.hover;
            hit.press = cur.press;
            hit.presence = cur.presence;
            hit.h = cur.h;
            hasBest = true;
        }
    };

    for (uint32_t i = 0u; i < n; ++i) {
        const Shape& sh = shapes[i];
        const float hover = appearance_detail::finite_clamp01(sh.hover);
        const float press = appearance_detail::finite_clamp01(sh.press);
        const float presence = appearance_detail::finite_clamp01(sh.presence, 1.0f);
        if (dropletMorph && presence <= 0.0f) {
            continue;
        }
        Shape s = detail::sdf_shape(sh);
        if (dropletMorph) {
            const float scale = droplet_shape_scale(presence);
            s.widthPx = std::max(s.widthPx * scale, 0.5f);
            s.heightPx = std::max(s.heightPx * scale, 0.5f);
            s.cornerRadiusPx *= scale;
        }
        if (cull < 1e5f) {
            const float qx = std::fabs(px - s.centerX) - 0.5f * s.widthPx;
            const float qy = std::fabs(py - s.centerY) - 0.5f * s.heightPx;
            if (std::max(qx, qy) > cull) {
                continue;
            }
        }
        float localUvX = 0.5f;
        float localUvY = 0.5f;
        float cornerRadiusPx = 0.0f;
        float squircleExp = 2.0f;
        Vec2 nrm{ 0.0f, -1.0f };
        const float d = detail::evaluate_shape_sdf(s, px, py, localUvX, localUvY, cornerRadiusPx, squircleExp, nrm);

        const auto init_acc = [&](Acc& a) {
            a.has = true;
            a.d = d;
            a.nrm = nrm;
            a.gradWeight = 1.0f;
            a.blendActivity = 0.0f;
            a.localUvX = localUvX;
            a.localUvY = localUvY;
            a.rectSizePxX = s.widthPx;
            a.rectSizePxY = s.heightPx;
            a.minSidePx = std::min(s.widthPx, s.heightPx);
            a.cornerRadiusPx = cornerRadiusPx;
            a.squircleExp = squircleExp;
            a.groupId = sh.groupId;
            a.flags = sh.flags;
            a.hover = hover;
            a.press = press;
            a.presence = presence;
            a.h = 1.0f;
        };

        if (!cur.has) {
            init_acc(cur);
        } else if (std::fabs(sh.groupId - cur.groupId) < 0.25f) {
            const bool curElement = (cur.flags & kShapeFlagElement) != 0u;
            const bool newElement = (sh.flags & kShapeFlagElement) != 0u;
            const float effK = (curElement || newElement) ? 0.0f : k;
            const float prevD = cur.d;
            const bool useNewFlags = d < prevD;
            float h = 1.0f;
            if (effK <= 0.001f) {
                h = (prevD <= d) ? 1.0f : 0.0f;
                cur.d = std::min(prevD, d);
            } else if (cubicSmin) {
                cur.d = smin_cubic(prevD, d, effK, h);
            } else {
                h = std::clamp(0.5f + 0.5f * (d - prevD) / effK, 0.0f, 1.0f);
                cur.d = appearance_detail::lerpf(d, prevD, h) - effK * h * (1.0f - h);
            }
            const auto mix = [h](float newValue, float oldValue) noexcept {
                return appearance_detail::lerpf(newValue, oldValue, h);
            };
            cur.blendActivity = (std::max)(cur.blendActivity, h * (1.0f - h));
            cur.localUvX = mix(localUvX, cur.localUvX);
            cur.localUvY = mix(localUvY, cur.localUvY);
            cur.rectSizePxX = mix(s.widthPx, cur.rectSizePxX);
            cur.rectSizePxY = mix(s.heightPx, cur.rectSizePxY);
            cur.minSidePx = mix(std::min(s.widthPx, s.heightPx), cur.minSidePx);
            cur.cornerRadiusPx = mix(cornerRadiusPx, cur.cornerRadiusPx);
            cur.squircleExp = mix(squircleExp, cur.squircleExp);
            cur.hover = mix(hover, cur.hover);
            cur.press = mix(press, cur.press);
            cur.presence = mix(presence, cur.presence);
            const Vec2 mixN{ mix(nrm.x, cur.nrm.x), mix(nrm.y, cur.nrm.y) };
            const float mixLen = detail::length2(mixN);
            cur.gradWeight = detail::smoothstep(0.02f, 0.45f, mixLen);
            if (mixLen > 1e-4f) {
                cur.nrm = Vec2{ mixN.x / mixLen, mixN.y / mixLen };
            }
            if (useNewFlags) {
                cur.flags = sh.flags;
            }
            cur.h = h;
        } else {
            flush();
            cur = Acc{};
            init_acc(cur);
        }
    }
    flush();
    return hit;
}

inline LensInput lens_input_from_scene(
    const SceneHit& hit,
    float edgeWidth,
    float refraction,
    float dispersion,
    float blur,
    float dpiScale,
    bool hasBlurSrv = true,
    bool allowRgb = true,
    bool bothSourcesHavePyramid = true,
    bool crossfadeActive = false) noexcept {
    LensInput in{};
    in.dPx = hit.dPx;
    in.gradX = hit.grad.x;
    in.gradY = hit.grad.y;
    in.gradWeight = hit.gradWeight;
    in.blendActivity = hit.blendActivity;
    in.localUvX = hit.localUvX;
    in.localUvY = hit.localUvY;
    in.rectSizePxX = hit.rectSizePxX;
    in.rectSizePxY = hit.rectSizePxY;
    in.minSidePx = hit.minSidePx;
    in.cornerRadiusPx = hit.cornerRadiusPx;
    in.edgeWidth = edgeWidth;
    in.refraction = refraction;
    in.dispersion = dispersion;
    in.blur = blur;
    in.dpiScale = dpiScale;
    in.hover = hit.hover;
    in.press = hit.press;
    in.presence = hit.presence;
    in.hasBlurSrv = hasBlurSrv;
    in.allowRgb = allowRgb;
    in.bothSourcesHavePyramid = bothSourcesHavePyramid;
    in.crossfadeActive = crossfadeActive;
    return in;
}

} // namespace liquid_optics

} // namespace roundly

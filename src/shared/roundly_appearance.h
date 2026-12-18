#pragma once

#include "roundly_ipc.h"
#include "roundly_types.h"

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
    if (e1 <= e0) {
        return (x >= e1) ? 1.0f : 0.0f;
    }
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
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

inline LiquidLumaAdaptation compute_liquid_luma_adaptation(const WallpaperAnalysis& analysis) noexcept {
    LiquidLumaAdaptation out{};
    if ((analysis.flags & kAnalysisHasLuma) == 0u) {
        return out;
    }
    const float p10 = std::clamp(analysis.stripLumaP10, 0.0f, 1.0f);
    const float p50 = std::clamp(analysis.stripLumaP50, 0.0f, 1.0f);
    const float p90 = std::clamp(analysis.stripLumaP90, 0.0f, 1.0f);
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
    res.minBackgroundY = context.systemLight ? 0.195f : 0.0f;
    res.maxBackgroundY = !context.systemLight ? 0.165f : 1.0f;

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
            r.baseTint = isLight ? SrgbColor{ 0xF3 / 255.0f, 0xF3 / 255.0f, 0xF3 / 255.0f }
                                 : SrgbColor{ 0x20 / 255.0f, 0x20 / 255.0f, 0x20 / 255.0f };
            r.tintOpacity = isLight ? 0.50f : 0.80f;
            r.luminosityOpacity = 1.00f;
            r.noiseOpacity = 0.0f;
            r.cMax = isLight ? 0.016f : 0.022f;
            r.targetL = isLight ? 0.958f : 0.245f;
            r.stroke = isLight ? SrgbColor{ 0.0f, 0.0f, 0.0f } : SrgbColor{ 1.0f, 1.0f, 1.0f };
            r.strokeOpacity = isLight ? 0.06f : 0.08f;
            break;

        case MaterialKind::MicaAltEmulated:
            r.baseTint = isLight ? SrgbColor{ 0xDA / 255.0f, 0xDA / 255.0f, 0xDA / 255.0f }
                                 : SrgbColor{ 0x12 / 255.0f, 0x12 / 255.0f, 0x12 / 255.0f };
            r.tintOpacity = isLight ? 0.35f : 0.55f;
            r.luminosityOpacity = isLight ? 0.90f : 0.96f;
            r.noiseOpacity = 0.0f;
            r.cMax = isLight ? 0.030f : 0.038f;
            r.targetL = isLight ? 0.895f : 0.205f;
            r.stroke = isLight ? SrgbColor{ 0.0f, 0.0f, 0.0f } : SrgbColor{ 1.0f, 1.0f, 1.0f };
            r.strokeOpacity = isLight ? 0.07f : 0.09f;
            break;

        case MaterialKind::Acrylic:
        case MaterialKind::Aero7:
            r.baseTint = isLight ? SrgbColor{ 0xFC / 255.0f, 0xFC / 255.0f, 0xFC / 255.0f }
                                 : SrgbColor{ 0x2C / 255.0f, 0x2C / 255.0f, 0x2C / 255.0f };
            r.tintOpacity = isLight ? 0.00f : 0.15f;
            r.luminosityOpacity = isLight ? 0.85f : 0.96f;
            r.noiseOpacity = 0.02f;
            r.cMax = isLight ? 0.026f : 0.038f;
            r.targetL = isLight ? 0.94f : 0.29f;
            r.stroke = isLight ? SrgbColor{ 0.0f, 0.0f, 0.0f } : SrgbColor{ 1.0f, 1.0f, 1.0f };
            r.strokeOpacity = isLight ? 0.08f : 0.12f;
            break;

        case MaterialKind::WindowsBlur:
            r.baseTint = isLight ? SrgbColor{ 0xF5 / 255.0f, 0xF7 / 255.0f, 0xFA / 255.0f }
                                 : SrgbColor{ 0x20 / 255.0f, 0x24 / 255.0f, 0x2A / 255.0f };
            r.tintOpacity = isLight ? 0.15f : 0.18f;
            r.luminosityOpacity = 0.0f;
            r.noiseOpacity = 0.0f;
            r.cMax = isLight ? 0.025f : 0.032f;
            r.targetL = isLight ? 0.92f : 0.28f;
            r.stroke = isLight ? SrgbColor{ 0.0f, 0.0f, 0.0f } : SrgbColor{ 1.0f, 1.0f, 1.0f };
            r.strokeOpacity = isLight ? 0.08f : 0.10f;
            break;

        case MaterialKind::Solid:
            r.baseTint = { std::clamp(material.tintR, 0.0f, 1.0f),
                           std::clamp(material.tintG, 0.0f, 1.0f),
                           std::clamp(material.tintB, 0.0f, 1.0f) };
            r.tintOpacity = std::clamp(material.tintOpacity, 0.0f, 1.0f);
            r.luminosityOpacity = 0.0f;
            r.noiseOpacity = 0.0f;
            r.cMax = 0.025f;
            r.targetL = isLight ? 0.90f : 0.24f;
            r.stroke = isLight ? SrgbColor{ 0.0f, 0.0f, 0.0f } : SrgbColor{ 1.0f, 1.0f, 1.0f };
            r.strokeOpacity = 0.10f;
            r.supportsAdaptive = false;
            break;

        case MaterialKind::LiquidGlassIos26:
        case MaterialKind::LiquidGlassIos27:
        default: {
            const float frostT = std::clamp((material.blur - 1.2f) / 8.8f, 0.0f, 1.0f);
            r.baseTint = isLight ? SrgbColor{ 0xE5 / 255.0f, 0xEF / 255.0f, 0xF7 / 255.0f }
                                 : SrgbColor{ 0x26 / 255.0f, 0x31 / 255.0f, 0x3B / 255.0f };
            r.tintOpacity = std::clamp(
                (material.tintOpacity > 0.001f) ? material.tintOpacity : appearance_detail::lerpf(0.08f, 0.38f, frostT),
                0.08f,
                0.38f);
            r.luminosityOpacity = appearance_detail::lerpf(0.08f, 0.55f, frostT);
            r.noiseOpacity = 0.0f;
            r.cMax = isLight ? 0.050f : 0.055f;
            r.targetL = isLight ? 0.87f : 0.32f;
            if (isLight) {
                const bool hasHue = context.adaptiveWallpaperColor && ((analysis.flags & kAnalysisHasHue) != 0u);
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
                r.strokeOpacity = appearance_detail::lerpf(0.24f, 0.16f, frostT);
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
            res.tint = { std::clamp(material.tintR, 0.0f, 1.0f),
                         std::clamp(material.tintG, 0.0f, 1.0f),
                         std::clamp(material.tintB, 0.0f, 1.0f) };
        }
        res.tintOpacity = std::clamp(material.tintOpacity, 0.0f, 1.0f);
    }

    // Adaptive wallpaper selection owns tint hue only. Manual opacity remains independent in both modes.
    if (context.adaptiveWallpaperColor && r.supportsAdaptive) {
        if ((analysis.flags & kAnalysisHasHue) != 0u) {
            const OklchColor src = oklab_to_oklch(analysis.dominantOklab);
            const float conf = std::clamp(analysis.confidence, 0.0f, 1.0f);
            const bool isLightLiquid = isLight &&
                (kind == MaterialKind::LiquidGlassIos26 || kind == MaterialKind::LiquidGlassIos27);
            const float C = isLightLiquid
                ? (std::clamp(0.85f * src.C, 0.018f, 0.050f) * conf)
                : ((std::min)(r.cMax, 0.65f * src.C) * conf);
            res.tint = gamut_map_oklch({ r.targetL, C, src.h });
            flags |= kAppearanceTintApplied;
            if (kind == MaterialKind::Acrylic && isLight && !context.customOverride) {
                res.tintOpacity = (std::max)(res.tintOpacity, 0.08f);
            }
        } else {
            // Neutral wallpaper: strictly zero chroma (<= 0.008 OKLCH).
            res.tint = gamut_map_oklch({ r.targetL, 0.0f, 0.0f });
        }
    }

    if (!context.transparencyEnabled) {
        res.tintOpacity = 1.0f;
        res.luminosityOpacity = 1.0f;
        res.noiseOpacity = 0.0f;
        flags |= kAppearanceTransparencyOff;
    }

    if (kind == MaterialKind::LiquidGlassIos26 || kind == MaterialKind::LiquidGlassIos27) {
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

// C4: motionOptics contract for the future 288 B cbuffer extension (B/C integration step).
// Returns all zeros when an external WUC glint owns the highlight (default 0,0,0,0).
inline LiquidMotionOptics compute_liquid_motion_optics(
    float hover,
    float press,
    bool externalGlintActive) noexcept {
    LiquidMotionOptics out{};
    if (externalGlintActive) {
        return out;
    }
    out.hover = std::clamp(hover, 0.0f, 1.0f);
    out.press = std::clamp(press, 0.0f, 1.0f);
    out.parallaxDip = (out.hover > 0.001f)
        ? appearance_detail::lerpf(kLiquidMotionParallaxMinDip, kLiquidMotionParallaxMaxDip, out.hover)
        : 0.0f;
    out.shaderGlintEnabled = 1.0f;
    return out;
}

} // namespace roundly

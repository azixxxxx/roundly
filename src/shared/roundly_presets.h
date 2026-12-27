#pragma once

#include "roundly_preset_codec.h"
#include "roundly_types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace roundly {

namespace detail {

inline constexpr uint32_t kLegacyAeroReflectionBit = 1u << 0;

inline constexpr float lerpf(float a, float b, float t) noexcept {
    return a + (b - a) * t;
}

inline float srgb_to_linear(float c) noexcept {
    c = std::clamp(c, 0.0f, 1.0f);
    return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

inline float linear_to_srgb(float c) noexcept {
    c = std::clamp(c, 0.0f, 1.0f);
    return (c <= 0.0031308f) ? (c * 12.92f) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
}

inline float lerp_srgb_via_linear(float c0, float c1, float t) noexcept {
    if (t <= 0.0f) return c0;
    if (t >= 1.0f) return c1;
    const float lin = lerpf(srgb_to_linear(c0), srgb_to_linear(c1), t);
    return linear_to_srgb(lin);
}

inline constexpr float eval_quad(float y0, float yMid, float y1, float t) noexcept {
    const float u = 1.0f - t;
    const float ctrl = 2.0f * yMid - 0.5f * (y0 + y1);
    return u * u * y0 + 2.0f * u * t * ctrl + t * t * y1;
}

inline float finite_clamp(float v, float lo, float hi, float fallback) noexcept {
    if (!std::isfinite(v)) {
        return fallback;
    }
    return std::clamp(v, lo, hi);
}

} // namespace detail

// v1.3 liquid-glass (D1): render-boundary normalization for Liquid Glass parameters.
// Keeps old/custom configs finite and inside the preset ranges used by the HLSL optics without
// changing snapshot layout, preset IDs, defaults, or migration semantics. Non-finite inputs
// fall back to neutral mid-range values (edgeWidth 10, sharpness 19, dispersion 0).
inline GlassMaterialParams normalize_liquid_render_optics(GlassMaterialParams m) noexcept {
    const bool isLiquidKind = (m.material == static_cast<uint32_t>(MaterialKind::LiquidGlassIos26)) ||
                              (m.material == static_cast<uint32_t>(MaterialKind::LiquidGlassIos27));
    if (isLiquidKind) {
        m.edgeWidth = detail::finite_clamp(m.edgeWidth, 8.0f, 12.0f, 10.0f);
        m.specularSharpness = detail::finite_clamp(m.specularSharpness, 14.0f, 24.0f, 19.0f);
        m.dispersion = detail::finite_clamp(m.dispersion, 0.0f, 0.55f, 0.0f);
    }
    return m;
}

// Continuous quadratic frost curve across 0..100 without a 50% discontinuity:
// blur: 1.2 -> 4.5 -> 10.0 DIP; refraction: 1.00 -> 0.72 -> 0.32;
// tintOpacity: 0.08 -> 0.18 -> 0.38; dispersion: 0.55 -> 0.30 -> 0.08; saturation: 1.08 -> 1.03 -> 1.00.
inline GlassMaterialParams make_liquid_glass_material(
    uint8_t frostLevel0To100,
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::Auto)) noexcept {
    const uint8_t clampedLevel = (frostLevel0To100 > 100u) ? 100u : frostLevel0To100;
    const float f = static_cast<float>(clampedLevel) / 100.0f;

    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(
        (clampedLevel >= 50u) ? MaterialKind::LiquidGlassIos27 : MaterialKind::LiquidGlassIos26);
    m.preferredTier = preferredTier;
    m.refraction = detail::eval_quad(1.00f, 0.72f, 0.32f, f);
    m.edgeWidth = detail::lerpf(12.0f, 8.0f, f);
    m.dispersion = detail::eval_quad(0.55f, 0.30f, 0.08f, f);
    m.blur = detail::eval_quad(1.2f, 4.5f, 10.0f, f);
    m.saturation = detail::eval_quad(1.08f, 1.03f, 1.00f, f);
    m.smoothK = 0.0f;
    m.tintR = 0x22 / 255.0f;
    m.tintG = 0x30 / 255.0f;
    m.tintB = 0x3D / 255.0f;
    m.tintOpacity = detail::eval_quad(0.08f, 0.18f, 0.38f, f);
    m.rimDarkening = detail::lerpf(0.025f, 0.08f, f);
    m.specularIntensity = detail::lerpf(0.45f, 0.20f, f);
    m.specularSharpness = detail::lerpf(24.0f, 14.0f, f);
    m.fresnel = detail::lerpf(1.00f, 0.60f, f);
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    m.aeroReflections = 0u;
    return normalize_liquid_render_optics(m);
}

inline uint8_t compute_liquid_frost_level(float blur, float tintOpacity) noexcept {
    const float targets[2] = { blur, tintOpacity };
    const float starts[2] = { 1.2f, 0.08f };
    const float mids[2] = { 4.5f, 0.18f };
    const float ends[2] = { 10.0f, 0.38f };
    float bestT = 0.0f;
    for (size_t i = 0; i < 2; ++i) {
        if (!std::isfinite(targets[i])) {
            continue;
        }
        float lo = 0.0f;
        float hi = 1.0f;
        for (int iter = 0; iter < 24; ++iter) {
            const float mid = 0.5f * (lo + hi);
            const float value = detail::eval_quad(starts[i], mids[i], ends[i], mid);
            if (value < targets[i]) lo = mid;
            else hi = mid;
        }
        bestT = (std::max)(bestT, 0.5f * (lo + hi));
    }
    if (!std::isfinite(bestT)) {
        bestT = 0.0f;
    }
    const long percent = std::lround(bestT * 100.0f);
    return static_cast<uint8_t>(std::clamp<long>(percent, 0L, 100L));
}

inline GlassMaterialParams make_material_ios26() noexcept {
    return make_liquid_glass_material(0u, static_cast<uint32_t>(RenderTier::Auto));
}

inline GlassMaterialParams make_material_ios27() noexcept {
    return make_liquid_glass_material(50u, static_cast<uint32_t>(RenderTier::Auto));
}

inline constexpr MaterialId material_id_from_kind(MaterialKind kind) noexcept {
    switch (kind) {
        case MaterialKind::Clear:           return MaterialId::Clear;
        case MaterialKind::Solid:           return MaterialId::Solid;
        case MaterialKind::Acrylic:
        case MaterialKind::Aero7:           return MaterialId::Acrylic;
        case MaterialKind::WindowsBlur:     return MaterialId::Blur;
        case MaterialKind::MicaEmulated:    return MaterialId::Mica;
        case MaterialKind::MicaAltEmulated: return MaterialId::MicaAlt;
        case MaterialKind::LiquidGlassIos26:
        case MaterialKind::LiquidGlassIos27:
        default:                            return MaterialId::LiquidGlass;
    }
}

inline constexpr uint8_t kDefaultLiquidFrostVariant = 28u;

inline GlassMaterialParams make_material(
    MaterialId id,
    uint32_t variant = kVariantDefault,
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::Auto)) noexcept {
    GlassMaterialParams m{};
    m.preferredTier = preferredTier;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    switch (id) {
        case MaterialId::LiquidGlass: {
            const uint8_t frost = (variant <= kLiquidFrostMax) ? static_cast<uint8_t>(variant) : kDefaultLiquidFrostVariant;
            return make_liquid_glass_material(frost, preferredTier);
        }
        case MaterialId::Clear:
            m.material = static_cast<uint32_t>(MaterialKind::Clear);
            m.preferredTier = (preferredTier == static_cast<uint32_t>(RenderTier::Auto))
                ? static_cast<uint32_t>(RenderTier::T0_Static)
                : preferredTier;
            m.saturation = 1.00f;
            return m;
        case MaterialId::Mica:
            m.material = static_cast<uint32_t>(MaterialKind::MicaEmulated);
            m.blur = 0.0f;
            m.saturation = 1.42f;
            m.tintR = 0x2B / 255.0f;
            m.tintG = 0x30 / 255.0f;
            m.tintB = 0x3A / 255.0f;
            m.tintOpacity = 0.56f;
            m.specularIntensity = 0.08f;
            m.specularSharpness = 16.0f;
            m.fresnel = 0.16f;
            return m;
        case MaterialId::MicaAlt:
            m.material = static_cast<uint32_t>(MaterialKind::MicaAltEmulated);
            m.blur = 0.0f;
            m.saturation = 1.48f;
            m.tintR = 0x1B / 255.0f;
            m.tintG = 0x20 / 255.0f;
            m.tintB = 0x28 / 255.0f;
            m.tintOpacity = 0.44f;
            m.specularIntensity = 0.09f;
            m.specularSharpness = 16.0f;
            m.fresnel = 0.18f;
            return m;
        case MaterialId::Blur:
            m.material = static_cast<uint32_t>(MaterialKind::WindowsBlur);
            m.blur = 18.0f;
            m.saturation = 1.12f;
            m.tintR = 0x1E / 255.0f;
            m.tintG = 0x26 / 255.0f;
            m.tintB = 0x32 / 255.0f;
            m.tintOpacity = 0.14f;
            m.specularIntensity = 0.08f;
            m.specularSharpness = 14.0f;
            m.fresnel = 0.16f;
            return m;
        case MaterialId::Solid:
            m.material = static_cast<uint32_t>(MaterialKind::Solid);
            m.blur = 0.0f;
            m.saturation = 1.00f;
            m.tintR = 0x18 / 255.0f;
            m.tintG = 0x1B / 255.0f;
            m.tintB = 0x22 / 255.0f;
            m.tintOpacity = 0.96f;
            return m;
        case MaterialId::Acrylic:
        default:
            m.material = static_cast<uint32_t>(MaterialKind::Acrylic);
            m.blur = 22.0f;
            m.saturation = 1.18f;
            m.tintR = 0x2A / 255.0f;
            m.tintG = 0x31 / 255.0f;
            m.tintB = 0x3C / 255.0f;
            m.tintOpacity = 0.22f;
            m.specularIntensity = 0.10f;
            m.specularSharpness = 16.0f;
            m.fresnel = 0.22f;
            return m;
    }
}

inline GlassMaterialParams make_material_clear(
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::T0_Static)) noexcept {
    return make_material(MaterialId::Clear, kVariantDefault, preferredTier);
}

inline GlassMaterialParams make_material_acrylic(
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::Auto)) noexcept {
    return make_material(MaterialId::Acrylic, kVariantDefault, preferredTier);
}

inline LayoutGeometryParams make_default_layout(LayoutMode mode) noexcept {
    LayoutGeometryParams l{};
    l.mode = static_cast<uint32_t>(mode);
    l.sizeMode = static_cast<uint32_t>(TaskbarSizeMode::Standard);
    l.customThicknessPx = 48.0f;
    l.outerMarginEdge = (mode == LayoutMode::Docked) ? 0.0f : 5.0f;
    l.outerMarginEnds = (mode == LayoutMode::Docked) ? 0.0f : 12.0f;
    l.islandGap = (mode == LayoutMode::ChromebookPill) ? 10.0f : ((mode == LayoutMode::IndividualElements) ? 9.0f : 8.0f);
    l.capsuleCornerRadius = (mode == LayoutMode::ChromebookPill || mode == LayoutMode::IndividualElements)
        ? 999.0f
        : ((mode == LayoutMode::Docked) ? 0.0f : 10.0f);
    l.squircleExp = (mode == LayoutMode::Islands) ? 3.8f : 2.0f;
    l.clickThroughBetweenIslands = 1u;
    l.clickThroughBetweenIcons = 0u;
    l.fittsEdgeExtend = 1u;
    l.styleTrayOverflow = 0u;

    ElementStyleParams defBtn{};
    if (mode == LayoutMode::Islands) {
        defBtn.shape = static_cast<uint32_t>(ElementShapeKind::Squircle);
        defBtn.cornerRadius = 10.0f;
        defBtn.squircleExp = 3.8f;
    } else if (mode == LayoutMode::IndividualElements) {
        defBtn.shape = static_cast<uint32_t>(ElementShapeKind::Circle);
        defBtn.cornerRadius = 999.0f;
        defBtn.squircleExp = 2.0f;
    } else {
        defBtn.shape = static_cast<uint32_t>(ElementShapeKind::Default);
        defBtn.cornerRadius = 0.0f;
        defBtn.squircleExp = 2.0f;
    }
    defBtn.padding = 2.0f;
    defBtn.margin = 2.0f;
    defBtn.showOwnBackdrop = (mode == LayoutMode::IndividualElements) ? 1u : 0u;

    l.startButton = defBtn;
    l.appButtons = defBtn;
    l.trayArea = defBtn;
    l.notificationArea = defBtn;
    if (mode == LayoutMode::IndividualElements) {
        l.trayArea.shape = static_cast<uint32_t>(ElementShapeKind::Capsule);
        l.notificationArea.shape = static_cast<uint32_t>(ElementShapeKind::Capsule);
    }
    return l;
}

inline std::array<StateRuleOverride, 7> make_default_states(
    const GlassMaterialParams& baseMaterial,
    const LayoutGeometryParams& baseLayout) noexcept {
    std::array<StateRuleOverride, 7> states{};

    // MaximizedWindow stays disabled in fresh presets so floating docks do not auto-force Docked.
    states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].enabled = 0u;
    states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].material = baseMaterial;
    states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].layout = make_default_layout(LayoutMode::Docked);

    states[static_cast<size_t>(DynamicStateId::BatterySaver)].enabled = 1u;
    states[static_cast<size_t>(DynamicStateId::BatterySaver)].material =
        make_material_clear(static_cast<uint32_t>(RenderTier::T0_Static));
    states[static_cast<size_t>(DynamicStateId::BatterySaver)].layout = baseLayout;
    states[static_cast<size_t>(DynamicStateId::BatterySaver)].layout.styleTrayOverflow = 0u;

    for (size_t i = 0; i < states.size(); ++i) {
        states[i].layout.styleTrayOverflow = 0u;
    }
    return states;
}

inline RoundlyConfigSnapshot make_material_config(
    MaterialId id,
    LayoutMode mode,
    uint32_t variant = kVariantDefault,
    CompactDockPref compact = CompactDockPref::ThemeDefault,
    bool adaptive = false,
    MotionProfile motionProfile = MotionProfile::Fluid) noexcept {
    RoundlyConfigSnapshot cfg{};
    cfg.protocolVersion = kProtocolVersion;
    cfg.revision = 1u;
    cfg.enabled = 1u;
    cfg.activePresetIndex = encode_preset_schema4(id, variant, compact, adaptive, motionProfile);
    cfg.baseMaterial = make_material(id, variant);
    cfg.baseLayout = make_default_layout(mode);
    const auto defaults = make_default_states(cfg.baseMaterial, cfg.baseLayout);
    for (size_t i = 0; i < defaults.size(); ++i) {
        cfg.states[i] = defaults[i];
    }
    return cfg;
}

inline RoundlyConfigSnapshot make_default_config() noexcept {
    return make_material_config(
        MaterialId::LiquidGlass,
        LayoutMode::Islands,
        kDefaultLiquidFrostVariant,
        CompactDockPref::ThemeDefault,
        false,
        MotionProfile::Fluid);
}

namespace detail {

inline bool approx_eq(float a, float b, float eps = 1e-4f) noexcept {
    return std::fabs(a - b) <= eps;
}

inline uint32_t inherit_u32(uint32_t cur, uint32_t oldTpl, uint32_t newTpl) noexcept {
    return (cur == oldTpl) ? newTpl : cur;
}

inline float inherit_f32(float cur, float oldTpl, float newTpl) noexcept {
    return approx_eq(cur, oldTpl) ? newTpl : cur;
}

inline GlassMaterialParams inherit_material_params(
    const GlassMaterialParams& cur,
    const GlassMaterialParams& oldTpl,
    const GlassMaterialParams& newTpl) noexcept {
    GlassMaterialParams r = cur;
    r.material = inherit_u32(cur.material, oldTpl.material, newTpl.material);
    r.preferredTier = inherit_u32(cur.preferredTier, oldTpl.preferredTier, newTpl.preferredTier);
    r.refraction = inherit_f32(cur.refraction, oldTpl.refraction, newTpl.refraction);
    r.edgeWidth = inherit_f32(cur.edgeWidth, oldTpl.edgeWidth, newTpl.edgeWidth);
    r.dispersion = inherit_f32(cur.dispersion, oldTpl.dispersion, newTpl.dispersion);
    r.blur = inherit_f32(cur.blur, oldTpl.blur, newTpl.blur);
    r.saturation = inherit_f32(cur.saturation, oldTpl.saturation, newTpl.saturation);
    r.smoothK = inherit_f32(cur.smoothK, oldTpl.smoothK, newTpl.smoothK);
    r.tintR = inherit_f32(cur.tintR, oldTpl.tintR, newTpl.tintR);
    r.tintG = inherit_f32(cur.tintG, oldTpl.tintG, newTpl.tintG);
    r.tintB = inherit_f32(cur.tintB, oldTpl.tintB, newTpl.tintB);
    r.tintOpacity = inherit_f32(cur.tintOpacity, oldTpl.tintOpacity, newTpl.tintOpacity);
    r.rimDarkening = inherit_f32(cur.rimDarkening, oldTpl.rimDarkening, newTpl.rimDarkening);
    r.specularIntensity = inherit_f32(cur.specularIntensity, oldTpl.specularIntensity, newTpl.specularIntensity);
    r.specularSharpness = inherit_f32(cur.specularSharpness, oldTpl.specularSharpness, newTpl.specularSharpness);
    r.fresnel = inherit_f32(cur.fresnel, oldTpl.fresnel, newTpl.fresnel);
    r.lightDirX = inherit_f32(cur.lightDirX, oldTpl.lightDirX, newTpl.lightDirX);
    r.lightDirY = inherit_f32(cur.lightDirY, oldTpl.lightDirY, newTpl.lightDirY);
    r.aeroReflections = inherit_u32(cur.aeroReflections, oldTpl.aeroReflections, newTpl.aeroReflections);
    return r;
}

inline ElementStyleParams inherit_element_style(
    const ElementStyleParams& cur,
    const ElementStyleParams& oldTpl,
    const ElementStyleParams& newTpl) noexcept {
    ElementStyleParams r = cur;
    r.shape = inherit_u32(cur.shape, oldTpl.shape, newTpl.shape);
    r.cornerRadius = inherit_f32(cur.cornerRadius, oldTpl.cornerRadius, newTpl.cornerRadius);
    r.squircleExp = inherit_f32(cur.squircleExp, oldTpl.squircleExp, newTpl.squircleExp);
    r.padding = inherit_f32(cur.padding, oldTpl.padding, newTpl.padding);
    r.margin = inherit_f32(cur.margin, oldTpl.margin, newTpl.margin);
    r.showOwnBackdrop = inherit_u32(cur.showOwnBackdrop, oldTpl.showOwnBackdrop, newTpl.showOwnBackdrop);
    return r;
}

inline LayoutGeometryParams inherit_layout_params(
    const LayoutGeometryParams& cur,
    const LayoutGeometryParams& oldTpl,
    const LayoutGeometryParams& newTpl) noexcept {
    LayoutGeometryParams r = cur;
    r.mode = inherit_u32(cur.mode, oldTpl.mode, newTpl.mode);
    r.sizeMode = inherit_u32(cur.sizeMode, oldTpl.sizeMode, newTpl.sizeMode);
    r.customThicknessPx = inherit_f32(cur.customThicknessPx, oldTpl.customThicknessPx, newTpl.customThicknessPx);
    r.outerMarginEdge = inherit_f32(cur.outerMarginEdge, oldTpl.outerMarginEdge, newTpl.outerMarginEdge);
    r.outerMarginEnds = inherit_f32(cur.outerMarginEnds, oldTpl.outerMarginEnds, newTpl.outerMarginEnds);
    r.islandGap = inherit_f32(cur.islandGap, oldTpl.islandGap, newTpl.islandGap);
    r.capsuleCornerRadius = inherit_f32(cur.capsuleCornerRadius, oldTpl.capsuleCornerRadius, newTpl.capsuleCornerRadius);
    r.squircleExp = inherit_f32(cur.squircleExp, oldTpl.squircleExp, newTpl.squircleExp);
    r.clickThroughBetweenIslands = inherit_u32(cur.clickThroughBetweenIslands, oldTpl.clickThroughBetweenIslands, newTpl.clickThroughBetweenIslands);
    r.clickThroughBetweenIcons = inherit_u32(cur.clickThroughBetweenIcons, oldTpl.clickThroughBetweenIcons, newTpl.clickThroughBetweenIcons);
    r.fittsEdgeExtend = inherit_u32(cur.fittsEdgeExtend, oldTpl.fittsEdgeExtend, newTpl.fittsEdgeExtend);
    r.styleTrayOverflow = inherit_u32(cur.styleTrayOverflow, oldTpl.styleTrayOverflow, newTpl.styleTrayOverflow);
    r.startButton = inherit_element_style(cur.startButton, oldTpl.startButton, newTpl.startButton);
    r.appButtons = inherit_element_style(cur.appButtons, oldTpl.appButtons, newTpl.appButtons);
    r.trayArea = inherit_element_style(cur.trayArea, oldTpl.trayArea, newTpl.trayArea);
    r.notificationArea = inherit_element_style(cur.notificationArea, oldTpl.notificationArea, newTpl.notificationArea);
    return r;
}

inline StateRuleOverride make_inherited_state_template(
    DynamicStateId id,
    const GlassMaterialParams& baseMat,
    const LayoutGeometryParams& baseLay) noexcept {
    StateRuleOverride r{};
    if (id == DynamicStateId::MaximizedWindow) {
        r.enabled = 0u;
        r.material = baseMat;
        r.layout = make_default_layout(LayoutMode::Docked);
        r.layout.sizeMode = baseLay.sizeMode;
        r.layout.customThicknessPx = baseLay.customThicknessPx;
        r.layout.clickThroughBetweenIslands = baseLay.clickThroughBetweenIslands;
        r.layout.clickThroughBetweenIcons = baseLay.clickThroughBetweenIcons;
        r.layout.fittsEdgeExtend = baseLay.fittsEdgeExtend;
        r.layout.styleTrayOverflow = 0u;
    } else if (id == DynamicStateId::BatterySaver) {
        r.enabled = 1u;
        r.material = make_material_clear(static_cast<uint32_t>(RenderTier::T0_Static));
        r.layout = baseLay;
        r.layout.styleTrayOverflow = 0u;
    }
    return r;
}

// Per-parameter inheritance contract shared with Settings (K02/K08): a field that
// still equals the previous base-derived template follows the new base; any
// user-customized field is preserved.
inline void sync_inherited_state_rules(
    RoundlyConfigSnapshot& cfg,
    const GlassMaterialParams& oldBaseMat,
    const LayoutGeometryParams& oldBaseLay) noexcept {
    const size_t maxIdx = static_cast<size_t>(DynamicStateId::MaximizedWindow);
    const size_t batIdx = static_cast<size_t>(DynamicStateId::BatterySaver);
    const size_t indices[2] = { maxIdx, batIdx };
    for (size_t idx : indices) {
        const DynamicStateId id = static_cast<DynamicStateId>(idx);
        const StateRuleOverride oldTpl = make_inherited_state_template(id, oldBaseMat, oldBaseLay);
        const StateRuleOverride newTpl = make_inherited_state_template(id, cfg.baseMaterial, cfg.baseLayout);
        const StateRuleOverride cur = cfg.states[idx];
        StateRuleOverride merged{};
        merged.enabled = cur.enabled;
        merged.material = inherit_material_params(cur.material, oldTpl.material, newTpl.material);
        merged.material.aeroReflections &= ~kLegacyAeroReflectionBit;
        merged.layout = inherit_layout_params(cur.layout, oldTpl.layout, newTpl.layout);
        merged.layout.styleTrayOverflow = 0u;
        cfg.states[idx] = merged;
    }
}

} // namespace detail

inline bool validate_material_params(const GlassMaterialParams& m, const char** reason = nullptr) noexcept {
    auto fail = [&](const char* r) {
        if (reason) *reason = r;
        return false;
    };
    auto in_f = [](float v, float lo, float hi) noexcept {
        return std::isfinite(v) && v >= lo && v <= hi;
    };
    if (m.material > static_cast<uint32_t>(MaterialKind::Aero7)) return fail("material enum");
    if (m.preferredTier > static_cast<uint32_t>(RenderTier::T3_LiveExact)) return fail("preferredTier enum");
    if (!in_f(m.refraction, 0.0f, 64.0f)) return fail("refraction");
    if (!in_f(m.edgeWidth, 0.0f, 128.0f)) return fail("edgeWidth");
    if (!in_f(m.dispersion, 0.0f, 64.0f)) return fail("dispersion");
    if (!in_f(m.blur, 0.0f, 128.0f)) return fail("blur");
    if (!in_f(m.saturation, 0.0f, 8.0f)) return fail("saturation");
    if (!in_f(m.smoothK, 0.0f, 64.0f)) return fail("smoothK");
    if (!in_f(m.tintR, 0.0f, 1.0f)) return fail("tintR");
    if (!in_f(m.tintG, 0.0f, 1.0f)) return fail("tintG");
    if (!in_f(m.tintB, 0.0f, 1.0f)) return fail("tintB");
    if (!in_f(m.tintOpacity, 0.0f, 1.0f)) return fail("tintOpacity");
    if (!in_f(m.rimDarkening, 0.0f, 1.0f)) return fail("rimDarkening");
    if (!in_f(m.specularIntensity, 0.0f, 4.0f)) return fail("specularIntensity");
    if (!in_f(m.specularSharpness, 0.0f, 256.0f)) return fail("specularSharpness");
    if (!in_f(m.fresnel, 0.0f, 8.0f)) return fail("fresnel");
    if (!in_f(m.lightDirX, -1.0f, 1.0f)) return fail("lightDirX");
    if (!in_f(m.lightDirY, -1.0f, 1.0f)) return fail("lightDirY");
    return true;
}

inline bool validate_element_style_params(const ElementStyleParams& e, const char** reason = nullptr) noexcept {
    auto fail = [&](const char* r) {
        if (reason) *reason = r;
        return false;
    };
    auto in_f = [](float v, float lo, float hi) noexcept {
        return std::isfinite(v) && v >= lo && v <= hi;
    };
    if (e.shape > static_cast<uint32_t>(ElementShapeKind::Capsule)) return fail("shape enum");
    if (!in_f(e.cornerRadius, 0.0f, 2048.0f)) return fail("cornerRadius");
    if (!in_f(e.squircleExp, 0.0f, 16.0f)) return fail("element squircleExp");
    if (!in_f(e.padding, 0.0f, 128.0f)) return fail("padding");
    if (!in_f(e.margin, 0.0f, 128.0f)) return fail("margin");
    if (e.showOwnBackdrop > 1u) return fail("showOwnBackdrop");
    return true;
}

inline bool validate_layout_params(const LayoutGeometryParams& l, const char** reason = nullptr) noexcept {
    auto fail = [&](const char* r) {
        if (reason) *reason = r;
        return false;
    };
    auto in_f = [](float v, float lo, float hi) noexcept {
        return std::isfinite(v) && v >= lo && v <= hi;
    };
    if (l.mode > static_cast<uint32_t>(LayoutMode::IndividualElements)) return fail("layout mode enum");
    if (l.sizeMode > static_cast<uint32_t>(TaskbarSizeMode::Custom)) return fail("sizeMode enum");
    if (!in_f(l.customThicknessPx, 0.0f, 512.0f)) return fail("customThicknessPx");
    if (!in_f(l.outerMarginEdge, 0.0f, 256.0f)) return fail("outerMarginEdge");
    if (!in_f(l.outerMarginEnds, 0.0f, 512.0f)) return fail("outerMarginEnds");
    if (!in_f(l.islandGap, 0.0f, 256.0f)) return fail("islandGap");
    if (!in_f(l.capsuleCornerRadius, 0.0f, 2048.0f)) return fail("capsuleCornerRadius");
    if (!in_f(l.squircleExp, 0.0f, 16.0f)) return fail("squircleExp");
    if (l.clickThroughBetweenIslands > 1u) return fail("clickThroughBetweenIslands");
    if (l.clickThroughBetweenIcons > 1u) return fail("clickThroughBetweenIcons");
    if (l.fittsEdgeExtend > 1u) return fail("fittsEdgeExtend");
    if (l.styleTrayOverflow > 1u) return fail("styleTrayOverflow");
    if (!validate_element_style_params(l.startButton, reason)) return false;
    if (!validate_element_style_params(l.appButtons, reason)) return false;
    if (!validate_element_style_params(l.trayArea, reason)) return false;
    if (!validate_element_style_params(l.notificationArea, reason)) return false;
    return true;
}

inline bool validate_config_snapshot(const RoundlyConfigSnapshot& cfg, const char** reason = nullptr) noexcept {
    auto fail = [&](const char* r) {
        if (reason) *reason = r;
        return false;
    };
    if (cfg.protocolVersion != kProtocolVersion) return fail("protocolVersion");
    if (cfg.enabled > 1u) return fail("enabled");
    if (preset_schema(cfg.activePresetIndex) <= kPresetSchemaV4 &&
        !is_valid_apply_preset_code(cfg.activePresetIndex)) {
        return fail("activePresetIndex");
    }
    if (!validate_material_params(cfg.baseMaterial, reason)) return false;
    if (!validate_layout_params(cfg.baseLayout, reason)) return false;
    for (size_t i = 0; i < static_cast<size_t>(DynamicStateId::Count); ++i) {
        if (cfg.states[i].enabled > 1u) return fail("state enabled");
        if (!validate_material_params(cfg.states[i].material, reason)) return false;
        if (!validate_layout_params(cfg.states[i].layout, reason)) return false;
    }
    return true;
}

inline void apply_material_selection(
    RoundlyConfigSnapshot& cfg,
    MaterialId id,
    uint32_t variant = kVariantDefault) noexcept {
    const GlassMaterialParams oldMat = cfg.baseMaterial;
    const LayoutGeometryParams oldLay = cfg.baseLayout;
    cfg.activePresetIndex = with_material(cfg.activePresetIndex, id, variant);
    cfg.baseMaterial = make_material(id, variant);
    detail::sync_inherited_state_rules(cfg, oldMat, oldLay);
}

inline void apply_layout_selection(
    RoundlyConfigSnapshot& cfg,
    LayoutMode mode) noexcept {
    const GlassMaterialParams oldMat = cfg.baseMaterial;
    const LayoutGeometryParams oldLay = cfg.baseLayout;
    const LayoutGeometryParams prev = cfg.baseLayout;
    cfg.baseLayout = make_default_layout(mode);
    cfg.baseLayout.sizeMode = prev.sizeMode;
    cfg.baseLayout.customThicknessPx = prev.customThicknessPx;
    cfg.baseLayout.clickThroughBetweenIslands = prev.clickThroughBetweenIslands;
    cfg.baseLayout.clickThroughBetweenIcons = prev.clickThroughBetweenIcons;
    cfg.baseLayout.fittsEdgeExtend = prev.fittsEdgeExtend;
    cfg.baseLayout.styleTrayOverflow = 0u;
    detail::sync_inherited_state_rules(cfg, oldMat, oldLay);
}

namespace detail {

inline bool material_optical_approx_eq(
    const GlassMaterialParams& a,
    const GlassMaterialParams& b,
    bool compareMaterial = true,
    bool compareTier = false,
    bool compareAeroFlags = false) noexcept {
    if (compareMaterial && a.material != b.material) return false;
    if (compareTier && a.preferredTier != b.preferredTier) return false;
    if (compareAeroFlags && a.aeroReflections != b.aeroReflections) return false;
    return approx_eq(a.refraction, b.refraction) &&
           approx_eq(a.edgeWidth, b.edgeWidth) &&
           approx_eq(a.dispersion, b.dispersion) &&
           approx_eq(a.blur, b.blur) &&
           approx_eq(a.saturation, b.saturation) &&
           approx_eq(a.smoothK, b.smoothK) &&
           approx_eq(a.tintR, b.tintR) &&
           approx_eq(a.tintG, b.tintG) &&
           approx_eq(a.tintB, b.tintB) &&
           approx_eq(a.tintOpacity, b.tintOpacity) &&
           approx_eq(a.rimDarkening, b.rimDarkening) &&
           approx_eq(a.specularIntensity, b.specularIntensity) &&
           approx_eq(a.specularSharpness, b.specularSharpness) &&
           approx_eq(a.fresnel, b.fresnel) &&
           approx_eq(a.lightDirX, b.lightDirX) &&
           approx_eq(a.lightDirY, b.lightDirY);
}

inline bool element_style_approx_eq(const ElementStyleParams& a, const ElementStyleParams& b) noexcept {
    return a.shape == b.shape &&
           a.showOwnBackdrop == b.showOwnBackdrop &&
           approx_eq(a.cornerRadius, b.cornerRadius) &&
           approx_eq(a.squircleExp, b.squircleExp) &&
           approx_eq(a.padding, b.padding) &&
           approx_eq(a.margin, b.margin);
}

inline bool layout_approx_eq_flags(
    const LayoutGeometryParams& a,
    const LayoutGeometryParams& b,
    bool compareFlags) noexcept {
    if (compareFlags) {
        if (a.sizeMode != b.sizeMode ||
            !approx_eq(a.customThicknessPx, b.customThicknessPx) ||
            a.clickThroughBetweenIslands != b.clickThroughBetweenIslands ||
            a.clickThroughBetweenIcons != b.clickThroughBetweenIcons ||
            a.fittsEdgeExtend != b.fittsEdgeExtend ||
            a.styleTrayOverflow != b.styleTrayOverflow) {
            return false;
        }
    }
    return a.mode == b.mode &&
           approx_eq(a.outerMarginEdge, b.outerMarginEdge) &&
           approx_eq(a.outerMarginEnds, b.outerMarginEnds) &&
           approx_eq(a.islandGap, b.islandGap) &&
           approx_eq(a.capsuleCornerRadius, b.capsuleCornerRadius) &&
           approx_eq(a.squircleExp, b.squircleExp) &&
           element_style_approx_eq(a.startButton, b.startButton) &&
           element_style_approx_eq(a.appButtons, b.appButtons) &&
           element_style_approx_eq(a.trayArea, b.trayArea) &&
           element_style_approx_eq(a.notificationArea, b.notificationArea);
}

inline bool config_exact_eq(const RoundlyConfigSnapshot& a, const RoundlyConfigSnapshot& b) noexcept {
    if (a.protocolVersion != b.protocolVersion ||
        a.revision != b.revision ||
        a.enabled != b.enabled ||
        a.activePresetIndex != b.activePresetIndex ||
        !material_optical_approx_eq(a.baseMaterial, b.baseMaterial, true, true, true) ||
        !layout_approx_eq_flags(a.baseLayout, b.baseLayout, true)) {
        return false;
    }
    for (size_t i = 0; i < 7; ++i) {
        if (a.states[i].enabled != b.states[i].enabled ||
            !material_optical_approx_eq(a.states[i].material, b.states[i].material, true, true, true) ||
            !layout_approx_eq_flags(a.states[i].layout, b.states[i].layout, true)) {
            return false;
        }
    }
    return true;
}

// Legacy 0a84810 factory materials & layouts (used only to detect unmodified legacy configs during migration).
inline GlassMaterialParams make_legacy0_ios26() noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::LiquidGlassIos26);
    m.preferredTier = static_cast<uint32_t>(RenderTier::Auto);
    m.refraction = 26.0f;
    m.edgeWidth = 20.0f;
    m.dispersion = 3.5f;
    m.blur = 1.5f;
    m.saturation = 1.45f;
    m.smoothK = 6.0f;
    m.tintR = 0.94f;
    m.tintG = 0.96f;
    m.tintB = 1.0f;
    m.tintOpacity = 0.08f;
    m.rimDarkening = 0.0f;
    m.specularIntensity = 0.50f;
    m.specularSharpness = 10.0f;
    m.fresnel = 1.15f;
    m.lightDirX = -0.6f;
    m.lightDirY = -0.8f;
    return m;
}

inline GlassMaterialParams make_legacy0_ios27() noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::LiquidGlassIos27);
    m.preferredTier = static_cast<uint32_t>(RenderTier::Auto);
    m.refraction = 14.0f;
    m.edgeWidth = 14.0f;
    m.dispersion = 1.0f;
    m.blur = 4.0f;
    m.saturation = 1.25f;
    m.smoothK = 4.0f;
    m.tintR = 0.90f;
    m.tintG = 0.93f;
    m.tintB = 0.98f;
    m.tintOpacity = 0.24f;
    m.rimDarkening = 0.28f;
    m.specularIntensity = 0.85f;
    m.specularSharpness = 32.0f;
    m.fresnel = 0.85f;
    m.lightDirX = -0.6f;
    m.lightDirY = -0.8f;
    return m;
}

inline GlassMaterialParams make_legacy0_id2() noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Aero7);
    m.preferredTier = static_cast<uint32_t>(RenderTier::Auto);
    m.edgeWidth = 4.0f;
    m.blur = 7.0f;
    m.saturation = 1.15f;
    m.tintR = 0.45f;
    m.tintG = 0.68f;
    m.tintB = 0.92f;
    m.tintOpacity = 0.32f;
    m.rimDarkening = 0.15f;
    m.specularIntensity = 0.65f;
    m.specularSharpness = 24.0f;
    m.fresnel = 0.35f;
    m.lightDirX = -0.5f;
    m.lightDirY = -0.85f;
    m.aeroReflections = 1u;
    return m;
}

inline GlassMaterialParams make_legacy0_acrylic() noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Acrylic);
    m.preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
    m.blur = 12.0f;
    m.saturation = 1.25f;
    m.tintR = 0.14f;
    m.tintG = 0.15f;
    m.tintB = 0.18f;
    m.tintOpacity = 0.55f;
    m.specularIntensity = 0.2f;
    m.specularSharpness = 8.0f;
    m.fresnel = 0.25f;
    m.lightDirX = -0.5f;
    m.lightDirY = -0.8f;
    return m;
}

inline LayoutGeometryParams make_legacy0_layout(LayoutMode mode) noexcept {
    LayoutGeometryParams l{};
    l.mode = static_cast<uint32_t>(mode);
    l.sizeMode = static_cast<uint32_t>(TaskbarSizeMode::Standard);
    l.customThicknessPx = 48.0f;
    l.outerMarginEdge = (mode == LayoutMode::Docked) ? 0.0f : 5.0f;
    l.outerMarginEnds = (mode == LayoutMode::Docked) ? 0.0f : 12.0f;
    l.islandGap = (mode == LayoutMode::Islands || mode == LayoutMode::IndividualElements) ? 10.0f : 0.0f;
    l.capsuleCornerRadius = (mode == LayoutMode::ChromebookPill) ? 22.0f : 16.0f;
    l.squircleExp = 4.2f;
    l.clickThroughBetweenIslands = 1u;
    l.fittsEdgeExtend = 1u;
    l.styleTrayOverflow = 1u;

    ElementStyleParams defBtn{};
    defBtn.shape = static_cast<uint32_t>(ElementShapeKind::Squircle);
    defBtn.cornerRadius = 10.0f;
    defBtn.squircleExp = 4.2f;
    defBtn.padding = 2.0f;
    defBtn.margin = 2.0f;
    defBtn.showOwnBackdrop = (mode == LayoutMode::IndividualElements) ? 1u : 0u;

    l.startButton = defBtn;
    l.appButtons = defBtn;
    l.trayArea = defBtn;
    l.trayArea.shape = static_cast<uint32_t>(ElementShapeKind::Capsule);
    l.trayArea.cornerRadius = 14.0f;
    l.notificationArea = defBtn;
    return l;
}

inline GlassMaterialParams make_v1001_ios_liquid(float frost) noexcept {
    const float f = std::clamp(frost, 0.0f, 1.0f);
    const float s = f * f * (3.0f - 2.0f * f);
    const float exp085 = (f > 0.0f) ? std::pow(f, 0.85f) : 0.0f;
    const float exp125 = (f > 0.0f) ? std::pow(f, 1.25f) : 0.0f;
    const float exp140 = (f > 0.0f) ? std::pow(f, 1.40f) : 0.0f;
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::LiquidGlassIos26);
    m.preferredTier = static_cast<uint32_t>(RenderTier::Auto);
    m.refraction = 26.0f - 17.0f * s;
    m.edgeWidth = 20.0f - 8.0f * s;
    m.dispersion = 3.20f - 2.85f * exp085;
    m.blur = 1.2f + 14.8f * exp125;
    m.saturation = 1.45f - 0.25f * s;
    m.smoothK = 6.0f - 2.0f * f;
    m.tintR = 0.949f;
    m.tintG = 0.969f;
    m.tintB = 1.0f;
    m.tintOpacity = std::clamp(0.06f + 0.22f * exp140, 0.04f, 0.45f);
    m.rimDarkening = 0.02f + 0.20f * s;
    m.specularIntensity = 0.56f + 0.10f * s;
    m.specularSharpness = 12.0f + 16.0f * s;
    m.fresnel = 1.10f - 0.35f * s;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    return m;
}

inline GlassMaterialParams make_v1001_id1() noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Aero7);
    m.preferredTier = static_cast<uint32_t>(RenderTier::Auto);
    m.edgeWidth = 4.0f;
    m.blur = 8.0f;
    m.saturation = 1.12f;
    m.tintR = 0.353f;
    m.tintG = 0.576f;
    m.tintB = 0.808f;
    m.tintOpacity = 0.30f;
    m.rimDarkening = 0.24f;
    m.specularIntensity = 0.55f;
    m.specularSharpness = 24.0f;
    m.fresnel = 0.32f;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    m.aeroReflections = 1u;
    return m;
}

inline GlassMaterialParams make_v1001_id2(bool light) noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Acrylic);
    m.preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
    m.edgeWidth = 8.0f;
    m.blur = light ? 12.0f : 10.5f;
    m.saturation = light ? 1.22f : 1.32f;
    m.tintR = light ? 0.953f : 0.118f;
    m.tintG = light ? 0.969f : 0.141f;
    m.tintB = light ? 0.996f : 0.200f;
    m.tintOpacity = light ? 0.48f : 0.36f;
    m.rimDarkening = light ? 0.22f : 0.14f;
    m.specularIntensity = light ? 0.36f : 0.44f;
    m.specularSharpness = light ? 16.0f : 18.0f;
    m.fresnel = light ? 0.38f : 0.50f;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    m.aeroReflections = 8u;
    return m;
}

struct LegacyFactoryRgb {
    float r;
    float g;
    float b;
    bool isLight;
};

inline GlassMaterialParams make_v1001_swatch_acrylic(const LegacyFactoryRgb& sw) noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Acrylic);
    m.preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
    m.blur = 14.0f;
    m.saturation = sw.isLight ? 1.14f : 1.28f;
    m.tintR = sw.r;
    m.tintG = sw.g;
    m.tintB = sw.b;
    m.tintOpacity = sw.isLight ? 0.66f : 0.52f;
    m.rimDarkening = sw.isLight ? 0.14f : 0.10f;
    m.specularIntensity = sw.isLight ? 0.20f : 0.28f;
    m.specularSharpness = 12.0f;
    m.fresnel = sw.isLight ? 0.22f : 0.30f;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    return m;
}

inline GlassMaterialParams make_v1001_id4_crystal() noexcept {
    GlassMaterialParams m = make_v1001_ios_liquid(0.0f);
    m.refraction = 22.0f;
    m.edgeWidth = 14.0f;
    m.dispersion = 2.60f;
    m.blur = 1.40f;
    m.saturation = 1.42f;
    m.smoothK = 0.0f;
    m.tintOpacity = 0.08f;
    m.rimDarkening = 0.06f;
    m.specularIntensity = 0.82f;
    m.specularSharpness = 30.0f;
    m.fresnel = 1.18f;
    return m;
}

inline GlassMaterialParams make_v1001_clear(bool light) noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Clear);
    m.preferredTier = static_cast<uint32_t>(RenderTier::T0_Static);
    m.saturation = 1.0f;
    m.tintR = light ? 0.949f : 0.039f;
    m.tintG = light ? 0.957f : 0.047f;
    m.tintB = light ? 0.973f : 0.071f;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    m.aeroReflections = 4u;
    return m;
}

inline GlassMaterialParams make_v1001_acrylic(bool light) noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Acrylic);
    m.preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
    m.blur = 18.0f;
    m.saturation = light ? 1.15f : 1.25f;
    m.tintR = light ? 0.953f : 0.133f;
    m.tintG = light ? 0.961f : 0.145f;
    m.tintB = light ? 0.976f : 0.173f;
    m.tintOpacity = light ? 0.54f : 0.48f;
    m.specularIntensity = light ? 0.18f : 0.24f;
    m.specularSharpness = 10.0f;
    m.fresnel = light ? 0.18f : 0.25f;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    return m;
}

inline LayoutGeometryParams make_v1001_layout(LayoutMode mode) noexcept {
    LayoutGeometryParams l = make_legacy0_layout(mode);
    l.styleTrayOverflow = 0u;
    if (mode == LayoutMode::ChromebookPill) {
        l.outerMarginEnds = 24.0f;
        l.squircleExp = 2.0f;
        l.trayArea.squircleExp = 2.0f;
    }
    if (mode == LayoutMode::IndividualElements) {
        l.startButton.shape = static_cast<uint32_t>(ElementShapeKind::Circle);
        l.startButton.cornerRadius = 20.0f;
        l.startButton.squircleExp = 2.0f;
        l.appButtons = l.startButton;
        l.trayArea.cornerRadius = 20.0f;
        l.trayArea.squircleExp = 2.0f;
        l.notificationArea.shape = static_cast<uint32_t>(ElementShapeKind::Capsule);
        l.notificationArea.cornerRadius = 20.0f;
        l.notificationArea.squircleExp = 2.0f;
    }
    return l;
}

inline float recover_v1001_liquid_frost(float blur) noexcept {
    const float t = std::clamp((blur - 1.2f) / 14.8f, 0.0f, 1.0f);
    return (t > 0.0f) ? std::pow(t, 0.8f) : 0.0f;
}

inline GlassMaterialParams make_legacy_zero_lightdir_clear(
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::T0_Static)) noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Clear);
    m.preferredTier = preferredTier;
    m.saturation = 1.00f;
    return m;
}

inline bool is_old_factory_clear_material(const GlassMaterialParams& m) noexcept {
    if (m.material != static_cast<uint32_t>(MaterialKind::Clear) || !approx_eq(m.tintOpacity, 0.0f)) {
        return false;
    }
    return material_optical_approx_eq(m, make_material_clear(), true, false, false) ||
           material_optical_approx_eq(m, make_legacy_zero_lightdir_clear(), true, false, false) ||
           material_optical_approx_eq(m, make_v1001_clear(false), true, false, false) ||
           material_optical_approx_eq(m, make_v1001_clear(true), true, false, false);
}

inline bool is_old_factory_layout_for_mode(const LayoutGeometryParams& l, LayoutMode mode) noexcept {
    if (layout_approx_eq_flags(l, make_legacy0_layout(mode), false) ||
        layout_approx_eq_flags(l, make_v1001_layout(mode), false)) {
        return true;
    }
    if (mode == LayoutMode::ChromebookPill) {
        LayoutGeometryParams l0 = make_legacy0_layout(LayoutMode::ChromebookPill);
        l0.outerMarginEnds = 24.0f;
        if (layout_approx_eq_flags(l, l0, false)) return true;
    }
    if (mode == LayoutMode::Islands) {
        LayoutGeometryParams l0 = make_legacy0_layout(LayoutMode::Islands);
        l0.islandGap = 14.0f;
        if (layout_approx_eq_flags(l, l0, false)) return true;
        LayoutGeometryParams lv = make_v1001_layout(LayoutMode::Islands);
        lv.capsuleCornerRadius = 14.0f;
        lv.islandGap = 14.0f;
        if (layout_approx_eq_flags(l, lv, false)) return true;
    }
    if (mode == LayoutMode::IndividualElements) {
        LayoutGeometryParams l0 = make_legacy0_layout(LayoutMode::IndividualElements);
        l0.startButton.shape = static_cast<uint32_t>(ElementShapeKind::Circle);
        l0.startButton.cornerRadius = 20.0f;
        l0.appButtons = l0.startButton;
        l0.trayArea.shape = static_cast<uint32_t>(ElementShapeKind::Capsule);
        l0.trayArea.squircleExp = 2.0f;
        l0.notificationArea.shape = static_cast<uint32_t>(ElementShapeKind::Capsule);
        l0.notificationArea.squircleExp = 2.0f;
        l0.notificationArea.cornerRadius = 20.0f;
        if (layout_approx_eq_flags(l, l0, false)) return true;
    }
    return false;
}

inline void sanitize_material_invariants(GlassMaterialParams& m) noexcept {
    if (m.material == static_cast<uint32_t>(MaterialKind::Aero7)) {
        m.material = static_cast<uint32_t>(MaterialKind::Acrylic);
    }
    m.aeroReflections &= ~kLegacyAeroReflectionBit;
}

inline void copy_preserved_layout_prefs(LayoutGeometryParams& dst, const LayoutGeometryParams& src) noexcept {
    dst.sizeMode = src.sizeMode;
    dst.customThicknessPx = src.customThicknessPx;
    dst.clickThroughBetweenIslands = src.clickThroughBetweenIslands;
    dst.clickThroughBetweenIcons = src.clickThroughBetweenIcons;
    dst.fittsEdgeExtend = src.fittsEdgeExtend;
    dst.styleTrayOverflow = 0u;
}

// Legacy v3 Liquid Glass formula used only to detect unmodified v3 configs during migration.
inline GlassMaterialParams make_v3_liquid_glass_material(
    uint8_t frostLevel0To100,
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::Auto)) noexcept {
    const uint8_t clampedLevel = (frostLevel0To100 > 100u) ? 100u : frostLevel0To100;
    const float f = static_cast<float>(clampedLevel) / 100.0f;
    const float s = f * f * (3.0f - 2.0f * f);
    const float blurT = (f > 0.0f) ? std::pow(f, 1.25f) : 0.0f;

    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(
        (clampedLevel >= 50u) ? MaterialKind::LiquidGlassIos27 : MaterialKind::LiquidGlassIos26);
    m.preferredTier = preferredTier;
    m.refraction = lerpf(18.0f, 4.0f, s);
    m.edgeWidth = lerpf(12.0f, 8.0f, s);
    m.dispersion = lerpf(1.60f, 0.12f, s);
    m.blur = lerpf(0.6f, 16.0f, blurT);
    m.saturation = lerpf(1.18f, 1.04f, s);
    m.smoothK = 0.0f;
    m.tintR = lerp_srgb_via_linear(0xD8 / 255.0f, 0x29 / 255.0f, s);
    m.tintG = lerp_srgb_via_linear(0xE9 / 255.0f, 0x37 / 255.0f, s);
    m.tintB = lerp_srgb_via_linear(0xFA / 255.0f, 0x46 / 255.0f, s);
    m.tintOpacity = lerpf(0.075f, 0.58f, s);
    m.rimDarkening = lerpf(0.045f, 0.18f, s);
    m.specularIntensity = lerpf(0.52f, 0.20f, s);
    m.specularSharpness = lerpf(24.0f, 14.0f, s);
    m.fresnel = lerpf(1.10f, 0.62f, s);
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    m.aeroReflections = 0u;
    return m;
}

inline GlassMaterialParams make_v3_id2_material(
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::Auto)) noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Acrylic);
    m.preferredTier = preferredTier;
    m.blur = 13.0f;
    m.saturation = 1.04f;
    m.tintR = 0x20 / 255.0f;
    m.tintG = 0x26 / 255.0f;
    m.tintB = 0x2E / 255.0f;
    m.tintOpacity = 0.64f;
    m.specularIntensity = 0.10f;
    m.specularSharpness = 12.0f;
    m.fresnel = 0.24f;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    return m;
}

inline GlassMaterialParams make_v3_id3_material(
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive)) noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Acrylic);
    m.preferredTier = preferredTier;
    m.blur = 7.5f;
    m.saturation = 1.00f;
    m.tintR = 0x10 / 255.0f;
    m.tintG = 0x17 / 255.0f;
    m.tintB = 0x1E / 255.0f;
    m.tintOpacity = 0.82f;
    m.specularIntensity = 0.08f;
    m.specularSharpness = 12.0f;
    m.fresnel = 0.16f;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    return m;
}

inline GlassMaterialParams make_v3_acrylic(
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive)) noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Acrylic);
    m.preferredTier = preferredTier;
    m.blur = 16.0f;
    m.saturation = 1.06f;
    m.tintR = 0x20 / 255.0f;
    m.tintG = 0x23 / 255.0f;
    m.tintB = 0x29 / 255.0f;
    m.tintOpacity = 0.72f;
    m.specularIntensity = 0.09f;
    m.specularSharpness = 12.0f;
    m.fresnel = 0.20f;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    return m;
}

inline GlassMaterialParams make_v3_id4_material(
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::Auto)) noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::LiquidGlassIos26);
    m.preferredTier = preferredTier;
    m.refraction = 6.0f;
    m.edgeWidth = 10.0f;
    m.dispersion = 0.25f;
    m.blur = 5.0f;
    m.saturation = 1.14f;
    m.tintR = 0x11 / 255.0f;
    m.tintG = 0x1D / 255.0f;
    m.tintB = 0x28 / 255.0f;
    m.tintOpacity = 0.48f;
    m.rimDarkening = 0.08f;
    m.specularIntensity = 0.40f;
    m.specularSharpness = 20.0f;
    m.fresnel = 0.88f;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    return m;
}

inline constexpr std::array<LegacyFactoryRgb, 12> kLegacyFactorySwatches{{
    { 0x1E / 255.0f, 0x1E / 255.0f, 0x2E / 255.0f, false },
    { 0xEF / 255.0f, 0xF1 / 255.0f, 0xF5 / 255.0f, true  },
    { 0x1A / 255.0f, 0x1B / 255.0f, 0x26 / 255.0f, false },
    { 0x2E / 255.0f, 0x34 / 255.0f, 0x40 / 255.0f, false },
    { 0x28 / 255.0f, 0x2A / 255.0f, 0x36 / 255.0f, false },
    { 0x28 / 255.0f, 0x28 / 255.0f, 0x28 / 255.0f, false },
    { 0x19 / 255.0f, 0x17 / 255.0f, 0x24 / 255.0f, false },
    { 0x28 / 255.0f, 0x2C / 255.0f, 0x34 / 255.0f, false },
    { 0x27 / 255.0f, 0x28 / 255.0f, 0x22 / 255.0f, false },
    { 0x2D / 255.0f, 0x35 / 255.0f, 0x3B / 255.0f, false },
    { 0x1F / 255.0f, 0x1F / 255.0f, 0x28 / 255.0f, false },
    { 0x00 / 255.0f, 0x2B / 255.0f, 0x36 / 255.0f, false }
}};

inline bool matches_legacy_swatch_material(const GlassMaterialParams& m, const LegacyFactoryRgb& sw) noexcept {
    GlassMaterialParams v3 = make_v3_id3_material(m.preferredTier);
    v3.tintR = sw.r;
    v3.tintG = sw.g;
    v3.tintB = sw.b;
    v3.tintOpacity = sw.isLight ? 0.84f : 0.82f;
    if (material_optical_approx_eq(m, v3, true, false, false)) {
        return true;
    }
    return material_optical_approx_eq(m, make_v1001_swatch_acrylic(sw), true, false, false);
}

// R14-W4: previous v1.3 Schema v4 factory material recipes (used only to detect unmodified
// configs during migration so they upgrade cleanly instead of flipping to customOverride).
inline GlassMaterialParams make_legacy_v4_r13_material(
    MaterialId id,
    uint32_t variant,
    uint32_t preferredTier) noexcept {
    if (id == MaterialId::LiquidGlass) {
        const uint8_t frost = (variant <= kLiquidFrostMax) ? static_cast<uint8_t>(variant) : 35u;
        const float f = static_cast<float>(frost) / 100.0f;
        GlassMaterialParams m{};
        m.material = static_cast<uint32_t>(
            (frost >= 50u) ? MaterialKind::LiquidGlassIos27 : MaterialKind::LiquidGlassIos26);
        m.preferredTier = preferredTier;
        m.refraction = eval_quad(1.00f, 0.72f, 0.32f, f);
        m.edgeWidth = lerpf(12.0f, 8.0f, f);
        m.dispersion = eval_quad(0.55f, 0.30f, 0.08f, f);
        m.blur = eval_quad(1.2f, 4.5f, 10.0f, f);
        m.saturation = eval_quad(1.08f, 1.03f, 1.00f, f);
        m.smoothK = 0.0f;
        m.tintR = 0x26 / 255.0f;
        m.tintG = 0x31 / 255.0f;
        m.tintB = 0x3B / 255.0f;
        m.tintOpacity = eval_quad(0.08f, 0.18f, 0.38f, f);
        m.rimDarkening = lerpf(0.045f, 0.14f, f);
        m.specularIntensity = lerpf(0.45f, 0.20f, f);
        m.specularSharpness = lerpf(24.0f, 14.0f, f);
        m.fresnel = lerpf(1.00f, 0.60f, f);
        m.lightDirX = -0.52f;
        m.lightDirY = -0.85f;
        m.aeroReflections = 0u;
        return m;
    }
    GlassMaterialParams m{};
    m.preferredTier = preferredTier;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    switch (id) {
        case MaterialId::Clear:
            return make_material(MaterialId::Clear, kVariantDefault, preferredTier);
        case MaterialId::Mica:
            m.material = static_cast<uint32_t>(MaterialKind::MicaEmulated);
            m.blur = 0.0f;
            m.saturation = 1.00f;
            m.tintR = 0x20 / 255.0f;
            m.tintG = 0x20 / 255.0f;
            m.tintB = 0x20 / 255.0f;
            m.tintOpacity = 0.80f;
            m.specularIntensity = 0.08f;
            m.specularSharpness = 16.0f;
            m.fresnel = 0.16f;
            return m;
        case MaterialId::MicaAlt:
            m.material = static_cast<uint32_t>(MaterialKind::MicaAltEmulated);
            m.blur = 0.0f;
            m.saturation = 1.00f;
            m.tintR = 0x12 / 255.0f;
            m.tintG = 0x12 / 255.0f;
            m.tintB = 0x12 / 255.0f;
            m.tintOpacity = 0.55f;
            m.specularIntensity = 0.09f;
            m.specularSharpness = 16.0f;
            m.fresnel = 0.18f;
            return m;
        case MaterialId::Blur:
            m.material = static_cast<uint32_t>(MaterialKind::WindowsBlur);
            m.blur = 14.0f;
            m.saturation = 1.04f;
            m.tintR = 0x20 / 255.0f;
            m.tintG = 0x24 / 255.0f;
            m.tintB = 0x2A / 255.0f;
            m.tintOpacity = 0.18f;
            m.specularIntensity = 0.08f;
            m.specularSharpness = 14.0f;
            m.fresnel = 0.16f;
            return m;
        case MaterialId::Solid:
            m.material = static_cast<uint32_t>(MaterialKind::Solid);
            m.blur = 0.0f;
            m.saturation = 1.00f;
            m.tintR = 0x20 / 255.0f;
            m.tintG = 0x20 / 255.0f;
            m.tintB = 0x20 / 255.0f;
            m.tintOpacity = 0.92f;
            return m;
        case MaterialId::Acrylic:
        default:
            m.material = static_cast<uint32_t>(MaterialKind::Acrylic);
            m.blur = 16.0f;
            m.saturation = 1.06f;
            m.tintR = 0x2C / 255.0f;
            m.tintG = 0x2C / 255.0f;
            m.tintB = 0x2C / 255.0f;
            m.tintOpacity = 0.15f;
            m.specularIntensity = 0.09f;
            m.specularSharpness = 16.0f;
            m.fresnel = 0.20f;
            return m;
    }
}

inline bool upgrade_legacy_v4_r13_material(
    GlassMaterialParams& mat,
    MaterialId id,
    uint32_t variant) noexcept {
    if (id == MaterialId::Clear) {
        return false;
    }
    if (id == MaterialId::LiquidGlass) {
        if (variant > kLiquidFrostMax) {
            return false;
        }
    } else if (variant != kVariantDefault) {
        return false;
    }
    if (!material_optical_approx_eq(
            mat, make_legacy_v4_r13_material(id, variant, mat.preferredTier), true, false, false)) {
        return false;
    }
    mat = make_material(id, variant, mat.preferredTier);
    return true;
}

inline uint32_t preserve_custom_tier(
    uint32_t oldTier,
    uint32_t expectedOldFactoryTier,
    uint32_t targetDefaultTier) noexcept {
    return (oldTier != expectedOldFactoryTier) ? oldTier : targetDefaultTier;
}

inline bool is_manual_non_preset_material_kind(uint32_t mat) noexcept {
    switch (static_cast<MaterialKind>(mat)) {
        case MaterialKind::Clear:
        case MaterialKind::Solid:
        case MaterialKind::WindowsBlur:
        case MaterialKind::MicaEmulated:
        case MaterialKind::MicaAltEmulated:
            return true;
        default:
            return false;
    }
}

} // namespace detail

// Idempotent direct migration from Legacy (schema 0) and Schema 1/2/3 to Schema 4.
// Unknown future schemas (> 4) are left completely untouched.
inline bool migrate_config_snapshot(RoundlyConfigSnapshot& cfg) noexcept {
    const uint32_t preSchema = preset_schema(cfg.activePresetIndex);
    if (preSchema > kPresetSchemaV4) {
        return false;
    }

    const RoundlyConfigSnapshot before = cfg;
    const GlassMaterialParams oldMat = cfg.baseMaterial;

    if (preSchema == kPresetSchemaV4) {
        const DecodedMaterialCode d = decode_material_code(cfg.activePresetIndex);
        // R13 Wave 1B: normalize compact bits to ThemeDefault (inert/reserved).
        cfg.activePresetIndex = encode_preset_schema4(
            d.materialId, d.variant, CompactDockPref::ThemeDefault, d.adaptiveWallpaperColor, d.motionProfile);

        // R14-W4 (Opus B2): upgrade unmodified v1.3 Schema v4 factory configs to the R14-W4
        // recipes so the daemon does not misclassify them as customOverride. Genuinely
        // customized materials (different tint/optics or variant 0xFF) stay untouched.
        if (d.variant != kVariantCustom) {
            const MaterialId id = d.materialId;
            uint32_t legacyVariant = d.variant;
            bool matchesLegacy = detail::material_optical_approx_eq(
                cfg.baseMaterial,
                detail::make_legacy_v4_r13_material(id, legacyVariant, cfg.baseMaterial.preferredTier),
                true, false, false);
            if (!matchesLegacy && id == MaterialId::LiquidGlass &&
                (d.variant == kVariantDefault || d.variant == 35u)) {
                const uint8_t estFrost = compute_liquid_frost_level(
                    cfg.baseMaterial.blur, cfg.baseMaterial.tintOpacity);
                if (estFrost <= kLiquidFrostMax &&
                    detail::material_optical_approx_eq(
                        cfg.baseMaterial,
                        detail::make_legacy_v4_r13_material(id, estFrost, cfg.baseMaterial.preferredTier),
                        true, false, false)) {
                    legacyVariant = estFrost;
                    matchesLegacy = true;
                }
            }
            if (matchesLegacy) {
                cfg.baseMaterial = make_material(id, legacyVariant, cfg.baseMaterial.preferredTier);
            }
        }
        // Keep Schema v4 state-rule legacy upgrade unconditional (1:1 with C# PresetCatalog.MigrateConfigSnapshot):
        // any untouched legacy v1.3 factory material in states[0..6] upgrades cleanly regardless of baseMaterial.
        for (size_t i = 0; i < 7; ++i) {
            GlassMaterialParams& sm = cfg.states[i].material;
            const MaterialId stateId =
                material_id_from_kind(static_cast<MaterialKind>(sm.material));
            const uint32_t stateVariant = (stateId == MaterialId::LiquidGlass)
                ? static_cast<uint32_t>(compute_liquid_frost_level(sm.blur, sm.tintOpacity))
                : kVariantDefault;
            (void)detail::upgrade_legacy_v4_r13_material(sm, stateId, stateVariant);
        }
    } else {
        // R13 Wave 1B: Compact Dock removed. Always write ThemeDefault (0) so no
        // migrated config carries legacy compact bits. Bits 16..17 stay reserved/inert.
        const CompactDockPref newCompactPref = CompactDockPref::ThemeDefault;

        MaterialId targetMaterial = MaterialId::LiquidGlass;
        uint32_t targetVariant = kVariantCustom;

        if (detail::is_manual_non_preset_material_kind(oldMat.material)) {
            targetMaterial = material_id_from_kind(static_cast<MaterialKind>(oldMat.material));
            if (targetMaterial == MaterialId::Clear) {
                if (detail::is_old_factory_clear_material(oldMat)) {
                    const uint32_t tier = detail::preserve_custom_tier(
                        oldMat.preferredTier,
                        static_cast<uint32_t>(RenderTier::T0_Static),
                        static_cast<uint32_t>(RenderTier::T0_Static));
                    cfg.baseMaterial = make_material(MaterialId::Clear, kVariantDefault, tier);
                    targetVariant = kVariantDefault;
                } else if (detail::material_optical_approx_eq(
                               oldMat, make_material(MaterialId::Clear, kVariantDefault, oldMat.preferredTier),
                               true, false, false)) {
                    targetVariant = kVariantDefault;
                } else {
                    targetVariant = kVariantCustom;
                }
            } else {
                const GlassMaterialParams factoryMat = make_material(targetMaterial, kVariantDefault, oldMat.preferredTier);
                const GlassMaterialParams legacyFactoryMat =
                    detail::make_legacy_v4_r13_material(targetMaterial, kVariantDefault, oldMat.preferredTier);
                if (detail::material_optical_approx_eq(oldMat, factoryMat, true, false, false) ||
                    detail::material_optical_approx_eq(oldMat, legacyFactoryMat, true, false, false)) {
                    cfg.baseMaterial = make_material(targetMaterial, kVariantDefault, oldMat.preferredTier);
                    targetVariant = kVariantDefault;
                } else {
                    targetVariant = kVariantCustom;
                }
            }
        } else if (preSchema == kPresetSchemaLegacy) {
            if (cfg.activePresetIndex <= 7u) {
                const uint32_t rawIdx = cfg.activePresetIndex;
                GlassMaterialParams expectedOldMat{};
                uint32_t defaultFactoryVariant = kVariantDefault;
                switch (rawIdx) {
                    case 0u:
                        targetMaterial = MaterialId::LiquidGlass;
                        defaultFactoryVariant = 0u;
                        expectedOldMat = detail::make_legacy0_ios26();
                        break;
                    case 1u:
                        targetMaterial = MaterialId::LiquidGlass;
                        defaultFactoryVariant = 100u;
                        expectedOldMat = detail::make_legacy0_ios27();
                        break;
                    case 2u:
                        targetMaterial = MaterialId::Acrylic;
                        expectedOldMat = detail::make_legacy0_id2();
                        break;
                    case 3u:
                        targetMaterial = MaterialId::Acrylic;
                        expectedOldMat = detail::make_legacy0_ios27();
                        break;
                    case 4u:
                    case 7u:
                    default:
                        targetMaterial = MaterialId::Acrylic;
                        expectedOldMat = detail::make_legacy0_acrylic();
                        break;
                    case 5u:
                        targetMaterial = MaterialId::LiquidGlass;
                        defaultFactoryVariant = 0u;
                        expectedOldMat = detail::make_legacy0_ios26();
                        break;
                    case 6u:
                        targetMaterial = MaterialId::Clear;
                        expectedOldMat = make_material_clear(static_cast<uint32_t>(RenderTier::T0_Static));
                        break;
                }

                if (detail::material_optical_approx_eq(oldMat, expectedOldMat, true, false, false)) {
                    const uint32_t tier = detail::preserve_custom_tier(
                        oldMat.preferredTier,
                        expectedOldMat.preferredTier,
                        static_cast<uint32_t>(RenderTier::Auto));
                    cfg.baseMaterial = make_material(targetMaterial, defaultFactoryVariant, tier);
                    targetVariant = defaultFactoryVariant;
                } else {
                    targetVariant = kVariantCustom;
                }
            } else {
                const DecodedMaterialCode decoded = decode_material_code(cfg.activePresetIndex);
                targetMaterial = decoded.materialId;
                targetVariant = kVariantCustom;
            }
        } else {
            // Schema 1, 2, or 3 -> Schema 4
            const uint32_t rawLow = cfg.activePresetIndex & kPresetThemeIdMask;
            const uint32_t savedVariant = (cfg.activePresetIndex >> kPresetVariantShift) & 0xFFu;

            if (rawLow == 0u) {
                targetMaterial = MaterialId::LiquidGlass;
                if (savedVariant <= kLiquidFrostMax &&
                    (detail::material_optical_approx_eq(
                         oldMat,
                         make_liquid_glass_material(static_cast<uint8_t>(savedVariant), oldMat.preferredTier),
                         true, false, false) ||
                     detail::material_optical_approx_eq(
                         oldMat,
                         detail::make_legacy_v4_r13_material(
                             MaterialId::LiquidGlass, savedVariant, oldMat.preferredTier),
                         true, false, false))) {
                    const uint32_t tier = detail::preserve_custom_tier(
                        oldMat.preferredTier,
                        static_cast<uint32_t>(RenderTier::Auto),
                        static_cast<uint32_t>(RenderTier::Auto));
                    cfg.baseMaterial = make_liquid_glass_material(static_cast<uint8_t>(savedVariant), tier);
                    targetVariant = savedVariant;
                } else if (savedVariant <= kLiquidFrostMax &&
                           detail::material_optical_approx_eq(
                               oldMat,
                               detail::make_v3_liquid_glass_material(
                                   static_cast<uint8_t>(savedVariant), oldMat.preferredTier),
                               true, false, false)) {
                    targetVariant = savedVariant;
                    const uint32_t tier = detail::preserve_custom_tier(
                        oldMat.preferredTier,
                        static_cast<uint32_t>(RenderTier::Auto),
                        static_cast<uint32_t>(RenderTier::Auto));
                    cfg.baseMaterial = make_liquid_glass_material(static_cast<uint8_t>(savedVariant), tier);
                } else {
                    const float estFrost = detail::recover_v1001_liquid_frost(oldMat.blur);
                    const GlassMaterialParams v1001Mat = detail::make_v1001_ios_liquid(estFrost);
                    if (detail::material_optical_approx_eq(oldMat, v1001Mat, true, false, false)) {
                        const long rounded = std::lround(estFrost * 100.0f);
                        targetVariant = static_cast<uint32_t>(std::clamp<long>(rounded, 0L, 100L));
                        const uint32_t tier = detail::preserve_custom_tier(
                            oldMat.preferredTier,
                            v1001Mat.preferredTier,
                            static_cast<uint32_t>(RenderTier::Auto));
                        cfg.baseMaterial = make_liquid_glass_material(static_cast<uint8_t>(targetVariant), tier);
                    } else if (detail::material_optical_approx_eq(oldMat, detail::make_legacy0_ios26(), true, false, false)) {
                        targetVariant = 0u;
                        const uint32_t tier = detail::preserve_custom_tier(
                            oldMat.preferredTier,
                            detail::make_legacy0_ios26().preferredTier,
                            static_cast<uint32_t>(RenderTier::Auto));
                        cfg.baseMaterial = make_liquid_glass_material(0u, tier);
                    } else if (detail::material_optical_approx_eq(oldMat, detail::make_legacy0_ios27(), true, false, false)) {
                        targetVariant = 100u;
                        const uint32_t tier = detail::preserve_custom_tier(
                            oldMat.preferredTier,
                            detail::make_legacy0_ios27().preferredTier,
                            static_cast<uint32_t>(RenderTier::Auto));
                        cfg.baseMaterial = make_liquid_glass_material(100u, tier);
                    } else {
                        targetVariant = kVariantCustom;
                    }
                }
            } else if (rawLow == 1u) {
                targetMaterial = MaterialId::Acrylic;
                const GlassMaterialParams vAero = detail::make_v1001_id1();
                const GlassMaterialParams lAero = detail::make_legacy0_id2();
                const GlassMaterialParams r13Acrylic =
                    detail::make_legacy_v4_r13_material(MaterialId::Acrylic, kVariantDefault, oldMat.preferredTier);
                if (detail::material_optical_approx_eq(oldMat, vAero, true, false, false) ||
                    detail::material_optical_approx_eq(oldMat, lAero, true, false, false) ||
                    detail::material_optical_approx_eq(oldMat, r13Acrylic, true, false, false)) {
                    const uint32_t tier = detail::preserve_custom_tier(
                        oldMat.preferredTier,
                        static_cast<uint32_t>(RenderTier::Auto),
                        static_cast<uint32_t>(RenderTier::Auto));
                    cfg.baseMaterial = make_material(MaterialId::Acrylic, kVariantDefault, tier);
                    targetVariant = kVariantDefault;
                } else {
                    targetVariant = kVariantCustom;
                }
            } else if (rawLow == 2u) {
                targetMaterial = MaterialId::Acrylic;
                if (detail::material_optical_approx_eq(
                        oldMat, make_material(MaterialId::Acrylic, kVariantDefault, oldMat.preferredTier),
                        true, false, false)) {
                    targetVariant = kVariantDefault;
                } else if (detail::material_optical_approx_eq(
                               oldMat,
                               detail::make_legacy_v4_r13_material(
                                   MaterialId::Acrylic, kVariantDefault, oldMat.preferredTier),
                               true, false, false)) {
                    const uint32_t tier = detail::preserve_custom_tier(
                        oldMat.preferredTier,
                        static_cast<uint32_t>(RenderTier::Auto),
                        static_cast<uint32_t>(RenderTier::Auto));
                    cfg.baseMaterial = make_material(MaterialId::Acrylic, kVariantDefault, tier);
                    targetVariant = kVariantDefault;
                } else if (detail::material_optical_approx_eq(
                               oldMat, detail::make_v3_id2_material(oldMat.preferredTier), true, false, false)) {
                    const uint32_t tier = detail::preserve_custom_tier(
                        oldMat.preferredTier,
                        static_cast<uint32_t>(RenderTier::Auto),
                        static_cast<uint32_t>(RenderTier::Auto));
                    cfg.baseMaterial = make_material(MaterialId::Acrylic, kVariantDefault, tier);
                    targetVariant = kVariantDefault;
                } else if (detail::material_optical_approx_eq(oldMat, detail::make_v1001_id2(false), true, false, false) ||
                           detail::material_optical_approx_eq(oldMat, detail::make_v1001_id2(true), true, false, false)) {
                    const uint32_t tier = detail::preserve_custom_tier(
                        oldMat.preferredTier,
                        static_cast<uint32_t>(RenderTier::T1_CompositionLive),
                        static_cast<uint32_t>(RenderTier::Auto));
                    cfg.baseMaterial = make_material(MaterialId::Acrylic, kVariantDefault, tier);
                    targetVariant = kVariantDefault;
                } else {
                    targetVariant = kVariantCustom;
                }
            } else if (rawLow == 3u) {
                targetMaterial = MaterialId::Acrylic;
                bool matchedFactory = false;
                uint32_t factoryTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);

                if (detail::material_optical_approx_eq(
                        oldMat, make_material(MaterialId::Acrylic, kVariantDefault, oldMat.preferredTier),
                        true, false, false)) {
                    targetVariant = kVariantDefault;
                    matchedFactory = true;
                } else if (detail::material_optical_approx_eq(
                               oldMat,
                               detail::make_legacy_v4_r13_material(
                                   MaterialId::Acrylic, kVariantDefault, oldMat.preferredTier),
                               true, false, false)) {
                    matchedFactory = true;
                    const uint32_t tier = detail::preserve_custom_tier(
                        oldMat.preferredTier, factoryTier, static_cast<uint32_t>(RenderTier::Auto));
                    cfg.baseMaterial = make_material(MaterialId::Acrylic, kVariantDefault, tier);
                    targetVariant = kVariantDefault;
                } else if (detail::material_optical_approx_eq(
                               oldMat, detail::make_v3_id3_material(oldMat.preferredTier), true, false, false)) {
                    matchedFactory = true;
                    const uint32_t tier = detail::preserve_custom_tier(
                        oldMat.preferredTier, factoryTier, static_cast<uint32_t>(RenderTier::Auto));
                    cfg.baseMaterial = make_material(MaterialId::Acrylic, kVariantDefault, tier);
                    targetVariant = kVariantDefault;
                } else {
                    for (const auto& sw : detail::kLegacyFactorySwatches) {
                        if (detail::matches_legacy_swatch_material(oldMat, sw)) {
                            matchedFactory = true;
                            const uint32_t tier = detail::preserve_custom_tier(
                                oldMat.preferredTier, factoryTier, static_cast<uint32_t>(RenderTier::Auto));
                            cfg.baseMaterial = make_material(MaterialId::Acrylic, kVariantDefault, tier);
                            targetVariant = kVariantDefault;
                            break;
                        }
                    }
                    if (!matchedFactory &&
                        detail::material_optical_approx_eq(oldMat, detail::make_legacy0_acrylic(), true, false, false)) {
                        matchedFactory = true;
                        const uint32_t tier = detail::preserve_custom_tier(
                            oldMat.preferredTier, factoryTier, static_cast<uint32_t>(RenderTier::Auto));
                        cfg.baseMaterial = make_material(MaterialId::Acrylic, kVariantDefault, tier);
                        targetVariant = kVariantDefault;
                    }
                }
                if (!matchedFactory) {
                    targetVariant = kVariantCustom;
                }
            } else if (rawLow == 4u) {
                targetMaterial = MaterialId::LiquidGlass;
                if (detail::material_optical_approx_eq(
                        oldMat, make_liquid_glass_material(0u, oldMat.preferredTier), true, false, false)) {
                    targetVariant = 0u;
                } else if (detail::material_optical_approx_eq(
                               oldMat,
                               detail::make_legacy_v4_r13_material(
                                   MaterialId::LiquidGlass, 0u, oldMat.preferredTier),
                               true, false, false)) {
                    const uint32_t tier = detail::preserve_custom_tier(
                        oldMat.preferredTier,
                        static_cast<uint32_t>(RenderTier::Auto),
                        static_cast<uint32_t>(RenderTier::Auto));
                    cfg.baseMaterial = make_liquid_glass_material(0u, tier);
                    targetVariant = 0u;
                } else if (detail::material_optical_approx_eq(
                               oldMat, detail::make_v3_id4_material(oldMat.preferredTier), true, false, false) ||
                           detail::material_optical_approx_eq(
                               oldMat, detail::make_v1001_id4_crystal(), true, false, false) ||
                           detail::material_optical_approx_eq(
                               oldMat, detail::make_legacy0_ios26(), true, false, false)) {
                    const uint32_t tier = detail::preserve_custom_tier(
                        oldMat.preferredTier,
                        static_cast<uint32_t>(RenderTier::Auto),
                        static_cast<uint32_t>(RenderTier::Auto));
                    cfg.baseMaterial = make_liquid_glass_material(0u, tier);
                    targetVariant = 0u;
                } else {
                    targetVariant = kVariantCustom;
                }
            } else if (rawLow == 5u) {
                targetMaterial = MaterialId::Clear;
                targetVariant = kVariantCustom;
            } else if (rawLow == 6u) {
                targetMaterial = MaterialId::Acrylic;
                const uint32_t oldT1 = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
                if (detail::material_optical_approx_eq(
                        oldMat, make_material(MaterialId::Acrylic, kVariantDefault, oldMat.preferredTier),
                        true, false, false) ||
                    detail::material_optical_approx_eq(
                        oldMat,
                        detail::make_legacy_v4_r13_material(MaterialId::Acrylic, kVariantDefault, oldMat.preferredTier),
                        true, false, false)) {
                    if (!detail::material_optical_approx_eq(
                            oldMat, make_material(MaterialId::Acrylic, kVariantDefault, oldMat.preferredTier),
                            true, false, false)) {
                        const uint32_t tier = detail::preserve_custom_tier(
                            oldMat.preferredTier, oldT1, static_cast<uint32_t>(RenderTier::Auto));
                        cfg.baseMaterial = make_material(MaterialId::Acrylic, kVariantDefault, tier);
                    }
                    targetVariant = kVariantDefault;
                } else if (detail::material_optical_approx_eq(
                               oldMat, detail::make_v3_acrylic(oldMat.preferredTier), true, false, false) ||
                           detail::material_optical_approx_eq(
                               oldMat, detail::make_v1001_acrylic(false), true, false, false) ||
                           detail::material_optical_approx_eq(
                               oldMat, detail::make_v1001_acrylic(true), true, false, false) ||
                           detail::material_optical_approx_eq(
                               oldMat, detail::make_legacy0_acrylic(), true, false, false)) {
                    const uint32_t tier = detail::preserve_custom_tier(
                        oldMat.preferredTier, oldT1, static_cast<uint32_t>(RenderTier::Auto));
                    cfg.baseMaterial = make_material(MaterialId::Acrylic, kVariantDefault, tier);
                    targetVariant = kVariantDefault;
                } else {
                    targetVariant = kVariantCustom;
                }
            } else {
                targetMaterial = material_id_from_kind(static_cast<MaterialKind>(oldMat.material));
                targetVariant = kVariantCustom;
            }
        }

        cfg.activePresetIndex = encode_preset_schema4(
            targetMaterial,
            targetVariant,
            newCompactPref,
            false);
    }

    // Preserve saved baseLayout and all 7 StateRuleOverrides; only enforce global safety invariants.
    cfg.baseLayout.styleTrayOverflow = 0u;
    detail::sanitize_material_invariants(cfg.baseMaterial);
    for (size_t i = 0; i < 7; ++i) {
        cfg.states[i].layout.styleTrayOverflow = 0u;
        detail::sanitize_material_invariants(cfg.states[i].material);
    }

    return !detail::config_exact_eq(before, cfg);
}

} // namespace roundly

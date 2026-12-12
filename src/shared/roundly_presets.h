#pragma once

#include "roundly_preset_codec.h"
#include "roundly_types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace roundly {

struct LinuxPaletteTint {
    float r;
    float g;
    float b;
    bool isLight;
};

inline constexpr std::array<LinuxPaletteTint, 12> kLinuxPaletteTints{{
    { 0x1E / 255.0f, 0x1E / 255.0f, 0x2E / 255.0f, false }, // 0: Catppuccin Mocha
    { 0xEF / 255.0f, 0xF1 / 255.0f, 0xF5 / 255.0f, true  }, // 1: Catppuccin Latte
    { 0x1A / 255.0f, 0x1B / 255.0f, 0x26 / 255.0f, false }, // 2: Tokyo Night
    { 0x2E / 255.0f, 0x34 / 255.0f, 0x40 / 255.0f, false }, // 3: Nord Polar Night
    { 0x28 / 255.0f, 0x2A / 255.0f, 0x36 / 255.0f, false }, // 4: Dracula
    { 0x28 / 255.0f, 0x28 / 255.0f, 0x28 / 255.0f, false }, // 5: Gruvbox Dark
    { 0x19 / 255.0f, 0x17 / 255.0f, 0x24 / 255.0f, false }, // 6: Rose Pine
    { 0x28 / 255.0f, 0x2C / 255.0f, 0x34 / 255.0f, false }, // 7: One Dark
    { 0x27 / 255.0f, 0x28 / 255.0f, 0x22 / 255.0f, false }, // 8: Monokai Classic
    { 0x2D / 255.0f, 0x35 / 255.0f, 0x3B / 255.0f, false }, // 9: Everforest Dark
    { 0x1F / 255.0f, 0x1F / 255.0f, 0x28 / 255.0f, false }, // 10: Kanagawa Wave
    { 0x00 / 255.0f, 0x2B / 255.0f, 0x36 / 255.0f, false }  // 11: Solarized Dark
}};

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

} // namespace detail

inline GlassMaterialParams make_liquid_glass_material(
    uint8_t frostLevel0To100,
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::Auto)) noexcept {
    const uint8_t clampedLevel = (frostLevel0To100 > 100u) ? 100u : frostLevel0To100;
    const float f = static_cast<float>(clampedLevel) / 100.0f;
    const float s = f * f * (3.0f - 2.0f * f);
    const float blurT = (f > 0.0f) ? std::pow(f, 1.25f) : 0.0f;

    constexpr float kClearR = 0xD8 / 255.0f;
    constexpr float kClearG = 0xE9 / 255.0f;
    constexpr float kClearB = 0xFA / 255.0f;
    constexpr float kFrostR = 0x29 / 255.0f;
    constexpr float kFrostG = 0x37 / 255.0f;
    constexpr float kFrostB = 0x46 / 255.0f;

    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(
        (clampedLevel >= 50u) ? MaterialKind::LiquidGlassIos27 : MaterialKind::LiquidGlassIos26);
    m.preferredTier = preferredTier;
    m.refraction = detail::lerpf(18.0f, 4.0f, s);
    m.edgeWidth = detail::lerpf(12.0f, 8.0f, s);
    m.dispersion = detail::lerpf(1.60f, 0.12f, s);
    m.blur = detail::lerpf(0.6f, 16.0f, blurT);
    m.saturation = detail::lerpf(1.18f, 1.04f, s);
    m.smoothK = 0.0f;
    m.tintR = detail::lerp_srgb_via_linear(kClearR, kFrostR, s);
    m.tintG = detail::lerp_srgb_via_linear(kClearG, kFrostG, s);
    m.tintB = detail::lerp_srgb_via_linear(kClearB, kFrostB, s);
    m.tintOpacity = detail::lerpf(0.075f, 0.58f, s);
    m.rimDarkening = detail::lerpf(0.045f, 0.18f, s);
    m.specularIntensity = detail::lerpf(0.52f, 0.20f, s);
    m.specularSharpness = detail::lerpf(24.0f, 14.0f, s);
    m.fresnel = detail::lerpf(1.10f, 0.62f, s);
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    m.aeroReflections = 0u;
    return m;
}

inline GlassMaterialParams make_material_ios26() noexcept {
    return make_liquid_glass_material(0u, static_cast<uint32_t>(RenderTier::Auto));
}

inline GlassMaterialParams make_material_ios27() noexcept {
    return make_liquid_glass_material(50u, static_cast<uint32_t>(RenderTier::Auto));
}

inline GlassMaterialParams make_material_chromeos_pill(
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::Auto)) noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Acrylic);
    m.preferredTier = preferredTier;
    m.refraction = 0.0f;
    m.edgeWidth = 0.0f;
    m.dispersion = 0.0f;
    m.blur = 13.0f;
    m.saturation = 1.04f;
    m.smoothK = 0.0f;
    m.tintR = 0x20 / 255.0f;
    m.tintG = 0x26 / 255.0f;
    m.tintB = 0x2E / 255.0f;
    m.tintOpacity = 0.64f;
    m.rimDarkening = 0.0f;
    m.specularIntensity = 0.10f;
    m.specularSharpness = 12.0f;
    m.fresnel = 0.24f;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    m.aeroReflections = 0u;
    return m;
}

inline GlassMaterialParams make_material_linux_islands(
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive)) noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Acrylic);
    m.preferredTier = preferredTier;
    m.refraction = 0.0f;
    m.edgeWidth = 0.0f;
    m.dispersion = 0.0f;
    m.blur = 7.5f;
    m.saturation = 1.00f;
    m.smoothK = 0.0f;
    m.tintR = 0x10 / 255.0f;
    m.tintG = 0x17 / 255.0f;
    m.tintB = 0x1E / 255.0f;
    m.tintOpacity = 0.82f;
    m.rimDarkening = 0.0f;
    m.specularIntensity = 0.08f;
    m.specularSharpness = 12.0f;
    m.fresnel = 0.16f;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    m.aeroReflections = 0u;
    return m;
}

inline GlassMaterialParams make_linux_palette_material(
    uint32_t paletteIndex,
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive)) noexcept {
    const LinuxPaletteTint& pal = kLinuxPaletteTints[(paletteIndex < kLinuxPaletteTints.size()) ? paletteIndex : 0u];
    GlassMaterialParams m = make_material_linux_islands(preferredTier);
    m.tintR = pal.r;
    m.tintG = pal.g;
    m.tintB = pal.b;
    m.tintOpacity = pal.isLight ? 0.84f : 0.82f;
    return m;
}

inline GlassMaterialParams make_material_linux_circles(
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::Auto)) noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::LiquidGlassIos26);
    m.preferredTier = preferredTier;
    m.refraction = 6.0f;
    m.edgeWidth = 10.0f;
    m.dispersion = 0.25f;
    m.blur = 5.0f;
    m.saturation = 1.14f;
    m.smoothK = 0.0f;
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
    m.aeroReflections = 0u;
    return m;
}

inline GlassMaterialParams make_material_clear(
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::T0_Static)) noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Clear);
    m.preferredTier = preferredTier;
    m.saturation = 1.00f;
    m.tintR = 0.0f;
    m.tintG = 0.0f;
    m.tintB = 0.0f;
    m.tintOpacity = 0.0f;
    return m;
}

inline GlassMaterialParams make_material_acrylic(
    uint32_t preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive)) noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Acrylic);
    m.preferredTier = preferredTier;
    m.refraction = 0.0f;
    m.edgeWidth = 0.0f;
    m.dispersion = 0.0f;
    m.blur = 16.0f;
    m.saturation = 1.06f;
    m.smoothK = 0.0f;
    m.tintR = 0x20 / 255.0f;
    m.tintG = 0x23 / 255.0f;
    m.tintB = 0x29 / 255.0f;
    m.tintOpacity = 0.72f;
    m.rimDarkening = 0.0f;
    m.specularIntensity = 0.09f;
    m.specularSharpness = 12.0f;
    m.fresnel = 0.20f;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    m.aeroReflections = 0u;
    return m;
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

inline LayoutGeometryParams make_theme_layout(uint32_t themeId) noexcept {
    const uint32_t id = sanitize_theme_id(themeId);
    switch (static_cast<ThemeId>(id)) {
        case ThemeId::LiquidGlass: {
            return make_default_layout(LayoutMode::Islands);
        }
        case ThemeId::ChromeOsPill: {
            return make_default_layout(LayoutMode::ChromebookPill);
        }
        case ThemeId::LinuxIslands: {
            LayoutGeometryParams l = make_default_layout(LayoutMode::Islands);
            l.capsuleCornerRadius = 7.0f;
            l.squircleExp = 4.5f;
            l.islandGap = 9.0f;
            l.startButton.shape = static_cast<uint32_t>(ElementShapeKind::Squircle);
            l.startButton.cornerRadius = 7.0f;
            l.startButton.squircleExp = 4.5f;
            l.appButtons = l.startButton;
            l.trayArea = l.startButton;
            l.notificationArea = l.startButton;
            return l;
        }
        case ThemeId::LinuxCircles: {
            return make_default_layout(LayoutMode::IndividualElements);
        }
        case ThemeId::ClearMinimal: {
            return make_default_layout(LayoutMode::Docked);
        }
        case ThemeId::FluentAcrylic:
        default: {
            LayoutGeometryParams l = make_default_layout(LayoutMode::ChromebookPill);
            l.capsuleCornerRadius = 9.0f;
            l.squircleExp = 3.2f;
            l.islandGap = 12.0f;
            l.startButton.shape = static_cast<uint32_t>(ElementShapeKind::Default);
            l.startButton.cornerRadius = 9.0f;
            l.startButton.squircleExp = 3.2f;
            l.appButtons = l.startButton;
            l.trayArea = l.startButton;
            l.notificationArea = l.startButton;
            return l;
        }
    }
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

inline RoundlyConfigSnapshot make_preset_config(
    uint32_t themeIdOrCode,
    uint32_t variantOverride = 0xFFFFFFFFu) noexcept {
    RoundlyConfigSnapshot cfg{};
    cfg.protocolVersion = kProtocolVersion;
    cfg.revision = 1u;
    cfg.enabled = 1u;

    const bool hasSchema = (themeIdOrCode >> kPresetSchemaShift) != 0u;
    const DecodedPresetCode decoded = decode_preset_code(themeIdOrCode);
    const uint32_t themeId = hasSchema ? decoded.themeId : sanitize_theme_id(themeIdOrCode);
    const uint32_t variant = (variantOverride != 0xFFFFFFFFu)
        ? (variantOverride & 0xFFu)
        : (hasSchema ? decoded.variant : kVariantDefault);
    const CompactDockPref compactPref = hasSchema ? decoded.compactPref : CompactDockPref::ThemeDefault;

    cfg.activePresetIndex = encode_preset_schema3(themeId, variant, compactPref);

    switch (static_cast<ThemeId>(themeId)) {
        case ThemeId::LiquidGlass: {
            const uint8_t frost = (variant <= kLiquidFrostMax) ? static_cast<uint8_t>(variant) : 0u;
            cfg.baseMaterial = make_liquid_glass_material(frost, static_cast<uint32_t>(RenderTier::Auto));
            break;
        }
        case ThemeId::ChromeOsPill:
            cfg.baseMaterial = make_material_chromeos_pill(static_cast<uint32_t>(RenderTier::Auto));
            break;
        case ThemeId::LinuxIslands:
            cfg.baseMaterial = (variant >= 1u && variant < kLinuxPaletteTints.size())
                ? make_linux_palette_material(variant, static_cast<uint32_t>(RenderTier::T1_CompositionLive))
                : make_material_linux_islands(static_cast<uint32_t>(RenderTier::T1_CompositionLive));
            break;
        case ThemeId::LinuxCircles:
            cfg.baseMaterial = make_material_linux_circles(static_cast<uint32_t>(RenderTier::Auto));
            break;
        case ThemeId::ClearMinimal:
            cfg.baseMaterial = make_material_clear(static_cast<uint32_t>(RenderTier::T0_Static));
            break;
        case ThemeId::FluentAcrylic:
        default:
            cfg.baseMaterial = make_material_acrylic(static_cast<uint32_t>(RenderTier::T1_CompositionLive));
            break;
    }

    cfg.baseLayout = make_theme_layout(themeId);
    const auto defaults = make_default_states(cfg.baseMaterial, cfg.baseLayout);
    for (size_t i = 0; i < defaults.size(); ++i) {
        cfg.states[i] = defaults[i];
    }
    return cfg;
}

namespace detail {

inline bool approx_eq(float a, float b, float eps = 1e-4f) noexcept {
    return std::fabs(a - b) <= eps;
}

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

inline GlassMaterialParams make_legacy0_aero7() noexcept {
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

inline GlassMaterialParams make_v1001_aero7() noexcept {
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

inline GlassMaterialParams make_v1001_chromeos(bool light) noexcept {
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

inline GlassMaterialParams make_v1001_linux_acrylic(const LinuxPaletteTint& pal) noexcept {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Acrylic);
    m.preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
    m.blur = 14.0f;
    m.saturation = pal.isLight ? 1.14f : 1.28f;
    m.tintR = pal.r;
    m.tintG = pal.g;
    m.tintB = pal.b;
    m.tintOpacity = pal.isLight ? 0.66f : 0.52f;
    m.rimDarkening = pal.isLight ? 0.14f : 0.10f;
    m.specularIntensity = pal.isLight ? 0.20f : 0.28f;
    m.specularSharpness = 12.0f;
    m.fresnel = pal.isLight ? 0.22f : 0.30f;
    m.lightDirX = -0.52f;
    m.lightDirY = -0.85f;
    return m;
}

inline GlassMaterialParams make_v1001_linux_circles_crystal() noexcept {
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

inline bool is_old_factory_clear_material(const GlassMaterialParams& m) noexcept {
    if (m.material != static_cast<uint32_t>(MaterialKind::Clear) || !approx_eq(m.tintOpacity, 0.0f)) {
        return false;
    }
    return material_optical_approx_eq(m, make_material_clear(), true, false, false) ||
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

} // namespace detail

// Idempotent migration from Legacy (schema 0) and Schema 1/2 to Schema 3.
// Unknown future schemas (> 3) are left completely untouched.
inline bool migrate_config_snapshot(RoundlyConfigSnapshot& cfg) noexcept {
    const uint32_t preSchema = preset_schema(cfg.activePresetIndex);
    if (preSchema > kPresetSchemaV3) {
        return false;
    }

    const RoundlyConfigSnapshot before = cfg;
    const GlassMaterialParams oldMat = cfg.baseMaterial;
    const LayoutGeometryParams oldLay = cfg.baseLayout;

    if (preSchema == kPresetSchemaV3) {
        const DecodedPresetCode d = decode_preset_code(cfg.activePresetIndex);
        cfg.activePresetIndex = encode_preset_schema3(d.themeId, d.variant, d.compactPref);
    } else if (preSchema == kPresetSchemaLegacy) {
        if (cfg.activePresetIndex <= 7u) {
            const uint32_t rawIdx = cfg.activePresetIndex;
            const uint32_t targetTheme = legacy_preset_to_theme(rawIdx);
            uint32_t targetVariant = legacy_preset_to_variant(rawIdx);

            GlassMaterialParams expectedOldMat{};
            LayoutMode expectedOldMode = LayoutMode::Islands;
            switch (rawIdx) {
                case 0u:
                    expectedOldMat = detail::make_legacy0_ios26();
                    expectedOldMode = LayoutMode::Islands;
                    break;
                case 1u:
                    expectedOldMat = detail::make_legacy0_ios27();
                    expectedOldMode = LayoutMode::Islands;
                    break;
                case 2u:
                    expectedOldMat = detail::make_legacy0_aero7();
                    expectedOldMode = LayoutMode::Docked;
                    break;
                case 3u:
                    expectedOldMat = detail::make_legacy0_ios27();
                    expectedOldMode = LayoutMode::ChromebookPill;
                    break;
                case 4u:
                    expectedOldMat = detail::make_legacy0_acrylic();
                    expectedOldMode = LayoutMode::Islands;
                    break;
                case 5u:
                    expectedOldMat = detail::make_legacy0_ios26();
                    expectedOldMode = LayoutMode::IndividualElements;
                    break;
                case 6u:
                    expectedOldMat = make_material_clear(static_cast<uint32_t>(RenderTier::T0_Static));
                    expectedOldMode = LayoutMode::Docked;
                    break;
                case 7u:
                default:
                    expectedOldMat = detail::make_legacy0_acrylic();
                    expectedOldMode = LayoutMode::ChromebookPill;
                    break;
            }

            const RoundlyConfigSnapshot targetPreset = make_preset_config(targetTheme, targetVariant);
            const bool matIsFactory = (rawIdx == 6u)
                ? detail::is_old_factory_clear_material(oldMat)
                : detail::material_optical_approx_eq(oldMat, expectedOldMat, true, false, false);

            if (matIsFactory) {
                const bool tierCustomized = (oldMat.preferredTier != expectedOldMat.preferredTier);
                cfg.baseMaterial = targetPreset.baseMaterial;
                if (tierCustomized) {
                    cfg.baseMaterial.preferredTier = oldMat.preferredTier;
                }
                if (detail::is_old_factory_layout_for_mode(oldLay, expectedOldMode)) {
                    cfg.baseLayout = targetPreset.baseLayout;
                    detail::copy_preserved_layout_prefs(cfg.baseLayout, oldLay);
                }
            } else {
                targetVariant = kVariantCustom;
            }
            cfg.activePresetIndex = encode_preset_schema3(targetTheme, targetVariant, CompactDockPref::ThemeDefault);
        } else {
            const uint32_t targetTheme = sanitize_theme_id(cfg.activePresetIndex & kPresetThemeIdMask);
            cfg.activePresetIndex = encode_preset_schema3(targetTheme, kVariantCustom, CompactDockPref::ThemeDefault);
        }
    } else {
        // Schema 1 or 2 -> Schema 3
        const uint32_t rawLow = cfg.activePresetIndex & kPresetThemeIdMask;
        const uint32_t savedVariant = (cfg.activePresetIndex >> kPresetVariantShift) & 0xFFu;
        const uint32_t targetTheme = schema12_low_byte_to_theme(rawLow);
        uint32_t targetVariant = kVariantCustom;
        bool upgradedFactoryMat = false;
        uint32_t oldFactoryDefaultTier = static_cast<uint32_t>(RenderTier::Auto);

        if (rawLow == 0u) {
            if (savedVariant <= kLiquidFrostMax &&
                detail::material_optical_approx_eq(
                    oldMat,
                    make_liquid_glass_material(static_cast<uint8_t>(savedVariant), oldMat.preferredTier),
                    true, false, false)) {
                targetVariant = savedVariant;
            } else {
                const float estFrost = detail::recover_v1001_liquid_frost(oldMat.blur);
                const GlassMaterialParams v1001Mat = detail::make_v1001_ios_liquid(estFrost);
                if (detail::material_optical_approx_eq(oldMat, v1001Mat, true, false, false)) {
                    const long rounded = std::lround(estFrost * 100.0f);
                    targetVariant = static_cast<uint32_t>(std::clamp<long>(rounded, 0L, 100L));
                    oldFactoryDefaultTier = v1001Mat.preferredTier;
                    cfg.baseMaterial = make_liquid_glass_material(
                        static_cast<uint8_t>(targetVariant),
                        oldMat.preferredTier != oldFactoryDefaultTier
                            ? oldMat.preferredTier
                            : static_cast<uint32_t>(RenderTier::Auto));
                    upgradedFactoryMat = true;
                } else if (detail::material_optical_approx_eq(oldMat, detail::make_legacy0_ios26(), true, false, false)) {
                    targetVariant = 0u;
                    oldFactoryDefaultTier = detail::make_legacy0_ios26().preferredTier;
                    cfg.baseMaterial = make_liquid_glass_material(
                        0u,
                        oldMat.preferredTier != oldFactoryDefaultTier
                            ? oldMat.preferredTier
                            : static_cast<uint32_t>(RenderTier::Auto));
                    upgradedFactoryMat = true;
                } else if (detail::material_optical_approx_eq(oldMat, detail::make_legacy0_ios27(), true, false, false)) {
                    targetVariant = 100u;
                    oldFactoryDefaultTier = detail::make_legacy0_ios27().preferredTier;
                    cfg.baseMaterial = make_liquid_glass_material(
                        100u,
                        oldMat.preferredTier != oldFactoryDefaultTier
                            ? oldMat.preferredTier
                            : static_cast<uint32_t>(RenderTier::Auto));
                    upgradedFactoryMat = true;
                } else {
                    targetVariant = kVariantCustom;
                }
            }
        } else if (rawLow == 1u) {
            const GlassMaterialParams vAero = detail::make_v1001_aero7();
            const GlassMaterialParams lAero = detail::make_legacy0_aero7();
            if (detail::material_optical_approx_eq(oldMat, vAero, true, false, false) ||
                detail::material_optical_approx_eq(oldMat, lAero, true, false, false)) {
                targetVariant = kVariantDefault;
                oldFactoryDefaultTier = static_cast<uint32_t>(RenderTier::Auto);
                cfg.baseMaterial = make_material_acrylic(
                    oldMat.preferredTier != oldFactoryDefaultTier
                        ? oldMat.preferredTier
                        : static_cast<uint32_t>(RenderTier::T1_CompositionLive));
                upgradedFactoryMat = true;
            } else {
                targetVariant = kVariantCustom;
            }
        } else if (rawLow == 2u) {
            const RoundlyConfigSnapshot s3 = make_preset_config(2u);
            if (detail::material_optical_approx_eq(oldMat, s3.baseMaterial, true, false, false)) {
                targetVariant = kVariantDefault;
            } else if (detail::material_optical_approx_eq(oldMat, detail::make_v1001_chromeos(false), true, false, false) ||
                       detail::material_optical_approx_eq(oldMat, detail::make_v1001_chromeos(true), true, false, false)) {
                targetVariant = kVariantDefault;
                oldFactoryDefaultTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
                cfg.baseMaterial = s3.baseMaterial;
                if (oldMat.preferredTier != oldFactoryDefaultTier) {
                    cfg.baseMaterial.preferredTier = oldMat.preferredTier;
                }
                upgradedFactoryMat = true;
            } else {
                targetVariant = kVariantCustom;
            }
        } else if (rawLow == 3u) {
            const RoundlyConfigSnapshot s3 = make_preset_config(3u);
            if (detail::material_optical_approx_eq(oldMat, s3.baseMaterial, true, false, false)) {
                targetVariant = kVariantDefault;
            } else if (savedVariant >= 1u && savedVariant < kLinuxPaletteTints.size() &&
                       detail::material_optical_approx_eq(
                           oldMat,
                           make_linux_palette_material(savedVariant, oldMat.preferredTier),
                           true, false, false)) {
                targetVariant = savedVariant;
            } else if (savedVariant >= 1u && savedVariant < kLinuxPaletteTints.size() &&
                       detail::material_optical_approx_eq(
                           oldMat,
                           detail::make_v1001_linux_acrylic(kLinuxPaletteTints[savedVariant]),
                           true, false, false)) {
                targetVariant = savedVariant;
                oldFactoryDefaultTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
                cfg.baseMaterial = make_linux_palette_material(savedVariant, oldMat.preferredTier);
                upgradedFactoryMat = true;
            } else if (detail::material_optical_approx_eq(
                           oldMat,
                           detail::make_v1001_linux_acrylic(kLinuxPaletteTints[0]),
                           true, false, false) ||
                       detail::material_optical_approx_eq(oldMat, detail::make_legacy0_acrylic(), true, false, false)) {
                targetVariant = kVariantDefault;
                oldFactoryDefaultTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
                cfg.baseMaterial = s3.baseMaterial;
                if (oldMat.preferredTier != oldFactoryDefaultTier) {
                    cfg.baseMaterial.preferredTier = oldMat.preferredTier;
                }
                upgradedFactoryMat = true;
            } else {
                targetVariant = kVariantCustom;
            }
        } else if (rawLow == 4u) {
            const RoundlyConfigSnapshot s3 = make_preset_config(4u);
            if (detail::material_optical_approx_eq(oldMat, s3.baseMaterial, true, false, false)) {
                targetVariant = kVariantDefault;
            } else if (detail::material_optical_approx_eq(
                           oldMat, detail::make_v1001_linux_circles_crystal(), true, false, false) ||
                       detail::material_optical_approx_eq(oldMat, detail::make_legacy0_ios26(), true, false, false)) {
                targetVariant = kVariantDefault;
                oldFactoryDefaultTier = static_cast<uint32_t>(RenderTier::Auto);
                cfg.baseMaterial = s3.baseMaterial;
                if (oldMat.preferredTier != oldFactoryDefaultTier) {
                    cfg.baseMaterial.preferredTier = oldMat.preferredTier;
                }
                upgradedFactoryMat = true;
            } else {
                targetVariant = kVariantCustom;
            }
        } else if (rawLow == 5u) {
            if (detail::is_old_factory_clear_material(oldMat)) {
                targetVariant = kVariantDefault;
                if (!detail::material_optical_approx_eq(
                        oldMat, make_material_clear(oldMat.preferredTier), true, false, false) ||
                    oldMat.aeroReflections != 0u) {
                    oldFactoryDefaultTier = static_cast<uint32_t>(RenderTier::T0_Static);
                    cfg.baseMaterial = make_material_clear(oldMat.preferredTier);
                    upgradedFactoryMat = true;
                }
            } else {
                targetVariant = kVariantCustom;
            }
        } else if (rawLow == 6u) {
            const RoundlyConfigSnapshot s3 = make_preset_config(6u);
            if (detail::material_optical_approx_eq(oldMat, s3.baseMaterial, true, false, false)) {
                targetVariant = kVariantDefault;
            } else if (detail::material_optical_approx_eq(oldMat, detail::make_v1001_acrylic(false), true, false, false) ||
                       detail::material_optical_approx_eq(oldMat, detail::make_v1001_acrylic(true), true, false, false) ||
                       detail::material_optical_approx_eq(oldMat, detail::make_legacy0_acrylic(), true, false, false)) {
                targetVariant = kVariantDefault;
                oldFactoryDefaultTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
                cfg.baseMaterial = s3.baseMaterial;
                if (oldMat.preferredTier != oldFactoryDefaultTier) {
                    cfg.baseMaterial.preferredTier = oldMat.preferredTier;
                }
                upgradedFactoryMat = true;
            } else {
                targetVariant = kVariantCustom;
            }
        }

        if (upgradedFactoryMat) {
            LayoutMode oldExpectedMode = LayoutMode::Islands;
            switch (rawLow) {
                case 0u:
                case 3u: oldExpectedMode = LayoutMode::Islands; break;
                case 1u:
                case 5u: oldExpectedMode = LayoutMode::Docked; break;
                case 2u: oldExpectedMode = LayoutMode::ChromebookPill; break;
                case 4u: oldExpectedMode = LayoutMode::IndividualElements; break;
                case 6u:
                default:
                    // v1001 Fluent used Docked; legacy 0a84810 used ChromebookPill
                    oldExpectedMode = (oldLay.mode == static_cast<uint32_t>(LayoutMode::ChromebookPill))
                        ? LayoutMode::ChromebookPill
                        : LayoutMode::Docked;
                    break;
            }
            if (detail::is_old_factory_layout_for_mode(oldLay, oldExpectedMode)) {
                cfg.baseLayout = make_theme_layout(targetTheme);
                detail::copy_preserved_layout_prefs(cfg.baseLayout, oldLay);
            }
        }

        cfg.activePresetIndex = encode_preset_schema3(targetTheme, targetVariant, CompactDockPref::ThemeDefault);
    }

    // Enforce global invariants across base + all 7 StateRuleOverride slots (including disabled ones).
    cfg.baseLayout.styleTrayOverflow = 0u;
    detail::sanitize_material_invariants(cfg.baseMaterial);
    for (size_t i = 0; i < 7; ++i) {
        cfg.states[i].layout.styleTrayOverflow = 0u;
        detail::sanitize_material_invariants(cfg.states[i].material);
    }

    if (preSchema < kPresetSchemaV3) {
        // Refresh unmodified factory MaximizedWindow & BatterySaver slots while preserving user's enabled/tier/flags.
        const size_t maxIdx = static_cast<size_t>(DynamicStateId::MaximizedWindow);
        if (cfg.states[maxIdx].enabled == 1u &&
            detail::material_optical_approx_eq(cfg.states[maxIdx].material, oldMat, true, false, false) &&
            detail::is_old_factory_layout_for_mode(cfg.states[maxIdx].layout, LayoutMode::Docked)) {
            const uint32_t prevRuleTier = cfg.states[maxIdx].material.preferredTier;
            const LayoutGeometryParams prevRuleLay = cfg.states[maxIdx].layout;
            cfg.states[maxIdx].material = cfg.baseMaterial;
            if (prevRuleTier != oldMat.preferredTier) {
                cfg.states[maxIdx].material.preferredTier = prevRuleTier;
            }
            cfg.states[maxIdx].layout = make_default_layout(LayoutMode::Docked);
            detail::copy_preserved_layout_prefs(cfg.states[maxIdx].layout, prevRuleLay);
        }

        const size_t batIdx = static_cast<size_t>(DynamicStateId::BatterySaver);
        if (cfg.states[batIdx].enabled == 1u &&
            detail::is_old_factory_clear_material(cfg.states[batIdx].material) &&
            detail::layout_approx_eq_flags(cfg.states[batIdx].layout, oldLay, false)) {
            const uint32_t prevRuleTier = cfg.states[batIdx].material.preferredTier;
            const LayoutGeometryParams prevRuleLay = cfg.states[batIdx].layout;
            cfg.states[batIdx].material = make_material_clear(prevRuleTier);
            cfg.states[batIdx].layout = cfg.baseLayout;
            detail::copy_preserved_layout_prefs(cfg.states[batIdx].layout, prevRuleLay);
        }
    }

    return !detail::config_exact_eq(before, cfg);
}

} // namespace roundly

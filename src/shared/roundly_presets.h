#pragma once

#include "roundly_types.h"
#include <array>

namespace roundly {

inline GlassMaterialParams make_material_ios26() {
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
    m.aeroReflections = 0;
    return m;
}

inline GlassMaterialParams make_material_ios27() {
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
    m.aeroReflections = 0;
    return m;
}

inline GlassMaterialParams make_material_aero7() {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Aero7);
    m.preferredTier = static_cast<uint32_t>(RenderTier::Auto);
    m.refraction = 0.0f;
    m.edgeWidth = 4.0f;
    m.dispersion = 0.0f;
    m.blur = 7.0f;
    m.saturation = 1.15f;
    m.smoothK = 0.0f;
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
    m.aeroReflections = 1;
    return m;
}

inline GlassMaterialParams make_material_clear() {
    GlassMaterialParams m{};
    m.material = static_cast<uint32_t>(MaterialKind::Clear);
    m.preferredTier = static_cast<uint32_t>(RenderTier::T0_Static);
    m.saturation = 1.0f;
    m.tintR = 0.0f;
    m.tintG = 0.0f;
    m.tintB = 0.0f;
    m.tintOpacity = 0.0f;
    return m;
}

inline GlassMaterialParams make_material_acrylic() {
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

inline LayoutGeometryParams make_default_layout(LayoutMode mode) {
    LayoutGeometryParams l{};
    l.mode = static_cast<uint32_t>(mode);
    l.sizeMode = static_cast<uint32_t>(TaskbarSizeMode::Standard);
    l.customThicknessPx = 48.0f;
    l.outerMarginEdge = (mode == LayoutMode::Docked) ? 0.0f : 5.0f;
    l.outerMarginEnds = (mode == LayoutMode::Docked) ? 0.0f : 12.0f;
    l.islandGap = (mode == LayoutMode::Islands || mode == LayoutMode::IndividualElements) ? 10.0f : 0.0f;
    l.capsuleCornerRadius = (mode == LayoutMode::ChromebookPill) ? 22.0f : 16.0f;
    l.squircleExp = 4.2f;
    l.clickThroughBetweenIslands = 1;
    l.clickThroughBetweenIcons = 0;
    l.fittsEdgeExtend = 1;
    l.styleTrayOverflow = 1;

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

inline RoundlyConfigSnapshot make_preset_config(uint32_t presetIndex) {
    RoundlyConfigSnapshot cfg{};
    cfg.protocolVersion = kProtocolVersion;
    cfg.revision = 1;
    cfg.enabled = 1;
    cfg.activePresetIndex = presetIndex % 8;

    switch (cfg.activePresetIndex) {
        case 0: // iOS 26 Liquid Glass
            cfg.baseMaterial = make_material_ios26();
            cfg.baseLayout = make_default_layout(LayoutMode::Islands);
            break;
        case 1: // iOS 27 Liquid Glass
            cfg.baseMaterial = make_material_ios27();
            cfg.baseLayout = make_default_layout(LayoutMode::Islands);
            break;
        case 2: // Windows 7 Aero Glass
            cfg.baseMaterial = make_material_aero7();
            cfg.baseLayout = make_default_layout(LayoutMode::Docked);
            break;
        case 3: // ChromeOS Pill
            cfg.baseMaterial = make_material_ios27();
            cfg.baseLayout = make_default_layout(LayoutMode::ChromebookPill);
            cfg.baseLayout.outerMarginEnds = 24.0f;
            cfg.baseLayout.capsuleCornerRadius = 22.0f;
            break;
        case 4: // Linux Islands
            cfg.baseMaterial = make_material_acrylic();
            cfg.baseLayout = make_default_layout(LayoutMode::Islands);
            cfg.baseLayout.islandGap = 14.0f;
            break;
        case 5: // Linux Floating Circles
            cfg.baseMaterial = make_material_ios26();
            cfg.baseLayout = make_default_layout(LayoutMode::IndividualElements);
            cfg.baseLayout.startButton.shape = static_cast<uint32_t>(ElementShapeKind::Circle);
            cfg.baseLayout.startButton.cornerRadius = 20.0f;
            cfg.baseLayout.appButtons.shape = static_cast<uint32_t>(ElementShapeKind::Circle);
            cfg.baseLayout.appButtons.cornerRadius = 20.0f;
            cfg.baseLayout.trayArea.shape = static_cast<uint32_t>(ElementShapeKind::Capsule);
            cfg.baseLayout.trayArea.squircleExp = 2.0f;
            cfg.baseLayout.notificationArea.shape = static_cast<uint32_t>(ElementShapeKind::Capsule);
            cfg.baseLayout.notificationArea.squircleExp = 2.0f;
            cfg.baseLayout.notificationArea.cornerRadius = 20.0f;
            break;
        case 6: // Clear Minimal
            cfg.baseMaterial = make_material_clear();
            cfg.baseLayout = make_default_layout(LayoutMode::Docked);
            break;
        case 7: // Fluent Acrylic
        default:
            cfg.baseMaterial = make_material_acrylic();
            cfg.baseLayout = make_default_layout(LayoutMode::ChromebookPill);
            break;
    }

    // Sensible default dynamic state overrides
    // MaximizedWindow -> switch floating modes cleanly to docked bar
    cfg.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].enabled = 1;
    cfg.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].material = cfg.baseMaterial;
    cfg.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].layout = make_default_layout(LayoutMode::Docked);

    // BatterySaver -> lightweight T0/T1 fallback
    cfg.states[static_cast<size_t>(DynamicStateId::BatterySaver)].enabled = 1;
    cfg.states[static_cast<size_t>(DynamicStateId::BatterySaver)].material = make_material_clear();
    cfg.states[static_cast<size_t>(DynamicStateId::BatterySaver)].material.preferredTier = static_cast<uint32_t>(RenderTier::T0_Static);
    cfg.states[static_cast<size_t>(DynamicStateId::BatterySaver)].layout = cfg.baseLayout;

    return cfg;
}

} // namespace roundly

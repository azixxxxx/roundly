#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "roundly_types.h"

namespace roundly {

// Material-First Schema v4 material identifiers stored in bits 7..0 of activePresetIndex.
// Note: numeric ID 1 is permanently reserved (removed legacy slot).
enum class MaterialId : uint32_t {
    LiquidGlass = 0u,
    Clear       = 5u,
    Acrylic     = 6u,
    Blur        = 7u,
    Mica        = 8u,
    MicaAlt     = 9u,
    Solid       = 10u
};

enum class CompactDockPref : uint32_t {
    ThemeDefault = 0u, // 00
    ExplicitOff  = 1u, // 01
    ExplicitOn   = 2u, // 10
    Reserved     = 3u  // 11 -> decode as ThemeDefault
};

// Calm Mode motion profile stored in bits 19..20 of activePresetIndex (schema v4+).
enum class MotionProfile : uint32_t {
    Fluid   = 0u, // 00
    Calm    = 1u, // 01
    Instant = 2u, // 10
    Reserved = 3u // 11 -> decode as Fluid
};

inline constexpr uint32_t kPresetSchemaLegacy         = 0u;
inline constexpr uint32_t kPresetSchemaV1             = 1u;
inline constexpr uint32_t kPresetSchemaV2             = 2u;
inline constexpr uint32_t kPresetSchemaV3             = 3u;
inline constexpr uint32_t kPresetSchemaV4             = 4u;
inline constexpr uint32_t kReservedRemovedAeroThemeId = 1u;

inline constexpr std::array<MaterialId, 5> kPrimaryMaterials = {
    MaterialId::LiquidGlass,
    MaterialId::Mica,
    MaterialId::MicaAlt,
    MaterialId::Acrylic,
    MaterialId::Blur
};

inline constexpr uint32_t kVariantDefault    = 0u;
inline constexpr uint32_t kVariantCustom     = 0xFFu;
inline constexpr uint32_t kLiquidFrostMax    = 100u;

inline constexpr uint32_t kPresetSchemaShift      = 24u;
inline constexpr uint32_t kPresetSchemaMask       = 0xFF000000u;
inline constexpr uint32_t kPresetReservedMask     = 0x00E00000u; // free bits 21..23
inline constexpr uint32_t kPresetMotionProfileShift = 19u;
inline constexpr uint32_t kPresetMotionProfileMask  = 0x00180000u; // bits 19..20
inline constexpr uint32_t kPresetAdaptiveShift    = 18u;
inline constexpr uint32_t kPresetAdaptiveMask     = 0x00040000u;
inline constexpr uint32_t kPresetCompactPrefShift = 16u;
inline constexpr uint32_t kPresetCompactPrefMask  = 0x00030000u;
inline constexpr uint32_t kPresetVariantShift     = 8u;
inline constexpr uint32_t kPresetVariantMask      = 0x0000FF00u;
inline constexpr uint32_t kPresetThemeIdMask      = 0x000000FFu;

struct DecodedMaterialCode {
    uint32_t schema = kPresetSchemaV4;
    MaterialId materialId = MaterialId::LiquidGlass;
    uint32_t variant = kVariantDefault;
    CompactDockPref compactPref = CompactDockPref::ThemeDefault;
    MotionProfile motionProfile = MotionProfile::Fluid;
    bool adaptiveWallpaperColor = false;
    bool valid = true;
    bool isFutureSchema = false;
};

inline constexpr bool is_valid_material_id(uint32_t id) noexcept {
    switch (id) {
        case static_cast<uint32_t>(MaterialId::LiquidGlass):
        case static_cast<uint32_t>(MaterialId::Clear):
        case static_cast<uint32_t>(MaterialId::Acrylic):
        case static_cast<uint32_t>(MaterialId::Blur):
        case static_cast<uint32_t>(MaterialId::Mica):
        case static_cast<uint32_t>(MaterialId::MicaAlt):
        case static_cast<uint32_t>(MaterialId::Solid):
            return true;
        default:
            return false;
    }
}

inline constexpr bool is_valid_material_id(MaterialId id) noexcept {
    return is_valid_material_id(static_cast<uint32_t>(id));
}

inline constexpr CompactDockPref sanitize_compact_pref(uint32_t rawBits) noexcept {
    const uint32_t bits = rawBits & 0x3u;
    return (bits == static_cast<uint32_t>(CompactDockPref::Reserved))
        ? CompactDockPref::ThemeDefault
        : static_cast<CompactDockPref>(bits);
}

inline constexpr MotionProfile sanitize_motion_profile(uint32_t rawBits) noexcept {
    const uint32_t bits = rawBits & 0x3u;
    return (bits == static_cast<uint32_t>(MotionProfile::Reserved))
        ? MotionProfile::Fluid
        : static_cast<MotionProfile>(bits);
}

inline constexpr bool is_legacy_preset(uint32_t v) noexcept {
    return (v >> kPresetSchemaShift) == 0u && v <= 7u;
}

inline constexpr bool default_compact_for_layout(LayoutMode mode) noexcept {
    switch (mode) {
        case LayoutMode::Islands:
        case LayoutMode::IndividualElements:
            return true;
        case LayoutMode::Docked:
        case LayoutMode::ChromebookPill:
        default:
            return false;
    }
}

inline constexpr uint32_t encode_preset_schema4(
    MaterialId id,
    uint32_t variant = kVariantDefault,
    CompactDockPref compactPref = CompactDockPref::ThemeDefault,
    bool adaptiveWallpaperColor = false,
    MotionProfile motionProfile = MotionProfile::Fluid) noexcept {
    const uint32_t safeId = is_valid_material_id(id)
        ? static_cast<uint32_t>(id)
        : static_cast<uint32_t>(MaterialId::LiquidGlass);
    const uint32_t safeVar =
        (safeId == static_cast<uint32_t>(MaterialId::LiquidGlass) &&
         variant != kVariantCustom &&
         variant > kLiquidFrostMax)
            ? kLiquidFrostMax
            : (variant & 0xFFu);
    const CompactDockPref safeCompact = sanitize_compact_pref(static_cast<uint32_t>(compactPref));
    const MotionProfile safeMotion = sanitize_motion_profile(static_cast<uint32_t>(motionProfile));
    const uint32_t adaptBit = adaptiveWallpaperColor ? kPresetAdaptiveMask : 0u;
    const uint32_t motionBits = static_cast<uint32_t>(safeMotion) << kPresetMotionProfileShift;
    return (kPresetSchemaV4 << kPresetSchemaShift)
         | adaptBit
         | motionBits
         | (static_cast<uint32_t>(safeCompact) << kPresetCompactPrefShift)
         | (safeVar << kPresetVariantShift)
         | safeId;
}

inline constexpr DecodedMaterialCode decode_material_code(uint32_t code) noexcept {
    DecodedMaterialCode d{};
    d.schema = (code >> kPresetSchemaShift) & 0xFFu;
    if (d.schema > kPresetSchemaV4) {
        const uint32_t rawId = code & kPresetThemeIdMask;
        d.isFutureSchema = true;
        d.valid = is_valid_material_id(rawId);
        d.materialId = d.valid ? static_cast<MaterialId>(rawId) : MaterialId::LiquidGlass;
        d.variant = (code >> kPresetVariantShift) & 0xFFu;
        d.compactPref = sanitize_compact_pref((code >> kPresetCompactPrefShift) & 0x3u);
        d.motionProfile = sanitize_motion_profile((code >> kPresetMotionProfileShift) & 0x3u);
        d.adaptiveWallpaperColor = (code & kPresetAdaptiveMask) != 0u;
        return d;
    }
    if (d.schema == kPresetSchemaV4) {
        const uint32_t rawId = code & kPresetThemeIdMask;
        d.valid = is_valid_material_id(rawId);
        d.materialId = d.valid ? static_cast<MaterialId>(rawId) : MaterialId::LiquidGlass;
        d.variant = (code >> kPresetVariantShift) & 0xFFu;
        d.compactPref = sanitize_compact_pref((code >> kPresetCompactPrefShift) & 0x3u);
        d.motionProfile = sanitize_motion_profile((code >> kPresetMotionProfileShift) & 0x3u);
        d.adaptiveWallpaperColor = (code & kPresetAdaptiveMask) != 0u;
        return d;
    }

    d.adaptiveWallpaperColor = false;
    if (d.schema == kPresetSchemaV3) {
        const uint32_t rawId = code & kPresetThemeIdMask;
        const uint32_t rawVar = (code >> kPresetVariantShift) & 0xFFu;
        d.valid = (rawId == 0u || (rawId >= 2u && rawId <= 6u));
        d.compactPref = sanitize_compact_pref((code >> kPresetCompactPrefShift) & 0x3u);
        switch (rawId) {
            case 0u:
                d.materialId = MaterialId::LiquidGlass;
                d.variant = (rawVar == kVariantCustom || rawVar <= kLiquidFrostMax) ? rawVar : kLiquidFrostMax;
                break;
            case 2u:
            case 3u:
            case 6u:
                d.materialId = MaterialId::Acrylic;
                d.variant = (rawVar == kVariantCustom) ? kVariantCustom : kVariantDefault;
                break;
            case 4u:
                d.materialId = MaterialId::LiquidGlass;
                d.variant = (rawVar == kVariantCustom) ? kVariantCustom : kVariantDefault;
                break;
            case 5u:
                d.materialId = MaterialId::Clear;
                d.variant = (rawVar == kVariantCustom) ? kVariantCustom : kVariantDefault;
                break;
            default:
                d.materialId = MaterialId::LiquidGlass;
                d.variant = kVariantDefault;
                break;
        }
        return d;
    }
    if (d.schema == kPresetSchemaV1 || d.schema == kPresetSchemaV2) {
        const uint32_t rawId = code & kPresetThemeIdMask;
        const uint32_t rawVar = (code >> kPresetVariantShift) & 0xFFu;
        d.valid = (rawId <= 6u);
        d.compactPref = CompactDockPref::ThemeDefault;
        switch (rawId) {
            case 0u:
                d.materialId = MaterialId::LiquidGlass;
                d.variant = (rawVar == kVariantCustom || rawVar <= kLiquidFrostMax) ? rawVar : kLiquidFrostMax;
                break;
            case 1u:
            case 2u:
            case 3u:
            case 6u:
                d.materialId = MaterialId::Acrylic;
                d.variant = (rawVar == kVariantCustom) ? kVariantCustom : kVariantDefault;
                break;
            case 4u:
                d.materialId = MaterialId::LiquidGlass;
                d.variant = (rawVar == kVariantCustom) ? kVariantCustom : kVariantDefault;
                break;
            case 5u:
                d.materialId = MaterialId::Clear;
                d.variant = (rawVar == kVariantCustom) ? kVariantCustom : kVariantDefault;
                break;
            default:
                d.materialId = MaterialId::LiquidGlass;
                d.variant = kVariantCustom;
                break;
        }
        return d;
    }

    d.compactPref = CompactDockPref::ThemeDefault;
    if (code <= 7u) {
        d.valid = true;
        switch (code) {
            case 0u:
            case 5u:
                d.materialId = MaterialId::LiquidGlass;
                d.variant = 0u;
                break;
            case 1u:
                d.materialId = MaterialId::LiquidGlass;
                d.variant = kLiquidFrostMax;
                break;
            case 6u:
                d.materialId = MaterialId::Clear;
                d.variant = kVariantDefault;
                break;
            case 2u:
            case 3u:
            case 4u:
            case 7u:
            default:
                d.materialId = MaterialId::Acrylic;
                d.variant = kVariantDefault;
                break;
        }
        return d;
    }
    d.valid = false;
    d.materialId = MaterialId::LiquidGlass;
    d.variant = kVariantCustom;
    return d;
}

inline constexpr bool resolve_compact_dock_enabled(uint32_t activePresetIndex, LayoutMode mode) noexcept {
    const uint32_t schema = (activePresetIndex >> kPresetSchemaShift) & 0xFFu;
    if (schema == kPresetSchemaV3) {
        const CompactDockPref cp = sanitize_compact_pref((activePresetIndex >> kPresetCompactPrefShift) & 0x3u);
        if (cp == CompactDockPref::ExplicitOff) {
            return false;
        }
        if (cp == CompactDockPref::ExplicitOn) {
            return true;
        }
        const uint32_t rawId = activePresetIndex & kPresetThemeIdMask;
        return (rawId == 0u || rawId == 3u || rawId == 4u || rawId == 6u);
    }
    if (schema == kPresetSchemaV1 || schema == kPresetSchemaV2) {
        const uint32_t rawId = activePresetIndex & kPresetThemeIdMask;
        return (rawId != 2u && rawId != 5u);
    }
    if (schema == kPresetSchemaLegacy) {
        if (activePresetIndex <= 7u) {
            return (activePresetIndex != 3u && activePresetIndex != 6u);
        }
        return default_compact_for_layout(mode);
    }
    const DecodedMaterialCode d = decode_material_code(activePresetIndex);
    if (d.compactPref == CompactDockPref::ExplicitOff) {
        return false;
    }
    if (d.compactPref == CompactDockPref::ExplicitOn) {
        return true;
    }
    return default_compact_for_layout(mode);
}

inline constexpr bool is_valid_apply_preset_code(uint32_t rawCode) noexcept {
    const DecodedMaterialCode dm = decode_material_code(rawCode);
    if (dm.isFutureSchema || !dm.valid) {
        return false;
    }
    if ((dm.schema == kPresetSchemaV1 || dm.schema == kPresetSchemaV2) &&
        (rawCode & kPresetThemeIdMask) == kReservedRemovedAeroThemeId) {
        return false;
    }
    if (dm.schema == kPresetSchemaLegacy && rawCode > 7u) {
        return false;
    }
    return true;
}

inline constexpr LayoutMode legacy_preset_default_layout(uint32_t rawCode) noexcept {
    const uint32_t schema = (rawCode >> kPresetSchemaShift) & 0xFFu;
    if (schema == kPresetSchemaLegacy) {
        switch (rawCode) {
            case 3u: return LayoutMode::ChromebookPill;
            case 5u: return LayoutMode::IndividualElements;
            case 6u: return LayoutMode::Docked;
            default: return LayoutMode::Islands;
        }
    }
    if (schema >= kPresetSchemaV1 && schema <= kPresetSchemaV3) {
        switch (rawCode & kPresetThemeIdMask) {
            case 2u: return LayoutMode::ChromebookPill;
            case 4u: return LayoutMode::IndividualElements;
            case 5u: return LayoutMode::Docked;
            default: return LayoutMode::Islands;
        }
    }
    return LayoutMode::Islands;
}

inline constexpr uint32_t with_adaptive_wallpaper_color(uint32_t code, bool adaptive) noexcept {
    const DecodedMaterialCode d = decode_material_code(code);
    if (d.isFutureSchema) {
        return code;
    }
    return encode_preset_schema4(d.materialId, d.variant, d.compactPref, adaptive, d.motionProfile);
}

inline constexpr uint32_t with_motion_profile(uint32_t code, MotionProfile profile) noexcept {
    const DecodedMaterialCode d = decode_material_code(code);
    if (d.isFutureSchema) {
        return code;
    }
    return encode_preset_schema4(d.materialId, d.variant, d.compactPref, d.adaptiveWallpaperColor, profile);
}

inline constexpr uint32_t with_material(
    uint32_t code,
    MaterialId id,
    uint32_t variant = kVariantDefault) noexcept {
    const DecodedMaterialCode d = decode_material_code(code);
    if (d.isFutureSchema) {
        return code;
    }
    return encode_preset_schema4(id, variant, d.compactPref, d.adaptiveWallpaperColor, d.motionProfile);
}

inline constexpr uint32_t with_compact_pref_v4(uint32_t code, CompactDockPref pref) noexcept {
    const DecodedMaterialCode d = decode_material_code(code);
    if (d.isFutureSchema) {
        return code;
    }
    return encode_preset_schema4(d.materialId, d.variant, pref, d.adaptiveWallpaperColor, d.motionProfile);
}

inline constexpr uint32_t preset_schema(uint32_t v) noexcept {
    return (v >> kPresetSchemaShift) & 0xFFu;
}

inline constexpr uint32_t preset_variant(uint32_t v) noexcept {
    return decode_material_code(v).variant;
}

inline constexpr CompactDockPref preset_compact_pref(uint32_t v) noexcept {
    return decode_material_code(v).compactPref;
}

inline constexpr MotionProfile preset_motion_profile(uint32_t v) noexcept {
    return decode_material_code(v).motionProfile;
}

inline constexpr uint32_t with_compact_pref(uint32_t code, CompactDockPref pref) noexcept {
    return with_compact_pref_v4(code, pref);
}

// Compile-time Schema v4 bit-packing & decoding golden vectors.
static_assert(encode_preset_schema4(MaterialId::LiquidGlass, 0u, CompactDockPref::ThemeDefault, false) == 0x04000000u);
static_assert(encode_preset_schema4(MaterialId::LiquidGlass, 50u, CompactDockPref::ThemeDefault, true) == 0x04043200u);
static_assert(encode_preset_schema4(MaterialId::LiquidGlass, 50u, CompactDockPref::ExplicitOn, true) == 0x04063200u);
static_assert(encode_preset_schema4(MaterialId::Mica, 0u, CompactDockPref::ThemeDefault, false) == 0x04000008u);
static_assert(encode_preset_schema4(MaterialId::MicaAlt, 0u, CompactDockPref::ThemeDefault, true) == 0x04040009u);
static_assert(encode_preset_schema4(MaterialId::Blur, 0u, CompactDockPref::ExplicitOff, false) == 0x04010007u);
static_assert(encode_preset_schema4(MaterialId::Acrylic, kVariantCustom, CompactDockPref::ThemeDefault, false) == 0x0400FF06u);
static_assert(decode_material_code(0x04063200u).materialId == MaterialId::LiquidGlass &&
              decode_material_code(0x04063200u).variant == 50u &&
              decode_material_code(0x04063200u).compactPref == CompactDockPref::ExplicitOn &&
              decode_material_code(0x04063200u).adaptiveWallpaperColor == true);
static_assert(resolve_compact_dock_enabled(0x04000008u, LayoutMode::Islands) == true);
static_assert(resolve_compact_dock_enabled(0x04000008u, LayoutMode::Docked) == false);
static_assert(resolve_compact_dock_enabled(0x04010007u, LayoutMode::Islands) == false);
static_assert(resolve_compact_dock_enabled(0x04063200u, LayoutMode::Docked) == true);
static_assert(decode_material_code(0x05000000u).isFutureSchema == true);
static_assert(with_compact_pref_v4(0x05000000u, CompactDockPref::ExplicitOn) == 0x05000000u);
static_assert(with_adaptive_wallpaper_color(0x05000000u, true) == 0x05000000u);
static_assert(with_material(0x05000000u, MaterialId::Mica, 0u) == 0x05000000u);
static_assert(is_valid_apply_preset_code(0x04000000u));
static_assert(is_valid_apply_preset_code(0x03000005u));
static_assert(!is_valid_apply_preset_code(0x01000001u));
static_assert(!is_valid_apply_preset_code(0x02000001u));
static_assert(!is_valid_apply_preset_code(0x03000001u));
static_assert(!is_valid_apply_preset_code(0x00000008u));
static_assert(!is_valid_apply_preset_code(0x05000000u));
static_assert(legacy_preset_default_layout(3u) == LayoutMode::ChromebookPill);
static_assert(legacy_preset_default_layout(0x03000004u) == LayoutMode::IndividualElements);
static_assert(legacy_preset_default_layout(0x02000005u) == LayoutMode::Docked);

// MotionProfile bits 19..20 (Calm Mode) golden vectors and sanitization.
static_assert(kPresetMotionProfileShift == 19u && kPresetMotionProfileMask == 0x00180000u);
static_assert(kPresetReservedMask == 0x00E00000u && (kPresetMotionProfileMask & kPresetReservedMask) == 0u);
static_assert(encode_preset_schema4(MaterialId::LiquidGlass, 0u, CompactDockPref::ThemeDefault, false,
                                    MotionProfile::Fluid) == 0x04000000u);
static_assert(encode_preset_schema4(MaterialId::LiquidGlass, 0u, CompactDockPref::ThemeDefault, false,
                                    MotionProfile::Calm) == 0x04080000u);
static_assert(encode_preset_schema4(MaterialId::LiquidGlass, 0u, CompactDockPref::ThemeDefault, false,
                                    MotionProfile::Instant) == 0x04100000u);
static_assert(decode_material_code(0x04080000u).motionProfile == MotionProfile::Calm);
static_assert(decode_material_code(0x04100000u).motionProfile == MotionProfile::Instant);
static_assert(decode_material_code(0x04180000u).motionProfile == MotionProfile::Fluid); // reserved 3 -> Fluid
static_assert(decode_material_code(0x04000000u).motionProfile == MotionProfile::Fluid);
static_assert(decode_material_code(0x03000000u).motionProfile == MotionProfile::Fluid);
static_assert(preset_motion_profile(0x04080000u) == MotionProfile::Calm);
static_assert(with_motion_profile(0x04000000u, MotionProfile::Calm) == 0x04080000u);
static_assert(with_motion_profile(0x04080000u, MotionProfile::Instant) == 0x04100000u);
static_assert(with_motion_profile(0x04080000u, MotionProfile::Reserved) == 0x04000000u);
static_assert(with_adaptive_wallpaper_color(0x04080000u, true) == 0x040C0000u);
static_assert(with_compact_pref_v4(0x04080000u, CompactDockPref::ExplicitOn) == 0x040A0000u);
static_assert(with_material(0x04080000u, MaterialId::Mica, 0u) == 0x04080008u);
static_assert(decode_material_code(0x05080000u).isFutureSchema == true &&
              decode_material_code(0x05080000u).motionProfile == MotionProfile::Calm);
static_assert(with_motion_profile(0x05080000u, MotionProfile::Instant) == 0x05080000u);
static_assert(encode_preset_schema4(MaterialId::LiquidGlass, 50u, CompactDockPref::ExplicitOn, true,
                                    MotionProfile::Calm) == 0x040E3200u);
static_assert(decode_material_code(0x040E3200u).motionProfile == MotionProfile::Calm &&
              decode_material_code(0x040E3200u).variant == 50u &&
              decode_material_code(0x040E3200u).compactPref == CompactDockPref::ExplicitOn &&
              decode_material_code(0x040E3200u).adaptiveWallpaperColor == true);

} // namespace roundly

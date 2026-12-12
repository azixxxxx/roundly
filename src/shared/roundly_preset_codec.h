#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace roundly {

// Permanent Theme IDs (sparse explicit set {0, 2, 3, 4, 5, 6}; ID 1 is permanently reserved).
enum class ThemeId : uint32_t {
    LiquidGlass   = 0u,
    ChromeOsPill  = 2u,
    LinuxIslands  = 3u,
    LinuxCircles  = 4u,
    ClearMinimal  = 5u,
    FluentAcrylic = 6u
};

enum class CompactDockPref : uint32_t {
    ThemeDefault = 0u, // 00
    ExplicitOff  = 1u, // 01
    ExplicitOn   = 2u, // 10
    Reserved     = 3u  // 11 -> decode as ThemeDefault
};

inline constexpr uint32_t kPresetSchemaLegacy         = 0u;
inline constexpr uint32_t kPresetSchemaV1             = 1u;
inline constexpr uint32_t kPresetSchemaV2             = 2u;
inline constexpr uint32_t kPresetSchemaV3             = 3u;
inline constexpr uint32_t kReservedRemovedAeroThemeId = 1u;

inline constexpr uint32_t kThemeCount = 6u;
inline constexpr std::array<uint32_t, 6> kOrderedThemeIds = { 0u, 2u, 3u, 4u, 5u, 6u };

inline constexpr uint32_t kVariantDefault    = 0u;
inline constexpr uint32_t kVariantCustom     = 0xFFu;
inline constexpr uint32_t kLiquidFrostMax    = 100u;
inline constexpr uint32_t kLinuxPaletteCount = 12u;

inline constexpr uint32_t kPresetSchemaShift      = 24u;
inline constexpr uint32_t kPresetSchemaMask       = 0xFF000000u;
inline constexpr uint32_t kPresetCompactPrefShift = 16u;
inline constexpr uint32_t kPresetCompactPrefMask  = 0x00030000u;
inline constexpr uint32_t kPresetVariantShift     = 8u;
inline constexpr uint32_t kPresetVariantMask      = 0x0000FF00u;
inline constexpr uint32_t kPresetThemeIdMask      = 0x000000FFu;

struct DecodedPresetCode {
    uint32_t schema = kPresetSchemaV3;
    uint32_t themeId = 0u;
    uint32_t variant = 0u;
    CompactDockPref compactPref = CompactDockPref::ThemeDefault;
    bool validThemeId = true;
    bool isFutureSchema = false;
};

inline constexpr bool is_valid_theme_id(uint32_t id) noexcept {
    for (uint32_t candidate : kOrderedThemeIds) {
        if (id == candidate) {
            return true;
        }
    }
    return false;
}

inline constexpr uint32_t sanitize_theme_id(uint32_t id) noexcept {
    return is_valid_theme_id(id) ? id : 0u;
}

inline constexpr int theme_catalog_index(uint32_t id) noexcept {
    for (size_t i = 0; i < kOrderedThemeIds.size(); ++i) {
        if (kOrderedThemeIds[i] == id) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

inline constexpr CompactDockPref sanitize_compact_pref(uint32_t rawBits) noexcept {
    const uint32_t bits = rawBits & 0x3u;
    return (bits == static_cast<uint32_t>(CompactDockPref::Reserved))
        ? CompactDockPref::ThemeDefault
        : static_cast<CompactDockPref>(bits);
}

inline constexpr bool default_compact_for_theme(uint32_t id) noexcept {
    switch (sanitize_theme_id(id)) {
        case 0u: // Liquid Glass
        case 3u: // Linux Islands
        case 4u: // Linux Floating Circles
        case 6u: // Fluent Acrylic
            return true;
        case 2u: // ChromeOS Pill
        case 5u: // Clear Minimal
            return false;
        default:
            return true;
    }
}

inline constexpr uint32_t encode_preset_schema3(
    uint32_t id,
    uint32_t variant = 0u,
    CompactDockPref compactPref = CompactDockPref::ThemeDefault) noexcept {
    const uint32_t safeId = sanitize_theme_id(id);
    const uint32_t cp = static_cast<uint32_t>(sanitize_compact_pref(static_cast<uint32_t>(compactPref)));
    return (kPresetSchemaV3 << kPresetSchemaShift)
         | (cp << kPresetCompactPrefShift)
         | ((variant & 0xFFu) << kPresetVariantShift)
         | safeId;
}

inline constexpr bool is_legacy_preset(uint32_t v) noexcept {
    return (v >> kPresetSchemaShift) == 0u && v <= 7u;
}

inline constexpr uint32_t legacy_preset_to_theme(uint32_t v) noexcept {
    switch (v) {
        case 0u: return 0u; // Liquid 0%
        case 1u: return 0u; // Liquid 100%
        case 2u: return 6u; // Legacy Aero7 -> Fluent Acrylic
        case 3u: return 2u; // ChromeOS Pill
        case 4u: return 3u; // Linux Islands
        case 5u: return 4u; // Linux Floating Circles
        case 6u: return 5u; // Clear Minimal
        case 7u: return 6u; // Fluent Acrylic
        default: return 0u;
    }
}

inline constexpr uint32_t legacy_preset_to_variant(uint32_t v) noexcept {
    return (v == 1u) ? kLiquidFrostMax : kVariantDefault;
}

inline constexpr uint32_t schema12_low_byte_to_theme(uint32_t lowByte) noexcept {
    switch (lowByte) {
        case 0u: return 0u;
        case 1u: return 6u; // Schema 1/2 Aero7 -> Fluent Acrylic
        case 2u: return 2u;
        case 3u: return 3u;
        case 4u: return 4u;
        case 5u: return 5u;
        case 6u: return 6u;
        default: return 0u;
    }
}

inline constexpr DecodedPresetCode decode_preset_code(uint32_t code) noexcept {
    DecodedPresetCode d{};
    d.schema = (code >> kPresetSchemaShift) & 0xFFu;
    if (d.schema > kPresetSchemaV3) {
        const uint32_t rawId = code & kPresetThemeIdMask;
        d.isFutureSchema = true;
        d.validThemeId = is_valid_theme_id(rawId);
        d.themeId = d.validThemeId ? rawId : 0u;
        d.variant = (code >> kPresetVariantShift) & 0xFFu;
        d.compactPref = sanitize_compact_pref((code >> kPresetCompactPrefShift) & 0x3u);
        return d;
    }
    if (d.schema == kPresetSchemaV3) {
        const uint32_t rawId = code & kPresetThemeIdMask;
        d.validThemeId = is_valid_theme_id(rawId);
        d.themeId = d.validThemeId ? rawId : 0u;
        d.variant = (code >> kPresetVariantShift) & 0xFFu;
        d.compactPref = sanitize_compact_pref((code >> kPresetCompactPrefShift) & 0x3u);
        return d;
    }
    if (d.schema == kPresetSchemaV1 || d.schema == kPresetSchemaV2) {
        const uint32_t rawId = code & kPresetThemeIdMask;
        d.validThemeId = (rawId <= 6u);
        d.themeId = schema12_low_byte_to_theme(rawId);
        d.variant = (code >> kPresetVariantShift) & 0xFFu;
        d.compactPref = CompactDockPref::ThemeDefault;
        return d;
    }
    if (code <= 7u) {
        d.validThemeId = true;
        d.themeId = legacy_preset_to_theme(code);
        d.variant = legacy_preset_to_variant(code);
        d.compactPref = CompactDockPref::ThemeDefault;
        return d;
    }
    const uint32_t rawId = code & kPresetThemeIdMask;
    d.validThemeId = false;
    d.themeId = sanitize_theme_id(rawId);
    d.variant = kVariantCustom;
    d.compactPref = CompactDockPref::ThemeDefault;
    return d;
}

inline constexpr bool resolve_compact_dock_enabled(uint32_t activePresetIndex) noexcept {
    const DecodedPresetCode d = decode_preset_code(activePresetIndex);
    if (d.compactPref == CompactDockPref::ExplicitOff) {
        return false;
    }
    if (d.compactPref == CompactDockPref::ExplicitOn) {
        return true;
    }
    return default_compact_for_theme(d.themeId);
}

inline constexpr uint32_t preset_schema(uint32_t v) noexcept {
    return (v >> kPresetSchemaShift) & 0xFFu;
}

inline constexpr uint32_t preset_theme(uint32_t v) noexcept {
    return decode_preset_code(v).themeId;
}

inline constexpr uint32_t preset_variant(uint32_t v) noexcept {
    return decode_preset_code(v).variant;
}

inline constexpr CompactDockPref preset_compact_pref(uint32_t v) noexcept {
    return decode_preset_code(v).compactPref;
}

inline constexpr uint32_t with_compact_pref(uint32_t code, CompactDockPref pref) noexcept {
    const DecodedPresetCode d = decode_preset_code(code);
    if (d.isFutureSchema) {
        return code;
    }
    return encode_preset_schema3(d.themeId, d.variant, pref);
}

inline constexpr uint32_t normalize_preset_to_schema3(uint32_t code) noexcept {
    const DecodedPresetCode d = decode_preset_code(code);
    if (d.isFutureSchema) {
        return code;
    }
    return encode_preset_schema3(d.themeId, d.variant, d.compactPref);
}

static_assert(kThemeCount == 6u, "Catalog must contain exactly 6 active themes");
static_assert(!is_valid_theme_id(1u), "Theme ID 1 must remain permanently reserved");
static_assert(encode_preset_schema3(0u, 0u) == 0x03000000u, "Liquid Glass base code mismatch");
static_assert(encode_preset_schema3(2u, 0u) == 0x03000002u, "ChromeOS Pill base code mismatch");
static_assert(encode_preset_schema3(3u, 0u) == 0x03000003u, "Linux Islands base code mismatch");
static_assert(encode_preset_schema3(4u, 0u) == 0x03000004u, "Linux Circles base code mismatch");
static_assert(encode_preset_schema3(5u, 0u) == 0x03000005u, "Clear Minimal base code mismatch");
static_assert(encode_preset_schema3(6u, 0u) == 0x03000006u, "Fluent Acrylic base code mismatch");
static_assert(resolve_compact_dock_enabled(0x03000000u) == true, "Liquid Glass default compact ON");
static_assert(resolve_compact_dock_enabled(0x03000002u) == false, "ChromeOS Pill default compact OFF");
static_assert(resolve_compact_dock_enabled(0x03000005u) == false, "Clear Minimal default compact OFF");
static_assert(resolve_compact_dock_enabled(0x03010000u) == false, "ExplicitOff must override Liquid Glass");
static_assert(resolve_compact_dock_enabled(0x03020002u) == true, "ExplicitOn must override ChromeOS Pill");
static_assert(resolve_compact_dock_enabled(0x03030002u) == false, "Reserved 11 must decode as ThemeDefault");
static_assert(decode_preset_code(0x02000005u).themeId == 5u, "Schema 2 ID 5 must preserve Clear Minimal");

} // namespace roundly

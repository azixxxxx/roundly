using Roundly.Settings.Interop;

namespace Roundly.Settings.Models;

// Material-First Schema v4 material identifiers stored in bits 7..0 of activePresetIndex.
public enum MaterialId : uint
{
    LiquidGlass = 0u,
    Clear = 5u,
    Acrylic = 6u,
    Blur = 7u,
    Mica = 8u,
    MicaAlt = 9u,
    Solid = 10u
}

public enum CompactDockPref : uint
{
    ThemeDefault = 0u, // 00
    ExplicitOff = 1u,  // 01
    ExplicitOn = 2u,   // 10
    Reserved = 3u      // 11 -> decode as ThemeDefault
}

public enum MotionProfile : uint
{
    Fluid = 0u,   // 00
    Calm = 1u,    // 01
    Instant = 2u  // 10 (11 is reserved and sanitizes to Fluid)
}

public readonly record struct DecodedMaterialCode(
    uint Schema,
    MaterialId MaterialId,
    uint Variant,
    CompactDockPref CompactPref,
    bool AdaptiveWallpaperColor,
    bool Valid,
    bool IsFutureSchema,
    MotionProfile MotionProfile = MotionProfile.Fluid);

public static class PresetCodec
{
    public const uint PresetSchemaLegacy = 0u;
    public const uint PresetSchemaV1 = 1u;
    public const uint PresetSchemaV2 = 2u;
    public const uint PresetSchemaV3 = 3u;
    public const uint PresetSchemaV4 = 4u;
    public const uint ReservedRemovedAeroThemeId = 1u;

    public static IReadOnlyList<MaterialId> PrimaryMaterials { get; } =
    [
        MaterialId.LiquidGlass,
        MaterialId.Mica,
        MaterialId.MicaAlt,
        MaterialId.Acrylic,
        MaterialId.Blur
    ];

    public const uint VariantDefault = 0u;
    public const uint VariantCustom = 0xFFu;
    public const uint LiquidFrostMax = 100u;

    public const int PresetSchemaShift = 24;
    public const uint PresetSchemaMask = 0xFF000000u;
    public const uint PresetReservedMask = 0x00E00000u;
    public const int PresetMotionProfileShift = 19;
    public const uint PresetMotionProfileMask = 0x00180000u;
    public const int PresetAdaptiveShift = 18;
    public const uint PresetAdaptiveMask = 0x00040000u;
    public const int PresetCompactPrefShift = 16;
    public const uint PresetCompactPrefMask = 0x00030000u;
    public const int PresetVariantShift = 8;
    public const uint PresetVariantMask = 0x0000FF00u;
    public const uint PresetThemeIdMask = 0x000000FFu;

    public static bool IsValidMaterialId(uint id) => id switch
    {
        (uint)MaterialId.LiquidGlass or
        (uint)MaterialId.Clear or
        (uint)MaterialId.Acrylic or
        (uint)MaterialId.Blur or
        (uint)MaterialId.Mica or
        (uint)MaterialId.MicaAlt or
        (uint)MaterialId.Solid => true,
        _ => false
    };

    public static bool IsValidMaterialId(MaterialId id) => IsValidMaterialId((uint)id);

    public static CompactDockPref SanitizeCompactPref(uint rawBits)
    {
        uint bits = rawBits & 0x3u;
        return bits == (uint)CompactDockPref.Reserved
            ? CompactDockPref.ThemeDefault
            : (CompactDockPref)bits;
    }

    public static MotionProfile SanitizeMotionProfile(uint rawBits)
    {
        uint bits = rawBits & 0x3u;
        return bits == 3u ? MotionProfile.Fluid : (MotionProfile)bits;
    }

    public static bool DefaultCompactForLayout(LayoutMode mode) => mode switch
    {
        LayoutMode.Islands or LayoutMode.IndividualElements => true,
        LayoutMode.Docked or LayoutMode.ChromebookPill or _ => false
    };

    private static bool IsValidLegacySlot(uint id) => id is 0u or 2u or 3u or 4u or 5u or 6u;

    private static bool DefaultCompactForLegacyCode(uint code)
    {
        uint schema = (code >> PresetSchemaShift) & 0xFFu;
        uint slot = schema switch
        {
            PresetSchemaV3 => (code & PresetThemeIdMask) switch
            {
                0u or 2u or 3u or 4u or 5u or 6u => code & PresetThemeIdMask,
                _ => 0u
            },
            PresetSchemaV1 or PresetSchemaV2 => (code & PresetThemeIdMask) switch
            {
                0u => 0u,
                1u or 6u => 6u,
                2u => 2u,
                3u => 3u,
                4u => 4u,
                5u => 5u,
                _ => 0u
            },
            _ => code switch
            {
                0u or 1u => 0u,
                2u or 7u => 6u,
                3u => 2u,
                4u => 3u,
                5u => 4u,
                6u => 5u,
                _ => IsValidLegacySlot(code & PresetThemeIdMask) ? (code & PresetThemeIdMask) : 0u
            }
        };
        return slot is 0u or 3u or 4u or 6u;
    }

    public static uint EncodeSchema4(
        MaterialId id,
        uint variant = VariantDefault,
        CompactDockPref compactPref = CompactDockPref.ThemeDefault,
        bool adaptiveWallpaperColor = false,
        MotionProfile motionProfile = MotionProfile.Fluid)
    {
        uint safeId = IsValidMaterialId(id) ? (uint)id : (uint)MaterialId.LiquidGlass;
        uint safeVar = (safeId == (uint)MaterialId.LiquidGlass &&
                        variant != VariantCustom &&
                        variant > LiquidFrostMax)
            ? LiquidFrostMax
            : (variant & 0xFFu);
        CompactDockPref safeCompact = SanitizeCompactPref((uint)compactPref);
        MotionProfile safeMotion = SanitizeMotionProfile((uint)motionProfile);
        uint adaptBit = adaptiveWallpaperColor ? PresetAdaptiveMask : 0u;
        return (PresetSchemaV4 << PresetSchemaShift)
             | ((uint)safeMotion << PresetMotionProfileShift)
             | adaptBit
             | ((uint)safeCompact << PresetCompactPrefShift)
             | (safeVar << PresetVariantShift)
             | safeId;
    }

    public static DecodedMaterialCode DecodeMaterialCode(uint code)
    {
        uint schema = (code >> PresetSchemaShift) & 0xFFu;
        if (schema > PresetSchemaV4)
        {
            uint rawId = code & PresetThemeIdMask;
            bool valid = IsValidMaterialId(rawId);
            return new DecodedMaterialCode(
                schema,
                valid ? (MaterialId)rawId : MaterialId.LiquidGlass,
                (code >> PresetVariantShift) & 0xFFu,
                SanitizeCompactPref((code >> PresetCompactPrefShift) & 0x3u),
                (code & PresetAdaptiveMask) != 0u,
                valid,
                IsFutureSchema: true,
                SanitizeMotionProfile((code >> PresetMotionProfileShift) & 0x3u));
        }

        if (schema == PresetSchemaV4)
        {
            uint rawId = code & PresetThemeIdMask;
            bool valid = IsValidMaterialId(rawId);
            return new DecodedMaterialCode(
                schema,
                valid ? (MaterialId)rawId : MaterialId.LiquidGlass,
                (code >> PresetVariantShift) & 0xFFu,
                SanitizeCompactPref((code >> PresetCompactPrefShift) & 0x3u),
                (code & PresetAdaptiveMask) != 0u,
                valid,
                IsFutureSchema: false,
                SanitizeMotionProfile((code >> PresetMotionProfileShift) & 0x3u));
        }

        if (schema == PresetSchemaV3)
        {
            uint rawId = code & PresetThemeIdMask;
            uint rawVar = (code >> PresetVariantShift) & 0xFFu;
            bool valid = IsValidLegacySlot(rawId);
            CompactDockPref compact = SanitizeCompactPref((code >> PresetCompactPrefShift) & 0x3u);
            var (mat, varOut) = rawId switch
            {
                0u => (MaterialId.LiquidGlass, (rawVar == VariantCustom || rawVar <= LiquidFrostMax) ? rawVar : LiquidFrostMax),
                2u or 3u or 6u => (MaterialId.Acrylic, rawVar == VariantCustom ? VariantCustom : VariantDefault),
                4u => (MaterialId.LiquidGlass, rawVar == VariantCustom ? VariantCustom : VariantDefault),
                5u => (MaterialId.Clear, rawVar == VariantCustom ? VariantCustom : VariantDefault),
                _ => (MaterialId.LiquidGlass, VariantDefault)
            };
            return new DecodedMaterialCode(schema, mat, varOut, compact, AdaptiveWallpaperColor: false, valid, IsFutureSchema: false);
        }

        if (schema == PresetSchemaV1 || schema == PresetSchemaV2)
        {
            uint rawId = code & PresetThemeIdMask;
            uint rawVar = (code >> PresetVariantShift) & 0xFFu;
            bool valid = rawId <= 6u;
            var (mat, varOut) = rawId switch
            {
                0u => (MaterialId.LiquidGlass, (rawVar == VariantCustom || rawVar <= LiquidFrostMax) ? rawVar : LiquidFrostMax),
                1u or 2u or 3u or 6u => (MaterialId.Acrylic, rawVar == VariantCustom ? VariantCustom : VariantDefault),
                4u => (MaterialId.LiquidGlass, rawVar == VariantCustom ? VariantCustom : VariantDefault),
                5u => (MaterialId.Clear, rawVar == VariantCustom ? VariantCustom : VariantDefault),
                _ => (MaterialId.LiquidGlass, VariantCustom)
            };
            return new DecodedMaterialCode(schema, mat, varOut, CompactDockPref.ThemeDefault, AdaptiveWallpaperColor: false, valid, IsFutureSchema: false);
        }

        if (code <= 7u)
        {
            var (mat, varOut) = code switch
            {
                0u or 5u => (MaterialId.LiquidGlass, 0u),
                1u => (MaterialId.LiquidGlass, LiquidFrostMax),
                6u => (MaterialId.Clear, VariantDefault),
                _ => (MaterialId.Acrylic, VariantDefault)
            };
            return new DecodedMaterialCode(schema, mat, varOut, CompactDockPref.ThemeDefault, AdaptiveWallpaperColor: false, Valid: true, IsFutureSchema: false);
        }

        return new DecodedMaterialCode(schema, MaterialId.LiquidGlass, VariantCustom, CompactDockPref.ThemeDefault, AdaptiveWallpaperColor: false, Valid: false, IsFutureSchema: false);
    }

    public static bool ResolveCompactDockEnabled(uint activePresetIndex, LayoutMode mode)
    {
        uint schema = (activePresetIndex >> PresetSchemaShift) & 0xFFu;
        if (schema < PresetSchemaV4)
        {
            DecodedMaterialCode legacy = DecodeMaterialCode(activePresetIndex);
            if (legacy.CompactPref == CompactDockPref.ExplicitOff)
            {
                return false;
            }
            if (legacy.CompactPref == CompactDockPref.ExplicitOn)
            {
                return true;
            }
            return DefaultCompactForLegacyCode(activePresetIndex);
        }

        DecodedMaterialCode d = DecodeMaterialCode(activePresetIndex);
        if (d.CompactPref == CompactDockPref.ExplicitOff)
        {
            return false;
        }
        if (d.CompactPref == CompactDockPref.ExplicitOn)
        {
            return true;
        }
        return DefaultCompactForLayout(mode);
    }

    public static uint WithAdaptiveWallpaperColor(uint code, bool adaptive)
    {
        DecodedMaterialCode d = DecodeMaterialCode(code);
        if (d.IsFutureSchema)
        {
            return code;
        }
        return EncodeSchema4(d.MaterialId, d.Variant, d.CompactPref, adaptive, d.MotionProfile);
    }

    public static uint WithMaterial(uint code, MaterialId id, uint variant = VariantDefault)
    {
        DecodedMaterialCode d = DecodeMaterialCode(code);
        if (d.IsFutureSchema)
        {
            return code;
        }
        return EncodeSchema4(id, variant, d.CompactPref, d.AdaptiveWallpaperColor, d.MotionProfile);
    }

    public static uint WithCompactPref(uint code, CompactDockPref pref)
    {
        DecodedMaterialCode d = DecodeMaterialCode(code);
        if (d.IsFutureSchema)
        {
            return code;
        }
        return EncodeSchema4(d.MaterialId, d.Variant, pref, d.AdaptiveWallpaperColor, d.MotionProfile);
    }

    public static uint WithMotionProfile(uint code, MotionProfile profile)
    {
        DecodedMaterialCode d = DecodeMaterialCode(code);
        if (d.IsFutureSchema)
        {
            return code;
        }
        return EncodeSchema4(
            d.MaterialId,
            d.Variant,
            d.CompactPref,
            d.AdaptiveWallpaperColor,
            SanitizeMotionProfile((uint)profile));
    }

    public static uint GetSchema(uint value) => (value >> PresetSchemaShift) & 0xFFu;

    public static MaterialId GetMaterialId(uint value) => DecodeMaterialCode(value).MaterialId;

    public static uint GetVariant(uint value) => DecodeMaterialCode(value).Variant;

    public static CompactDockPref GetCompactPref(uint value) => DecodeMaterialCode(value).CompactPref;

    public static bool GetAdaptiveWallpaperColor(uint value) => DecodeMaterialCode(value).AdaptiveWallpaperColor;

    public static MotionProfile GetMotionProfile(uint value) => DecodeMaterialCode(value).MotionProfile;
}

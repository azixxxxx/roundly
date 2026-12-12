namespace Roundly.Settings.Models;

// Permanent Theme IDs (sparse explicit set {0, 2, 3, 4, 5, 6}; ID 1 is permanently reserved).
public enum ThemeId : uint
{
    LiquidGlass = 0u,
    ChromeOsPill = 2u,
    LinuxIslands = 3u,
    LinuxCircles = 4u,
    ClearMinimal = 5u,
    FluentAcrylic = 6u
}

public enum CompactDockPref : uint
{
    ThemeDefault = 0u, // 00
    ExplicitOff = 1u,  // 01
    ExplicitOn = 2u,   // 10
    Reserved = 3u      // 11 -> decode as ThemeDefault
}

public readonly record struct DecodedPresetCode(
    uint Schema,
    uint ThemeId,
    uint Variant,
    CompactDockPref CompactPref,
    bool ValidThemeId,
    bool IsFutureSchema);

public static class PresetCodec
{
    public const uint PresetSchemaLegacy = 0u;
    public const uint PresetSchemaV1 = 1u;
    public const uint PresetSchemaV2 = 2u;
    public const uint PresetSchemaV3 = 3u;
    public const uint ReservedRemovedAeroThemeId = 1u;

    public const uint ThemeCount = 6u;
    public static IReadOnlyList<uint> OrderedThemeIds { get; } = [0u, 2u, 3u, 4u, 5u, 6u];

    public const uint VariantDefault = 0u;
    public const uint VariantCustom = 0xFFu;
    public const uint LiquidFrostMax = 100u;
    public const uint LinuxPaletteCount = 12u;

    public const int PresetSchemaShift = 24;
    public const uint PresetSchemaMask = 0xFF000000u;
    public const int PresetCompactPrefShift = 16;
    public const uint PresetCompactPrefMask = 0x00030000u;
    public const int PresetVariantShift = 8;
    public const uint PresetVariantMask = 0x0000FF00u;
    public const uint PresetThemeIdMask = 0x000000FFu;

    public static bool IsValidThemeId(uint id)
    {
        foreach (uint candidate in OrderedThemeIds)
        {
            if (id == candidate)
            {
                return true;
            }
        }
        return false;
    }

    public static uint SanitizeThemeId(uint id) => IsValidThemeId(id) ? id : 0u;

    public static int GetThemeCatalogIndex(uint id)
    {
        for (int i = 0; i < OrderedThemeIds.Count; i++)
        {
            if (OrderedThemeIds[i] == id)
            {
                return i;
            }
        }
        return -1;
    }

    public static CompactDockPref SanitizeCompactPref(uint rawBits)
    {
        uint bits = rawBits & 0x3u;
        return bits == (uint)CompactDockPref.Reserved
            ? CompactDockPref.ThemeDefault
            : (CompactDockPref)bits;
    }

    public static bool DefaultCompactForTheme(uint id) => SanitizeThemeId(id) switch
    {
        0u or 3u or 4u or 6u => true,
        2u or 5u => false,
        _ => true
    };

    public static uint EncodeSchema3(
        uint id,
        uint variant = 0u,
        CompactDockPref compactPref = CompactDockPref.ThemeDefault)
    {
        uint safeId = SanitizeThemeId(id);
        uint cp = (uint)SanitizeCompactPref((uint)compactPref);
        return (PresetSchemaV3 << PresetSchemaShift)
             | (cp << PresetCompactPrefShift)
             | ((variant & 0xFFu) << PresetVariantShift)
             | safeId;
    }

    public static bool IsLegacy(uint value) => (value >> PresetSchemaShift) == 0u && value <= 7u;

    public static uint LegacyToTheme(uint value) => value switch
    {
        0u => 0u,
        1u => 0u,
        2u => 6u,
        3u => 2u,
        4u => 3u,
        5u => 4u,
        6u => 5u,
        7u => 6u,
        _ => 0u
    };

    public static uint LegacyToVariant(uint value) => value == 1u ? LiquidFrostMax : VariantDefault;

    public static uint Schema12LowByteToTheme(uint lowByte) => lowByte switch
    {
        0u => 0u,
        1u => 6u,
        2u => 2u,
        3u => 3u,
        4u => 4u,
        5u => 5u,
        6u => 6u,
        _ => 0u
    };

    public static DecodedPresetCode DecodePresetCode(uint code)
    {
        uint schema = (code >> PresetSchemaShift) & 0xFFu;
        if (schema > PresetSchemaV3)
        {
            uint rawId = code & PresetThemeIdMask;
            bool valid = IsValidThemeId(rawId);
            return new DecodedPresetCode(
                schema,
                valid ? rawId : 0u,
                (code >> PresetVariantShift) & 0xFFu,
                SanitizeCompactPref((code >> PresetCompactPrefShift) & 0x3u),
                valid,
                IsFutureSchema: true);
        }
        if (schema == PresetSchemaV3)
        {
            uint rawId = code & PresetThemeIdMask;
            bool valid = IsValidThemeId(rawId);
            return new DecodedPresetCode(
                schema,
                valid ? rawId : 0u,
                (code >> PresetVariantShift) & 0xFFu,
                SanitizeCompactPref((code >> PresetCompactPrefShift) & 0x3u),
                valid,
                IsFutureSchema: false);
        }
        if (schema == PresetSchemaV1 || schema == PresetSchemaV2)
        {
            uint rawId = code & PresetThemeIdMask;
            return new DecodedPresetCode(
                schema,
                Schema12LowByteToTheme(rawId),
                (code >> PresetVariantShift) & 0xFFu,
                CompactDockPref.ThemeDefault,
                rawId <= 6u,
                IsFutureSchema: false);
        }
        if (code <= 7u)
        {
            return new DecodedPresetCode(
                schema,
                LegacyToTheme(code),
                LegacyToVariant(code),
                CompactDockPref.ThemeDefault,
                true,
                IsFutureSchema: false);
        }
        uint fallbackId = code & PresetThemeIdMask;
        return new DecodedPresetCode(
            schema,
            SanitizeThemeId(fallbackId),
            VariantCustom,
            CompactDockPref.ThemeDefault,
            false,
            IsFutureSchema: false);
    }

    public static bool ResolveCompactDockEnabled(uint activePresetIndex)
    {
        DecodedPresetCode d = DecodePresetCode(activePresetIndex);
        if (d.CompactPref == CompactDockPref.ExplicitOff)
        {
            return false;
        }
        if (d.CompactPref == CompactDockPref.ExplicitOn)
        {
            return true;
        }
        return DefaultCompactForTheme(d.ThemeId);
    }

    public static uint GetSchema(uint value) => (value >> PresetSchemaShift) & 0xFFu;

    public static uint GetTheme(uint value) => DecodePresetCode(value).ThemeId;

    public static uint GetVariant(uint value) => DecodePresetCode(value).Variant;

    public static CompactDockPref GetCompactPref(uint value) => DecodePresetCode(value).CompactPref;

    public static uint WithCompactPref(uint code, CompactDockPref pref)
    {
        DecodedPresetCode d = DecodePresetCode(code);
        if (d.IsFutureSchema)
        {
            return code;
        }
        return EncodeSchema3(d.ThemeId, d.Variant, pref);
    }

    public static uint NormalizeToSchema3(uint code)
    {
        DecodedPresetCode d = DecodePresetCode(code);
        if (d.IsFutureSchema)
        {
            return code;
        }
        return EncodeSchema3(d.ThemeId, d.Variant, d.CompactPref);
    }
}

using Roundly.Settings.Interop;
using Roundly.Settings.Services;

namespace Roundly.Settings.Models;

public sealed class PresetDescriptor
{
    private readonly string _fixedName;
    private readonly string? _nameKey;
    private readonly string _subtitleKey;
    private readonly string _layoutBadgeKey;

    public PresetDescriptor(
        uint index,
        string fixedName,
        string? nameKey,
        string subtitleKey,
        string materialBadge,
        string layoutBadgeKey,
        string accentHex,
        string secondaryHex,
        string glassTintHex)
    {
        Index = index;
        _fixedName = fixedName;
        _nameKey = nameKey;
        _subtitleKey = subtitleKey;
        MaterialBadge = materialBadge;
        _layoutBadgeKey = layoutBadgeKey;
        AccentHex = accentHex;
        SecondaryHex = secondaryHex;
        GlassTintHex = glassTintHex;
    }

    // Permanent Theme ID in {0, 2, 3, 4, 5, 6}; decoupled from card order 0..5.
    public uint Index { get; }
    public string Name => _nameKey is not null ? StringsService.Get(_nameKey) : _fixedName;
    public string Subtitle => StringsService.Get(_subtitleKey);
    public string MaterialBadge { get; }
    public string LayoutBadge => StringsService.Get(_layoutBadgeKey);
    public string AccentHex { get; }
    public string SecondaryHex { get; }
    public string GlassTintHex { get; }
}

public sealed record LinuxPalette(
    uint VariantIndex,
    string Name,
    byte BgR,
    byte BgG,
    byte BgB,
    byte AccentR,
    byte AccentG,
    byte AccentB,
    byte SubtleRimR,
    byte SubtleRimG,
    byte SubtleRimB,
    bool IsLight = false)
{
    public float BgRf => BgR / 255f;
    public float BgGf => BgG / 255f;
    public float BgBf => BgB / 255f;
    public string BgHex => $"#{BgR:X2}{BgG:X2}{BgB:X2}";
    public string AccentHex => $"#{AccentR:X2}{AccentG:X2}{AccentB:X2}";
}

public static class PresetCatalog
{
    private const uint LegacyAeroReflectionBit = 1u << 0;

    public static IReadOnlyList<PresetDescriptor> Presets { get; } = (PresetDescriptor[])
    [
        new(
            0,
            "Liquid Glass",
            null,
            "Presets_Desc_0",
            "Liquid Glass",
            "Presets_Tag_Islands",
            "#5CA8FF",
            "#A97BFF",
            "#38D8E9FA"),
        new(
            2,
            "ChromeOS Pill",
            null,
            "Presets_Desc_3",
            "Acrylic",
            "Presets_Tag_Capsule",
            "#5ED3A4",
            "#5496FF",
            "#A320262E"),
        new(
            3,
            "Linux Islands",
            null,
            "Presets_Desc_4",
            "Acrylic",
            "Presets_Tag_Islands",
            "#FF8F5A",
            "#C85DFF",
            "#D110171E"),
        new(
            4,
            "Linux Floating Circles",
            null,
            "Presets_Desc_5",
            "Liquid Glass",
            "Presets_Tag_Individual",
            "#FF6BA9",
            "#639BFF",
            "#7A111D28"),
        new(
            5,
            "Clear Minimal",
            "Presets_Name_6",
            "Presets_Desc_6",
            "Clear",
            "Presets_Tag_Docked",
            "#6E7B8B",
            "#9EB2C4",
            "#1A000000"),
        new(
            6,
            "Fluent Acrylic",
            null,
            "Presets_Desc_7",
            "Acrylic",
            "Presets_Tag_Capsule",
            "#4CC2FF",
            "#3B78E7",
            "#B8202329")
    ];

    public static IReadOnlyList<LinuxPalette> LinuxPalettes { get; } = (LinuxPalette[])
    [
        new(0, "Catppuccin Mocha", 0x1E, 0x1E, 0x2E, 0x89, 0xB4, 0xFA, 0x45, 0x47, 0x5A),
        new(1, "Catppuccin Latte", 0xEF, 0xF1, 0xF5, 0x1E, 0x66, 0xF5, 0xBC, 0xC0, 0xCC, IsLight: true),
        new(2, "Tokyo Night", 0x1A, 0x1B, 0x26, 0x7A, 0xA2, 0xF7, 0x3B, 0x42, 0x61),
        new(3, "Nord Polar Night", 0x2E, 0x34, 0x40, 0x88, 0xC0, 0xD0, 0x4C, 0x56, 0x6A),
        new(4, "Dracula", 0x28, 0x2A, 0x36, 0xBD, 0x93, 0xF9, 0x44, 0x47, 0x5A),
        new(5, "Gruvbox Dark", 0x28, 0x28, 0x28, 0xFE, 0x80, 0x19, 0x50, 0x49, 0x45),
        new(6, "Rose Pine", 0x19, 0x17, 0x24, 0xEB, 0xBC, 0xBA, 0x40, 0x3D, 0x52),
        new(7, "One Dark", 0x28, 0x2C, 0x34, 0x61, 0xAF, 0xEF, 0x3E, 0x44, 0x51),
        new(8, "Monokai Classic", 0x27, 0x28, 0x22, 0xF9, 0x26, 0x72, 0x49, 0x48, 0x3E),
        new(9, "Everforest Dark", 0x2D, 0x35, 0x3B, 0xA7, 0xC0, 0x80, 0x47, 0x52, 0x58),
        new(10, "Kanagawa Wave", 0x1F, 0x1F, 0x28, 0x7E, 0x9C, 0xD8, 0x36, 0x36, 0x46),
        new(11, "Solarized Dark", 0x00, 0x2B, 0x36, 0x2A, 0xA1, 0x98, 0x1B, 0x4D, 0x59)
    ];

    public static PresetDescriptor? GetPresetDescriptor(uint themeId)
    {
        foreach (PresetDescriptor desc in Presets)
        {
            if (desc.Index == themeId)
            {
                return desc;
            }
        }
        return null;
    }

    public static PresetDescriptor GetPresetDescriptorOrDefault(uint themeId)
        => GetPresetDescriptor(themeId) ?? Presets[0];

    private static float Lerp(float a, float b, float t) => a + (b - a) * t;

    private static float SrgbToLinear(float c)
    {
        c = Math.Clamp(c, 0.0f, 1.0f);
        return c <= 0.04045f ? c / 12.92f : MathF.Pow((c + 0.055f) / 1.055f, 2.4f);
    }

    private static float LinearToSrgb(float c)
    {
        c = Math.Clamp(c, 0.0f, 1.0f);
        return c <= 0.0031308f ? c * 12.92f : 1.055f * MathF.Pow(c, 1.0f / 2.4f) - 0.055f;
    }

    private static float LerpSrgbViaLinear(float c0, float c1, float t)
    {
        if (t <= 0.0f) return c0;
        if (t >= 1.0f) return c1;
        float lin = Lerp(SrgbToLinear(c0), SrgbToLinear(c1), t);
        return LinearToSrgb(lin);
    }

    public static GlassMaterialParams MakeLiquidGlassMaterial(
        byte frostLevel0To100,
        uint preferredTier = (uint)RenderTier.Auto)
    {
        byte clampedLevel = frostLevel0To100 > 100 ? (byte)100 : frostLevel0To100;
        float f = clampedLevel / 100.0f;
        float s = f * f * (3.0f - 2.0f * f);
        float blurT = f > 0.0f ? MathF.Pow(f, 1.25f) : 0.0f;

        const float clearR = 0xD8 / 255.0f;
        const float clearG = 0xE9 / 255.0f;
        const float clearB = 0xFA / 255.0f;
        const float frostR = 0x29 / 255.0f;
        const float frostG = 0x37 / 255.0f;
        const float frostB = 0x46 / 255.0f;

        return new GlassMaterialParams
        {
            Material = (uint)(clampedLevel >= 50 ? MaterialKind.LiquidGlassIos27 : MaterialKind.LiquidGlassIos26),
            PreferredTier = preferredTier,
            Refraction = Lerp(18.0f, 4.0f, s),
            EdgeWidth = Lerp(12.0f, 8.0f, s),
            Dispersion = Lerp(1.60f, 0.12f, s),
            Blur = Lerp(0.6f, 16.0f, blurT),
            Saturation = Lerp(1.18f, 1.04f, s),
            SmoothK = 0.0f,
            TintR = LerpSrgbViaLinear(clearR, frostR, s),
            TintG = LerpSrgbViaLinear(clearG, frostG, s),
            TintB = LerpSrgbViaLinear(clearB, frostB, s),
            TintOpacity = Lerp(0.075f, 0.58f, s),
            RimDarkening = Lerp(0.045f, 0.18f, s),
            SpecularIntensity = Lerp(0.52f, 0.20f, s),
            SpecularSharpness = Lerp(24.0f, 14.0f, s),
            Fresnel = Lerp(1.10f, 0.62f, s),
            LightDirX = -0.52f,
            LightDirY = -0.85f,
            AeroReflections = 0u
        };
    }

    public static GlassMaterialParams MakeMaterialIos26()
        => MakeLiquidGlassMaterial(0, (uint)RenderTier.Auto);

    public static GlassMaterialParams MakeMaterialIos27()
        => MakeLiquidGlassMaterial(50, (uint)RenderTier.Auto);

    public static GlassMaterialParams MakeChromeOsPillMaterial(uint preferredTier = (uint)RenderTier.Auto) => new()
    {
        Material = (uint)MaterialKind.Acrylic,
        PreferredTier = preferredTier,
        Refraction = 0.0f,
        EdgeWidth = 0.0f,
        Dispersion = 0.0f,
        Blur = 13.0f,
        Saturation = 1.04f,
        SmoothK = 0.0f,
        TintR = 0x20 / 255.0f,
        TintG = 0x26 / 255.0f,
        TintB = 0x2E / 255.0f,
        TintOpacity = 0.64f,
        RimDarkening = 0.0f,
        SpecularIntensity = 0.10f,
        SpecularSharpness = 12.0f,
        Fresnel = 0.24f,
        LightDirX = -0.52f,
        LightDirY = -0.85f,
        AeroReflections = 0u
    };

    public static GlassMaterialParams MakeLinuxIslandsMaterial(uint preferredTier = (uint)RenderTier.T1_CompositionLive) => new()
    {
        Material = (uint)MaterialKind.Acrylic,
        PreferredTier = preferredTier,
        Refraction = 0.0f,
        EdgeWidth = 0.0f,
        Dispersion = 0.0f,
        Blur = 7.5f,
        Saturation = 1.00f,
        SmoothK = 0.0f,
        TintR = 0x10 / 255.0f,
        TintG = 0x17 / 255.0f,
        TintB = 0x1E / 255.0f,
        TintOpacity = 0.82f,
        RimDarkening = 0.0f,
        SpecularIntensity = 0.08f,
        SpecularSharpness = 12.0f,
        Fresnel = 0.16f,
        LightDirX = -0.52f,
        LightDirY = -0.85f,
        AeroReflections = 0u
    };

    public static GlassMaterialParams MakeLinuxPaletteMaterial(
        uint paletteIndex,
        uint preferredTier = (uint)RenderTier.T1_CompositionLive)
    {
        LinuxPalette pal = paletteIndex < (uint)LinuxPalettes.Count
            ? LinuxPalettes[(int)paletteIndex]
            : LinuxPalettes[0];
        GlassMaterialParams m = MakeLinuxIslandsMaterial(preferredTier);
        m.TintR = pal.BgRf;
        m.TintG = pal.BgGf;
        m.TintB = pal.BgBf;
        m.TintOpacity = pal.IsLight ? 0.84f : 0.82f;
        return m;
    }

    public static GlassMaterialParams MakeLinuxCirclesMaterial(uint preferredTier = (uint)RenderTier.Auto) => new()
    {
        Material = (uint)MaterialKind.LiquidGlassIos26,
        PreferredTier = preferredTier,
        Refraction = 6.0f,
        EdgeWidth = 10.0f,
        Dispersion = 0.25f,
        Blur = 5.0f,
        Saturation = 1.14f,
        SmoothK = 0.0f,
        TintR = 0x11 / 255.0f,
        TintG = 0x1D / 255.0f,
        TintB = 0x28 / 255.0f,
        TintOpacity = 0.48f,
        RimDarkening = 0.08f,
        SpecularIntensity = 0.40f,
        SpecularSharpness = 20.0f,
        Fresnel = 0.88f,
        LightDirX = -0.52f,
        LightDirY = -0.85f,
        AeroReflections = 0u
    };

    public static GlassMaterialParams MakeMaterialClear(uint preferredTier = (uint)RenderTier.T0_Static) => new()
    {
        Material = (uint)MaterialKind.Clear,
        PreferredTier = preferredTier,
        Saturation = 1.00f,
        TintR = 0.0f,
        TintG = 0.0f,
        TintB = 0.0f,
        TintOpacity = 0.0f
    };

    public static GlassMaterialParams MakeMaterialAcrylic(uint preferredTier = (uint)RenderTier.T1_CompositionLive) => new()
    {
        Material = (uint)MaterialKind.Acrylic,
        PreferredTier = preferredTier,
        Refraction = 0.0f,
        EdgeWidth = 0.0f,
        Dispersion = 0.0f,
        Blur = 16.0f,
        Saturation = 1.06f,
        SmoothK = 0.0f,
        TintR = 0x20 / 255.0f,
        TintG = 0x23 / 255.0f,
        TintB = 0x29 / 255.0f,
        TintOpacity = 0.72f,
        RimDarkening = 0.0f,
        SpecularIntensity = 0.09f,
        SpecularSharpness = 12.0f,
        Fresnel = 0.20f,
        LightDirX = -0.52f,
        LightDirY = -0.85f,
        AeroReflections = 0u
    };

    public static GlassMaterialParams MakeDefaultMaterial(MaterialKind kind) => kind switch
    {
        MaterialKind.Clear => MakeMaterialClear(),
        MaterialKind.Solid => new GlassMaterialParams
        {
            Material = (uint)MaterialKind.Solid,
            PreferredTier = (uint)RenderTier.T0_Static,
            Saturation = 1.0f,
            TintR = 0.12f,
            TintG = 0.13f,
            TintB = 0.16f,
            TintOpacity = 0.92f
        },
        MaterialKind.Acrylic => MakeMaterialAcrylic(),
        MaterialKind.WindowsBlur => new GlassMaterialParams
        {
            Material = (uint)MaterialKind.WindowsBlur,
            PreferredTier = (uint)RenderTier.T1_CompositionLive,
            Blur = 14.0f,
            Saturation = 1.10f,
            TintR = 0.16f,
            TintG = 0.18f,
            TintB = 0.22f,
            TintOpacity = 0.40f
        },
        MaterialKind.MicaEmulated => new GlassMaterialParams
        {
            Material = (uint)MaterialKind.MicaEmulated,
            PreferredTier = (uint)RenderTier.T1_CompositionLive,
            Blur = 24.0f,
            Saturation = 1.15f,
            TintR = 0.15f,
            TintG = 0.16f,
            TintB = 0.19f,
            TintOpacity = 0.72f
        },
        MaterialKind.MicaAltEmulated => new GlassMaterialParams
        {
            Material = (uint)MaterialKind.MicaAltEmulated,
            PreferredTier = (uint)RenderTier.T1_CompositionLive,
            Blur = 28.0f,
            Saturation = 1.20f,
            TintR = 0.10f,
            TintG = 0.11f,
            TintB = 0.14f,
            TintOpacity = 0.80f
        },
        MaterialKind.LiquidGlassIos26 => MakeMaterialIos26(),
        MaterialKind.LiquidGlassIos27 => MakeMaterialIos27(),
        MaterialKind.Aero7 => MakeMaterialAcrylic(),
        _ => MakeMaterialIos26()
    };

    public static LayoutGeometryParams MakeDefaultLayout(LayoutMode mode)
    {
        ElementStyleParams defBtn;
        if (mode == LayoutMode.Islands)
        {
            defBtn = new ElementStyleParams
            {
                Shape = (uint)ElementShapeKind.Squircle,
                CornerRadius = 10.0f,
                SquircleExp = 3.8f,
                Padding = 2.0f,
                Margin = 2.0f,
                ShowOwnBackdrop = 0u
            };
        }
        else if (mode == LayoutMode.IndividualElements)
        {
            defBtn = new ElementStyleParams
            {
                Shape = (uint)ElementShapeKind.Circle,
                CornerRadius = 999.0f,
                SquircleExp = 2.0f,
                Padding = 2.0f,
                Margin = 2.0f,
                ShowOwnBackdrop = 1u
            };
        }
        else
        {
            defBtn = new ElementStyleParams
            {
                Shape = (uint)ElementShapeKind.Default,
                CornerRadius = 0.0f,
                SquircleExp = 2.0f,
                Padding = 2.0f,
                Margin = 2.0f,
                ShowOwnBackdrop = 0u
            };
        }

        ElementStyleParams tray = defBtn;
        ElementStyleParams notif = defBtn;
        if (mode == LayoutMode.IndividualElements)
        {
            tray.Shape = (uint)ElementShapeKind.Capsule;
            notif.Shape = (uint)ElementShapeKind.Capsule;
        }

        return new LayoutGeometryParams
        {
            Mode = (uint)mode,
            SizeMode = (uint)TaskbarSizeMode.Standard,
            CustomThicknessPx = 48.0f,
            OuterMarginEdge = mode == LayoutMode.Docked ? 0.0f : 5.0f,
            OuterMarginEnds = mode == LayoutMode.Docked ? 0.0f : 12.0f,
            IslandGap = mode == LayoutMode.ChromebookPill ? 10.0f : (mode == LayoutMode.IndividualElements ? 9.0f : 8.0f),
            CapsuleCornerRadius = (mode == LayoutMode.ChromebookPill || mode == LayoutMode.IndividualElements)
                ? 999.0f
                : (mode == LayoutMode.Docked ? 0.0f : 10.0f),
            SquircleExp = mode == LayoutMode.Islands ? 3.8f : 2.0f,
            ClickThroughBetweenIslands = 1u,
            ClickThroughBetweenIcons = 0u,
            FittsEdgeExtend = 1u,
            StyleTrayOverflow = 0u,
            StartButton = defBtn,
            AppButtons = defBtn,
            TrayArea = tray,
            NotificationArea = notif
        };
    }

    public static LayoutGeometryParams MakeThemeLayout(uint themeId)
    {
        uint id = PresetCodec.SanitizeThemeId(themeId);
        switch ((ThemeId)id)
        {
            case ThemeId.LiquidGlass:
                return MakeDefaultLayout(LayoutMode.Islands);
            case ThemeId.ChromeOsPill:
                return MakeDefaultLayout(LayoutMode.ChromebookPill);
            case ThemeId.LinuxIslands:
            {
                LayoutGeometryParams l = MakeDefaultLayout(LayoutMode.Islands);
                l.CapsuleCornerRadius = 7.0f;
                l.SquircleExp = 4.5f;
                l.IslandGap = 9.0f;
                l.StartButton = new ElementStyleParams
                {
                    Shape = (uint)ElementShapeKind.Squircle,
                    CornerRadius = 7.0f,
                    SquircleExp = 4.5f,
                    Padding = 2.0f,
                    Margin = 2.0f,
                    ShowOwnBackdrop = 0u
                };
                l.AppButtons = l.StartButton;
                l.TrayArea = l.StartButton;
                l.NotificationArea = l.StartButton;
                return l;
            }
            case ThemeId.LinuxCircles:
                return MakeDefaultLayout(LayoutMode.IndividualElements);
            case ThemeId.ClearMinimal:
                return MakeDefaultLayout(LayoutMode.Docked);
            case ThemeId.FluentAcrylic:
            default:
            {
                LayoutGeometryParams l = MakeDefaultLayout(LayoutMode.ChromebookPill);
                l.CapsuleCornerRadius = 9.0f;
                l.SquircleExp = 3.2f;
                l.IslandGap = 12.0f;
                l.StartButton = new ElementStyleParams
                {
                    Shape = (uint)ElementShapeKind.Default,
                    CornerRadius = 9.0f,
                    SquircleExp = 3.2f,
                    Padding = 2.0f,
                    Margin = 2.0f,
                    ShowOwnBackdrop = 0u
                };
                l.AppButtons = l.StartButton;
                l.TrayArea = l.StartButton;
                l.NotificationArea = l.StartButton;
                return l;
            }
        }
    }

    public static StateRuleOverride[] MakeDefaultStates(
        in GlassMaterialParams baseMaterial,
        in LayoutGeometryParams baseLayout)
    {
        var states = new StateRuleOverride[RoundlyProtocol.DynamicStateCount];

        // MaximizedWindow stays disabled in fresh presets so floating docks do not auto-force Docked.
        states[(int)DynamicStateId.MaximizedWindow] = new StateRuleOverride
        {
            Enabled = 0u,
            Material = baseMaterial,
            Layout = MakeDefaultLayout(LayoutMode.Docked)
        };

        LayoutGeometryParams batLayout = baseLayout;
        batLayout.StyleTrayOverflow = 0u;
        states[(int)DynamicStateId.BatterySaver] = new StateRuleOverride
        {
            Enabled = 1u,
            Material = MakeMaterialClear((uint)RenderTier.T0_Static),
            Layout = batLayout
        };

        return states;
    }

    public static RoundlyConfigSnapshot MakePresetConfig(uint themeIdOrCode, uint variantOverride = uint.MaxValue)
    {
        bool hasSchema = (themeIdOrCode >> PresetCodec.PresetSchemaShift) != 0u;
        DecodedPresetCode decoded = PresetCodec.DecodePresetCode(themeIdOrCode);
        uint themeId = hasSchema ? decoded.ThemeId : PresetCodec.SanitizeThemeId(themeIdOrCode);
        uint variant = variantOverride != uint.MaxValue
            ? (variantOverride & 0xFFu)
            : (hasSchema ? decoded.Variant : PresetCodec.VariantDefault);
        CompactDockPref compactPref = hasSchema ? decoded.CompactPref : CompactDockPref.ThemeDefault;

        var cfg = new RoundlyConfigSnapshot
        {
            ProtocolVersion = RoundlyProtocol.ProtocolVersion,
            Revision = 1u,
            Enabled = 1u,
            ActivePresetIndex = PresetCodec.EncodeSchema3(themeId, variant, compactPref)
        };

        cfg.BaseMaterial = (ThemeId)themeId switch
        {
            ThemeId.LiquidGlass => MakeLiquidGlassMaterial(
                variant <= PresetCodec.LiquidFrostMax ? (byte)variant : (byte)0,
                (uint)RenderTier.Auto),
            ThemeId.ChromeOsPill => MakeChromeOsPillMaterial((uint)RenderTier.Auto),
            ThemeId.LinuxIslands => (variant >= 1u && variant < (uint)LinuxPalettes.Count)
                ? MakeLinuxPaletteMaterial(variant, (uint)RenderTier.T1_CompositionLive)
                : MakeLinuxIslandsMaterial((uint)RenderTier.T1_CompositionLive),
            ThemeId.LinuxCircles => MakeLinuxCirclesMaterial((uint)RenderTier.Auto),
            ThemeId.ClearMinimal => MakeMaterialClear((uint)RenderTier.T0_Static),
            ThemeId.FluentAcrylic => MakeMaterialAcrylic((uint)RenderTier.T1_CompositionLive),
            _ => MakeMaterialAcrylic((uint)RenderTier.T1_CompositionLive)
        };

        cfg.BaseLayout = MakeThemeLayout(themeId);
        StateRuleOverride[] defs = MakeDefaultStates(in cfg.BaseMaterial, in cfg.BaseLayout);
        for (int i = 0; i < defs.Length; i++)
        {
            cfg.SetState((DynamicStateId)i, in defs[i]);
        }
        return cfg;
    }

    private static bool ApproxEq(float a, float b, float eps = 1e-4f) => MathF.Abs(a - b) <= eps;

    private static bool MaterialOpticalApproxEq(
        in GlassMaterialParams a,
        in GlassMaterialParams b,
        bool compareMaterial = true,
        bool compareTier = false,
        bool compareAeroFlags = false)
    {
        if (compareMaterial && a.Material != b.Material) return false;
        if (compareTier && a.PreferredTier != b.PreferredTier) return false;
        if (compareAeroFlags && a.AeroReflections != b.AeroReflections) return false;
        return ApproxEq(a.Refraction, b.Refraction) &&
               ApproxEq(a.EdgeWidth, b.EdgeWidth) &&
               ApproxEq(a.Dispersion, b.Dispersion) &&
               ApproxEq(a.Blur, b.Blur) &&
               ApproxEq(a.Saturation, b.Saturation) &&
               ApproxEq(a.SmoothK, b.SmoothK) &&
               ApproxEq(a.TintR, b.TintR) &&
               ApproxEq(a.TintG, b.TintG) &&
               ApproxEq(a.TintB, b.TintB) &&
               ApproxEq(a.TintOpacity, b.TintOpacity) &&
               ApproxEq(a.RimDarkening, b.RimDarkening) &&
               ApproxEq(a.SpecularIntensity, b.SpecularIntensity) &&
               ApproxEq(a.SpecularSharpness, b.SpecularSharpness) &&
               ApproxEq(a.Fresnel, b.Fresnel) &&
               ApproxEq(a.LightDirX, b.LightDirX) &&
               ApproxEq(a.LightDirY, b.LightDirY);
    }

    private static bool ElementStyleApproxEq(in ElementStyleParams a, in ElementStyleParams b) =>
        a.Shape == b.Shape &&
        a.ShowOwnBackdrop == b.ShowOwnBackdrop &&
        ApproxEq(a.CornerRadius, b.CornerRadius) &&
        ApproxEq(a.SquircleExp, b.SquircleExp) &&
        ApproxEq(a.Padding, b.Padding) &&
        ApproxEq(a.Margin, b.Margin);

    private static bool LayoutApproxEqFlags(
        in LayoutGeometryParams a,
        in LayoutGeometryParams b,
        bool compareFlags)
    {
        if (compareFlags)
        {
            if (a.SizeMode != b.SizeMode ||
                !ApproxEq(a.CustomThicknessPx, b.CustomThicknessPx) ||
                a.ClickThroughBetweenIslands != b.ClickThroughBetweenIslands ||
                a.ClickThroughBetweenIcons != b.ClickThroughBetweenIcons ||
                a.FittsEdgeExtend != b.FittsEdgeExtend ||
                a.StyleTrayOverflow != b.StyleTrayOverflow)
            {
                return false;
            }
        }
        return a.Mode == b.Mode &&
               ApproxEq(a.OuterMarginEdge, b.OuterMarginEdge) &&
               ApproxEq(a.OuterMarginEnds, b.OuterMarginEnds) &&
               ApproxEq(a.IslandGap, b.IslandGap) &&
               ApproxEq(a.CapsuleCornerRadius, b.CapsuleCornerRadius) &&
               ApproxEq(a.SquircleExp, b.SquircleExp) &&
               ElementStyleApproxEq(in a.StartButton, in b.StartButton) &&
               ElementStyleApproxEq(in a.AppButtons, in b.AppButtons) &&
               ElementStyleApproxEq(in a.TrayArea, in b.TrayArea) &&
               ElementStyleApproxEq(in a.NotificationArea, in b.NotificationArea);
    }

    private static bool ConfigExactEq(in RoundlyConfigSnapshot a, in RoundlyConfigSnapshot b)
    {
        if (a.ProtocolVersion != b.ProtocolVersion ||
            a.Revision != b.Revision ||
            a.Enabled != b.Enabled ||
            a.ActivePresetIndex != b.ActivePresetIndex ||
            !MaterialOpticalApproxEq(in a.BaseMaterial, in b.BaseMaterial, true, true, true) ||
            !LayoutApproxEqFlags(in a.BaseLayout, in b.BaseLayout, true))
        {
            return false;
        }
        for (int i = 0; i < RoundlyProtocol.DynamicStateCount; i++)
        {
            StateRuleOverride sa = a.GetState((DynamicStateId)i);
            StateRuleOverride sb = b.GetState((DynamicStateId)i);
            if (sa.Enabled != sb.Enabled ||
                !MaterialOpticalApproxEq(in sa.Material, in sb.Material, true, true, true) ||
                !LayoutApproxEqFlags(in sa.Layout, in sb.Layout, true))
            {
                return false;
            }
        }
        return true;
    }

    private static GlassMaterialParams MakeLegacy0Ios26() => new()
    {
        Material = (uint)MaterialKind.LiquidGlassIos26,
        PreferredTier = (uint)RenderTier.Auto,
        Refraction = 26.0f,
        EdgeWidth = 20.0f,
        Dispersion = 3.5f,
        Blur = 1.5f,
        Saturation = 1.45f,
        SmoothK = 6.0f,
        TintR = 0.94f,
        TintG = 0.96f,
        TintB = 1.0f,
        TintOpacity = 0.08f,
        RimDarkening = 0.0f,
        SpecularIntensity = 0.50f,
        SpecularSharpness = 10.0f,
        Fresnel = 1.15f,
        LightDirX = -0.6f,
        LightDirY = -0.8f
    };

    private static GlassMaterialParams MakeLegacy0Ios27() => new()
    {
        Material = (uint)MaterialKind.LiquidGlassIos27,
        PreferredTier = (uint)RenderTier.Auto,
        Refraction = 14.0f,
        EdgeWidth = 14.0f,
        Dispersion = 1.0f,
        Blur = 4.0f,
        Saturation = 1.25f,
        SmoothK = 4.0f,
        TintR = 0.90f,
        TintG = 0.93f,
        TintB = 0.98f,
        TintOpacity = 0.24f,
        RimDarkening = 0.28f,
        SpecularIntensity = 0.85f,
        SpecularSharpness = 32.0f,
        Fresnel = 0.85f,
        LightDirX = -0.6f,
        LightDirY = -0.8f
    };

    private static GlassMaterialParams MakeLegacy0Aero7() => new()
    {
        Material = (uint)MaterialKind.Aero7,
        PreferredTier = (uint)RenderTier.Auto,
        EdgeWidth = 4.0f,
        Blur = 7.0f,
        Saturation = 1.15f,
        TintR = 0.45f,
        TintG = 0.68f,
        TintB = 0.92f,
        TintOpacity = 0.32f,
        RimDarkening = 0.15f,
        SpecularIntensity = 0.65f,
        SpecularSharpness = 24.0f,
        Fresnel = 0.35f,
        LightDirX = -0.5f,
        LightDirY = -0.85f,
        AeroReflections = 1u
    };

    private static GlassMaterialParams MakeLegacy0Acrylic() => new()
    {
        Material = (uint)MaterialKind.Acrylic,
        PreferredTier = (uint)RenderTier.T1_CompositionLive,
        Blur = 12.0f,
        Saturation = 1.25f,
        TintR = 0.14f,
        TintG = 0.15f,
        TintB = 0.18f,
        TintOpacity = 0.55f,
        SpecularIntensity = 0.2f,
        SpecularSharpness = 8.0f,
        Fresnel = 0.25f,
        LightDirX = -0.5f,
        LightDirY = -0.8f
    };

    private static LayoutGeometryParams MakeLegacy0Layout(LayoutMode mode)
    {
        var defBtn = new ElementStyleParams
        {
            Shape = (uint)ElementShapeKind.Squircle,
            CornerRadius = 10.0f,
            SquircleExp = 4.2f,
            Padding = 2.0f,
            Margin = 2.0f,
            ShowOwnBackdrop = mode == LayoutMode.IndividualElements ? 1u : 0u
        };
        var tray = defBtn;
        tray.Shape = (uint)ElementShapeKind.Capsule;
        tray.CornerRadius = 14.0f;
        return new LayoutGeometryParams
        {
            Mode = (uint)mode,
            SizeMode = (uint)TaskbarSizeMode.Standard,
            CustomThicknessPx = 48.0f,
            OuterMarginEdge = mode == LayoutMode.Docked ? 0.0f : 5.0f,
            OuterMarginEnds = mode == LayoutMode.Docked ? 0.0f : 12.0f,
            IslandGap = (mode == LayoutMode.Islands || mode == LayoutMode.IndividualElements) ? 10.0f : 0.0f,
            CapsuleCornerRadius = mode == LayoutMode.ChromebookPill ? 22.0f : 16.0f,
            SquircleExp = 4.2f,
            ClickThroughBetweenIslands = 1u,
            FittsEdgeExtend = 1u,
            StyleTrayOverflow = 1u,
            StartButton = defBtn,
            AppButtons = defBtn,
            TrayArea = tray,
            NotificationArea = defBtn
        };
    }

    private static GlassMaterialParams MakeV1001IosLiquid(float frost)
    {
        float f = Math.Clamp(frost, 0.0f, 1.0f);
        float s = f * f * (3.0f - 2.0f * f);
        float exp085 = f > 0.0f ? MathF.Pow(f, 0.85f) : 0.0f;
        float exp125 = f > 0.0f ? MathF.Pow(f, 1.25f) : 0.0f;
        float exp140 = f > 0.0f ? MathF.Pow(f, 1.40f) : 0.0f;
        return new GlassMaterialParams
        {
            Material = (uint)MaterialKind.LiquidGlassIos26,
            PreferredTier = (uint)RenderTier.Auto,
            Refraction = 26.0f - 17.0f * s,
            EdgeWidth = 20.0f - 8.0f * s,
            Dispersion = 3.20f - 2.85f * exp085,
            Blur = 1.2f + 14.8f * exp125,
            Saturation = 1.45f - 0.25f * s,
            SmoothK = 6.0f - 2.0f * f,
            TintR = 0.949f,
            TintG = 0.969f,
            TintB = 1.0f,
            TintOpacity = Math.Clamp(0.06f + 0.22f * exp140, 0.04f, 0.45f),
            RimDarkening = 0.02f + 0.20f * s,
            SpecularIntensity = 0.56f + 0.10f * s,
            SpecularSharpness = 12.0f + 16.0f * s,
            Fresnel = 1.10f - 0.35f * s,
            LightDirX = -0.52f,
            LightDirY = -0.85f
        };
    }

    private static GlassMaterialParams MakeV1001Aero7() => new()
    {
        Material = (uint)MaterialKind.Aero7,
        PreferredTier = (uint)RenderTier.Auto,
        EdgeWidth = 4.0f,
        Blur = 8.0f,
        Saturation = 1.12f,
        TintR = 0.353f,
        TintG = 0.576f,
        TintB = 0.808f,
        TintOpacity = 0.30f,
        RimDarkening = 0.24f,
        SpecularIntensity = 0.55f,
        SpecularSharpness = 24.0f,
        Fresnel = 0.32f,
        LightDirX = -0.52f,
        LightDirY = -0.85f,
        AeroReflections = 1u
    };

    private static GlassMaterialParams MakeV1001ChromeOs(bool light) => new()
    {
        Material = (uint)MaterialKind.Acrylic,
        PreferredTier = (uint)RenderTier.T1_CompositionLive,
        EdgeWidth = 8.0f,
        Blur = light ? 12.0f : 10.5f,
        Saturation = light ? 1.22f : 1.32f,
        TintR = light ? 0.953f : 0.118f,
        TintG = light ? 0.969f : 0.141f,
        TintB = light ? 0.996f : 0.200f,
        TintOpacity = light ? 0.48f : 0.36f,
        RimDarkening = light ? 0.22f : 0.14f,
        SpecularIntensity = light ? 0.36f : 0.44f,
        SpecularSharpness = light ? 16.0f : 18.0f,
        Fresnel = light ? 0.38f : 0.50f,
        LightDirX = -0.52f,
        LightDirY = -0.85f,
        AeroReflections = 8u
    };

    private static GlassMaterialParams MakeV1001LinuxAcrylic(LinuxPalette pal) => new()
    {
        Material = (uint)MaterialKind.Acrylic,
        PreferredTier = (uint)RenderTier.T1_CompositionLive,
        Blur = 14.0f,
        Saturation = pal.IsLight ? 1.14f : 1.28f,
        TintR = pal.BgRf,
        TintG = pal.BgGf,
        TintB = pal.BgBf,
        TintOpacity = pal.IsLight ? 0.66f : 0.52f,
        RimDarkening = pal.IsLight ? 0.14f : 0.10f,
        SpecularIntensity = pal.IsLight ? 0.20f : 0.28f,
        SpecularSharpness = 12.0f,
        Fresnel = pal.IsLight ? 0.22f : 0.30f,
        LightDirX = -0.52f,
        LightDirY = -0.85f
    };

    private static GlassMaterialParams MakeV1001LinuxCirclesCrystal()
    {
        GlassMaterialParams m = MakeV1001IosLiquid(0.0f);
        m.Refraction = 22.0f;
        m.EdgeWidth = 14.0f;
        m.Dispersion = 2.60f;
        m.Blur = 1.40f;
        m.Saturation = 1.42f;
        m.SmoothK = 0.0f;
        m.TintOpacity = 0.08f;
        m.RimDarkening = 0.06f;
        m.SpecularIntensity = 0.82f;
        m.SpecularSharpness = 30.0f;
        m.Fresnel = 1.18f;
        return m;
    }

    private static GlassMaterialParams MakeV1001Clear(bool light) => new()
    {
        Material = (uint)MaterialKind.Clear,
        PreferredTier = (uint)RenderTier.T0_Static,
        Saturation = 1.0f,
        TintR = light ? 0.949f : 0.039f,
        TintG = light ? 0.957f : 0.047f,
        TintB = light ? 0.973f : 0.071f,
        LightDirX = -0.52f,
        LightDirY = -0.85f,
        AeroReflections = 4u
    };

    private static GlassMaterialParams MakeV1001Acrylic(bool light) => new()
    {
        Material = (uint)MaterialKind.Acrylic,
        PreferredTier = (uint)RenderTier.T1_CompositionLive,
        Blur = 18.0f,
        Saturation = light ? 1.15f : 1.25f,
        TintR = light ? 0.953f : 0.133f,
        TintG = light ? 0.961f : 0.145f,
        TintB = light ? 0.976f : 0.173f,
        TintOpacity = light ? 0.54f : 0.48f,
        SpecularIntensity = light ? 0.18f : 0.24f,
        SpecularSharpness = 10.0f,
        Fresnel = light ? 0.18f : 0.25f,
        LightDirX = -0.52f,
        LightDirY = -0.85f
    };

    private static LayoutGeometryParams MakeV1001Layout(LayoutMode mode)
    {
        LayoutGeometryParams l = MakeLegacy0Layout(mode);
        l.StyleTrayOverflow = 0u;
        if (mode == LayoutMode.ChromebookPill)
        {
            l.OuterMarginEnds = 24.0f;
            l.SquircleExp = 2.0f;
            l.TrayArea.SquircleExp = 2.0f;
        }
        if (mode == LayoutMode.IndividualElements)
        {
            l.StartButton.Shape = (uint)ElementShapeKind.Circle;
            l.StartButton.CornerRadius = 20.0f;
            l.StartButton.SquircleExp = 2.0f;
            l.AppButtons = l.StartButton;
            l.TrayArea.CornerRadius = 20.0f;
            l.TrayArea.SquircleExp = 2.0f;
            l.NotificationArea.Shape = (uint)ElementShapeKind.Capsule;
            l.NotificationArea.CornerRadius = 20.0f;
            l.NotificationArea.SquircleExp = 2.0f;
        }
        return l;
    }

    private static float RecoverV1001LiquidFrost(float blur)
    {
        float t = Math.Clamp((blur - 1.2f) / 14.8f, 0.0f, 1.0f);
        return t > 0.0f ? MathF.Pow(t, 0.8f) : 0.0f;
    }

    private static bool IsOldFactoryClearMaterial(in GlassMaterialParams m)
    {
        if (m.Material != (uint)MaterialKind.Clear || !ApproxEq(m.TintOpacity, 0.0f))
        {
            return false;
        }
        return MaterialOpticalApproxEq(in m, MakeMaterialClear(), true, false, false) ||
               MaterialOpticalApproxEq(in m, MakeV1001Clear(false), true, false, false) ||
               MaterialOpticalApproxEq(in m, MakeV1001Clear(true), true, false, false);
    }

    private static bool IsOldFactoryLayoutForMode(in LayoutGeometryParams l, LayoutMode mode)
    {
        if (LayoutApproxEqFlags(in l, MakeLegacy0Layout(mode), false) ||
            LayoutApproxEqFlags(in l, MakeV1001Layout(mode), false))
        {
            return true;
        }
        if (mode == LayoutMode.ChromebookPill)
        {
            LayoutGeometryParams l0 = MakeLegacy0Layout(LayoutMode.ChromebookPill);
            l0.OuterMarginEnds = 24.0f;
            if (LayoutApproxEqFlags(in l, in l0, false)) return true;
        }
        if (mode == LayoutMode.Islands)
        {
            LayoutGeometryParams l0 = MakeLegacy0Layout(LayoutMode.Islands);
            l0.IslandGap = 14.0f;
            if (LayoutApproxEqFlags(in l, in l0, false)) return true;
            LayoutGeometryParams lv = MakeV1001Layout(LayoutMode.Islands);
            lv.CapsuleCornerRadius = 14.0f;
            lv.IslandGap = 14.0f;
            if (LayoutApproxEqFlags(in l, in lv, false)) return true;
        }
        if (mode == LayoutMode.IndividualElements)
        {
            LayoutGeometryParams l0 = MakeLegacy0Layout(LayoutMode.IndividualElements);
            l0.StartButton.Shape = (uint)ElementShapeKind.Circle;
            l0.StartButton.CornerRadius = 20.0f;
            l0.AppButtons = l0.StartButton;
            l0.TrayArea.Shape = (uint)ElementShapeKind.Capsule;
            l0.TrayArea.SquircleExp = 2.0f;
            l0.NotificationArea.Shape = (uint)ElementShapeKind.Capsule;
            l0.NotificationArea.SquircleExp = 2.0f;
            l0.NotificationArea.CornerRadius = 20.0f;
            if (LayoutApproxEqFlags(in l, in l0, false)) return true;
        }
        return false;
    }

    private static void SanitizeMaterialInvariants(ref GlassMaterialParams m)
    {
        if (m.Material == (uint)MaterialKind.Aero7)
        {
            m.Material = (uint)MaterialKind.Acrylic;
        }
        m.AeroReflections &= ~LegacyAeroReflectionBit;
    }

    private static void CopyPreservedLayoutPrefs(ref LayoutGeometryParams dst, in LayoutGeometryParams src)
    {
        dst.SizeMode = src.SizeMode;
        dst.CustomThicknessPx = src.CustomThicknessPx;
        dst.ClickThroughBetweenIslands = src.ClickThroughBetweenIslands;
        dst.ClickThroughBetweenIcons = src.ClickThroughBetweenIcons;
        dst.FittsEdgeExtend = src.FittsEdgeExtend;
        dst.StyleTrayOverflow = 0u;
    }

    // Idempotent migration from Legacy (schema 0) and Schema 1/2 to Schema 3.
    // Unknown future schemas (> 3) are left completely untouched.
    public static bool MigrateConfigSnapshot(ref RoundlyConfigSnapshot cfg)
    {
        uint preSchema = PresetCodec.GetSchema(cfg.ActivePresetIndex);
        if (preSchema > PresetCodec.PresetSchemaV3)
        {
            return false;
        }

        RoundlyConfigSnapshot before = cfg;
        GlassMaterialParams oldMat = cfg.BaseMaterial;
        LayoutGeometryParams oldLay = cfg.BaseLayout;

        if (preSchema == PresetCodec.PresetSchemaV3)
        {
            DecodedPresetCode d = PresetCodec.DecodePresetCode(cfg.ActivePresetIndex);
            cfg.ActivePresetIndex = PresetCodec.EncodeSchema3(d.ThemeId, d.Variant, d.CompactPref);
        }
        else if (preSchema == PresetCodec.PresetSchemaLegacy)
        {
            if (cfg.ActivePresetIndex <= 7u)
            {
                uint rawIdx = cfg.ActivePresetIndex;
                uint targetTheme = PresetCodec.LegacyToTheme(rawIdx);
                uint targetVariant = PresetCodec.LegacyToVariant(rawIdx);

                GlassMaterialParams expectedOldMat;
                LayoutMode expectedOldMode;
                switch (rawIdx)
                {
                    case 0u:
                        expectedOldMat = MakeLegacy0Ios26();
                        expectedOldMode = LayoutMode.Islands;
                        break;
                    case 1u:
                        expectedOldMat = MakeLegacy0Ios27();
                        expectedOldMode = LayoutMode.Islands;
                        break;
                    case 2u:
                        expectedOldMat = MakeLegacy0Aero7();
                        expectedOldMode = LayoutMode.Docked;
                        break;
                    case 3u:
                        expectedOldMat = MakeLegacy0Ios27();
                        expectedOldMode = LayoutMode.ChromebookPill;
                        break;
                    case 4u:
                        expectedOldMat = MakeLegacy0Acrylic();
                        expectedOldMode = LayoutMode.Islands;
                        break;
                    case 5u:
                        expectedOldMat = MakeLegacy0Ios26();
                        expectedOldMode = LayoutMode.IndividualElements;
                        break;
                    case 6u:
                        expectedOldMat = MakeMaterialClear((uint)RenderTier.T0_Static);
                        expectedOldMode = LayoutMode.Docked;
                        break;
                    case 7u:
                    default:
                        expectedOldMat = MakeLegacy0Acrylic();
                        expectedOldMode = LayoutMode.ChromebookPill;
                        break;
                }

                RoundlyConfigSnapshot targetPreset = MakePresetConfig(targetTheme, targetVariant);
                bool matIsFactory = rawIdx == 6u
                    ? IsOldFactoryClearMaterial(in oldMat)
                    : MaterialOpticalApproxEq(in oldMat, in expectedOldMat, true, false, false);

                if (matIsFactory)
                {
                    bool tierCustomized = oldMat.PreferredTier != expectedOldMat.PreferredTier;
                    cfg.BaseMaterial = targetPreset.BaseMaterial;
                    if (tierCustomized)
                    {
                        cfg.BaseMaterial.PreferredTier = oldMat.PreferredTier;
                    }
                    if (IsOldFactoryLayoutForMode(in oldLay, expectedOldMode))
                    {
                        cfg.BaseLayout = targetPreset.BaseLayout;
                        CopyPreservedLayoutPrefs(ref cfg.BaseLayout, in oldLay);
                    }
                }
                else
                {
                    targetVariant = PresetCodec.VariantCustom;
                }
                cfg.ActivePresetIndex = PresetCodec.EncodeSchema3(targetTheme, targetVariant, CompactDockPref.ThemeDefault);
            }
            else
            {
                uint targetTheme = PresetCodec.SanitizeThemeId(cfg.ActivePresetIndex & PresetCodec.PresetThemeIdMask);
                cfg.ActivePresetIndex = PresetCodec.EncodeSchema3(targetTheme, PresetCodec.VariantCustom, CompactDockPref.ThemeDefault);
            }
        }
        else
        {
            uint rawLow = cfg.ActivePresetIndex & PresetCodec.PresetThemeIdMask;
            uint savedVariant = (cfg.ActivePresetIndex >> PresetCodec.PresetVariantShift) & 0xFFu;
            uint targetTheme = PresetCodec.Schema12LowByteToTheme(rawLow);
            uint targetVariant = PresetCodec.VariantCustom;
            bool upgradedFactoryMat = false;

            if (rawLow == 0u)
            {
                if (savedVariant <= PresetCodec.LiquidFrostMax &&
                    MaterialOpticalApproxEq(
                        in oldMat,
                        MakeLiquidGlassMaterial((byte)savedVariant, oldMat.PreferredTier),
                        true, false, false))
                {
                    targetVariant = savedVariant;
                }
                else
                {
                    float estFrost = RecoverV1001LiquidFrost(oldMat.Blur);
                    GlassMaterialParams v1001Mat = MakeV1001IosLiquid(estFrost);
                    if (MaterialOpticalApproxEq(in oldMat, in v1001Mat, true, false, false))
                    {
                        int rounded = (int)MathF.Round(estFrost * 100.0f);
                        targetVariant = (uint)Math.Clamp(rounded, 0, 100);
                        uint oldTier = v1001Mat.PreferredTier;
                        cfg.BaseMaterial = MakeLiquidGlassMaterial(
                            (byte)targetVariant,
                            oldMat.PreferredTier != oldTier ? oldMat.PreferredTier : (uint)RenderTier.Auto);
                        upgradedFactoryMat = true;
                    }
                    else if (MaterialOpticalApproxEq(in oldMat, MakeLegacy0Ios26(), true, false, false))
                    {
                        targetVariant = 0u;
                        uint oldTier = MakeLegacy0Ios26().PreferredTier;
                        cfg.BaseMaterial = MakeLiquidGlassMaterial(
                            0,
                            oldMat.PreferredTier != oldTier ? oldMat.PreferredTier : (uint)RenderTier.Auto);
                        upgradedFactoryMat = true;
                    }
                    else if (MaterialOpticalApproxEq(in oldMat, MakeLegacy0Ios27(), true, false, false))
                    {
                        targetVariant = 100u;
                        uint oldTier = MakeLegacy0Ios27().PreferredTier;
                        cfg.BaseMaterial = MakeLiquidGlassMaterial(
                            100,
                            oldMat.PreferredTier != oldTier ? oldMat.PreferredTier : (uint)RenderTier.Auto);
                        upgradedFactoryMat = true;
                    }
                    else
                    {
                        targetVariant = PresetCodec.VariantCustom;
                    }
                }
            }
            else if (rawLow == 1u)
            {
                GlassMaterialParams vAero = MakeV1001Aero7();
                GlassMaterialParams lAero = MakeLegacy0Aero7();
                if (MaterialOpticalApproxEq(in oldMat, in vAero, true, false, false) ||
                    MaterialOpticalApproxEq(in oldMat, in lAero, true, false, false))
                {
                    targetVariant = PresetCodec.VariantDefault;
                    const uint oldTier = (uint)RenderTier.Auto;
                    cfg.BaseMaterial = MakeMaterialAcrylic(
                        oldMat.PreferredTier != oldTier ? oldMat.PreferredTier : (uint)RenderTier.T1_CompositionLive);
                    upgradedFactoryMat = true;
                }
                else
                {
                    targetVariant = PresetCodec.VariantCustom;
                }
            }
            else if (rawLow == 2u)
            {
                RoundlyConfigSnapshot s3 = MakePresetConfig(2u);
                if (MaterialOpticalApproxEq(in oldMat, in s3.BaseMaterial, true, false, false))
                {
                    targetVariant = PresetCodec.VariantDefault;
                }
                else if (MaterialOpticalApproxEq(in oldMat, MakeV1001ChromeOs(false), true, false, false) ||
                         MaterialOpticalApproxEq(in oldMat, MakeV1001ChromeOs(true), true, false, false))
                {
                    targetVariant = PresetCodec.VariantDefault;
                    const uint oldTier = (uint)RenderTier.T1_CompositionLive;
                    cfg.BaseMaterial = s3.BaseMaterial;
                    if (oldMat.PreferredTier != oldTier)
                    {
                        cfg.BaseMaterial.PreferredTier = oldMat.PreferredTier;
                    }
                    upgradedFactoryMat = true;
                }
                else
                {
                    targetVariant = PresetCodec.VariantCustom;
                }
            }
            else if (rawLow == 3u)
            {
                RoundlyConfigSnapshot s3 = MakePresetConfig(3u);
                if (MaterialOpticalApproxEq(in oldMat, in s3.BaseMaterial, true, false, false))
                {
                    targetVariant = PresetCodec.VariantDefault;
                }
                else if (savedVariant >= 1u && savedVariant < (uint)LinuxPalettes.Count &&
                         MaterialOpticalApproxEq(
                             in oldMat,
                             MakeLinuxPaletteMaterial(savedVariant, oldMat.PreferredTier),
                             true, false, false))
                {
                    targetVariant = savedVariant;
                }
                else if (savedVariant >= 1u && savedVariant < (uint)LinuxPalettes.Count &&
                         MaterialOpticalApproxEq(
                             in oldMat,
                             MakeV1001LinuxAcrylic(LinuxPalettes[(int)savedVariant]),
                             true, false, false))
                {
                    targetVariant = savedVariant;
                    cfg.BaseMaterial = MakeLinuxPaletteMaterial(savedVariant, oldMat.PreferredTier);
                    upgradedFactoryMat = true;
                }
                else if (MaterialOpticalApproxEq(
                             in oldMat,
                             MakeV1001LinuxAcrylic(LinuxPalettes[0]),
                             true, false, false) ||
                         MaterialOpticalApproxEq(in oldMat, MakeLegacy0Acrylic(), true, false, false))
                {
                    targetVariant = PresetCodec.VariantDefault;
                    const uint oldTier = (uint)RenderTier.T1_CompositionLive;
                    cfg.BaseMaterial = s3.BaseMaterial;
                    if (oldMat.PreferredTier != oldTier)
                    {
                        cfg.BaseMaterial.PreferredTier = oldMat.PreferredTier;
                    }
                    upgradedFactoryMat = true;
                }
                else
                {
                    targetVariant = PresetCodec.VariantCustom;
                }
            }
            else if (rawLow == 4u)
            {
                RoundlyConfigSnapshot s3 = MakePresetConfig(4u);
                if (MaterialOpticalApproxEq(in oldMat, in s3.BaseMaterial, true, false, false))
                {
                    targetVariant = PresetCodec.VariantDefault;
                }
                else if (MaterialOpticalApproxEq(in oldMat, MakeV1001LinuxCirclesCrystal(), true, false, false) ||
                         MaterialOpticalApproxEq(in oldMat, MakeLegacy0Ios26(), true, false, false))
                {
                    targetVariant = PresetCodec.VariantDefault;
                    const uint oldTier = (uint)RenderTier.Auto;
                    cfg.BaseMaterial = s3.BaseMaterial;
                    if (oldMat.PreferredTier != oldTier)
                    {
                        cfg.BaseMaterial.PreferredTier = oldMat.PreferredTier;
                    }
                    upgradedFactoryMat = true;
                }
                else
                {
                    targetVariant = PresetCodec.VariantCustom;
                }
            }
            else if (rawLow == 5u)
            {
                if (IsOldFactoryClearMaterial(in oldMat))
                {
                    targetVariant = PresetCodec.VariantDefault;
                    if (!MaterialOpticalApproxEq(in oldMat, MakeMaterialClear(oldMat.PreferredTier), true, false, false) ||
                        oldMat.AeroReflections != 0u)
                    {
                        cfg.BaseMaterial = MakeMaterialClear(oldMat.PreferredTier);
                        upgradedFactoryMat = true;
                    }
                }
                else
                {
                    targetVariant = PresetCodec.VariantCustom;
                }
            }
            else if (rawLow == 6u)
            {
                RoundlyConfigSnapshot s3 = MakePresetConfig(6u);
                if (MaterialOpticalApproxEq(in oldMat, in s3.BaseMaterial, true, false, false))
                {
                    targetVariant = PresetCodec.VariantDefault;
                }
                else if (MaterialOpticalApproxEq(in oldMat, MakeV1001Acrylic(false), true, false, false) ||
                         MaterialOpticalApproxEq(in oldMat, MakeV1001Acrylic(true), true, false, false) ||
                         MaterialOpticalApproxEq(in oldMat, MakeLegacy0Acrylic(), true, false, false))
                {
                    targetVariant = PresetCodec.VariantDefault;
                    const uint oldTier = (uint)RenderTier.T1_CompositionLive;
                    cfg.BaseMaterial = s3.BaseMaterial;
                    if (oldMat.PreferredTier != oldTier)
                    {
                        cfg.BaseMaterial.PreferredTier = oldMat.PreferredTier;
                    }
                    upgradedFactoryMat = true;
                }
                else
                {
                    targetVariant = PresetCodec.VariantCustom;
                }
            }

            if (upgradedFactoryMat)
            {
                LayoutMode oldExpectedMode = rawLow switch
                {
                    0u or 3u => LayoutMode.Islands,
                    1u or 5u => LayoutMode.Docked,
                    2u => LayoutMode.ChromebookPill,
                    4u => LayoutMode.IndividualElements,
                    _ => oldLay.Mode == (uint)LayoutMode.ChromebookPill ? LayoutMode.ChromebookPill : LayoutMode.Docked
                };
                if (IsOldFactoryLayoutForMode(in oldLay, oldExpectedMode))
                {
                    cfg.BaseLayout = MakeThemeLayout(targetTheme);
                    CopyPreservedLayoutPrefs(ref cfg.BaseLayout, in oldLay);
                }
            }

            cfg.ActivePresetIndex = PresetCodec.EncodeSchema3(targetTheme, targetVariant, CompactDockPref.ThemeDefault);
        }

        cfg.BaseLayout.StyleTrayOverflow = 0u;
        SanitizeMaterialInvariants(ref cfg.BaseMaterial);
        for (int i = 0; i < RoundlyProtocol.DynamicStateCount; i++)
        {
            var id = (DynamicStateId)i;
            StateRuleOverride st = cfg.GetState(id);
            st.Layout.StyleTrayOverflow = 0u;
            SanitizeMaterialInvariants(ref st.Material);
            cfg.SetState(id, in st);
        }

        if (preSchema < PresetCodec.PresetSchemaV3)
        {
            StateRuleOverride maxRule = cfg.GetState(DynamicStateId.MaximizedWindow);
            if (maxRule.Enabled == 1u &&
                MaterialOpticalApproxEq(in maxRule.Material, in oldMat, true, false, false) &&
                IsOldFactoryLayoutForMode(in maxRule.Layout, LayoutMode.Docked))
            {
                uint prevRuleTier = maxRule.Material.PreferredTier;
                LayoutGeometryParams prevRuleLay = maxRule.Layout;
                maxRule.Material = cfg.BaseMaterial;
                if (prevRuleTier != oldMat.PreferredTier)
                {
                    maxRule.Material.PreferredTier = prevRuleTier;
                }
                maxRule.Layout = MakeDefaultLayout(LayoutMode.Docked);
                CopyPreservedLayoutPrefs(ref maxRule.Layout, in prevRuleLay);
                cfg.SetState(DynamicStateId.MaximizedWindow, in maxRule);
            }

            StateRuleOverride batRule = cfg.GetState(DynamicStateId.BatterySaver);
            if (batRule.Enabled == 1u &&
                IsOldFactoryClearMaterial(in batRule.Material) &&
                LayoutApproxEqFlags(in batRule.Layout, in oldLay, false))
            {
                uint prevRuleTier = batRule.Material.PreferredTier;
                LayoutGeometryParams prevRuleLay = batRule.Layout;
                batRule.Material = MakeMaterialClear(prevRuleTier);
                batRule.Layout = cfg.BaseLayout;
                CopyPreservedLayoutPrefs(ref batRule.Layout, in prevRuleLay);
                cfg.SetState(DynamicStateId.BatterySaver, in batRule);
            }
        }

        return !ConfigExactEq(in before, in cfg);
    }

    public static string GetMaterialDisplayName(MaterialKind kind) => kind switch
    {
        MaterialKind.Clear => StringsService.Get("Enum_Material_Clear"),
        MaterialKind.Solid => StringsService.Get("Enum_Material_Solid"),
        MaterialKind.Acrylic => StringsService.Get("Enum_Material_Acrylic"),
        MaterialKind.WindowsBlur => "Windows Blur",
        MaterialKind.MicaEmulated => "Mica",
        MaterialKind.MicaAltEmulated => "Mica Alt",
        MaterialKind.LiquidGlassIos26 => "Liquid Glass",
        MaterialKind.LiquidGlassIos27 => "Liquid Glass (Frosted)",
        MaterialKind.Aero7 => "Acrylic (Legacy Aero)",
        _ => kind.ToString()
    };

    public static string GetLayoutModeDisplayName(LayoutMode mode) => mode switch
    {
        LayoutMode.Docked => StringsService.Get("Enum_Layout_Docked"),
        LayoutMode.ChromebookPill => StringsService.Get("Enum_Layout_ChromebookPill"),
        LayoutMode.Islands => StringsService.Get("Enum_Layout_Islands"),
        LayoutMode.IndividualElements => StringsService.Get("Enum_Layout_IndividualElements"),
        _ => mode.ToString()
    };

    public static string GetSizeModeDisplayName(TaskbarSizeMode sizeMode) => sizeMode switch
    {
        TaskbarSizeMode.Compact => StringsService.Get("Enum_Size_Compact"),
        TaskbarSizeMode.Standard => StringsService.Get("Enum_Size_Standard"),
        TaskbarSizeMode.Spacious => StringsService.Get("Enum_Size_Spacious"),
        TaskbarSizeMode.Custom => StringsService.Get("Enum_Size_Custom"),
        _ => sizeMode.ToString()
    };

    public static string GetElementShapeDisplayName(ElementShapeKind shape) => shape switch
    {
        ElementShapeKind.Default => StringsService.Get("Enum_Shape_Default"),
        ElementShapeKind.Circle => StringsService.Get("Enum_Shape_Circle"),
        ElementShapeKind.Square => StringsService.Get("Enum_Shape_Square"),
        ElementShapeKind.Squircle => StringsService.Get("Enum_Shape_Squircle"),
        ElementShapeKind.Capsule => StringsService.Get("Enum_Shape_Capsule"),
        _ => shape.ToString()
    };

    public static string GetRenderTierDisplayName(RenderTier tier) => tier switch
    {
        RenderTier.Auto => StringsService.Get("Enum_Tier_Auto"),
        RenderTier.T0_Static => StringsService.Get("Enum_Tier_T0"),
        RenderTier.T1_CompositionLive => StringsService.Get("Enum_Tier_T1"),
        RenderTier.T2_BakedExact => StringsService.Get("Enum_Tier_T2"),
        RenderTier.T3_LiveExact => StringsService.Get("Enum_Tier_Auto"),
        _ => tier.ToString()
    };

    public static string GetDynamicStateDisplayName(DynamicStateId state) => state switch
    {
        DynamicStateId.Desktop => StringsService.Get("Enum_State_0"),
        DynamicStateId.VisibleWindow => StringsService.Get("Enum_State_1"),
        DynamicStateId.MaximizedWindow => StringsService.Get("Enum_State_2"),
        DynamicStateId.StartOpen => StringsService.Get("Enum_State_3"),
        DynamicStateId.SearchOpen => StringsService.Get("Enum_State_4"),
        DynamicStateId.BatterySaver => StringsService.Get("Enum_State_5"),
        DynamicStateId.FullscreenApp => StringsService.Get("Enum_State_6"),
        _ => state.ToString()
    };

    public static string GetDynamicStateDescription(DynamicStateId state) => state switch
    {
        DynamicStateId.Desktop => StringsService.Get("Enum_StateDesc_0"),
        DynamicStateId.VisibleWindow => StringsService.Get("Enum_StateDesc_1"),
        DynamicStateId.MaximizedWindow => StringsService.Get("Enum_StateDesc_2"),
        DynamicStateId.StartOpen => StringsService.Get("Enum_StateDesc_3"),
        DynamicStateId.SearchOpen => StringsService.Get("Enum_StateDesc_4"),
        DynamicStateId.BatterySaver => StringsService.Get("Enum_StateDesc_5"),
        DynamicStateId.FullscreenApp => StringsService.Get("Enum_StateDesc_6"),
        _ => string.Empty
    };

    public static string GetTaskbarEdgeDisplayName(TaskbarEdge edge) => edge switch
    {
        TaskbarEdge.Left => StringsService.Get("Enum_Edge_Left"),
        TaskbarEdge.Top => StringsService.Get("Enum_Edge_Top"),
        TaskbarEdge.Right => StringsService.Get("Enum_Edge_Right"),
        TaskbarEdge.Bottom => StringsService.Get("Enum_Edge_Bottom"),
        _ => edge.ToString()
    };
}

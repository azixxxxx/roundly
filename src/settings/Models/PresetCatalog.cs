using Roundly.Settings.Interop;
using Roundly.Settings.Services;

namespace Roundly.Settings.Models;

public sealed class MaterialDescriptor
{
    public MaterialDescriptor(
        MaterialId id,
        MaterialKind materialKind,
        string nameKey,
        string descriptionKey)
    {
        Id = id;
        MaterialKind = materialKind;
        NameKey = nameKey;
        DescriptionKey = descriptionKey;
    }

    public MaterialId Id { get; }
    public MaterialKind MaterialKind { get; }
    public string NameKey { get; }
    public string DescriptionKey { get; }
    public string Name => StringsService.Get(NameKey);
    public string Description => StringsService.Get(DescriptionKey);
}

public static class PresetCatalog
{
    public const byte DefaultLiquidFrostVariant = 28;
    private const uint LegacyAeroReflectionBit = 1u << 0;

    public static IReadOnlyList<MaterialDescriptor> PrimaryMaterials { get; } =
    [
        new(MaterialId.LiquidGlass, MaterialKind.LiquidGlassIos26, "MatItemLiquidGlassText.Text", "Material_Desc_LiquidGlass"),
        new(MaterialId.Acrylic, MaterialKind.Acrylic, "Material_WinUiAcrylicName", "Material_Desc_Acrylic"),
        new(MaterialId.Mica, MaterialKind.MicaEmulated, "MatItemMicaText.Text", "Material_Desc_Mica"),
        new(MaterialId.Solid, MaterialKind.Solid, "MatItemSolidText.Text", "Material_Desc_Solid")
    ];

    public static MaterialDescriptor? GetMaterialDescriptor(MaterialId id)
    {
        foreach (MaterialDescriptor desc in PrimaryMaterials)
        {
            if (desc.Id == id)
            {
                return desc;
            }
        }
        return null;
    }

    public static MaterialDescriptor GetMaterialDescriptorOrDefault(MaterialId id)
        => GetMaterialDescriptor(id) ?? PrimaryMaterials[0];

    private static float Lerp(float a, float b, float t) => a + (b - a) * t;

    private static float EvalQuad(float y0, float yMid, float y1, float t)
    {
        float u = 1.0f - t;
        float ctrl = 2.0f * yMid - 0.5f * (y0 + y1);
        return u * u * y0 + 2.0f * u * t * ctrl + t * t * y1;
    }

    private static float FiniteClamp(float value, float lo, float hi, float fallback)
        => float.IsFinite(value) ? Math.Clamp(value, lo, hi) : fallback;

    // v1.3 liquid-glass (D1): mirror of normalize_liquid_render_optics in roundly_presets.h.
    // Keeps custom/preview/old render copies finite and inside preset ranges without touching
    // stored snapshots, codec IDs or migration detection.
    public static GlassMaterialParams NormalizeLiquidRenderOptics(in GlassMaterialParams material)
    {
        GlassMaterialParams m = material;
        if (m.Material == (uint)MaterialKind.LiquidGlassIos26 ||
            m.Material == (uint)MaterialKind.LiquidGlassIos27)
        {
            m.EdgeWidth = FiniteClamp(m.EdgeWidth, 8.0f, 12.0f, 10.0f);
            m.SpecularSharpness = FiniteClamp(m.SpecularSharpness, 14.0f, 24.0f, 19.0f);
            m.Dispersion = FiniteClamp(m.Dispersion, 0.0f, 0.55f, 0.0f);
        }
        return m;
    }

    // Continuous quadratic frost curve matching roundly_presets.h across 0..100:
    // blur: 1.2 -> 4.5 -> 10.0; refraction: 1.00 -> 0.72 -> 0.32;
    // tintOpacity: 0.08 -> 0.18 -> 0.38; dispersion: 0.55 -> 0.30 -> 0.08; saturation: 1.08 -> 1.03 -> 1.00.
    public static GlassMaterialParams MakeLiquidGlassMaterial(
        byte frostLevel0To100,
        uint preferredTier = (uint)RenderTier.Auto)
    {
        byte clampedLevel = frostLevel0To100 > 100 ? (byte)100 : frostLevel0To100;
        float f = clampedLevel / 100.0f;

        return NormalizeLiquidRenderOptics(new GlassMaterialParams
        {
            Material = (uint)(clampedLevel >= 50 ? MaterialKind.LiquidGlassIos27 : MaterialKind.LiquidGlassIos26),
            PreferredTier = preferredTier,
            Refraction = EvalQuad(1.00f, 0.72f, 0.32f, f),
            EdgeWidth = Lerp(12.0f, 8.0f, f),
            Dispersion = EvalQuad(0.55f, 0.30f, 0.08f, f),
            Blur = EvalQuad(1.2f, 4.5f, 10.0f, f),
            Saturation = EvalQuad(1.08f, 1.03f, 1.00f, f),
            SmoothK = 0.0f,
            TintR = 0x22 / 255.0f,
            TintG = 0x30 / 255.0f,
            TintB = 0x3D / 255.0f,
            TintOpacity = EvalQuad(0.08f, 0.18f, 0.38f, f),
            RimDarkening = Lerp(0.025f, 0.08f, f),
            SpecularIntensity = Lerp(0.45f, 0.20f, f),
            SpecularSharpness = Lerp(24.0f, 14.0f, f),
            Fresnel = Lerp(1.00f, 0.60f, f),
            LightDirX = -0.52f,
            LightDirY = -0.85f,
            AeroReflections = 0u
        });
    }

    public static MaterialId MaterialIdFromKind(MaterialKind kind) => kind switch
    {
        MaterialKind.Clear => MaterialId.Clear,
        MaterialKind.Solid => MaterialId.Solid,
        MaterialKind.Acrylic or MaterialKind.Aero7 => MaterialId.Acrylic,
        MaterialKind.WindowsBlur => MaterialId.Blur,
        MaterialKind.MicaEmulated => MaterialId.Mica,
        MaterialKind.MicaAltEmulated => MaterialId.MicaAlt,
        MaterialKind.LiquidGlassIos26 or MaterialKind.LiquidGlassIos27 or _ => MaterialId.LiquidGlass
    };

    public static GlassMaterialParams MakeMaterial(
        MaterialId id,
        uint variant = PresetCodec.VariantDefault,
        uint preferredTier = (uint)RenderTier.Auto)
    {
        switch (id)
        {
            case MaterialId.LiquidGlass:
            {
                byte frost = variant <= PresetCodec.LiquidFrostMax ? (byte)variant : DefaultLiquidFrostVariant;
                return MakeLiquidGlassMaterial(frost, preferredTier);
            }
            case MaterialId.Clear:
                return new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.Clear,
                    PreferredTier = preferredTier == (uint)RenderTier.Auto ? (uint)RenderTier.T0_Static : preferredTier,
                    Saturation = 1.00f,
                    LightDirX = -0.52f,
                    LightDirY = -0.85f
                };
            case MaterialId.Mica:
                return new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.MicaEmulated,
                    PreferredTier = preferredTier,
                    Blur = 0.0f,
                    Saturation = 1.42f,
                    TintR = 0x2B / 255.0f,
                    TintG = 0x30 / 255.0f,
                    TintB = 0x3A / 255.0f,
                    TintOpacity = 0.56f,
                    SpecularIntensity = 0.08f,
                    SpecularSharpness = 16.0f,
                    Fresnel = 0.16f,
                    LightDirX = -0.52f,
                    LightDirY = -0.85f
                };
            case MaterialId.MicaAlt:
                return new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.MicaAltEmulated,
                    PreferredTier = preferredTier,
                    Blur = 0.0f,
                    Saturation = 1.48f,
                    TintR = 0x1B / 255.0f,
                    TintG = 0x20 / 255.0f,
                    TintB = 0x28 / 255.0f,
                    TintOpacity = 0.44f,
                    SpecularIntensity = 0.09f,
                    SpecularSharpness = 16.0f,
                    Fresnel = 0.18f,
                    LightDirX = -0.52f,
                    LightDirY = -0.85f
                };
            case MaterialId.Blur:
                return new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.WindowsBlur,
                    PreferredTier = preferredTier,
                    Blur = 18.0f,
                    Saturation = 1.12f,
                    TintR = 0x1E / 255.0f,
                    TintG = 0x26 / 255.0f,
                    TintB = 0x32 / 255.0f,
                    TintOpacity = 0.14f,
                    SpecularIntensity = 0.08f,
                    SpecularSharpness = 14.0f,
                    Fresnel = 0.16f,
                    LightDirX = -0.52f,
                    LightDirY = -0.85f
                };
            case MaterialId.Solid:
                return new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.Solid,
                    PreferredTier = preferredTier,
                    Blur = 0.0f,
                    Saturation = 1.00f,
                    TintR = 0x18 / 255.0f,
                    TintG = 0x1B / 255.0f,
                    TintB = 0x22 / 255.0f,
                    TintOpacity = 0.96f,
                    LightDirX = -0.52f,
                    LightDirY = -0.85f
                };
            case MaterialId.Acrylic:
            default:
                return new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.Acrylic,
                    PreferredTier = preferredTier,
                    Blur = 22.0f,
                    Saturation = 1.18f,
                    TintR = 0x2A / 255.0f,
                    TintG = 0x31 / 255.0f,
                    TintB = 0x3C / 255.0f,
                    TintOpacity = 0.22f,
                    SpecularIntensity = 0.10f,
                    SpecularSharpness = 16.0f,
                    Fresnel = 0.22f,
                    LightDirX = -0.52f,
                    LightDirY = -0.85f
                };
        }
    }

    public static GlassMaterialParams MakeDefaultMaterial(MaterialKind kind) => kind switch
    {
        MaterialKind.LiquidGlassIos26 => MakeMaterial(MaterialId.LiquidGlass, DefaultLiquidFrostVariant),
        MaterialKind.LiquidGlassIos27 => MakeMaterial(MaterialId.LiquidGlass, 50u),
        _ => MakeMaterial(MaterialIdFromKind(kind))
    };

    public static GlassMaterialParams MakeMaterialClear(uint preferredTier = (uint)RenderTier.T0_Static)
        => MakeMaterial(MaterialId.Clear, PresetCodec.VariantDefault, preferredTier);

    public static GlassMaterialParams MakeMaterialAcrylic(uint preferredTier = (uint)RenderTier.Auto)
        => MakeMaterial(MaterialId.Acrylic, PresetCodec.VariantDefault, preferredTier);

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

    public static StateRuleOverride[] MakeDefaultStates(
        in GlassMaterialParams baseMaterial,
        in LayoutGeometryParams baseLayout)
    {
        var states = new StateRuleOverride[RoundlyProtocol.DynamicStateCount];

        // MaximizedWindow stays disabled in fresh configs so floating docks do not auto-force Docked.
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
            Material = MakeMaterial(MaterialId.Clear, PresetCodec.VariantDefault, (uint)RenderTier.T0_Static),
            Layout = batLayout
        };

        return states;
    }

    public static RoundlyConfigSnapshot MakeMaterialConfig(
        MaterialId id,
        LayoutMode mode,
        uint variant = PresetCodec.VariantDefault,
        CompactDockPref compact = CompactDockPref.ThemeDefault,
        bool adaptive = false,
        MotionProfile motionProfile = MotionProfile.Fluid)
    {
        var cfg = new RoundlyConfigSnapshot
        {
            ProtocolVersion = RoundlyProtocol.ProtocolVersion,
            Revision = 1u,
            Enabled = 1u,
            ActivePresetIndex = PresetCodec.EncodeSchema4(id, variant, compact, adaptive, motionProfile),
            BaseMaterial = MakeMaterial(id, variant),
            BaseLayout = MakeDefaultLayout(mode)
        };
        StateRuleOverride[] defs = MakeDefaultStates(in cfg.BaseMaterial, in cfg.BaseLayout);
        for (int i = 0; i < defs.Length; i++)
        {
            cfg.SetState((DynamicStateId)i, in defs[i]);
        }
        return cfg;
    }

    public static RoundlyConfigSnapshot MakeDefaultConfig()
        => MakeMaterialConfig(
            MaterialId.LiquidGlass,
            LayoutMode.Islands,
            DefaultLiquidFrostVariant,
            CompactDockPref.ThemeDefault,
            adaptive: false);

    public static void ApplyMaterialSelection(
        ref RoundlyConfigSnapshot cfg,
        MaterialId id,
        uint variant = PresetCodec.VariantDefault)
    {
        cfg.ActivePresetIndex = PresetCodec.WithMaterial(cfg.ActivePresetIndex, id, variant);
        cfg.BaseMaterial = MakeMaterial(id, variant);
    }

    public static void ApplyLayoutSelection(ref RoundlyConfigSnapshot cfg, LayoutMode mode)
    {
        LayoutGeometryParams prev = cfg.BaseLayout;
        LayoutGeometryParams next = MakeDefaultLayout(mode);
        next.SizeMode = prev.SizeMode;
        next.CustomThicknessPx = prev.CustomThicknessPx;
        next.ClickThroughBetweenIslands = prev.ClickThroughBetweenIslands;
        next.ClickThroughBetweenIcons = prev.ClickThroughBetweenIcons;
        next.FittsEdgeExtend = prev.FittsEdgeExtend;
        next.StyleTrayOverflow = 0u;
        cfg.BaseLayout = next;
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

    private static GlassMaterialParams MakeV1001SwatchAcrylic((float R, float G, float B, bool IsLight) sw) => new()
    {
        Material = (uint)MaterialKind.Acrylic,
        PreferredTier = (uint)RenderTier.T1_CompositionLive,
        Blur = 14.0f,
        Saturation = sw.IsLight ? 1.14f : 1.28f,
        TintR = sw.R,
        TintG = sw.G,
        TintB = sw.B,
        TintOpacity = sw.IsLight ? 0.66f : 0.52f,
        RimDarkening = sw.IsLight ? 0.14f : 0.10f,
        SpecularIntensity = sw.IsLight ? 0.20f : 0.28f,
        SpecularSharpness = 12.0f,
        Fresnel = sw.IsLight ? 0.22f : 0.30f,
        LightDirX = -0.52f,
        LightDirY = -0.85f
    };

    private static GlassMaterialParams MakeV1001CirclesCrystal()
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

    private static GlassMaterialParams MakeV3PillAcrylic(uint preferredTier) => new()
    {
        Material = (uint)MaterialKind.Acrylic,
        PreferredTier = preferredTier,
        Blur = 13.0f,
        Saturation = 1.04f,
        TintR = 0x20 / 255.0f,
        TintG = 0x26 / 255.0f,
        TintB = 0x2E / 255.0f,
        TintOpacity = 0.64f,
        SpecularIntensity = 0.10f,
        SpecularSharpness = 12.0f,
        Fresnel = 0.24f,
        LightDirX = -0.52f,
        LightDirY = -0.85f
    };

    private static GlassMaterialParams MakeV3IslandsAcrylic(uint preferredTier) => new()
    {
        Material = (uint)MaterialKind.Acrylic,
        PreferredTier = preferredTier,
        Blur = 7.5f,
        Saturation = 1.00f,
        TintR = 0x10 / 255.0f,
        TintG = 0x17 / 255.0f,
        TintB = 0x1E / 255.0f,
        TintOpacity = 0.82f,
        SpecularIntensity = 0.08f,
        SpecularSharpness = 12.0f,
        Fresnel = 0.16f,
        LightDirX = -0.52f,
        LightDirY = -0.85f
    };

    private static GlassMaterialParams MakeV3CirclesGlass(uint preferredTier) => new()
    {
        Material = (uint)MaterialKind.LiquidGlassIos26,
        PreferredTier = preferredTier,
        Refraction = 6.0f,
        EdgeWidth = 10.0f,
        Dispersion = 0.25f,
        Blur = 5.0f,
        Saturation = 1.14f,
        TintR = 0x11 / 255.0f,
        TintG = 0x1D / 255.0f,
        TintB = 0x28 / 255.0f,
        TintOpacity = 0.48f,
        RimDarkening = 0.08f,
        SpecularIntensity = 0.40f,
        SpecularSharpness = 20.0f,
        Fresnel = 0.88f,
        LightDirX = -0.52f,
        LightDirY = -0.85f
    };

    private static GlassMaterialParams MakeV3Acrylic(uint preferredTier) => new()
    {
        Material = (uint)MaterialKind.Acrylic,
        PreferredTier = preferredTier,
        Blur = 16.0f,
        Saturation = 1.06f,
        TintR = 0x20 / 255.0f,
        TintG = 0x23 / 255.0f,
        TintB = 0x29 / 255.0f,
        TintOpacity = 0.72f,
        SpecularIntensity = 0.09f,
        SpecularSharpness = 12.0f,
        Fresnel = 0.20f,
        LightDirX = -0.52f,
        LightDirY = -0.85f
    };

    private static GlassMaterialParams MakeV3LiquidGlassMaterial(byte frostLevel0To100, uint preferredTier)
    {
        byte clampedLevel = frostLevel0To100 > 100 ? (byte)100 : frostLevel0To100;
        float f = clampedLevel / 100.0f;
        float s = f * f * (3.0f - 2.0f * f);
        float blurT = f > 0.0f ? MathF.Pow(f, 1.25f) : 0.0f;

        static float LerpSrgbViaLin(float c0, float c1, float t)
        {
            if (t <= 0.0f) return c0;
            if (t >= 1.0f) return c1;
            float l0 = c0 <= 0.04045f ? c0 / 12.92f : MathF.Pow((c0 + 0.055f) / 1.055f, 2.4f);
            float l1 = c1 <= 0.04045f ? c1 / 12.92f : MathF.Pow((c1 + 0.055f) / 1.055f, 2.4f);
            float lin = l0 + (l1 - l0) * t;
            return lin <= 0.0031308f ? lin * 12.92f : 1.055f * MathF.Pow(lin, 1.0f / 2.4f) - 0.055f;
        }

        return new GlassMaterialParams
        {
            Material = (uint)(clampedLevel >= 50 ? MaterialKind.LiquidGlassIos27 : MaterialKind.LiquidGlassIos26),
            PreferredTier = preferredTier,
            Refraction = Lerp(18.0f, 4.0f, s),
            EdgeWidth = Lerp(12.0f, 8.0f, s),
            Dispersion = Lerp(1.60f, 0.12f, s),
            Blur = Lerp(0.6f, 16.0f, blurT),
            Saturation = Lerp(1.18f, 1.04f, s),
            TintR = LerpSrgbViaLin(0xD8 / 255.0f, 0x29 / 255.0f, s),
            TintG = LerpSrgbViaLin(0xE9 / 255.0f, 0x37 / 255.0f, s),
            TintB = LerpSrgbViaLin(0xFA / 255.0f, 0x46 / 255.0f, s),
            TintOpacity = Lerp(0.075f, 0.58f, s),
            RimDarkening = Lerp(0.045f, 0.18f, s),
            SpecularIntensity = Lerp(0.52f, 0.20f, s),
            SpecularSharpness = Lerp(24.0f, 14.0f, s),
            Fresnel = Lerp(1.10f, 0.62f, s),
            LightDirX = -0.52f,
            LightDirY = -0.85f
        };
    }

    private static readonly (float R, float G, float B, bool IsLight)[] LegacyFactorySwatches =
    [
        (0x1E / 255.0f, 0x1E / 255.0f, 0x2E / 255.0f, false),
        (0xEF / 255.0f, 0xF1 / 255.0f, 0xF5 / 255.0f, true),
        (0x1A / 255.0f, 0x1B / 255.0f, 0x26 / 255.0f, false),
        (0x2E / 255.0f, 0x34 / 255.0f, 0x40 / 255.0f, false),
        (0x28 / 255.0f, 0x2A / 255.0f, 0x36 / 255.0f, false),
        (0x28 / 255.0f, 0x28 / 255.0f, 0x28 / 255.0f, false),
        (0x19 / 255.0f, 0x17 / 255.0f, 0x24 / 255.0f, false),
        (0x28 / 255.0f, 0x2C / 255.0f, 0x34 / 255.0f, false),
        (0x27 / 255.0f, 0x28 / 255.0f, 0x22 / 255.0f, false),
        (0x2D / 255.0f, 0x35 / 255.0f, 0x3B / 255.0f, false),
        (0x1F / 255.0f, 0x1F / 255.0f, 0x28 / 255.0f, false),
        (0x00 / 255.0f, 0x2B / 255.0f, 0x36 / 255.0f, false)
    ];

    private static bool MatchesLegacySwatchMaterial(in GlassMaterialParams m, (float R, float G, float B, bool IsLight) sw)
    {
        GlassMaterialParams v3 = MakeV3IslandsAcrylic(m.PreferredTier);
        v3.TintR = sw.R;
        v3.TintG = sw.G;
        v3.TintB = sw.B;
        v3.TintOpacity = sw.IsLight ? 0.84f : 0.82f;
        if (MaterialOpticalApproxEq(in m, in v3, true, false, false))
        {
            return true;
        }
        return MaterialOpticalApproxEq(in m, MakeV1001SwatchAcrylic(sw), true, false, false);
    }

    private static float RecoverV1001LiquidFrost(float blur)
    {
        float t = Math.Clamp((blur - 1.2f) / 14.8f, 0.0f, 1.0f);
        return t > 0.0f ? MathF.Pow(t, 0.8f) : 0.0f;
    }

    private static GlassMaterialParams MakeLegacyZeroLightDirClear(uint preferredTier = (uint)RenderTier.T0_Static) => new()
    {
        Material = (uint)MaterialKind.Clear,
        PreferredTier = preferredTier,
        Saturation = 1.00f
    };

    private static bool IsOldFactoryClearMaterial(in GlassMaterialParams m)
    {
        if (m.Material != (uint)MaterialKind.Clear || !ApproxEq(m.TintOpacity, 0.0f))
        {
            return false;
        }
        return MaterialOpticalApproxEq(in m, MakeMaterial(MaterialId.Clear), true, false, false) ||
               MaterialOpticalApproxEq(in m, MakeLegacyZeroLightDirClear(), true, false, false) ||
               MaterialOpticalApproxEq(in m, MakeV1001Clear(false), true, false, false) ||
               MaterialOpticalApproxEq(in m, MakeV1001Clear(true), true, false, false);
    }

    private static void SanitizeMaterialInvariants(ref GlassMaterialParams m)
    {
        if (m.Material == (uint)MaterialKind.Aero7)
        {
            m.Material = (uint)MaterialKind.Acrylic;
        }
        m.AeroReflections &= ~LegacyAeroReflectionBit;
    }

    private static uint PreserveCustomTier(uint oldTier, uint expectedOldFactoryTier, uint targetDefaultTier)
        => oldTier != expectedOldFactoryTier ? oldTier : targetDefaultTier;

    private static bool IsManualNonPresetMaterialKind(uint mat) => (MaterialKind)mat switch
    {
        MaterialKind.Clear or
        MaterialKind.Solid or
        MaterialKind.WindowsBlur or
        MaterialKind.MicaEmulated or
        MaterialKind.MicaAltEmulated => true,
        _ => false
    };

    // Unmodified v1.3 Schema v4 factory recipes prior to R14-W4 optical refresh.
    public static GlassMaterialParams MakeLegacyV4R13Material(
        MaterialId id,
        uint variant = PresetCodec.VariantDefault,
        uint preferredTier = (uint)RenderTier.Auto)
    {
        switch (id)
        {
            case MaterialId.LiquidGlass:
            {
                byte clampedLevel = variant <= PresetCodec.LiquidFrostMax ? (byte)variant : (byte)35;
                float f = clampedLevel / 100.0f;
                return NormalizeLiquidRenderOptics(new GlassMaterialParams
                {
                    Material = (uint)(clampedLevel >= 50 ? MaterialKind.LiquidGlassIos27 : MaterialKind.LiquidGlassIos26),
                    PreferredTier = preferredTier,
                    Refraction = EvalQuad(1.00f, 0.72f, 0.32f, f),
                    EdgeWidth = Lerp(12.0f, 8.0f, f),
                    Dispersion = EvalQuad(0.55f, 0.30f, 0.08f, f),
                    Blur = EvalQuad(1.2f, 4.5f, 10.0f, f),
                    Saturation = EvalQuad(1.08f, 1.03f, 1.00f, f),
                    SmoothK = 0.0f,
                    TintR = 0x26 / 255.0f,
                    TintG = 0x31 / 255.0f,
                    TintB = 0x3B / 255.0f,
                    TintOpacity = EvalQuad(0.08f, 0.18f, 0.38f, f),
                    RimDarkening = Lerp(0.045f, 0.14f, f),
                    SpecularIntensity = Lerp(0.45f, 0.20f, f),
                    SpecularSharpness = Lerp(24.0f, 14.0f, f),
                    Fresnel = Lerp(1.00f, 0.60f, f),
                    LightDirX = -0.52f,
                    LightDirY = -0.85f,
                    AeroReflections = 0u
                });
            }
            case MaterialId.Clear:
                return MakeMaterial(MaterialId.Clear, PresetCodec.VariantDefault, preferredTier);
            case MaterialId.Mica:
                return new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.MicaEmulated,
                    PreferredTier = preferredTier,
                    Blur = 0.0f,
                    Saturation = 1.00f,
                    TintR = 0x20 / 255.0f,
                    TintG = 0x20 / 255.0f,
                    TintB = 0x20 / 255.0f,
                    TintOpacity = 0.80f,
                    SpecularIntensity = 0.08f,
                    SpecularSharpness = 16.0f,
                    Fresnel = 0.16f,
                    LightDirX = -0.52f,
                    LightDirY = -0.85f
                };
            case MaterialId.MicaAlt:
                return new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.MicaAltEmulated,
                    PreferredTier = preferredTier,
                    Blur = 0.0f,
                    Saturation = 1.00f,
                    TintR = 0x12 / 255.0f,
                    TintG = 0x12 / 255.0f,
                    TintB = 0x12 / 255.0f,
                    TintOpacity = 0.55f,
                    SpecularIntensity = 0.09f,
                    SpecularSharpness = 16.0f,
                    Fresnel = 0.18f,
                    LightDirX = -0.52f,
                    LightDirY = -0.85f
                };
            case MaterialId.Blur:
                return new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.WindowsBlur,
                    PreferredTier = preferredTier,
                    Blur = 14.0f,
                    Saturation = 1.04f,
                    TintR = 0x20 / 255.0f,
                    TintG = 0x24 / 255.0f,
                    TintB = 0x2A / 255.0f,
                    TintOpacity = 0.18f,
                    SpecularIntensity = 0.08f,
                    SpecularSharpness = 14.0f,
                    Fresnel = 0.16f,
                    LightDirX = -0.52f,
                    LightDirY = -0.85f
                };
            case MaterialId.Solid:
                return new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.Solid,
                    PreferredTier = preferredTier,
                    Blur = 0.0f,
                    Saturation = 1.00f,
                    TintR = 0x20 / 255.0f,
                    TintG = 0x20 / 255.0f,
                    TintB = 0x20 / 255.0f,
                    TintOpacity = 0.92f,
                    LightDirX = -0.52f,
                    LightDirY = -0.85f
                };
            case MaterialId.Acrylic:
            default:
                return new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.Acrylic,
                    PreferredTier = preferredTier,
                    Blur = 16.0f,
                    Saturation = 1.06f,
                    TintR = 0x2C / 255.0f,
                    TintG = 0x2C / 255.0f,
                    TintB = 0x2C / 255.0f,
                    TintOpacity = 0.15f,
                    SpecularIntensity = 0.09f,
                    SpecularSharpness = 16.0f,
                    Fresnel = 0.20f,
                    LightDirX = -0.52f,
                    LightDirY = -0.85f
                };
        }
    }

    private static bool TryUpgradeLegacyV4R13Material(ref GlassMaterialParams mat, MaterialId id, uint variant)
    {
        if (id == MaterialId.Clear)
        {
            return false;
        }
        if (id == MaterialId.LiquidGlass)
        {
            if (variant > PresetCodec.LiquidFrostMax)
            {
                return false;
            }
        }
        else if (variant != PresetCodec.VariantDefault)
        {
            return false;
        }

        GlassMaterialParams legacy = MakeLegacyV4R13Material(id, variant, mat.PreferredTier);
        if (!MaterialOpticalApproxEq(in mat, in legacy, compareMaterial: true, compareTier: false, compareAeroFlags: false))
        {
            return false;
        }

        mat = MakeMaterial(id, variant, mat.PreferredTier);
        return true;
    }

    // Idempotent direct migration from Legacy/v1/v2/v3 to Schema 4.
    // Unknown future schemas (> 4) are left completely untouched.
    public static bool MigrateConfigSnapshot(ref RoundlyConfigSnapshot cfg)
    {
        uint preSchema = PresetCodec.GetSchema(cfg.ActivePresetIndex);
        if (preSchema > PresetCodec.PresetSchemaV4)
        {
            return false;
        }

        RoundlyConfigSnapshot before = cfg;
        GlassMaterialParams oldMat = cfg.BaseMaterial;

        if (preSchema == PresetCodec.PresetSchemaV4)
        {
            DecodedMaterialCode d = PresetCodec.DecodeMaterialCode(cfg.ActivePresetIndex);
            cfg.ActivePresetIndex = PresetCodec.EncodeSchema4(
                d.MaterialId, d.Variant, CompactDockPref.ThemeDefault, d.AdaptiveWallpaperColor, d.MotionProfile);

            bool upgradedBase = TryUpgradeLegacyV4R13Material(ref cfg.BaseMaterial, d.MaterialId, d.Variant);
            if (!upgradedBase &&
                d.MaterialId == MaterialId.LiquidGlass &&
                (d.Variant == PresetCodec.VariantDefault || d.Variant == 35u))
            {
                uint estFrost = (uint)LiquidFrostCurve.EstimatePercent(cfg.BaseMaterial.Blur, cfg.BaseMaterial.TintOpacity);
                if (estFrost <= PresetCodec.LiquidFrostMax)
                {
                    _ = TryUpgradeLegacyV4R13Material(ref cfg.BaseMaterial, d.MaterialId, estFrost);
                }
            }
            for (int i = 0; i < RoundlyProtocol.DynamicStateCount; i++)
            {
                var stId = (DynamicStateId)i;
                StateRuleOverride st = cfg.GetState(stId);
                MaterialId stMatId = MaterialIdFromKind((MaterialKind)st.Material.Material);
                uint stVariant = stMatId == MaterialId.LiquidGlass
                    ? (uint)LiquidFrostCurve.EstimatePercent(st.Material.Blur, st.Material.TintOpacity)
                    : PresetCodec.VariantDefault;
                if (TryUpgradeLegacyV4R13Material(ref st.Material, stMatId, stVariant))
                {
                    cfg.SetState(stId, in st);
                }
            }
        }
        else
        {
            CompactDockPref newCompactPref = CompactDockPref.ThemeDefault;

            MaterialId targetMaterial = MaterialId.LiquidGlass;
            uint targetVariant = PresetCodec.VariantCustom;

            if (IsManualNonPresetMaterialKind(oldMat.Material))
            {
                targetMaterial = MaterialIdFromKind((MaterialKind)oldMat.Material);
                if (targetMaterial == MaterialId.Clear)
                {
                    if (IsOldFactoryClearMaterial(in oldMat))
                    {
                        uint tier = PreserveCustomTier(
                            oldMat.PreferredTier,
                            (uint)RenderTier.T0_Static,
                            (uint)RenderTier.T0_Static);
                        cfg.BaseMaterial = MakeMaterial(MaterialId.Clear, PresetCodec.VariantDefault, tier);
                        targetVariant = PresetCodec.VariantDefault;
                    }
                    else if (MaterialOpticalApproxEq(
                                 in oldMat, MakeMaterial(MaterialId.Clear, PresetCodec.VariantDefault, oldMat.PreferredTier),
                                 true, false, false))
                    {
                        targetVariant = PresetCodec.VariantDefault;
                    }
                    else
                    {
                        targetVariant = PresetCodec.VariantCustom;
                    }
                }
                else
                {
                    GlassMaterialParams factoryMat = MakeMaterial(targetMaterial, PresetCodec.VariantDefault, oldMat.PreferredTier);
                    GlassMaterialParams legacyFactoryMat = MakeLegacyV4R13Material(targetMaterial, PresetCodec.VariantDefault, oldMat.PreferredTier);
                    if (MaterialOpticalApproxEq(in oldMat, in factoryMat, true, false, false) ||
                        MaterialOpticalApproxEq(in oldMat, in legacyFactoryMat, true, false, false))
                    {
                        cfg.BaseMaterial = MakeMaterial(targetMaterial, PresetCodec.VariantDefault, oldMat.PreferredTier);
                        targetVariant = PresetCodec.VariantDefault;
                    }
                    else
                    {
                        targetVariant = PresetCodec.VariantCustom;
                    }
                }
            }
            else if (preSchema == PresetCodec.PresetSchemaLegacy)
            {
                if (cfg.ActivePresetIndex <= 7u)
                {
                    uint rawIdx = cfg.ActivePresetIndex;
                    GlassMaterialParams expectedOldMat;
                    uint defaultFactoryVariant = PresetCodec.VariantDefault;
                    switch (rawIdx)
                    {
                        case 0u:
                            targetMaterial = MaterialId.LiquidGlass;
                            defaultFactoryVariant = 0u;
                            expectedOldMat = MakeLegacy0Ios26();
                            break;
                        case 1u:
                            targetMaterial = MaterialId.LiquidGlass;
                            defaultFactoryVariant = 100u;
                            expectedOldMat = MakeLegacy0Ios27();
                            break;
                        case 2u:
                            targetMaterial = MaterialId.Acrylic;
                            expectedOldMat = MakeLegacy0Aero7();
                            break;
                        case 3u:
                            targetMaterial = MaterialId.Acrylic;
                            expectedOldMat = MakeLegacy0Ios27();
                            break;
                        case 4u:
                        case 7u:
                        default:
                            targetMaterial = MaterialId.Acrylic;
                            expectedOldMat = MakeLegacy0Acrylic();
                            break;
                        case 5u:
                            targetMaterial = MaterialId.LiquidGlass;
                            defaultFactoryVariant = 0u;
                            expectedOldMat = MakeLegacy0Ios26();
                            break;
                        case 6u:
                            targetMaterial = MaterialId.Clear;
                            expectedOldMat = MakeMaterial(MaterialId.Clear, PresetCodec.VariantDefault, (uint)RenderTier.T0_Static);
                            break;
                    }

                    if (MaterialOpticalApproxEq(in oldMat, in expectedOldMat, true, false, false))
                    {
                        uint tier = PreserveCustomTier(
                            oldMat.PreferredTier,
                            expectedOldMat.PreferredTier,
                            (uint)RenderTier.Auto);
                        cfg.BaseMaterial = MakeMaterial(targetMaterial, defaultFactoryVariant, tier);
                        targetVariant = defaultFactoryVariant;
                    }
                    else
                    {
                        targetVariant = PresetCodec.VariantCustom;
                    }
                }
                else
                {
                    DecodedMaterialCode decoded = PresetCodec.DecodeMaterialCode(cfg.ActivePresetIndex);
                    targetMaterial = decoded.MaterialId;
                    targetVariant = PresetCodec.VariantCustom;
                }
            }
            else
            {
                uint rawLow = cfg.ActivePresetIndex & PresetCodec.PresetThemeIdMask;
                uint savedVariant = (cfg.ActivePresetIndex >> PresetCodec.PresetVariantShift) & 0xFFu;

                if (rawLow == 0u)
                {
                    targetMaterial = MaterialId.LiquidGlass;
                    if (savedVariant <= PresetCodec.LiquidFrostMax &&
                        (MaterialOpticalApproxEq(
                             in oldMat,
                             MakeLiquidGlassMaterial((byte)savedVariant, oldMat.PreferredTier),
                             true, false, false) ||
                         MaterialOpticalApproxEq(
                             in oldMat,
                             MakeLegacyV4R13Material(MaterialId.LiquidGlass, savedVariant, oldMat.PreferredTier),
                             true, false, false)))
                    {
                        uint tier = PreserveCustomTier(oldMat.PreferredTier, (uint)RenderTier.Auto, (uint)RenderTier.Auto);
                        cfg.BaseMaterial = MakeLiquidGlassMaterial((byte)savedVariant, tier);
                        targetVariant = savedVariant;
                    }
                    else if (savedVariant <= PresetCodec.LiquidFrostMax &&
                             MaterialOpticalApproxEq(
                                 in oldMat,
                                 MakeV3LiquidGlassMaterial((byte)savedVariant, oldMat.PreferredTier),
                                 true, false, false))
                    {
                        targetVariant = savedVariant;
                        uint tier = PreserveCustomTier(oldMat.PreferredTier, (uint)RenderTier.Auto, (uint)RenderTier.Auto);
                        cfg.BaseMaterial = MakeLiquidGlassMaterial((byte)savedVariant, tier);
                    }
                    else
                    {
                        float estFrost = RecoverV1001LiquidFrost(oldMat.Blur);
                        GlassMaterialParams v1001Mat = MakeV1001IosLiquid(estFrost);
                        if (MaterialOpticalApproxEq(in oldMat, in v1001Mat, true, false, false))
                        {
                            int rounded = (int)MathF.Round(estFrost * 100.0f);
                            targetVariant = (uint)Math.Clamp(rounded, 0, 100);
                            uint tier = PreserveCustomTier(oldMat.PreferredTier, v1001Mat.PreferredTier, (uint)RenderTier.Auto);
                            cfg.BaseMaterial = MakeLiquidGlassMaterial((byte)targetVariant, tier);
                        }
                        else if (MaterialOpticalApproxEq(in oldMat, MakeLegacy0Ios26(), true, false, false))
                        {
                            targetVariant = 0u;
                            uint tier = PreserveCustomTier(oldMat.PreferredTier, MakeLegacy0Ios26().PreferredTier, (uint)RenderTier.Auto);
                            cfg.BaseMaterial = MakeLiquidGlassMaterial(0, tier);
                        }
                        else if (MaterialOpticalApproxEq(in oldMat, MakeLegacy0Ios27(), true, false, false))
                        {
                            targetVariant = 100u;
                            uint tier = PreserveCustomTier(oldMat.PreferredTier, MakeLegacy0Ios27().PreferredTier, (uint)RenderTier.Auto);
                            cfg.BaseMaterial = MakeLiquidGlassMaterial(100, tier);
                        }
                        else
                        {
                            targetVariant = PresetCodec.VariantCustom;
                        }
                    }
                }
                else if (rawLow == 1u)
                {
                    targetMaterial = MaterialId.Acrylic;
                    GlassMaterialParams vAero = MakeV1001Aero7();
                    GlassMaterialParams lAero = MakeLegacy0Aero7();
                    GlassMaterialParams r13Acrylic = MakeLegacyV4R13Material(MaterialId.Acrylic, PresetCodec.VariantDefault, oldMat.PreferredTier);
                    if (MaterialOpticalApproxEq(in oldMat, in vAero, true, false, false) ||
                        MaterialOpticalApproxEq(in oldMat, in lAero, true, false, false) ||
                        MaterialOpticalApproxEq(in oldMat, in r13Acrylic, true, false, false))
                    {
                        uint tier = PreserveCustomTier(oldMat.PreferredTier, (uint)RenderTier.Auto, (uint)RenderTier.Auto);
                        cfg.BaseMaterial = MakeMaterial(MaterialId.Acrylic, PresetCodec.VariantDefault, tier);
                        targetVariant = PresetCodec.VariantDefault;
                    }
                    else
                    {
                        targetVariant = PresetCodec.VariantCustom;
                    }
                }
                else if (rawLow == 2u)
                {
                    targetMaterial = MaterialId.Acrylic;
                    if (MaterialOpticalApproxEq(
                            in oldMat, MakeMaterial(MaterialId.Acrylic, PresetCodec.VariantDefault, oldMat.PreferredTier),
                            true, false, false))
                    {
                        targetVariant = PresetCodec.VariantDefault;
                    }
                    else if (MaterialOpticalApproxEq(
                                 in oldMat,
                                 MakeLegacyV4R13Material(MaterialId.Acrylic, PresetCodec.VariantDefault, oldMat.PreferredTier),
                                 true, false, false))
                    {
                        uint tier = PreserveCustomTier(oldMat.PreferredTier, (uint)RenderTier.Auto, (uint)RenderTier.Auto);
                        cfg.BaseMaterial = MakeMaterial(MaterialId.Acrylic, PresetCodec.VariantDefault, tier);
                        targetVariant = PresetCodec.VariantDefault;
                    }
                    else if (MaterialOpticalApproxEq(in oldMat, MakeV3PillAcrylic(oldMat.PreferredTier), true, false, false))
                    {
                        uint tier = PreserveCustomTier(oldMat.PreferredTier, (uint)RenderTier.Auto, (uint)RenderTier.Auto);
                        cfg.BaseMaterial = MakeMaterial(MaterialId.Acrylic, PresetCodec.VariantDefault, tier);
                        targetVariant = PresetCodec.VariantDefault;
                    }
                    else if (MaterialOpticalApproxEq(in oldMat, MakeV1001ChromeOs(false), true, false, false) ||
                             MaterialOpticalApproxEq(in oldMat, MakeV1001ChromeOs(true), true, false, false))
                    {
                        uint tier = PreserveCustomTier(oldMat.PreferredTier, (uint)RenderTier.T1_CompositionLive, (uint)RenderTier.Auto);
                        cfg.BaseMaterial = MakeMaterial(MaterialId.Acrylic, PresetCodec.VariantDefault, tier);
                        targetVariant = PresetCodec.VariantDefault;
                    }
                    else
                    {
                        targetVariant = PresetCodec.VariantCustom;
                    }
                }
                else if (rawLow == 3u)
                {
                    targetMaterial = MaterialId.Acrylic;
                    bool matchedFactory = false;
                    const uint factoryTier = (uint)RenderTier.T1_CompositionLive;

                    if (MaterialOpticalApproxEq(
                            in oldMat, MakeMaterial(MaterialId.Acrylic, PresetCodec.VariantDefault, oldMat.PreferredTier),
                            true, false, false))
                    {
                        targetVariant = PresetCodec.VariantDefault;
                        matchedFactory = true;
                    }
                    else if (MaterialOpticalApproxEq(
                                 in oldMat,
                                 MakeLegacyV4R13Material(MaterialId.Acrylic, PresetCodec.VariantDefault, oldMat.PreferredTier),
                                 true, false, false))
                    {
                        matchedFactory = true;
                        uint tier = PreserveCustomTier(oldMat.PreferredTier, factoryTier, (uint)RenderTier.Auto);
                        cfg.BaseMaterial = MakeMaterial(MaterialId.Acrylic, PresetCodec.VariantDefault, tier);
                        targetVariant = PresetCodec.VariantDefault;
                    }
                    else if (MaterialOpticalApproxEq(in oldMat, MakeV3IslandsAcrylic(oldMat.PreferredTier), true, false, false))
                    {
                        matchedFactory = true;
                        uint tier = PreserveCustomTier(oldMat.PreferredTier, factoryTier, (uint)RenderTier.Auto);
                        cfg.BaseMaterial = MakeMaterial(MaterialId.Acrylic, PresetCodec.VariantDefault, tier);
                        targetVariant = PresetCodec.VariantDefault;
                    }
                    else
                    {
                        foreach (var sw in LegacyFactorySwatches)
                        {
                            if (MatchesLegacySwatchMaterial(in oldMat, sw))
                            {
                                matchedFactory = true;
                                uint tier = PreserveCustomTier(oldMat.PreferredTier, factoryTier, (uint)RenderTier.Auto);
                                cfg.BaseMaterial = MakeMaterial(MaterialId.Acrylic, PresetCodec.VariantDefault, tier);
                                targetVariant = PresetCodec.VariantDefault;
                                break;
                            }
                        }
                        if (!matchedFactory &&
                            MaterialOpticalApproxEq(in oldMat, MakeLegacy0Acrylic(), true, false, false))
                        {
                            matchedFactory = true;
                            uint tier = PreserveCustomTier(oldMat.PreferredTier, factoryTier, (uint)RenderTier.Auto);
                            cfg.BaseMaterial = MakeMaterial(MaterialId.Acrylic, PresetCodec.VariantDefault, tier);
                            targetVariant = PresetCodec.VariantDefault;
                        }
                    }
                    if (!matchedFactory)
                    {
                        targetVariant = PresetCodec.VariantCustom;
                    }
                }
                else if (rawLow == 4u)
                {
                    targetMaterial = MaterialId.LiquidGlass;
                    if (MaterialOpticalApproxEq(in oldMat, MakeLiquidGlassMaterial(0, oldMat.PreferredTier), true, false, false))
                    {
                        targetVariant = 0u;
                    }
                    else if (MaterialOpticalApproxEq(
                                 in oldMat,
                                 MakeLegacyV4R13Material(MaterialId.LiquidGlass, 0u, oldMat.PreferredTier),
                                 true, false, false))
                    {
                        uint tier = PreserveCustomTier(oldMat.PreferredTier, (uint)RenderTier.Auto, (uint)RenderTier.Auto);
                        cfg.BaseMaterial = MakeLiquidGlassMaterial(0, tier);
                        targetVariant = 0u;
                    }
                    else if (MaterialOpticalApproxEq(in oldMat, MakeV3CirclesGlass(oldMat.PreferredTier), true, false, false) ||
                             MaterialOpticalApproxEq(in oldMat, MakeV1001CirclesCrystal(), true, false, false) ||
                             MaterialOpticalApproxEq(in oldMat, MakeLegacy0Ios26(), true, false, false))
                    {
                        uint tier = PreserveCustomTier(oldMat.PreferredTier, (uint)RenderTier.Auto, (uint)RenderTier.Auto);
                        cfg.BaseMaterial = MakeLiquidGlassMaterial(0, tier);
                        targetVariant = 0u;
                    }
                    else
                    {
                        targetVariant = PresetCodec.VariantCustom;
                    }
                }
                else if (rawLow == 5u)
                {
                    targetMaterial = MaterialId.Clear;
                    targetVariant = PresetCodec.VariantCustom;
                }
                else if (rawLow == 6u)
                {
                    targetMaterial = MaterialId.Acrylic;
                    const uint oldT1 = (uint)RenderTier.T1_CompositionLive;
                    if (MaterialOpticalApproxEq(
                            in oldMat, MakeMaterial(MaterialId.Acrylic, PresetCodec.VariantDefault, oldMat.PreferredTier),
                            true, false, false))
                    {
                        targetVariant = PresetCodec.VariantDefault;
                    }
                    else if (MaterialOpticalApproxEq(
                                 in oldMat,
                                 MakeLegacyV4R13Material(MaterialId.Acrylic, PresetCodec.VariantDefault, oldMat.PreferredTier),
                                 true, false, false))
                    {
                        uint tier = PreserveCustomTier(oldMat.PreferredTier, oldT1, (uint)RenderTier.Auto);
                        cfg.BaseMaterial = MakeMaterial(MaterialId.Acrylic, PresetCodec.VariantDefault, tier);
                        targetVariant = PresetCodec.VariantDefault;
                    }
                    else if (MaterialOpticalApproxEq(in oldMat, MakeV3Acrylic(oldMat.PreferredTier), true, false, false) ||
                             MaterialOpticalApproxEq(in oldMat, MakeV1001Acrylic(false), true, false, false) ||
                             MaterialOpticalApproxEq(in oldMat, MakeV1001Acrylic(true), true, false, false) ||
                             MaterialOpticalApproxEq(in oldMat, MakeLegacy0Acrylic(), true, false, false))
                    {
                        uint tier = PreserveCustomTier(oldMat.PreferredTier, oldT1, (uint)RenderTier.Auto);
                        cfg.BaseMaterial = MakeMaterial(MaterialId.Acrylic, PresetCodec.VariantDefault, tier);
                        targetVariant = PresetCodec.VariantDefault;
                    }
                    else
                    {
                        targetVariant = PresetCodec.VariantCustom;
                    }
                }
                else
                {
                    targetMaterial = MaterialIdFromKind((MaterialKind)oldMat.Material);
                    targetVariant = PresetCodec.VariantCustom;
                }
            }

            cfg.ActivePresetIndex = PresetCodec.EncodeSchema4(
                targetMaterial,
                targetVariant,
                newCompactPref,
                adaptiveWallpaperColor: false,
                motionProfile: MotionProfile.Fluid);
        }

        // Preserve saved BaseLayout and all 7 StateRuleOverrides; enforce global safety invariants.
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

        return !ConfigExactEq(in before, in cfg);
    }

    public static string GetMaterialDisplayName(MaterialId id) => id switch
    {
        MaterialId.LiquidGlass => StringsService.Get("MatItemLiquidGlassText.Text"),
        MaterialId.Mica => StringsService.Get("MatItemMicaText.Text"),
        MaterialId.MicaAlt => StringsService.Get("MatItemMicaAltText.Text"),
        MaterialId.Acrylic => StringsService.Get("Material_WinUiAcrylicName"),
        MaterialId.Blur => StringsService.Get("Material_WinUiBlurName"),
        MaterialId.Clear => StringsService.Get("MatItemClearText.Text"),
        MaterialId.Solid => StringsService.Get("MatItemSolidText.Text"),
        _ => id.ToString()
    };

    public static string GetMaterialDisplayName(MaterialKind kind) => kind switch
    {
        MaterialKind.Clear => StringsService.Get("Enum_Material_Clear"),
        MaterialKind.Solid => StringsService.Get("Enum_Material_Solid"),
        MaterialKind.Acrylic or MaterialKind.Aero7 => StringsService.Get("Material_WinUiAcrylicName"),
        MaterialKind.WindowsBlur => StringsService.Get("Material_WinUiBlurName"),
        MaterialKind.MicaEmulated => StringsService.Get("MatItemMicaText.Text"),
        MaterialKind.MicaAltEmulated => StringsService.Get("MatItemMicaAltText.Text"),
        MaterialKind.LiquidGlassIos26 or MaterialKind.LiquidGlassIos27 => StringsService.Get("MatItemLiquidGlassText.Text"),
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
        RenderTier.T3_LiveExact => StringsService.Get("Enum_Tier_T3"),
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

    public static string GetFallbackReasonDisplayName(AppearanceFallbackReason reason) => reason switch
    {
        AppearanceFallbackReason.LiveWallpaper => StringsService.Get("FallbackReason_LiveWallpaper"),
        AppearanceFallbackReason.BatterySaver => StringsService.Get("FallbackReason_BatterySaver"),
        AppearanceFallbackReason.SoftwareAdapter => StringsService.Get("FallbackReason_SoftwareAdapter"),
        AppearanceFallbackReason.GpuBudget => StringsService.Get("FallbackReason_GpuBudget"),
        AppearanceFallbackReason.NoStaticImage => StringsService.Get("FallbackReason_NoStaticImage"),
        AppearanceFallbackReason.WallpaperBrushUnavailable => StringsService.Get("FallbackReason_WallpaperBrushUnavailable"),
        AppearanceFallbackReason.HostBackdropUnavailable => StringsService.Get("FallbackReason_HostBackdropUnavailable"),
        AppearanceFallbackReason.TransparencyDisabled => StringsService.Get("FallbackReason_TransparencyDisabled"),
        AppearanceFallbackReason.HighContrast => StringsService.Get("FallbackReason_HighContrast"),
        AppearanceFallbackReason.SurfaceUnavailable => StringsService.Get("FallbackReason_SurfaceUnavailable"),
        AppearanceFallbackReason.LegacyComponent => StringsService.Get("FallbackReason_LegacyComponent"),
        AppearanceFallbackReason.DeviceLost => StringsService.Get("FallbackReason_DeviceLost"),
        AppearanceFallbackReason.AnalysisUnavailable => StringsService.Get("FallbackReason_AnalysisUnavailable"),
        _ => StringsService.Format("FallbackReason_UnknownFormat", (uint)reason)
    };
}

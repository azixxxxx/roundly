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

    public uint Index { get; }
    public string Name => _nameKey is not null ? StringsService.Get(_nameKey) : _fixedName;
    public string Subtitle => StringsService.Get(_subtitleKey);
    public string MaterialBadge { get; }
    public string LayoutBadge => StringsService.Get(_layoutBadgeKey);
    public string AccentHex { get; }
    public string SecondaryHex { get; }
    public string GlassTintHex { get; }
}

public static class PresetCatalog
{
    public static IReadOnlyList<PresetDescriptor> Presets { get; } = (PresetDescriptor[])
    [
        new(
            0,
            "iOS 26 Liquid Glass",
            null,
            "Presets_Desc_0",
            "iOS 26 Glass",
            "Presets_Tag_Islands",
            "#5CA8FF",
            "#A97BFF",
            "#38FFFFFF"),
        new(
            1,
            "iOS 27 Liquid Glass",
            null,
            "Presets_Desc_1",
            "iOS 27 Glass",
            "Presets_Tag_Islands",
            "#70B8FF",
            "#4AD7C5",
            "#52E8F0FF"),
        new(
            2,
            "Windows 7 Aero Glass",
            null,
            "Presets_Desc_2",
            "Aero 7",
            "Presets_Tag_Docked",
            "#4A90E2",
            "#7EC8F8",
            "#6673ADEB"),
        new(
            3,
            "ChromeOS Pill",
            null,
            "Presets_Desc_3",
            "iOS 27 Glass",
            "Presets_Tag_Capsule",
            "#5ED3A4",
            "#5496FF",
            "#4CE6EEFA"),
        new(
            4,
            "Linux Islands",
            null,
            "Presets_Desc_4",
            "Acrylic",
            "Presets_Tag_Islands",
            "#FF8F5A",
            "#C85DFF",
            "#8C24262E"),
        new(
            5,
            "Linux Floating Circles",
            null,
            "Presets_Desc_5",
            "iOS 26 Glass",
            "Presets_Tag_Individual",
            "#FF6BA9",
            "#639BFF",
            "#3CEEF4FF"),
        new(
            6,
            "Clear Minimal",
            "Presets_Name_6",
            "Presets_Desc_6",
            "Clear",
            "Presets_Tag_Docked",
            "#6E7B8B",
            "#9EB2C4",
            "#1AFFFFFF"),
        new(
            7,
            "Fluent Acrylic",
            null,
            "Presets_Desc_7",
            "Acrylic",
            "Presets_Tag_Capsule",
            "#4CC2FF",
            "#3B78E7",
            "#8823262E")
    ];

    public static GlassMaterialParams MakeMaterialIos26() => new()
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
        LightDirY = -0.8f,
        AeroReflections = 0
    };

    public static GlassMaterialParams MakeMaterialIos27() => new()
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
        LightDirY = -0.8f,
        AeroReflections = 0
    };

    public static GlassMaterialParams MakeMaterialAero7() => new()
    {
        Material = (uint)MaterialKind.Aero7,
        PreferredTier = (uint)RenderTier.Auto,
        Refraction = 0.0f,
        EdgeWidth = 4.0f,
        Dispersion = 0.0f,
        Blur = 7.0f,
        Saturation = 1.15f,
        SmoothK = 0.0f,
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
        AeroReflections = 1
    };

    public static GlassMaterialParams MakeMaterialClear() => new()
    {
        Material = (uint)MaterialKind.Clear,
        PreferredTier = (uint)RenderTier.T0_Static,
        Saturation = 1.0f,
        TintR = 0.0f,
        TintG = 0.0f,
        TintB = 0.0f,
        TintOpacity = 0.0f
    };

    public static GlassMaterialParams MakeMaterialAcrylic() => new()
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
        MaterialKind.Aero7 => MakeMaterialAero7(),
        _ => MakeMaterialIos26()
    };

    public static LayoutGeometryParams MakeDefaultLayout(LayoutMode mode)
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
            ClickThroughBetweenIslands = 1,
            ClickThroughBetweenIcons = 0,
            FittsEdgeExtend = 1,
            StyleTrayOverflow = 1,
            StartButton = defBtn,
            AppButtons = defBtn,
            TrayArea = tray,
            NotificationArea = defBtn
        };
    }

    public static RoundlyConfigSnapshot MakePresetConfig(uint presetIndex)
    {
        uint idx = presetIndex % 8;
        var cfg = new RoundlyConfigSnapshot
        {
            ProtocolVersion = RoundlyProtocol.ProtocolVersion,
            Revision = 1,
            Enabled = 1,
            ActivePresetIndex = idx
        };

        switch (idx)
        {
            case 0:
                cfg.BaseMaterial = MakeMaterialIos26();
                cfg.BaseLayout = MakeDefaultLayout(LayoutMode.Islands);
                break;
            case 1:
                cfg.BaseMaterial = MakeMaterialIos27();
                cfg.BaseLayout = MakeDefaultLayout(LayoutMode.Islands);
                break;
            case 2:
                cfg.BaseMaterial = MakeMaterialAero7();
                cfg.BaseLayout = MakeDefaultLayout(LayoutMode.Docked);
                break;
            case 3:
                cfg.BaseMaterial = MakeMaterialIos27();
                cfg.BaseLayout = MakeDefaultLayout(LayoutMode.ChromebookPill);
                cfg.BaseLayout.OuterMarginEnds = 24.0f;
                cfg.BaseLayout.CapsuleCornerRadius = 22.0f;
                break;
            case 4:
                cfg.BaseMaterial = MakeMaterialAcrylic();
                cfg.BaseLayout = MakeDefaultLayout(LayoutMode.Islands);
                cfg.BaseLayout.IslandGap = 14.0f;
                break;
            case 5:
                cfg.BaseMaterial = MakeMaterialIos26();
                cfg.BaseLayout = MakeDefaultLayout(LayoutMode.IndividualElements);
                cfg.BaseLayout.StartButton.Shape = (uint)ElementShapeKind.Circle;
                cfg.BaseLayout.StartButton.CornerRadius = 20.0f;
                cfg.BaseLayout.AppButtons.Shape = (uint)ElementShapeKind.Circle;
                cfg.BaseLayout.AppButtons.CornerRadius = 20.0f;
                cfg.BaseLayout.TrayArea.Shape = (uint)ElementShapeKind.Capsule;
                cfg.BaseLayout.TrayArea.SquircleExp = 2.0f;
                cfg.BaseLayout.NotificationArea.Shape = (uint)ElementShapeKind.Capsule;
                cfg.BaseLayout.NotificationArea.SquircleExp = 2.0f;
                cfg.BaseLayout.NotificationArea.CornerRadius = 20.0f;
                break;
            case 6:
                cfg.BaseMaterial = MakeMaterialClear();
                cfg.BaseLayout = MakeDefaultLayout(LayoutMode.Docked);
                break;
            case 7:
            default:
                cfg.BaseMaterial = MakeMaterialAcrylic();
                cfg.BaseLayout = MakeDefaultLayout(LayoutMode.ChromebookPill);
                break;
        }

        var maxOverride = new StateRuleOverride
        {
            Enabled = 1,
            Material = cfg.BaseMaterial,
            Layout = MakeDefaultLayout(LayoutMode.Docked)
        };
        cfg.SetState(DynamicStateId.MaximizedWindow, in maxOverride);

        var batteryMat = MakeMaterialClear();
        batteryMat.PreferredTier = (uint)RenderTier.T0_Static;
        var batteryOverride = new StateRuleOverride
        {
            Enabled = 1,
            Material = batteryMat,
            Layout = cfg.BaseLayout
        };
        cfg.SetState(DynamicStateId.BatterySaver, in batteryOverride);

        return cfg;
    }

    public static string GetMaterialDisplayName(MaterialKind kind) => kind switch
    {
        MaterialKind.Clear => StringsService.Get("Enum_Material_Clear"),
        MaterialKind.Solid => StringsService.Get("Enum_Material_Solid"),
        MaterialKind.Acrylic => StringsService.Get("Enum_Material_Acrylic"),
        MaterialKind.WindowsBlur => "Windows Blur",
        MaterialKind.MicaEmulated => "Mica",
        MaterialKind.MicaAltEmulated => "Mica Alt",
        MaterialKind.LiquidGlassIos26 => "iOS 26 Liquid Glass",
        MaterialKind.LiquidGlassIos27 => "iOS 27 Liquid Glass",
        MaterialKind.Aero7 => "Windows 7 Aero Glass",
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

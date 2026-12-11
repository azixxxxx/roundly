using Roundly.Settings.Interop;

namespace Roundly.Settings.Models;

public sealed record PresetDescriptor(
    uint Index,
    string Name,
    string Subtitle,
    string MaterialBadge,
    string LayoutBadge,
    string AccentHex,
    string SecondaryHex,
    string GlassTintHex);

public static class PresetCatalog
{
    public static IReadOnlyList<PresetDescriptor> Presets { get; } =
    [
        new(
            0,
            "iOS 26 Liquid Glass",
            "Глубокая рефракция, хроматическая дисперсия и плавающие островки",
            "iOS 26 Glass",
            "Островки",
            "#5CA8FF",
            "#A97BFF",
            "#38FFFFFF"),
        new(
            1,
            "iOS 27 Liquid Glass",
            "Сбалансированное жидкое стекло с мягким размытием и контрастной кромкой",
            "iOS 27 Glass",
            "Островки",
            "#70B8FF",
            "#4AD7C5",
            "#52E8F0FF"),
        new(
            2,
            "Windows 7 Aero Glass",
            "Классическое полупрозрачное стекло Aero с диагональными бликами и стыковкой",
            "Aero 7",
            "Пристыкованная",
            "#4A90E2",
            "#7EC8F8",
            "#6673ADEB"),
        new(
            3,
            "ChromeOS Pill",
            "Единая плавающая капсула со скруглением 22 px и оптикой iOS 27",
            "iOS 27 Glass",
            "Капсула",
            "#5ED3A4",
            "#5496FF",
            "#4CE6EEFA"),
        new(
            4,
            "Linux Islands",
            "Раздельные матовые акриловые островки с увеличенным зазором 14 px",
            "Acrylic",
            "Островки",
            "#FF8F5A",
            "#C85DFF",
            "#8C24262E"),
        new(
            5,
            "Linux Floating Circles",
            "Отдельные круглые плавающие элементы с оптикой iOS 26 Liquid Glass",
            "iOS 26 Glass",
            "Отдельные",
            "#FF6BA9",
            "#639BFF",
            "#3CEEF4FF"),
        new(
            6,
            "Clear Minimal",
            "Полностью прозрачная панель задач с минимальной нагрузкой на GPU (T0)",
            "Clear",
            "Пристыкованная",
            "#6E7B8B",
            "#9EB2C4",
            "#1AFFFFFF"),
        new(
            7,
            "Fluent Acrylic",
            "Тёмный акрил Fluent 2 в компактной плавающей капсуле",
            "Acrylic",
            "Капсула",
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
            OuterMarginEdge = mode == LayoutMode.Docked ? 0.0f : 6.0f,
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
                cfg.BaseLayout.NotificationArea.Shape = (uint)ElementShapeKind.Circle;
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
        MaterialKind.Clear => "Clear (Прозрачный)",
        MaterialKind.Solid => "Solid (Сплошной)",
        MaterialKind.Acrylic => "Acrylic (Акрил)",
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
        LayoutMode.Docked => "Пристыкованная (Docked)",
        LayoutMode.ChromebookPill => "Капсула Chromebook",
        LayoutMode.Islands => "Островки Linux",
        LayoutMode.IndividualElements => "Отдельные элементы",
        _ => mode.ToString()
    };

    public static string GetSizeModeDisplayName(TaskbarSizeMode sizeMode) => sizeMode switch
    {
        TaskbarSizeMode.Compact => "Компактная (Compact)",
        TaskbarSizeMode.Standard => "Стандартная (Standard)",
        TaskbarSizeMode.Spacious => "Просторная (Spacious)",
        TaskbarSizeMode.Custom => "Своя высота (Custom)",
        _ => sizeMode.ToString()
    };

    public static string GetElementShapeDisplayName(ElementShapeKind shape) => shape switch
    {
        ElementShapeKind.Default => "По умолчанию (Default)",
        ElementShapeKind.Circle => "Круг (Circle)",
        ElementShapeKind.Square => "Квадрат (Square)",
        ElementShapeKind.Squircle => "Сквиркл (Squircle)",
        ElementShapeKind.Capsule => "Капсула (Capsule)",
        _ => shape.ToString()
    };

    public static string GetRenderTierDisplayName(RenderTier tier) => tier switch
    {
        RenderTier.Auto => "Авто (Auto)",
        RenderTier.T0_Static => "T0 — Статический",
        RenderTier.T1_CompositionLive => "T1 — Composition Live",
        RenderTier.T2_BakedExact => "T2 — Baked Exact",
        RenderTier.T3_LiveExact => "T3 — Live Exact",
        _ => tier.ToString()
    };

    public static string GetDynamicStateDisplayName(DynamicStateId state) => state switch
    {
        DynamicStateId.Desktop => "Рабочий стол",
        DynamicStateId.VisibleWindow => "Открытое окно",
        DynamicStateId.MaximizedWindow => "Развёрнутое окно",
        DynamicStateId.StartOpen => "Открыто меню «Пуск»",
        DynamicStateId.SearchOpen => "Открыт поиск",
        DynamicStateId.BatterySaver => "Экономия заряда",
        DynamicStateId.FullscreenApp => "Полноэкранное приложение",
        _ => state.ToString()
    };

    public static string GetDynamicStateDescription(DynamicStateId state) => state switch
    {
        DynamicStateId.Desktop => "Ни одно обычное окно не перекрывает рабочий стол",
        DynamicStateId.VisibleWindow => "На текущем мониторе есть видимое неразвёрнутое окно",
        DynamicStateId.MaximizedWindow => "Активное окно развёрнуто на весь экран (часто удобно стыковать панель)",
        DynamicStateId.StartOpen => "Пользователь открыл меню «Пуск»",
        DynamicStateId.SearchOpen => "Пользователь открыл системный поиск Windows",
        DynamicStateId.BatterySaver => "Система работает от батареи в режиме энергосбережения",
        DynamicStateId.FullscreenApp => "Запущена игра или видео в полноэкранном режиме",
        _ => string.Empty
    };

    public static string GetTaskbarEdgeDisplayName(TaskbarEdge edge) => edge switch
    {
        TaskbarEdge.Left => "Слева",
        TaskbarEdge.Top => "Сверху",
        TaskbarEdge.Right => "Справа",
        TaskbarEdge.Bottom => "Снизу",
        _ => edge.ToString()
    };
}

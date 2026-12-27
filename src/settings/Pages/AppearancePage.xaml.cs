using System.Globalization;
using System.Runtime.InteropServices.WindowsRuntime;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Input;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Microsoft.UI.Xaml.Navigation;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;
using Roundly.Settings.Services;
using Windows.Foundation;
using Windows.UI;
using Windows.UI.ViewManagement;

namespace Roundly.Settings.Pages;

public sealed partial class AppearancePage : Page, IDisposable
{
    private static readonly SolidColorBrush s_transparentBrush = new(Color.FromArgb(0, 0, 0, 0));
    private static readonly Color s_activeOutlineFallback = Color.FromArgb(255, 76, 194, 255);
    private static readonly Color s_idleOutlineFallback = Color.FromArgb(64, 148, 163, 184);
    private static readonly Color s_edgeActiveBgFallback = Color.FromArgb(220, 2, 132, 199);
    private static readonly Color s_pillActiveBgFallback = Color.FromArgb(255, 2, 132, 199);
    private static readonly Color s_pillActiveFgFallback = Color.FromArgb(255, 255, 255, 255);

    private static readonly FontFamily s_fluentIconFont = new("Segoe Fluent Icons");

    private static readonly (string Glyph, Color Bg, Color Fg)[] s_previewAppSpecs =
    [
        ("\uE721", Color.FromArgb(232, 42, 114, 214), Color.FromArgb(255, 240, 248, 255)),
        ("\uE8B7", Color.FromArgb(232, 217, 138, 24), Color.FromArgb(255, 255, 248, 230)),
        ("\uE774", Color.FromArgb(232, 14, 145, 204), Color.FromArgb(255, 232, 250, 255)),
        ("\uE756", Color.FromArgb(238, 26, 35, 48), Color.FromArgb(255, 74, 222, 128)),
        ("\uE943", Color.FromArgb(232, 99, 102, 241), Color.FromArgb(255, 242, 244, 255)),
        ("\uE713", Color.FromArgb(232, 100, 116, 139), Color.FromArgb(255, 241, 245, 249))
    ];

    private static readonly Color[] s_startPaneColors =
    [
        Color.FromArgb(255, 111, 212, 255),
        Color.FromArgb(255, 80, 191, 250),
        Color.FromArgb(255, 52, 164, 238),
        Color.FromArgb(255, 29, 136, 229)
    ];

    private static readonly SolidColorBrush s_miniGlyphBrush = new(Color.FromArgb(236, 236, 244, 254));
    private static readonly SolidColorBrush s_miniTrayDimBrush = new(Color.FromArgb(204, 214, 228, 245));
    private static readonly SolidColorBrush s_miniInkLightThemeBrush = new(Color.FromArgb(232, 22, 28, 36));
    private static readonly SolidColorBrush s_miniTrayLightDimBrush = new(Color.FromArgb(196, 48, 58, 72));
    private static readonly SolidColorBrush s_appTileRimBrush = new(Color.FromArgb(52, 255, 255, 255));
    private static readonly UISettings s_uiSettings = new();
    private static readonly AccessibilitySettings s_accessibilitySettings = new();

    private readonly record struct SwatchCacheKey(
        uint MonitorKey,
        uint Edge,
        uint Dpi,
        bool AdaptiveColor,
        bool SystemLight,
        ulong AnalysisGeneration,
        uint LiquidFrostVariant,
        int WidthPx,
        int HeightPx);

    private RenderPreviewBridge? _previewBridge;
    private DispatcherQueueTimer? _gpuWarmupTimer;
    private int _gpuWarmupRemaining;
    private DispatcherQueueTimer? _backdropReloadTimer;
    private int _backdropReloadRemaining;
    private DispatcherQueueTimer? _previewInitRetryTimer;
    private int _previewInitAttempts;
    private DispatcherQueueTimer? _swatchDebounceTimer;
    private uint _lastPreviewMonitorKey;
    private ulong _lastAppearanceGen;
    private TaskbarEdge _previewEdge = TaskbarEdge.Bottom;
    private bool _previewEdgeUserSelected;
    private bool _previewInitAttempted;
    private int _cardColumnsApplied;
    private bool _eventsAttached;
    private bool _suppressUiEvents = true;
    private bool _disposed;
    private TextBlock? _labelMeasurer;
    private SwatchCacheKey? _appliedSwatchKey;
    private SwatchCacheKey? _desiredSwatchKey;
    private bool _swatchRenderInFlight;
    private bool _debounceNextSwatchRender;
    private long _swatchRequestSerial;
    private bool _pointerFrameQueued;
    private bool _previewRenderingSubscribed;
    private uint _activePreviewPointerId;
    private Point _pendingPointerPoint;
    private bool _pendingPointerExited;
    private bool _hasPendingPointerPoint;
    private PreviewRectDip _fallbackBarBounds = new(18, 120, 744, 48, 10);

    public AppearancePage()
    {
        InitializeComponent();
        InitializeAccessibility();

        Loaded += AppearancePage_Loaded;
        Unloaded += AppearancePage_Unloaded;
    }

    private void InitializeAccessibility()
    {
        ToolTipService.SetToolTip(EdgeLeftBtn, StringsService.Get("PreviewEdgeLeft.Content"));
        ToolTipService.SetToolTip(EdgeTopBtn, StringsService.Get("PreviewEdgeTop.Content"));
        ToolTipService.SetToolTip(EdgeRightBtn, StringsService.Get("PreviewEdgeRight.Content"));
        ToolTipService.SetToolTip(EdgeBottomBtn, StringsService.Get("PreviewEdgeBottom.Content"));

        AutomationProperties.SetName(EdgeLeftBtn, StringsService.Get("PreviewEdgeLeft.Content"));
        AutomationProperties.SetName(EdgeTopBtn, StringsService.Get("PreviewEdgeTop.Content"));
        AutomationProperties.SetName(EdgeRightBtn, StringsService.Get("PreviewEdgeRight.Content"));
        AutomationProperties.SetName(EdgeBottomBtn, StringsService.Get("PreviewEdgeBottom.Content"));
        AutomationProperties.SetName(AdaptiveColorSwitch, StringsService.Get("AppearanceAdaptiveTitle.Text"));
        AutomationProperties.SetName(ClickThroughIslandsSwitch, StringsService.Get("LayoutClickIslandsLabel.Text"));
        AutomationProperties.SetName(ResetMaterialDefaultsBtn, StringsService.Get("MaterialResetDefaults.Content"));
        AutomationProperties.SetName(MotionFluidBtn, StringsService.Get("AppearanceMotionFluid.Content"));
        AutomationProperties.SetName(MotionCalmBtn, StringsService.Get("AppearanceMotionCalm.Content"));
        AutomationProperties.SetName(MotionInstantBtn, StringsService.Get("AppearanceMotionInstant.Content"));

        LinkAccessibleLabel(LiquidFrostSlider, LiquidFrostLabel, "AppearanceLiquidFrostTitle.Text");
        LinkAccessibleLabel(MaterialDensitySlider, MaterialDensityLabel, "AppearanceMaterialDensityTitle.Text");
        LinkAccessibleLabel(QuickRoundnessSlider, QuickRoundnessLabel, "AppearanceSliderRoundness.Text");
        LinkAccessibleLabel(OuterMarginEdgeSlider, OuterMarginEdgeLabel, "LayoutOuterMarginEdgeLabel.Text");
        LinkAccessibleLabel(IslandGapSlider, IslandGapLabel, "AppearanceCompactGapLabel.Text");
        LinkAccessibleLabel(RefractionSlider, RefractionLabel, "MaterialRefractionLabel.Text");
        LinkAccessibleLabel(QuickSpecularSlider, QuickSpecularLabel, "AppearanceSliderHighlight.Text");
        LinkAccessibleLabel(TintOpacitySlider, TintOpacityLabel, "AppearanceSliderOpacity.Text");
    }

    private static void LinkAccessibleLabel(FrameworkElement control, FrameworkElement label, string nameKey)
    {
        AutomationProperties.SetName(control, StringsService.Get(nameKey));
        AutomationProperties.SetLabeledBy(control, label);
    }

    private static bool IsHighContrast()
    {
        try
        {
            return s_accessibilitySettings.HighContrast;
        }
        catch
        {
            return false;
        }
    }

    private Brush ResolveThemeBrush(string key, Color fallback)
    {
        string dictKey = IsHighContrast()
            ? "HighContrast"
            : (ActualTheme == ElementTheme.Light ? "Light" : "Dark");
        if (Application.Current.Resources.ThemeDictionaries.TryGetValue(dictKey, out object? dictObj) &&
            dictObj is ResourceDictionary dict &&
            dict.TryGetValue(key, out object? value) &&
            value is Brush brush)
        {
            return brush;
        }
        if (Application.Current.Resources.TryGetValue(key, out object? fallbackValue) &&
            fallbackValue is Brush fallbackBrush)
        {
            return fallbackBrush;
        }
        return new SolidColorBrush(fallback);
    }

    private void OnTextScaleFactorChanged(UISettings sender, object args)
    {
        DispatcherQueue.TryEnqueue(() =>
        {
            if (_disposed || !IsLoaded) return;
            _cardColumnsApplied = 0;
            UpdateMaterialCardsGridColumns();
        });
    }

    private void AppearancePage_Loaded(object sender, RoutedEventArgs e)
    {
        if (!_eventsAttached)
        {
            AppStateService.Current.ConfigChanged += OnConfigChanged;
            AppStateService.Current.StatusChanged += OnStatusChanged;
            AppStateService.Current.AppearanceChanged += OnAppearanceChanged;
            ActualThemeChanged += AppearancePage_ActualThemeChanged;
            s_uiSettings.TextScaleFactorChanged += OnTextScaleFactorChanged;
            _eventsAttached = true;
        }

        if (!_previewEdgeUserSelected && AppStateService.Current.IsDaemonOnline)
        {
            _previewEdge = SanitizeEdge(AppStateService.Current.GetStatus().TaskbarEdge);
        }

        UpdateMaterialCardsGridColumns();
        _debounceNextSwatchRender = false;
        LoadFromState();
        RoundlyConfigSnapshot loadedCfg = AppStateService.Current.GetConfig();
        RoundlyMonitorAppearancePayload loadedAp = ResolveEffectiveAppearanceForUi(in loadedCfg);
        EnsureMaterialSwatchesUpdated(in loadedCfg, in loadedAp, forceIfNotApplied: true);
        TryInitializeNativePreview();
    }

    private void AppearancePage_Unloaded(object sender, RoutedEventArgs e)
    {
        if (_eventsAttached)
        {
            AppStateService.Current.ConfigChanged -= OnConfigChanged;
            AppStateService.Current.StatusChanged -= OnStatusChanged;
            AppStateService.Current.AppearanceChanged -= OnAppearanceChanged;
            ActualThemeChanged -= AppearancePage_ActualThemeChanged;
            s_uiSettings.TextScaleFactorChanged -= OnTextScaleFactorChanged;
            _eventsAttached = false;
        }

        _swatchDebounceTimer?.Stop();
        TeardownPreview();
    }

    private void AppearancePage_ActualThemeChanged(FrameworkElement sender, object args)
    {
        if (_disposed || !IsLoaded) return;
        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        DecodedMaterialCode decoded = PresetCodec.DecodeMaterialCode(cfg.ActivePresetIndex);
        RoundlyMonitorAppearancePayload ap = ResolveEffectiveAppearanceForUi(in cfg);
        UpdateMaterialCardsUi(decoded.MaterialId);
        UpdateShapeButtons((LayoutMode)cfg.BaseLayout.Mode);
        UpdateDensityPresetButtons(in cfg.BaseLayout);
        UpdateMotionProfileButtons(decoded.MotionProfile);
        UpdatePreviewEdgeButtons();
        UpdateSwatchSelection(cfg.BaseMaterial.TintR, cfg.BaseMaterial.TintG, cfg.BaseMaterial.TintB);
        UpdatePreviewOverlaysAndFallback(in cfg, in ap);
        EnsureMaterialSwatchesUpdated(in cfg, in ap);
        if (_previewBridge is { IsBound: true })
        {
            _previewBridge.SetAppearance(in ap);
            _previewBridge.RenderFrame(out _);
        }
    }

    protected override void OnNavigatedTo(NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        if (!_disposed && IsLoaded)
        {
            UpdateMaterialCardsGridColumns();
            LoadFromState();
            TryInitializeNativePreview();
        }
    }

    private void MaterialCardsGrid_SizeChanged(object sender, SizeChangedEventArgs e)
    {
        UpdateMaterialCardsGridColumns();
    }

    private double MeasureCardTokenDip(string token)
    {
        TextBlock measurer = _labelMeasurer ??= new TextBlock
        {
            TextWrapping = TextWrapping.NoWrap,
            FontFamily = MatCardLiquidText.FontFamily,
            FontSize = MatCardLiquidText.FontSize,
            FontWeight = MatCardLiquidText.FontWeight
        };
        measurer.Text = token;
        measurer.Measure(new Size(double.PositiveInfinity, 100.0));
        return measurer.DesiredSize.Width;
    }

    private void UpdateMaterialCardsGridColumns()
    {
        if (_disposed || MaterialCardsGrid is null)
        {
            return;
        }

        double gridWidth = MaterialCardsGrid.ActualWidth;
        if (gridWidth < 32.0)
        {
            return;
        }

        string[] labels =
        [
            MatCardLiquidText.Text,
            MatCardAcrylicText.Text,
            MatCardMicaText.Text,
            MatCardSolidText.Text
        ];

        int cols = MaterialCardLayoutHelper.ChooseColumnCount(
            gridWidth,
            labels,
            MeasureCardTokenDip,
            fontSizeDip: MatCardLiquidText.FontSize,
            textScaleFactor: Math.Max(1.0, s_uiSettings.TextScaleFactor),
            columnSpacingDip: MaterialCardsGrid.ColumnSpacing,
            cardChromeDip: MaterialCardLayoutHelper.DefaultCardChromeDip);

        if (cols == _cardColumnsApplied)
        {
            return;
        }
        _cardColumnsApplied = cols;

        if (cols <= 2)
        {
            MatGridCol2.Width = new GridLength(0, GridUnitType.Pixel);
            MatGridCol3.Width = new GridLength(0, GridUnitType.Pixel);
            MatGridRow0.Height = new GridLength(1, GridUnitType.Star);
            MatGridRow1.Height = new GridLength(1, GridUnitType.Star);
            MaterialCardsGrid.RowSpacing = 10;
            Grid.SetRow(MatCardMicaBtn, 1);
            Grid.SetColumn(MatCardMicaBtn, 0);
            Grid.SetRow(MatCardSolidBtn, 1);
            Grid.SetColumn(MatCardSolidBtn, 1);
        }
        else
        {
            MatGridCol2.Width = new GridLength(1, GridUnitType.Star);
            MatGridCol3.Width = new GridLength(1, GridUnitType.Star);
            MatGridRow0.Height = new GridLength(1, GridUnitType.Star);
            MatGridRow1.Height = new GridLength(0, GridUnitType.Pixel);
            MaterialCardsGrid.RowSpacing = 0;
            Grid.SetRow(MatCardMicaBtn, 0);
            Grid.SetColumn(MatCardMicaBtn, 2);
            Grid.SetRow(MatCardSolidBtn, 0);
            Grid.SetColumn(MatCardSolidBtn, 3);
        }
    }

    private void OnConfigChanged()
    {
        DispatcherQueue.TryEnqueue(LoadFromState);
    }

    private void OnStatusChanged()
    {
        DispatcherQueue.TryEnqueue(() =>
        {
            if (_disposed || !IsLoaded) return;

            if (!_previewEdgeUserSelected && AppStateService.Current.IsDaemonOnline)
            {
                TaskbarEdge liveEdge = SanitizeEdge(AppStateService.Current.GetStatus().TaskbarEdge);
                if (liveEdge != _previewEdge)
                {
                    _previewEdge = liveEdge;
                    UpdatePreviewEdgeButtons();
                    _previewBridge?.SetEdge((uint)_previewEdge);
                    RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
                    RoundlyMonitorAppearancePayload ap = ResolveEffectiveAppearanceForUi(in cfg);
                    UpdatePreviewOverlaysAndFallback(in cfg, in ap);
                    EnsureMaterialSwatchesUpdated(in cfg, in ap);
                    _previewBridge?.RenderFrame(out _);
                }
            }
        });
    }

    private void OnAppearanceChanged()
    {
        DispatcherQueue.TryEnqueue(() =>
        {
            if (_disposed || !IsLoaded) return;

            RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
            DecodedMaterialCode decoded = PresetCodec.DecodeMaterialCode(cfg.ActivePresetIndex);
            RoundlyMonitorAppearancePayload ap = ResolveEffectiveAppearanceForUi(in cfg);

            UpdateAdaptiveUi(in decoded, in ap);
            UpdatePreviewOverlaysAndFallback(in cfg, in ap);
            EnsureMaterialSwatchesUpdated(in cfg, in ap);

            if (_previewBridge is { IsBound: true })
            {
                uint monKey = ap.Analysis.MonitorKey;
                bool monitorChanged = monKey != _lastPreviewMonitorKey;
                bool genChanged = ap.Analysis.Generation != _lastAppearanceGen;
                if (monitorChanged)
                {
                    _lastPreviewMonitorKey = monKey;
                    _previewBridge.SetMonitor(monKey);
                }
                _previewBridge.SetAppearance(in ap);
                if (monitorChanged || genChanged)
                {
                    _lastAppearanceGen = ap.Analysis.Generation;
                    StartBackdropReloadProbe();
                }
                _previewBridge.RenderFrame(out _);
            }
        });
    }

    private static TaskbarEdge SanitizeEdge(uint edge)
        => edge <= (uint)TaskbarEdge.Bottom ? (TaskbarEdge)edge : TaskbarEdge.Bottom;

    private RoundlyMonitorAppearancePayload ResolveEffectiveAppearanceForUi(in RoundlyConfigSnapshot cfg)
    {
        if (AppStateService.Current.IsMonitorAppearanceCurrent(out RoundlyMonitorAppearancePayload live))
        {
            return live;
        }

        RoundlyMonitorAppearancePayload? baseDaemon = AppStateService.Current.GetMonitorAppearance();
        bool systemLight = ThemeSettingsHelper.DetectSystemUsesLightTheme();
        bool transparencyOn = ThemeSettingsHelper.DetectTransparencyEnabled();
        bool online = AppStateService.Current.IsDaemonOnline;
        RoundlyStatusSnapshot st = AppStateService.Current.GetStatus();
        bool effectsDisabled = cfg.Enabled == 0u;
        bool highContrast = IsHighContrast();
        bool batterySaver = online && st.ActiveState == (uint)DynamicStateId.BatterySaver;
        uint fallbackTier = cfg.BaseMaterial.PreferredTier == (uint)RenderTier.Auto
            ? (uint)(online ? st.ActiveRenderTier : (uint)RenderTier.T2_BakedExact)
            : cfg.BaseMaterial.PreferredTier;
        if (fallbackTier == (uint)RenderTier.Auto || fallbackTier >= (uint)RenderTier.T3_LiveExact)
        {
            fallbackTier = (uint)RenderTier.T2_BakedExact;
        }

        return AppearanceResolver.BuildLocalAppearancePayload(
            in cfg,
            baseDaemon,
            systemLight,
            transparencyOn,
            fallbackTier,
            highContrast,
            batterySaver,
            effectsDisabled);
    }

    private void TryInitializeNativePreview()
    {
        if (_disposed || !IsLoaded || _previewInitAttempted || (_previewBridge?.IsBound ?? false))
        {
            return;
        }

        if (PreviewHostGrid.ActualWidth < 32 || PreviewHostGrid.ActualHeight < 32)
        {
            return;
        }

        double scale = XamlRoot?.RasterizationScale ?? 1.0;
        uint w = (uint)Math.Max(64, Math.Round(PreviewHostGrid.ActualWidth * scale));
        uint h = (uint)Math.Max(48, Math.Round(PreviewHostGrid.ActualHeight * scale));
        uint dpi = (uint)Math.Max(96, Math.Round(scale * 96.0));

        _previewInitAttempted = true;
        var bridge = new RenderPreviewBridge();
        bool bound = bridge.InitializeAndBind(PreviewSwapChainPanel, w, h);

        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        RoundlyMonitorAppearancePayload ap = ResolveEffectiveAppearanceForUi(in cfg);

        if (!bound)
        {
            bridge.Dispose();
            _previewInitAttempted = false;
            _previewInitAttempts++;
            FallbackPreviewLayer.Visibility = Visibility.Visible;
            NativePreviewIconCanvas.Visibility = Visibility.Collapsed;
            UpdatePreviewOverlaysAndFallback(in cfg, in ap);
            if (_previewInitAttempts < 3 && !_disposed)
            {
                _previewInitRetryTimer ??= DispatcherQueue.CreateTimer();
                _previewInitRetryTimer.Stop();
                _previewInitRetryTimer.Interval = TimeSpan.FromMilliseconds(150);
                _previewInitRetryTimer.Tick -= PreviewInitRetryTimer_Tick;
                _previewInitRetryTimer.Tick += PreviewInitRetryTimer_Tick;
                _previewInitRetryTimer.Start();
            }
            return;
        }

        _previewInitAttempts = 0;
        _previewInitRetryTimer?.Stop();
        _previewBridge = bridge;
        FallbackPreviewLayer.Visibility = Visibility.Collapsed;
        NativePreviewIconCanvas.Visibility = Visibility.Visible;

        float invScale = scale > 0.01 ? (float)(1.0 / scale) : 1.0f;
        _lastPreviewMonitorKey = ap.Analysis.MonitorKey;
        _lastAppearanceGen = ap.Analysis.Generation;

        _previewBridge.SetScale(invScale, invScale);
        _previewBridge.SetDpi(dpi);
        if (!_previewBridge.SupportsCombinedBackdropParamsApi ||
            !_previewBridge.SetBackdropParams(_lastPreviewMonitorKey, (uint)_previewEdge))
        {
            _previewBridge.SetMonitor(_lastPreviewMonitorKey);
            _previewBridge.SetEdge((uint)_previewEdge);
        }
        _previewBridge.UpdateConfig(in cfg);
        _previewBridge.SetAppearance(in ap);

        if (_previewBridge.SupportsMonitorAppearanceApi)
        {
            StartBackdropReloadProbe();
        }

        UpdatePreviewOverlaysAndFallback(in cfg, in ap);
        _previewBridge.RenderFrame(out _);
        _previewBridge.RenderFrame(out _);
        StartGpuWarmupProbe();
    }

    private void PreviewInitRetryTimer_Tick(DispatcherQueueTimer sender, object args)
    {
        sender.Stop();
        if (_disposed || !IsLoaded || _previewBridge is { IsBound: true })
        {
            return;
        }
        TryInitializeNativePreview();
    }

    public void ReleaseIdleGpuResources()
    {
        if (_disposed)
        {
            return;
        }
        _swatchDebounceTimer?.Stop();
        Interlocked.Increment(ref _swatchRequestSerial);
        _swatchRenderInFlight = false;
        _appliedSwatchKey = null;
        MatThumbLiquidBrush.ImageSource = null;
        MatThumbAcrylicBrush.ImageSource = null;
        MatThumbMicaBrush.ImageSource = null;
        MatThumbSolidBrush.ImageSource = null;
        TeardownPreview();
    }

    public void ResumePreviewIfVisible()
    {
        if (_disposed || !IsLoaded)
        {
            return;
        }
        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        RoundlyMonitorAppearancePayload ap = ResolveEffectiveAppearanceForUi(in cfg);
        EnsureMaterialSwatchesUpdated(in cfg, in ap, forceIfNotApplied: true);
        TryInitializeNativePreview();
    }

    private void TeardownPreview()
    {
        StopPreviewRendering();
        _activePreviewPointerId = 0u;
        _pendingPointerExited = false;
        _hasPendingPointerPoint = false;
        _pointerFrameQueued = false;
        if (_previewInitRetryTimer is not null)
        {
            _previewInitRetryTimer.Stop();
            _previewInitRetryTimer.Tick -= PreviewInitRetryTimer_Tick;
            _previewInitRetryTimer = null;
        }
        _previewInitAttempts = 0;

        if (_gpuWarmupTimer is not null)
        {
            _gpuWarmupTimer.Stop();
            _gpuWarmupTimer.Tick -= GpuWarmupTimer_Tick;
            _gpuWarmupTimer = null;
        }

        if (_backdropReloadTimer is not null)
        {
            _backdropReloadTimer.Stop();
            _backdropReloadTimer.Tick -= BackdropReloadTimer_Tick;
            _backdropReloadTimer = null;
        }

        _previewBridge?.Dispose();
        _previewBridge = null;
        _previewInitAttempted = false;
    }

    private void StartGpuWarmupProbe()
    {
        if (_disposed || _previewBridge is not { IsBound: true } || _previewBridge.LastGpuMs > 0.0001f)
        {
            return;
        }

        _gpuWarmupRemaining = 4;
        _gpuWarmupTimer ??= DispatcherQueue.CreateTimer();
        _gpuWarmupTimer.Stop();
        _gpuWarmupTimer.Interval = TimeSpan.FromMilliseconds(90);
        _gpuWarmupTimer.Tick -= GpuWarmupTimer_Tick;
        _gpuWarmupTimer.Tick += GpuWarmupTimer_Tick;
        _gpuWarmupTimer.Start();
    }

    private void GpuWarmupTimer_Tick(DispatcherQueueTimer sender, object args)
    {
        if (_disposed || !IsLoaded || _previewBridge is not { IsBound: true } || _gpuWarmupRemaining <= 0)
        {
            sender.Stop();
            return;
        }

        --_gpuWarmupRemaining;
        _previewBridge.RenderFrame(out _);
        if (_previewBridge.LastGpuMs > 0.0001f || _gpuWarmupRemaining <= 0)
        {
            sender.Stop();
        }
    }

    private void StartBackdropReloadProbe()
    {
        if (_disposed || !IsLoaded || _previewBridge is not { IsBound: true } || !_previewBridge.SupportsMonitorAppearanceApi)
        {
            return;
        }

        if (_previewBridge.ReloadBackdrop(out bool readyNow) && readyNow)
        {
            _backdropReloadTimer?.Stop();
            _previewBridge.RenderFrame(out _);
            return;
        }

        _backdropReloadRemaining = 12;
        _backdropReloadTimer ??= DispatcherQueue.CreateTimer();
        _backdropReloadTimer.Stop();
        _backdropReloadTimer.Interval = TimeSpan.FromMilliseconds(120);
        _backdropReloadTimer.Tick -= BackdropReloadTimer_Tick;
        _backdropReloadTimer.Tick += BackdropReloadTimer_Tick;
        _backdropReloadTimer.Start();
    }

    private void BackdropReloadTimer_Tick(DispatcherQueueTimer sender, object args)
    {
        if (_disposed || !IsLoaded || _previewBridge is not { IsBound: true } || _backdropReloadRemaining <= 0)
        {
            sender.Stop();
            return;
        }

        --_backdropReloadRemaining;
        bool ok = _previewBridge.ReloadBackdrop(out bool newlyReady);
        if (!ok)
        {
            sender.Stop();
            return;
        }
        if (newlyReady)
        {
            _previewBridge.RenderFrame(out _);
            sender.Stop();
        }
        else if (_backdropReloadRemaining <= 0)
        {
            sender.Stop();
        }
    }

    private void LoadFromState()
    {
        if (_disposed) return;

        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        DecodedMaterialCode decoded = PresetCodec.DecodeMaterialCode(cfg.ActivePresetIndex);
        MaterialId matId = decoded.MaterialId;
        GlassMaterialParams m = cfg.BaseMaterial;
        LayoutGeometryParams l = cfg.BaseLayout;
        RoundlyMonitorAppearancePayload ap = ResolveEffectiveAppearanceForUi(in cfg);

        _suppressUiEvents = true;
        try
        {
            UpdateMaterialCardsUi(matId);
            UpdateAdaptiveUi(in decoded, in ap);
            UpdatePreviewEdgeButtons();
            UpdateShapeButtons((LayoutMode)l.Mode);
            UpdateDensityPresetButtons(in l);
            UpdateMotionProfileButtons(decoded.MotionProfile);

            bool isLiquid = matId == MaterialId.LiquidGlass;
            bool isFrosted = matId is MaterialId.Acrylic or MaterialId.Blur;
            LiquidFrostCard.Visibility = isLiquid ? Visibility.Visible : Visibility.Collapsed;
            MaterialDensityCard.Visibility = isFrosted ? Visibility.Visible : Visibility.Collapsed;

            if (isLiquid)
            {
                bool isCustomVariant = decoded.Variant > PresetCodec.LiquidFrostMax;
                int level = isCustomVariant
                    ? LiquidFrostCurve.EstimatePercent(m.Blur, m.TintOpacity)
                    : (int)decoded.Variant;
                LiquidFrostSlider.Value = level;
                LiquidFrostValueText.Text = $"{level}%";
                LiquidFrostCustomBadge.Visibility = isCustomVariant ? Visibility.Visible : Visibility.Collapsed;
            }
            else if (isFrosted)
            {
                int density = Math.Clamp((int)MathF.Round(m.TintOpacity * 100f), 0, 100);
                MaterialDensitySlider.Value = density;
                MaterialDensityValueText.Text = $"{density}%";
            }

            // Fine-tune expander controls (7 high-level controls)
            QuickRoundnessSlider.Value = CornerRadiusSentinel.ToSliderValue(l.CapsuleCornerRadius, 24f);
            QuickRoundnessValueText.Text = FormatCornerRadiusLabel(l.CapsuleCornerRadius);

            OuterMarginEdgeSlider.Value = Math.Clamp(l.OuterMarginEdge, 0f, 24f);
            OuterMarginEdgeValueText.Text = $"{l.OuterMarginEdge:F0} px";

            float clampedGap = Math.Clamp(l.IslandGap, 0f, 32f);
            IslandGapSlider.Value = clampedGap;
            IslandGapValueText.Text = $"{clampedGap:F0} px";

            ClickThroughIslandsSwitch.IsOn = l.ClickThroughBetweenIslands != 0;

            RefractionControlPanel.Visibility = isLiquid ? Visibility.Visible : Visibility.Collapsed;
            RefractionSlider.Value = Math.Clamp(m.Refraction, 0f, 1f);
            RefractionValueText.Text = $"{m.Refraction:F2}";

            QuickSpecularSlider.Value = Math.Clamp(m.SpecularIntensity, 0f, 1f);
            QuickSpecularValueText.Text = $"{m.SpecularIntensity:F2}";

            bool showAdaptiveTintNotice = decoded.AdaptiveWallpaperColor && matId != MaterialId.Solid && matId != MaterialId.Clear;
            ManualTintAdaptiveNotice.Visibility = showAdaptiveTintNotice ? Visibility.Visible : Visibility.Collapsed;
            ManualTintPickerRow.Visibility = showAdaptiveTintNotice ? Visibility.Collapsed : Visibility.Visible;

            UpdateSwatchSelection(m.TintR, m.TintG, m.TintB);
            UpdateCustomColorDot(m.TintR, m.TintG, m.TintB);

            TintOpacityRow.Visibility = isFrosted ? Visibility.Collapsed : Visibility.Visible;
            TintOpacitySlider.Value = Math.Clamp(m.TintOpacity, 0f, 1f);
            TintOpacityValueText.Text = $"{m.TintOpacity:P0}";

            UpdatePreviewOverlaysAndFallback(in cfg, in ap);
        }
        finally
        {
            _suppressUiEvents = false;
        }

        bool debounceSwatches = _debounceNextSwatchRender;
        _debounceNextSwatchRender = false;
        EnsureMaterialSwatchesUpdated(in cfg, in ap, debounce: debounceSwatches);

        if (_previewBridge is { IsBound: true })
        {
            double scale = XamlRoot?.RasterizationScale ?? 1.0;
            uint dpi = (uint)Math.Max(96, Math.Round(scale * 96.0));
            _previewBridge.SetDpi(dpi);
            _previewBridge.SetEdge((uint)_previewEdge);
            _previewBridge.UpdateConfig(in cfg);
            _previewBridge.SetAppearance(in ap);
            _previewBridge.RenderFrame(out _);
        }
    }

    private void UpdateMaterialCardsUi(MaterialId activeId)
    {
        bool isLiquid = activeId == MaterialId.LiquidGlass;
        bool isFrosted = activeId is MaterialId.Acrylic or MaterialId.Blur;
        bool isMica = activeId is MaterialId.Mica or MaterialId.MicaAlt;
        bool isSolid = activeId == MaterialId.Solid;

        (Button Btn, Border Check, bool Active)[] cards =
        [
            (MatCardLiquidBtn, MatCheckLiquid, isLiquid),
            (MatCardAcrylicBtn, MatCheckAcrylic, isFrosted),
            (MatCardMicaBtn, MatCheckMica, isMica),
            (MatCardSolidBtn, MatCheckSolid, isSolid)
        ];

        foreach (var (btn, check, active) in cards)
        {
            SetButtonOutline(btn, active);
            check.Visibility = active ? Visibility.Visible : Visibility.Collapsed;
        }
    }

    private void UpdateAdaptiveUi(in DecodedMaterialCode decoded, in RoundlyMonitorAppearancePayload ap)
    {
        bool supportsAdaptive = decoded.MaterialId != MaterialId.Solid && decoded.MaterialId != MaterialId.Clear;
        AdaptiveColorRow.Visibility = supportsAdaptive ? Visibility.Visible : Visibility.Collapsed;
        AdaptiveColorSwitch.IsOn = decoded.AdaptiveWallpaperColor;
        AdaptiveColorSwitch.IsEnabled = supportsAdaptive;

        RoundlyWallpaperAnalysisPayload analysis = ap.Analysis;
        bool hasValidAnalysis = (analysis.Flags & WallpaperAnalysisFlags.Valid) != 0u;
        bool hasHue = (analysis.Flags & WallpaperAnalysisFlags.HasHue) != 0u;
        bool isLiveWp = (analysis.Flags & WallpaperAnalysisFlags.Live) != 0u;

        SrgbColorF swatchColor;
        if (hasValidAnalysis)
        {
            var lab = new OklabColorF(analysis.DominantL, analysis.DominantA, analysis.DominantB);
            OklchColorF lch = AppearanceResolver.OklabToOklch(lab);
            swatchColor = hasHue
                ? AppearanceResolver.GamutMapOklch(new OklchColorF(Math.Clamp(lch.L, 0.35f, 0.72f), Math.Clamp(lch.C, 0.02f, 0.14f), lch.H))
                : AppearanceResolver.GamutMapOklch(new OklchColorF(Math.Clamp(lch.L, 0.22f, 0.78f), 0.0f, 0.0f));
        }
        else
        {
            swatchColor = new SrgbColorF(ap.TintR, ap.TintG, ap.TintB);
        }

        byte sr = (byte)Math.Clamp((int)MathF.Round(swatchColor.R * 255f), 0, 255);
        byte sg = (byte)Math.Clamp((int)MathF.Round(swatchColor.G * 255f), 0, 255);
        byte sb = (byte)Math.Clamp((int)MathF.Round(swatchColor.B * 255f), 0, 255);
        AdaptiveSwatchDot.Fill = new SolidColorBrush(Color.FromArgb(255, sr, sg, sb));

        AdaptiveSourceText.Text = ResolveWallpaperSourceCaption(in analysis, hasValidAnalysis, hasHue, isLiveWp);
    }

    private static string ResolveWallpaperSourceCaption(
        in RoundlyWallpaperAnalysisPayload analysis,
        bool hasValidAnalysis,
        bool hasHue,
        bool isLiveWp)
    {
        if (!hasValidAnalysis)
        {
            return AppStateService.Current.IsDaemonOnline
                ? StringsService.Get("Appearance_AdaptiveSourcePending")
                : StringsService.Get("Appearance_AdaptiveSourceOffline");
        }
        if (isLiveWp && !hasHue)
        {
            return StringsService.Get("Appearance_AdaptiveSourceLive");
        }
        if (!hasHue)
        {
            return StringsService.Get("Appearance_AdaptiveSourceNeutral");
        }
        return (WallpaperColorSource)analysis.ColorSource switch
        {
            WallpaperColorSource.SolidDesktop => StringsService.Get("Appearance_AdaptiveSourceSolid"),
            WallpaperColorSource.SystemAccent => StringsService.Get("Appearance_AdaptiveSourceAccent"),
            WallpaperColorSource.NeutralFallback => StringsService.Get("Appearance_AdaptiveSourceNeutral"),
            _ => StringsService.Format("Appearance_AdaptiveSourceMonitorFormat", 1)
        };
    }

    private static string FormatCornerRadiusLabel(float radius)
        => CornerRadiusSentinel.IsAutoFullRadius(radius)
            ? StringsService.Get("Appearance_RadiusAuto")
            : $"{radius:F0} px";

    private void UpdatePreviewEdgeButtons()
    {
        SetEdgeOverlayButton(EdgeLeftBtn, _previewEdge == TaskbarEdge.Left);
        SetEdgeOverlayButton(EdgeTopBtn, _previewEdge == TaskbarEdge.Top);
        SetEdgeOverlayButton(EdgeRightBtn, _previewEdge == TaskbarEdge.Right);
        SetEdgeOverlayButton(EdgeBottomBtn, _previewEdge == TaskbarEdge.Bottom);
    }

    private void SetEdgeOverlayButton(Button btn, bool active)
    {
        btn.Background = active
            ? ResolveThemeBrush("RoundlyEdgeActiveBackgroundBrush", s_edgeActiveBgFallback)
            : s_transparentBrush;
        btn.BorderBrush = active
            ? ResolveThemeBrush("RoundlyActiveOutlineBrush", s_activeOutlineFallback)
            : s_transparentBrush;
    }

    private void SetButtonOutline(Button btn, bool active)
    {
        btn.BorderBrush = active
            ? ResolveThemeBrush("RoundlyActiveOutlineBrush", s_activeOutlineFallback)
            : ResolveThemeBrush("RoundlyIdleOutlineBrush", s_idleOutlineFallback);
        btn.BorderThickness = active ? new Thickness(2) : new Thickness(1);
    }

    private void SetSegmentButtonState(Button btn, bool active)
    {
        if (active)
        {
            btn.Background = ResolveThemeBrush("RoundlyCompactPillBackgroundBrush", s_pillActiveBgFallback);
            btn.Foreground = ResolveThemeBrush("RoundlyCompactPillForegroundBrush", s_pillActiveFgFallback);
        }
        else
        {
            btn.ClearValue(BackgroundProperty);
            btn.ClearValue(ForegroundProperty);
        }
    }

    private void UpdateShapeButtons(LayoutMode mode)
    {
        SetButtonOutline(ShapeIslandsBtn, mode == LayoutMode.Islands);
        SetButtonOutline(ShapeCirclesBtn, mode == LayoutMode.IndividualElements);
        SetButtonOutline(ShapePillBtn, mode == LayoutMode.ChromebookPill);
        SetButtonOutline(ShapeDockedBtn, mode == LayoutMode.Docked);
    }

    private void UpdateDensityPresetButtons(in LayoutGeometryParams l)
    {
        bool tight = MathF.Abs(l.OuterMarginEdge - 3f) < 0.5f &&
                     MathF.Abs(l.OuterMarginEnds - 8f) < 0.5f &&
                     MathF.Abs(l.IslandGap - 6f) < 0.5f;
        bool balanced = MathF.Abs(l.OuterMarginEdge - 5f) < 0.5f &&
                        MathF.Abs(l.OuterMarginEnds - 12f) < 0.5f &&
                        MathF.Abs(l.IslandGap - 8f) < 0.5f;
        bool airy = MathF.Abs(l.OuterMarginEdge - 8f) < 0.5f &&
                    MathF.Abs(l.OuterMarginEnds - 18f) < 0.5f &&
                    MathF.Abs(l.IslandGap - 12f) < 0.5f;

        SetSegmentButtonState(DensityTightBtn, tight);
        SetSegmentButtonState(DensityBalancedBtn, balanced);
        SetSegmentButtonState(DensityAiryBtn, airy);
    }

    private void UpdateMotionProfileButtons(MotionProfile profile)
    {
        SetSegmentButtonState(MotionFluidBtn, profile == MotionProfile.Fluid);
        SetSegmentButtonState(MotionCalmBtn, profile == MotionProfile.Calm);
        SetSegmentButtonState(MotionInstantBtn, profile == MotionProfile.Instant);

        MotionStatusText.Text = profile switch
        {
            MotionProfile.Calm => StringsService.Get("AppearanceMotionStatusCalm"),
            MotionProfile.Instant => StringsService.Get("AppearanceMotionStatusInstant"),
            _ => StringsService.Get("AppearanceMotionStatusFluid")
        };
    }

    private void UpdateSwatchSelection(float r, float g, float b)
    {
        (Border ring, float sr, float sg, float sb)[] swatches =
        [
            (Swatch0Ring, 0.94f, 0.96f, 1.00f),
            (Swatch1Ring, 0.72f, 0.88f, 1.00f),
            (Swatch2Ring, 0.29f, 0.62f, 0.95f),
            (Swatch3Ring, 0.95f, 0.72f, 0.42f),
            (Swatch4Ring, 0.12f, 0.14f, 0.18f),
            (Swatch5Ring, 0.32f, 0.80f, 0.66f)
        ];
        foreach (var (ring, sr, sg, sb) in swatches)
        {
            bool match = Math.Abs(r - sr) < 0.04f && Math.Abs(g - sg) < 0.04f && Math.Abs(b - sb) < 0.04f;
            ring.BorderBrush = match
                ? ResolveThemeBrush("RoundlyActiveOutlineBrush", s_activeOutlineFallback)
                : s_transparentBrush;
        }
    }

    private void UpdateCustomColorDot(float rF, float gF, float bF)
    {
        byte r = (byte)Math.Clamp((int)MathF.Round(rF * 255f), 0, 255);
        byte g = (byte)Math.Clamp((int)MathF.Round(gF * 255f), 0, 255);
        byte b = (byte)Math.Clamp((int)MathF.Round(bF * 255f), 0, 255);
        CustomColorDot.Fill = new SolidColorBrush(Color.FromArgb(255, r, g, b));
    }

    private void EnsureMaterialSwatchesUpdated(
        in RoundlyConfigSnapshot cfg,
        in RoundlyMonitorAppearancePayload ap,
        bool debounce = false,
        bool forceIfNotApplied = false)
    {
        if (_disposed || !IsLoaded)
        {
            return;
        }

        bool systemLight = ThemeSettingsHelper.DetectSystemUsesLightTheme();
        DecodedMaterialCode decoded = PresetCodec.DecodeMaterialCode(cfg.ActivePresetIndex);
        uint frostVariant = decoded.MaterialId == MaterialId.LiquidGlass && decoded.Variant <= PresetCodec.LiquidFrostMax
            ? decoded.Variant
            : PresetCatalog.DefaultLiquidFrostVariant;
        double scale = XamlRoot?.RasterizationScale ?? 1.0;
        if (scale <= 0.01)
        {
            scale = 1.0;
        }
        uint dpi = (uint)Math.Max(96, Math.Round(scale * 96.0));
        int physW = Math.Clamp(
            (int)Math.Round(MaterialCardThumbnailRenderer.ThumbWidth * scale),
            MaterialCardThumbnailRenderer.ThumbWidth,
            384);
        int physH = Math.Clamp(
            (int)Math.Round(MaterialCardThumbnailRenderer.ThumbHeight * scale),
            MaterialCardThumbnailRenderer.ThumbHeight,
            200);

        var key = new SwatchCacheKey(
            ap.Analysis.MonitorKey,
            (uint)_previewEdge,
            dpi,
            decoded.AdaptiveWallpaperColor,
            systemLight,
            ap.Analysis.Generation,
            frostVariant,
            physW,
            physH);

        _desiredSwatchKey = key;

        if (_appliedSwatchKey.HasValue && _appliedSwatchKey.Value == key && !_swatchRenderInFlight)
        {
            return;
        }

        if (debounce && !forceIfNotApplied)
        {
            _swatchDebounceTimer ??= DispatcherQueue.CreateTimer();
            _swatchDebounceTimer.Stop();
            _swatchDebounceTimer.IsRepeating = false;
            _swatchDebounceTimer.Interval = TimeSpan.FromMilliseconds(65);
            _swatchDebounceTimer.Tick -= SwatchDebounceTimer_Tick;
            _swatchDebounceTimer.Tick += SwatchDebounceTimer_Tick;
            _swatchDebounceTimer.Start();
            return;
        }

        _swatchDebounceTimer?.Stop();
        PumpSwatchRenderLoop();
    }

    private void SwatchDebounceTimer_Tick(DispatcherQueueTimer sender, object args)
    {
        sender.Stop();
        PumpSwatchRenderLoop();
    }

    private void PumpSwatchRenderLoop()
    {
        if (_disposed || !IsLoaded || _swatchRenderInFlight || !_desiredSwatchKey.HasValue)
        {
            return;
        }

        SwatchCacheKey target = _desiredSwatchKey.Value;
        if (_appliedSwatchKey.HasValue && _appliedSwatchKey.Value == target)
        {
            return;
        }

        _swatchRenderInFlight = true;
        long reqSerial = Interlocked.Increment(ref _swatchRequestSerial);
        _ = LoadMaterialSwatchesAsync(reqSerial, target);
    }

    private async Task LoadMaterialSwatchesAsync(long reqSerial, SwatchCacheKey key)
    {
        byte[][]? swatches = null;
        try
        {
            swatches = await Task.Run(() =>
                MaterialCardThumbnailRenderer.RenderFlagshipSwatchesOrPlaceholders(
                    key.MonitorKey,
                    key.Edge,
                    key.Dpi,
                    key.AdaptiveColor,
                    key.SystemLight,
                    out _,
                    key.LiquidFrostVariant,
                    key.WidthPx,
                    key.HeightPx)).ConfigureAwait(false);
        }
        catch
        {
            swatches = null;
        }

        DispatcherQueue.TryEnqueue(() =>
        {
            _swatchRenderInFlight = false;
            if (_disposed || !IsLoaded)
            {
                return;
            }

            if (swatches is not null &&
                _desiredSwatchKey.HasValue &&
                _desiredSwatchKey.Value == key &&
                Volatile.Read(ref _swatchRequestSerial) == reqSerial)
            {
                ImageBrush[] brushes =
                [
                    MatThumbLiquidBrush,
                    MatThumbAcrylicBrush,
                    MatThumbMicaBrush,
                    MatThumbSolidBrush
                ];

                int expectedBytes = key.WidthPx * key.HeightPx * 4;
                bool allApplied = swatches.Length >= brushes.Length;
                if (allApplied)
                {
                    for (int i = 0; i < brushes.Length; i++)
                    {
                        byte[] pixels = swatches[i];
                        if (pixels.Length < expectedBytes)
                        {
                            allApplied = false;
                            break;
                        }
                        var wb = new WriteableBitmap(key.WidthPx, key.HeightPx);
                        using (Stream pxStream = wb.PixelBuffer.AsStream())
                        {
                            pxStream.Write(pixels, 0, expectedBytes);
                        }
                        wb.Invalidate();
                        brushes[i].ImageSource = wb;
                    }
                }

                if (allApplied)
                {
                    _appliedSwatchKey = key;
                }
                return;
            }

            if (_desiredSwatchKey.HasValue &&
                (!_appliedSwatchKey.HasValue || _appliedSwatchKey.Value != _desiredSwatchKey.Value))
            {
                PumpSwatchRenderLoop();
            }
        });
    }

    private void UpdatePreviewOverlaysAndFallback(
        in RoundlyConfigSnapshot cfg,
        in RoundlyMonitorAppearancePayload ap)
    {
        GlassMaterialParams m = cfg.BaseMaterial;
        var mode = (LayoutMode)cfg.BaseLayout.Mode;

        double wDip = PreviewHostGrid.ActualWidth;
        double hDip = PreviewHostGrid.ActualHeight;
        if (wDip < 32 || hDip < 32)
        {
            return;
        }

        double scale = XamlRoot?.RasterizationScale ?? 1.0;
        uint dpi = (uint)Math.Max(96, Math.Round(scale * 96.0));
        double wPx = Math.Max(64.0, Math.Round(wDip * scale));
        double hPx = Math.Max(48.0, Math.Round(hDip * scale));

        bool useFallback = FallbackPreviewLayer.Visibility == Visibility.Visible;
        int? requestedApps = (!useFallback && mode == LayoutMode.IndividualElements) ? null : PreviewAppCountMath.DefaultCount;

        PreviewShapeLayoutResult layout = PreviewShapeLayoutHelper.Compute(
            in cfg, _previewEdge, wPx, hPx, dpi, requestedApps);
        _fallbackBarBounds = layout.BarBounds;

        bool lightSurfaceInk = (ap.Flags & AppearanceFlags.Light) != 0u && m.Material != (uint)MaterialKind.Clear;
        if (useFallback)
        {
            RenderFallbackShapesAndIcons(
                in m,
                in ap,
                layout.IsDocked,
                layout.IsVertical,
                lightSurfaceInk,
                mode,
                layout.BgShapes,
                layout.StartArea,
                layout.AppsArea,
                layout.AppOrbRects,
                layout.TrayArea);
        }
        else
        {
            PopulatePreviewIconsCanvas(
                NativePreviewIconCanvas,
                layout.IsVertical,
                lightSurfaceInk,
                mode,
                layout.StartArea,
                layout.AppsArea,
                layout.AppOrbRects,
                layout.TrayArea);
        }
    }

    private void RenderFallbackShapesAndIcons(
        in GlassMaterialParams m,
        in RoundlyMonitorAppearancePayload ap,
        bool isDocked,
        bool isVertical,
        bool lightSurfaceInk,
        LayoutMode mode,
        IReadOnlyList<PreviewRectDip> bgShapes,
        PreviewRectDip startArea,
        PreviewRectDip appsArea,
        IReadOnlyList<PreviewRectDip> appOrbRects,
        PreviewRectDip trayArea)
    {
        FallbackShapesCanvas.Children.Clear();

        byte r = (byte)Math.Clamp((int)MathF.Round(ap.TintR * 255f), 0, 255);
        byte g = (byte)Math.Clamp((int)MathF.Round(ap.TintG * 255f), 0, 255);
        byte b = (byte)Math.Clamp((int)MathF.Round(ap.TintB * 255f), 0, 255);
        float alphaRatio = m.Material == (uint)MaterialKind.Clear
            ? Math.Clamp(ap.TintOpacity, 0.04f, 0.45f)
            : (m.Material == (uint)MaterialKind.Solid && ap.TintOpacity >= 0.95f
                ? 1.0f
                : Math.Clamp(ap.TintOpacity + 0.12f, 0.10f, 0.94f));
        byte a = (byte)(alphaRatio * 255f);

        var fillBrush = new SolidColorBrush(Color.FromArgb(a, r, g, b));
        byte sr = (byte)Math.Clamp((int)MathF.Round(ap.StrokeR * 255f), 0, 255);
        byte sg = (byte)Math.Clamp((int)MathF.Round(ap.StrokeG * 255f), 0, 255);
        byte sb = (byte)Math.Clamp((int)MathF.Round(ap.StrokeB * 255f), 0, 255);
        byte sa = (byte)Math.Clamp((int)MathF.Round(ap.StrokeOpacity * 255f), 32, 220);
        var rimBrush = new SolidColorBrush(Color.FromArgb(sa, sr, sg, sb));

        foreach (PreviewRectDip shape in bgShapes)
        {
            var border = new Border
            {
                Width = Math.Max(4, shape.W),
                Height = Math.Max(4, shape.H),
                CornerRadius = new CornerRadius(isDocked ? 0.0 : shape.CornerRadius),
                Background = fillBrush,
                BorderBrush = rimBrush,
                BorderThickness = new Thickness(1.0)
            };
            Canvas.SetLeft(border, shape.X);
            Canvas.SetTop(border, shape.Y);
            FallbackShapesCanvas.Children.Add(border);
        }

        FallbackSpecularGlow.Opacity = m.Material is (uint)MaterialKind.Clear or (uint)MaterialKind.MicaEmulated or (uint)MaterialKind.MicaAltEmulated
            ? 0.0
            : Math.Clamp(m.SpecularIntensity * 0.65, 0.0, 1.0);
        if (isVertical)
        {
            FallbackSpecularGlow.Width = Math.Max(20, _fallbackBarBounds.W);
            FallbackSpecularGlow.Height = Math.Min(96, Math.Max(32, _fallbackBarBounds.H * 0.45));
            FallbackSpecularGlow.Margin = new Thickness(_fallbackBarBounds.X, _fallbackBarBounds.Y, 0, 0);
        }
        else
        {
            FallbackSpecularGlow.Width = Math.Min(180, Math.Max(48, _fallbackBarBounds.W * 0.35));
            FallbackSpecularGlow.Height = Math.Max(20, _fallbackBarBounds.H);
            FallbackSpecularGlow.Margin = new Thickness(_fallbackBarBounds.X, _fallbackBarBounds.Y, 0, 0);
        }

        PopulatePreviewIconsCanvas(FallbackShapesCanvas, isVertical, lightSurfaceInk, mode, startArea, appsArea, appOrbRects, trayArea, clearExisting: false);
    }

    private void PopulatePreviewIconsCanvas(
        Canvas target,
        bool isVertical,
        bool lightSurfaceInk,
        LayoutMode mode,
        PreviewRectDip startArea,
        PreviewRectDip appsArea,
        IReadOnlyList<PreviewRectDip> appOrbRects,
        PreviewRectDip trayArea,
        bool clearExisting = true)
    {
        if (clearExisting)
        {
            target.Children.Clear();
        }

        double thick = isVertical ? appsArea.W : appsArea.H;
        Brush primaryInk = lightSurfaceInk ? s_miniInkLightThemeBrush : s_miniGlyphBrush;
        Brush dimInk = lightSurfaceInk ? s_miniTrayLightDimBrush : s_miniTrayDimBrush;

        double startDim = PreviewShapeLayoutHelper.ComputeStartIconDimDip(startArea);
        double cell = Math.Max(4.0, (startDim - 1.5) * 0.5);
        var startGrid = new Grid
        {
            Width = cell * 2 + 1.5,
            Height = cell * 2 + 1.5,
            ColumnSpacing = 1.5,
            RowSpacing = 1.5
        };
        startGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(cell) });
        startGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(cell) });
        startGrid.RowDefinitions.Add(new RowDefinition { Height = new GridLength(cell) });
        startGrid.RowDefinitions.Add(new RowDefinition { Height = new GridLength(cell) });
        for (int r = 0; r < 2; r++)
        {
            for (int c = 0; c < 2; c++)
            {
                var sq = new Border
                {
                    Background = new SolidColorBrush(s_startPaneColors[r * 2 + c]),
                    CornerRadius = new CornerRadius(1.2)
                };
                Grid.SetRow(sq, r);
                Grid.SetColumn(sq, c);
                startGrid.Children.Add(sq);
            }
        }
        Canvas.SetLeft(startGrid, startArea.X + (startArea.W - startGrid.Width) * 0.5);
        Canvas.SetTop(startGrid, startArea.Y + (startArea.H - startGrid.Height) * 0.5);
        target.Children.Add(startGrid);

        static Border CreateAppBadgeTile(int idx, double size, bool circular)
        {
            var spec = s_previewAppSpecs[idx % s_previewAppSpecs.Length];
            double radius = circular ? size * 0.5 : Math.Clamp(size * 0.28, 3.0, 6.0);
            return new Border
            {
                Width = size,
                Height = size,
                CornerRadius = new CornerRadius(radius),
                Background = new SolidColorBrush(spec.Bg),
                BorderBrush = s_appTileRimBrush,
                BorderThickness = new Thickness(0.8),
                Child = new FontIcon
                {
                    Glyph = spec.Glyph,
                    FontFamily = s_fluentIconFont,
                    FontSize = PreviewShapeLayoutHelper.ComputeAppGlyphFontSizeDip(size),
                    Foreground = new SolidColorBrush(spec.Fg),
                    HorizontalAlignment = HorizontalAlignment.Center,
                    VerticalAlignment = VerticalAlignment.Center
                }
            };
        }

        if (mode == LayoutMode.IndividualElements && appOrbRects.Count > 0)
        {
            for (int i = 0; i < appOrbRects.Count; i++)
            {
                PreviewRectDip orb = appOrbRects[i];
                double iconSz = PreviewShapeLayoutHelper.ComputeCircleAppIconDimDip(orb);
                bool circular = orb.CornerRadius >= Math.Min(orb.W, orb.H) * 0.45;
                Border tile = CreateAppBadgeTile(i, iconSz, circular);
                Canvas.SetLeft(tile, orb.X + (orb.W - iconSz) * 0.5);
                Canvas.SetTop(tile, orb.Y + (orb.H - iconSz) * 0.5);
                target.Children.Add(tile);
            }
        }
        else
        {
            int count = PreviewAppCountMath.DefaultCount;
            double appsMain = isVertical ? appsArea.H : appsArea.W;
            double iconSz = PreviewShapeLayoutHelper.ComputeBarAppIconDimDip(isVertical, thick);
            const double minIconSz = 10.0;
            const double minGap = 3.0;
            int maxFit = Math.Max(1, (int)Math.Floor((Math.Max(minIconSz, appsMain - 6.0) + minGap) / (minIconSz + minGap)));
            count = Math.Min(count, maxFit);
            if (count * iconSz + (count - 1) * minGap > appsMain - 6.0)
            {
                iconSz = Math.Max(minIconSz, (appsMain - 6.0 - (count - 1) * minGap) / count);
            }
            double maxGap = Math.Max(minGap, (appsMain - count * iconSz) / (count + 1));
            double iconGap = Math.Clamp(maxGap, minGap, isVertical ? 7.0 : 12.0);
            double groupSpan = count * iconSz + (count - 1) * iconGap;
            double startMain = (isVertical ? appsArea.Y : appsArea.X) + (appsMain - groupSpan) * 0.5;
            double crossPos = (isVertical ? appsArea.X : appsArea.Y) + (thick - iconSz) * 0.5;

            for (int i = 0; i < count; i++)
            {
                double mainPos = startMain + i * (iconSz + iconGap);
                Border tile = CreateAppBadgeTile(i, iconSz, circular: false);
                Canvas.SetLeft(tile, isVertical ? crossPos : mainPos);
                Canvas.SetTop(tile, isVertical ? mainPos : crossPos);
                target.Children.Add(tile);
            }
        }

        static FontIcon MakeTrayGlyph(string glyph, double fontSize, Brush fg) => new()
        {
            Glyph = glyph,
            FontFamily = s_fluentIconFont,
            FontSize = fontSize,
            Foreground = fg,
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center
        };

        FrameworkElement trayContent;
        double trayInsetDip = 0.0;
        if (isVertical)
        {
            VerticalTrayPreviewPlan plan = PreviewShapeLayoutHelper.ComputeVerticalTrayPlan(trayArea);
            trayInsetDip = plan.InsetMarginDip;

            string[] glyphs = plan.VisibleGlyphCount <= 2
                ? ["\uE701", "\uEA8F"]
                : ["\uE701", "\uE767", "\uE83F", "\uEA8F"];

            var glyphGrid = new Grid
            {
                ColumnSpacing = plan.ColumnGapDip,
                RowSpacing = plan.RowGapDip,
                HorizontalAlignment = HorizontalAlignment.Center,
                VerticalAlignment = VerticalAlignment.Center
            };
            for (int c = 0; c < plan.GlyphColumns; c++)
            {
                glyphGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            }
            for (int r = 0; r < plan.GlyphRows; r++)
            {
                glyphGrid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            }
            for (int idx = 0; idx < glyphs.Length; idx++)
            {
                FontIcon icon = MakeTrayGlyph(glyphs[idx], plan.GlyphFontSizeDip, dimInk);
                Grid.SetRow(icon, idx / plan.GlyphColumns);
                Grid.SetColumn(icon, idx % plan.GlyphColumns);
                glyphGrid.Children.Add(icon);
            }

            var clockText = new TextBlock
            {
                Text = "12:34",
                FontSize = plan.ClockFontSizeDip,
                FontWeight = MatCardLiquidText.FontWeight,
                Foreground = primaryInk,
                HorizontalAlignment = HorizontalAlignment.Center,
                TextAlignment = TextAlignment.Center,
                MaxWidth = plan.MaxContentWidthDip,
                TextTrimming = TextTrimming.None
            };

            var stack = new StackPanel
            {
                Orientation = Orientation.Vertical,
                Spacing = plan.SectionGapDip,
                MaxWidth = plan.MaxContentWidthDip,
                MaxHeight = plan.MaxContentHeightDip,
                HorizontalAlignment = HorizontalAlignment.Center,
                VerticalAlignment = VerticalAlignment.Center
            };
            stack.Children.Add(glyphGrid);
            stack.Children.Add(clockText);
            stack.Measure(new Size(plan.MaxContentWidthDip, plan.MaxContentHeightDip));
            trayContent = stack;
        }
        else
        {
            double glyphPx = Math.Clamp(trayArea.H * 0.29, 9.0, 12.0);
            var trayRow = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 6,
                HorizontalAlignment = HorizontalAlignment.Center,
                VerticalAlignment = VerticalAlignment.Center
            };
            trayRow.Children.Add(MakeTrayGlyph("\uE701", glyphPx, dimInk));
            trayRow.Children.Add(MakeTrayGlyph("\uE767", glyphPx, dimInk));
            trayRow.Children.Add(MakeTrayGlyph("\uE83F", glyphPx, dimInk));

            var clockText = new TextBlock
            {
                Text = "12:34",
                FontSize = Math.Clamp(trayArea.H * 0.28, 9.0, 11.5),
                FontWeight = MatCardLiquidText.FontWeight,
                Foreground = primaryInk,
                VerticalAlignment = VerticalAlignment.Center
            };
            trayRow.Children.Add(clockText);
            FontIcon bellIcon = MakeTrayGlyph("\uEA8F", glyphPx, dimInk);
            trayRow.Children.Add(bellIcon);

            trayRow.Measure(new Size(double.PositiveInfinity, trayArea.H));
            if (trayRow.DesiredSize.Width > trayArea.W - 4.0)
            {
                trayRow.Children.Remove(bellIcon);
                trayRow.Spacing = 3.5;
            }
            trayRow.Measure(new Size(double.PositiveInfinity, double.PositiveInfinity));
            trayContent = trayRow;
        }

        double tw = trayContent.DesiredSize.Width;
        double th = trayContent.DesiredSize.Height;
        double minLeft = trayArea.X + trayInsetDip;
        double minTop = trayArea.Y + trayInsetDip;
        double maxLeft = Math.Max(minLeft, trayArea.X + trayArea.W - trayInsetDip - tw);
        double maxTop = Math.Max(minTop, trayArea.Y + trayArea.H - trayInsetDip - th);
        double placedLeft = Math.Clamp(trayArea.X + (trayArea.W - tw) * 0.5, minLeft, maxLeft);
        double placedTop = Math.Clamp(trayArea.Y + (trayArea.H - th) * 0.5, minTop, maxTop);
        Canvas.SetLeft(trayContent, placedLeft);
        Canvas.SetTop(trayContent, placedTop);
        target.Children.Add(trayContent);
    }

    private static void MarkCustomVariant(ref RoundlyConfigSnapshot cfg)
    {
        DecodedMaterialCode d = PresetCodec.DecodeMaterialCode(cfg.ActivePresetIndex);
        if (!d.IsFutureSchema)
        {
            cfg.ActivePresetIndex = PresetCodec.EncodeSchema4(
                d.MaterialId,
                PresetCodec.VariantCustom,
                CompactDockPref.ThemeDefault,
                d.AdaptiveWallpaperColor,
                d.MotionProfile);
        }
    }

    private delegate void MaterialMutator(ref GlassMaterialParams mat);
    private delegate void LayoutMutator(ref LayoutGeometryParams layout);

    private void UpdateBaseMaterialField(MaterialMutator mutator, bool markCustomVariant, bool debouncePush)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            GlassMaterialParams nextMat = cfg.BaseMaterial;
            mutator(ref nextMat);
            nextMat.AeroReflections &= ~1u;
            cfg.BaseMaterial = nextMat;
            if (markCustomVariant)
            {
                MarkCustomVariant(ref cfg);
            }
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: debouncePush);
    }

    private void UpdateBaseLayoutField(LayoutMutator mutator, bool debouncePush)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            LayoutGeometryParams nextLay = cfg.BaseLayout;
            mutator(ref nextLay);
            nextLay.StyleTrayOverflow = 0u;
            cfg.BaseLayout = nextLay;
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: debouncePush);
    }

    private async void MaterialCard_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not FrameworkElement fe || fe.Tag is null) return;
        if (!uint.TryParse(fe.Tag.ToString(), NumberStyles.Integer, CultureInfo.InvariantCulture, out uint rawId)) return;
        if (!PresetCodec.IsValidMaterialId(rawId)) return;

        var id = (MaterialId)rawId;
        uint variant = id == MaterialId.LiquidGlass ? PresetCatalog.DefaultLiquidFrostVariant : PresetCodec.VariantDefault;
        _ = await AppStateService.Current.ApplyMaterialSelectionAsync(id, variant);
    }

    private void AdaptiveColorSwitch_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        bool on = AdaptiveColorSwitch.IsOn;
        AppStateService.Current.UpdateConfig(cfg =>
        {
            cfg.ActivePresetIndex = PresetCodec.WithAdaptiveWallpaperColor(cfg.ActivePresetIndex, on);
            return cfg;
        }, debouncePush: false);
    }

    private async void ShapeButton_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not FrameworkElement fe || fe.Tag is null) return;
        if (!uint.TryParse(fe.Tag.ToString(), NumberStyles.Integer, CultureInfo.InvariantCulture, out uint rawMode)) return;
        _ = await AppStateService.Current.ApplyLayoutSelectionAsync((LayoutMode)rawMode);
    }

    private void DensityPresetBtn_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not FrameworkElement fe || fe.Tag is not string preset) return;
        (float edge, float ends, float gap) = preset switch
        {
            "tight" => (3f, 8f, 6f),
            "airy" => (8f, 18f, 12f),
            _ => (5f, 12f, 8f)
        };

        UpdateBaseLayoutField((ref LayoutGeometryParams l) =>
        {
            l.OuterMarginEdge = edge;
            l.OuterMarginEnds = ends;
            l.IslandGap = gap;
        }, debouncePush: false);
    }

    private void MotionProfileBtn_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not FrameworkElement fe || fe.Tag is null) return;
        if (!uint.TryParse(fe.Tag.ToString(), NumberStyles.Integer, CultureInfo.InvariantCulture, out uint rawProfile)) return;

        MotionProfile profile = PresetCodec.SanitizeMotionProfile(rawProfile);
        AppStateService.Current.UpdateConfig(cfg =>
        {
            cfg.ActivePresetIndex = PresetCodec.WithMotionProfile(cfg.ActivePresetIndex, profile);
            return cfg;
        }, debouncePush: false);
    }

    private void PreviewEdgeBtn_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not FrameworkElement fe || fe.Tag is null) return;
        if (!uint.TryParse(fe.Tag.ToString(), NumberStyles.Integer, CultureInfo.InvariantCulture, out uint rawEdge)) return;

        _previewEdgeUserSelected = true;
        _previewEdge = SanitizeEdge(rawEdge);
        UpdatePreviewEdgeButtons();

        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        RoundlyMonitorAppearancePayload ap = ResolveEffectiveAppearanceForUi(in cfg);
        UpdatePreviewOverlaysAndFallback(in cfg, in ap);
        EnsureMaterialSwatchesUpdated(in cfg, in ap);
        if (_previewBridge is { IsBound: true })
        {
            _previewBridge.SetEdge((uint)_previewEdge);
            _previewBridge.UpdateConfig(in cfg);
            _previewBridge.SetAppearance(in ap);
            StartBackdropReloadProbe();
            _previewBridge.RenderFrame(out _);
        }
    }

    private void LiquidFrostSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        byte level = (byte)Math.Clamp((int)Math.Round(e.NewValue), 0, 100);
        LiquidFrostValueText.Text = $"{level}%";
        _debounceNextSwatchRender = true;
        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            uint tier = cfg.BaseMaterial.PreferredTier;
            cfg.BaseMaterial = PresetCatalog.MakeLiquidGlassMaterial(level, tier);
            cfg.ActivePresetIndex = PresetCodec.WithMaterial(cfg.ActivePresetIndex, MaterialId.LiquidGlass, level);
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: true);
    }

    private void MaterialDensitySlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        int pct = Math.Clamp((int)Math.Round(e.NewValue), 0, 100);
        MaterialDensityValueText.Text = $"{pct}%";
        float opacity = pct / 100.0f;

        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            DecodedMaterialCode d = PresetCodec.DecodeMaterialCode(cfg.ActivePresetIndex);
            GlassMaterialParams nextMat = MaterialDensityMath.Apply(in cfg.BaseMaterial, opacity);

            if (!d.AdaptiveWallpaperColor && d.Variant != PresetCodec.VariantCustom)
            {
                bool sysLight = ThemeSettingsHelper.DetectSystemUsesLightTheme();
                if (d.MaterialId == MaterialId.Acrylic)
                {
                    nextMat.TintR = sysLight ? 0xF4 / 255.0f : 0x2A / 255.0f;
                    nextMat.TintG = sysLight ? 0xF7 / 255.0f : 0x31 / 255.0f;
                    nextMat.TintB = sysLight ? 0xFB / 255.0f : 0x3C / 255.0f;
                }
                else
                {
                    nextMat.TintR = sysLight ? 0xF5 / 255.0f : 0x1E / 255.0f;
                    nextMat.TintG = sysLight ? 0xF8 / 255.0f : 0x26 / 255.0f;
                    nextMat.TintB = sysLight ? 0xFC / 255.0f : 0x32 / 255.0f;
                }
            }

            nextMat.AeroReflections &= ~1u;
            cfg.BaseMaterial = nextMat;
            MarkCustomVariant(ref cfg);
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: true);
    }

    private void QuickRoundnessSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float r = (float)e.NewValue;
        QuickRoundnessValueText.Text = $"{r:F0} px";
        UpdateBaseLayoutField((ref LayoutGeometryParams l) => l.CapsuleCornerRadius = r, debouncePush: true);
    }

    private void OuterMarginEdgeSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float v = (float)e.NewValue;
        OuterMarginEdgeValueText.Text = $"{v:F0} px";
        UpdateBaseLayoutField((ref LayoutGeometryParams l) => l.OuterMarginEdge = v, debouncePush: true);
    }

    private void IslandGapSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float gap = (float)e.NewValue;
        IslandGapValueText.Text = $"{gap:F0} px";
        UpdateBaseLayoutField((ref LayoutGeometryParams l) => l.IslandGap = gap, debouncePush: true);
    }

    private void ClickThroughIslandsSwitch_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        bool on = ClickThroughIslandsSwitch.IsOn;
        UpdateBaseLayoutField((ref LayoutGeometryParams l) => l.ClickThroughBetweenIslands = on ? 1u : 0u, debouncePush: false);
    }

    private void RefractionSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float v = (float)e.NewValue;
        RefractionValueText.Text = $"{v:F2}";
        UpdateBaseMaterialField((ref GlassMaterialParams m) => m.Refraction = v, markCustomVariant: true, debouncePush: true);
    }

    private void QuickSpecularSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float spec = (float)e.NewValue;
        QuickSpecularValueText.Text = $"{spec:F2}";
        UpdateBaseMaterialField((ref GlassMaterialParams m) => m.SpecularIntensity = spec, markCustomVariant: true, debouncePush: true);
    }

    private void TintOpacitySlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float opacity = (float)e.NewValue;
        TintOpacityValueText.Text = $"{opacity:P0}";
        UpdateBaseMaterialField((ref GlassMaterialParams m) => m.TintOpacity = opacity, markCustomVariant: true, debouncePush: true);
    }

    private void SwatchButton_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not FrameworkElement fe || fe.Tag is not string raw) return;
        string[] parts = raw.Split(',');
        if (parts.Length == 3 &&
            float.TryParse(parts[0], NumberStyles.Float, CultureInfo.InvariantCulture, out float r) &&
            float.TryParse(parts[1], NumberStyles.Float, CultureInfo.InvariantCulture, out float g) &&
            float.TryParse(parts[2], NumberStyles.Float, CultureInfo.InvariantCulture, out float b))
        {
            UpdateBaseMaterialField((ref GlassMaterialParams m) =>
            {
                m.TintR = r;
                m.TintG = g;
                m.TintB = b;
                if (m.TintOpacity < 0.08f && m.Material != (uint)MaterialKind.Clear)
                {
                    m.TintOpacity = 0.24f;
                }
            }, markCustomVariant: true, debouncePush: false);
        }
    }

    private void CustomColorFlyout_Opening(object sender, object e)
    {
        GlassMaterialParams m = AppStateService.Current.GetConfig().BaseMaterial;
        byte r = (byte)Math.Clamp((int)MathF.Round(m.TintR * 255f), 0, 255);
        byte g = (byte)Math.Clamp((int)MathF.Round(m.TintG * 255f), 0, 255);
        byte b = (byte)Math.Clamp((int)MathF.Round(m.TintB * 255f), 0, 255);

        bool prev = _suppressUiEvents;
        _suppressUiEvents = true;
        try
        {
            TintColorPicker.Color = Color.FromArgb(255, r, g, b);
        }
        finally
        {
            _suppressUiEvents = prev;
        }
    }

    private void TintColorPicker_ColorChanged(ColorPicker sender, ColorChangedEventArgs args)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        Color c = args.NewColor;
        UpdateBaseMaterialField((ref GlassMaterialParams m) =>
        {
            m.TintR = c.R / 255f;
            m.TintG = c.G / 255f;
            m.TintB = c.B / 255f;
            if (m.TintOpacity < 0.08f && m.Material != (uint)MaterialKind.Clear)
            {
                m.TintOpacity = 0.24f;
            }
        }, markCustomVariant: true, debouncePush: true);
    }

    private void ResetMaterialDefaults_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        RoundlyConfigSnapshot cur = AppStateService.Current.GetConfig();
        MaterialId curMatId = PresetCodec.GetMaterialId(cur.ActivePresetIndex);
        uint defaultVar = curMatId == MaterialId.LiquidGlass ? PresetCatalog.DefaultLiquidFrostVariant : PresetCodec.VariantDefault;
        GlassMaterialParams defaults = PresetCatalog.MakeMaterial(curMatId, defaultVar);

        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            cfg.BaseMaterial = defaults;
            cfg.ActivePresetIndex = PresetCodec.WithMaterial(cfg.ActivePresetIndex, curMatId, defaultVar);
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: false);
    }

    private void PreviewHostGrid_SizeChanged(object sender, SizeChangedEventArgs e)
    {
        if (_disposed || !IsLoaded) return;

        double scale = XamlRoot?.RasterizationScale ?? 1.0;
        uint w = (uint)Math.Max(64, Math.Round(e.NewSize.Width * scale));
        uint h = (uint)Math.Max(48, Math.Round(e.NewSize.Height * scale));
        uint dpi = (uint)Math.Max(96, Math.Round(scale * 96.0));

        if (!_previewInitAttempted)
        {
            TryInitializeNativePreview();
            return;
        }

        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        RoundlyMonitorAppearancePayload ap = ResolveEffectiveAppearanceForUi(in cfg);
        UpdatePreviewOverlaysAndFallback(in cfg, in ap);
        EnsureMaterialSwatchesUpdated(in cfg, in ap);

        if (_previewBridge is { IsBound: true })
        {
            float invScale = scale > 0.01 ? (float)(1.0 / scale) : 1.0f;
            _previewBridge.SetDpi(dpi);
            _previewBridge.Resize(w, h);
            _previewBridge.SetScale(invScale, invScale);
            _previewBridge.SetEdge((uint)_previewEdge);
            _previewBridge.SetAppearance(in ap);
            StartBackdropReloadProbe();
            _previewBridge.RenderFrame(out _);
        }
    }

    private bool IsPrimaryPreviewPress(PointerRoutedEventArgs e)
    {
        PointerPoint point = e.GetCurrentPoint(PreviewHostGrid);
        return (Windows.Devices.Input.PointerDeviceType)e.Pointer.PointerDeviceType ==
            Windows.Devices.Input.PointerDeviceType.Mouse
            ? point.Properties.IsLeftButtonPressed
            : e.Pointer.IsInContact;
    }

    private void PreviewHostGrid_PointerMoved(object sender, PointerRoutedEventArgs e)
    {
        if (_activePreviewPointerId != 0u && _activePreviewPointerId != e.Pointer.PointerId)
        {
            return;
        }

        Point pt = e.GetCurrentPoint(PreviewHostGrid).Position;
        if (SendPreviewPointer(PreviewPointerPhase.Move, pt))
        {
            _pendingPointerPoint = pt;
            _hasPendingPointerPoint = true;
            _pendingPointerExited = false;
            if (_previewBridge is not { SupportsPointerMotionApi: true })
            {
                QueuePointerPreviewFrame();
            }
        }
    }

    private void PreviewHostGrid_PointerPressed(object sender, PointerRoutedEventArgs e)
    {
        if (_activePreviewPointerId != 0u || !IsPrimaryPreviewPress(e))
        {
            return;
        }
        Point pt = e.GetCurrentPoint(PreviewHostGrid).Position;
        if (!SendPreviewPointer(PreviewPointerPhase.Down, pt))
        {
            return;
        }
        _activePreviewPointerId = e.Pointer.PointerId;
    }

    private void PreviewHostGrid_PointerReleased(object sender, PointerRoutedEventArgs e)
    {
        if (_activePreviewPointerId == 0u || _activePreviewPointerId != e.Pointer.PointerId)
        {
            return;
        }
        Point pt = e.GetCurrentPoint(PreviewHostGrid).Position;
        SendPreviewPointer(PreviewPointerPhase.Up, pt);
        _activePreviewPointerId = 0u;
    }

    private void PreviewHostGrid_PointerCanceled(object sender, PointerRoutedEventArgs e)
    {
        if (_activePreviewPointerId != 0u && _activePreviewPointerId != e.Pointer.PointerId)
        {
            return;
        }
        SendPreviewPointer(PreviewPointerPhase.Cancel, e.GetCurrentPoint(PreviewHostGrid).Position);
        _activePreviewPointerId = 0u;
    }

    private void PreviewHostGrid_PointerCaptureLost(object sender, PointerRoutedEventArgs e)
    {
        if (_activePreviewPointerId != 0u && _activePreviewPointerId != e.Pointer.PointerId)
        {
            return;
        }
        SendPreviewPointer(PreviewPointerPhase.CaptureLost, e.GetCurrentPoint(PreviewHostGrid).Position);
        _activePreviewPointerId = 0u;
    }

    private void PreviewHostGrid_PointerExited(object sender, PointerRoutedEventArgs e)
    {
        _hasPendingPointerPoint = false;
        _pendingPointerExited = true;
        SendPreviewPointer(PreviewPointerPhase.Leave, e.GetCurrentPoint(PreviewHostGrid).Position);
        _activePreviewPointerId = 0u;
        if (_previewBridge is not { SupportsPointerMotionApi: true })
        {
            QueuePointerPreviewFrame();
        }
    }

    private bool SendPreviewPointer(PreviewPointerPhase phase, Point pt)
    {
        if (_disposed || !IsLoaded || _previewBridge is not { IsBound: true })
        {
            return false;
        }

        bool animationsEnabled = true;
        try
        {
            animationsEnabled = s_uiSettings.AnimationsEnabled;
        }
        catch
        {
        }
        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        RoundlyStatusSnapshot st = AppStateService.Current.GetStatus();
        bool motionAllowed = IsPreviewMotionAllowed(
            animationsEnabled,
            AppStateService.Current.IsDaemonOnline,
            st.ActiveState,
            st.SafeModeActive != 0,
            cfg.Enabled != 0);
        bool terminal = phase is PreviewPointerPhase.Up or PreviewPointerPhase.Leave or
            PreviewPointerPhase.Cancel or PreviewPointerPhase.CaptureLost;
        if (!motionAllowed)
        {
            if (!terminal)
            {
                return false;
            }
            phase = PreviewPointerPhase.Cancel;
        }

        double scale = XamlRoot?.RasterizationScale ?? 1.0;
        float xPx = (float)(pt.X * scale);
        float yPx = (float)(pt.Y * scale);
        if (!_previewBridge.UpdatePointer(phase, xPx, yPx))
        {
            return false;
        }
        if (_previewBridge.SupportsPointerMotionApi)
        {
            EnsurePreviewRendering();
            RenderPreviewMotionFrame();
        }
        return true;
    }

    private void EnsurePreviewRendering()
    {
        if (_disposed || !IsLoaded || _previewRenderingSubscribed)
        {
            return;
        }
        CompositionTarget.Rendering += PreviewCompositionTarget_Rendering;
        _previewRenderingSubscribed = true;
    }

    private void StopPreviewRendering()
    {
        if (_previewRenderingSubscribed)
        {
            CompositionTarget.Rendering -= PreviewCompositionTarget_Rendering;
            _previewRenderingSubscribed = false;
        }
    }

    private void PreviewCompositionTarget_Rendering(object? sender, object e)
    {
        RenderPreviewMotionFrame();
    }

    private void RenderPreviewMotionFrame()
    {
        if (_disposed || !IsLoaded || _previewBridge is not { IsBound: true } bridge ||
            !bridge.SupportsPointerMotionApi)
        {
            StopPreviewRendering();
            return;
        }
        if (bridge.TickMotion(out bool needsNextFrame) && needsNextFrame)
        {
            bridge.RenderFrame(out _);
        }
        if (!needsNextFrame)
        {
            StopPreviewRendering();
        }
    }

    private void QueuePointerPreviewFrame()
    {
        if (_pointerFrameQueued)
        {
            return;
        }
        _pointerFrameQueued = true;
        DispatcherQueue.TryEnqueue(DispatcherQueuePriority.Low, FlushPointerPreviewFrame);
    }

    private void FlushPointerPreviewFrame()
    {
        _pointerFrameQueued = false;
        if (_disposed || !IsLoaded)
        {
            return;
        }

        bool exited = _pendingPointerExited;
        bool hasPoint = _hasPendingPointerPoint;
        Point pt = _pendingPointerPoint;
        _pendingPointerExited = false;
        _hasPendingPointerPoint = false;

        bool animationsEnabled = true;
        try
        {
            animationsEnabled = s_uiSettings.AnimationsEnabled;
        }
        catch
        {
        }
        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        RoundlyStatusSnapshot st = AppStateService.Current.GetStatus();
        bool online = AppStateService.Current.IsDaemonOnline;
        bool motionAllowed = IsPreviewMotionAllowed(
            animationsEnabled,
            online,
            st.ActiveState,
            st.SafeModeActive != 0,
            cfg.Enabled != 0);

        if (_previewBridge is { IsBound: true } bridge)
        {
            if (!motionAllowed && !exited)
            {
                return;
            }
            if (exited)
            {
                bridge.UpdateCursor(-1000f, -1000f);
            }
            else if (hasPoint)
            {
                double scale = XamlRoot?.RasterizationScale ?? 1.0;
                bridge.UpdateCursor((float)(pt.X * scale), (float)(pt.Y * scale));
            }
            else
            {
                return;
            }
            bridge.RenderFrame(out _);
        }
        else if (hasPoint && !exited && motionAllowed)
        {
            if (_previewEdge is TaskbarEdge.Left or TaskbarEdge.Right)
            {
                double maxTop = Math.Max(_fallbackBarBounds.Y, _fallbackBarBounds.Y + _fallbackBarBounds.H - FallbackSpecularGlow.Height);
                double top = Math.Clamp(pt.Y - FallbackSpecularGlow.Height * 0.5, _fallbackBarBounds.Y, maxTop);
                FallbackSpecularGlow.Margin = new Thickness(_fallbackBarBounds.X, top, 0, 0);
            }
            else
            {
                double maxLeft = Math.Max(_fallbackBarBounds.X, _fallbackBarBounds.X + _fallbackBarBounds.W - FallbackSpecularGlow.Width);
                double left = Math.Clamp(pt.X - FallbackSpecularGlow.Width * 0.5, _fallbackBarBounds.X, maxLeft);
                FallbackSpecularGlow.Margin = new Thickness(left, _fallbackBarBounds.Y, 0, 0);
            }
        }
    }

    internal static bool IsPreviewMotionAllowed(
        bool animationsEnabled,
        bool daemonOnline,
        uint activeState,
        bool safeModeActive,
        bool effectsEnabled)
    {
        if (!animationsEnabled || safeModeActive || !effectsEnabled)
        {
            return false;
        }
        if (daemonOnline && (activeState == (uint)DynamicStateId.BatterySaver ||
            activeState == (uint)DynamicStateId.FullscreenApp))
        {
            return false;
        }
        return true;
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }
        _disposed = true;
        if (_eventsAttached)
        {
            AppStateService.Current.ConfigChanged -= OnConfigChanged;
            AppStateService.Current.StatusChanged -= OnStatusChanged;
            AppStateService.Current.AppearanceChanged -= OnAppearanceChanged;
            ActualThemeChanged -= AppearancePage_ActualThemeChanged;
            s_uiSettings.TextScaleFactorChanged -= OnTextScaleFactorChanged;
            _eventsAttached = false;
        }
        if (_swatchDebounceTimer is not null)
        {
            _swatchDebounceTimer.Stop();
            _swatchDebounceTimer.Tick -= SwatchDebounceTimer_Tick;
            _swatchDebounceTimer = null;
        }
        _appliedSwatchKey = null;
        _desiredSwatchKey = null;
        _swatchRenderInFlight = false;
        TeardownPreview();
    }
}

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
using Microsoft.UI.Xaml.Media.Animation;
using Microsoft.UI.Xaml.Media.Imaging;
using Microsoft.UI.Xaml.Navigation;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;
using Roundly.Settings.Services;
using Windows.Foundation;
using Windows.Graphics.Imaging;
using Windows.Storage.Streams;
using Windows.UI;
using Windows.UI.ViewManagement;

namespace Roundly.Settings.Pages;

internal sealed class SingleFlightKeyGate<TKey> where TKey : notnull
{
    private readonly object _gate = new();
    private TKey? _inFlight;

    public bool TryBegin(TKey key)
    {
        lock (_gate)
        {
            if (_inFlight is not null && EqualityComparer<TKey>.Default.Equals(_inFlight, key))
            {
                return false;
            }
            _inFlight = key;
            return true;
        }
    }

    public void Complete(TKey key)
    {
        lock (_gate)
        {
            if (_inFlight is not null && EqualityComparer<TKey>.Default.Equals(_inFlight, key))
            {
                _inFlight = default;
            }
        }
    }

    public void Clear()
    {
        lock (_gate)
        {
            _inFlight = default;
        }
    }
}

public sealed partial class AppearancePage : Page, IDisposable
{
    private static readonly SolidColorBrush s_transparentBrush = new(Color.FromArgb(0, 0, 0, 0));
    private static readonly Color s_activeOutlineFallback = Color.FromArgb(255, 76, 194, 255);
    private static readonly Color s_idleOutlineFallback = Color.FromArgb(64, 148, 163, 184);
    private static readonly Color s_edgeActiveBgFallback = Color.FromArgb(220, 2, 132, 199);
    private static readonly Color s_compactPillBgFallback = Color.FromArgb(255, 2, 132, 199);
    private static readonly Color s_compactPillFgFallback = Color.FromArgb(255, 255, 255, 255);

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

    private readonly record struct ThumbnailCacheKey(
        string WallpaperPath,
        long WallpaperTimestampTicks,
        uint SolidColorRgb,
        bool SystemLight,
        bool AppsLight,
        bool AdaptiveWallpaperColor,
        uint MonitorKey,
        ulong AnalysisGeneration,
        uint Dpi);

    private RenderPreviewBridge? _previewBridge;
    private DispatcherQueueTimer? _gpuWarmupTimer;
    private int _gpuWarmupRemaining;
    private DispatcherQueueTimer? _backdropReloadTimer;
    private int _backdropReloadRemaining;
    private uint _lastPreviewMonitorKey;
    private ulong _lastAppearanceGen;
    private TaskbarEdge _previewEdge = TaskbarEdge.Bottom;
    private bool _previewEdgeUserSelected;
    private bool _previewInitAttempted;
    private int _previewInitAttempts;
    private DispatcherQueueTimer? _previewInitRetryTimer;
    private bool _cursorHintDismissed;
    private bool _responsiveStateInitialized;
    private bool _isNarrowLayout;
    private int _cardColumnsApplied;
    private bool _isDraggingLightPad;
    private bool _previewSplitComparisonOn;
    private int _previewAppCount = PreviewAppCountMath.DefaultCount;
    private Storyboard? _previewPulseStoryboard;
    private bool _eventsAttached;
    private bool _suppressUiEvents = true;
    private bool _disposed;
    private TextBlock? _labelMeasurer;
    private TextBlock? _saveStateText;
    private ThumbnailCacheKey? _thumbnailCacheKey;
    private string _decodedCropPath = string.Empty;
    private long _decodedCropTimestampTicks;
    private bool _decodedCropSystemLight;
    private byte[]? _cachedWallpaperCrop;
    private long _thumbnailRequestSerial;
    private readonly SingleFlightKeyGate<ThumbnailCacheKey> _thumbnailGate = new();
    private CancellationTokenSource? _thumbnailDecodeCts;
    private bool _pointerFrameQueued;
    private bool _previewRenderingSubscribed;
    private uint _activePreviewPointerId;
    private Point _pendingPointerPoint;
    private bool _pendingPointerExited;
    private bool _hasPendingPointerPoint;
    private PreviewRectDip _fallbackBarBounds = new(18, 148, 744, 53, 12);

    public AppearancePage()
    {
        InitializeComponent();
        InitializeStaticTooltips();
        InitializeAccessibility();
        InitializeSaveStateIndicator();

        Loaded += AppearancePage_Loaded;
        Unloaded += AppearancePage_Unloaded;
    }

    private void InitializeSaveStateIndicator()
    {
        try
        {
            _saveStateText = new TextBlock
            {
                FontSize = 12,
                TextWrapping = TextWrapping.Wrap,
                Visibility = Visibility.Collapsed
            };
            if (Application.Current.Resources.TryGetValue("CaptionMutedStyle", out object? styleObj) &&
                styleObj is Style captionStyle)
            {
                _saveStateText.Style = captionStyle;
            }
            if (ControlsScrollViewer.Content is StackPanel stack)
            {
                int insertIndex = stack.Children.Count > 0 ? 1 : 0;
                stack.Children.Insert(insertIndex, _saveStateText);
            }
        }
        catch
        {
            _saveStateText = null;
        }
    }

    private void UpdateSaveStateIndicator()
    {
        if (_saveStateText == null)
        {
            return;
        }
        AppStateService svc = AppStateService.Current;
        string text = svc.LastActionFeedback;
        if (svc.HasConfigSyncConflict && string.IsNullOrEmpty(text))
        {
            text = StringsService.Get("AppState_Offline");
        }
        else if (svc.HasUnconfirmedChanges && string.IsNullOrEmpty(text))
        {
            text = StringsService.Get("AppState_Offline");
        }
        _saveStateText.Text = text;
        _saveStateText.Visibility = string.IsNullOrWhiteSpace(text) ? Visibility.Collapsed : Visibility.Visible;
    }

    private void InitializeStaticTooltips()
    {
        ToolTipService.SetToolTip(EdgeLeftBtn, StringsService.Get("PreviewEdgeLeft.Content"));
        ToolTipService.SetToolTip(EdgeTopBtn, StringsService.Get("PreviewEdgeTop.Content"));
        ToolTipService.SetToolTip(EdgeRightBtn, StringsService.Get("PreviewEdgeRight.Content"));
        ToolTipService.SetToolTip(EdgeBottomBtn, StringsService.Get("PreviewEdgeBottom.Content"));
        ToolTipService.SetToolTip(ResetMaterialDefaultsBtn, StringsService.Get("MaterialResetDefaults.Content"));
        ToolTipService.SetToolTip(PreviewInfoBtn, StringsService.Get("AppearancePreviewInfoTooltip"));
        ToolTipService.SetToolTip(PreviewSplitBtn, StringsService.Get("PreviewSplitToggle"));
        ToolTipService.SetToolTip(PreviewAppsMinusBtn, StringsService.Get("PreviewAppsFewer"));
        ToolTipService.SetToolTip(PreviewAppsPlusBtn, StringsService.Get("PreviewAppsMore"));
        ToolTipService.SetToolTip(LightDirResetBtn, StringsService.Get("AppearanceLightReset.Content"));
    }

    private void InitializeAccessibility()
    {
        AutomationProperties.SetName(EdgeLeftBtn, StringsService.Get("PreviewEdgeLeft.Content"));
        AutomationProperties.SetName(EdgeTopBtn, StringsService.Get("PreviewEdgeTop.Content"));
        AutomationProperties.SetName(EdgeRightBtn, StringsService.Get("PreviewEdgeRight.Content"));
        AutomationProperties.SetName(EdgeBottomBtn, StringsService.Get("PreviewEdgeBottom.Content"));
        AutomationProperties.SetName(PreviewInfoBtn, StringsService.Get("AppearancePreviewInfoTooltip"));
        AutomationProperties.SetName(PreviewSplitBtn, StringsService.Get("PreviewSplitToggle"));
        AutomationProperties.SetName(PreviewAppsMinusBtn, StringsService.Get("PreviewAppsFewer"));
        AutomationProperties.SetName(PreviewAppsPlusBtn, StringsService.Get("PreviewAppsMore"));
        AutomationProperties.SetName(ResetMaterialDefaultsBtn, StringsService.Get("MaterialResetDefaults.Content"));
        AutomationProperties.SetName(LightDirResetBtn, StringsService.Get("AppearanceLightReset.Content"));
        AutomationProperties.SetName(AdaptiveColorSwitch, StringsService.Get("AppearanceAdaptiveTitle.Text"));

        LinkAccessibleLabel(CustomThicknessSlider, CustomThicknessLabel, "LayoutCustomThicknessLabel.Text");
        LinkAccessibleLabel(QuickRoundnessSlider, QuickRoundnessLabel, "AppearanceSliderRoundness.Text");
        LinkAccessibleLabel(IslandGapSlider, IslandGapLabel, "AppearanceCompactGapLabel.Text");
        LinkAccessibleLabel(OuterMarginEdgeSlider, OuterMarginEdgeLabel, "LayoutOuterMarginEdgeLabel.Text");
        LinkAccessibleLabel(OuterMarginEndsSlider, OuterMarginEndsLabel, "LayoutOuterMarginEndsLabel.Text");
        LinkAccessibleLabel(SquircleExpSlider, SquircleExpLabel, "LayoutSquircleExpLabel.Text");
        LinkAccessibleLabel(StartRadiusSlider, StartRadiusLabel, "LayoutElemStartTitle.Text");
        LinkAccessibleLabel(AppRadiusSlider, AppRadiusLabel, "LayoutElemAppsTitle.Text");
        LinkAccessibleLabel(TrayRadiusSlider, TrayRadiusLabel, "LayoutElemTrayTitle.Text");
        LinkAccessibleLabel(NotifRadiusSlider, NotifRadiusLabel, "LayoutElemClockTitle.Text");
        LinkAccessibleLabel(QuickOpacitySlider, QuickOpacityLabel, "AppearanceSliderOpacity.Text");
        LinkAccessibleLabel(QuickBlurSlider, QuickBlurLabel, "AppearanceSliderBlur.Text");
        LinkAccessibleLabel(RefractionSlider, RefractionLabel, "MaterialRefractionLabel.Text");
        LinkAccessibleLabel(EdgeWidthSlider, EdgeWidthLabel, "MaterialEdgeWidthLabel.Text");
        LinkAccessibleLabel(DispersionSlider, DispersionLabel, "MaterialDispersionLabel.Text");
        LinkAccessibleLabel(SmoothKSlider, SmoothKLabel, "MaterialSmoothKLabel.Text");
        LinkAccessibleLabel(QuickSpecularSlider, QuickSpecularLabel, "AppearanceSliderHighlight.Text");
        LinkAccessibleLabel(SaturationSlider, SaturationLabel, "MaterialSaturationLabel.Text");
        LinkAccessibleLabel(RimDarkeningSlider, RimDarkeningLabel, "MaterialRimDarkeningLabel.Text");
        LinkAccessibleLabel(SpecularSharpnessSlider, SpecularSharpnessLabel, "MaterialSpecularSharpnessLabel.Text");
        LinkAccessibleLabel(FresnelSlider, FresnelLabel, "MaterialFresnelLabel.Text");
        LinkAccessibleLabel(LiquidFrostSlider, LiquidFrostLabel, "AppearanceLiquidFrostTitle.Text");
        LinkAccessibleLabel(MaterialDensitySlider, MaterialDensityLabel, "AppearanceMaterialDensityTitle.Text");

        Button[] swatches = [Swatch0Btn, Swatch1Btn, Swatch2Btn, Swatch3Btn, Swatch4Btn, Swatch5Btn];
        for (int i = 0; i < swatches.Length; i++)
        {
            AutomationProperties.SetName(swatches[i], $"{StringsService.Get("AppearanceTintLabel.Text")} {i + 1}");
            AutomationProperties.SetLabeledBy(swatches[i], TintLabel);
        }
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
            if (_disposed || !IsLoaded)
            {
                return;
            }
            // U16: invalidate cached column layout without waiting for a resize.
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
            AppStateService.Current.SaveStateChanged += OnSaveStateChanged;
            ActualThemeChanged += AppearancePage_ActualThemeChanged;
            s_uiSettings.TextScaleFactorChanged += OnTextScaleFactorChanged;
            _eventsAttached = true;
        }

        if (!_previewEdgeUserSelected && AppStateService.Current.IsDaemonOnline)
        {
            _previewEdge = SanitizeEdge(AppStateService.Current.GetStatus().TaskbarEdge);
        }

        ApplyResponsiveLayout(WorkbenchRootGrid.ActualWidth);
        UpdateMaterialCardsGridColumns();
        LoadFromState();
        UpdateSaveStateIndicator();
        TryInitializeNativePreview();
    }

    private void AppearancePage_Unloaded(object sender, RoutedEventArgs e)
    {
        if (_eventsAttached)
        {
            AppStateService.Current.ConfigChanged -= OnConfigChanged;
            AppStateService.Current.StatusChanged -= OnStatusChanged;
            AppStateService.Current.AppearanceChanged -= OnAppearanceChanged;
            AppStateService.Current.SaveStateChanged -= OnSaveStateChanged;
            ActualThemeChanged -= AppearancePage_ActualThemeChanged;
            s_uiSettings.TextScaleFactorChanged -= OnTextScaleFactorChanged;
            _eventsAttached = false;
        }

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
        SetSegmentButtonState(CompactAutoBtn, decoded.CompactPref == CompactDockPref.ThemeDefault);
        SetSegmentButtonState(CompactOnBtn, decoded.CompactPref == CompactDockPref.ExplicitOn);
        SetSegmentButtonState(CompactOffBtn, decoded.CompactPref == CompactDockPref.ExplicitOff);
        SetSegmentButtonState(MotionFluidBtn, decoded.MotionProfile == MotionProfile.Fluid);
        SetSegmentButtonState(MotionCalmBtn, decoded.MotionProfile == MotionProfile.Calm);
        SetSegmentButtonState(MotionInstantBtn, decoded.MotionProfile == MotionProfile.Instant);
        UpdatePreviewEdgeButtons();
        UpdateSwatchSelection(cfg.BaseMaterial.TintR, cfg.BaseMaterial.TintG, cfg.BaseMaterial.TintB);
        EnsureMaterialThumbnailsUpdated(in cfg, in ap);
    }

    protected override void OnNavigatedTo(NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        if (!_disposed && IsLoaded)
        {
            ApplyResponsiveLayout(WorkbenchRootGrid.ActualWidth);
            UpdateMaterialCardsGridColumns();
            LoadFromState();
            TryInitializeNativePreview();
        }
    }

    private void WorkbenchRootGrid_SizeChanged(object sender, SizeChangedEventArgs e)
    {
        ApplyResponsiveLayout(e.NewSize.Width);
        UpdateMaterialCardsGridColumns();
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
            MatCardMicaText.Text,
            MatCardMicaAltText.Text,
            MatCardAcrylicText.Text,
            MatCardBlurText.Text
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
            MatGridCol4.Width = new GridLength(0, GridUnitType.Pixel);
            MatGridRow0.Height = new GridLength(1, GridUnitType.Star);
            MatGridRow1.Height = new GridLength(1, GridUnitType.Star);
            MatGridRow2.Height = new GridLength(1, GridUnitType.Star);
            MaterialCardsGrid.RowSpacing = 8;
            Grid.SetRow(MatCardMicaAltBtn, 1);
            Grid.SetColumn(MatCardMicaAltBtn, 0);
            Grid.SetRow(MatCardAcrylicBtn, 1);
            Grid.SetColumn(MatCardAcrylicBtn, 1);
            Grid.SetRow(MatCardBlurBtn, 2);
            Grid.SetColumn(MatCardBlurBtn, 0);
        }
        else if (cols < 5)
        {
            MatGridCol2.Width = new GridLength(1, GridUnitType.Star);
            MatGridCol3.Width = new GridLength(0, GridUnitType.Pixel);
            MatGridCol4.Width = new GridLength(0, GridUnitType.Pixel);
            MatGridRow0.Height = new GridLength(1, GridUnitType.Star);
            MatGridRow1.Height = new GridLength(1, GridUnitType.Star);
            MatGridRow2.Height = new GridLength(0, GridUnitType.Pixel);
            MaterialCardsGrid.RowSpacing = 8;
            Grid.SetRow(MatCardMicaAltBtn, 0);
            Grid.SetColumn(MatCardMicaAltBtn, 2);
            Grid.SetRow(MatCardAcrylicBtn, 1);
            Grid.SetColumn(MatCardAcrylicBtn, 0);
            Grid.SetRow(MatCardBlurBtn, 1);
            Grid.SetColumn(MatCardBlurBtn, 1);
        }
        else
        {
            MatGridCol2.Width = new GridLength(1, GridUnitType.Star);
            MatGridCol3.Width = new GridLength(1, GridUnitType.Star);
            MatGridCol4.Width = new GridLength(1, GridUnitType.Star);
            MatGridRow0.Height = new GridLength(1, GridUnitType.Star);
            MatGridRow1.Height = new GridLength(0, GridUnitType.Pixel);
            MatGridRow2.Height = new GridLength(0, GridUnitType.Pixel);
            MaterialCardsGrid.RowSpacing = 0;
            Grid.SetRow(MatCardMicaAltBtn, 0);
            Grid.SetColumn(MatCardMicaAltBtn, 2);
            Grid.SetRow(MatCardAcrylicBtn, 0);
            Grid.SetColumn(MatCardAcrylicBtn, 3);
            Grid.SetRow(MatCardBlurBtn, 0);
            Grid.SetColumn(MatCardBlurBtn, 4);
        }
    }

    private void ApplyResponsiveLayout(double width)
    {
        if (width < 32)
        {
            return;
        }

        bool narrow = width < 940.0;
        if (_responsiveStateInitialized && narrow == _isNarrowLayout && RightCanvasHost.ActualWidth > 0)
        {
            return;
        }
        _responsiveStateInitialized = true;
        _isNarrowLayout = narrow;

        if (narrow)
        {
            LeftControlsColumn.Width = new GridLength(1, GridUnitType.Star);
            RightCanvasColumn.Width = new GridLength(0, GridUnitType.Pixel);
            PrimaryRow.Height = GridLength.Auto;
            SecondaryRow.Height = new GridLength(1, GridUnitType.Star);

            Grid.SetRow(RightCanvasHost, 0);
            Grid.SetColumn(RightCanvasHost, 0);
            Grid.SetRow(ControlsScrollViewer, 1);
            Grid.SetColumn(ControlsScrollViewer, 0);

            RightCanvasHost.MaxHeight = double.PositiveInfinity;
            PreviewViewportRow.Height = GridLength.Auto;
            PreviewViewportRow.MinHeight = 148;
            PreviewHostGrid.MinHeight = 148;
            PreviewHostGrid.Height = 156;
            PreviewBottomStack.Margin = new Thickness(0, 10, 0, 0);
        }
        else
        {
            LeftControlsColumn.Width = new GridLength(1.05, GridUnitType.Star);
            RightCanvasColumn.Width = new GridLength(1, GridUnitType.Star);
            PrimaryRow.Height = new GridLength(1, GridUnitType.Star);
            SecondaryRow.Height = new GridLength(0, GridUnitType.Pixel);

            Grid.SetRow(ControlsScrollViewer, 0);
            Grid.SetColumn(ControlsScrollViewer, 0);
            Grid.SetRow(RightCanvasHost, 0);
            Grid.SetColumn(RightCanvasHost, 1);

            RightCanvasHost.MaxHeight = double.PositiveInfinity;
            PreviewViewportRow.Height = new GridLength(1, GridUnitType.Star);
            PreviewViewportRow.MinHeight = 220;
            PreviewHostGrid.MinHeight = 220;
            PreviewHostGrid.Height = double.NaN;
            PreviewBottomStack.Margin = new Thickness(0, 14, 0, 0);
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
                    if (_previewBridge is { IsBound: true })
                    {
                        _previewBridge.RenderFrame(out float gpuMs);
                        UpdatePreviewModeBadge(gpuMs);
                    }
                }
            }

            RoundlyConfigSnapshot curCfg = AppStateService.Current.GetConfig();
            DecodedMaterialCode dec = PresetCodec.DecodeMaterialCode(curCfg.ActivePresetIndex);
            RoundlyMonitorAppearancePayload curAp = ResolveEffectiveAppearanceForUi(in curCfg);
            UpdateLiveStatusIndicators(in curCfg, in dec, in curAp);
        });
    }

    private void OnSaveStateChanged()
    {
        DispatcherQueue.TryEnqueue(() =>
        {
            if (_disposed || !IsLoaded) return;
            UpdateSaveStateIndicator();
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

            UpdateAdaptiveUi(in cfg, in decoded, in ap);
            UpdateLiveStatusIndicators(in cfg, in decoded, in ap);
            UpdatePreviewOverlaysAndFallback(in cfg, in ap);
            EnsureMaterialThumbnailsUpdated(in cfg, in ap);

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
                _previewBridge.RenderFrame(out float gpuMs);
                UpdatePreviewModeBadge(gpuMs);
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
            ? (uint)(online
                ? st.ActiveRenderTier
                : (uint)RenderTier.T2_BakedExact)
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
            PreviewModeBadgeText.Text = StringsService.Get("Preview_BadgeFallback");
            UpdatePreviewOverlaysAndFallback(in cfg, in ap);
            if (_previewInitAttempts < 3 && !_disposed)
            {
                // U08: bounded retry once layout/swapchain readiness settles.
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
        // U08: combine initial monitor+edge so only one backdrop decode is scheduled.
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
        _previewBridge.RenderFrame(out float gpuMs);
        UpdatePreviewModeBadge(gpuMs);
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
        _previewBridge.RenderFrame(out float gpuMs);
        UpdatePreviewModeBadge(gpuMs);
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
            _previewBridge.RenderFrame(out float gpuMs);
            UpdatePreviewModeBadge(gpuMs);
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
            _previewBridge.RenderFrame(out float gpuMs);
            UpdatePreviewModeBadge(gpuMs);
            sender.Stop();
        }
        else if (_backdropReloadRemaining <= 0)
        {
            sender.Stop();
        }
    }

    private void UpdatePreviewModeBadge(float gpuMs)
    {
        bool paused = AppStateService.Current.GetConfig().Enabled == 0u;
        if (paused)
        {
            PreviewModeBadgeText.Text = StringsService.Get("Shell_StatusPaused");
        }
        else if (_previewBridge is { IsBound: true })
        {
            PreviewModeBadgeText.Text = gpuMs > 0.0001f
                ? StringsService.Format("Material_PreviewGpuFormat", gpuMs)
                : StringsService.Get("Preview_BadgeHardware");
        }
        else
        {
            PreviewModeBadgeText.Text = StringsService.Get("Preview_BadgeFallback");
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
            UpdateAdaptiveUi(in cfg, in decoded, in ap);
            UpdatePreviewEdgeButtons();

            // Shape silhouettes
            var layoutMode = (LayoutMode)l.Mode;
            UpdateShapeButtons(layoutMode);

            // Compact Dock segmented selector (Schema v4 layout-aware default)
            bool effectiveCompact = PresetCodec.ResolveCompactDockEnabled(cfg.ActivePresetIndex, layoutMode);
            bool defaultCompact = PresetCodec.DefaultCompactForLayout(layoutMode);
            SetSegmentButtonState(CompactAutoBtn, decoded.CompactPref == CompactDockPref.ThemeDefault);
            SetSegmentButtonState(CompactOnBtn, decoded.CompactPref == CompactDockPref.ExplicitOn);
            SetSegmentButtonState(CompactOffBtn, decoded.CompactPref == CompactDockPref.ExplicitOff);
            string stateLabel = StringsService.Get(effectiveCompact ? "Compact_StateOn" : "Compact_StateOff");
            string defLabel = StringsService.Get(defaultCompact ? "Compact_StateOn" : "Compact_StateOff");
            CompactDockStatusText.Text = StringsService.Format("Appearance_CompactStatusFormat", stateLabel, defLabel);

            // Motion & Feel segmented selector (Schema v4 bits 19..20)
            SetSegmentButtonState(MotionFluidBtn, decoded.MotionProfile == MotionProfile.Fluid);
            SetSegmentButtonState(MotionCalmBtn, decoded.MotionProfile == MotionProfile.Calm);
            SetSegmentButtonState(MotionInstantBtn, decoded.MotionProfile == MotionProfile.Instant);
            MotionProfileStatusText.Text = StringsService.Get(decoded.MotionProfile switch
            {
                MotionProfile.Calm => "AppearanceMotionStatusCalm",
                MotionProfile.Instant => "AppearanceMotionStatusInstant",
                _ => "AppearanceMotionStatusFluid"
            });

            // Right-pane Contextual Control (Frost / Density / Description)
            bool isLiquid = matId == MaterialId.LiquidGlass;
            bool isDensityMat = matId is MaterialId.Acrylic or MaterialId.Blur;
            LiquidFrostCard.Visibility = isLiquid ? Visibility.Visible : Visibility.Collapsed;
            MaterialDensityCard.Visibility = isDensityMat ? Visibility.Visible : Visibility.Collapsed;
            MaterialInfoCard.Visibility = (!isLiquid && !isDensityMat) ? Visibility.Visible : Visibility.Collapsed;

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
            else if (isDensityMat)
            {
                int density = Math.Clamp((int)MathF.Round(m.TintOpacity * 100f), 0, 100);
                MaterialDensitySlider.Value = density;
                MaterialDensityValueText.Text = $"{density}%";
            }
            else
            {
                ActiveMaterialInfoTitle.Text = PresetCatalog.GetMaterialDisplayName(matId);
                ActiveMaterialInfoDesc.Text = matId switch
                {
                    MaterialId.Mica => StringsService.Get("Material_Desc_Mica"),
                    MaterialId.MicaAlt => StringsService.Get("Material_Desc_MicaAlt"),
                    MaterialId.Clear => StringsService.Get("Material_Desc_Clear"),
                    MaterialId.Solid => StringsService.Get("Material_Desc_Solid"),
                    _ => StringsService.Get("Material_Desc_LiquidGlass")
                };
            }

            // Size & Spacing Expander
            SelectComboByTag(SizeModeCombo, l.SizeMode);
            bool isCustomSize = l.SizeMode == (uint)TaskbarSizeMode.Custom;
            CustomThicknessPanel.Visibility = isCustomSize ? Visibility.Visible : Visibility.Collapsed;
            float clampedThickness = Math.Clamp(l.CustomThicknessPx, 32f, 76f);
            CustomThicknessSlider.Value = clampedThickness;
            CustomThicknessValueText.Text = $"{clampedThickness:F0} px";

            QuickRoundnessSlider.Value = CornerRadiusSentinel.ToSliderValue(l.CapsuleCornerRadius, 24f);
            QuickRoundnessValueText.Text = FormatCornerRadiusLabel(l.CapsuleCornerRadius);

            float clampedGap = Math.Clamp(l.IslandGap, 0f, 32f);
            IslandGapSlider.Value = clampedGap;
            IslandGapValueText.Text = $"{clampedGap:F0} px";

            OuterMarginEdgeSlider.Value = Math.Clamp(l.OuterMarginEdge, 0f, 24f);
            OuterMarginEndsSlider.Value = Math.Clamp(l.OuterMarginEnds, 0f, 64f);
            SquircleExpSlider.Value = Math.Clamp(l.SquircleExp, 2.0f, 8.0f);

            OuterMarginEdgeValueText.Text = $"{l.OuterMarginEdge:F0} px";
            OuterMarginEndsValueText.Text = $"{l.OuterMarginEnds:F0} px";
            SquircleExpValueText.Text = $"{l.SquircleExp:F1}";

            ClickThroughIslandsSwitch.IsOn = l.ClickThroughBetweenIslands != 0;
            ClickThroughIconsSwitch.IsOn = l.ClickThroughBetweenIcons != 0;
            FittsEdgeExtendSwitch.IsOn = l.FittsEdgeExtend != 0;

            SelectComboByTag(StartShapeCombo, l.StartButton.Shape);
            StartRadiusSlider.Value = CornerRadiusSentinel.ToSliderValue(l.StartButton.CornerRadius, 28f);
            StartRadiusValueText.Text = FormatCornerRadiusLabel(l.StartButton.CornerRadius);

            SelectComboByTag(AppShapeCombo, l.AppButtons.Shape);
            AppRadiusSlider.Value = CornerRadiusSentinel.ToSliderValue(l.AppButtons.CornerRadius, 28f);
            AppRadiusValueText.Text = FormatCornerRadiusLabel(l.AppButtons.CornerRadius);

            SelectComboByTag(TrayShapeCombo, l.TrayArea.Shape);
            TrayRadiusSlider.Value = CornerRadiusSentinel.ToSliderValue(l.TrayArea.CornerRadius, 28f);
            TrayRadiusValueText.Text = FormatCornerRadiusLabel(l.TrayArea.CornerRadius);

            SelectComboByTag(NotifShapeCombo, l.NotificationArea.Shape);
            NotifRadiusSlider.Value = CornerRadiusSentinel.ToSliderValue(l.NotificationArea.CornerRadius, 28f);
            NotifRadiusValueText.Text = FormatCornerRadiusLabel(l.NotificationArea.CornerRadius);

            // Advanced Optics Expander (Material-conditional + manual ColorPicker restored when Adaptive off)
            bool showAdaptiveTintNotice = decoded.AdaptiveWallpaperColor && matId != MaterialId.Solid && matId != MaterialId.Clear;
            ManualTintAdaptiveNotice.Visibility = showAdaptiveTintNotice ? Visibility.Visible : Visibility.Collapsed;
            ManualTintPickerRow.Visibility = showAdaptiveTintNotice ? Visibility.Collapsed : Visibility.Visible;

            bool supportsBlur = matId is MaterialId.LiquidGlass or MaterialId.Acrylic or MaterialId.Blur;
            AdvBlurRow.Visibility = supportsBlur ? Visibility.Visible : Visibility.Collapsed;
            AdvRefractionPanel.Visibility = isLiquid ? Visibility.Visible : Visibility.Collapsed;

            UpdateSwatchSelection(m.TintR, m.TintG, m.TintB);
            UpdateCustomColorDot(m.TintR, m.TintG, m.TintB);

            QuickOpacitySlider.Value = Math.Clamp(m.TintOpacity, 0f, 1f);
            QuickBlurSlider.Value = Math.Clamp(m.Blur, 0f, 32f);
            QuickSpecularSlider.Value = Math.Clamp(m.SpecularIntensity, 0f, 1f);

            QuickOpacityValueText.Text = $"{m.TintOpacity:P0}";
            QuickBlurValueText.Text = $"{m.Blur:F1}";
            QuickSpecularValueText.Text = $"{m.SpecularIntensity:F2}";

            // Clamp only the interactive thumb. Legacy stored values stay untouched and remain visible in the labels.
            RefractionSlider.Value = Math.Clamp(m.Refraction, 0f, 1f);
            EdgeWidthSlider.Value = Math.Clamp(m.EdgeWidth, 8f, 12f);
            DispersionSlider.Value = Math.Clamp(m.Dispersion, 0f, 0.55f);
            SmoothKSlider.Value = Math.Clamp(m.SmoothK, 0f, 20f);
            SaturationSlider.Value = Math.Clamp(m.Saturation, 0.5f, 2.0f);
            RimDarkeningSlider.Value = Math.Clamp(m.RimDarkening, 0f, 1f);
            SpecularSharpnessSlider.Value = Math.Clamp(m.SpecularSharpness, 14f, 24f);
            FresnelSlider.Value = Math.Clamp(m.Fresnel, 0f, 1f);

            RefractionValueText.Text = $"{m.Refraction:F2}";
            EdgeWidthValueText.Text = $"{m.EdgeWidth:F1} px";
            DispersionValueText.Text = $"{m.Dispersion:F2}";
            SmoothKValueText.Text = $"{m.SmoothK:F1}";
            SaturationValueText.Text = $"{m.Saturation:F2}";
            RimDarkeningValueText.Text = $"{m.RimDarkening:P0}";
            SpecularSharpnessValueText.Text = $"{m.SpecularSharpness:F0}";
            FresnelValueText.Text = $"{m.Fresnel:F2}";

            float lx = LightDirectionPadMath.ClampCoord(m.LightDirX);
            float ly = LightDirectionPadMath.ClampCoord(m.LightDirY);
            PositionLightPadHandle(lx, ly);
            UpdateLightDirReadout(lx, ly);

            // Render Engine
            uint uiTier = m.PreferredTier >= (uint)RenderTier.T3_LiveExact ? (uint)RenderTier.Auto : m.PreferredTier;
            SelectComboByTag(RenderTierCombo, uiTier);

            UpdateLiveStatusIndicators(in cfg, in decoded, in ap);
            UpdatePreviewOverlaysAndFallback(in cfg, in ap);
        }
        finally
        {
            _suppressUiEvents = false;
        }

        EnsureMaterialThumbnailsUpdated(in cfg, in ap);

        if (_previewBridge is { IsBound: true })
        {
            double scale = XamlRoot?.RasterizationScale ?? 1.0;
            uint dpi = (uint)Math.Max(96, Math.Round(scale * 96.0));
            _previewBridge.SetDpi(dpi);
            _previewBridge.SetEdge((uint)_previewEdge);
            _previewBridge.UpdateConfig(in cfg);
            _previewBridge.SetAppearance(in ap);
            _previewBridge.RenderFrame(out float gpuMs);
            UpdatePreviewModeBadge(gpuMs);
        }
    }

    private void UpdateMaterialCardsUi(MaterialId activeId)
    {
        (Button Btn, Border Check, MaterialId Id)[] cards =
        [
            (MatCardLiquidBtn, MatCheckLiquid, MaterialId.LiquidGlass),
            (MatCardMicaBtn, MatCheckMica, MaterialId.Mica),
            (MatCardMicaAltBtn, MatCheckMicaAlt, MaterialId.MicaAlt),
            (MatCardAcrylicBtn, MatCheckAcrylic, MaterialId.Acrylic),
            (MatCardBlurBtn, MatCheckBlur, MaterialId.Blur)
        ];

        foreach (var (btn, check, id) in cards)
        {
            bool active = id == activeId;
            SetButtonOutline(btn, active);
            check.Visibility = active ? Visibility.Visible : Visibility.Collapsed;
        }

        SetButtonOutline(TechMaterialClearBtn, activeId == MaterialId.Clear);
        SetButtonOutline(TechMaterialSolidBtn, activeId == MaterialId.Solid);
    }

    private void UpdateAdaptiveUi(
        in RoundlyConfigSnapshot cfg,
        in DecodedMaterialCode decoded,
        in RoundlyMonitorAppearancePayload ap)
    {
        AdaptiveColorSwitch.IsOn = decoded.AdaptiveWallpaperColor;
        AdaptiveColorSwitch.IsEnabled = decoded.MaterialId != MaterialId.Solid && decoded.MaterialId != MaterialId.Clear;

        RoundlyWallpaperAnalysisPayload analysis = ap.Analysis;
        bool hasValidAnalysis = (analysis.Flags & WallpaperAnalysisFlags.Valid) != 0u;
        bool hasHue = (analysis.Flags & WallpaperAnalysisFlags.HasHue) != 0u;
        bool isLiveWp = (analysis.Flags & WallpaperAnalysisFlags.Live) != 0u;

        // Swatch dot shows extracted wallpaper color (or resolved material tint when neutral/offline)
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

        string sourceCaption = ResolveWallpaperSourceCaption(in analysis, hasValidAnalysis, hasHue, isLiveWp);
        AdaptiveSourceText.Text = sourceCaption;

        byte rr = (byte)Math.Clamp((int)MathF.Round(ap.TintR * 255f), 0, 255);
        byte rg = (byte)Math.Clamp((int)MathF.Round(ap.TintG * 255f), 0, 255);
        byte rb = (byte)Math.Clamp((int)MathF.Round(ap.TintB * 255f), 0, 255);
        string resolvedHex = $"#{rr:X2}{rg:X2}{rb:X2}";
        string tipText = StringsService.Format(
            "Appearance_AdaptiveTooltipFormat",
            sourceCaption,
            resolvedHex,
            ap.TintOpacity * 100f);
        ToolTipService.SetToolTip(AdaptiveColorCard, tipText);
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
            WallpaperColorSource.StaticWallpaper or WallpaperColorSource.StaticWallpaperFallback
                => StringsService.Format("Appearance_AdaptiveSourceMonitorFormat", 1),
            WallpaperColorSource.SolidDesktop
                => StringsService.Get("Appearance_AdaptiveSourceSolid"),
            WallpaperColorSource.SystemAccent
                => StringsService.Get("Appearance_AdaptiveSourceAccent"),
            WallpaperColorSource.NeutralFallback
                => StringsService.Get("Appearance_AdaptiveSourceNeutral"),
            _ => StringsService.Format("Appearance_AdaptiveSourceMonitorFormat", 1)
        };
    }

    private static string FormatCornerRadiusLabel(float radius)
        => CornerRadiusSentinel.IsAutoFullRadius(radius)
            ? StringsService.Get("Appearance_RadiusAuto")
            : $"{radius:F0} px";

    private void PositionLightPadHandle(float dirX, float dirY)
    {
        var (u, v) = LightDirectionPadMath.ToNormalized(dirX, dirY);
        double padW = LightDirectionPadCanvas.Width;
        double padH = LightDirectionPadCanvas.Height;
        double handleW = LightDirectionHandle.Width;
        double handleH = LightDirectionHandle.Height;
        double usableW = Math.Max(0.0, padW - handleW);
        double usableH = Math.Max(0.0, padH - handleH);
        Canvas.SetLeft(LightDirectionHandle, u * usableW);
        Canvas.SetTop(LightDirectionHandle, v * usableH);
    }

    private void UpdateLightDirReadout(float dirX, float dirY)
    {
        var (azimuthDeg, elevationDeg) = LightDirectionPadMath.ToAzimuthElevation(dirX, dirY);
        int az = ((int)Math.Round(azimuthDeg)) % 360;
        LightDirAzimuthText.Text = $"{az}°";
        LightDirElevationText.Text = $"{Math.Round(elevationDeg):F0}°";
    }

    private void UpdateLiveStatusIndicators(
        in RoundlyConfigSnapshot cfg,
        in DecodedMaterialCode decoded,
        in RoundlyMonitorAppearancePayload ap)
    {
        bool online = AppStateService.Current.IsDaemonOnline;
        RoundlyStatusSnapshot st = AppStateService.Current.GetStatus();

        uint activeTier = online
            ? (ap.EffectiveTier != 0u ? ap.EffectiveTier : st.ActiveRenderTier)
            : (cfg.BaseMaterial.PreferredTier != (uint)RenderTier.Auto ? cfg.BaseMaterial.PreferredTier : (uint)RenderTier.T2_BakedExact);
        if (activeTier >= (uint)RenderTier.T3_LiveExact)
        {
            activeTier = (uint)RenderTier.T2_BakedExact;
        }

        bool isNonT2 = !online || activeTier != (uint)RenderTier.T2_BakedExact;
        Visibility t2BadgeVis = isNonT2 ? Visibility.Visible : Visibility.Collapsed;
        RefractionT2Badge.Visibility = t2BadgeVis;
        EdgeWidthT2Badge.Visibility = t2BadgeVis;
        DispersionT2Badge.Visibility = t2BadgeVis;
        SmoothKT2Badge.Visibility = t2BadgeVis;
        T2OnlyOpticsNotice.Visibility = (online && activeTier != (uint)RenderTier.T2_BakedExact)
            ? Visibility.Visible
            : Visibility.Collapsed;

        string tierShort = cfg.Enabled == 0u
            ? StringsService.Get("Shell_StatusPaused")
            : ((RenderTier)activeTier) switch
        {
            RenderTier.T0_Static => StringsService.Get("Appearance_MetaTierT0"),
            RenderTier.T1_CompositionLive => StringsService.Get("Appearance_MetaTierT1"),
            RenderTier.T2_BakedExact => StringsService.Get("Appearance_MetaTierT2"),
            _ => StringsService.Get("Enum_Tier_Auto")
        };

        string sourceShort;
        if (!online)
        {
            ActiveTierReadoutText.Text = StringsService.Get("System_DaemonOffline");
            ActiveTierReasonText.Text = StringsService.Get("Appearance_EngineOfflineHint");
            sourceShort = StringsService.Get("Appearance_MetaSourceOffline");
        }
        else
        {
            string tierName = PresetCatalog.GetRenderTierDisplayName((RenderTier)activeTier);
            ActiveTierReadoutText.Text = tierName;
            bool liveWp = st.LiveWallpaperDetected != 0 || (ap.Analysis.Flags & WallpaperAnalysisFlags.Live) != 0u;
            ActiveTierReasonText.Text = liveWp
                ? StringsService.Get("Appearance_EngineLiveWallpaperHint")
                : StringsService.Format("Appearance_EngineGpuTimingFormat", st.LastRenderGpuMs);

            if (liveWp)
            {
                sourceShort = StringsService.Get("Appearance_MetaSourceLive");
            }
            else
            {
                sourceShort = (WallpaperColorSource)ap.Analysis.ColorSource switch
                {
                    WallpaperColorSource.SolidDesktop => StringsService.Get("Appearance_MetaSourceSolid"),
                    WallpaperColorSource.SystemAccent => StringsService.Get("Appearance_MetaSourceAccent"),
                    WallpaperColorSource.StaticWallpaper or WallpaperColorSource.StaticWallpaperFallback
                        => StringsService.Get("Appearance_MetaSourceDesktopWallpaper"),
                    _ => StringsService.Get("Appearance_MetaSourceDesktopWallpaper")
                };
            }
        }

        PreviewMetaText.Text = StringsService.Format(
            "Appearance_MonitorMetaFormat",
            1,
            online ? tierShort : StringsService.Get("Appearance_MetaTierLocal"),
            sourceShort);
    }

    private void UpdatePreviewEdgeButtons()
    {
        SetEdgeOverlayButton(EdgeLeftBtn, _previewEdge == TaskbarEdge.Left);
        SetEdgeOverlayButton(EdgeTopBtn, _previewEdge == TaskbarEdge.Top);
        SetEdgeOverlayButton(EdgeRightBtn, _previewEdge == TaskbarEdge.Right);
        SetEdgeOverlayButton(EdgeBottomBtn, _previewEdge == TaskbarEdge.Bottom);
        SetEdgeOverlayButton(PreviewSplitBtn, _previewSplitComparisonOn);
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

    private void SetSegmentButtonState(Button btn, bool active)
    {
        if (active)
        {
            btn.Background = ResolveThemeBrush("RoundlyCompactPillBackgroundBrush", s_compactPillBgFallback);
            btn.Foreground = ResolveThemeBrush("RoundlyCompactPillForegroundBrush", s_compactPillFgFallback);
        }
        else
        {
            btn.ClearValue(BackgroundProperty);
            btn.ClearValue(ForegroundProperty);
        }
    }

    private void UpdatePreviewOverlaysAndFallback(
        in RoundlyConfigSnapshot cfg,
        in RoundlyMonitorAppearancePayload ap)
    {
        GlassMaterialParams m = cfg.BaseMaterial;
        LayoutGeometryParams l = cfg.BaseLayout;
        var mode = (LayoutMode)l.Mode;
        bool isVertical = _previewEdge is TaskbarEdge.Left or TaskbarEdge.Right;
        bool isDocked = mode == LayoutMode.Docked;
        bool isCompact = PresetCodec.ResolveCompactDockEnabled(cfg.ActivePresetIndex, mode);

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

        PreviewLabelPill.Margin = _previewEdge == TaskbarEdge.Left
            ? new Thickness(62, 10, 0, 0)
            : new Thickness(10, 10, 0, 0);

        PreviewToolsPill.Margin = _previewEdge == TaskbarEdge.Right
            ? new Thickness(10, 46, 62, 0)
            : new Thickness(10, 46, 10, 0);

        if (!_cursorHintDismissed)
        {
            (PreviewCursorHintPill.HorizontalAlignment, PreviewCursorHintPill.VerticalAlignment, PreviewCursorHintPill.Margin) = _previewEdge switch
            {
                TaskbarEdge.Left => (HorizontalAlignment.Right, VerticalAlignment.Bottom, new Thickness(0, 0, 12, 12)),
                TaskbarEdge.Right => (HorizontalAlignment.Left, VerticalAlignment.Bottom, new Thickness(12, 0, 0, 12)),
                TaskbarEdge.Top => (HorizontalAlignment.Center, VerticalAlignment.Bottom, new Thickness(0, 0, 0, 12)),
                _ => (HorizontalAlignment.Center, VerticalAlignment.Top, new Thickness(0, 86, 0, 0))
            };
        }

        bool useFallback = FallbackPreviewLayer.Visibility == Visibility.Visible;
        bool nativeCirclesFixedCount = !useFallback && mode == LayoutMode.IndividualElements;
        int? requestedApps = nativeCirclesFixedCount ? null : PreviewAppCountMath.Clamp(_previewAppCount);

        PreviewShapeLayoutResult layout = PreviewShapeLayoutHelper.Compute(
            in cfg, _previewEdge, wPx, hPx, dpi, requestedApps);
        _fallbackBarBounds = layout.BarBounds;

        PreviewAppsMinusBtn.IsEnabled = !nativeCirclesFixedCount;
        PreviewAppsPlusBtn.IsEnabled = !nativeCirclesFixedCount;
        int displayedCount = nativeCirclesFixedCount && layout.AppOrbRects.Count > 0
            ? layout.AppOrbRects.Count
            : PreviewAppCountMath.Clamp(_previewAppCount);
        PreviewAppCountText.Text = displayedCount.ToString(CultureInfo.InvariantCulture);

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
            : Math.Clamp(ap.TintOpacity + 0.12f, 0.10f, 0.94f);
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
            int count = PreviewAppCountMath.Clamp(_previewAppCount);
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
        if (isVertical)
        {
            double glyphPx = Math.Clamp(trayArea.W * 0.21, 7.0, 9.0);
            double gap = trayArea.W < 38.0 ? 1.5 : 3.0;
            var glyphRow = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = gap,
                HorizontalAlignment = HorizontalAlignment.Center,
                VerticalAlignment = VerticalAlignment.Center
            };
            glyphRow.Children.Add(MakeTrayGlyph("\uE701", glyphPx, dimInk));
            glyphRow.Children.Add(MakeTrayGlyph("\uE767", glyphPx, dimInk));
            glyphRow.Children.Add(MakeTrayGlyph("\uE83F", glyphPx, dimInk));
            glyphRow.Children.Add(MakeTrayGlyph("\uEA8F", glyphPx, dimInk));

            var clockText = new TextBlock
            {
                Text = "12:34",
                FontSize = Math.Clamp(trayArea.W * 0.22, 7.5, 9.5),
                FontWeight = MatCardLiquidText.FontWeight,
                Foreground = primaryInk,
                HorizontalAlignment = HorizontalAlignment.Center,
                TextAlignment = TextAlignment.Center
            };

            var stack = new StackPanel
            {
                Orientation = Orientation.Vertical,
                Spacing = 3,
                HorizontalAlignment = HorizontalAlignment.Center,
                VerticalAlignment = VerticalAlignment.Center
            };
            stack.Children.Add(glyphRow);
            stack.Children.Add(clockText);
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
            var statusRow = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 4,
                VerticalAlignment = VerticalAlignment.Center
            };
            statusRow.Children.Add(MakeTrayGlyph("\uE701", glyphPx, dimInk));
            statusRow.Children.Add(MakeTrayGlyph("\uE767", glyphPx, dimInk));
            statusRow.Children.Add(MakeTrayGlyph("\uE83F", glyphPx, dimInk));

            var clockText = new TextBlock
            {
                Text = "12:34",
                FontSize = Math.Clamp(trayArea.H * 0.28, 9.0, 11.5),
                FontWeight = MatCardLiquidText.FontWeight,
                Foreground = primaryInk,
                VerticalAlignment = VerticalAlignment.Center
            };

            FontIcon bellIcon = MakeTrayGlyph("\uEA8F", glyphPx, dimInk);
            trayRow.Children.Add(statusRow);
            trayRow.Children.Add(clockText);
            trayRow.Children.Add(bellIcon);

            trayRow.Measure(new Size(double.PositiveInfinity, trayArea.H));
            if (trayRow.DesiredSize.Width > trayArea.W - 4.0)
            {
                trayRow.Children.Remove(bellIcon);
                trayRow.Spacing = 3.5;
            }
            trayContent = trayRow;
        }

        trayContent.Measure(new Size(double.PositiveInfinity, double.PositiveInfinity));
        double tw = trayContent.DesiredSize.Width;
        double th = trayContent.DesiredSize.Height;
        Canvas.SetLeft(trayContent, trayArea.X + Math.Max(0.0, trayArea.W - tw) * 0.5);
        Canvas.SetTop(trayContent, trayArea.Y + Math.Max(0.0, trayArea.H - th) * 0.5);
        target.Children.Add(trayContent);
    }

    private void EnsureMaterialThumbnailsUpdated(in RoundlyConfigSnapshot cfg, in RoundlyMonitorAppearancePayload ap)
    {
        if (_disposed || !IsLoaded)
        {
            return;
        }

        bool hasWp = MaterialCardThumbnailRenderer.TryReadDesktopWallpaperInfo(
            out string wpPath,
            out long wpTicks,
            out uint solidRgb);
        bool systemLight = ThemeSettingsHelper.DetectSystemUsesLightTheme();
        bool appsLight = ActualTheme == ElementTheme.Light
            || (ActualTheme == ElementTheme.Default && ThemeSettingsHelper.DetectAppsUseLightTheme());
        DecodedMaterialCode decoded = PresetCodec.DecodeMaterialCode(cfg.ActivePresetIndex);
        double scale = XamlRoot?.RasterizationScale ?? 1.0;
        uint dpi = (uint)Math.Max(96, Math.Round(scale * 96.0));

        var key = new ThumbnailCacheKey(
            wpPath,
            wpTicks,
            solidRgb,
            systemLight,
            appsLight,
            decoded.AdaptiveWallpaperColor,
            ap.Analysis.MonitorKey,
            ap.Analysis.Generation,
            dpi);

        if (_thumbnailCacheKey.HasValue && _thumbnailCacheKey.Value == key)
        {
            return;
        }

        bool cropMatches = !hasWp
            || (_cachedWallpaperCrop is not null
                && string.Equals(_decodedCropPath, wpPath, StringComparison.OrdinalIgnoreCase)
                && _decodedCropTimestampTicks == wpTicks
                && _decodedCropSystemLight == systemLight);

        if (cropMatches)
        {
            byte[] crop = hasWp && _cachedWallpaperCrop is not null
                ? _cachedWallpaperCrop
                : MaterialCardThumbnailRenderer.BuildSyntheticDepthCrop(
                    MaterialCardThumbnailRenderer.ThumbWidth,
                    MaterialCardThumbnailRenderer.ThumbHeight,
                    systemLight,
                    solidRgb);

            ApplyThumbnailsFromCrop(crop, in ap, key);
            _thumbnailCacheKey = key;
            return;
        }

        // First paint before async decode finishes uses a crisp depth ramp so cards never start empty.
        if (_thumbnailCacheKey is null)
        {
            byte[] placeholderCrop = MaterialCardThumbnailRenderer.BuildSyntheticDepthCrop(
                MaterialCardThumbnailRenderer.ThumbWidth,
                MaterialCardThumbnailRenderer.ThumbHeight,
                systemLight,
                solidRgb);
            ApplyThumbnailsFromCrop(placeholderCrop, in ap, key);
        }

        // U06: one decode task per cache key; duplicate requests coalesce and stale ones cancel.
        if (!_thumbnailGate.TryBegin(key))
        {
            return;
        }
        _thumbnailDecodeCts?.Cancel();
        _thumbnailDecodeCts?.Dispose();
        var decodeCts = new CancellationTokenSource();
        _thumbnailDecodeCts = decodeCts;
        long reqSerial = Interlocked.Increment(ref _thumbnailRequestSerial);
        _ = DecodeWallpaperAndRefreshThumbnailsAsync(reqSerial, key, decodeCts.Token);
    }

    private async Task DecodeWallpaperAndRefreshThumbnailsAsync(
        long reqSerial,
        ThumbnailCacheKey key,
        CancellationToken cancellationToken)
    {
        byte[]? crop = null;
        try
        {
            cancellationToken.ThrowIfCancellationRequested();
            using var fs = new FileStream(key.WallpaperPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            using IRandomAccessStream ras = fs.AsRandomAccessStream();
            BitmapDecoder decoder = await BitmapDecoder.CreateAsync(ras);
            cancellationToken.ThrowIfCancellationRequested();

            uint origW = decoder.PixelWidth;
            uint origH = decoder.PixelHeight;
            if (origW > 0 && origH > 0)
            {
                const uint MaxDim = 320u;
                uint scaledW = origW;
                uint scaledH = origH;
                if (origW >= origH && origW > MaxDim)
                {
                    scaledW = MaxDim;
                    scaledH = Math.Max(24u, (uint)Math.Round(origH * (MaxDim / (double)origW)));
                }
                else if (origH > origW && origH > MaxDim)
                {
                    scaledH = MaxDim;
                    scaledW = Math.Max(24u, (uint)Math.Round(origW * (MaxDim / (double)origH)));
                }

                var transform = new BitmapTransform
                {
                    ScaledWidth = scaledW,
                    ScaledHeight = scaledH,
                    InterpolationMode = BitmapInterpolationMode.Fant
                };

                PixelDataProvider provider = await decoder.GetPixelDataAsync(
                    BitmapPixelFormat.Bgra8,
                    BitmapAlphaMode.Premultiplied,
                    transform,
                    ExifOrientationMode.IgnoreExifOrientation,
                    ColorManagementMode.DoNotColorManage);
                cancellationToken.ThrowIfCancellationRequested();

                byte[] decodedBgra = provider.DetachPixelData();
                crop = MaterialCardThumbnailRenderer.PickContrastingCrop(
                    decodedBgra,
                    (int)scaledW,
                    (int)scaledH,
                    (int)scaledW * 4,
                    key.SystemLight,
                    key.SolidColorRgb);
            }
        }
        catch
        {
            crop = null;
        }

        if (cancellationToken.IsCancellationRequested)
        {
            DispatcherQueue.TryEnqueue(() =>
            {
                if (Volatile.Read(ref _thumbnailRequestSerial) == reqSerial)
                {
                    _thumbnailGate.Complete(key);
                }
            });
            return;
        }

        crop ??= MaterialCardThumbnailRenderer.BuildSyntheticDepthCrop(
            MaterialCardThumbnailRenderer.ThumbWidth,
            MaterialCardThumbnailRenderer.ThumbHeight,
            key.SystemLight,
            key.SolidColorRgb);

        DispatcherQueue.TryEnqueue(() =>
        {
            if (Volatile.Read(ref _thumbnailRequestSerial) == reqSerial)
            {
                _thumbnailGate.Complete(key);
            }
            if (_disposed || !IsLoaded || Volatile.Read(ref _thumbnailRequestSerial) != reqSerial)
            {
                return;
            }

            _decodedCropPath = key.WallpaperPath;
            _decodedCropTimestampTicks = key.WallpaperTimestampTicks;
            _decodedCropSystemLight = key.SystemLight;
            _cachedWallpaperCrop = crop;

            RoundlyConfigSnapshot curCfg = AppStateService.Current.GetConfig();
            RoundlyMonitorAppearancePayload curAp = ResolveEffectiveAppearanceForUi(in curCfg);
            DecodedMaterialCode dec = PresetCodec.DecodeMaterialCode(curCfg.ActivePresetIndex);
            var latestKey = key with { AdaptiveWallpaperColor = dec.AdaptiveWallpaperColor };

            ApplyThumbnailsFromCrop(crop, in curAp, latestKey);
            _thumbnailCacheKey = latestKey;
        });
    }

    private void ApplyThumbnailsFromCrop(
        ReadOnlySpan<byte> cropBgra,
        in RoundlyMonitorAppearancePayload ap,
        ThumbnailCacheKey key)
    {
        byte[][] rawThumbnails = MaterialCardThumbnailRenderer.RenderAllThumbnails(
            cropBgra,
            MaterialCardThumbnailRenderer.ThumbWidth,
            MaterialCardThumbnailRenderer.ThumbHeight,
            in ap.Analysis,
            key.SystemLight,
            key.AppsLight,
            key.AdaptiveWallpaperColor);

        ImageBrush[] brushes =
        [
            MatThumbLiquidBrush,
            MatThumbMicaBrush,
            MatThumbMicaAltBrush,
            MatThumbAcrylicBrush,
            MatThumbBlurBrush
        ];

        for (int i = 0; i < brushes.Length && i < rawThumbnails.Length; i++)
        {
            byte[] pixels = rawThumbnails[i];
            var wb = new WriteableBitmap(MaterialCardThumbnailRenderer.ThumbWidth, MaterialCardThumbnailRenderer.ThumbHeight);
            using (Stream pxStream = wb.PixelBuffer.AsStream())
            {
                pxStream.Write(pixels, 0, pixels.Length);
            }
            wb.Invalidate();
            brushes[i].ImageSource = wb;
        }
    }

    private static void SelectComboByTag(ComboBox combo, uint targetTag)
    {
        string targetStr = targetTag.ToString(CultureInfo.InvariantCulture);
        for (int i = 0; i < combo.Items.Count; i++)
        {
            if (combo.Items[i] is ComboBoxItem item &&
                string.Equals(item.Tag?.ToString(), targetStr, StringComparison.Ordinal))
            {
                combo.SelectedIndex = i;
                return;
            }
        }
        if (combo.Items.Count > 0)
        {
            combo.SelectedIndex = 0;
        }
    }

    private static uint GetSelectedComboTag(ComboBox combo, uint fallback = 0u)
    {
        if (combo.SelectedItem is ComboBoxItem item &&
            uint.TryParse(item.Tag?.ToString(), NumberStyles.Integer, CultureInfo.InvariantCulture, out uint tag))
        {
            return tag;
        }
        return fallback;
    }

    private void SetButtonOutline(Button btn, bool active)
    {
        btn.BorderBrush = active
            ? ResolveThemeBrush("RoundlyActiveOutlineBrush", s_activeOutlineFallback)
            : ResolveThemeBrush("RoundlyIdleOutlineBrush", s_idleOutlineFallback);
        btn.BorderThickness = active ? new Thickness(2) : new Thickness(1);
    }

    private void UpdateShapeButtons(LayoutMode mode)
    {
        SetButtonOutline(ShapeDockedBtn, mode == LayoutMode.Docked);
        SetButtonOutline(ShapePillBtn, mode == LayoutMode.ChromebookPill);
        SetButtonOutline(ShapeIslandsBtn, mode == LayoutMode.Islands);
        SetButtonOutline(ShapeCirclesBtn, mode == LayoutMode.IndividualElements);
    }

    private void UpdateSwatchSelection(float r, float g, float b)
    {
        (Border ring, float sr, float sg, float sb)[] swatches =
        {
            (Swatch0Ring, 0.94f, 0.96f, 1.00f),
            (Swatch1Ring, 0.72f, 0.88f, 1.00f),
            (Swatch2Ring, 0.29f, 0.62f, 0.95f),
            (Swatch3Ring, 0.95f, 0.72f, 0.42f),
            (Swatch4Ring, 0.12f, 0.14f, 0.18f),
            (Swatch5Ring, 0.32f, 0.80f, 0.66f)
        };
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

    private static void MarkCustomVariant(ref RoundlyConfigSnapshot cfg)
    {
        DecodedMaterialCode d = PresetCodec.DecodeMaterialCode(cfg.ActivePresetIndex);
        if (!d.IsFutureSchema)
        {
            cfg.ActivePresetIndex = PresetCodec.EncodeSchema4(
                d.MaterialId,
                PresetCodec.VariantCustom,
                d.CompactPref,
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
        uint variant = id == MaterialId.LiquidGlass ? 35u : PresetCodec.VariantDefault;
        IpcResult result = await AppStateService.Current.ApplyMaterialSelectionAsync(id, variant);
        UpdateSaveStateIndicator();
        if (!result.Success)
        {
            UpdateSaveStateIndicator();
        }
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
        IpcResult result = await AppStateService.Current.ApplyLayoutSelectionAsync((LayoutMode)rawMode);
        UpdateSaveStateIndicator();
        if (!result.Success)
        {
            UpdateSaveStateIndicator();
        }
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
        EnsureMaterialThumbnailsUpdated(in cfg, in ap);
        if (_previewBridge is { IsBound: true })
        {
            _previewBridge.SetEdge((uint)_previewEdge);
            _previewBridge.UpdateConfig(in cfg);
            _previewBridge.SetAppearance(in ap);
            StartBackdropReloadProbe();
            _previewBridge.RenderFrame(out float gpuMs);
            UpdatePreviewModeBadge(gpuMs);
        }
    }

    private void PreviewSplitBtn_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        _previewSplitComparisonOn = !_previewSplitComparisonOn;
        PreviewSplitOverlay.Visibility = _previewSplitComparisonOn ? Visibility.Visible : Visibility.Collapsed;
        SetEdgeOverlayButton(PreviewSplitBtn, _previewSplitComparisonOn);
        TriggerPreviewMotionDemo();
    }

    private void PreviewAppsMinusBtn_Click(object sender, RoutedEventArgs e) => AdjustPreviewAppCount(-1);

    private void PreviewAppsPlusBtn_Click(object sender, RoutedEventArgs e) => AdjustPreviewAppCount(1);

    private void AdjustPreviewAppCount(int delta)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        bool useFallback = FallbackPreviewLayer.Visibility == Visibility.Visible;
        if (!useFallback && (LayoutMode)cfg.BaseLayout.Mode == LayoutMode.IndividualElements)
        {
            return;
        }
        int next = PreviewAppCountMath.Step(_previewAppCount, delta);
        if (next == _previewAppCount) return;
        _previewAppCount = next;
        PreviewAppCountText.Text = next.ToString(CultureInfo.InvariantCulture);
        RoundlyMonitorAppearancePayload ap = ResolveEffectiveAppearanceForUi(in cfg);
        UpdatePreviewOverlaysAndFallback(in cfg, in ap);
        TriggerPreviewMotionDemo();
    }

    private void StopPreviewPulseStoryboard()
    {
        if (_previewPulseStoryboard != null)
        {
            _previewPulseStoryboard.Stop();
            _previewPulseStoryboard = null;
        }
        NativePreviewIconCanvas.Opacity = 1.0;
        FallbackPreviewLayer.Opacity = 1.0;
    }

    private void TriggerPreviewMotionDemo()
    {
        StopPreviewPulseStoryboard();

        bool animationsEnabled = true;
        try
        {
            animationsEnabled = s_uiSettings.AnimationsEnabled;
        }
        catch
        {
        }
        if (!animationsEnabled) return;

        if (_previewBridge is { IsBound: true } bridge)
        {
            if (bridge.TickMotion(out bool needsNextFrame) && needsNextFrame)
            {
                bridge.RenderFrame(out float gpuMs);
                UpdatePreviewModeBadge(gpuMs);
            }
        }

        MotionProfile profile = PresetCodec.GetMotionProfile(AppStateService.Current.GetConfig().ActivePresetIndex);
        if (profile == MotionProfile.Instant)
        {
            return;
        }

        double fromOpacity = profile == MotionProfile.Calm ? 0.82 : 0.62;
        int durationMs = profile == MotionProfile.Calm ? 110 : 180;
        FrameworkElement pulseTarget = _previewBridge is { IsBound: true } ? NativePreviewIconCanvas : FallbackPreviewLayer;
        var fade = new DoubleAnimation
        {
            From = fromOpacity,
            To = 1.0,
            Duration = new Duration(TimeSpan.FromMilliseconds(durationMs)),
            EasingFunction = new CubicEase { EasingMode = EasingMode.EaseOut }
        };
        Storyboard.SetTarget(fade, pulseTarget);
        Storyboard.SetTargetProperty(fade, "Opacity");
        var storyboard = new Storyboard();
        storyboard.Children.Add(fade);
        _previewPulseStoryboard = storyboard;
        storyboard.Begin();
    }

    private void LiquidFrostSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        byte level = (byte)Math.Clamp((int)Math.Round(e.NewValue), 0, 100);
        LiquidFrostValueText.Text = $"{level}%";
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
                    nextMat.TintR = sysLight ? 0xFC / 255.0f : 0x2C / 255.0f;
                    nextMat.TintG = sysLight ? 0xFC / 255.0f : 0x2C / 255.0f;
                    nextMat.TintB = sysLight ? 0xFC / 255.0f : 0x2C / 255.0f;
                }
                else
                {
                    nextMat.TintR = sysLight ? 0xF5 / 255.0f : 0x20 / 255.0f;
                    nextMat.TintG = sysLight ? 0xF7 / 255.0f : 0x24 / 255.0f;
                    nextMat.TintB = sysLight ? 0xFA / 255.0f : 0x2A / 255.0f;
                }
            }

            nextMat.AeroReflections &= ~1u;
            cfg.BaseMaterial = nextMat;
            // Density is manual opacity even when adaptive wallpaper hue is enabled.
            MarkCustomVariant(ref cfg);
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: true);
    }

    private void CompactPrefBtn_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not FrameworkElement fe || fe.Tag is null) return;
        if (!uint.TryParse(fe.Tag.ToString(), NumberStyles.Integer, CultureInfo.InvariantCulture, out uint rawPref)) return;
        CompactDockPref pref = PresetCodec.SanitizeCompactPref(rawPref);

        AppStateService.Current.UpdateConfig(cfg =>
        {
            cfg.ActivePresetIndex = PresetCodec.WithCompactPref(cfg.ActivePresetIndex, pref);
            return cfg;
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

        RoundlyConfigSnapshot updated = AppStateService.Current.GetConfig();
        _previewBridge?.UpdateConfig(in updated);
        TriggerPreviewMotionDemo();
    }

    private void SizeModeCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || SizeModeCombo.SelectedIndex < 0) return;
        uint sizeMode = GetSelectedComboTag(SizeModeCombo, (uint)TaskbarSizeMode.Standard);
        UpdateBaseLayoutField((ref LayoutGeometryParams l) => l.SizeMode = sizeMode, debouncePush: false);
    }

    private void CustomThicknessSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float thickness = (float)e.NewValue;
        CustomThicknessValueText.Text = $"{thickness:F0} px";
        UpdateBaseLayoutField((ref LayoutGeometryParams l) => l.CustomThicknessPx = thickness, debouncePush: true);
    }

    private void QuickRoundnessSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float r = (float)e.NewValue;
        QuickRoundnessValueText.Text = $"{r:F0} px";
        UpdateBaseLayoutField((ref LayoutGeometryParams l) => l.CapsuleCornerRadius = r, debouncePush: true);
    }

    private void IslandGapSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float gap = (float)e.NewValue;
        IslandGapValueText.Text = $"{gap:F0} px";
        UpdateBaseLayoutField((ref LayoutGeometryParams l) => l.IslandGap = gap, debouncePush: true);
    }

    private void ResetMaterialDefaults_Click(object sender, RoutedEventArgs e)
    {
        RoundlyConfigSnapshot cur = AppStateService.Current.GetConfig();
        MaterialId curMatId = PresetCodec.GetMaterialId(cur.ActivePresetIndex);
        uint defaultVar = curMatId == MaterialId.LiquidGlass ? 35u : PresetCodec.VariantDefault;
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

    private void QuickOpacitySlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float opacity = (float)e.NewValue;
        QuickOpacityValueText.Text = $"{opacity:P0}";
        UpdateBaseMaterialField((ref GlassMaterialParams m) => m.TintOpacity = opacity, markCustomVariant: true, debouncePush: true);
    }

    private void QuickBlurSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float blur = (float)e.NewValue;
        QuickBlurValueText.Text = $"{blur:F1}";
        UpdateBaseMaterialField((ref GlassMaterialParams m) => m.Blur = blur, markCustomVariant: true, debouncePush: true);
    }

    private void QuickSpecularSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float spec = (float)e.NewValue;
        QuickSpecularValueText.Text = $"{spec:F2}";
        UpdateBaseMaterialField((ref GlassMaterialParams m) => m.SpecularIntensity = spec, markCustomVariant: true, debouncePush: true);
    }

    private void RefractionSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float v = (float)e.NewValue;
        RefractionValueText.Text = $"{v:F2}";
        UpdateBaseMaterialField((ref GlassMaterialParams m) => m.Refraction = v, markCustomVariant: true, debouncePush: true);
    }

    private void EdgeWidthSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float v = (float)e.NewValue;
        EdgeWidthValueText.Text = $"{v:F1} px";
        UpdateBaseMaterialField((ref GlassMaterialParams m) => m.EdgeWidth = v, markCustomVariant: true, debouncePush: true);
    }

    private void DispersionSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float v = (float)e.NewValue;
        DispersionValueText.Text = $"{v:F2}";
        UpdateBaseMaterialField((ref GlassMaterialParams m) => m.Dispersion = v, markCustomVariant: true, debouncePush: true);
    }

    private void SmoothKSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float v = (float)e.NewValue;
        SmoothKValueText.Text = $"{v:F1}";
        UpdateBaseMaterialField((ref GlassMaterialParams m) => m.SmoothK = v, markCustomVariant: true, debouncePush: true);
    }

    private void SaturationSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float v = (float)e.NewValue;
        SaturationValueText.Text = $"{v:F2}";
        UpdateBaseMaterialField((ref GlassMaterialParams m) => m.Saturation = v, markCustomVariant: true, debouncePush: true);
    }

    private void RimDarkeningSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float v = (float)e.NewValue;
        RimDarkeningValueText.Text = $"{v:P0}";
        UpdateBaseMaterialField((ref GlassMaterialParams m) => m.RimDarkening = v, markCustomVariant: true, debouncePush: true);
    }

    private void SpecularSharpnessSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float v = (float)e.NewValue;
        SpecularSharpnessValueText.Text = $"{v:F0}";
        UpdateBaseMaterialField((ref GlassMaterialParams m) => m.SpecularSharpness = v, markCustomVariant: true, debouncePush: true);
    }

    private void FresnelSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float v = (float)e.NewValue;
        FresnelValueText.Text = $"{v:F2}";
        UpdateBaseMaterialField((ref GlassMaterialParams m) => m.Fresnel = v, markCustomVariant: true, debouncePush: true);
    }

    private void ApplyLightPadPointerPosition(Point pt)
    {
        double halfDotW = LightDirectionHandle.Width * 0.5;
        double halfDotH = LightDirectionHandle.Height * 0.5;
        double usableW = Math.Max(1.0, LightDirectionPadCanvas.Width - LightDirectionHandle.Width);
        double usableH = Math.Max(1.0, LightDirectionPadCanvas.Height - LightDirectionHandle.Height);

        double u = Math.Clamp((pt.X - halfDotW) / usableW, 0.0, 1.0);
        double v = Math.Clamp((pt.Y - halfDotH) / usableH, 0.0, 1.0);
        var (dx, dy) = LightDirectionPadMath.FromNormalized(u, v, snapToStep: false);

        bool prev = _suppressUiEvents;
        _suppressUiEvents = true;
        try
        {
            PositionLightPadHandle(dx, dy);
            UpdateLightDirReadout(dx, dy);
        }
        finally
        {
            _suppressUiEvents = prev;
        }

        UpdateBaseMaterialField((ref GlassMaterialParams m) =>
        {
            m.LightDirX = dx;
            m.LightDirY = dy;
        }, markCustomVariant: true, debouncePush: true);
    }

    private void LightDirectionPad_PointerPressed(object sender, PointerRoutedEventArgs e)
    {
        _isDraggingLightPad = true;
        LightDirectionPadCanvas.CapturePointer(e.Pointer);
        ApplyLightPadPointerPosition(e.GetCurrentPoint(LightDirectionPadCanvas).Position);
    }

    private void LightDirectionPad_PointerMoved(object sender, PointerRoutedEventArgs e)
    {
        if (!_isDraggingLightPad) return;
        ApplyLightPadPointerPosition(e.GetCurrentPoint(LightDirectionPadCanvas).Position);
    }

    private void LightDirectionPad_PointerReleased(object sender, PointerRoutedEventArgs e)
    {
        if (!_isDraggingLightPad) return;
        _isDraggingLightPad = false;
        LightDirectionPadCanvas.ReleasePointerCapture(e.Pointer);
    }

    private void LightDirectionPad_PointerCaptureLost(object sender, PointerRoutedEventArgs e)
    {
        _isDraggingLightPad = false;
    }

    private void LightDirResetBtn_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float dx = LightDirectionPadMath.DefaultDirX;
        float dy = LightDirectionPadMath.DefaultDirY;
        PositionLightPadHandle(dx, dy);
        UpdateLightDirReadout(dx, dy);
        UpdateBaseMaterialField((ref GlassMaterialParams m) =>
        {
            m.LightDirX = dx;
            m.LightDirY = dy;
        }, markCustomVariant: true, debouncePush: false);
    }

    private void OuterMarginEdgeSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float v = (float)e.NewValue;
        OuterMarginEdgeValueText.Text = $"{v:F0} px";
        UpdateBaseLayoutField((ref LayoutGeometryParams l) => l.OuterMarginEdge = v, debouncePush: true);
    }

    private void OuterMarginEndsSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float v = (float)e.NewValue;
        OuterMarginEndsValueText.Text = $"{v:F0} px";
        UpdateBaseLayoutField((ref LayoutGeometryParams l) => l.OuterMarginEnds = v, debouncePush: true);
    }

    private void SquircleExpSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float sq = (float)e.NewValue;
        SquircleExpValueText.Text = $"{sq:F1}";
        UpdateBaseLayoutField((ref LayoutGeometryParams l) =>
        {
            l.SquircleExp = sq;
            l.StartButton.SquircleExp = sq;
            l.AppButtons.SquircleExp = sq;
            l.TrayArea.SquircleExp = sq;
            l.NotificationArea.SquircleExp = sq;
        }, debouncePush: true);
    }

    private void AdvLayoutToggle_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        bool islands = ClickThroughIslandsSwitch.IsOn;
        bool icons = ClickThroughIconsSwitch.IsOn;
        bool fitts = FittsEdgeExtendSwitch.IsOn;
        UpdateBaseLayoutField((ref LayoutGeometryParams l) =>
        {
            l.ClickThroughBetweenIslands = islands ? 1u : 0u;
            l.ClickThroughBetweenIcons = icons ? 1u : 0u;
            l.FittsEdgeExtend = fitts ? 1u : 0u;
        }, debouncePush: false);
    }

    private void ElementShapeCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not ComboBox combo || combo.Tag is not string slot) return;
        uint shape = GetSelectedComboTag(combo);
        UpdateBaseLayoutField((ref LayoutGeometryParams l) =>
        {
            switch (slot)
            {
                case "start": l.StartButton.Shape = shape; break;
                case "apps":  l.AppButtons.Shape = shape; break;
                case "tray":  l.TrayArea.Shape = shape; break;
                case "notif": l.NotificationArea.Shape = shape; break;
            }
        }, debouncePush: false);
    }

    private void ElementRadiusSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not Slider slider || slider.Tag is not string slot) return;
        float r = (float)e.NewValue;
        switch (slot)
        {
            case "start": StartRadiusValueText.Text = $"{r:F0} px"; break;
            case "apps":  AppRadiusValueText.Text = $"{r:F0} px"; break;
            case "tray":  TrayRadiusValueText.Text = $"{r:F0} px"; break;
            case "notif": NotifRadiusValueText.Text = $"{r:F0} px"; break;
        }
        UpdateBaseLayoutField((ref LayoutGeometryParams l) =>
        {
            switch (slot)
            {
                case "start": l.StartButton.CornerRadius = r; break;
                case "apps":  l.AppButtons.CornerRadius = r; break;
                case "tray":  l.TrayArea.CornerRadius = r; break;
                case "notif": l.NotificationArea.CornerRadius = r; break;
            }
        }, debouncePush: true);
    }

    private void RenderTierCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || RenderTierCombo.SelectedIndex < 0) return;
        uint tierTag = GetSelectedComboTag(RenderTierCombo, (uint)RenderTier.Auto);
        if (tierTag >= (uint)RenderTier.T3_LiveExact)
        {
            tierTag = (uint)RenderTier.Auto;
        }

        UpdateBaseMaterialField((ref GlassMaterialParams m) => m.PreferredTier = tierTag, markCustomVariant: false, debouncePush: false);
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
        EnsureMaterialThumbnailsUpdated(in cfg, in ap);

        if (_previewBridge is { IsBound: true })
        {
            float invScale = scale > 0.01 ? (float)(1.0 / scale) : 1.0f;
            _previewBridge.SetDpi(dpi);
            _previewBridge.Resize(w, h);
            _previewBridge.SetScale(invScale, invScale);
            _previewBridge.SetEdge((uint)_previewEdge);
            _previewBridge.SetAppearance(in ap);
            StartBackdropReloadProbe();
            _previewBridge.RenderFrame(out float gpuMs);
            UpdatePreviewModeBadge(gpuMs);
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
        if (!_cursorHintDismissed)
        {
            _cursorHintDismissed = true;
            PreviewCursorHintPill.Visibility = Visibility.Collapsed;
        }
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
            bridge.RenderFrame(out float gpuMs);
            UpdatePreviewModeBadge(gpuMs);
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
            bridge.RenderFrame(out float gpuMs);
            UpdatePreviewModeBadge(gpuMs);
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
            AppStateService.Current.SaveStateChanged -= OnSaveStateChanged;
            ActualThemeChanged -= AppearancePage_ActualThemeChanged;
            _eventsAttached = false;
        }
        _thumbnailDecodeCts?.Cancel();
        _thumbnailDecodeCts?.Dispose();
        _thumbnailDecodeCts = null;
        _thumbnailGate.Clear();
        _cachedWallpaperCrop = null;
        _thumbnailCacheKey = null;
        TeardownPreview();
    }
}

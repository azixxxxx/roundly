using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Globalization;
using System.Runtime.CompilerServices;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Navigation;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;
using Roundly.Settings.Services;
using Windows.Foundation;
using Windows.UI;

namespace Roundly.Settings.Pages;

public sealed class PresetCardViewModel : INotifyPropertyChanged
{
    private static readonly SolidColorBrush s_activeBorderBrush = new(Color.FromArgb(255, 76, 194, 255));
    private static readonly SolidColorBrush s_idleBorderBrush = new(Color.FromArgb(96, 148, 163, 184));

    private bool _isActive;

    public uint Index { get; }
    public string Name { get; }
    public string Subtitle { get; }
    public Brush PreviewBackdropBrush { get; }
    public Brush PreviewGlassBrush { get; }
    public CornerRadius PreviewBarCornerRadius { get; }

    public PresetCardViewModel(PresetDescriptor desc)
    {
        Index = desc.Index;
        Name = desc.Name;
        Subtitle = desc.Subtitle;

        Color c1 = ParseHexColor(desc.AccentHex);
        Color c2 = ParseHexColor(desc.SecondaryHex);
        PreviewBackdropBrush = new LinearGradientBrush
        {
            StartPoint = new Point(0, 0),
            EndPoint = new Point(1, 1),
            GradientStops =
            {
                new GradientStop { Color = c1, Offset = 0.0 },
                new GradientStop { Color = c2, Offset = 1.0 }
            }
        };

        PreviewGlassBrush = new SolidColorBrush(ParseHexColor(desc.GlassTintHex));
        PreviewBarCornerRadius = desc.Index switch
        {
            5 => new CornerRadius(3),
            2 or 4 => new CornerRadius(9),
            _ => new CornerRadius(7)
        };
    }

    public bool IsActive
    {
        get => _isActive;
        set
        {
            if (_isActive != value)
            {
                _isActive = value;
                OnPropertyChanged();
                OnPropertyChanged(nameof(ActiveBadgeVisibility));
                OnPropertyChanged(nameof(ActionButtonText));
                OnPropertyChanged(nameof(CardBorderBrush));
                OnPropertyChanged(nameof(CardBorderThickness));
            }
        }
    }

    public Visibility ActiveBadgeVisibility => _isActive ? Visibility.Visible : Visibility.Collapsed;
    public string ActionButtonText => StringsService.Get(_isActive ? "Presets_BtnApplied" : "Presets_BtnApply");
    public Brush CardBorderBrush => _isActive ? s_activeBorderBrush : s_idleBorderBrush;
    public Thickness CardBorderThickness => _isActive ? new Thickness(2) : new Thickness(1);

    public event PropertyChangedEventHandler? PropertyChanged;

    private void OnPropertyChanged([CallerMemberName] string? propertyName = null)
        => PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(propertyName));

    private static Color ParseHexColor(string hex)
    {
        string clean = hex.TrimStart('#');
        if (clean.Length == 6)
        {
            return Color.FromArgb(
                255,
                Convert.ToByte(clean[..2], 16),
                Convert.ToByte(clean.Substring(2, 2), 16),
                Convert.ToByte(clean.Substring(4, 2), 16));
        }
        if (clean.Length == 8)
        {
            return Color.FromArgb(
                Convert.ToByte(clean[..2], 16),
                Convert.ToByte(clean.Substring(2, 2), 16),
                Convert.ToByte(clean.Substring(4, 2), 16),
                Convert.ToByte(clean.Substring(6, 2), 16));
        }
        return Color.FromArgb(96, 255, 255, 255);
    }
}

public sealed partial class AppearancePage : Page, IDisposable
{
    private static readonly SolidColorBrush s_activeOutlineBrush = new(Color.FromArgb(255, 76, 194, 255));
    private static readonly SolidColorBrush s_idleOutlineBrush = new(Color.FromArgb(96, 148, 163, 184));
    private static readonly SolidColorBrush s_transparentBrush = new(Color.FromArgb(0, 0, 0, 0));

    public ObservableCollection<PresetCardViewModel> PresetCards { get; } = new();

    private readonly List<Button> _linuxPaletteBtns = new();
    private RenderPreviewBridge? _previewBridge;
    private DispatcherQueueTimer? _gpuWarmupTimer;
    private int _gpuWarmupRemaining;
    private TaskbarEdge _previewEdge = TaskbarEdge.Bottom;
    private bool _previewEdgeUserSelected;
    private bool _previewInitAttempted;
    private bool _eventsAttached;
    private bool _suppressUiEvents = true;
    private bool _disposed;

    public AppearancePage()
    {
        InitializeComponent();

        foreach (PresetDescriptor desc in PresetCatalog.Presets)
        {
            PresetCards.Add(new PresetCardViewModel(desc));
        }

        PresetDescriptor p0 = PresetCatalog.GetPresetDescriptorOrDefault((uint)ThemeId.LiquidGlass);
        StarterTitle0.Text = p0.Name;
        StarterSub0.Text = p0.Subtitle;

        PresetDescriptor p2 = PresetCatalog.GetPresetDescriptorOrDefault((uint)ThemeId.ChromeOsPill);
        StarterTitle2.Text = p2.Name;
        StarterSub2.Text = p2.Subtitle;

        PresetDescriptor p5 = PresetCatalog.GetPresetDescriptorOrDefault((uint)ThemeId.ClearMinimal);
        StarterTitle5.Text = p5.Name;
        StarterSub5.Text = p5.Subtitle;

        BuildLinuxPaletteButtons();

        Loaded += AppearancePage_Loaded;
        Unloaded += AppearancePage_Unloaded;
    }

    private void BuildLinuxPaletteButtons()
    {
        for (int c = 0; c < 4; c++)
        {
            LinuxPalettesGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        }
        for (int r = 0; r < 3; r++)
        {
            LinuxPalettesGrid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        }

        for (int i = 0; i < PresetCatalog.LinuxPalettes.Count; i++)
        {
            LinuxPalette pal = PresetCatalog.LinuxPalettes[i];
            var row = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 8,
                HorizontalAlignment = HorizontalAlignment.Left
            };
            row.Children.Add(new Border
            {
                Width = 18,
                Height = 18,
                CornerRadius = new CornerRadius(9),
                Background = new SolidColorBrush(Color.FromArgb(255, pal.BgR, pal.BgG, pal.BgB)),
                BorderBrush = new SolidColorBrush(Color.FromArgb(255, pal.AccentR, pal.AccentG, pal.AccentB)),
                BorderThickness = new Thickness(2)
            });
            row.Children.Add(new TextBlock
            {
                Text = pal.Name,
                FontSize = 12,
                VerticalAlignment = VerticalAlignment.Center,
                TextTrimming = TextTrimming.CharacterEllipsis
            });

            var btn = new Button
            {
                Tag = i,
                HorizontalAlignment = HorizontalAlignment.Stretch,
                HorizontalContentAlignment = HorizontalAlignment.Left,
                Padding = new Thickness(10, 6, 10, 6),
                CornerRadius = new CornerRadius(8),
                BorderThickness = new Thickness(1),
                BorderBrush = s_idleOutlineBrush,
                Content = row
            };
            btn.Click += LinuxPaletteBtn_Click;
            Grid.SetRow(btn, i / 4);
            Grid.SetColumn(btn, i % 4);
            _linuxPaletteBtns.Add(btn);
            LinuxPalettesGrid.Children.Add(btn);
        }
    }

    private void AppearancePage_Loaded(object sender, RoutedEventArgs e)
    {
        if (!_eventsAttached)
        {
            AppStateService.Current.ConfigChanged += OnConfigChanged;
            AppStateService.Current.StatusChanged += OnStatusChanged;
            _eventsAttached = true;
        }

        if (!_previewEdgeUserSelected && AppStateService.Current.IsDaemonOnline)
        {
            _previewEdge = SanitizeEdge(AppStateService.Current.GetStatus().TaskbarEdge);
        }

        LoadFromState();
        TryInitializeNativePreview();
    }

    private void AppearancePage_Unloaded(object sender, RoutedEventArgs e)
    {
        if (_eventsAttached)
        {
            AppStateService.Current.ConfigChanged -= OnConfigChanged;
            AppStateService.Current.StatusChanged -= OnStatusChanged;
            _eventsAttached = false;
        }

        TeardownPreview();
    }

    protected override void OnNavigatedTo(NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        if (!_disposed && IsLoaded)
        {
            LoadFromState();
            TryInitializeNativePreview();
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
                    UpdatePreviewOverlaysAndFallback(in cfg);
                    if (_previewBridge is { IsBound: true })
                    {
                        _previewBridge.RenderFrame(out _);
                    }
                }
            }

            UpdateLiveStatusIndicators();
        });
    }

    private static TaskbarEdge SanitizeEdge(uint edge)
        => edge <= (uint)TaskbarEdge.Bottom ? (TaskbarEdge)edge : TaskbarEdge.Bottom;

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

        _previewInitAttempted = true;
        var bridge = new RenderPreviewBridge();
        bool bound = bridge.InitializeAndBind(PreviewSwapChainPanel, w, h);

        if (!bound)
        {
            bridge.Dispose();
            FallbackPreviewLayer.Visibility = Visibility.Visible;
            NativePreviewIconCanvas.Visibility = Visibility.Collapsed;
            PreviewModeBadgeText.Text = StringsService.Get("Preview_BadgeFallback");
            RoundlyConfigSnapshot fallbackCfg = AppStateService.Current.GetConfig();
            UpdatePreviewOverlaysAndFallback(in fallbackCfg);
            return;
        }

        _previewBridge = bridge;
        FallbackPreviewLayer.Visibility = Visibility.Collapsed;
        NativePreviewIconCanvas.Visibility = Visibility.Visible;

        float invScale = scale > 0.01 ? (float)(1.0 / scale) : 1.0f;
        _previewBridge.SetScale(invScale, invScale);
        _previewBridge.SetEdge((uint)_previewEdge);

        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        UpdatePreviewOverlaysAndFallback(in cfg);
        _previewBridge.UpdateConfig(in cfg);
        _previewBridge.RenderFrame(out _);
        _previewBridge.RenderFrame(out float gpuMs);
        UpdatePreviewModeBadge(gpuMs);
        StartGpuWarmupProbe();
    }

    private void TeardownPreview()
    {
        if (_gpuWarmupTimer is not null)
        {
            _gpuWarmupTimer.Stop();
            _gpuWarmupTimer.Tick -= GpuWarmupTimer_Tick;
            _gpuWarmupTimer = null;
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
        if (_disposed || _previewBridge is not { IsBound: true } || _gpuWarmupRemaining <= 0)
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

    private void UpdatePreviewModeBadge(float gpuMs)
    {
        if (_previewBridge is { IsBound: true })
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
        DecodedPresetCode decoded = PresetCodec.DecodePresetCode(cfg.ActivePresetIndex);
        uint themeId = decoded.ThemeId;
        GlassMaterialParams m = cfg.BaseMaterial;
        LayoutGeometryParams l = cfg.BaseLayout;

        _suppressUiEvents = true;
        try
        {
            EnableEffectsSwitch.IsOn = cfg.Enabled != 0;

            foreach (PresetCardViewModel card in PresetCards)
            {
                card.IsActive = card.Index == themeId;
            }
            UpdateStarterSelection(themeId);
            UpdatePreviewEdgeButtons();

            // Liquid Glass Frost control (ThemeId == 0)
            bool isLiquidTheme = themeId == (uint)ThemeId.LiquidGlass;
            LiquidFrostCard.Visibility = isLiquidTheme ? Visibility.Visible : Visibility.Collapsed;
            if (isLiquidTheme)
            {
                bool isCustomVariant = decoded.Variant > PresetCodec.LiquidFrostMax;
                int level = isCustomVariant
                    ? EstimateLiquidFrostPercent(m.Blur)
                    : (int)decoded.Variant;
                LiquidFrostSlider.Value = level;
                LiquidFrostValueText.Text = $"{level}%";
                LiquidFrostCustomBadge.Visibility = isCustomVariant ? Visibility.Visible : Visibility.Collapsed;
                SetButtonOutline(FrostChip0Btn, !isCustomVariant && level == 0);
                SetButtonOutline(FrostChip50Btn, !isCustomVariant && level == 50);
                SetButtonOutline(FrostChip100Btn, !isCustomVariant && level == 100);
            }

            // Linux Palette swatches (ThemeId == 3 or 4)
            bool isLinuxTheme = themeId == (uint)ThemeId.LinuxIslands || themeId == (uint)ThemeId.LinuxCircles;
            LinuxPalettesCard.Visibility = isLinuxTheme ? Visibility.Visible : Visibility.Collapsed;
            if (isLinuxTheme)
            {
                int activePal = FindActiveLinuxPaletteIndex(decoded.Variant, in m);
                for (int i = 0; i < _linuxPaletteBtns.Count; i++)
                {
                    bool active = i == activePal && decoded.Variant != PresetCodec.VariantCustom;
                    _linuxPaletteBtns[i].BorderBrush = active ? s_activeOutlineBrush : s_idleOutlineBrush;
                    _linuxPaletteBtns[i].BorderThickness = active ? new Thickness(2) : new Thickness(1);
                }
            }

            // Universal Compact Dock controls
            SetButtonOutline(CompactAutoBtn, decoded.CompactPref == CompactDockPref.ThemeDefault);
            SetButtonOutline(CompactOnBtn, decoded.CompactPref == CompactDockPref.ExplicitOn);
            SetButtonOutline(CompactOffBtn, decoded.CompactPref == CompactDockPref.ExplicitOff);
            bool effectiveCompact = PresetCodec.ResolveCompactDockEnabled(cfg.ActivePresetIndex);
            bool defaultCompact = PresetCodec.DefaultCompactForTheme(themeId);
            string stateLabel = StringsService.Get(effectiveCompact ? "Compact_StateOn" : "Compact_StateOff");
            string defLabel = StringsService.Get(defaultCompact ? "Compact_StateOn" : "Compact_StateOff");
            CompactDockStatusText.Text = StringsService.Format("Appearance_CompactStatusFormat", stateLabel, defLabel);

            float clampedGap = Math.Clamp(l.IslandGap, 0f, 32f);
            CompactGapSlider.Value = clampedGap;
            CompactGapValueText.Text = $"{clampedGap:F0} px";

            // Shape & Size quick controls
            UpdateShapeButtons((LayoutMode)l.Mode);
            UpdateSizeQuickButtons((TaskbarSizeMode)l.SizeMode);
            bool isCustomSize = l.SizeMode == (uint)TaskbarSizeMode.Custom;
            QuickCustomThicknessPanel.Visibility = isCustomSize ? Visibility.Visible : Visibility.Collapsed;
            float clampedThickness = Math.Clamp(l.CustomThicknessPx, 32f, 76f);
            QuickCustomThicknessSlider.Value = clampedThickness;
            QuickCustomThicknessValueText.Text = $"{clampedThickness:F0} px";

            // Material pills, Swatches & 4 Basic Optics sliders
            UpdateFinishPills((MaterialKind)m.Material);
            UpdateSwatchSelection(m.TintR, m.TintG, m.TintB);

            QuickOpacitySlider.Value = Math.Clamp(m.TintOpacity, 0f, 1f);
            QuickBlurSlider.Value = Math.Clamp(m.Blur, 0f, 32f);
            QuickRoundnessSlider.Value = Math.Clamp(l.CapsuleCornerRadius, 0f, 24f);
            QuickSpecularSlider.Value = Math.Clamp(m.SpecularIntensity, 0f, 1f);

            QuickOpacityValueText.Text = $"{m.TintOpacity:P0}";
            QuickBlurValueText.Text = $"{m.Blur:F1}";
            QuickRoundnessValueText.Text = $"{l.CapsuleCornerRadius:F0} px";
            QuickSpecularValueText.Text = $"{m.SpecularIntensity:F2}";

            // Advanced Optics
            SelectComboByTag(MaterialKindCombo, NormalizeUiMaterialValue(m.Material));
            TintRSlider.Value = Math.Clamp(m.TintR, 0f, 1f);
            TintGSlider.Value = Math.Clamp(m.TintG, 0f, 1f);
            TintBSlider.Value = Math.Clamp(m.TintB, 0f, 1f);
            UpdateTintPreviewBox(m.TintR, m.TintG, m.TintB);

            RefractionSlider.Value = Math.Clamp(m.Refraction, 0f, 40f);
            EdgeWidthSlider.Value = Math.Clamp(m.EdgeWidth, 0f, 32f);
            DispersionSlider.Value = Math.Clamp(m.Dispersion, 0f, 8f);
            SaturationSlider.Value = Math.Clamp(m.Saturation, 0.5f, 2.0f);
            SmoothKSlider.Value = Math.Clamp(m.SmoothK, 0f, 20f);
            RimDarkeningSlider.Value = Math.Clamp(m.RimDarkening, 0f, 1f);
            SpecularSharpnessSlider.Value = Math.Clamp(m.SpecularSharpness, 1f, 64f);
            FresnelSlider.Value = Math.Clamp(m.Fresnel, 0f, 2f);
            LightDirXSlider.Value = Math.Clamp(m.LightDirX, -1f, 1f);
            LightDirYSlider.Value = Math.Clamp(m.LightDirY, -1f, 1f);

            RefractionValueText.Text = $"{m.Refraction:F1}";
            EdgeWidthValueText.Text = $"{m.EdgeWidth:F1} px";
            DispersionValueText.Text = $"{m.Dispersion:F2}";
            SaturationValueText.Text = $"{m.Saturation:F2}";
            SmoothKValueText.Text = $"{m.SmoothK:F1}";
            RimDarkeningValueText.Text = $"{m.RimDarkening:P0}";
            SpecularSharpnessValueText.Text = $"{m.SpecularSharpness:F0}";
            FresnelValueText.Text = $"{m.Fresnel:F2}";
            LightDirXValueText.Text = $"{m.LightDirX:F2}";
            LightDirYValueText.Text = $"{m.LightDirY:F2}";

            // Advanced Geometry
            SelectComboByTag(SizeModeCombo, l.SizeMode);
            CustomThicknessSlider.Value = clampedThickness;
            CustomThicknessSlider.IsEnabled = isCustomSize;
            OuterMarginEdgeSlider.Value = Math.Clamp(l.OuterMarginEdge, 0f, 24f);
            OuterMarginEndsSlider.Value = Math.Clamp(l.OuterMarginEnds, 0f, 64f);
            IslandGapSlider.Value = clampedGap;
            SquircleExpSlider.Value = Math.Clamp(l.SquircleExp, 2.0f, 8.0f);

            CustomThicknessValueText.Text = $"{clampedThickness:F0} px";
            OuterMarginEdgeValueText.Text = $"{l.OuterMarginEdge:F0} px";
            OuterMarginEndsValueText.Text = $"{l.OuterMarginEnds:F0} px";
            IslandGapValueText.Text = $"{l.IslandGap:F0} px";
            SquircleExpValueText.Text = $"{l.SquircleExp:F1}";

            ClickThroughIslandsSwitch.IsOn = l.ClickThroughBetweenIslands != 0;
            ClickThroughIconsSwitch.IsOn = l.ClickThroughBetweenIcons != 0;
            FittsEdgeExtendSwitch.IsOn = l.FittsEdgeExtend != 0;

            SelectComboByTag(StartShapeCombo, l.StartButton.Shape);
            StartRadiusSlider.Value = Math.Clamp(l.StartButton.CornerRadius, 0f, 28f);
            StartRadiusValueText.Text = $"{l.StartButton.CornerRadius:F0} px";

            SelectComboByTag(AppShapeCombo, l.AppButtons.Shape);
            AppRadiusSlider.Value = Math.Clamp(l.AppButtons.CornerRadius, 0f, 28f);
            AppRadiusValueText.Text = $"{l.AppButtons.CornerRadius:F0} px";

            SelectComboByTag(TrayShapeCombo, l.TrayArea.Shape);
            TrayRadiusSlider.Value = Math.Clamp(l.TrayArea.CornerRadius, 0f, 28f);
            TrayRadiusValueText.Text = $"{l.TrayArea.CornerRadius:F0} px";

            SelectComboByTag(NotifShapeCombo, l.NotificationArea.Shape);
            NotifRadiusSlider.Value = Math.Clamp(l.NotificationArea.CornerRadius, 0f, 28f);
            NotifRadiusValueText.Text = $"{l.NotificationArea.CornerRadius:F0} px";

            // Render Engine
            uint uiTier = m.PreferredTier >= (uint)RenderTier.T3_LiveExact ? (uint)RenderTier.Auto : m.PreferredTier;
            SelectComboByTag(RenderTierCombo, uiTier);

            UpdateLiveStatusIndicators();
            UpdatePreviewOverlaysAndFallback(in cfg);
        }
        finally
        {
            _suppressUiEvents = false;
        }

        if (_previewBridge is { IsBound: true })
        {
            _previewBridge.SetEdge((uint)_previewEdge);
            _previewBridge.UpdateConfig(in cfg);
            _previewBridge.RenderFrame(out float gpuMs);
            UpdatePreviewModeBadge(gpuMs);
        }
    }

    private void UpdateLiveStatusIndicators()
    {
        bool online = AppStateService.Current.IsDaemonOnline;
        RoundlyStatusSnapshot st = AppStateService.Current.GetStatus();

        bool isNonT2 = !online || st.ActiveRenderTier != (uint)RenderTier.T2_BakedExact;
        Visibility t2BadgeVis = isNonT2 ? Visibility.Visible : Visibility.Collapsed;
        RefractionT2Badge.Visibility = t2BadgeVis;
        EdgeWidthT2Badge.Visibility = t2BadgeVis;
        DispersionT2Badge.Visibility = t2BadgeVis;
        SmoothKT2Badge.Visibility = t2BadgeVis;
        T2OnlyOpticsNotice.Visibility = (online && st.ActiveRenderTier != (uint)RenderTier.T2_BakedExact)
            ? Visibility.Visible
            : Visibility.Collapsed;

        if (!online)
        {
            ActiveTierReadoutText.Text = StringsService.Get("System_DaemonOffline");
            ActiveTierReasonText.Text = StringsService.Get("Appearance_EngineOfflineHint");
        }
        else
        {
            ActiveTierReadoutText.Text = PresetCatalog.GetRenderTierDisplayName((RenderTier)st.ActiveRenderTier);
            ActiveTierReasonText.Text = st.LiveWallpaperDetected != 0
                ? StringsService.Get("Appearance_EngineLiveWallpaperHint")
                : StringsService.Format("Appearance_EngineGpuTimingFormat", st.LastRenderGpuMs);
        }
    }

    private void UpdatePreviewEdgeButtons()
    {
        SetButtonOutline(EdgeLeftBtn, _previewEdge == TaskbarEdge.Left);
        SetButtonOutline(EdgeTopBtn, _previewEdge == TaskbarEdge.Top);
        SetButtonOutline(EdgeRightBtn, _previewEdge == TaskbarEdge.Right);
        SetButtonOutline(EdgeBottomBtn, _previewEdge == TaskbarEdge.Bottom);
    }

    private readonly record struct PreviewRectDip(double X, double Y, double W, double H, double CornerRadius);

    private static readonly Color[] s_previewAppColors =
    [
        Color.FromArgb(236, 92, 168, 255),
        Color.FromArgb(236, 125, 211, 252),
        Color.FromArgb(236, 167, 139, 250),
        Color.FromArgb(236, 52, 211, 153),
        Color.FromArgb(236, 251, 191, 36)
    ];

    private static readonly SolidColorBrush s_miniGlyphBrush = new(Color.FromArgb(228, 232, 241, 252));
    private static readonly SolidColorBrush s_miniTrayDimBrush = new(Color.FromArgb(165, 214, 228, 245));

    private PreviewRectDip _fallbackBarBounds = new(18, 148, 744, 53, 12);

    private void UpdatePreviewOverlaysAndFallback(in RoundlyConfigSnapshot cfg)
    {
        GlassMaterialParams m = cfg.BaseMaterial;
        LayoutGeometryParams l = cfg.BaseLayout;
        bool isVertical = _previewEdge is TaskbarEdge.Left or TaskbarEdge.Right;
        bool isDocked = l.Mode == (uint)LayoutMode.Docked;
        bool isCompact = PresetCodec.ResolveCompactDockEnabled(cfg.ActivePresetIndex);

        double wDip = PreviewHostGrid.ActualWidth;
        double hDip = PreviewHostGrid.ActualHeight;
        if (wDip < 32 || hDip < 32)
        {
            return;
        }

        double scale = XamlRoot?.RasterizationScale ?? 1.0;
        float W = (float)Math.Max(64, Math.Round(wDip * scale));
        float H = (float)Math.Max(48, Math.Round(hDip * scale));
        float invScale = scale > 0.01 ? (float)(1.0 / scale) : 1.0f;

        // Keep cursor hint pill out of the taskbar strip for every edge
        (PreviewCursorHintPill.HorizontalAlignment, PreviewCursorHintPill.VerticalAlignment) = _previewEdge switch
        {
            TaskbarEdge.Top => (HorizontalAlignment.Left, VerticalAlignment.Bottom),
            TaskbarEdge.Left => (HorizontalAlignment.Right, VerticalAlignment.Top),
            _ => (HorizontalAlignment.Left, VerticalAlignment.Top)
        };

        // Mirror GlassRenderer::BuildPreviewShapes exactly so overlays align dead-center across all 4 edges & DPIs
        var mode = (LayoutMode)l.Mode;
        float mainLen = isVertical ? H : W;
        float crossLen = isVertical ? W : H;

        float sizeFactor = (TaskbarSizeMode)l.SizeMode switch
        {
            TaskbarSizeMode.Compact => 0.84f,
            TaskbarSizeMode.Spacious => 1.16f,
            TaskbarSizeMode.Custom => Math.Clamp(l.CustomThicknessPx / 48.0f, 0.72f, 1.38f),
            _ => 1.0f
        };

        float baseThick = isVertical
            ? Math.Clamp(Math.Min(W, H) * 0.165f, 28.0f, 52.0f)
            : Math.Clamp(H * 0.25f, 40.0f, 112.0f);
        float barThick = Math.Clamp(baseThick * sizeFactor, isVertical ? 26.0f : 30.0f, Math.Min(crossLen * 0.45f, 132.0f));
        float uiScale = isVertical
            ? Math.Clamp(barThick / 48.0f, 0.72f, 1.35f)
            : Math.Max(0.85f, barThick / 48.0f);

        float edgeInset = isDocked
            ? 0.0f
            : Math.Clamp(Math.Max(l.OuterMarginEdge, 3.0f) * uiScale * 1.4f, 6.0f, crossLen * 0.12f);

        float crossStart = _previewEdge switch
        {
            TaskbarEdge.Left => edgeInset,
            TaskbarEdge.Top => edgeInset,
            TaskbarEdge.Right => Math.Max(0.0f, W - barThick - edgeInset),
            _ => Math.Max(0.0f, H - barThick - edgeInset)
        };

        PreviewRectDip MakeRectDip(float mainStart, float mainSize, float cornerR)
        {
            float rx = isVertical ? crossStart : mainStart;
            float ry = isVertical ? mainStart : crossStart;
            float rw = isVertical ? barThick : mainSize;
            float rh = isVertical ? mainSize : barThick;
            float cr = Math.Clamp(cornerR, 0.0f, Math.Min(rw, rh) * 0.5f);
            return new PreviewRectDip(rx * invScale, ry * invScale, rw * invScale, rh * invScale, cr * invScale);
        }

        float endMargin = isVertical
            ? Math.Clamp(l.OuterMarginEnds * uiScale, 8.0f, mainLen * 0.10f)
            : Math.Clamp(l.OuterMarginEnds * uiScale, 6.0f * uiScale, mainLen * 0.14f);
        float availMain = Math.Max(40.0f, mainLen - 2.0f * endMargin);
        float gap = isVertical
            ? Math.Clamp(l.IslandGap * uiScale, 4.0f * uiScale, availMain * 0.055f)
            : Math.Clamp(l.IslandGap * uiScale, 4.0f * uiScale, availMain * 0.12f);

        var bgShapes = new List<PreviewRectDip>(12);
        var appOrbRects = new List<PreviewRectDip>(8);
        PreviewRectDip startArea;
        PreviewRectDip appsArea;
        PreviewRectDip trayArea;

        if (mode == LayoutMode.Docked)
        {
            PreviewRectDip bar = MakeRectDip(0.0f, mainLen, 0.0f);
            bgShapes.Add(bar);
            _fallbackBarBounds = bar;

            float pad = Math.Clamp(barThick * 0.15f, 4.0f, 12.0f);
            float startLen = barThick * 0.9f;
            float trayLen = isVertical ? barThick * 1.4f : barThick * 2.1f;
            startArea = MakeRectDip(pad, startLen, 0.0f);
            trayArea = MakeRectDip(mainLen - pad - trayLen, trayLen, 0.0f);
            float appsSpan = isVertical ? barThick * 2.4f : barThick * 4.4f;
            float appsOrigin = isCompact
                ? (mainLen - appsSpan) * 0.5f
                : Math.Clamp((mainLen - appsSpan) * 0.5f, pad + startLen + gap, mainLen - pad - trayLen - gap - appsSpan);
            appsArea = MakeRectDip(appsOrigin, appsSpan, 0.0f);
        }
        else if (mode == LayoutMode.ChromebookPill)
        {
            bool isStadiumCap = (l.CapsuleCornerRadius * uiScale) >= (barThick * 0.45f);
            float pillR = isStadiumCap ? (barThick * 0.5f) : Math.Clamp(l.CapsuleCornerRadius * uiScale, 0.0f, barThick * 0.5f);
            float pillStart = endMargin;
            float pillLen = availMain;
            if (isCompact)
            {
                pillLen = isVertical
                    ? Math.Min(availMain * 0.88f, Math.Max(barThick * 3.8f, mainLen * 0.66f) + gap)
                    : Math.Min(availMain, Math.Max(barThick * 7.2f, mainLen * 0.52f) + gap * 2.0f);
                pillStart = (mainLen - pillLen) * 0.5f;
            }
            PreviewRectDip bar = MakeRectDip(pillStart, pillLen, pillR);
            bgShapes.Add(bar);
            _fallbackBarBounds = bar;

            float pad = Math.Clamp(barThick * 0.14f, 4.0f, 10.0f);
            float startLen = barThick * 0.85f;
            float trayLen = isVertical ? barThick * 1.25f : barThick * 1.9f;
            startArea = MakeRectDip(pillStart + pad, startLen, pillR);
            trayArea = MakeRectDip(pillStart + pillLen - pad - trayLen, trayLen, pillR);
            float appsStart = pillStart + pad + startLen + gap * 0.5f;
            float appsSpan = Math.Max(barThick, (pillStart + pillLen - pad - trayLen - gap * 0.5f) - appsStart);
            appsArea = MakeRectDip(appsStart, appsSpan, pillR);
        }
        else if (mode == LayoutMode.Islands)
        {
            float radius = Math.Clamp(l.CapsuleCornerRadius * uiScale, 0.0f, barThick * 0.5f);
            float startLen = isVertical
                ? Math.Clamp(barThick * 0.88f, 22.0f, availMain * 0.18f)
                : Math.Clamp(barThick * 1.10f, 28.0f, availMain * 0.20f);
            float trayLen = isVertical
                ? Math.Clamp(availMain * 0.21f, barThick * 1.05f, barThick * 1.65f)
                : Math.Clamp(availMain * 0.18f, barThick * 1.75f, barThick * 3.60f);
            float maxApps = Math.Max(24.0f, availMain - startLen - trayLen - 2.0f * gap);
            float appsLen = isVertical
                ? Math.Min(maxApps * 0.82f, isCompact ? (barThick * 2.25f) : (availMain * 0.44f))
                : Math.Min(maxApps, isCompact ? (barThick * 4.6f) : (availMain * 0.48f));

            float s0;
            float s1;
            float s2;
            if (isCompact)
            {
                float totalCluster = startLen + gap + appsLen + gap + trayLen;
                s0 = (mainLen - totalCluster) * 0.5f;
                s1 = s0 + startLen + gap;
                s2 = s1 + appsLen + gap;
            }
            else
            {
                s0 = endMargin;
                s2 = mainLen - endMargin - trayLen;
                float minCenter = s0 + startLen + gap;
                float maxCenter = Math.Max(minCenter, s2 - gap - appsLen);
                s1 = Math.Clamp((mainLen - appsLen) * 0.5f, minCenter, maxCenter);
            }

            startArea = MakeRectDip(s0, startLen, radius);
            appsArea = MakeRectDip(s1, appsLen, radius);
            trayArea = MakeRectDip(s2, trayLen, radius);
            bgShapes.Add(startArea);
            bgShapes.Add(appsArea);
            bgShapes.Add(trayArea);
            _fallbackBarBounds = MakeRectDip(s0, (s2 + trayLen) - s0, radius);
        }
        else // IndividualElements
        {
            uint hPx = (uint)Math.Round(H);
            bool compactVertPreview = isVertical && (hPx < 360u);
            float rawBtnSize = barThick - 4.0f * uiScale;
            float btnSize = compactVertPreview
                ? Math.Clamp(rawBtnSize, 16.0f, (availMain * 0.84f) / 6.2f)
                : Math.Max(16.0f, rawBtnSize);
            float btnCrossOff = (barThick - btnSize) * 0.5f;
            float btnGap = compactVertPreview
                ? Math.Clamp(l.AppButtons.Margin * 2.0f * uiScale, 3.5f * uiScale, 6.0f * uiScale)
                : Math.Max(l.AppButtons.Margin * 2.0f * uiScale, 5.0f * uiScale);
            float grpGap = compactVertPreview
                ? Math.Clamp(Math.Max(gap, btnGap), btnGap, 8.5f * uiScale)
                : Math.Max(gap, btnGap);
            float trayLen = isVertical
                ? Math.Clamp(availMain * 0.21f, btnSize * 1.35f, btnSize * 1.75f)
                : Math.Clamp(availMain * 0.18f, btnSize * 1.85f, btnSize * 3.60f);

            PreviewRectDip MakeBtnDip(float mainStart, float cornerR)
            {
                float rx = isVertical ? (crossStart + btnCrossOff) : mainStart;
                float ry = isVertical ? mainStart : (crossStart + btnCrossOff);
                float cr = Math.Clamp(cornerR, 0.0f, btnSize * 0.5f);
                return new PreviewRectDip(rx * invScale, ry * invScale, btnSize * invScale, btnSize * invScale, cr * invScale);
            }

            float ResolveElemRadiusPx(in ElementStyleParams st, float w, float h) => (ElementShapeKind)st.Shape switch
            {
                ElementShapeKind.Circle => Math.Min(w, h) * 0.5f,
                ElementShapeKind.Square => 0.0f,
                ElementShapeKind.Capsule => Math.Min(w, h) * 0.5f,
                ElementShapeKind.Squircle => Math.Clamp(st.CornerRadius * uiScale, 0.0f, Math.Min(w, h) * 0.5f),
                _ => Math.Clamp(l.CapsuleCornerRadius * uiScale, 0.0f, Math.Min(w, h) * 0.5f)
            };

            float maxAppsSpan = Math.Max(btnSize, availMain - btnSize - trayLen - 2.0f * grpGap);
            int desiredMax = isVertical ? 3 : (isCompact ? 5 : 9);
            int nApps = Math.Clamp((int)((maxAppsSpan + btnGap) / (btnSize + btnGap)), 1, desiredMax);
            float appsSpan = nApps * btnSize + (nApps - 1) * btnGap;

            float startPos = endMargin;
            float appsStart;
            float trayPos = mainLen - endMargin - trayLen;
            if (isCompact)
            {
                float clusterLen = btnSize + grpGap + appsSpan + grpGap + trayLen;
                startPos = (mainLen - clusterLen) * 0.5f;
                appsStart = startPos + btnSize + grpGap;
                trayPos = appsStart + appsSpan + grpGap;
            }
            else
            {
                float minApps = startPos + btnSize + grpGap;
                float maxApps = Math.Max(minApps, trayPos - grpGap - appsSpan);
                appsStart = Math.Clamp((mainLen - appsSpan) * 0.5f, minApps, maxApps);
            }

            startArea = MakeBtnDip(startPos, ResolveElemRadiusPx(in l.StartButton, btnSize, btnSize));
            bgShapes.Add(startArea);

            float appR = ResolveElemRadiusPx(in l.AppButtons, btnSize, btnSize);
            for (int i = 0; i < nApps; i++)
            {
                PreviewRectDip orb = MakeBtnDip(appsStart + i * (btnSize + btnGap), appR);
                appOrbRects.Add(orb);
                bgShapes.Add(orb);
            }

            float trayR = isVertical
                ? ResolveElemRadiusPx(in l.TrayArea, barThick, trayLen)
                : ResolveElemRadiusPx(in l.TrayArea, trayLen, barThick);
            trayArea = MakeRectDip(trayPos, trayLen, trayR);
            bgShapes.Add(trayArea);

            appsArea = MakeRectDip(appsStart, appsSpan, appR);
            _fallbackBarBounds = MakeRectDip(startPos, (trayPos + trayLen) - startPos, appR);
        }

        // Populate icons onto NativePreviewIconCanvas (or FallbackShapesCanvas when native is absent)
        bool useFallback = FallbackPreviewLayer.Visibility == Visibility.Visible;
        if (useFallback)
        {
            RenderFallbackShapesAndIcons(in m, isDocked, isVertical, bgShapes, startArea, appsArea, appOrbRects, trayArea);
        }
        else
        {
            PopulatePreviewIconsCanvas(NativePreviewIconCanvas, isVertical, mode, startArea, appsArea, appOrbRects, trayArea);
        }
    }

    private void RenderFallbackShapesAndIcons(
        in GlassMaterialParams m,
        bool isDocked,
        bool isVertical,
        IReadOnlyList<PreviewRectDip> bgShapes,
        PreviewRectDip startArea,
        PreviewRectDip appsArea,
        IReadOnlyList<PreviewRectDip> appOrbRects,
        PreviewRectDip trayArea)
    {
        FallbackShapesCanvas.Children.Clear();

        byte r = (byte)Math.Clamp((int)MathF.Round(m.TintR * 255f), 0, 255);
        byte g = (byte)Math.Clamp((int)MathF.Round(m.TintG * 255f), 0, 255);
        byte b = (byte)Math.Clamp((int)MathF.Round(m.TintB * 255f), 0, 255);
        float alphaRatio = m.Material == (uint)MaterialKind.Clear
            ? Math.Clamp(m.TintOpacity, 0.04f, 0.45f)
            : Math.Clamp(m.TintOpacity + 0.12f, 0.10f, 0.94f);
        byte a = (byte)(alphaRatio * 255f);

        var fillBrush = new SolidColorBrush(Color.FromArgb(a, r, g, b));
        byte rimTone = (byte)Math.Clamp((int)((1.0f - m.RimDarkening * 0.70f) * 255f), 50, 255);
        byte rimAlpha = m.Material == (uint)MaterialKind.Clear && m.TintOpacity <= 0.01f
            ? (byte)36
            : (byte)Math.Clamp((int)((0.24f + m.Fresnel * 0.35f) * 255f), 40, 220);
        var rimBrush = new SolidColorBrush(Color.FromArgb(rimAlpha, rimTone, rimTone, rimTone));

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

        FallbackSpecularGlow.Opacity = m.Material == (uint)MaterialKind.Clear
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

        var mode = (LayoutMode)AppStateService.Current.GetConfig().BaseLayout.Mode;
        PopulatePreviewIconsCanvas(FallbackShapesCanvas, isVertical, mode, startArea, appsArea, appOrbRects, trayArea, clearExisting: false);
    }

    private static void PopulatePreviewIconsCanvas(
        Canvas target,
        bool isVertical,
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

        // 1. Subtle miniature 2x2 Start glyph centered inside Start area
        double startDim = Math.Clamp(Math.Min(startArea.W, startArea.H) * 0.38, 9.0, 14.0);
        double cell = Math.Max(3.5, (startDim - 2.0) * 0.5);
        var startGrid = new Grid
        {
            Width = cell * 2 + 2,
            Height = cell * 2 + 2,
            ColumnSpacing = 2,
            RowSpacing = 2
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
                    Background = s_miniGlyphBrush,
                    CornerRadius = new CornerRadius(1)
                };
                Grid.SetRow(sq, r);
                Grid.SetColumn(sq, c);
                startGrid.Children.Add(sq);
            }
        }
        Canvas.SetLeft(startGrid, startArea.X + (startArea.W - startGrid.Width) * 0.5);
        Canvas.SetTop(startGrid, startArea.Y + (startArea.H - startGrid.Height) * 0.5);
        target.Children.Add(startGrid);

        // 2. App icons strictly contained inside Apps island or individual circles
        if (mode == LayoutMode.IndividualElements && appOrbRects.Count > 0)
        {
            for (int i = 0; i < appOrbRects.Count; i++)
            {
                PreviewRectDip orb = appOrbRects[i];
                double iconSz = Math.Clamp(Math.Min(orb.W, orb.H) * 0.54, 10.0, 20.0);
                double iconRadius = orb.CornerRadius >= Math.Min(orb.W, orb.H) * 0.45
                    ? iconSz * 0.5
                    : Math.Clamp(iconSz * 0.28, 2.0, 6.0);
                var tile = new Border
                {
                    Width = iconSz,
                    Height = iconSz,
                    CornerRadius = new CornerRadius(iconRadius),
                    Background = new SolidColorBrush(s_previewAppColors[i % s_previewAppColors.Length])
                };
                Canvas.SetLeft(tile, orb.X + (orb.W - iconSz) * 0.5);
                Canvas.SetTop(tile, orb.Y + (orb.H - iconSz) * 0.5);
                target.Children.Add(tile);
            }
        }
        else
        {
            int count = isVertical ? 3 : 5;
            double appsMain = isVertical ? appsArea.H : appsArea.W;
            double iconSz = isVertical
                ? Math.Clamp(thick * 0.44, 11.0, 17.0)
                : Math.Clamp(thick * 0.42, 13.0, 22.0);
            if (count * iconSz + (count - 1) * 3.0 > appsMain - 6.0)
            {
                iconSz = Math.Max(9.0, (appsMain - 6.0 - (count - 1) * 3.0) / count);
            }
            double maxGap = Math.Max(3.0, (appsMain - count * iconSz) / (count + 1));
            double iconGap = Math.Clamp(maxGap, 3.0, isVertical ? 7.0 : 12.0);
            double groupSpan = count * iconSz + (count - 1) * iconGap;
            double startMain = (isVertical ? appsArea.Y : appsArea.X) + (appsMain - groupSpan) * 0.5;
            double crossPos = (isVertical ? appsArea.X : appsArea.Y) + (thick - iconSz) * 0.5;

            for (int i = 0; i < count; i++)
            {
                double mainPos = startMain + i * (iconSz + iconGap);
                var tile = new Border
                {
                    Width = iconSz,
                    Height = iconSz,
                    CornerRadius = new CornerRadius(Math.Clamp(iconSz * 0.28, 3.0, 6.0)),
                    Background = new SolidColorBrush(s_previewAppColors[i % s_previewAppColors.Length])
                };
                Canvas.SetLeft(tile, isVertical ? crossPos : mainPos);
                Canvas.SetTop(tile, isVertical ? mainPos : crossPos);
                target.Children.Add(tile);
            }
        }

        // 3. Subtle miniature Tray dots + clock bar centered inside Tray area
        var trayGroup = new StackPanel
        {
            Orientation = isVertical ? Orientation.Vertical : Orientation.Horizontal,
            Spacing = isVertical ? 4 : 6,
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center
        };
        var dots = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            Spacing = 3,
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center
        };
        dots.Children.Add(new Border { Width = 4, Height = 4, CornerRadius = new CornerRadius(2), Background = s_miniTrayDimBrush });
        dots.Children.Add(new Border { Width = 4, Height = 4, CornerRadius = new CornerRadius(2), Background = s_miniTrayDimBrush });
        var clockBar = new Border
        {
            Width = isVertical ? Math.Clamp(trayArea.W * 0.48, 12.0, 18.0) : Math.Clamp(trayArea.W * 0.30, 14.0, 22.0),
            Height = 4,
            CornerRadius = new CornerRadius(2),
            Background = s_miniGlyphBrush,
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center
        };
        trayGroup.Children.Add(dots);
        trayGroup.Children.Add(clockBar);
        trayGroup.Measure(new Size(trayArea.W, trayArea.H));
        double tw = trayGroup.DesiredSize.Width;
        double th = trayGroup.DesiredSize.Height;
        Canvas.SetLeft(trayGroup, trayArea.X + (trayArea.W - tw) * 0.5);
        Canvas.SetTop(trayGroup, trayArea.Y + (trayArea.H - th) * 0.5);
        target.Children.Add(trayGroup);
    }

    private static int EstimateLiquidFrostPercent(float blur)
    {
        float t = Math.Clamp((blur - 0.6f) / 15.4f, 0f, 1f);
        float f = t > 0f ? MathF.Pow(t, 0.8f) : 0f;
        return Math.Clamp((int)MathF.Round(f * 100f), 0, 100);
    }

    private static int FindActiveLinuxPaletteIndex(uint variant, in GlassMaterialParams m)
    {
        if (variant < (uint)PresetCatalog.LinuxPalettes.Count)
        {
            LinuxPalette pal = PresetCatalog.LinuxPalettes[(int)variant];
            if (MathF.Abs(m.TintR - pal.BgRf) < 0.03f &&
                MathF.Abs(m.TintG - pal.BgGf) < 0.03f &&
                MathF.Abs(m.TintB - pal.BgBf) < 0.03f)
            {
                return (int)variant;
            }
        }
        for (int i = 0; i < PresetCatalog.LinuxPalettes.Count; i++)
        {
            LinuxPalette pal = PresetCatalog.LinuxPalettes[i];
            if (MathF.Abs(m.TintR - pal.BgRf) < 0.03f &&
                MathF.Abs(m.TintG - pal.BgGf) < 0.03f &&
                MathF.Abs(m.TintB - pal.BgBf) < 0.03f)
            {
                return i;
            }
        }
        return variant < (uint)PresetCatalog.LinuxPalettes.Count ? (int)variant : 0;
    }

    private static uint NormalizeUiMaterialValue(uint materialVal)
    {
        if (materialVal == (uint)MaterialKind.LiquidGlassIos27)
        {
            return (uint)MaterialKind.LiquidGlassIos26;
        }
        if (materialVal == (uint)MaterialKind.Aero7)
        {
            return (uint)MaterialKind.Acrylic;
        }
        return materialVal;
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

    private static void SetButtonOutline(Button btn, bool active)
    {
        btn.BorderBrush = active ? s_activeOutlineBrush : s_idleOutlineBrush;
        btn.BorderThickness = active ? new Thickness(2) : new Thickness(1);
    }

    private void UpdateStarterSelection(uint activeThemeId)
    {
        SetButtonOutline(StarterCard0, activeThemeId == (uint)ThemeId.LiquidGlass);
        SetButtonOutline(StarterCard2, activeThemeId == (uint)ThemeId.ChromeOsPill);
        SetButtonOutline(StarterCard5, activeThemeId == (uint)ThemeId.ClearMinimal);
    }

    private void UpdateShapeButtons(LayoutMode mode)
    {
        SetButtonOutline(ShapeDockedBtn, mode == LayoutMode.Docked);
        SetButtonOutline(ShapePillBtn, mode == LayoutMode.ChromebookPill);
        SetButtonOutline(ShapeIslandsBtn, mode == LayoutMode.Islands);
        SetButtonOutline(ShapeCirclesBtn, mode == LayoutMode.IndividualElements);
    }

    private void UpdateSizeQuickButtons(TaskbarSizeMode sizeMode)
    {
        SetButtonOutline(SizeCompactBtn, sizeMode == TaskbarSizeMode.Compact);
        SetButtonOutline(SizeStandardBtn, sizeMode == TaskbarSizeMode.Standard);
        SetButtonOutline(SizeSpaciousBtn, sizeMode == TaskbarSizeMode.Spacious);
        SetButtonOutline(SizeCustomBtn, sizeMode == TaskbarSizeMode.Custom);
    }

    private void UpdateFinishPills(MaterialKind kind)
    {
        uint norm = NormalizeUiMaterialValue((uint)kind);
        SetButtonOutline(FinishClearBtn, norm == (uint)MaterialKind.Clear);
        SetButtonOutline(FinishSolidBtn, norm == (uint)MaterialKind.Solid);
        SetButtonOutline(FinishAcrylicBtn, norm == (uint)MaterialKind.Acrylic);
        SetButtonOutline(FinishBlurBtn, norm == (uint)MaterialKind.WindowsBlur);
        SetButtonOutline(FinishMicaBtn, norm == (uint)MaterialKind.MicaEmulated);
        SetButtonOutline(FinishMicaAltBtn, norm == (uint)MaterialKind.MicaAltEmulated);
        SetButtonOutline(FinishLiquidBtn, norm == (uint)MaterialKind.LiquidGlassIos26);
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
            ring.BorderBrush = match ? s_activeOutlineBrush : s_transparentBrush;
        }
    }

    private void UpdateTintPreviewBox(float rF, float gF, float bF)
    {
        byte r = (byte)Math.Clamp((int)Math.Round(rF * 255f), 0, 255);
        byte g = (byte)Math.Clamp((int)Math.Round(gF * 255f), 0, 255);
        byte b = (byte)Math.Clamp((int)Math.Round(bF * 255f), 0, 255);
        TintSwatchBorder.Background = new SolidColorBrush(Color.FromArgb(255, r, g, b));
        string hex = $"#{r:X2}{g:X2}{b:X2}";
        if (HexColorBox.FocusState == FocusState.Unfocused &&
            !string.Equals(HexColorBox.Text, hex, StringComparison.OrdinalIgnoreCase))
        {
            HexColorBox.Text = hex;
        }
    }

    private static void MarkCustomVariantPreservingTheme(ref RoundlyConfigSnapshot cfg)
    {
        DecodedPresetCode d = PresetCodec.DecodePresetCode(cfg.ActivePresetIndex);
        if (!d.IsFutureSchema)
        {
            cfg.ActivePresetIndex = PresetCodec.EncodeSchema3(d.ThemeId, PresetCodec.VariantCustom, d.CompactPref);
        }
    }

    private void EnableEffectsSwitch_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        bool on = EnableEffectsSwitch.IsOn;
        AppStateService.Current.UpdateConfig(cfg =>
        {
            cfg.Enabled = on ? 1u : 0u;
            return cfg;
        }, debouncePush: false);
    }

    private async void PresetCardButton_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not FrameworkElement fe || fe.Tag is null) return;
        if (uint.TryParse(fe.Tag.ToString(), NumberStyles.Integer, CultureInfo.InvariantCulture, out uint idx))
        {
            await AppStateService.Current.ApplyStylePreservingBehaviorAsync(idx);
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
        UpdatePreviewOverlaysAndFallback(in cfg);
        if (_previewBridge is { IsBound: true })
        {
            _previewBridge.SetEdge((uint)_previewEdge);
            _previewBridge.UpdateConfig(in cfg);
            _previewBridge.RenderFrame(out float gpuMs);
            UpdatePreviewModeBadge(gpuMs);
        }
    }

    private void ApplyLiquidFrostLevel(byte level, bool debouncePush)
    {
        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            uint tier = cfg.BaseMaterial.PreferredTier;
            cfg.BaseMaterial = PresetCatalog.MakeLiquidGlassMaterial(level, tier);
            CompactDockPref cp = PresetCodec.GetCompactPref(cfg.ActivePresetIndex);
            cfg.ActivePresetIndex = PresetCodec.EncodeSchema3((uint)ThemeId.LiquidGlass, level, cp);
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: debouncePush);
    }

    private void LiquidFrostSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        byte level = (byte)Math.Clamp((int)Math.Round(e.NewValue), 0, 100);
        LiquidFrostValueText.Text = $"{level}%";
        ApplyLiquidFrostLevel(level, debouncePush: true);
    }

    private void FrostChip_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not FrameworkElement fe || fe.Tag is null) return;
        if (!byte.TryParse(fe.Tag.ToString(), NumberStyles.Integer, CultureInfo.InvariantCulture, out byte level)) return;
        ApplyLiquidFrostLevel(Math.Min(level, (byte)100), debouncePush: false);
    }

    private void LinuxPaletteBtn_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not Button btn || btn.Tag is not int palIdx) return;
        int safeIdx = Math.Clamp(palIdx, 0, PresetCatalog.LinuxPalettes.Count - 1);
        LinuxPalette pal = PresetCatalog.LinuxPalettes[safeIdx];

        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            DecodedPresetCode d = PresetCodec.DecodePresetCode(cfg.ActivePresetIndex);

            if (d.ThemeId == (uint)ThemeId.LinuxIslands)
            {
                cfg.BaseMaterial = PresetCatalog.MakeLinuxPaletteMaterial((uint)safeIdx, cfg.BaseMaterial.PreferredTier);
            }
            else
            {
                cfg.BaseMaterial.TintR = pal.BgRf;
                cfg.BaseMaterial.TintG = pal.BgGf;
                cfg.BaseMaterial.TintB = pal.BgBf;
                cfg.BaseMaterial.TintOpacity = pal.IsLight ? 0.68f : 0.48f;
            }
            cfg.BaseMaterial.AeroReflections &= ~1u;
            cfg.ActivePresetIndex = PresetCodec.EncodeSchema3(d.ThemeId, (uint)safeIdx, d.CompactPref);
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: false);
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

    private void CompactGapSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float gap = (float)e.NewValue;
        CompactGapValueText.Text = $"{gap:F0} px";
        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            cfg.BaseLayout.IslandGap = gap;
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: true);
    }

    private void ShapeButton_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not FrameworkElement fe || fe.Tag is null) return;
        if (!uint.TryParse(fe.Tag.ToString(), NumberStyles.Integer, CultureInfo.InvariantCulture, out uint rawMode)) return;
        var mode = (LayoutMode)rawMode;
        LayoutGeometryParams nextLayout = PresetCatalog.MakeDefaultLayout(mode);

        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            nextLayout.SizeMode = cfg.BaseLayout.SizeMode;
            nextLayout.CustomThicknessPx = cfg.BaseLayout.CustomThicknessPx;
            nextLayout.ClickThroughBetweenIslands = cfg.BaseLayout.ClickThroughBetweenIslands;
            nextLayout.ClickThroughBetweenIcons = cfg.BaseLayout.ClickThroughBetweenIcons;
            nextLayout.FittsEdgeExtend = cfg.BaseLayout.FittsEdgeExtend;
            nextLayout.StyleTrayOverflow = 0u;
            cfg.BaseLayout = nextLayout;
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: false);
    }

    private void SizeQuickButton_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not FrameworkElement fe || fe.Tag is null) return;
        if (!uint.TryParse(fe.Tag.ToString(), NumberStyles.Integer, CultureInfo.InvariantCulture, out uint rawSize)) return;
        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            cfg.BaseLayout.SizeMode = rawSize;
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: false);
    }

    private void QuickCustomThicknessSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float thickness = (float)e.NewValue;
        QuickCustomThicknessValueText.Text = $"{thickness:F0} px";
        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            cfg.BaseLayout.CustomThicknessPx = thickness;
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: true);
    }

    private void FinishPill_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not FrameworkElement fe || fe.Tag is null) return;
        if (!uint.TryParse(fe.Tag.ToString(), NumberStyles.Integer, CultureInfo.InvariantCulture, out uint rawMat)) return;
        var kind = (MaterialKind)rawMat;
        GlassMaterialParams nextMat = PresetCatalog.MakeDefaultMaterial(kind);

        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            nextMat.PreferredTier = cfg.BaseMaterial.PreferredTier;
            nextMat.AeroReflections &= ~1u;
            cfg.BaseMaterial = nextMat;
            MarkCustomVariantPreservingTheme(ref cfg);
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
            AppStateService.Current.UpdateConfig(cfg =>
            {
                GlassMaterialParams oldMat = cfg.BaseMaterial;
                LayoutGeometryParams oldLay = cfg.BaseLayout;
                cfg.BaseMaterial.TintR = r;
                cfg.BaseMaterial.TintG = g;
                cfg.BaseMaterial.TintB = b;
                if (cfg.BaseMaterial.TintOpacity < 0.08f && cfg.BaseMaterial.Material != (uint)MaterialKind.Clear)
                {
                    cfg.BaseMaterial.TintOpacity = 0.24f;
                }
                MarkCustomVariantPreservingTheme(ref cfg);
                AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
                return cfg;
            }, debouncePush: false);
        }
    }

    private void CustomColorToggle_Click(object sender, RoutedEventArgs e)
    {
        CustomTintPanel.Visibility = CustomColorToggle.IsChecked == true ? Visibility.Visible : Visibility.Collapsed;
    }

    private void HexColorBox_TextChanged(object sender, TextChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        string clean = (HexColorBox.Text ?? string.Empty).Trim().TrimStart('#');
        if (clean.Length != 6) return;
        if (byte.TryParse(clean[..2], NumberStyles.HexNumber, CultureInfo.InvariantCulture, out byte r) &&
            byte.TryParse(clean.Substring(2, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out byte g) &&
            byte.TryParse(clean.Substring(4, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out byte b))
        {
            AppStateService.Current.UpdateConfig(cfg =>
            {
                GlassMaterialParams oldMat = cfg.BaseMaterial;
                LayoutGeometryParams oldLay = cfg.BaseLayout;
                cfg.BaseMaterial.TintR = r / 255f;
                cfg.BaseMaterial.TintG = g / 255f;
                cfg.BaseMaterial.TintB = b / 255f;
                MarkCustomVariantPreservingTheme(ref cfg);
                AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
                return cfg;
            }, debouncePush: true);
        }
    }

    private void QuickSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float opacity = (float)QuickOpacitySlider.Value;
        float blur = (float)QuickBlurSlider.Value;
        float spec = (float)QuickSpecularSlider.Value;
        QuickOpacityValueText.Text = $"{opacity:P0}";
        QuickBlurValueText.Text = $"{blur:F1}";
        QuickSpecularValueText.Text = $"{spec:F2}";

        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            cfg.BaseMaterial.TintOpacity = opacity;
            cfg.BaseMaterial.Blur = blur;
            cfg.BaseMaterial.SpecularIntensity = spec;
            MarkCustomVariantPreservingTheme(ref cfg);
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: true);
    }

    private void QuickRoundnessSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float r = (float)QuickRoundnessSlider.Value;
        QuickRoundnessValueText.Text = $"{r:F0} px";
        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            cfg.BaseLayout.CapsuleCornerRadius = r;
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: true);
    }

    private void CommitAdvancedMaterial(bool debounce)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        uint matTag = GetSelectedComboTag(MaterialKindCombo, (uint)MaterialKind.LiquidGlassIos26);
        uint tierTag = GetSelectedComboTag(RenderTierCombo, (uint)RenderTier.Auto);
        if (tierTag >= (uint)RenderTier.T3_LiveExact)
        {
            tierTag = (uint)RenderTier.Auto;
        }

        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            cfg.BaseMaterial = new GlassMaterialParams
            {
                Material = matTag,
                PreferredTier = tierTag,
                Refraction = (float)RefractionSlider.Value,
                EdgeWidth = (float)EdgeWidthSlider.Value,
                Dispersion = (float)DispersionSlider.Value,
                Blur = (float)QuickBlurSlider.Value,
                Saturation = (float)SaturationSlider.Value,
                SmoothK = (float)SmoothKSlider.Value,
                TintR = (float)TintRSlider.Value,
                TintG = (float)TintGSlider.Value,
                TintB = (float)TintBSlider.Value,
                TintOpacity = (float)QuickOpacitySlider.Value,
                RimDarkening = (float)RimDarkeningSlider.Value,
                SpecularIntensity = (float)QuickSpecularSlider.Value,
                SpecularSharpness = (float)SpecularSharpnessSlider.Value,
                Fresnel = (float)FresnelSlider.Value,
                LightDirX = (float)LightDirXSlider.Value,
                LightDirY = (float)LightDirYSlider.Value,
                AeroReflections = oldMat.AeroReflections & ~1u
            };
            MarkCustomVariantPreservingTheme(ref cfg);
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: debounce);
    }

    private void MaterialKindCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || MaterialKindCombo.SelectedIndex < 0) return;
        var kind = (MaterialKind)GetSelectedComboTag(MaterialKindCombo, (uint)MaterialKind.Acrylic);
        GlassMaterialParams defaults = PresetCatalog.MakeDefaultMaterial(kind);
        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            defaults.PreferredTier = cfg.BaseMaterial.PreferredTier;
            defaults.AeroReflections &= ~1u;
            cfg.BaseMaterial = defaults;
            MarkCustomVariantPreservingTheme(ref cfg);
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: false);
    }

    private void AdvMaterialSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        CommitAdvancedMaterial(debounce: true);
    }

    private void ResetMaterialDefaults_Click(object sender, RoutedEventArgs e)
    {
        var kind = (MaterialKind)GetSelectedComboTag(MaterialKindCombo, (uint)MaterialKind.Acrylic);
        GlassMaterialParams defaults = PresetCatalog.MakeDefaultMaterial(kind);
        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            cfg.BaseMaterial = defaults;
            MarkCustomVariantPreservingTheme(ref cfg);
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: false);
    }

    private void RenderTierCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || RenderTierCombo.SelectedIndex < 0) return;
        uint tierTag = GetSelectedComboTag(RenderTierCombo, (uint)RenderTier.Auto);
        if (tierTag >= (uint)RenderTier.T3_LiveExact)
        {
            tierTag = (uint)RenderTier.Auto;
        }

        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            cfg.BaseMaterial.PreferredTier = tierTag;
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: false);
    }

    private void CommitAdvancedLayout(bool debounce)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float squircle = (float)SquircleExpSlider.Value;
        float capsuleR = (float)QuickRoundnessSlider.Value;
        uint sizeMode = GetSelectedComboTag(SizeModeCombo, (uint)TaskbarSizeMode.Standard);
        uint startShape = GetSelectedComboTag(StartShapeCombo);
        uint appShape = GetSelectedComboTag(AppShapeCombo);
        uint trayShape = GetSelectedComboTag(TrayShapeCombo);
        uint notifShape = GetSelectedComboTag(NotifShapeCombo);

        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            LayoutGeometryParams l = cfg.BaseLayout;
            l.SizeMode = sizeMode;
            l.CustomThicknessPx = (float)CustomThicknessSlider.Value;
            l.OuterMarginEdge = (float)OuterMarginEdgeSlider.Value;
            l.OuterMarginEnds = (float)OuterMarginEndsSlider.Value;
            l.IslandGap = (float)IslandGapSlider.Value;
            l.CapsuleCornerRadius = capsuleR;
            l.SquircleExp = squircle;
            l.ClickThroughBetweenIslands = ClickThroughIslandsSwitch.IsOn ? 1u : 0u;
            l.ClickThroughBetweenIcons = ClickThroughIconsSwitch.IsOn ? 1u : 0u;
            l.FittsEdgeExtend = FittsEdgeExtendSwitch.IsOn ? 1u : 0u;
            l.StyleTrayOverflow = 0u;
            l.StartButton.Shape = startShape;
            l.StartButton.CornerRadius = (float)StartRadiusSlider.Value;
            l.StartButton.SquircleExp = squircle;
            l.AppButtons.Shape = appShape;
            l.AppButtons.CornerRadius = (float)AppRadiusSlider.Value;
            l.AppButtons.SquircleExp = squircle;
            l.TrayArea.Shape = trayShape;
            l.TrayArea.CornerRadius = (float)TrayRadiusSlider.Value;
            l.TrayArea.SquircleExp = squircle;
            l.NotificationArea.Shape = notifShape;
            l.NotificationArea.CornerRadius = (float)NotifRadiusSlider.Value;
            l.NotificationArea.SquircleExp = squircle;
            cfg.BaseLayout = l;
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: debounce);
    }

    private void AdvLayoutCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        CommitAdvancedLayout(debounce: false);
    }

    private void AdvLayoutSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        CommitAdvancedLayout(debounce: true);
    }

    private void AdvLayoutToggle_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        CommitAdvancedLayout(debounce: false);
    }

    private void PreviewHostGrid_SizeChanged(object sender, SizeChangedEventArgs e)
    {
        if (_disposed || !IsLoaded) return;

        double scale = XamlRoot?.RasterizationScale ?? 1.0;
        uint w = (uint)Math.Max(64, Math.Round(e.NewSize.Width * scale));
        uint h = (uint)Math.Max(48, Math.Round(e.NewSize.Height * scale));

        if (!_previewInitAttempted)
        {
            TryInitializeNativePreview();
            return;
        }

        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        UpdatePreviewOverlaysAndFallback(in cfg);

        if (_previewBridge is { IsBound: true })
        {
            float invScale = scale > 0.01 ? (float)(1.0 / scale) : 1.0f;
            _previewBridge.Resize(w, h);
            _previewBridge.SetScale(invScale, invScale);
            _previewBridge.SetEdge((uint)_previewEdge);
            _previewBridge.RenderFrame(out float gpuMs);
            UpdatePreviewModeBadge(gpuMs);
        }
    }

    private void PreviewHostGrid_PointerMoved(object sender, PointerRoutedEventArgs e)
    {
        Point pt = e.GetCurrentPoint(PreviewHostGrid).Position;
        double scale = XamlRoot?.RasterizationScale ?? 1.0;

        if (_previewBridge is { IsBound: true })
        {
            _previewBridge.UpdateCursor((float)(pt.X * scale), (float)(pt.Y * scale));
            _previewBridge.RenderFrame(out float gpuMs);
            UpdatePreviewModeBadge(gpuMs);
        }
        else if (_previewEdge is TaskbarEdge.Left or TaskbarEdge.Right)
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

    private void PreviewHostGrid_PointerExited(object sender, PointerRoutedEventArgs e)
    {
        if (_previewBridge is { IsBound: true })
        {
            _previewBridge.UpdateCursor(-1000f, -1000f);
            _previewBridge.RenderFrame(out float gpuMs);
            UpdatePreviewModeBadge(gpuMs);
        }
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
            _eventsAttached = false;
        }
        TeardownPreview();
    }
}

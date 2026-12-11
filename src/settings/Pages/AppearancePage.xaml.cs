using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Globalization;
using System.Runtime.CompilerServices;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;
using Roundly.Settings.Services;
using Windows.Foundation;
using Windows.UI;

namespace Roundly.Settings.Pages;

public sealed class PresetCardViewModel : INotifyPropertyChanged
{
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
            2 or 6 => new CornerRadius(3),
            3 or 7 => new CornerRadius(10),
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

    public Brush CardBorderBrush => _isActive
        ? new SolidColorBrush(Color.FromArgb(255, 76, 194, 255))
        : new SolidColorBrush(Color.FromArgb(96, 148, 163, 184));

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
                Convert.ToByte(clean.Substring(0, 2), 16),
                Convert.ToByte(clean.Substring(2, 2), 16),
                Convert.ToByte(clean.Substring(4, 2), 16));
        }
        if (clean.Length == 8)
        {
            return Color.FromArgb(
                Convert.ToByte(clean.Substring(0, 2), 16),
                Convert.ToByte(clean.Substring(2, 2), 16),
                Convert.ToByte(clean.Substring(4, 2), 16),
                Convert.ToByte(clean.Substring(6, 2), 16));
        }
        return Color.FromArgb(96, 255, 255, 255);
    }
}

public sealed partial class AppearancePage : Page, IDisposable
{
    public ObservableCollection<PresetCardViewModel> PresetCards { get; } = new();

    private readonly RenderPreviewBridge _previewBridge = new();
    private Microsoft.UI.Dispatching.DispatcherQueueTimer? _gpuWarmupTimer;
    private int _gpuWarmupRemaining;
    private bool _suppressUiEvents = true;
    private bool _initializedPreview;
    private bool _disposed;

    public AppearancePage()
    {
        InitializeComponent();
        foreach (PresetDescriptor desc in PresetCatalog.Presets)
        {
            PresetCards.Add(new PresetCardViewModel(desc));
        }
        StarterTitle0.Text = PresetCatalog.Presets[0].Name;
        StarterSub0.Text = PresetCatalog.Presets[0].Subtitle;
        StarterTitle3.Text = PresetCatalog.Presets[3].Name;
        StarterSub3.Text = PresetCatalog.Presets[3].Subtitle;
        StarterTitle6.Text = PresetCatalog.Presets[6].Name;
        StarterSub6.Text = PresetCatalog.Presets[6].Subtitle;

        Loaded += AppearancePage_Loaded;
        Unloaded += AppearancePage_Unloaded;
    }

    private void AppearancePage_Loaded(object sender, RoutedEventArgs e)
    {
        AppStateService.Current.ConfigChanged += OnConfigChanged;
        LoadFromState();
        TryInitializeNativePreview();
    }

    private void AppearancePage_Unloaded(object sender, RoutedEventArgs e)
    {
        AppStateService.Current.ConfigChanged -= OnConfigChanged;
        Dispose();
    }

    private void OnConfigChanged()
    {
        DispatcherQueue.TryEnqueue(LoadFromState);
    }

    private void TryInitializeNativePreview()
    {
        if (_disposed || _initializedPreview)
        {
            return;
        }

        double scale = XamlRoot?.RasterizationScale ?? 1.0;
        uint w = (uint)Math.Max(200, PreviewHostGrid.ActualWidth * scale);
        uint h = (uint)Math.Max(120, PreviewHostGrid.ActualHeight * scale);
        if (w < 64 || h < 48)
        {
            return;
        }

        _initializedPreview = true;
        bool bound = _previewBridge.InitializeAndBind(PreviewSwapChainPanel, w, h);
        FallbackPreviewLayer.Visibility = bound ? Visibility.Collapsed : Visibility.Visible;
        NativePreviewIconOverlay.Visibility = bound ? Visibility.Visible : Visibility.Collapsed;

        if (bound)
        {
            float invScale = scale > 0.01 ? (float)(1.0 / scale) : 1.0f;
            _previewBridge.SetScale(invScale, invScale);
            RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
            NativePreviewIconOverlay.Margin = cfg.BaseLayout.Mode == (uint)LayoutMode.Docked
                ? new Thickness(0, 0, 0, 0)
                : new Thickness(0, 0, 0, 18);
            _previewBridge.UpdateConfig(in cfg);
            _previewBridge.RenderFrame(out _);
            _previewBridge.RenderFrame(out _);
            StartGpuWarmupProbe();
        }
    }

    private void StartGpuWarmupProbe()
    {
        if (_disposed || _previewBridge.LastGpuMs > 0.0001f)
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

    private void GpuWarmupTimer_Tick(Microsoft.UI.Dispatching.DispatcherQueueTimer sender, object args)
    {
        if (_disposed || !_previewBridge.IsBound || _gpuWarmupRemaining <= 0)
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

    private void LoadFromState()
    {
        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        GlassMaterialParams m = cfg.BaseMaterial;
        LayoutGeometryParams l = cfg.BaseLayout;

        _suppressUiEvents = true;
        try
        {
            EnableEffectsSwitch.IsOn = cfg.Enabled != 0;

            uint activePreset = cfg.ActivePresetIndex;
            foreach (PresetCardViewModel card in PresetCards)
            {
                card.IsActive = card.Index == activePreset;
            }
            UpdateStarterSelection(activePreset);
            UpdateShapeButtons((LayoutMode)l.Mode);
            UpdateSizeQuickButtons((TaskbarSizeMode)l.SizeMode);
            UpdateFinishPills((MaterialKind)m.Material);
            UpdateSwatchSelection(m.TintR, m.TintG, m.TintB);

            // 4 consumer sliders
            QuickOpacitySlider.Value = m.TintOpacity;
            QuickBlurSlider.Value = Math.Clamp(m.Blur, 0f, 32f);
            QuickRoundnessSlider.Value = Math.Clamp(l.CapsuleCornerRadius, 0f, 24f);
            QuickSpecularSlider.Value = m.SpecularIntensity;

            QuickOpacityValueText.Text = $"{m.TintOpacity:P0}";
            QuickBlurValueText.Text = $"{m.Blur:F1}";
            QuickRoundnessValueText.Text = $"{l.CapsuleCornerRadius:F0} px";
            QuickSpecularValueText.Text = $"{m.SpecularIntensity:F2}";

            // Custom tint & Advanced glass optics
            MaterialKindCombo.SelectedIndex = Math.Clamp((int)m.Material, 0, MaterialKindCombo.Items.Count - 1);
            int uiTierIndex = (m.PreferredTier == (uint)RenderTier.T3_LiveExact || m.PreferredTier >= (uint)RenderTierCombo.Items.Count)
                ? (int)RenderTier.Auto
                : (int)m.PreferredTier;
            RenderTierCombo.SelectedIndex = uiTierIndex;

            TintRSlider.Value = m.TintR;
            TintGSlider.Value = m.TintG;
            TintBSlider.Value = m.TintB;
            UpdateTintPreviewBox(m.TintR, m.TintG, m.TintB);

            RefractionSlider.Value = m.Refraction;
            EdgeWidthSlider.Value = m.EdgeWidth;
            DispersionSlider.Value = m.Dispersion;
            SaturationSlider.Value = m.Saturation;
            SmoothKSlider.Value = m.SmoothK;
            RimDarkeningSlider.Value = m.RimDarkening;
            SpecularSharpnessSlider.Value = Math.Clamp(m.SpecularSharpness, 1f, 64f);
            FresnelSlider.Value = m.Fresnel;
            LightDirXSlider.Value = m.LightDirX;
            LightDirYSlider.Value = m.LightDirY;
            AeroReflectionsSwitch.IsOn = m.AeroReflections != 0;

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

            // Advanced layout
            SizeModeCombo.SelectedIndex = Math.Clamp((int)l.SizeMode, 0, SizeModeCombo.Items.Count - 1);
            CustomThicknessSlider.Value = Math.Clamp(l.CustomThicknessPx, 32f, 76f);
            CustomThicknessSlider.IsEnabled = l.SizeMode == (uint)TaskbarSizeMode.Custom;
            OuterMarginEdgeSlider.Value = l.OuterMarginEdge;
            OuterMarginEndsSlider.Value = l.OuterMarginEnds;
            IslandGapSlider.Value = l.IslandGap;
            SquircleExpSlider.Value = Math.Clamp(l.SquircleExp, 2.0f, 8.0f);

            CustomThicknessValueText.Text = $"{l.CustomThicknessPx:F0} px";
            OuterMarginEdgeValueText.Text = $"{l.OuterMarginEdge:F0} px";
            OuterMarginEndsValueText.Text = $"{l.OuterMarginEnds:F0} px";
            IslandGapValueText.Text = $"{l.IslandGap:F0} px";
            SquircleExpValueText.Text = $"{l.SquircleExp:F1}";

            ClickThroughIslandsSwitch.IsOn = l.ClickThroughBetweenIslands != 0;
            ClickThroughIconsSwitch.IsOn = l.ClickThroughBetweenIcons != 0;
            FittsEdgeExtendSwitch.IsOn = l.FittsEdgeExtend != 0;
            StyleTrayOverflowSwitch.IsOn = l.StyleTrayOverflow != 0;

            StartShapeCombo.SelectedIndex = Math.Clamp((int)l.StartButton.Shape, 0, StartShapeCombo.Items.Count - 1);
            StartRadiusSlider.Value = Math.Clamp(l.StartButton.CornerRadius, 0f, 28f);
            AppShapeCombo.SelectedIndex = Math.Clamp((int)l.AppButtons.Shape, 0, AppShapeCombo.Items.Count - 1);
            AppRadiusSlider.Value = Math.Clamp(l.AppButtons.CornerRadius, 0f, 28f);
            TrayShapeCombo.SelectedIndex = Math.Clamp((int)l.TrayArea.Shape, 0, TrayShapeCombo.Items.Count - 1);
            TrayRadiusSlider.Value = Math.Clamp(l.TrayArea.CornerRadius, 0f, 28f);
            NotifShapeCombo.SelectedIndex = Math.Clamp((int)l.NotificationArea.Shape, 0, NotifShapeCombo.Items.Count - 1);
            NotifRadiusSlider.Value = Math.Clamp(l.NotificationArea.CornerRadius, 0f, 28f);

            UpdateFallbackPreviewVisuals(in m, in l);
        }
        finally
        {
            _suppressUiEvents = false;
        }

        if (_previewBridge.IsBound)
        {
            NativePreviewIconOverlay.Margin = l.Mode == (uint)LayoutMode.Docked
                ? new Thickness(0, 0, 0, 0)
                : new Thickness(0, 0, 0, 18);
            _previewBridge.UpdateConfig(in cfg);
            _previewBridge.RenderFrame(out _);
        }
    }

    private void UpdateStarterSelection(uint activePreset)
    {
        var accent = new SolidColorBrush(Color.FromArgb(255, 76, 194, 255));
        var idle = new SolidColorBrush(Color.FromArgb(96, 148, 163, 184));
        (Button btn, uint idx)[] starters = { (StarterCard0, 0u), (StarterCard3, 3u), (StarterCard6, 6u) };
        foreach (var (btn, idx) in starters)
        {
            bool active = idx == activePreset;
            btn.BorderBrush = active ? accent : idle;
            btn.BorderThickness = active ? new Thickness(2) : new Thickness(1);
        }
    }

    private void UpdateShapeButtons(LayoutMode mode)
    {
        var accent = new SolidColorBrush(Color.FromArgb(255, 76, 194, 255));
        var idle = new SolidColorBrush(Color.FromArgb(96, 148, 163, 184));
        (Button btn, LayoutMode m)[] btns =
        {
            (ShapeDockedBtn, LayoutMode.Docked),
            (ShapePillBtn, LayoutMode.ChromebookPill),
            (ShapeIslandsBtn, LayoutMode.Islands),
            (ShapeCirclesBtn, LayoutMode.IndividualElements)
        };
        foreach (var (btn, m) in btns)
        {
            bool active = m == mode;
            btn.BorderBrush = active ? accent : idle;
            btn.BorderThickness = active ? new Thickness(2) : new Thickness(1);
        }
    }

    private void UpdateSizeQuickButtons(TaskbarSizeMode sizeMode)
    {
        var accent = new SolidColorBrush(Color.FromArgb(255, 76, 194, 255));
        var idle = new SolidColorBrush(Color.FromArgb(96, 148, 163, 184));
        (Button btn, TaskbarSizeMode sm)[] btns =
        {
            (SizeCompactBtn, TaskbarSizeMode.Compact),
            (SizeStandardBtn, TaskbarSizeMode.Standard),
            (SizeSpaciousBtn, TaskbarSizeMode.Spacious)
        };
        foreach (var (btn, sm) in btns)
        {
            bool active = sm == sizeMode;
            btn.BorderBrush = active ? accent : idle;
            btn.BorderThickness = active ? new Thickness(2) : new Thickness(1);
        }
    }

    private void UpdateFinishPills(MaterialKind kind)
    {
        var accent = new SolidColorBrush(Color.FromArgb(255, 76, 194, 255));
        var idle = new SolidColorBrush(Color.FromArgb(96, 148, 163, 184));
        (Button btn, MaterialKind mk)[] btns =
        {
            (FinishIos26Btn, MaterialKind.LiquidGlassIos26),
            (FinishIos27Btn, MaterialKind.LiquidGlassIos27),
            (FinishAcrylicBtn, MaterialKind.Acrylic),
            (FinishAero7Btn, MaterialKind.Aero7),
            (FinishClearBtn, MaterialKind.Clear)
        };
        foreach (var (btn, mk) in btns)
        {
            bool active = mk == kind;
            btn.BorderBrush = active ? accent : idle;
            btn.BorderThickness = active ? new Thickness(2) : new Thickness(1);
        }
    }

    private void UpdateSwatchSelection(float r, float g, float b)
    {
        var activeBrush = new SolidColorBrush(Color.FromArgb(255, 76, 194, 255));
        var transparent = new SolidColorBrush(Color.FromArgb(0, 0, 0, 0));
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
            ring.BorderBrush = match ? activeBrush : transparent;
        }
    }

    private void UpdateTintPreviewBox(float rF, float gF, float bF)
    {
        byte r = (byte)Math.Clamp((int)Math.Round(rF * 255f), 0, 255);
        byte g = (byte)Math.Clamp((int)Math.Round(gF * 255f), 0, 255);
        byte b = (byte)Math.Clamp((int)Math.Round(bF * 255f), 0, 255);
        TintSwatchBorder.Background = new SolidColorBrush(Color.FromArgb(255, r, g, b));
        string hex = $"#{r:X2}{g:X2}{b:X2}";
        if (!string.Equals(HexColorBox.Text, hex, StringComparison.OrdinalIgnoreCase))
        {
            HexColorBox.Text = hex;
        }
    }

    private void UpdateFallbackPreviewVisuals(in GlassMaterialParams m, in LayoutGeometryParams l)
    {
        byte r = (byte)Math.Clamp((int)(m.TintR * 255f), 0, 255);
        byte g = (byte)Math.Clamp((int)(m.TintG * 255f), 0, 255);
        byte b = (byte)Math.Clamp((int)(m.TintB * 255f), 0, 255);
        float alphaRatio = m.Material == (uint)MaterialKind.Clear
            ? 0.06f
            : Math.Clamp(m.TintOpacity + 0.14f, 0.10f, 0.96f);
        byte a = (byte)(alphaRatio * 255f);

        FallbackTaskbarBar.Background = new SolidColorBrush(Color.FromArgb(a, r, g, b));
        double corner = l.Mode == (uint)LayoutMode.Docked
            ? 4.0
            : Math.Clamp(l.CapsuleCornerRadius, 4.0, 26.0);
        FallbackTaskbarBar.CornerRadius = new CornerRadius(corner);

        byte rimTone = (byte)Math.Clamp((int)((1.0f - m.RimDarkening * 0.75f) * 255f), 40, 255);
        byte rimAlpha = (byte)Math.Clamp((int)((0.35f + m.Fresnel * 0.35f) * 255f), 50, 240);
        FallbackTaskbarBar.BorderBrush = new SolidColorBrush(Color.FromArgb(rimAlpha, rimTone, rimTone, rimTone));
        FallbackSpecularGlow.Opacity = Math.Clamp(m.SpecularIntensity * 0.65, 0.0, 1.0);
        FallbackAeroStripe.Visibility = m.AeroReflections != 0 ? Visibility.Visible : Visibility.Collapsed;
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
        if (uint.TryParse(fe.Tag.ToString(), CultureInfo.InvariantCulture, out uint idx))
        {
            await AppStateService.Current.ApplyStylePreservingBehaviorAsync(idx);
        }
    }

    private void ShapeButton_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not FrameworkElement fe || fe.Tag is null) return;
        if (!uint.TryParse(fe.Tag.ToString(), CultureInfo.InvariantCulture, out uint rawMode)) return;
        var mode = (LayoutMode)rawMode;
        LayoutGeometryParams nextLayout = PresetCatalog.MakeDefaultLayout(mode);

        AppStateService.Current.UpdateConfig(cfg =>
        {
            nextLayout.SizeMode = cfg.BaseLayout.SizeMode;
            nextLayout.CustomThicknessPx = cfg.BaseLayout.CustomThicknessPx;
            cfg.BaseLayout = nextLayout;
            return cfg;
        }, debouncePush: false);
    }

    private void SizeQuickButton_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not FrameworkElement fe || fe.Tag is null) return;
        if (!uint.TryParse(fe.Tag.ToString(), CultureInfo.InvariantCulture, out uint rawSize)) return;
        AppStateService.Current.UpdateConfig(cfg =>
        {
            cfg.BaseLayout.SizeMode = rawSize;
            return cfg;
        }, debouncePush: false);
    }

    private void FinishPill_Click(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not FrameworkElement fe || fe.Tag is null) return;
        if (!uint.TryParse(fe.Tag.ToString(), CultureInfo.InvariantCulture, out uint rawMat)) return;
        GlassMaterialParams nextMat = PresetCatalog.MakeDefaultMaterial((MaterialKind)rawMat);
        AppStateService.Current.UpdateConfig(cfg =>
        {
            cfg.BaseMaterial = nextMat;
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
                cfg.BaseMaterial.TintR = r;
                cfg.BaseMaterial.TintG = g;
                cfg.BaseMaterial.TintB = b;
                if (cfg.BaseMaterial.TintOpacity < 0.08f && cfg.BaseMaterial.Material != (uint)MaterialKind.Clear)
                {
                    cfg.BaseMaterial.TintOpacity = 0.24f;
                }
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
        if (byte.TryParse(clean.Substring(0, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out byte r) &&
            byte.TryParse(clean.Substring(2, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out byte g) &&
            byte.TryParse(clean.Substring(4, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out byte b))
        {
            AppStateService.Current.UpdateConfig(cfg =>
            {
                cfg.BaseMaterial.TintR = r / 255f;
                cfg.BaseMaterial.TintG = g / 255f;
                cfg.BaseMaterial.TintB = b / 255f;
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
            cfg.BaseMaterial.TintOpacity = opacity;
            cfg.BaseMaterial.Blur = blur;
            cfg.BaseMaterial.SpecularIntensity = spec;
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
            cfg.BaseLayout.CapsuleCornerRadius = r;
            return cfg;
        }, debouncePush: true);
    }

    private void CommitAdvancedMaterial(bool debounce)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        var updated = new GlassMaterialParams
        {
            Material = (uint)Math.Max(0, MaterialKindCombo.SelectedIndex),
            PreferredTier = (uint)Math.Max(0, RenderTierCombo.SelectedIndex),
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
            AeroReflections = AeroReflectionsSwitch.IsOn ? 1u : 0u
        };

        AppStateService.Current.UpdateConfig(cfg =>
        {
            cfg.BaseMaterial = updated;
            return cfg;
        }, debouncePush: debounce);
    }

    private void MaterialKindCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || MaterialKindCombo.SelectedIndex < 0) return;
        var kind = (MaterialKind)MaterialKindCombo.SelectedIndex;
        var defaults = PresetCatalog.MakeDefaultMaterial(kind);
        AppStateService.Current.UpdateConfig(cfg =>
        {
            cfg.BaseMaterial = defaults;
            return cfg;
        }, debouncePush: false);
    }

    private void AdvMaterialCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        CommitAdvancedMaterial(debounce: false);
    }

    private void AdvMaterialSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        CommitAdvancedMaterial(debounce: true);
    }

    private void AdvMaterialToggle_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        CommitAdvancedMaterial(debounce: false);
    }

    private void ResetMaterialDefaults_Click(object sender, RoutedEventArgs e)
    {
        var kind = (MaterialKind)Math.Max(0, MaterialKindCombo.SelectedIndex);
        var defaults = PresetCatalog.MakeDefaultMaterial(kind);
        AppStateService.Current.UpdateConfig(cfg =>
        {
            cfg.BaseMaterial = defaults;
            return cfg;
        }, debouncePush: false);
    }

    private void CommitAdvancedLayout(bool debounce)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        float squircle = (float)SquircleExpSlider.Value;
        float capsuleR = (float)QuickRoundnessSlider.Value;
        AppStateService.Current.UpdateConfig(cfg =>
        {
            LayoutGeometryParams l = cfg.BaseLayout;
            l.SizeMode = (uint)Math.Max(0, SizeModeCombo.SelectedIndex);
            l.CustomThicknessPx = (float)CustomThicknessSlider.Value;
            l.OuterMarginEdge = (float)OuterMarginEdgeSlider.Value;
            l.OuterMarginEnds = (float)OuterMarginEndsSlider.Value;
            l.IslandGap = (float)IslandGapSlider.Value;
            l.CapsuleCornerRadius = capsuleR;
            l.SquircleExp = squircle;
            l.ClickThroughBetweenIslands = ClickThroughIslandsSwitch.IsOn ? 1u : 0u;
            l.ClickThroughBetweenIcons = ClickThroughIconsSwitch.IsOn ? 1u : 0u;
            l.FittsEdgeExtend = FittsEdgeExtendSwitch.IsOn ? 1u : 0u;
            l.StyleTrayOverflow = StyleTrayOverflowSwitch.IsOn ? 1u : 0u;
            l.StartButton.Shape = (uint)Math.Max(0, StartShapeCombo.SelectedIndex);
            l.StartButton.CornerRadius = (float)StartRadiusSlider.Value;
            l.StartButton.SquircleExp = squircle;
            l.AppButtons.Shape = (uint)Math.Max(0, AppShapeCombo.SelectedIndex);
            l.AppButtons.CornerRadius = (float)AppRadiusSlider.Value;
            l.AppButtons.SquircleExp = squircle;
            l.TrayArea.Shape = (uint)Math.Max(0, TrayShapeCombo.SelectedIndex);
            l.TrayArea.CornerRadius = (float)TrayRadiusSlider.Value;
            l.TrayArea.SquircleExp = squircle;
            l.NotificationArea.Shape = (uint)Math.Max(0, NotifShapeCombo.SelectedIndex);
            l.NotificationArea.CornerRadius = (float)NotifRadiusSlider.Value;
            l.NotificationArea.SquircleExp = squircle;
            cfg.BaseLayout = l;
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
        double scale = XamlRoot?.RasterizationScale ?? 1.0;
        uint w = (uint)Math.Max(64, e.NewSize.Width * scale);
        uint h = (uint)Math.Max(48, e.NewSize.Height * scale);

        if (!_initializedPreview)
        {
            TryInitializeNativePreview();
            return;
        }

        if (_previewBridge.IsBound)
        {
            float invScale = scale > 0.01 ? (float)(1.0 / scale) : 1.0f;
            _previewBridge.Resize(w, h);
            _previewBridge.SetScale(invScale, invScale);
            _previewBridge.RenderFrame(out _);
        }
    }

    private void PreviewHostGrid_PointerMoved(object sender, PointerRoutedEventArgs e)
    {
        var pt = e.GetCurrentPoint(PreviewHostGrid).Position;
        double scale = XamlRoot?.RasterizationScale ?? 1.0;

        if (_previewBridge.IsBound)
        {
            _previewBridge.UpdateCursor((float)(pt.X * scale), (float)(pt.Y * scale));
            _previewBridge.RenderFrame(out _);
        }
        else
        {
            double barWidth = Math.Max(1.0, FallbackTaskbarBar.ActualWidth);
            double relativeX = Math.Clamp(pt.X - 36.0 - 90.0, 0.0, Math.Max(0.0, barWidth - 180.0));
            FallbackSpecularGlow.Margin = new Thickness(relativeX, 0, 0, 0);
        }
    }

    private void PreviewHostGrid_PointerExited(object sender, PointerRoutedEventArgs e)
    {
        if (_previewBridge.IsBound)
        {
            _previewBridge.UpdateCursor(-1000f, -1000f);
            _previewBridge.RenderFrame(out _);
        }
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }
        _disposed = true;
        if (_gpuWarmupTimer is not null)
        {
            _gpuWarmupTimer.Stop();
            _gpuWarmupTimer.Tick -= GpuWarmupTimer_Tick;
            _gpuWarmupTimer = null;
        }
        _previewBridge.Dispose();
    }
}

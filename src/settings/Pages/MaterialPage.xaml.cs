using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;
using Roundly.Settings.Services;
using Windows.UI;

namespace Roundly.Settings.Pages;

public sealed partial class MaterialPage : Page, IDisposable
{
    private readonly RenderPreviewBridge _previewBridge = new();
    private bool _suppressUiEvents;
    private bool _initializedPreview;
    private bool _disposed;

    public MaterialPage()
    {
        InitializeComponent();
        Loaded += MaterialPage_Loaded;
        Unloaded += MaterialPage_Unloaded;
    }

    private void MaterialPage_Loaded(object sender, RoutedEventArgs e)
    {
        AppStateService.Current.ConfigChanged += OnConfigChanged;
        LoadFromState();
        TryInitializeNativePreview();
    }

    private void MaterialPage_Unloaded(object sender, RoutedEventArgs e)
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
        PreviewStatusLabel.Text = _previewBridge.StatusMessage;
        FallbackPreviewLayer.Visibility = bound ? Visibility.Collapsed : Visibility.Visible;

        if (bound)
        {
            var cfg = AppStateService.Current.GetConfig();
            _previewBridge.UpdateConfig(in cfg);
            RenderNativeFrame();
        }
    }

    private void RenderNativeFrame()
    {
        if (_previewBridge.IsBound && _previewBridge.RenderFrame(out float gpuMs))
        {
            PreviewGpuLabel.Text = $"• GPU {gpuMs:F2} мс";
        }
        else if (!_previewBridge.IsBound)
        {
            PreviewGpuLabel.Text = string.Empty;
        }
    }

    private void LoadFromState()
    {
        var cfg = AppStateService.Current.GetConfig();
        GlassMaterialParams m = cfg.BaseMaterial;

        _suppressUiEvents = true;
        try
        {
            MaterialKindCombo.SelectedIndex = Math.Clamp((int)m.Material, 0, MaterialKindCombo.Items.Count - 1);
            RenderTierCombo.SelectedIndex = Math.Clamp((int)m.PreferredTier, 0, RenderTierCombo.Items.Count - 1);

            RefractionSlider.Value = m.Refraction;
            EdgeWidthSlider.Value = m.EdgeWidth;
            DispersionSlider.Value = m.Dispersion;
            BlurSlider.Value = m.Blur;
            SaturationSlider.Value = m.Saturation;
            SmoothKSlider.Value = m.SmoothK;

            TintRSlider.Value = m.TintR;
            TintGSlider.Value = m.TintG;
            TintBSlider.Value = m.TintB;
            TintOpacitySlider.Value = m.TintOpacity;
            RimDarkeningSlider.Value = m.RimDarkening;

            SpecularIntensitySlider.Value = m.SpecularIntensity;
            SpecularSharpnessSlider.Value = Math.Clamp(m.SpecularSharpness, 1f, 64f);
            FresnelSlider.Value = m.Fresnel;
            LightDirXSlider.Value = m.LightDirX;
            LightDirYSlider.Value = m.LightDirY;
            AeroReflectionsSwitch.IsOn = m.AeroReflections != 0;

            UpdateValueLabels(in m);
            UpdateFallbackPreviewVisuals(in m);
        }
        finally
        {
            _suppressUiEvents = false;
        }

        if (_previewBridge.IsBound)
        {
            _previewBridge.UpdateConfig(in cfg);
            RenderNativeFrame();
        }
    }

    private void UpdateValueLabels(in GlassMaterialParams m)
    {
        RefractionValueText.Text = $"{m.Refraction:F1}";
        EdgeWidthValueText.Text = $"{m.EdgeWidth:F1} px";
        DispersionValueText.Text = $"{m.Dispersion:F2}";
        BlurValueText.Text = $"{m.Blur:F1}";
        SaturationValueText.Text = $"{m.Saturation:F2}";
        SmoothKValueText.Text = $"{m.SmoothK:F1}";

        TintRValueText.Text = $"{m.TintR:F2}";
        TintGValueText.Text = $"{m.TintG:F2}";
        TintBValueText.Text = $"{m.TintB:F2}";
        TintOpacityValueText.Text = $"{m.TintOpacity:P0}";
        RimDarkeningValueText.Text = $"{m.RimDarkening:P0}";

        SpecularIntensityValueText.Text = $"{m.SpecularIntensity:F2}";
        SpecularSharpnessValueText.Text = $"{m.SpecularSharpness:F0}";
        FresnelValueText.Text = $"{m.Fresnel:F2}";
        LightDirXValueText.Text = $"{m.LightDirX:F2}";
        LightDirYValueText.Text = $"{m.LightDirY:F2}";

        byte r = (byte)Math.Clamp((int)(m.TintR * 255f), 0, 255);
        byte g = (byte)Math.Clamp((int)(m.TintG * 255f), 0, 255);
        byte b = (byte)Math.Clamp((int)(m.TintB * 255f), 0, 255);
        TintSwatchBorder.Background = new SolidColorBrush(Color.FromArgb(255, r, g, b));
    }

    private void UpdateFallbackPreviewVisuals(in GlassMaterialParams m)
    {
        byte r = (byte)Math.Clamp((int)(m.TintR * 255f), 0, 255);
        byte g = (byte)Math.Clamp((int)(m.TintG * 255f), 0, 255);
        byte b = (byte)Math.Clamp((int)(m.TintB * 255f), 0, 255);
        float alphaRatio = m.Material == (uint)MaterialKind.Clear
            ? 0.06f
            : Math.Clamp(m.TintOpacity + 0.14f, 0.10f, 0.96f);
        byte a = (byte)(alphaRatio * 255f);

        FallbackTaskbarBar.Background = new SolidColorBrush(Color.FromArgb(a, r, g, b));

        byte rimTone = (byte)Math.Clamp((int)((1.0f - m.RimDarkening * 0.75f) * 255f), 40, 255);
        byte rimAlpha = (byte)Math.Clamp((int)((0.35f + m.Fresnel * 0.35f) * 255f), 50, 240);
        FallbackTaskbarBar.BorderBrush = new SolidColorBrush(Color.FromArgb(rimAlpha, rimTone, rimTone, rimTone));

        FallbackSpecularGlow.Opacity = Math.Clamp(m.SpecularIntensity * 0.65, 0.0, 1.0);
        FallbackAeroStripe.Visibility = m.AeroReflections != 0 ? Visibility.Visible : Visibility.Collapsed;
    }

    private void CommitMaterialFromControls(bool debounce = true)
    {
        if (_suppressUiEvents)
        {
            return;
        }

        var updatedMat = new GlassMaterialParams
        {
            Material = (uint)Math.Max(0, MaterialKindCombo.SelectedIndex),
            PreferredTier = (uint)Math.Max(0, RenderTierCombo.SelectedIndex),
            Refraction = (float)RefractionSlider.Value,
            EdgeWidth = (float)EdgeWidthSlider.Value,
            Dispersion = (float)DispersionSlider.Value,
            Blur = (float)BlurSlider.Value,
            Saturation = (float)SaturationSlider.Value,
            SmoothK = (float)SmoothKSlider.Value,
            TintR = (float)TintRSlider.Value,
            TintG = (float)TintGSlider.Value,
            TintB = (float)TintBSlider.Value,
            TintOpacity = (float)TintOpacitySlider.Value,
            RimDarkening = (float)RimDarkeningSlider.Value,
            SpecularIntensity = (float)SpecularIntensitySlider.Value,
            SpecularSharpness = (float)SpecularSharpnessSlider.Value,
            Fresnel = (float)FresnelSlider.Value,
            LightDirX = (float)LightDirXSlider.Value,
            LightDirY = (float)LightDirYSlider.Value,
            AeroReflections = AeroReflectionsSwitch.IsOn ? 1u : 0u
        };

        UpdateValueLabels(in updatedMat);
        UpdateFallbackPreviewVisuals(in updatedMat);

        AppStateService.Current.UpdateConfig(cfg =>
        {
            cfg.BaseMaterial = updatedMat;
            return cfg;
        }, debouncePush: debounce);
    }

    private void MaterialKindCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || MaterialKindCombo.SelectedIndex < 0)
        {
            return;
        }

        var kind = (MaterialKind)MaterialKindCombo.SelectedIndex;
        var defaults = PresetCatalog.MakeDefaultMaterial(kind);

        AppStateService.Current.UpdateConfig(cfg =>
        {
            cfg.BaseMaterial = defaults;
            return cfg;
        }, debouncePush: false);
    }

    private void RenderTierCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        CommitMaterialFromControls(debounce: false);
    }

    private void MaterialSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        CommitMaterialFromControls(debounce: true);
    }

    private void AeroReflectionsSwitch_Toggled(object sender, RoutedEventArgs e)
    {
        CommitMaterialFromControls(debounce: false);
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
            _previewBridge.Resize(w, h);
            RenderNativeFrame();
        }
    }

    private void PreviewHostGrid_PointerMoved(object sender, PointerRoutedEventArgs e)
    {
        var pt = e.GetCurrentPoint(PreviewHostGrid).Position;
        double scale = XamlRoot?.RasterizationScale ?? 1.0;

        if (_previewBridge.IsBound)
        {
            _previewBridge.UpdateCursor((float)(pt.X * scale), (float)(pt.Y * scale));
            RenderNativeFrame();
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
            RenderNativeFrame();
        }
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }
        _disposed = true;
        _previewBridge.Dispose();
    }
}

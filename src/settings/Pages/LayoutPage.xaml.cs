using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;
using Roundly.Settings.Services;

namespace Roundly.Settings.Pages;

public sealed partial class LayoutPage : Page
{
    private bool _suppressUiEvents;

    public LayoutPage()
    {
        InitializeComponent();
        Loaded += LayoutPage_Loaded;
        Unloaded += LayoutPage_Unloaded;
    }

    private void LayoutPage_Loaded(object sender, RoutedEventArgs e)
    {
        AppStateService.Current.ConfigChanged += OnConfigChanged;
        LoadFromState();
    }

    private void LayoutPage_Unloaded(object sender, RoutedEventArgs e)
    {
        AppStateService.Current.ConfigChanged -= OnConfigChanged;
    }

    private void OnConfigChanged()
    {
        DispatcherQueue.TryEnqueue(LoadFromState);
    }

    private void LoadFromState()
    {
        LayoutGeometryParams l = AppStateService.Current.GetConfig().BaseLayout;

        _suppressUiEvents = true;
        try
        {
            LayoutModeCombo.SelectedIndex = Math.Clamp((int)l.Mode, 0, LayoutModeCombo.Items.Count - 1);
            SizeModeCombo.SelectedIndex = Math.Clamp((int)l.SizeMode, 0, SizeModeCombo.Items.Count - 1);

            CustomThicknessSlider.Value = Math.Clamp(l.CustomThicknessPx, 32f, 76f);
            CustomThicknessSlider.IsEnabled = l.SizeMode == (uint)TaskbarSizeMode.Custom;

            OuterMarginEdgeSlider.Value = l.OuterMarginEdge;
            OuterMarginEndsSlider.Value = l.OuterMarginEnds;
            IslandGapSlider.Value = l.IslandGap;
            CapsuleRadiusSlider.Value = l.CapsuleCornerRadius;
            SquircleExpSlider.Value = Math.Clamp(l.SquircleExp, 2.0f, 8.0f);

            ClickThroughIslandsSwitch.IsOn = l.ClickThroughBetweenIslands != 0;
            ClickThroughIconsSwitch.IsOn = l.ClickThroughBetweenIcons != 0;
            FittsEdgeExtendSwitch.IsOn = l.FittsEdgeExtend != 0;
            StyleTrayOverflowSwitch.IsOn = l.StyleTrayOverflow != 0;

            LoadElementControls(in l.StartButton, StartShapeCombo, StartRadiusSlider, StartPaddingSlider, StartMarginSlider, StartOwnBackdropSwitch);
            LoadElementControls(in l.AppButtons, AppShapeCombo, AppRadiusSlider, AppPaddingSlider, AppMarginSlider, AppOwnBackdropSwitch);
            LoadElementControls(in l.TrayArea, TrayShapeCombo, TrayRadiusSlider, TrayPaddingSlider, TrayMarginSlider, TrayOwnBackdropSwitch);
            LoadElementControls(in l.NotificationArea, NotifShapeCombo, NotifRadiusSlider, NotifPaddingSlider, NotifMarginSlider, NotifOwnBackdropSwitch);

            UpdateValueLabels(in l);
        }
        finally
        {
            _suppressUiEvents = false;
        }
    }

    private static void LoadElementControls(
        in ElementStyleParams style,
        ComboBox shapeCombo,
        Slider radiusSlider,
        Slider paddingSlider,
        Slider marginSlider,
        ToggleSwitch backdropSwitch)
    {
        shapeCombo.SelectedIndex = Math.Clamp((int)style.Shape, 0, shapeCombo.Items.Count - 1);
        radiusSlider.Value = Math.Clamp(style.CornerRadius, 0f, 28f);
        paddingSlider.Value = Math.Clamp(style.Padding, 0f, 12f);
        marginSlider.Value = Math.Clamp(style.Margin, 0f, 12f);
        backdropSwitch.IsOn = style.ShowOwnBackdrop != 0;
    }

    private void UpdateValueLabels(in LayoutGeometryParams l)
    {
        CustomThicknessValueText.Text = $"{l.CustomThicknessPx:F0} px";
        OuterMarginEdgeValueText.Text = $"{l.OuterMarginEdge:F0} px";
        OuterMarginEndsValueText.Text = $"{l.OuterMarginEnds:F0} px";
        IslandGapValueText.Text = $"{l.IslandGap:F0} px";
        CapsuleRadiusValueText.Text = $"{l.CapsuleCornerRadius:F0} px";
        SquircleExpValueText.Text = $"{l.SquircleExp:F1}";

        StartRadiusText.Text = $"{l.StartButton.CornerRadius:F0} px";
        StartPaddingText.Text = $"Отступ внутри: {l.StartButton.Padding:F1} px";
        StartMarginText.Text = $"Отступ снаружи: {l.StartButton.Margin:F1} px";

        AppRadiusText.Text = $"{l.AppButtons.CornerRadius:F0} px";
        AppPaddingText.Text = $"Отступ внутри: {l.AppButtons.Padding:F1} px";
        AppMarginText.Text = $"Отступ снаружи: {l.AppButtons.Margin:F1} px";

        TrayRadiusText.Text = $"{l.TrayArea.CornerRadius:F0} px";
        TrayPaddingText.Text = $"Отступ внутри: {l.TrayArea.Padding:F1} px";
        TrayMarginText.Text = $"Отступ снаружи: {l.TrayArea.Margin:F1} px";

        NotifRadiusText.Text = $"{l.NotificationArea.CornerRadius:F0} px";
        NotifPaddingText.Text = $"Отступ внутри: {l.NotificationArea.Padding:F1} px";
        NotifMarginText.Text = $"Отступ снаружи: {l.NotificationArea.Margin:F1} px";
    }

    private void CommitLayoutFromControls(bool debounce = true)
    {
        if (_suppressUiEvents)
        {
            return;
        }

        float squircle = (float)SquircleExpSlider.Value;
        var layout = new LayoutGeometryParams
        {
            Mode = (uint)Math.Max(0, LayoutModeCombo.SelectedIndex),
            SizeMode = (uint)Math.Max(0, SizeModeCombo.SelectedIndex),
            CustomThicknessPx = (float)CustomThicknessSlider.Value,
            OuterMarginEdge = (float)OuterMarginEdgeSlider.Value,
            OuterMarginEnds = (float)OuterMarginEndsSlider.Value,
            IslandGap = (float)IslandGapSlider.Value,
            CapsuleCornerRadius = (float)CapsuleRadiusSlider.Value,
            SquircleExp = squircle,
            ClickThroughBetweenIslands = ClickThroughIslandsSwitch.IsOn ? 1u : 0u,
            ClickThroughBetweenIcons = ClickThroughIconsSwitch.IsOn ? 1u : 0u,
            FittsEdgeExtend = FittsEdgeExtendSwitch.IsOn ? 1u : 0u,
            StyleTrayOverflow = StyleTrayOverflowSwitch.IsOn ? 1u : 0u,
            StartButton = ReadElementControls(StartShapeCombo, StartRadiusSlider, StartPaddingSlider, StartMarginSlider, StartOwnBackdropSwitch, squircle),
            AppButtons = ReadElementControls(AppShapeCombo, AppRadiusSlider, AppPaddingSlider, AppMarginSlider, AppOwnBackdropSwitch, squircle),
            TrayArea = ReadElementControls(TrayShapeCombo, TrayRadiusSlider, TrayPaddingSlider, TrayMarginSlider, TrayOwnBackdropSwitch, squircle),
            NotificationArea = ReadElementControls(NotifShapeCombo, NotifRadiusSlider, NotifPaddingSlider, NotifMarginSlider, NotifOwnBackdropSwitch, squircle)
        };

        CustomThicknessSlider.IsEnabled = layout.SizeMode == (uint)TaskbarSizeMode.Custom;
        UpdateValueLabels(in layout);

        AppStateService.Current.UpdateConfig(cfg =>
        {
            cfg.BaseLayout = layout;
            return cfg;
        }, debouncePush: debounce);
    }

    private static ElementStyleParams ReadElementControls(
        ComboBox shapeCombo,
        Slider radiusSlider,
        Slider paddingSlider,
        Slider marginSlider,
        ToggleSwitch backdropSwitch,
        float squircleExp) => new()
    {
        Shape = (uint)Math.Max(0, shapeCombo.SelectedIndex),
        CornerRadius = (float)radiusSlider.Value,
        SquircleExp = squircleExp,
        Padding = (float)paddingSlider.Value,
        Margin = (float)marginSlider.Value,
        ShowOwnBackdrop = backdropSwitch.IsOn ? 1u : 0u
    };

    private void LayoutModeCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || LayoutModeCombo.SelectedIndex < 0)
        {
            return;
        }

        var mode = (LayoutMode)LayoutModeCombo.SelectedIndex;
        var defaults = PresetCatalog.MakeDefaultLayout(mode);
        // Preserve current size mode & custom height while switching layout mode defaults
        defaults.SizeMode = (uint)Math.Max(0, SizeModeCombo.SelectedIndex);
        defaults.CustomThicknessPx = (float)CustomThicknessSlider.Value;

        AppStateService.Current.UpdateConfig(cfg =>
        {
            cfg.BaseLayout = defaults;
            return cfg;
        }, debouncePush: false);
    }

    private void LayoutCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        CommitLayoutFromControls(debounce: false);
    }

    private void LayoutSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        CommitLayoutFromControls(debounce: true);
    }

    private void LayoutToggle_Toggled(object sender, RoutedEventArgs e)
    {
        CommitLayoutFromControls(debounce: false);
    }
}

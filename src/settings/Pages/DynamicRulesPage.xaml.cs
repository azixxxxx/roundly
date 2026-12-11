using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Runtime.CompilerServices;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Media;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;
using Roundly.Settings.Services;
using Windows.UI;

namespace Roundly.Settings.Pages;

public sealed class DynamicStateItemViewModel : INotifyPropertyChanged
{
    private bool _enabled;
    private string _summary = "Наследуется базовый стиль";

    public DynamicStateId StateId { get; }
    public string Title { get; }
    public string Description { get; }

    public DynamicStateItemViewModel(DynamicStateId id)
    {
        StateId = id;
        Title = PresetCatalog.GetDynamicStateDisplayName(id);
        Description = PresetCatalog.GetDynamicStateDescription(id);
    }

    public bool Enabled
    {
        get => _enabled;
        set
        {
            if (_enabled != value)
            {
                _enabled = value;
                OnPropertyChanged();
                OnPropertyChanged(nameof(StatusText));
                OnPropertyChanged(nameof(StatusPillBrush));
                OnPropertyChanged(nameof(StatusTextBrush));
            }
        }
    }

    public string Summary
    {
        get => _summary;
        set
        {
            if (!string.Equals(_summary, value, StringComparison.Ordinal))
            {
                _summary = value;
                OnPropertyChanged();
            }
        }
    }

    public string StatusText => _enabled ? "Вкл" : "База";

    public Brush StatusPillBrush => new SolidColorBrush(_enabled
        ? Color.FromArgb(255, 0, 120, 212)
        : Color.FromArgb(40, 128, 128, 128));

    public Brush StatusTextBrush => new SolidColorBrush(_enabled
        ? Color.FromArgb(255, 255, 255, 255)
        : Color.FromArgb(220, 160, 160, 160));

    public event PropertyChangedEventHandler? PropertyChanged;

    private void OnPropertyChanged([CallerMemberName] string? propertyName = null)
        => PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(propertyName));
}

public sealed partial class DynamicRulesPage : Page
{
    public ObservableCollection<DynamicStateItemViewModel> StateItems { get; } = new();

    private DynamicStateId _selectedState = DynamicStateId.MaximizedWindow;
    private bool _suppressUiEvents;

    public DynamicRulesPage()
    {
        InitializeComponent();
        for (int i = 0; i < RoundlyProtocol.DynamicStateCount; i++)
        {
            StateItems.Add(new DynamicStateItemViewModel((DynamicStateId)i));
        }

        Loaded += DynamicRulesPage_Loaded;
        Unloaded += DynamicRulesPage_Unloaded;
    }

    private void DynamicRulesPage_Loaded(object sender, RoutedEventArgs e)
    {
        AppStateService.Current.ConfigChanged += OnConfigChanged;
        RefreshListSummaries();
        StatesListView.SelectedIndex = (int)_selectedState;
        LoadSelectedStateEditor();
    }

    private void DynamicRulesPage_Unloaded(object sender, RoutedEventArgs e)
    {
        AppStateService.Current.ConfigChanged -= OnConfigChanged;
    }

    private void OnConfigChanged()
    {
        DispatcherQueue.TryEnqueue(() =>
        {
            RefreshListSummaries();
            LoadSelectedStateEditor();
        });
    }

    private void RefreshListSummaries()
    {
        var cfg = AppStateService.Current.GetConfig();
        for (int i = 0; i < StateItems.Count; i++)
        {
            var st = cfg.GetState((DynamicStateId)i);
            var item = StateItems[i];
            item.Enabled = st.Enabled != 0;
            item.Summary = st.Enabled != 0
                ? $"{PresetCatalog.GetMaterialDisplayName((MaterialKind)st.Material.Material)} • {PresetCatalog.GetLayoutModeDisplayName((LayoutMode)st.Layout.Mode)}"
                : "Используются базовые настройки";
        }
    }

    private void LoadSelectedStateEditor()
    {
        var cfg = AppStateService.Current.GetConfig();
        var rule = cfg.GetState(_selectedState);

        _suppressUiEvents = true;
        try
        {
            SelectedStateTitle.Text = PresetCatalog.GetDynamicStateDisplayName(_selectedState);
            SelectedStateDesc.Text = PresetCatalog.GetDynamicStateDescription(_selectedState);

            bool enabled = rule.Enabled != 0;
            RuleEnabledSwitch.IsOn = enabled;
            RuleMaterialCard.Opacity = enabled ? 1.0 : 0.55;
            RuleLayoutCard.Opacity = enabled ? 1.0 : 0.55;

            // If rule has never been initialized (all zeros), preview values from base config in UI
            var mat = rule.Enabled != 0 || rule.Material.Saturation > 0f ? rule.Material : cfg.BaseMaterial;
            var lay = rule.Enabled != 0 || rule.Layout.CustomThicknessPx > 0f ? rule.Layout : cfg.BaseLayout;

            RuleMaterialCombo.SelectedIndex = Math.Clamp((int)mat.Material, 0, RuleMaterialCombo.Items.Count - 1);
            RuleTierCombo.SelectedIndex = Math.Clamp((int)mat.PreferredTier, 0, RuleTierCombo.Items.Count - 1);
            RuleRefractionSlider.Value = mat.Refraction;
            RuleBlurSlider.Value = mat.Blur;
            RuleTintOpacitySlider.Value = mat.TintOpacity;
            RuleSpecularSlider.Value = mat.SpecularIntensity;
            RuleRimSlider.Value = mat.RimDarkening;
            RuleAeroSwitch.IsOn = mat.AeroReflections != 0;

            RuleLayoutModeCombo.SelectedIndex = Math.Clamp((int)lay.Mode, 0, RuleLayoutModeCombo.Items.Count - 1);
            RuleSizeModeCombo.SelectedIndex = Math.Clamp((int)lay.SizeMode, 0, RuleSizeModeCombo.Items.Count - 1);
            RuleOuterMarginSlider.Value = lay.OuterMarginEdge;
            RuleIslandGapSlider.Value = lay.IslandGap;
            RuleClickThroughSwitch.IsOn = lay.ClickThroughBetweenIslands != 0;
            RuleFittsSwitch.IsOn = lay.FittsEdgeExtend != 0;

            UpdateValueTexts(in mat, in lay);
        }
        finally
        {
            _suppressUiEvents = false;
        }
    }

    private void UpdateValueTexts(in GlassMaterialParams mat, in LayoutGeometryParams lay)
    {
        RuleRefractionText.Text = $"{mat.Refraction:F1}";
        RuleBlurText.Text = $"{mat.Blur:F1}";
        RuleTintOpacityText.Text = $"{mat.TintOpacity:P0}";
        RuleSpecularText.Text = $"{mat.SpecularIntensity:F2}";
        RuleRimText.Text = $"{mat.RimDarkening:P0}";
        RuleOuterMarginText.Text = $"{lay.OuterMarginEdge:F0} px";
        RuleIslandGapText.Text = $"{lay.IslandGap:F0} px";
    }

    private void CommitRuleFromControls(bool debounce = true)
    {
        if (_suppressUiEvents)
        {
            return;
        }

        DynamicStateId target = _selectedState;
        bool isEnabled = RuleEnabledSwitch.IsOn;

        AppStateService.Current.UpdateConfig(cfg =>
        {
            var existing = cfg.GetState(target);
            var mat = existing.Material.Saturation > 0f || existing.Enabled != 0 ? existing.Material : cfg.BaseMaterial;
            var lay = existing.Layout.CustomThicknessPx > 0f || existing.Enabled != 0 ? existing.Layout : cfg.BaseLayout;

            mat.Material = (uint)Math.Max(0, RuleMaterialCombo.SelectedIndex);
            mat.PreferredTier = (uint)Math.Max(0, RuleTierCombo.SelectedIndex);
            mat.Refraction = (float)RuleRefractionSlider.Value;
            mat.Blur = (float)RuleBlurSlider.Value;
            mat.TintOpacity = (float)RuleTintOpacitySlider.Value;
            mat.SpecularIntensity = (float)RuleSpecularSlider.Value;
            mat.RimDarkening = (float)RuleRimSlider.Value;
            mat.AeroReflections = RuleAeroSwitch.IsOn ? 1u : 0u;

            lay.Mode = (uint)Math.Max(0, RuleLayoutModeCombo.SelectedIndex);
            lay.SizeMode = (uint)Math.Max(0, RuleSizeModeCombo.SelectedIndex);
            lay.OuterMarginEdge = (float)RuleOuterMarginSlider.Value;
            lay.IslandGap = (float)RuleIslandGapSlider.Value;
            lay.ClickThroughBetweenIslands = RuleClickThroughSwitch.IsOn ? 1u : 0u;
            lay.FittsEdgeExtend = RuleFittsSwitch.IsOn ? 1u : 0u;

            var updated = new StateRuleOverride
            {
                Enabled = isEnabled ? 1u : 0u,
                Material = mat,
                Layout = lay
            };
            cfg.SetState(target, in updated);
            return cfg;
        }, debouncePush: debounce);
    }

    private void StatesListView_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (StatesListView.SelectedIndex >= 0 && StatesListView.SelectedIndex < RoundlyProtocol.DynamicStateCount)
        {
            _selectedState = (DynamicStateId)StatesListView.SelectedIndex;
            LoadSelectedStateEditor();
        }
    }

    private void RuleEnabledSwitch_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents)
        {
            return;
        }
        bool enabled = RuleEnabledSwitch.IsOn;
        RuleMaterialCard.Opacity = enabled ? 1.0 : 0.55;
        RuleLayoutCard.Opacity = enabled ? 1.0 : 0.55;
        CommitRuleFromControls(debounce: false);
    }

    private void RuleControl_Changed(object sender, SelectionChangedEventArgs e)
    {
        CommitRuleFromControls(debounce: false);
    }

    private void RuleSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        CommitRuleFromControls(debounce: true);
    }

    private void RuleToggle_Toggled(object sender, RoutedEventArgs e)
    {
        CommitRuleFromControls(debounce: false);
    }

    private void CopyFromBaseButton_Click(object sender, RoutedEventArgs e)
    {
        DynamicStateId target = _selectedState;
        AppStateService.Current.UpdateConfig(cfg =>
        {
            var copied = new StateRuleOverride
            {
                Enabled = 1u,
                Material = cfg.BaseMaterial,
                Layout = cfg.BaseLayout
            };
            cfg.SetState(target, in copied);
            return cfg;
        }, debouncePush: false);
    }

    private void ResetRuleButton_Click(object sender, RoutedEventArgs e)
    {
        DynamicStateId target = _selectedState;
        AppStateService.Current.UpdateConfig(cfg =>
        {
            var cleared = new StateRuleOverride
            {
                Enabled = 0u,
                Material = cfg.BaseMaterial,
                Layout = cfg.BaseLayout
            };
            cfg.SetState(target, in cleared);
            return cfg;
        }, debouncePush: false);
    }
}

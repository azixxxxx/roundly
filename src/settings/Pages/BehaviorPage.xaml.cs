using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Globalization;
using System.Runtime.CompilerServices;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Navigation;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;
using Roundly.Settings.Services;
using Windows.UI;

namespace Roundly.Settings.Pages;

public sealed class DynamicStateItemViewModel : INotifyPropertyChanged
{
    private static readonly SolidColorBrush s_onPillBrush = new(Color.FromArgb(255, 2, 132, 199));
    private static readonly SolidColorBrush s_offPillBrush = new(Color.FromArgb(255, 43, 53, 72));
    private static readonly SolidColorBrush s_onTextBrush = new(Color.FromArgb(255, 255, 255, 255));
    private static readonly SolidColorBrush s_offTextBrush = new(Color.FromArgb(255, 226, 234, 246));

    private bool _enabled;
    private string _summary = StringsService.Get("Rules_InheritsBase");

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

    public string StatusText => StringsService.Get(_enabled ? "Rules_StatusOn" : "Rules_StatusBase");
    public Brush StatusPillBrush => _enabled ? s_onPillBrush : s_offPillBrush;
    public Brush StatusTextBrush => _enabled ? s_onTextBrush : s_offTextBrush;

    public event PropertyChangedEventHandler? PropertyChanged;

    private void OnPropertyChanged([CallerMemberName] string? propertyName = null)
        => PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(propertyName));
}

public sealed partial class BehaviorPage : Page
{
    public ObservableCollection<DynamicStateItemViewModel> StateItems { get; } = new();

    private DynamicStateId _selectedState = DynamicStateId.MaximizedWindow;
    private bool _suppressUiEvents = true;
    private bool _eventsAttached;

    public BehaviorPage()
    {
        InitializeComponent();
        for (int i = 0; i < RoundlyProtocol.DynamicStateCount; i++)
        {
            StateItems.Add(new DynamicStateItemViewModel((DynamicStateId)i));
        }

        Loaded += BehaviorPage_Loaded;
        Unloaded += BehaviorPage_Unloaded;
    }

    private void BehaviorPage_Loaded(object sender, RoutedEventArgs e)
    {
        _suppressUiEvents = true;
        if (!_eventsAttached)
        {
            AppStateService.Current.ConfigChanged += OnConfigChanged;
            _eventsAttached = true;
        }
        RefreshQuickCards();
        RefreshListSummaries();
        StatesListView.SelectedIndex = (int)_selectedState;
        LoadSelectedStateEditor();
    }

    private void BehaviorPage_Unloaded(object sender, RoutedEventArgs e)
    {
        if (_eventsAttached)
        {
            AppStateService.Current.ConfigChanged -= OnConfigChanged;
            _eventsAttached = false;
        }
    }

    protected override void OnNavigatedTo(NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        if (IsLoaded)
        {
            RefreshQuickCards();
            RefreshListSummaries();
            LoadSelectedStateEditor();
        }
    }

    private void OnConfigChanged()
    {
        DispatcherQueue.TryEnqueue(() =>
        {
            RefreshQuickCards();
            RefreshListSummaries();
            LoadSelectedStateEditor();
        });
    }

    private static bool IsRuleUninitialized(in StateRuleOverride r)
        => r.Enabled == 0 &&
           r.Material.Saturation <= 0.01f &&
           r.Material.TintOpacity <= 0.001f &&
           r.Layout.CustomThicknessPx <= 0.01f;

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

    private void RefreshQuickCards()
    {
        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        bool prevSuppress = _suppressUiEvents;
        _suppressUiEvents = true;
        try
        {
            MaximizedQuickSwitch.IsOn = cfg.GetState(DynamicStateId.MaximizedWindow).Enabled != 0;
            BatteryQuickSwitch.IsOn = cfg.GetState(DynamicStateId.BatterySaver).Enabled != 0;
            StartOpenQuickSwitch.IsOn = cfg.GetState(DynamicStateId.StartOpen).Enabled != 0;
            FullscreenQuickSwitch.IsOn = cfg.GetState(DynamicStateId.FullscreenApp).Enabled != 0;
        }
        finally
        {
            _suppressUiEvents = prevSuppress;
        }
    }

    private void RefreshListSummaries()
    {
        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        for (int i = 0; i < StateItems.Count; i++)
        {
            StateRuleOverride st = cfg.GetState((DynamicStateId)i);
            DynamicStateItemViewModel item = StateItems[i];
            item.Enabled = st.Enabled != 0;
            item.Summary = st.Enabled != 0
                ? $"{PresetCatalog.GetMaterialDisplayName((MaterialKind)st.Material.Material)} | {PresetCatalog.GetLayoutModeDisplayName((LayoutMode)st.Layout.Mode)}"
                : StringsService.Get("Rules_UsesBaseSettings");
        }
    }

    private void LoadSelectedStateEditor()
    {
        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        StateRuleOverride rule = cfg.GetState(_selectedState);

        _suppressUiEvents = true;
        try
        {
            SelectedStateTitle.Text = PresetCatalog.GetDynamicStateDisplayName(_selectedState);
            SelectedStateDesc.Text = PresetCatalog.GetDynamicStateDescription(_selectedState);

            bool enabled = rule.Enabled != 0;
            RuleEnabledSwitch.IsOn = enabled;
            RuleMaterialCard.Opacity = enabled ? 1.0 : 0.55;
            RuleLayoutCard.Opacity = enabled ? 1.0 : 0.55;

            bool uninit = IsRuleUninitialized(in rule);
            GlassMaterialParams mat = !uninit ? rule.Material : cfg.BaseMaterial;
            LayoutGeometryParams lay = !uninit ? rule.Layout : cfg.BaseLayout;

            SelectComboByTag(RuleMaterialCombo, NormalizeUiMaterialValue(mat.Material));
            uint uiTier = (mat.PreferredTier >= (uint)RenderTier.T3_LiveExact)
                ? (uint)RenderTier.Auto
                : mat.PreferredTier;
            SelectComboByTag(RuleTierCombo, uiTier);

            RuleRefractionSlider.Value = Math.Clamp(mat.Refraction, 0f, 40f);
            RuleBlurSlider.Value = Math.Clamp(mat.Blur, 0f, 32f);
            RuleTintOpacitySlider.Value = Math.Clamp(mat.TintOpacity, 0f, 1f);
            RuleSpecularSlider.Value = Math.Clamp(mat.SpecularIntensity, 0f, 1f);
            RuleRimSlider.Value = Math.Clamp(mat.RimDarkening, 0f, 1f);

            SelectComboByTag(RuleLayoutModeCombo, lay.Mode);
            SelectComboByTag(RuleSizeModeCombo, lay.SizeMode);
            RuleOuterMarginSlider.Value = Math.Clamp(lay.OuterMarginEdge, 0f, 24f);
            RuleOuterMarginEndsSlider.Value = Math.Clamp(lay.OuterMarginEnds, 0f, 64f);
            RuleIslandGapSlider.Value = Math.Clamp(lay.IslandGap, 0f, 32f);
            RuleClickThroughSwitch.IsOn = lay.ClickThroughBetweenIslands != 0;
            RuleClickThroughIconsSwitch.IsOn = lay.ClickThroughBetweenIcons != 0;
            RuleFittsSwitch.IsOn = lay.FittsEdgeExtend != 0;

            RuleRefractionText.Text = $"{mat.Refraction:F1}";
            RuleBlurText.Text = $"{mat.Blur:F1}";
            RuleTintOpacityText.Text = $"{mat.TintOpacity:P0}";
            RuleSpecularText.Text = $"{mat.SpecularIntensity:F2}";
            RuleRimText.Text = $"{mat.RimDarkening:P0}";
            RuleOuterMarginText.Text = $"{lay.OuterMarginEdge:F0} px";
            RuleOuterMarginEndsText.Text = $"{lay.OuterMarginEnds:F0} px";
            RuleIslandGapText.Text = $"{lay.IslandGap:F0} px";
        }
        finally
        {
            _suppressUiEvents = false;
        }
    }

    private void QuickScenarioSwitch_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not ToggleSwitch sw || sw.Tag is null) return;
        if (!int.TryParse(sw.Tag.ToString(), CultureInfo.InvariantCulture, out int rawState)) return;
        var stateId = (DynamicStateId)Math.Clamp(rawState, 0, RoundlyProtocol.DynamicStateCount - 1);
        bool on = sw.IsOn;

        AppStateService.Current.UpdateConfig(cfg =>
        {
            StateRuleOverride existing = cfg.GetState(stateId);
            if (on && IsRuleUninitialized(in existing))
            {
                existing = MakeDefaultScenarioRule(stateId, in cfg);
            }
            else
            {
                if (IsRuleUninitialized(in existing))
                {
                    existing.Layout = cfg.BaseLayout;
                    existing.Material = cfg.BaseMaterial;
                }
                existing.Enabled = on ? 1u : 0u;
            }
            existing.Layout.StyleTrayOverflow = 0u;
            existing.Material.AeroReflections &= ~1u;
            cfg.SetState(stateId, in existing);
            return cfg;
        }, debouncePush: false);
    }

    private static StateRuleOverride MakeDefaultScenarioRule(DynamicStateId stateId, in RoundlyConfigSnapshot cfg)
    {
        LayoutGeometryParams docked = PresetCatalog.MakeDefaultLayout(LayoutMode.Docked);
        docked.ClickThroughBetweenIslands = cfg.BaseLayout.ClickThroughBetweenIslands;
        docked.ClickThroughBetweenIcons = cfg.BaseLayout.ClickThroughBetweenIcons;
        docked.FittsEdgeExtend = cfg.BaseLayout.FittsEdgeExtend;
        docked.StyleTrayOverflow = 0u;

        LayoutGeometryParams baseLay = cfg.BaseLayout;
        baseLay.StyleTrayOverflow = 0u;

        return stateId switch
        {
            DynamicStateId.MaximizedWindow => new StateRuleOverride
            {
                Enabled = 1,
                Material = cfg.BaseMaterial,
                Layout = docked
            },
            DynamicStateId.BatterySaver => new StateRuleOverride
            {
                Enabled = 1,
                Material = PresetCatalog.MakeMaterialClear((uint)RenderTier.T0_Static),
                Layout = baseLay
            },
            DynamicStateId.FullscreenApp => new StateRuleOverride
            {
                Enabled = 1,
                Material = PresetCatalog.MakeMaterialClear((uint)RenderTier.T0_Static),
                Layout = baseLay
            },
            _ => new StateRuleOverride
            {
                Enabled = 1,
                Material = cfg.BaseMaterial,
                Layout = baseLay
            }
        };
    }

    private void CommitRuleFromControls(bool debounce = true)
    {
        if (_suppressUiEvents || !IsLoaded)
        {
            return;
        }

        DynamicStateId target = _selectedState;
        bool isEnabled = RuleEnabledSwitch.IsOn;
        uint matKind = GetSelectedComboTag(RuleMaterialCombo, (uint)MaterialKind.Acrylic);
        uint tier = GetSelectedComboTag(RuleTierCombo, (uint)RenderTier.Auto);
        if (tier >= (uint)RenderTier.T3_LiveExact)
        {
            tier = (uint)RenderTier.Auto;
        }
        uint layMode = GetSelectedComboTag(RuleLayoutModeCombo, (uint)LayoutMode.Docked);
        uint sizeMode = GetSelectedComboTag(RuleSizeModeCombo, (uint)TaskbarSizeMode.Standard);

        AppStateService.Current.UpdateConfig(cfg =>
        {
            StateRuleOverride existing = cfg.GetState(target);
            bool uninit = IsRuleUninitialized(in existing);
            GlassMaterialParams mat = !uninit ? existing.Material : cfg.BaseMaterial;
            LayoutGeometryParams lay = !uninit ? existing.Layout : cfg.BaseLayout;

            mat.Material = matKind;
            mat.PreferredTier = tier;
            mat.Refraction = (float)RuleRefractionSlider.Value;
            mat.Blur = (float)RuleBlurSlider.Value;
            mat.TintOpacity = (float)RuleTintOpacitySlider.Value;
            mat.SpecularIntensity = (float)RuleSpecularSlider.Value;
            mat.RimDarkening = (float)RuleRimSlider.Value;
            mat.AeroReflections &= ~1u;

            lay.Mode = layMode;
            lay.SizeMode = sizeMode;
            lay.OuterMarginEdge = (float)RuleOuterMarginSlider.Value;
            lay.OuterMarginEnds = (float)RuleOuterMarginEndsSlider.Value;
            lay.IslandGap = (float)RuleIslandGapSlider.Value;
            lay.ClickThroughBetweenIslands = RuleClickThroughSwitch.IsOn ? 1u : 0u;
            lay.ClickThroughBetweenIcons = RuleClickThroughIconsSwitch.IsOn ? 1u : 0u;
            lay.FittsEdgeExtend = RuleFittsSwitch.IsOn ? 1u : 0u;
            lay.StyleTrayOverflow = 0u;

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
        if (_suppressUiEvents || !IsLoaded) return;
        if (StatesListView.SelectedIndex >= 0 && StatesListView.SelectedIndex < RoundlyProtocol.DynamicStateCount)
        {
            _selectedState = (DynamicStateId)StatesListView.SelectedIndex;
            LoadSelectedStateEditor();
        }
    }

    private void RuleEnabledSwitch_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        bool enabled = RuleEnabledSwitch.IsOn;
        RuleMaterialCard.Opacity = enabled ? 1.0 : 0.55;
        RuleLayoutCard.Opacity = enabled ? 1.0 : 0.55;
        CommitRuleFromControls(debounce: false);
    }

    private void RuleControl_Changed(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        CommitRuleFromControls(debounce: false);
    }

    private void RuleSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        CommitRuleFromControls(debounce: true);
    }

    private void RuleToggle_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        CommitRuleFromControls(debounce: false);
    }

    private void CopyFromBaseButton_Click(object sender, RoutedEventArgs e)
    {
        DynamicStateId target = _selectedState;
        AppStateService.Current.UpdateConfig(cfg =>
        {
            LayoutGeometryParams lay = cfg.BaseLayout;
            lay.StyleTrayOverflow = 0u;
            GlassMaterialParams mat = cfg.BaseMaterial;
            mat.AeroReflections &= ~1u;
            var copied = new StateRuleOverride
            {
                Enabled = 1u,
                Material = mat,
                Layout = lay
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
            LayoutGeometryParams lay = cfg.BaseLayout;
            lay.StyleTrayOverflow = 0u;
            GlassMaterialParams mat = cfg.BaseMaterial;
            mat.AeroReflections &= ~1u;
            var cleared = new StateRuleOverride
            {
                Enabled = 0u,
                Material = mat,
                Layout = lay
            };
            cfg.SetState(target, in cleared);
            return cfg;
        }, debouncePush: false);
    }
}

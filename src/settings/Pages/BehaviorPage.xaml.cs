using System.Globalization;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Navigation;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;
using Roundly.Settings.Services;

namespace Roundly.Settings.Pages;

public sealed partial class BehaviorPage : Page
{
    public static DynamicStateId[] PriorityOrderedStates => DynamicStatePriorityOrder.OrderedStates;

    private readonly record struct RuleCardBinding(
        DynamicStateId StateId,
        ToggleSwitch Toggle,
        Grid OptionsPanel,
        ComboBox MaterialCombo,
        ComboBox ShapeCombo,
        Border NowBadge);

    private RuleCardBinding[] _cards = [];
    private bool _suppressUiEvents = true;
    private bool _eventsAttached;

    public BehaviorPage()
    {
        InitializeComponent();
        _cards =
        [
            new(DynamicStateId.MaximizedWindow, RuleMaxSwitch, RuleMaxOptions, RuleMaxMaterialCombo, RuleMaxShapeCombo, RuleNowMax),
            new(DynamicStateId.FullscreenApp, RuleFullscreenSwitch, RuleFullscreenOptions, RuleFullscreenMaterialCombo, RuleFullscreenShapeCombo, RuleNowFullscreen),
            new(DynamicStateId.BatterySaver, RuleBatterySwitch, RuleBatteryOptions, RuleBatteryMaterialCombo, RuleBatteryShapeCombo, RuleNowBattery),
            new(DynamicStateId.StartOpen, RuleStartSwitch, RuleStartOptions, RuleStartMaterialCombo, RuleStartShapeCombo, RuleNowStart)
        ];

        AutomationProperties.SetName(RuleMaxSwitch, StringsService.Get("BehaviorMaxTitle.Text"));
        AutomationProperties.SetName(RuleFullscreenSwitch, StringsService.Get("BehaviorFullscreenTitle.Text"));
        AutomationProperties.SetName(RuleBatterySwitch, StringsService.Get("BehaviorBatteryTitle.Text"));
        AutomationProperties.SetName(RuleStartSwitch, StringsService.Get("BehaviorStartTitle.Text"));

        Loaded += BehaviorPage_Loaded;
        Unloaded += BehaviorPage_Unloaded;
    }

    private void BehaviorPage_Loaded(object sender, RoutedEventArgs e)
    {
        if (!_eventsAttached)
        {
            AppStateService.Current.ConfigChanged += OnStateOrConfigChanged;
            AppStateService.Current.StatusChanged += OnStateOrConfigChanged;
            _eventsAttached = true;
        }

        RefreshAllCards();
        _suppressUiEvents = false;
    }

    private void BehaviorPage_Unloaded(object sender, RoutedEventArgs e)
    {
        if (_eventsAttached)
        {
            AppStateService.Current.ConfigChanged -= OnStateOrConfigChanged;
            AppStateService.Current.StatusChanged -= OnStateOrConfigChanged;
            _eventsAttached = false;
        }
    }

    protected override void OnNavigatedTo(NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        if (IsLoaded)
        {
            RefreshAllCards();
        }
    }

    private void OnStateOrConfigChanged()
    {
        DispatcherQueue.TryEnqueue(() =>
        {
            if (!IsLoaded) return;
            RefreshAllCards();
        });
    }

    internal static bool IsRuleUninitialized(in StateRuleOverride r)
        => r.Enabled == 0 &&
           r.Material.Saturation <= 0.01f &&
           r.Material.TintOpacity <= 0.001f &&
           r.Layout.CustomThicknessPx <= 0.01f;

    internal static StateRuleOverride ResolveRuleForCard(in RoundlyConfigSnapshot cfg, DynamicStateId stateId)
    {
        StateRuleOverride rule = cfg.GetState(stateId);
        if (stateId == DynamicStateId.StartOpen)
        {
            StateRuleOverride searchRule = cfg.GetState(DynamicStateId.SearchOpen);
            if ((rule.Enabled == 0u && searchRule.Enabled != 0u) ||
                (IsRuleUninitialized(in rule) && !IsRuleUninitialized(in searchRule)))
            {
                return searchRule;
            }
        }
        return rule;
    }

    internal static RoundlyConfigSnapshot ApplyRuleToggle(
        in RoundlyConfigSnapshot current,
        DynamicStateId stateId,
        bool enabled)
    {
        RoundlyConfigSnapshot cfg = current;
        StateRuleOverride existing = ResolveRuleForCard(in cfg, stateId);
        if (enabled && IsRuleUninitialized(in existing))
        {
            existing = AppStateService.MakeDefaultScenarioRule(stateId, in cfg);
        }
        else
        {
            if (IsRuleUninitialized(in existing))
            {
                existing.Layout = cfg.BaseLayout;
                existing.Material = cfg.BaseMaterial;
            }
            existing.Enabled = enabled ? 1u : 0u;
        }
        existing.Layout.StyleTrayOverflow = 0u;
        existing.Material.AeroReflections &= ~1u;
        WriteRuleWithMirror(ref cfg, stateId, in existing);
        return cfg;
    }

    internal static RoundlyConfigSnapshot ApplyRuleMaterialSelection(
        in RoundlyConfigSnapshot current,
        DynamicStateId stateId,
        MaterialKind matKind)
    {
        RoundlyConfigSnapshot cfg = current;
        StateRuleOverride existing = ResolveRuleForCard(in cfg, stateId);
        if (IsRuleUninitialized(in existing))
        {
            existing.Layout = cfg.BaseLayout;
            existing.Material = cfg.BaseMaterial;
        }

        uint prevTier = existing.Material.PreferredTier;
        GlassMaterialParams nextMat = PresetCatalog.MakeDefaultMaterial(matKind);
        nextMat.PreferredTier = prevTier;
        nextMat.AeroReflections &= ~1u;

        existing.Material = nextMat;
        existing.Layout.StyleTrayOverflow = 0u;
        WriteRuleWithMirror(ref cfg, stateId, in existing);
        return cfg;
    }

    internal static RoundlyConfigSnapshot ApplyRuleShapeSelection(
        in RoundlyConfigSnapshot current,
        DynamicStateId stateId,
        LayoutMode layMode)
    {
        RoundlyConfigSnapshot cfg = current;
        StateRuleOverride existing = ResolveRuleForCard(in cfg, stateId);
        if (IsRuleUninitialized(in existing))
        {
            existing.Layout = cfg.BaseLayout;
            existing.Material = cfg.BaseMaterial;
        }

        LayoutGeometryParams prevLay = existing.Layout;
        LayoutGeometryParams nextLay = PresetCatalog.MakeDefaultLayout(layMode);
        nextLay.SizeMode = prevLay.SizeMode;
        nextLay.CustomThicknessPx = prevLay.CustomThicknessPx;
        nextLay.ClickThroughBetweenIslands = prevLay.ClickThroughBetweenIslands;
        nextLay.ClickThroughBetweenIcons = prevLay.ClickThroughBetweenIcons;
        nextLay.FittsEdgeExtend = prevLay.FittsEdgeExtend;
        nextLay.StyleTrayOverflow = 0u;

        existing.Layout = nextLay;
        existing.Material.AeroReflections &= ~1u;
        WriteRuleWithMirror(ref cfg, stateId, in existing);
        return cfg;
    }

    private static uint NormalizeCardMaterialValue(uint materialVal) => (MaterialKind)materialVal switch
    {
        MaterialKind.LiquidGlassIos26 or MaterialKind.LiquidGlassIos27 => (uint)MaterialKind.LiquidGlassIos26,
        MaterialKind.Acrylic or MaterialKind.WindowsBlur or MaterialKind.Aero7 => (uint)MaterialKind.Acrylic,
        MaterialKind.MicaEmulated or MaterialKind.MicaAltEmulated => (uint)MaterialKind.MicaEmulated,
        MaterialKind.Solid => (uint)MaterialKind.Solid,
        MaterialKind.Clear => (uint)MaterialKind.Clear,
        _ => (uint)MaterialKind.LiquidGlassIos26
    };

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

    private void RefreshAllCards()
    {
        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        bool online = AppStateService.Current.IsDaemonOnline;
        RoundlyStatusSnapshot st = AppStateService.Current.GetStatus();

        bool prev = _suppressUiEvents;
        _suppressUiEvents = true;
        try
        {
            foreach (RuleCardBinding card in _cards)
            {
                StateRuleOverride rule = ResolveRuleForCard(in cfg, card.StateId);
                bool enabled = rule.Enabled != 0;
                card.Toggle.IsOn = enabled;
                card.OptionsPanel.Visibility = enabled ? Visibility.Visible : Visibility.Collapsed;

                bool isNow = online && (
                    st.ActiveState == (uint)card.StateId ||
                    (card.StateId == DynamicStateId.StartOpen && st.ActiveState == (uint)DynamicStateId.SearchOpen));
                card.NowBadge.Visibility = isNow ? Visibility.Visible : Visibility.Collapsed;

                bool uninit = IsRuleUninitialized(in rule);
                GlassMaterialParams mat = !uninit ? rule.Material : cfg.BaseMaterial;
                LayoutGeometryParams lay = !uninit ? rule.Layout : cfg.BaseLayout;

                SelectComboByTag(card.MaterialCombo, NormalizeCardMaterialValue(mat.Material));
                SelectComboByTag(card.ShapeCombo, lay.Mode);
            }
        }
        finally
        {
            _suppressUiEvents = prev;
        }
    }

    private static bool TryParseStateTag(object? tagObj, out DynamicStateId stateId)
    {
        stateId = default;
        if (tagObj is null) return false;
        if (uint.TryParse(tagObj.ToString(), NumberStyles.Integer, CultureInfo.InvariantCulture, out uint raw) &&
            raw < (uint)DynamicStateId.Count)
        {
            stateId = (DynamicStateId)raw;
            return true;
        }
        return false;
    }

    private static void WriteRuleWithMirror(ref RoundlyConfigSnapshot cfg, DynamicStateId stateId, in StateRuleOverride rule)
    {
        cfg.SetState(stateId, in rule);
        if (stateId == DynamicStateId.StartOpen)
        {
            cfg.SetState(DynamicStateId.SearchOpen, in rule);
        }
    }

    private void RuleSwitch_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not ToggleSwitch sw) return;
        if (!TryParseStateTag(sw.Tag, out DynamicStateId stateId)) return;

        bool on = sw.IsOn;
        AppStateService.Current.UpdateConfig(
            cfg => ApplyRuleToggle(in cfg, stateId, on),
            debouncePush: false);
    }

    private void RuleMaterialCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not ComboBox combo) return;
        if (!TryParseStateTag(combo.Tag, out DynamicStateId stateId)) return;

        var matKind = (MaterialKind)GetSelectedComboTag(combo, (uint)MaterialKind.Acrylic);
        AppStateService.Current.UpdateConfig(
            cfg => ApplyRuleMaterialSelection(in cfg, stateId, matKind),
            debouncePush: false);
    }

    private void RuleShapeCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not ComboBox combo) return;
        if (!TryParseStateTag(combo.Tag, out DynamicStateId stateId)) return;

        var layMode = (LayoutMode)GetSelectedComboTag(combo, (uint)LayoutMode.Docked);
        AppStateService.Current.UpdateConfig(
            cfg => ApplyRuleShapeSelection(in cfg, stateId, layMode),
            debouncePush: false);
    }
}

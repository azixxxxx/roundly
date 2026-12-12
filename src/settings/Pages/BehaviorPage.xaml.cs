using System.Globalization;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Navigation;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;
using Roundly.Settings.Services;
using Windows.UI;

namespace Roundly.Settings.Pages;

public sealed partial class BehaviorPage : Page
{
    public static DynamicStateId[] PriorityOrderedStates => DynamicStatePriorityOrder.OrderedStates;

    private static readonly SolidColorBrush s_nowPillBrush = new(Color.FromArgb(44, 76, 194, 255));
    private static readonly SolidColorBrush s_nowPillBorderBrush = new(Color.FromArgb(140, 76, 194, 255));
    private static readonly SolidColorBrush s_nowTextBrush = new(Color.FromArgb(255, 76, 194, 255));

    private sealed class RuleRowVisual
    {
        public required DynamicStateId StateId { get; init; }
        public required Border NowBadge { get; init; }
        public required TextBlock SummaryText { get; init; }
        public required ToggleSwitch EnableSwitch { get; init; }
        public required FontIcon ChevronIcon { get; init; }
        public required Grid EditorHost { get; init; }
    }

    private readonly List<RuleRowVisual> _rows = new();
    private DynamicStateId? _expandedState;
    private bool _isNarrowEditor;
    private bool _suppressUiEvents = true;
    private bool _eventsAttached;

    public BehaviorPage()
    {
        InitializeComponent();
        BuildPriorityRows();
        Loaded += BehaviorPage_Loaded;
        Unloaded += BehaviorPage_Unloaded;
    }

    private static string GetStateIconGlyph(DynamicStateId id) => id switch
    {
        DynamicStateId.FullscreenApp => "\uE740",
        DynamicStateId.BatterySaver => "\uEBB8",
        DynamicStateId.StartOpen => "\uE77B",
        DynamicStateId.SearchOpen => "\uE721",
        DynamicStateId.MaximizedWindow => "\uE922",
        DynamicStateId.VisibleWindow => "\uE737",
        _ => "\uE7F4"
    };

    private void BuildPriorityRows()
    {
        RulesListStack.Children.Clear();
        _rows.Clear();

        DynamicStateId[] states = PriorityOrderedStates;
        string nowLabel = StringsService.Get("Behavior_NowBadge");
        string expandLabel = StringsService.Get("Behavior_ExpandRuleTooltip");

        for (int i = 0; i < states.Length; i++)
        {
            DynamicStateId id = states[i];

            if (i > 0)
            {
                RulesListStack.Children.Add(new Border
                {
                    Height = 1,
                    Background = (Brush)Application.Current.Resources["RoundlySubtleDividerBrush"]
                });
            }

            var rowContainer = new StackPanel();
            var headerGrid = new Grid
            {
                Padding = new Thickness(18, 12, 14, 12),
                ColumnSpacing = 12,
                MinHeight = 52
            };
            headerGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(18) });
            headerGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            headerGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            headerGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            headerGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            headerGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

            var indexLabel = new TextBlock
            {
                Text = (i + 1).ToString(CultureInfo.InvariantCulture),
                FontSize = 12,
                VerticalAlignment = VerticalAlignment.Center,
                HorizontalAlignment = HorizontalAlignment.Center,
                Foreground = (Brush)Application.Current.Resources["TextFillColorSecondaryBrush"]
            };
            Grid.SetColumn(indexLabel, 0);

            var icon = new FontIcon
            {
                Glyph = GetStateIconGlyph(id),
                FontSize = 16,
                VerticalAlignment = VerticalAlignment.Center,
                Foreground = (Brush)Application.Current.Resources["TextFillColorSecondaryBrush"]
            };
            Grid.SetColumn(icon, 1);

            var titlePanel = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 8,
                VerticalAlignment = VerticalAlignment.Center
            };
            string displayTitle = PresetCatalog.GetDynamicStateDisplayName(id);
            var titleBlock = new TextBlock
            {
                Text = displayTitle,
                FontSize = 14,
                FontWeight = Microsoft.UI.Text.FontWeights.SemiBold,
                TextTrimming = TextTrimming.CharacterEllipsis,
                VerticalAlignment = VerticalAlignment.Center
            };
            ToolTipService.SetToolTip(titleBlock, PresetCatalog.GetDynamicStateDescription(id));

            var nowBadge = new Border
            {
                Padding = new Thickness(7, 2, 7, 2),
                CornerRadius = new CornerRadius(6),
                Background = s_nowPillBrush,
                BorderBrush = s_nowPillBorderBrush,
                BorderThickness = new Thickness(1),
                Visibility = Visibility.Collapsed,
                VerticalAlignment = VerticalAlignment.Center,
                Child = new TextBlock
                {
                    Text = nowLabel,
                    FontSize = 11,
                    FontWeight = Microsoft.UI.Text.FontWeights.SemiBold,
                    Foreground = s_nowTextBrush
                }
            };
            titlePanel.Children.Add(titleBlock);
            titlePanel.Children.Add(nowBadge);
            Grid.SetColumn(titlePanel, 2);

            var summaryBlock = new TextBlock
            {
                FontSize = 12,
                VerticalAlignment = VerticalAlignment.Center,
                TextTrimming = TextTrimming.CharacterEllipsis,
                MaxWidth = 240,
                Foreground = (Brush)Application.Current.Resources["TextFillColorSecondaryBrush"]
            };
            Grid.SetColumn(summaryBlock, 3);

            var toggle = new ToggleSwitch
            {
                Tag = id,
                OnContent = string.Empty,
                OffContent = string.Empty,
                MinWidth = 44,
                Margin = new Thickness(4, 0, -4, 0),
                VerticalAlignment = VerticalAlignment.Center
            };
            AutomationProperties.SetName(toggle, displayTitle);
            AutomationProperties.SetAutomationId(toggle, $"RuleToggle_{id}");
            toggle.Toggled += RowToggleSwitch_Toggled;
            Grid.SetColumn(toggle, 4);

            var chevronIcon = new FontIcon
            {
                Glyph = "\uE70D",
                FontSize = 12,
                Foreground = (Brush)Application.Current.Resources["TextFillColorSecondaryBrush"]
            };
            var expandBtn = new Button
            {
                Tag = id,
                Width = 32,
                Height = 32,
                Padding = new Thickness(0),
                CornerRadius = new CornerRadius(6),
                Background = new SolidColorBrush(Color.FromArgb(0, 0, 0, 0)),
                BorderThickness = new Thickness(0),
                VerticalAlignment = VerticalAlignment.Center,
                Content = chevronIcon
            };
            ToolTipService.SetToolTip(expandBtn, expandLabel);
            AutomationProperties.SetName(expandBtn, $"{displayTitle}: {expandLabel}");
            AutomationProperties.SetAutomationId(expandBtn, $"RuleExpand_{id}");
            expandBtn.Click += RowExpandButton_Click;
            Grid.SetColumn(expandBtn, 5);

            headerGrid.Children.Add(indexLabel);
            headerGrid.Children.Add(icon);
            headerGrid.Children.Add(titlePanel);
            headerGrid.Children.Add(summaryBlock);
            headerGrid.Children.Add(toggle);
            headerGrid.Children.Add(expandBtn);

            var editorHost = new Grid();
            rowContainer.Children.Add(headerGrid);
            rowContainer.Children.Add(editorHost);
            RulesListStack.Children.Add(rowContainer);

            _rows.Add(new RuleRowVisual
            {
                StateId = id,
                NowBadge = nowBadge,
                SummaryText = summaryBlock,
                EnableSwitch = toggle,
                ChevronIcon = chevronIcon,
                EditorHost = editorHost
            });
        }
    }

    private void BehaviorPage_Loaded(object sender, RoutedEventArgs e)
    {
        if (!_eventsAttached)
        {
            AppStateService.Current.ConfigChanged += OnStateOrConfigChanged;
            AppStateService.Current.StatusChanged += OnStateOrConfigChanged;
            _eventsAttached = true;
        }

        ApplyResponsiveEditorLayout(BehaviorRootPanel.ActualWidth);
        RefreshAllRows();
        if (_expandedState.HasValue)
        {
            AttachInlineEditorTo(_expandedState.Value);
            LoadExpandedRuleEditor();
        }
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
            RefreshAllRows();
            if (_expandedState.HasValue)
            {
                LoadExpandedRuleEditor();
            }
        }
    }

    private void BehaviorRootPanel_SizeChanged(object sender, SizeChangedEventArgs e)
    {
        ApplyResponsiveEditorLayout(e.NewSize.Width);
    }

    private void ApplyResponsiveEditorLayout(double width)
    {
        if (width < 32) return;
        bool narrow = width < 760.0;
        if (narrow == _isNarrowEditor) return;
        _isNarrowEditor = narrow;

        if (narrow)
        {
            RuleComboCol2.Width = new GridLength(0, GridUnitType.Pixel);
            RuleComboCol3.Width = new GridLength(0, GridUnitType.Pixel);
            Grid.SetRow(RuleMatComboGroup, 0);
            Grid.SetColumn(RuleMatComboGroup, 0);
            Grid.SetRow(RuleTierComboGroup, 0);
            Grid.SetColumn(RuleTierComboGroup, 1);
            Grid.SetRow(RuleModeComboGroup, 1);
            Grid.SetColumn(RuleModeComboGroup, 0);
            Grid.SetRow(RuleSizeComboGroup, 1);
            Grid.SetColumn(RuleSizeComboGroup, 1);

            RuleSubExpCol1.Width = new GridLength(0, GridUnitType.Pixel);
            Grid.SetRow(RuleMaterialOpticsExpander, 0);
            Grid.SetColumn(RuleMaterialOpticsExpander, 0);
            Grid.SetRow(RuleGeometryClicksExpander, 1);
            Grid.SetColumn(RuleGeometryClicksExpander, 0);
        }
        else
        {
            RuleComboCol2.Width = new GridLength(1, GridUnitType.Star);
            RuleComboCol3.Width = new GridLength(1, GridUnitType.Star);
            Grid.SetRow(RuleMatComboGroup, 0);
            Grid.SetColumn(RuleMatComboGroup, 0);
            Grid.SetRow(RuleTierComboGroup, 0);
            Grid.SetColumn(RuleTierComboGroup, 1);
            Grid.SetRow(RuleModeComboGroup, 0);
            Grid.SetColumn(RuleModeComboGroup, 2);
            Grid.SetRow(RuleSizeComboGroup, 0);
            Grid.SetColumn(RuleSizeComboGroup, 3);

            RuleSubExpCol1.Width = new GridLength(1, GridUnitType.Star);
            Grid.SetRow(RuleMaterialOpticsExpander, 0);
            Grid.SetColumn(RuleMaterialOpticsExpander, 0);
            Grid.SetRow(RuleGeometryClicksExpander, 0);
            Grid.SetColumn(RuleGeometryClicksExpander, 1);
        }
    }

    private void OnStateOrConfigChanged()
    {
        DispatcherQueue.TryEnqueue(() =>
        {
            if (!IsLoaded) return;
            RefreshAllRows();
            if (_expandedState.HasValue)
            {
                LoadExpandedRuleEditor();
            }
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

    private void RefreshAllRows()
    {
        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        bool online = AppStateService.Current.IsDaemonOnline;
        RoundlyStatusSnapshot st = AppStateService.Current.GetStatus();

        bool prev = _suppressUiEvents;
        _suppressUiEvents = true;
        try
        {
            foreach (RuleRowVisual row in _rows)
            {
                StateRuleOverride rule = cfg.GetState(row.StateId);
                bool enabled = rule.Enabled != 0;
                row.EnableSwitch.IsOn = enabled;

                bool isNow = online && st.ActiveState == (uint)row.StateId;
                row.NowBadge.Visibility = isNow ? Visibility.Visible : Visibility.Collapsed;

                row.SummaryText.Text = enabled
                    ? $"{PresetCatalog.GetMaterialDisplayName((MaterialKind)rule.Material.Material)} · {PresetCatalog.GetLayoutModeDisplayName((LayoutMode)rule.Layout.Mode)}"
                    : StringsService.Get("Rules_UsesBaseSettings");

                bool isExpanded = _expandedState == row.StateId;
                row.ChevronIcon.Glyph = isExpanded ? "\uE70E" : "\uE70D";
            }
        }
        finally
        {
            _suppressUiEvents = prev;
        }
    }

    private void AttachInlineEditorTo(DynamicStateId targetState)
    {
        RuleRowVisual? targetRow = _rows.FirstOrDefault(r => r.StateId == targetState);
        if (targetRow is null)
        {
            return;
        }

        bool prev = _suppressUiEvents;
        _suppressUiEvents = true;
        try
        {
            if (InlineRuleEditorPanel.Parent is Panel oldParent)
            {
                oldParent.Children.Remove(InlineRuleEditorPanel);
            }
            InlineRuleEditorPanel.Visibility = Visibility.Visible;
            targetRow.EditorHost.Children.Add(InlineRuleEditorPanel);
        }
        finally
        {
            _suppressUiEvents = prev;
        }
    }

    private void DetachInlineEditor()
    {
        bool prev = _suppressUiEvents;
        _suppressUiEvents = true;
        try
        {
            if (InlineRuleEditorPanel.Parent is Panel oldParent)
            {
                oldParent.Children.Remove(InlineRuleEditorPanel);
            }
            InlineRuleEditorPanel.Visibility = Visibility.Collapsed;
            EditorStagingHost.Children.Add(InlineRuleEditorPanel);
        }
        finally
        {
            _suppressUiEvents = prev;
        }
    }

    private void LoadExpandedRuleEditor()
    {
        if (!_expandedState.HasValue) return;

        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        StateRuleOverride rule = cfg.GetState(_expandedState.Value);

        bool prev = _suppressUiEvents;
        _suppressUiEvents = true;
        try
        {
            bool enabled = rule.Enabled != 0;
            InlineRuleEditorPanel.Opacity = enabled ? 1.0 : 0.72;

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
            _suppressUiEvents = prev;
        }
    }

    private void RowExpandButton_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not Button btn || btn.Tag is not DynamicStateId clickedId) return;

        if (_expandedState == clickedId)
        {
            _expandedState = null;
            DetachInlineEditor();
            RefreshAllRows();
        }
        else
        {
            _expandedState = clickedId;
            AttachInlineEditorTo(clickedId);
            RefreshAllRows();
            LoadExpandedRuleEditor();
        }
        _suppressUiEvents = false;
    }

    private void RowToggleSwitch_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || sender is not ToggleSwitch sw || sw.Tag is not DynamicStateId stateId) return;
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
        docked.SizeMode = cfg.BaseLayout.SizeMode;
        docked.CustomThicknessPx = cfg.BaseLayout.CustomThicknessPx;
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
        if (_suppressUiEvents || !IsLoaded || !_expandedState.HasValue)
        {
            return;
        }

        DynamicStateId target = _expandedState.Value;
        uint matKind = GetSelectedComboTag(RuleMaterialCombo, (uint)MaterialKind.Acrylic);
        uint tier = GetSelectedComboTag(RuleTierCombo, (uint)RenderTier.Auto);
        if (tier >= (uint)RenderTier.T3_LiveExact)
        {
            tier = (uint)RenderTier.Auto;
        }
        uint layMode = GetSelectedComboTag(RuleLayoutModeCombo, (uint)LayoutMode.Docked);
        uint sizeMode = GetSelectedComboTag(RuleSizeModeCombo, (uint)TaskbarSizeMode.Standard);

        float refraction = (float)RuleRefractionSlider.Value;
        float blur = (float)RuleBlurSlider.Value;
        float tintOp = (float)RuleTintOpacitySlider.Value;
        float specular = (float)RuleSpecularSlider.Value;
        float rim = (float)RuleRimSlider.Value;
        float marginEdge = (float)RuleOuterMarginSlider.Value;
        float marginEnds = (float)RuleOuterMarginEndsSlider.Value;
        float islandGap = (float)RuleIslandGapSlider.Value;
        bool clickIslands = RuleClickThroughSwitch.IsOn;
        bool clickIcons = RuleClickThroughIconsSwitch.IsOn;
        bool fitts = RuleFittsSwitch.IsOn;

        AppStateService.Current.UpdateConfig(cfg =>
        {
            StateRuleOverride existing = cfg.GetState(target);
            bool uninit = IsRuleUninitialized(in existing);
            GlassMaterialParams mat = !uninit ? existing.Material : cfg.BaseMaterial;
            LayoutGeometryParams lay = !uninit ? existing.Layout : cfg.BaseLayout;

            mat.Material = matKind;
            mat.PreferredTier = tier;
            mat.Refraction = refraction;
            mat.Blur = blur;
            mat.TintOpacity = tintOp;
            mat.SpecularIntensity = specular;
            mat.RimDarkening = rim;
            mat.AeroReflections &= ~1u;

            lay.Mode = layMode;
            lay.SizeMode = sizeMode;
            lay.OuterMarginEdge = marginEdge;
            lay.OuterMarginEnds = marginEnds;
            lay.IslandGap = islandGap;
            lay.ClickThroughBetweenIslands = clickIslands ? 1u : 0u;
            lay.ClickThroughBetweenIcons = clickIcons ? 1u : 0u;
            lay.FittsEdgeExtend = fitts ? 1u : 0u;
            lay.StyleTrayOverflow = 0u;

            var updated = new StateRuleOverride
            {
                Enabled = existing.Enabled,
                Material = mat,
                Layout = lay
            };
            cfg.SetState(target, in updated);
            return cfg;
        }, debouncePush: debounce);
    }

    private void RuleControl_Changed(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        CommitRuleFromControls(debounce: false);
    }

    private void RuleSlider_ValueChanged(object sender, RangeBaseValueChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        RuleRefractionText.Text = $"{RuleRefractionSlider.Value:F1}";
        RuleBlurText.Text = $"{RuleBlurSlider.Value:F1}";
        RuleTintOpacityText.Text = $"{RuleTintOpacitySlider.Value:P0}";
        RuleSpecularText.Text = $"{RuleSpecularSlider.Value:F2}";
        RuleRimText.Text = $"{RuleRimSlider.Value:P0}";
        RuleOuterMarginText.Text = $"{RuleOuterMarginSlider.Value:F0} px";
        RuleOuterMarginEndsText.Text = $"{RuleOuterMarginEndsSlider.Value:F0} px";
        RuleIslandGapText.Text = $"{RuleIslandGapSlider.Value:F0} px";
        CommitRuleFromControls(debounce: true);
    }

    private void RuleToggle_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        CommitRuleFromControls(debounce: false);
    }

    private void CopyFromBaseButton_Click(object sender, RoutedEventArgs e)
    {
        if (!_expandedState.HasValue) return;
        DynamicStateId target = _expandedState.Value;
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
        if (!_expandedState.HasValue) return;
        DynamicStateId target = _expandedState.Value;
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

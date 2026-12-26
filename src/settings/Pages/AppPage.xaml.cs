using System.Globalization;
using System.Reflection;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Navigation;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;
using Roundly.Settings.Services;

namespace Roundly.Settings.Pages;

public sealed partial class AppPage : Page, IDisposable
{
    private DispatcherQueueTimer? _pollTimer;
    private bool _isNarrowDiagnostics;
    private bool _suppressUiEvents = true;
    private bool _eventsAttached;
    private bool _disposed;
    private int _autoStartGeneration;

    public AppPage()
    {
        InitializeComponent();
        LoadBrandLogo();
        AutomationProperties.SetName(AutoStartSwitch, StringsService.Get("AppStartupTitle.Text"));
        AutomationProperties.SetName(RenderTierCombo, StringsService.Get("MaterialTierLabel.Text"));
        Loaded += AppPage_Loaded;
        Unloaded += AppPage_Unloaded;
    }

    private void LoadBrandLogo()
    {
        ImageSource? logo = RoundlyBrandAssets.TryLoadLogoBitmap();
        if (logo is not null)
        {
            AboutLogoImage.Source = logo;
            AboutLogoImage.Visibility = Visibility.Visible;
            AboutLogoFallback.Visibility = Visibility.Collapsed;
        }
    }

    protected override void OnNavigatedTo(NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        if (!_disposed && _pollTimer != null && !_pollTimer.IsRunning)
        {
            _pollTimer.Start();
            _ = AppStateService.Current.RefreshStatusAsync();
        }
        if (!_disposed && IsLoaded)
        {
            RenderStatus();
        }
    }

    protected override void OnNavigatedFrom(NavigationEventArgs e)
    {
        base.OnNavigatedFrom(e);
        _pollTimer?.Stop();
    }

    private void AppPage_Loaded(object sender, RoutedEventArgs e)
    {
        if (!_eventsAttached)
        {
            AppStateService.Current.StatusChanged += OnStatusChanged;
            AppStateService.Current.ConfigChanged += OnStatusChanged;
            AppStateService.Current.AppearanceChanged += OnStatusChanged;
            _eventsAttached = true;
        }

        ApplyResponsiveDiagnosticsLayout(AppRootPanel.ActualWidth);
        RenderStatus();
        RenderAboutInfo();

        _ = RefreshAllAsync();
        _ = RefreshAutoStartAsync();

        if (_pollTimer == null)
        {
            _pollTimer = DispatcherQueue.CreateTimer();
            _pollTimer.Interval = TimeSpan.FromSeconds(2);
            _pollTimer.Tick += PollTimer_Tick;
        }
        if (!_pollTimer.IsRunning)
        {
            _pollTimer.Start();
        }
    }

    private void AppPage_Unloaded(object sender, RoutedEventArgs e)
    {
        _pollTimer?.Stop();
        if (_eventsAttached)
        {
            AppStateService.Current.StatusChanged -= OnStatusChanged;
            AppStateService.Current.ConfigChanged -= OnStatusChanged;
            AppStateService.Current.AppearanceChanged -= OnStatusChanged;
            _eventsAttached = false;
        }
    }

    private void AppRootPanel_SizeChanged(object sender, SizeChangedEventArgs e)
    {
        ApplyResponsiveDiagnosticsLayout(e.NewSize.Width);
    }

    private void ApplyResponsiveDiagnosticsLayout(double width)
    {
        if (width < 32) return;
        bool narrow = width < 720.0;
        if (narrow == _isNarrowDiagnostics) return;
        _isNarrowDiagnostics = narrow;

        if (narrow)
        {
            DiagKpiCol2.Width = new GridLength(0, GridUnitType.Pixel);
            Grid.SetRow(DiagCardService, 0); Grid.SetColumn(DiagCardService, 0);
            Grid.SetRow(DiagCardTap, 0);     Grid.SetColumn(DiagCardTap, 1);
            Grid.SetRow(DiagCardGpu, 1);     Grid.SetColumn(DiagCardGpu, 0);
            Grid.SetRow(DiagCardState, 1);   Grid.SetColumn(DiagCardState, 1);
            Grid.SetRow(DiagCardConflict, 2); Grid.SetColumn(DiagCardConflict, 0);
            Grid.SetRow(DiagCardOs, 2);      Grid.SetColumn(DiagCardOs, 1);
            DiagnosticsActionsPanel.Orientation = Orientation.Vertical;
        }
        else
        {
            DiagKpiCol2.Width = new GridLength(1, GridUnitType.Star);
            Grid.SetRow(DiagCardService, 0); Grid.SetColumn(DiagCardService, 0);
            Grid.SetRow(DiagCardTap, 0);     Grid.SetColumn(DiagCardTap, 1);
            Grid.SetRow(DiagCardGpu, 0);     Grid.SetColumn(DiagCardGpu, 2);
            Grid.SetRow(DiagCardState, 1);   Grid.SetColumn(DiagCardState, 0);
            Grid.SetRow(DiagCardConflict, 1); Grid.SetColumn(DiagCardConflict, 1);
            Grid.SetRow(DiagCardOs, 1);      Grid.SetColumn(DiagCardOs, 2);
            DiagnosticsActionsPanel.Orientation = Orientation.Horizontal;
        }
    }

    private async void PollTimer_Tick(DispatcherQueueTimer sender, object args)
    {
        if (_disposed || !IsLoaded)
        {
            sender.Stop();
            return;
        }
        await AppStateService.Current.RefreshStatusAsync();
    }

    private async Task RefreshAllAsync()
    {
        await AppStateService.Current.RefreshStatusAsync();
        await AppStateService.Current.RefreshMonitorAppearanceAsync();
        DispatcherQueue.TryEnqueue(() =>
        {
            if (_disposed || !IsLoaded) return;
            RenderStatus();
            RenderAboutInfo();
        });
    }

    private async Task RefreshAutoStartAsync()
    {
        int generation = Interlocked.Increment(ref _autoStartGeneration);
        bool autoStartEnabled = await StartupRegistrationService.IsAutoStartEnabledAsync();
        if (_disposed || generation != Volatile.Read(ref _autoStartGeneration))
        {
            return;
        }
        DispatcherQueue.TryEnqueue(() =>
        {
            if (_disposed || !IsLoaded || generation != Volatile.Read(ref _autoStartGeneration))
            {
                return;
            }
            _suppressUiEvents = true;
            AutoStartSwitch.IsOn = autoStartEnabled;
            _suppressUiEvents = false;
        });
    }

    private void OnStatusChanged()
    {
        DispatcherQueue.TryEnqueue(() =>
        {
            if (_disposed || !IsLoaded) return;
            RenderStatus();
        });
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

    private void RenderStatus()
    {
        bool online = AppStateService.Current.IsDaemonOnline;
        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        RoundlyStatusSnapshot st = AppStateService.Current.GetStatus();
        RoundlyMonitorAppearancePayload? ap = AppStateService.Current.GetMonitorAppearance();

        uint uiTier = cfg.BaseMaterial.PreferredTier >= (uint)RenderTier.T3_LiveExact
            ? (uint)RenderTier.Auto
            : cfg.BaseMaterial.PreferredTier;
        bool prevSuppress = _suppressUiEvents;
        _suppressUiEvents = true;
        try
        {
            SelectComboByTag(RenderTierCombo, uiTier);
        }
        finally
        {
            _suppressUiEvents = prevSuppress;
        }

        if (!online)
        {
            ActiveTierReadoutText.Text = StringsService.Get("System_DaemonOffline");
            ActiveTierReasonText.Text = StringsService.Get("Appearance_EngineOfflineHint");
            DaemonStatusValue.Text = StringsService.Get("System_DaemonOffline");
            DaemonPidCaption.Text = StringsService.Get("System_DaemonPidOffline");
            TapStatusValue.Text = StringsService.Get("System_TapNoLink");
            ExplorerPidCaption.Text = "explorer.exe PID: -";
            GpuMsValue.Text = StringsService.Get("System_GpuPlaceholder");
            RenderTierCaption.Text = StringsService.Format("System_ActiveTierPrefix", "-");
            ActiveStateValue.Text = "-";
            TaskbarEdgeCaption.Text = StringsService.Format("System_TaskbarEdgePrefix", "-");
            ConflictStatusValue.Text = StringsService.Get("System_ConflictUnchecked");
            LiveWallpaperCaption.Text = StringsService.Format("System_LiveWallpaperPrefix", "-");
            OsBuildValue.Text = Environment.OSVersion.Version.ToString();
            PackagingDetailCaption.Text = StartupRegistrationService.IsPackagedApp()
                ? StringsService.Get("System_PackagingMsix")
                : StringsService.Get("System_PackagingUnpackaged");
            SafeModeInfoBar.IsOpen = false;
            SafeModeInfoBar.Visibility = Visibility.Collapsed;
            return;
        }

        uint activeTier = ap.HasValue && ap.Value.EffectiveTier != 0u
            ? ap.Value.EffectiveTier
            : st.ActiveRenderTier;
        ActiveTierReadoutText.Text = StringsService.Format(
            "System_ActiveTierPrefix",
            PresetCatalog.GetRenderTierDisplayName((RenderTier)activeTier));

        if (ap.HasValue && ap.Value.FallbackReason != 0u)
        {
            ActiveTierReasonText.Text = PresetCatalog.GetFallbackReasonDisplayName((AppearanceFallbackReason)ap.Value.FallbackReason);
        }
        else if (st.LiveWallpaperDetected != 0)
        {
            ActiveTierReasonText.Text = StringsService.Get("Appearance_EngineLiveWallpaperHint");
        }
        else
        {
            ActiveTierReasonText.Text = StringsService.Format("Appearance_EngineGpuTimingFormat", st.LastRenderGpuMs);
        }

        DaemonStatusValue.Text = StringsService.Get("System_DaemonConnected");
        DaemonPidCaption.Text = $"PID: {st.DaemonPid}";

        TapStatusValue.Text = st.TapAttached != 0
            ? StringsService.Get("System_TapAttached")
            : StringsService.Get("System_TapWaiting");
        ExplorerPidCaption.Text = st.ExplorerPid != 0 ? $"explorer.exe PID: {st.ExplorerPid}" : "explorer.exe PID: -";

        GpuMsValue.Text = StringsService.Format("System_GpuFormat", st.LastRenderGpuMs);
        RenderTierCaption.Text = StringsService.Format("System_ActiveTierPrefix", PresetCatalog.GetRenderTierDisplayName((RenderTier)st.ActiveRenderTier));

        ActiveStateValue.Text = PresetCatalog.GetDynamicStateDisplayName((DynamicStateId)st.ActiveState);
        TaskbarEdgeCaption.Text = StringsService.Format("System_TaskbarEdgePrefix", PresetCatalog.GetTaskbarEdgeDisplayName((TaskbarEdge)st.TaskbarEdge));

        string conflictName = st.GetConflictNameString();
        bool hasConflict = st.ConflictDetected != 0;
        ConflictStatusValue.Text = hasConflict
            ? (string.IsNullOrWhiteSpace(conflictName) ? StringsService.Get("System_ConflictDetectedFallback") : conflictName)
            : StringsService.Get("System_ConflictNone");

        LiveWallpaperCaption.Text = st.LiveWallpaperDetected != 0
            ? StringsService.Get("System_LiveWallpaperDetected")
            : StringsService.Get("System_LiveWallpaperNone");

        string osBuild = st.GetOsBuildString();
        OsBuildValue.Text = string.IsNullOrWhiteSpace(osBuild) ? Environment.OSVersion.Version.ToString() : osBuild;
        PackagingDetailCaption.Text = StartupRegistrationService.IsPackagedApp()
            ? StringsService.Get("System_PackagingMsix")
            : StringsService.Get("System_PackagingUnpackaged");

        bool safeMode = st.SafeModeActive != 0;
        SafeModeInfoBar.IsOpen = safeMode;
        SafeModeInfoBar.Visibility = safeMode ? Visibility.Visible : Visibility.Collapsed;
    }

    private void RenderAboutInfo()
    {
        Version? v = Assembly.GetExecutingAssembly().GetName().Version;
        string version = v != null ? $"{v.Major}.{v.Minor}.{v.Build}.{v.Revision}" : "1.3.0.0";
        AppVersionText.Text = $"Roundly {version}";
        PackagingModeText.Text = StartupRegistrationService.IsPackagedApp()
            ? StringsService.Get("System_PackagingMsix")
            : StringsService.Get("System_PackagingUnpackaged");
    }

    private void ShowFeedback(InfoBarSeverity severity, string title, string message)
    {
        ActionInfoBar.Severity = severity;
        ActionInfoBar.Title = title;
        ActionInfoBar.Message = message;
        ActionInfoBar.Visibility = Visibility.Visible;
        ActionInfoBar.IsOpen = true;
    }

    private void ActionInfoBar_CloseButtonClick(InfoBar sender, object args)
    {
        ActionInfoBar.Visibility = Visibility.Collapsed;
    }

    private void RenderTierCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded || RenderTierCombo.SelectedIndex < 0)
        {
            return;
        }
        uint tierTag = GetSelectedComboTag(RenderTierCombo, (uint)RenderTier.Auto);
        if (tierTag >= (uint)RenderTier.T3_LiveExact)
        {
            tierTag = (uint)RenderTier.Auto;
        }

        AppStateService.Current.UpdateConfig(cfg =>
        {
            GlassMaterialParams oldMat = cfg.BaseMaterial;
            LayoutGeometryParams oldLay = cfg.BaseLayout;
            GlassMaterialParams nextMat = cfg.BaseMaterial;
            nextMat.PreferredTier = tierTag;
            nextMat.AeroReflections &= ~1u;
            cfg.BaseMaterial = nextMat;
            AppStateService.SyncUntouchedStateRules(ref cfg, in oldMat, in oldLay);
            return cfg;
        }, debouncePush: false);
    }

    private async void RefreshStatusButton_Click(object sender, RoutedEventArgs e)
    {
        var res = await AppStateService.Current.RefreshStatusAsync();
        await AppStateService.Current.RefreshMonitorAppearanceAsync();
        RenderStatus();
        ShowFeedback(
            res.Success ? InfoBarSeverity.Success : InfoBarSeverity.Warning,
            StringsService.Get(res.Success ? "System_StatusRefreshed" : "System_DaemonUnavailable"),
            res.Message);
    }

    private async void ResetTaskbarButton_Click(object sender, RoutedEventArgs e)
    {
        var res = await AppStateService.Current.ResetTaskbarAsync();
        RenderStatus();
        ShowFeedback(
            res.Success ? InfoBarSeverity.Success : InfoBarSeverity.Warning,
            StringsService.Get(res.Success ? "System_TaskbarResetDone" : "System_TaskbarResetFailed"),
            res.Message);
    }

    private async void ExitSafeModeButton_Click(object sender, RoutedEventArgs e)
    {
        var res = await AppStateService.Current.ExitSafeModeAsync();
        RenderStatus();
        ShowFeedback(
            res.Success ? InfoBarSeverity.Success : InfoBarSeverity.Warning,
            StringsService.Get(res.Success ? "System_SafeModeExited" : "System_SafeModeExitFailed"),
            res.Message);
    }

    private async void AutoStartSwitch_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents || !IsLoaded) return;
        int generation = Interlocked.Increment(ref _autoStartGeneration);
        bool desired = AutoStartSwitch.IsOn;
        var (ok, msg) = await StartupRegistrationService.SetAutoStartEnabledAsync(desired);
        if (_disposed || generation != Volatile.Read(ref _autoStartGeneration))
        {
            return;
        }
        if (!ok)
        {
            bool actual = await StartupRegistrationService.IsAutoStartEnabledAsync();
            if (_disposed || generation != Volatile.Read(ref _autoStartGeneration))
            {
                return;
            }
            DispatcherQueue.TryEnqueue(() =>
            {
                if (_disposed || !IsLoaded || generation != Volatile.Read(ref _autoStartGeneration))
                {
                    return;
                }
                _suppressUiEvents = true;
                AutoStartSwitch.IsOn = actual;
                _suppressUiEvents = false;
            });
        }
        ShowFeedback(ok ? InfoBarSeverity.Success : InfoBarSeverity.Error, StringsService.Get("System_AutostartTitle"), msg);
    }

    private async void ExportDiagnosticsButton_Click(object sender, RoutedEventArgs e)
    {
        ExportDiagnosticsButton.IsEnabled = false;
        try
        {
            bool online = AppStateService.Current.IsDaemonOnline;
            RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
            RoundlyStatusSnapshot? status = online ? AppStateService.Current.GetStatus() : null;
            bool includeDumps = IncludeCrashDumpsCheckBox.IsChecked == true;
            string zipPath = DiagnosticsExportService.BuildDefaultZipPath();

            DiagnosticsExportResult result = await DiagnosticsExportService.ExportAsync(
                zipPath,
                cfg,
                status,
                online,
                new DiagnosticsExportOptions { IncludeCrashDumps = includeDumps });

            string dumpsState = StringsService.Get(result.IncludedCrashDumps
                ? "System_DiagnosticsDumpsIncluded"
                : "System_DiagnosticsDumpsExcluded");
            if (result.Success)
            {
                string fileName = Path.GetFileName(result.ZipPath);
                ShowFeedback(
                    InfoBarSeverity.Success,
                    StringsService.Get("System_DiagnosticsReadyTitle"),
                    StringsService.Format("System_DiagnosticsExportedFormat", fileName, result.FileCount, dumpsState));
            }
            else
            {
                ShowFeedback(
                    InfoBarSeverity.Error,
                    StringsService.Get("System_DiagnosticsFailedTitle"),
                    result.Message);
            }
        }
        finally
        {
            ExportDiagnosticsButton.IsEnabled = true;
        }
    }

    private void VerifyAbiButton_Click(object sender, RoutedEventArgs e)
    {
        StructVerificationReport report = NativeStructs.VerifyStructSizes(throwOnMismatch: false);
        AbiCheckSummaryText.Text = report.FormatSummary().TrimEnd();
        AbiCheckSummaryText.Visibility = Visibility.Visible;
        ShowFeedback(
            report.AllPassed ? InfoBarSeverity.Success : InfoBarSeverity.Error,
            report.AllPassed
                ? StringsService.Format("System_AbiAllMatchedFormat", report.Items.Count)
                : StringsService.Get("System_AbiMismatchTitle"),
            StringsService.Get(report.AllPassed ? "System_AbiReadyMsg" : "System_AbiCheckDetailsMsg"));
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        if (_pollTimer != null)
        {
            _pollTimer.Stop();
            _pollTimer.Tick -= PollTimer_Tick;
            _pollTimer = null;
        }
        if (_eventsAttached)
        {
            AppStateService.Current.StatusChanged -= OnStatusChanged;
            AppStateService.Current.ConfigChanged -= OnStatusChanged;
            AppStateService.Current.AppearanceChanged -= OnStatusChanged;
            _eventsAttached = false;
        }
    }
}

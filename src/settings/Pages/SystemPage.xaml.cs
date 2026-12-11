using System.Reflection;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;
using Roundly.Settings.Services;

namespace Roundly.Settings.Pages;

public sealed partial class SystemPage : Page, IDisposable
{
    private DispatcherQueueTimer? _pollTimer;
    private bool _suppressAutoStartToggle;
    private bool _disposed;

    public SystemPage()
    {
        InitializeComponent();
        Loaded += SystemPage_Loaded;
        Unloaded += SystemPage_Unloaded;
    }

    private void SystemPage_Loaded(object sender, RoutedEventArgs e)
    {
        AppStateService.Current.StatusChanged += OnStatusChanged;

        _suppressAutoStartToggle = true;
        AutoStartSwitch.IsOn = StartupRegistrationService.IsAutoStartEnabled();
        _suppressAutoStartToggle = false;

        RenderStatus();
        RenderAboutInfo();

        _ = RefreshAllAsync();

        _pollTimer = DispatcherQueue.CreateTimer();
        _pollTimer.Interval = TimeSpan.FromSeconds(2);
        _pollTimer.Tick += async (_, _) => await AppStateService.Current.RefreshStatusAsync();
        _pollTimer.Start();
    }

    private void SystemPage_Unloaded(object sender, RoutedEventArgs e)
    {
        AppStateService.Current.StatusChanged -= OnStatusChanged;
        Dispose();
    }

    private async Task RefreshAllAsync()
    {
        bool autoStartEnabled = await StartupRegistrationService.IsAutoStartEnabledAsync();
        await AppStateService.Current.RefreshStatusAsync();
        DispatcherQueue.TryEnqueue(() =>
        {
            if (_disposed) return;
            _suppressAutoStartToggle = true;
            AutoStartSwitch.IsOn = autoStartEnabled;
            _suppressAutoStartToggle = false;
            RenderStatus();
            RenderAboutInfo();
        });
    }

    private void OnStatusChanged()
    {
        DispatcherQueue.TryEnqueue(RenderStatus);
    }

    private void RenderStatus()
    {
        bool online = AppStateService.Current.IsDaemonOnline;
        RoundlyStatusSnapshot st = AppStateService.Current.GetStatus();

        if (!online)
        {
            DaemonStatusValue.Text = "Оффлайн";
            DaemonPidCaption.Text = "PID: служба не запущена";
            TapStatusValue.Text = "Нет связи";
            ExplorerPidCaption.Text = "explorer.exe PID: —";
            GpuMsValue.Text = "— мс";
            RenderTierCaption.Text = "Активный Tier: —";
            ActiveStateValue.Text = "—";
            TaskbarEdgeCaption.Text = "Край панели: —";
            ConflictStatusValue.Text = "Не проверено (оффлайн)";
            LiveWallpaperCaption.Text = "Живые обои: —";
            OsBuildValue.Text = Environment.OSVersion.Version.ToString();
            AppliedRevCaption.Text = $"Локальная ревизия: {AppStateService.Current.GetConfig().Revision}";
            ConflictInfoBar.IsOpen = false;
            SafeModeInfoBar.IsOpen = false;
            return;
        }

        DaemonStatusValue.Text = "Подключён";
        DaemonPidCaption.Text = $"PID: {st.DaemonPid}";

        TapStatusValue.Text = st.TapAttached != 0 ? "Подключён" : "Ожидание подключения";
        ExplorerPidCaption.Text = st.ExplorerPid != 0 ? $"explorer.exe PID: {st.ExplorerPid}" : "explorer.exe PID: —";

        GpuMsValue.Text = $"{st.LastRenderGpuMs:F2} мс";
        RenderTierCaption.Text = $"Активный Tier: {PresetCatalog.GetRenderTierDisplayName((RenderTier)st.ActiveRenderTier)}";

        ActiveStateValue.Text = PresetCatalog.GetDynamicStateDisplayName((DynamicStateId)st.ActiveState);
        TaskbarEdgeCaption.Text = $"Край панели: {PresetCatalog.GetTaskbarEdgeDisplayName((TaskbarEdge)st.TaskbarEdge)}";

        string conflictName = st.GetConflictNameString();
        bool hasConflict = st.ConflictDetected != 0;
        ConflictStatusValue.Text = hasConflict
            ? (string.IsNullOrWhiteSpace(conflictName) ? "Обнаружен конфликт" : conflictName)
            : "Конфликтов нет";
        ConflictInfoBar.Message = hasConflict
            ? $"Обнаружен конфликтующий процесс: {(string.IsNullOrWhiteSpace(conflictName) ? "неизвестный модификатор панели задач" : conflictName)}. Рекомендуется отключить его на время работы Roundly."
            : string.Empty;
        ConflictInfoBar.IsOpen = hasConflict;

        LiveWallpaperCaption.Text = st.LiveWallpaperDetected != 0
            ? "Живые обои: обнаружены"
            : "Живые обои: не обнаружены";

        string osBuild = st.GetOsBuildString();
        OsBuildValue.Text = string.IsNullOrWhiteSpace(osBuild) ? Environment.OSVersion.Version.ToString() : osBuild;
        AppliedRevCaption.Text = $"Применённая ревизия: {st.AppliedRevision}";

        SafeModeInfoBar.IsOpen = st.SafeModeActive != 0;
    }

    private void RenderAboutInfo()
    {
        string version = Assembly.GetExecutingAssembly().GetName().Version?.ToString() ?? "1.0.0.0";
        AppVersionText.Text = $"Roundly {version} — Free & Open Source";
        PackagingModeText.Text = StartupRegistrationService.IsPackagedApp()
            ? "Режим установки: пакет MSIX"
            : "Режим установки: портативная сборка (Unpackaged)";
    }

    private void ShowFeedback(InfoBarSeverity severity, string title, string message)
    {
        ActionInfoBar.Severity = severity;
        ActionInfoBar.Title = title;
        ActionInfoBar.Message = message;
        ActionInfoBar.IsOpen = true;
    }

    private async void RefreshStatusButton_Click(object sender, RoutedEventArgs e)
    {
        var res = await AppStateService.Current.RefreshStatusAsync();
        RenderStatus();
        ShowFeedback(
            res.Success ? InfoBarSeverity.Success : InfoBarSeverity.Warning,
            res.Success ? "Статус обновлён" : "roundlyd недоступен",
            res.Message);
    }

    private async void ResetTaskbarButton_Click(object sender, RoutedEventArgs e)
    {
        var res = await AppStateService.Current.ResetTaskbarAsync();
        RenderStatus();
        ShowFeedback(
            res.Success ? InfoBarSeverity.Success : InfoBarSeverity.Warning,
            res.Success ? "Панель задач сброшена" : "Не удалось выполнить сброс",
            res.Message);
    }

    private async void ExitSafeModeButton_Click(object sender, RoutedEventArgs e)
    {
        var res = await AppStateService.Current.ExitSafeModeAsync();
        RenderStatus();
        ShowFeedback(
            res.Success ? InfoBarSeverity.Success : InfoBarSeverity.Warning,
            res.Success ? "Безопасный режим снят" : "Не удалось выйти из Safe Mode",
            res.Message);
    }

    private async void AutoStartSwitch_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressAutoStartToggle)
        {
            return;
        }
        bool desired = AutoStartSwitch.IsOn;
        var (ok, msg) = await StartupRegistrationService.SetAutoStartEnabledAsync(desired);
        if (!ok)
        {
            bool actual = await StartupRegistrationService.IsAutoStartEnabledAsync();
            _suppressAutoStartToggle = true;
            AutoStartSwitch.IsOn = actual;
            _suppressAutoStartToggle = false;
        }
        ShowFeedback(ok ? InfoBarSeverity.Success : InfoBarSeverity.Error, "Автозапуск", msg);
    }

    private void VerifyAbiButton_Click(object sender, RoutedEventArgs e)
    {
        StructVerificationReport report = NativeStructs.VerifyStructSizes(throwOnMismatch: false);
        AbiCheckSummaryText.Text = report.FormatSummary().TrimEnd();
        ShowFeedback(
            report.AllPassed ? InfoBarSeverity.Success : InfoBarSeverity.Error,
            report.AllPassed ? $"Все {report.Items.Count} ABI-структур совпадают байт-в-байт" : "Обнаружено расхождение размеров ABI",
            report.AllPassed ? "Готово к обмену с roundlyd и roundly_render_core.dll." : "Проверьте детали в блоке диагностики.");
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }
        _disposed = true;
        if (_pollTimer != null)
        {
            _pollTimer.Stop();
            _pollTimer = null;
        }
    }
}

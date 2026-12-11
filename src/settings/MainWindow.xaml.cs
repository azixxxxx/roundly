using Microsoft.UI;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Roundly.Settings.Pages;
using Roundly.Settings.Services;
using Windows.Graphics;
using Windows.UI;
using WinRT.Interop;

namespace Roundly.Settings;

public sealed partial class MainWindow : Window
{
    private AppWindow? _appWindow;
    private bool _suppressToggle;
    private bool _isClosing;
    private bool _closeFlushDone;

    public MainWindow()
    {
        InitializeComponent();
        ConfigureWindowAndTitleBar();

        AppStateService.Current.ConfigChanged += OnAppConfigChanged;
        AppStateService.Current.ConnectionChanged += OnConnectionChanged;
        Closed += MainWindow_Closed;

        SyncHeaderState();

        // Select Presets as initial page
        NavView.SelectedItem = NavView.MenuItems[0];
        ContentFrame.Navigate(typeof(PresetsPage));

        _ = InitializeBackendAsync();
    }

    private void ConfigureWindowAndTitleBar()
    {
        nint hwnd = WindowNative.GetWindowHandle(this);

        Microsoft.UI.WindowId windowId = Win32Interop.GetWindowIdFromWindow(hwnd);
        AppWindow appWindow = AppWindow.GetFromWindowId(windowId);
        _appWindow = appWindow;
        _appWindow.Closing += AppWindow_Closing;

        appWindow.Title = "Roundly — Настройки панели задач";
        appWindow.Resize(new SizeInt32(1180, 780));

        ExtendsContentIntoTitleBar = true;
        SetTitleBar(AppTitleBar);

        if (AppWindowTitleBar.IsCustomizationSupported())
        {
            AppWindowTitleBar titleBar = appWindow.TitleBar;
            titleBar.ExtendsContentIntoTitleBar = true;
            titleBar.PreferredHeightOption = TitleBarHeightOption.Tall;
            titleBar.ButtonBackgroundColor = Colors.Transparent;
            titleBar.ButtonInactiveBackgroundColor = Colors.Transparent;
        }
    }

    private async Task InitializeBackendAsync()
    {
        await AppStateService.Current.InitializeAsync();
        DispatcherQueue.TryEnqueue(SyncHeaderState);
    }

    private void OnAppConfigChanged()
    {
        DispatcherQueue.TryEnqueue(SyncHeaderState);
    }

    private void OnConnectionChanged()
    {
        DispatcherQueue.TryEnqueue(SyncHeaderState);
    }

    private void SyncHeaderState()
    {
        var cfg = AppStateService.Current.GetConfig();
        _suppressToggle = true;
        MasterEnableSwitch.IsOn = cfg.Enabled != 0;
        _suppressToggle = false;

        RevisionCaption.Text = $"Ревизия {cfg.Revision}";

        bool online = AppStateService.Current.IsDaemonOnline;
        ConnectionStatusLabel.Text = AppStateService.Current.ConnectionBannerText;
        ConnectionDot.Fill = new SolidColorBrush(online
            ? Color.FromArgb(255, 56, 193, 114)
            : Color.FromArgb(255, 224, 152, 32));
    }

    private void MasterEnableSwitch_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressToggle)
        {
            return;
        }
        bool isOn = MasterEnableSwitch.IsOn;
        AppStateService.Current.UpdateConfig(cfg =>
        {
            cfg.Enabled = isOn ? 1u : 0u;
            return cfg;
        }, debouncePush: false);
    }

    private void NavView_SelectionChanged(NavigationView sender, NavigationViewSelectionChangedEventArgs args)
    {
        if (args.SelectedItemContainer?.Tag is not string tag)
        {
            return;
        }

        Type targetType = tag switch
        {
            "presets" => typeof(PresetsPage),
            "material" => typeof(MaterialPage),
            "layout" => typeof(LayoutPage),
            "rules" => typeof(DynamicRulesPage),
            "system" => typeof(SystemPage),
            _ => typeof(PresetsPage)
        };

        if (ContentFrame.CurrentSourcePageType != targetType)
        {
            if (ContentFrame.Content is IDisposable disposable)
            {
                disposable.Dispose();
            }
            ContentFrame.Navigate(targetType);
        }
    }

    private void AppWindow_Closing(AppWindow sender, AppWindowClosingEventArgs args)
    {
        if (!_closeFlushDone)
        {
            args.Cancel = true;
            if (!_isClosing)
            {
                _isClosing = true;
                _ = CloseAfterFlushAsync();
            }
        }
    }

    private void MainWindow_Closed(object sender, WindowEventArgs args)
    {
        if (_appWindow != null)
        {
            _appWindow.Closing -= AppWindow_Closing;
        }
        AppStateService.Current.ConfigChanged -= OnAppConfigChanged;
        AppStateService.Current.ConnectionChanged -= OnConnectionChanged;

        if (ContentFrame.Content is IDisposable disposable)
        {
            disposable.Dispose();
        }

        AppStateService.Current.Dispose();

        // Exit Application.Start cleanly so Program.cs calls Bootstrap.Shutdown()
        Application.Current.Exit();
    }

    private async Task CloseAfterFlushAsync()
    {
        try
        {
            await AppStateService.Current.FlushPendingSaveAsync();
        }
        catch
        {
        }
        _closeFlushDone = true;
        DispatcherQueue.TryEnqueue(Close);
    }
}

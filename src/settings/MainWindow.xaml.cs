using System.Runtime.InteropServices;
using Microsoft.UI;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Roundly.Settings.Interop;
using Roundly.Settings.Pages;
using Roundly.Settings.Services;
using Windows.Graphics;
using Windows.UI;
using WinRT.Interop;

namespace Roundly.Settings;

public sealed partial class MainWindow : Window
{
    [LibraryImport("user32.dll")]
    private static partial uint GetDpiForWindow(nint hwnd);

    private AppWindow? _appWindow;
    private bool _isClosing;
    private bool _closeFlushDone;

    public MainWindow()
    {
        InitializeComponent();
        ConfigureWindowAndTitleBar();

        AppStateService.Current.ConfigChanged += OnAppConfigChanged;
        AppStateService.Current.ConnectionChanged += OnConnectionChanged;
        AppStateService.Current.StatusChanged += OnAppStatusChanged;
        Closed += MainWindow_Closed;

        SyncHeaderState();

        // Select initial page (default "appearance" or CLI --page=<tag>)
        SelectInitialPage(Program.InitialPageTag);

        _ = InitializeBackendAsync();
    }

    private void SelectInitialPage(string initialTag)
    {
        string canonical = Program.ResolvePageRoute(initialTag);
        NavigationViewItem? selectedItem = null;
        foreach (object? itemObj in NavView.MenuItems)
        {
            if (itemObj is NavigationViewItem navItem &&
                string.Equals(navItem.Tag as string, canonical, StringComparison.OrdinalIgnoreCase))
            {
                selectedItem = navItem;
                break;
            }
        }

        NavigationViewItem targetItem = selectedItem ?? (NavigationViewItem)NavView.MenuItems[0];
        NavView.SelectedItem = targetItem;
        string activeTag = targetItem.Tag as string ?? "appearance";
        ContentFrame.Navigate(ResolvePageType(activeTag));
    }

    private static Type ResolvePageType(string tag) => Program.ResolvePageRoute(tag) switch
    {
        "appearance" => typeof(AppearancePage),
        "behavior" => typeof(BehaviorPage),
        "app" => typeof(AppPage),
        _ => typeof(AppearancePage)
    };

    private void ConfigureWindowAndTitleBar()
    {
        nint hwnd = WindowNative.GetWindowHandle(this);

        Microsoft.UI.WindowId windowId = Win32Interop.GetWindowIdFromWindow(hwnd);
        AppWindow appWindow = AppWindow.GetFromWindowId(windowId);
        _appWindow = appWindow;
        _appWindow.Closing += AppWindow_Closing;

        Title = StringsService.Get("MainWindow_Title");
        appWindow.Title = StringsService.Get("MainWindow_Title");

        uint dpi = GetDpiForWindow(hwnd);
        double scale = dpi > 0 ? dpi / 96.0 : 1.0;
        DisplayArea displayArea = DisplayArea.GetFromWindowId(windowId, DisplayAreaFallback.Primary);
        RectInt32 workArea = displayArea.WorkArea;
        int targetW = Math.Min((int)Math.Round(1140.0 * scale), (int)Math.Round(workArea.Width * 0.90));
        int targetH = Math.Min((int)Math.Round(760.0 * scale), (int)Math.Round(workArea.Height * 0.90));
        int targetX = workArea.X + Math.Max(0, (workArea.Width - targetW) / 2);
        int targetY = workArea.Y + Math.Max(0, (workArea.Height - targetH) / 2);
        appWindow.MoveAndResize(new RectInt32(targetX, targetY, Math.Max(640, targetW), Math.Max(480, targetH)));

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

    private void OnAppStatusChanged()
    {
        DispatcherQueue.TryEnqueue(SyncConflictBanner);
    }

    private bool _conflictBannerDismissed;

    private void SyncHeaderState()
    {
        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        RoundlyStatusSnapshot st = AppStateService.Current.GetStatus();
        bool online = AppStateService.Current.IsDaemonOnline;

        if (!online)
        {
            ConnectionStatusLabel.Text = StringsService.Get("Shell_StatusOffline");
            ConnectionDot.Fill = new SolidColorBrush(Color.FromArgb(255, 224, 152, 32));
        }
        else if (st.SafeModeActive != 0)
        {
            ConnectionStatusLabel.Text = StringsService.Get("Shell_StatusSafeMode");
            ConnectionDot.Fill = new SolidColorBrush(Color.FromArgb(255, 232, 84, 84));
        }
        else if (cfg.Enabled == 0)
        {
            ConnectionStatusLabel.Text = StringsService.Get("Shell_StatusPaused");
            ConnectionDot.Fill = new SolidColorBrush(Color.FromArgb(255, 138, 153, 173));
        }
        else
        {
            ConnectionStatusLabel.Text = StringsService.Get("Shell_StatusActive");
            ConnectionDot.Fill = new SolidColorBrush(Color.FromArgb(255, 56, 193, 114));
        }

        SyncConflictBanner();
    }

    private void SyncConflictBanner()
    {
        bool online = AppStateService.Current.IsDaemonOnline;
        RoundlyStatusSnapshot st = AppStateService.Current.GetStatus();
        bool hasConflict = online && st.ConflictDetected != 0;

        if (!hasConflict)
        {
            _conflictBannerDismissed = false;
            GlobalConflictInfoBar.IsOpen = false;
            GlobalConflictInfoBar.Visibility = Visibility.Collapsed;
            return;
        }

        if (_conflictBannerDismissed)
        {
            return;
        }

        string conflictName = st.GetConflictNameString();
        string displayConflict = string.IsNullOrWhiteSpace(conflictName)
            ? StringsService.Get("MainWindow_ConflictUnknown")
            : conflictName;
        GlobalConflictInfoBar.Message = StringsService.Format("MainWindow_ConflictMessageFormat", displayConflict);
        GlobalConflictInfoBar.Visibility = Visibility.Visible;
        GlobalConflictInfoBar.IsOpen = true;
    }

    private void GlobalConflictInfoBar_CloseButtonClick(InfoBar sender, object args)
    {
        _conflictBannerDismissed = true;
        GlobalConflictInfoBar.Visibility = Visibility.Collapsed;
    }

    private void GlobalConflictOpenApp_Click(object sender, RoutedEventArgs e)
    {
        NavView.SelectedItem = AppNavItem;
        if (ContentFrame.CurrentSourcePageType != typeof(AppPage))
        {
            if (ContentFrame.Content is IDisposable disposable)
            {
                disposable.Dispose();
            }
            ContentFrame.Navigate(typeof(AppPage));
        }
    }

    private void NavView_SelectionChanged(NavigationView sender, NavigationViewSelectionChangedEventArgs args)
    {
        if (args.SelectedItemContainer?.Tag is not string tag)
        {
            return;
        }

        Type targetType = ResolvePageType(tag);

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
        AppStateService.Current.StatusChanged -= OnAppStatusChanged;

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

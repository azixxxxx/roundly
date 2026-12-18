using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Microsoft.UI;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Animation;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;
using Roundly.Settings.Pages;
using Roundly.Settings.Services;
using Windows.Foundation;
using Windows.Graphics;
using Windows.UI;
using Windows.UI.ViewManagement;
using WinRT.Interop;

namespace Roundly.Settings;

public sealed partial class MainWindow : Window
{
    private const int DwmwaUseImmersiveDarkMode = 20;
    private const int DwmwaCloak = 13;
    private const int SwRestore = 9;
    private const int SwShow = 5;

    [LibraryImport("user32.dll")]
    private static partial uint GetDpiForWindow(nint hwnd);

    [LibraryImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool SetForegroundWindow(nint hwnd);

    [LibraryImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool IsIconic(nint hwnd);

    [LibraryImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool ShowWindow(nint hwnd, int nCmdShow);

    [LibraryImport("dwmapi.dll")]
    private static partial int DwmSetWindowAttribute(nint hwnd, int dwAttribute, ref int pvAttribute, int cbAttribute);

    [LibraryImport("kernel32.dll", StringMarshalling = StringMarshalling.Utf16)]
    private static partial nint GetModuleHandleW(string? lpModuleName);

    [LibraryImport("user32.dll", SetLastError = true)]
    private static unsafe partial ushort RegisterClassExW(WNDCLASSEXW* lpwcx);

    [LibraryImport("user32.dll", StringMarshalling = StringMarshalling.Utf16, SetLastError = true)]
    private static partial nint CreateWindowExW(
        uint dwExStyle,
        string lpClassName,
        string lpWindowName,
        uint dwStyle,
        int x,
        int y,
        int nWidth,
        int nHeight,
        nint hWndParent,
        nint hMenu,
        nint hInstance,
        nint lpParam);

    [LibraryImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool DestroyWindow(nint hWnd);

    [LibraryImport("user32.dll")]
    private static partial nint DefWindowProcW(nint hWnd, uint msg, nuint wParam, nint lParam);

    [StructLayout(LayoutKind.Sequential)]
    private unsafe struct WNDCLASSEXW
    {
        public uint cbSize;
        public uint style;
        public delegate* unmanaged[Stdcall]<nint, uint, nuint, nint, nint> lpfnWndProc;
        public int cbClsExtra;
        public int cbWndExtra;
        public nint hInstance;
        public nint hIcon;
        public nint hCursor;
        public nint hbrBackground;
        public char* lpszMenuName;
        public char* lpszClassName;
        public nint hIconSm;
    }

    private static MainWindow? s_activeInstance;
    private static uint s_activateMessage;

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvStdcall)])]
    private static nint SingleInstanceWndProc(nint hWnd, uint msg, nuint wParam, nint lParam)
    {
        if (s_activateMessage != 0 && msg == s_activateMessage)
        {
            s_activeInstance?.DispatcherQueue.TryEnqueue(s_activeInstance.ActivateFromSingleInstance);
            return 0;
        }
        return DefWindowProcW(hWnd, msg, wParam, lParam);
    }

    private static readonly SolidColorBrush s_offlineBrush = new(Color.FromArgb(255, 224, 152, 32));
    private static readonly SolidColorBrush s_safeModeBrush = new(Color.FromArgb(255, 232, 84, 84));
    private static readonly SolidColorBrush s_pausedBrush = new(Color.FromArgb(255, 138, 153, 173));
    private static readonly SolidColorBrush s_activeBrush = new(Color.FromArgb(255, 56, 193, 114));

    private nint _hwnd;
    private nint _msgHwnd;
    private AppWindow? _appWindow;
    private UISettings? _uiSettings;
    private TypedEventHandler<UISettings, object>? _colorValuesChangedHandler;
    private DispatcherQueueTimer? _uncloakSafetyTimer;
    private bool _uncloaked;
    private bool _backendInitStarted;
    private bool _isClosing;
    private bool _closeFlushDone;
    private bool _conflictBannerDismissed;
    private bool _suppressHeaderEvents = true;

    public MainWindow()
    {
        InitializeComponent();
        ConfigureWindowAndTitleBar();
        LoadBrandAndRailMetadata();
        RegisterSingleInstanceMessageWindow();

        AppStateService.Current.ConfigChanged += OnAppConfigChanged;
        AppStateService.Current.ConnectionChanged += OnConnectionChanged;
        AppStateService.Current.StatusChanged += OnAppStatusChanged;
        Closed += MainWindow_Closed;
        RootGrid.Loaded += RootGrid_Loaded;
        AppTitleBar.SizeChanged += (_, _) => UpdateTitleBarRightInset();

        _uncloakSafetyTimer = DispatcherQueue.CreateTimer();
        _uncloakSafetyTimer.Interval = TimeSpan.FromMilliseconds(250);
        _uncloakSafetyTimer.IsRepeating = false;
        _uncloakSafetyTimer.Tick += (_, _) => UncloakAndShowOnce();
        _uncloakSafetyTimer.Start();

        SyncHeaderState();
        SelectInitialPage(Program.InitialPageTag);
    }

    private void LoadBrandAndRailMetadata()
    {
        ImageSource? logo = RoundlyBrandAssets.TryLoadLogoBitmap();
        if (logo is not null)
        {
            TitleBarLogoImage.Source = logo;
            TitleBarLogoImage.Visibility = Visibility.Visible;
            TitleBarLogoFallback.Visibility = Visibility.Collapsed;
        }

        string appLabel = StringsService.Get("NavAppearance.Content");
        string behLabel = StringsService.Get("NavBehavior.Content");
        string sysLabel = StringsService.Get("NavApp.Content");

        ToolTipService.SetToolTip(AppearanceNavItem, appLabel);
        AutomationProperties.SetName(AppearanceNavItem, appLabel);

        ToolTipService.SetToolTip(BehaviorNavItem, behLabel);
        AutomationProperties.SetName(BehaviorNavItem, behLabel);

        ToolTipService.SetToolTip(AppNavItem, sysLabel);
        AutomationProperties.SetName(AppNavItem, sysLabel);

        string toggleName = StringsService.Get("AppearanceEnableLabel.Text");
        AutomationProperties.SetName(GlobalEffectsSwitch, toggleName);
        ToolTipService.SetToolTip(GlobalEffectsSwitch, toggleName);
    }

    private void ConfigureWindowAndTitleBar()
    {
        _hwnd = WindowNative.GetWindowHandle(this);

        // Cloak before initial XAML layout & swapchain settle to prevent startup flash
        int cloak = 1;
        _ = DwmSetWindowAttribute(_hwnd, DwmwaCloak, ref cloak, sizeof(int));

        ApplySystemTheme();
        _uiSettings = new UISettings();
        _colorValuesChangedHandler = OnSystemColorValuesChanged;
        _uiSettings.ColorValuesChanged += _colorValuesChangedHandler;

        Microsoft.UI.WindowId windowId = Win32Interop.GetWindowIdFromWindow(_hwnd);
        AppWindow appWindow = AppWindow.GetFromWindowId(windowId);
        _appWindow = appWindow;
        _appWindow.Closing += AppWindow_Closing;

        Title = StringsService.Get("MainWindow_Title");
        appWindow.Title = StringsService.Get("MainWindow_Title");

        string? iconPath = RoundlyBrandAssets.TryResolveIconPath();
        if (!string.IsNullOrEmpty(iconPath))
        {
            try
            {
                appWindow.SetIcon(iconPath);
            }
            catch
            {
                // Fallback to PE ApplicationIcon if runtime SetIcon fails
            }
        }

        uint dpi = GetDpiForWindow(_hwnd);
        double scale = dpi > 0 ? dpi / 96.0 : 1.0;
        DisplayArea displayArea = DisplayArea.GetFromWindowId(windowId, DisplayAreaFallback.Primary);
        RectInt32 workArea = displayArea.WorkArea;
        appWindow.MoveAndResize(ComputeInitialWindowRect(workArea, scale));

        ExtendsContentIntoTitleBar = true;
        SetTitleBar(TitleDragRegion);

        if (AppWindowTitleBar.IsCustomizationSupported())
        {
            AppWindowTitleBar titleBar = appWindow.TitleBar;
            titleBar.ExtendsContentIntoTitleBar = true;
            titleBar.PreferredHeightOption = TitleBarHeightOption.Tall;
            titleBar.ButtonBackgroundColor = Colors.Transparent;
            titleBar.ButtonInactiveBackgroundColor = Colors.Transparent;
        }
    }

    private void OnSystemColorValuesChanged(UISettings sender, object args)
    {
        DispatcherQueue.TryEnqueue(ApplySystemTheme);
    }

    private void ApplySystemTheme()
    {
        if (_isClosing || _hwnd == 0)
        {
            return;
        }
        bool isLight = ThemeSettingsHelper.DetectAppsUseLightTheme();
        int immersiveDark = isLight ? 0 : 1;
        _ = DwmSetWindowAttribute(_hwnd, DwmwaUseImmersiveDarkMode, ref immersiveDark, sizeof(int));
        ElementTheme theme = isLight ? ElementTheme.Light : ElementTheme.Dark;
        if (RootGrid.RequestedTheme != theme)
        {
            RootGrid.RequestedTheme = theme;
        }
    }

    // U17: DIP-consistent startup bounds clamped to the actual work area (including 200% DPI).
    internal static RectInt32 ComputeInitialWindowRect(
        RectInt32 workArea,
        double scale,
        double desiredWidthDip = 1160.0,
        double desiredHeightDip = 780.0,
        double minWidthDip = 640.0,
        double minHeightDip = 480.0)
    {
        double safeScale = scale > 0.01 ? scale : 1.0;
        int maxW = Math.Max(1, workArea.Width);
        int maxH = Math.Max(1, workArea.Height);
        int desiredW = (int)Math.Round(desiredWidthDip * safeScale);
        int desiredH = (int)Math.Round(desiredHeightDip * safeScale);
        int targetW = Math.Min(desiredW, (int)Math.Round(maxW * 0.90));
        int targetH = Math.Min(desiredH, (int)Math.Round(maxH * 0.90));
        int minW = Math.Min((int)Math.Round(minWidthDip * safeScale), maxW);
        int minH = Math.Min((int)Math.Round(minHeightDip * safeScale), maxH);
        targetW = Math.Clamp(targetW, Math.Min(minW, maxW), maxW);
        targetH = Math.Clamp(targetH, Math.Min(minH, maxH), maxH);
        int targetX = workArea.X + Math.Max(0, (maxW - targetW) / 2);
        int targetY = workArea.Y + Math.Max(0, (maxH - targetH) / 2);
        return new RectInt32(targetX, targetY, targetW, targetH);
    }

    private void RootGrid_Loaded(object sender, RoutedEventArgs e)
    {
        UpdateTitleBarRightInset();
        DispatcherQueue.TryEnqueue(DispatcherQueuePriority.Low, UncloakAndShowOnce);
    }

    private void UpdateTitleBarRightInset()
    {
        if (_appWindow is null || !AppWindowTitleBar.IsCustomizationSupported())
        {
            return;
        }
        double scale = RootGrid.XamlRoot?.RasterizationScale ?? 1.0;
        double insetDip = scale > 0.01 ? _appWindow.TitleBar.RightInset / scale : 140.0;
        double rightPad = Math.Max(144.0, Math.Ceiling(insetDip) + 12.0);
        TitleBarActionsPanel.Padding = new Thickness(12, 0, rightPad, 0);
    }

    private void UncloakAndShowOnce()
    {
        if (_uncloaked || _isClosing)
        {
            return;
        }
        _uncloaked = true;
        _uncloakSafetyTimer?.Stop();

        if (_hwnd != 0)
        {
            int uncloak = 0;
            _ = DwmSetWindowAttribute(_hwnd, DwmwaCloak, ref uncloak, sizeof(int));
            _ = SetForegroundWindow(_hwnd);
        }

        if (!_backendInitStarted)
        {
            _backendInitStarted = true;
            _ = InitializeBackendAsync();
        }
    }

    private unsafe void RegisterSingleInstanceMessageWindow()
    {
        s_activeInstance = this;
        s_activateMessage = Program.RegisterWindowMessageW(Program.SingleInstanceActivateMsgName);
        nint hInst = GetModuleHandleW(null);

        fixed (char* pClass = Program.SingleInstanceWindowClass)
        {
            WNDCLASSEXW wc = new()
            {
                cbSize = (uint)sizeof(WNDCLASSEXW),
                lpfnWndProc = &SingleInstanceWndProc,
                hInstance = hInst,
                lpszClassName = pClass
            };
            _ = RegisterClassExW(&wc);
        }

        nint hwndMessage = new(-3);
        _msgHwnd = CreateWindowExW(
            0,
            Program.SingleInstanceWindowClass,
            string.Empty,
            0,
            0,
            0,
            0,
            0,
            hwndMessage,
            0,
            hInst,
            0);
    }

    private void ActivateFromSingleInstance()
    {
        if (_isClosing || _hwnd == 0)
        {
            return;
        }

        UncloakAndShowOnce();
        if (IsIconic(_hwnd))
        {
            _ = ShowWindow(_hwnd, SwRestore);
        }
        else
        {
            _ = ShowWindow(_hwnd, SwShow);
        }
        _appWindow?.Show(true);
        Activate();
        _ = SetForegroundWindow(_hwnd);
    }

    private static NavigationViewItem? FindNavItemByTag(IList<object> items, string canonicalTag)
    {
        foreach (object itemObj in items)
        {
            if (itemObj is NavigationViewItem navItem &&
                string.Equals(navItem.Tag as string, canonicalTag, StringComparison.OrdinalIgnoreCase))
            {
                return navItem;
            }
        }
        return null;
    }

    private void SelectInitialPage(string initialTag)
    {
        string canonical = Program.ResolvePageRoute(initialTag);
        NavigationViewItem? selectedItem =
            FindNavItemByTag(NavView.MenuItems, canonical) ??
            FindNavItemByTag(NavView.FooterMenuItems, canonical);

        NavigationViewItem targetItem = selectedItem ?? (NavigationViewItem)NavView.MenuItems[0];
        NavView.SelectedItem = targetItem;
        string activeTag = targetItem.Tag as string ?? "appearance";
        ContentFrame.Navigate(ResolvePageType(activeTag), null, new SuppressNavigationTransitionInfo());
        SyncConflictBanner();
    }

    private static Type ResolvePageType(string tag) => Program.ResolvePageRoute(tag) switch
    {
        "appearance" => typeof(AppearancePage),
        "behavior" => typeof(BehaviorPage),
        "app" => typeof(AppPage),
        _ => typeof(AppearancePage)
    };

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
        DispatcherQueue.TryEnqueue(SyncHeaderState);
    }

    private void SyncHeaderState()
    {
        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();
        RoundlyStatusSnapshot st = AppStateService.Current.GetStatus();
        bool online = AppStateService.Current.IsDaemonOnline;

        _suppressHeaderEvents = true;
        try
        {
            GlobalEffectsSwitch.IsOn = cfg.Enabled != 0;
        }
        finally
        {
            _suppressHeaderEvents = false;
        }

        if (!online)
        {
            ConnectionStatusLabel.Text = StringsService.Get("Shell_StatusOffline");
            ConnectionDot.Fill = s_offlineBrush;
        }
        else if (st.SafeModeActive != 0)
        {
            ConnectionStatusLabel.Text = StringsService.Get("Shell_StatusSafeMode");
            ConnectionDot.Fill = s_safeModeBrush;
        }
        else if (cfg.Enabled == 0)
        {
            ConnectionStatusLabel.Text = StringsService.Get("Shell_StatusPaused");
            ConnectionDot.Fill = s_pausedBrush;
        }
        else
        {
            ConnectionStatusLabel.Text = StringsService.Get("Shell_StatusActive");
            ConnectionDot.Fill = s_activeBrush;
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
        bool onAppPage = ContentFrame.CurrentSourcePageType == typeof(AppPage);
        GlobalConflictOpenAppBtn.Visibility = onAppPage ? Visibility.Collapsed : Visibility.Visible;
        GlobalConflictInfoBar.Visibility = Visibility.Visible;
        GlobalConflictInfoBar.IsOpen = true;
    }

    private void GlobalEffectsSwitch_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressHeaderEvents)
        {
            return;
        }
        bool on = GlobalEffectsSwitch.IsOn;
        AppStateService.Current.UpdateConfig(cfg =>
        {
            cfg.Enabled = on ? 1u : 0u;
            return cfg;
        }, debouncePush: false);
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
            ContentFrame.Navigate(typeof(AppPage), null, new SuppressNavigationTransitionInfo());
        }
        SyncConflictBanner();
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
            ContentFrame.Navigate(targetType, null, new SuppressNavigationTransitionInfo());
        }
        SyncConflictBanner();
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
        _uncloakSafetyTimer?.Stop();
        if (_uiSettings != null && _colorValuesChangedHandler != null)
        {
            _uiSettings.ColorValuesChanged -= _colorValuesChangedHandler;
            _uiSettings = null;
            _colorValuesChangedHandler = null;
        }
        if (_appWindow != null)
        {
            _appWindow.Closing -= AppWindow_Closing;
        }
        AppStateService.Current.ConfigChanged -= OnAppConfigChanged;
        AppStateService.Current.ConnectionChanged -= OnConnectionChanged;
        AppStateService.Current.StatusChanged -= OnAppStatusChanged;

        if (_msgHwnd != 0)
        {
            _ = DestroyWindow(_msgHwnd);
            _msgHwnd = 0;
        }
        if (ReferenceEquals(s_activeInstance, this))
        {
            s_activeInstance = null;
        }

        if (ContentFrame.Content is IDisposable disposable)
        {
            disposable.Dispose();
        }
        ContentFrame.CacheSize = 0;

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

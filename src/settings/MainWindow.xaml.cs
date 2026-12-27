using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Microsoft.UI;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Input;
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

    private static readonly SolidColorBrush s_transparentBrush = new(Color.FromArgb(0, 0, 0, 0));
    private static readonly Color s_activeTabBgFallback = Color.FromArgb(255, 2, 132, 199);
    private static readonly Color s_activeTabFgFallback = Color.FromArgb(255, 255, 255, 255);

    private nint _hwnd;
    private nint _msgHwnd;
    private AppWindow? _appWindow;
    private XamlRoot? _subscribedXamlRoot;
    private UISettings? _uiSettings;
    private TypedEventHandler<UISettings, object>? _colorValuesChangedHandler;
    private DispatcherQueueTimer? _uncloakSafetyTimer;
    private DispatcherQueueTimer? _syncPollTimer;
    private string _activePageTag = "appearance";
    private string _dismissedFaultKey = string.Empty;
    private string _currentFaultKey = string.Empty;
    private string _dismissedSyncKey = string.Empty;
    private string _currentSyncKey = string.Empty;
    private bool _isMinimizedOrHidden;
    private bool _uncloaked;
    private bool _backendInitStarted;
    private volatile bool _backendInitCompleted;
    private bool _isClosing;
    private bool _closeFlushDone;
    private bool _suppressHeaderEvents = true;
    private double _lastValidRightInsetDip;
    private int _lastMinWidthPx;
    private int _lastMinHeightPx;
    private bool _deferredTitleBarRefreshQueued;
    private DispatcherQueueTimer? _titleBarRestoreSettleTimer;

    public MainWindow()
    {
        InitializeComponent();
        ConfigureWindowAndTitleBar();
        InitializeTabMetadata();
        RegisterSingleInstanceMessageWindow();

        AppStateService.Current.ConfigChanged += OnAppStateChanged;
        AppStateService.Current.ConnectionChanged += OnAppStateChanged;
        AppStateService.Current.StatusChanged += OnAppStateChanged;
        AppStateService.Current.AppearanceChanged += OnAppStateChanged;
        AppStateService.Current.SaveStateChanged += OnSaveStateChanged;
        Activated += MainWindow_Activated;
        Closed += MainWindow_Closed;
        RootGrid.Loaded += RootGrid_Loaded;
        AppTitleBar.SizeChanged += (_, _) => UpdateTitleBarLayout();
        CenterTabsBorder.SizeChanged += (_, _) => UpdateTitleBarPassthroughRects();
        TitleBarActionsPanel.SizeChanged += (_, _) => UpdateTitleBarPassthroughRects();

        _uncloakSafetyTimer = DispatcherQueue.CreateTimer();
        _uncloakSafetyTimer.Interval = TimeSpan.FromMilliseconds(250);
        _uncloakSafetyTimer.IsRepeating = false;
        _uncloakSafetyTimer.Tick += (_, _) => UncloakAndShowOnce();
        _uncloakSafetyTimer.Start();

        _syncPollTimer = DispatcherQueue.CreateTimer();
        _syncPollTimer.Interval = TimeSpan.FromMilliseconds(2500);
        _syncPollTimer.IsRepeating = true;
        _syncPollTimer.Tick += SyncPollTimer_Tick;

        SyncHeaderState();
        SelectInitialPage(Program.InitialPageTag);
    }

    private void InitializeTabMetadata()
    {
        string appLabel = StringsService.Get("NavAppearance.Content");
        string behLabel = StringsService.Get("NavBehavior.Content");
        string sysLabel = StringsService.Get("NavApp.Content");

        ToolTipService.SetToolTip(TabAppearanceBtn, appLabel);
        AutomationProperties.SetName(TabAppearanceBtn, appLabel);

        ToolTipService.SetToolTip(TabBehaviorBtn, behLabel);
        AutomationProperties.SetName(TabBehaviorBtn, behLabel);

        ToolTipService.SetToolTip(TabAppBtn, sysLabel);
        AutomationProperties.SetName(TabAppBtn, sysLabel);

        string toggleName = StringsService.Get("AppearanceEnableLabel.Text");
        AutomationProperties.SetName(GlobalEffectsSwitch, toggleName);
        ToolTipService.SetToolTip(GlobalEffectsSwitch, toggleName);
    }

    private void LoadDeferredBrandAssets()
    {
        ImageSource? logo = RoundlyBrandAssets.TryLoadLogoBitmap();
        if (logo is not null)
        {
            TitleBarLogoImage.Source = logo;
            TitleBarLogoImage.Visibility = Visibility.Visible;
            TitleBarLogoFallback.Visibility = Visibility.Collapsed;
        }

        if (_appWindow is not null)
        {
            string? iconPath = RoundlyBrandAssets.TryResolveIconPath();
            if (!string.IsNullOrEmpty(iconPath))
            {
                try
                {
                    _appWindow.SetIcon(iconPath);
                }
                catch
                {
                    // Fallback to PE ApplicationIcon if runtime SetIcon fails
                }
            }
        }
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
        _appWindow.Changed += AppWindow_Changed;

        Title = StringsService.Get("MainWindow_Title");
        appWindow.Title = StringsService.Get("MainWindow_Title");

        uint dpi = GetDpiForWindow(_hwnd);
        double scale = dpi > 0 ? dpi / 96.0 : 1.0;
        ApplyWindowMinimumSizeForScale(scale);
        DisplayArea displayArea = DisplayArea.GetFromWindowId(windowId, DisplayAreaFallback.Primary);
        RectInt32 workArea = displayArea.WorkArea;
        appWindow.MoveAndResize(ComputeInitialWindowRect(workArea, scale));

        ExtendsContentIntoTitleBar = true;

        if (AppWindowTitleBar.IsCustomizationSupported())
        {
            AppWindowTitleBar titleBar = appWindow.TitleBar;
            titleBar.ExtendsContentIntoTitleBar = true;
            titleBar.PreferredHeightOption = TitleBarHeightOption.Tall;
            titleBar.ButtonBackgroundColor = Colors.Transparent;
            titleBar.ButtonInactiveBackgroundColor = Colors.Transparent;
        }

        SetTitleBar(AppTitleBar);
        UpdateTitleBarRightInset();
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
        UpdateActiveTabVisuals();
    }

    internal static RectInt32 ComputeInitialWindowRect(
        RectInt32 workArea,
        double scale,
        double desiredWidthDip = 960.0,
        double desiredHeightDip = 780.0,
        double minWidthDip = TitleBarLayoutMath.MinWindowWidthDip,
        double minHeightDip = TitleBarLayoutMath.MinWindowHeightDip)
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
        AttachXamlRootChanged();
        UpdateWindowMinimumSize();
        UpdateTitleBarLayout();
        DispatcherQueue.TryEnqueue(DispatcherQueuePriority.Low, UncloakAndShowOnce);
    }

    private void AttachXamlRootChanged()
    {
        XamlRoot? currentRoot = RootGrid.XamlRoot;
        if (ReferenceEquals(_subscribedXamlRoot, currentRoot))
        {
            return;
        }
        if (_subscribedXamlRoot is not null)
        {
            _subscribedXamlRoot.Changed -= XamlRoot_Changed;
        }
        _subscribedXamlRoot = currentRoot;
        if (_subscribedXamlRoot is not null)
        {
            _subscribedXamlRoot.Changed += XamlRoot_Changed;
        }
    }

    private void XamlRoot_Changed(XamlRoot sender, XamlRootChangedEventArgs args)
    {
        if (_isClosing)
        {
            return;
        }
        UpdateWindowMinimumSize();
        UpdateTitleBarLayout();
        ScheduleDeferredTitleBarRefresh();
    }

    private void AppWindow_Changed(AppWindow sender, AppWindowChangedEventArgs args)
    {
        if (_isClosing)
        {
            return;
        }

        bool restoredFromMinimized = false;
        if (args.DidVisibilityChange || args.DidPresenterChange || args.DidSizeChange)
        {
            bool minimizedOrHidden = !sender.IsVisible ||
                (sender.Presenter is OverlappedPresenter overlapped &&
                 overlapped.State == OverlappedPresenterState.Minimized) ||
                (_hwnd != 0 && IsIconic(_hwnd));

            if (minimizedOrHidden != _isMinimizedOrHidden)
            {
                bool wasMinimizedOrHidden = _isMinimizedOrHidden;
                _isMinimizedOrHidden = minimizedOrHidden;
                if (_isMinimizedOrHidden)
                {
                    _syncPollTimer?.Stop();
                    if (ContentFrame.Content is AppearancePage appearancePage)
                    {
                        appearancePage.ReleaseIdleGpuResources();
                    }
                }
                else
                {
                    restoredFromMinimized = wasMinimizedOrHidden;
                    if (_backendInitCompleted)
                    {
                        _syncPollTimer?.Start();
                        _ = AppStateService.Current.SyncFromDaemonIfIdleAsync();
                    }
                    if (ContentFrame.Content is AppearancePage appearancePage)
                    {
                        appearancePage.ResumePreviewIfVisible();
                    }
                }
            }
        }

        if (args.DidSizeChange || args.DidPositionChange || args.DidPresenterChange || args.DidVisibilityChange)
        {
            UpdateWindowMinimumSize();
            UpdateTitleBarLayout();
            if (!_isMinimizedOrHidden && (restoredFromMinimized || args.DidPresenterChange || args.DidVisibilityChange || args.DidSizeChange))
            {
                ScheduleDeferredTitleBarRefresh();
            }
        }
    }

    private void MainWindow_Activated(object sender, WindowActivatedEventArgs args)
    {
        if (_isClosing || !_backendInitCompleted)
        {
            return;
        }
        if (args.WindowActivationState != WindowActivationState.Deactivated && !_isMinimizedOrHidden)
        {
            _ = AppStateService.Current.SyncFromDaemonIfIdleAsync();
        }
    }

    private void SyncPollTimer_Tick(DispatcherQueueTimer sender, object args)
    {
        if (_isClosing || _isMinimizedOrHidden || !_backendInitCompleted)
        {
            return;
        }
        _ = AppStateService.Current.SyncFromDaemonIfIdleAsync();
    }

    private double ResolveCurrentDpiScale()
    {
        double xamlScale = RootGrid.XamlRoot?.RasterizationScale ?? 0.0;
        if (double.IsFinite(xamlScale) && xamlScale > 0.01)
        {
            return xamlScale;
        }
        if (_hwnd != 0)
        {
            uint dpi = GetDpiForWindow(_hwnd);
            if (dpi > 0)
            {
                return dpi / 96.0;
            }
        }
        return 1.0;
    }

    private void UpdateWindowMinimumSize()
    {
        ApplyWindowMinimumSizeForScale(ResolveCurrentDpiScale());
    }

    private void ApplyWindowMinimumSizeForScale(double scale)
    {
        if (_isClosing || _appWindow?.Presenter is not OverlappedPresenter overlapped)
        {
            return;
        }

        (int minWidthPx, int minHeightPx) = TitleBarLayoutMath.ComputePreferredMinSizePx(scale);
        if (_lastMinWidthPx != minWidthPx)
        {
            _lastMinWidthPx = minWidthPx;
            overlapped.PreferredMinimumWidth = minWidthPx;
        }
        if (_lastMinHeightPx != minHeightPx)
        {
            _lastMinHeightPx = minHeightPx;
            overlapped.PreferredMinimumHeight = minHeightPx;
        }
    }

    private void ScheduleDeferredTitleBarRefresh()
    {
        if (_isClosing || _deferredTitleBarRefreshQueued)
        {
            return;
        }
        _deferredTitleBarRefreshQueued = true;
        DispatcherQueue.TryEnqueue(DispatcherQueuePriority.Low, () =>
        {
            _deferredTitleBarRefreshQueued = false;
            if (_isClosing)
            {
                return;
            }
            UpdateTitleBarRightInset();
            UpdateTitleBarPassthroughRects();

            // Enqueue a post-layout pass and a short DWM settle tick if RightInset is still 0 after SW_RESTORE.
            DispatcherQueue.TryEnqueue(DispatcherQueuePriority.Low, () =>
            {
                if (_isClosing)
                {
                    return;
                }
                UpdateTitleBarLayout();
                if (_appWindow is not null &&
                    AppWindowTitleBar.IsCustomizationSupported() &&
                    _appWindow.TitleBar.ExtendsContentIntoTitleBar &&
                    _appWindow.TitleBar.RightInset <= 0)
                {
                    _titleBarRestoreSettleTimer ??= DispatcherQueue.CreateTimer();
                    _titleBarRestoreSettleTimer.Stop();
                    _titleBarRestoreSettleTimer.IsRepeating = false;
                    _titleBarRestoreSettleTimer.Interval = TimeSpan.FromMilliseconds(60);
                    _titleBarRestoreSettleTimer.Tick -= TitleBarRestoreSettleTimer_Tick;
                    _titleBarRestoreSettleTimer.Tick += TitleBarRestoreSettleTimer_Tick;
                    _titleBarRestoreSettleTimer.Start();
                }
            });
        });
    }

    private void TitleBarRestoreSettleTimer_Tick(DispatcherQueueTimer sender, object args)
    {
        sender.Stop();
        if (_isClosing)
        {
            return;
        }
        UpdateTitleBarLayout();
    }

    private void UpdateTitleBarLayout()
    {
        UpdateTitleBarRightInset();
        UpdateTitleBarPassthroughRects();
    }

    private void UpdateTitleBarRightInset()
    {
        if (_isClosing || _appWindow is null || !AppWindowTitleBar.IsCustomizationSupported())
        {
            return;
        }
        double scale = ResolveCurrentDpiScale();
        int rawInset = _appWindow.TitleBar.RightInset;
        double reportedInsetDip = TitleBarLayoutMath.ConvertRawInsetToDip(rawInset, scale);
        if (reportedInsetDip > 0.0)
        {
            _lastValidRightInsetDip = reportedInsetDip;
        }
        bool customTitleBar = _appWindow.TitleBar.ExtendsContentIntoTitleBar;
        double rightPad = TitleBarLayoutMath.ComputeSafeRightPaddingDip(
            reportedInsetDip,
            _lastValidRightInsetDip,
            customTitleBar);
        TitleBarActionsPanel.Padding = new Thickness(
            TitleBarLayoutMath.ActionHorizontalPaddingDip,
            0,
            rightPad,
            0);
        TitleBarRightColumn.MinWidth = customTitleBar
            ? TitleBarLayoutMath.ComputeRightColumnMinWidthDip(rightPad)
            : 0.0;
    }

    private void UpdateTitleBarPassthroughRects()
    {
        if (_isClosing || _appWindow is null || !AppWindowTitleBar.IsCustomizationSupported() || !RootGrid.IsLoaded)
        {
            return;
        }

        double scale = ResolveCurrentDpiScale();
        bool customTitleBar = _appWindow.TitleBar.ExtendsContentIntoTitleBar;
        int rawRightInset = Math.Max(0, _appWindow.TitleBar.RightInset);
        double reportedInsetDip = TitleBarLayoutMath.ConvertRawInsetToDip(rawRightInset, scale);
        double safeInsetDip = TitleBarLayoutMath.ComputeSafeCaptionInsetDip(
            reportedInsetDip,
            _lastValidRightInsetDip,
            customTitleBar);
        int effectiveRightInsetPx = customTitleBar
            ? Math.Max(rawRightInset, (int)Math.Ceiling(safeInsetDip * scale))
            : rawRightInset;
        int maxRightPx = Math.Max(0, (int)Math.Floor(RootGrid.ActualWidth * scale) - effectiveRightInsetPx);
        var passthroughRects = new List<RectInt32>(2);

        try
        {
            if (TryComputePassthroughRect(CenterTabsBorder, scale, maxRightPx, out RectInt32 tabsRect))
            {
                passthroughRects.Add(tabsRect);
            }
            if (TryComputePassthroughRect(TitleBarActionsPanel, scale, maxRightPx, out RectInt32 actionsRect))
            {
                passthroughRects.Add(actionsRect);
            }

            InputNonClientPointerSource nonClientInput = InputNonClientPointerSource.GetForWindowId(_appWindow.Id);
            nonClientInput.SetRegionRects(NonClientRegionKind.Passthrough, passthroughRects.ToArray());
        }
        catch
        {
            // Ignore transient layout transform errors during teardown or early load
        }
    }

    private bool TryComputePassthroughRect(FrameworkElement element, double scale, int maxRightPx, out RectInt32 rect)
    {
        rect = default;
        if (element.ActualWidth < 1.0 || element.ActualHeight < 1.0 || element.Visibility != Visibility.Visible)
        {
            return false;
        }

        Point topLeft = element.TransformToVisual(RootGrid).TransformPoint(new Point(0, 0));
        int left = Math.Max(0, (int)Math.Floor(topLeft.X * scale));
        int top = Math.Max(0, (int)Math.Floor(topLeft.Y * scale));
        int right = Math.Min(maxRightPx, (int)Math.Ceiling((topLeft.X + element.ActualWidth) * scale));
        int bottom = Math.Max(top, (int)Math.Ceiling((topLeft.Y + element.ActualHeight) * scale));
        int width = right - left;
        int height = bottom - top;
        if (width <= 0 || height <= 0)
        {
            return false;
        }

        rect = new RectInt32(left, top, width, height);
        return true;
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
            LoadDeferredBrandAssets();
            _ = InitializeBackendAsync();
        }

        UpdateTitleBarLayout();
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
        UpdateTitleBarLayout();
        ScheduleDeferredTitleBarRefresh();
    }

    private void SelectInitialPage(string initialTag)
    {
        NavigateToTag(Program.ResolvePageRoute(initialTag));
    }

    private void NavigateToTag(string rawTag)
    {
        string canonical = Program.ResolvePageRoute(rawTag);
        _activePageTag = canonical;
        UpdateActiveTabVisuals();

        Type targetType = ResolvePageType(canonical);
        if (ContentFrame.CurrentSourcePageType != targetType)
        {
            ContentFrame.Navigate(targetType, null, new SuppressNavigationTransitionInfo());
        }
        UpdateGlobalStatusBanner();
    }

    private static bool IsHighContrastEnabled()
    {
        try
        {
            return new AccessibilitySettings().HighContrast;
        }
        catch
        {
            return false;
        }
    }

    private Brush ResolveThemeBrush(string key, Color fallback)
    {
        string dictKey = IsHighContrastEnabled()
            ? "HighContrast"
            : (RootGrid.RequestedTheme == ElementTheme.Light ? "Light" : "Dark");
        if (Application.Current.Resources.ThemeDictionaries.TryGetValue(dictKey, out object? dictObj) &&
            dictObj is ResourceDictionary dict &&
            dict.TryGetValue(key, out object? value) &&
            value is Brush brush)
        {
            return brush;
        }
        if (Application.Current.Resources.TryGetValue(key, out object? fallbackValue) &&
            fallbackValue is Brush fallbackBrush)
        {
            return fallbackBrush;
        }
        return new SolidColorBrush(fallback);
    }

    private void UpdateActiveTabVisuals()
    {
        Brush activeBg = ResolveThemeBrush("RoundlyActivePillBackgroundBrush", s_activeTabBgFallback);
        Brush activeFg = ResolveThemeBrush("RoundlyActivePillTextBrush", s_activeTabFgFallback);

        (Button Btn, string Tag)[] tabs =
        [
            (TabAppearanceBtn, "appearance"),
            (TabBehaviorBtn, "behavior"),
            (TabAppBtn, "app")
        ];

        foreach (var (btn, tag) in tabs)
        {
            bool active = string.Equals(_activePageTag, tag, StringComparison.OrdinalIgnoreCase);
            if (active)
            {
                btn.Background = activeBg;
                btn.Foreground = activeFg;
            }
            else
            {
                btn.Background = s_transparentBrush;
                btn.ClearValue(Control.ForegroundProperty);
            }
        }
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
        try
        {
            await AppStateService.Current.InitializeAsync();
        }
        finally
        {
            _backendInitCompleted = true;
            DispatcherQueue.TryEnqueue(() =>
            {
                if (_isClosing)
                {
                    return;
                }
                if (!_isMinimizedOrHidden)
                {
                    _syncPollTimer?.Start();
                }
                SyncHeaderState();
                SyncSaveStatusBanner();
            });
        }
    }

    private void OnAppStateChanged()
    {
        DispatcherQueue.TryEnqueue(SyncHeaderState);
    }

    private void OnSaveStateChanged()
    {
        DispatcherQueue.TryEnqueue(SyncSaveStatusBanner);
    }

    private void SyncHeaderState()
    {
        RoundlyConfigSnapshot cfg = AppStateService.Current.GetConfig();

        _suppressHeaderEvents = true;
        try
        {
            GlobalEffectsSwitch.IsOn = cfg.Enabled != 0;
        }
        finally
        {
            _suppressHeaderEvents = false;
        }

        UpdateGlobalStatusBanner();
        SyncSaveStatusBanner();
    }

    private void SyncSaveStatusBanner()
    {
        if (!_backendInitCompleted || _isClosing)
        {
            SyncStatusBanner.IsOpen = false;
            SyncStatusBanner.Visibility = Visibility.Collapsed;
            return;
        }

        AppStateService state = AppStateService.Current;
        string syncKey = string.Empty;
        InfoBarSeverity severity = InfoBarSeverity.Warning;
        string title = string.Empty;
        string message = string.Empty;
        string actionLabel = string.Empty;

        if (state.HasConfigSyncConflict)
        {
            syncKey = $"conflict:{state.UnconfirmedRevision}";
            severity = InfoBarSeverity.Warning;
            title = StringsService.Get("MainSyncConflictTitle");
            message = StringsService.Get("MainSyncConflictMessage");
            actionLabel = StringsService.Get("MainSyncReloadBtn.Content");
        }
        else if (state.HasLastPushError)
        {
            string err = string.IsNullOrWhiteSpace(state.LastPushErrorMessage)
                ? StringsService.Get("Ipc_DaemonError")
                : state.LastPushErrorMessage;
            syncKey = $"nack:{state.UnconfirmedRevision}:{err}";
            severity = InfoBarSeverity.Error;
            title = StringsService.Get("MainSyncErrorTitle");
            message = err;
            actionLabel = StringsService.Get("MainSyncRetryBtn.Content");
        }
        else if (state.HasUnconfirmedChanges && !state.IsPushInFlight && state.IsDaemonOnline)
        {
            syncKey = $"unconfirmed:{state.UnconfirmedRevision}";
            severity = InfoBarSeverity.Warning;
            title = StringsService.Get("MainSyncPendingTitle");
            message = StringsService.Get("MainSyncPendingMessage");
            actionLabel = StringsService.Get("MainSyncRetryBtn.Content");
        }

        if (string.IsNullOrEmpty(syncKey))
        {
            _currentSyncKey = string.Empty;
            _dismissedSyncKey = string.Empty;
            SyncStatusBanner.IsOpen = false;
            SyncStatusBanner.Visibility = Visibility.Collapsed;
            return;
        }

        _currentSyncKey = syncKey;
        if (string.Equals(_dismissedSyncKey, syncKey, StringComparison.Ordinal))
        {
            return;
        }

        SyncStatusBanner.Severity = severity;
        SyncStatusBanner.Title = title;
        SyncStatusBanner.Message = message;
        SyncStatusActionBtn.Content = actionLabel;
        SyncStatusActionBtn.Visibility = Visibility.Visible;
        SyncStatusBanner.Visibility = Visibility.Visible;
        SyncStatusBanner.IsOpen = true;
    }

    private void UpdateGlobalStatusBanner()
    {
        bool online = AppStateService.Current.IsDaemonOnline;
        RoundlyStatusSnapshot st = AppStateService.Current.GetStatus();
        RoundlyMonitorAppearancePayload? ap = AppStateService.Current.GetMonitorAppearance();
        bool onAppPage = ContentFrame.CurrentSourcePageType == typeof(AppPage);

        string faultKey = string.Empty;
        InfoBarSeverity severity = InfoBarSeverity.Warning;
        string title = string.Empty;
        string message = string.Empty;
        bool showAction = false;

        if (!online)
        {
            if (!_backendInitCompleted)
            {
                _currentFaultKey = string.Empty;
                GlobalStatusInfoBar.IsOpen = false;
                GlobalStatusInfoBar.Visibility = Visibility.Collapsed;
                return;
            }
            faultKey = "offline";
            severity = InfoBarSeverity.Warning;
            title = StringsService.Get("Shell_StatusOffline");
            message = StringsService.Get("Appearance_EngineOfflineHint");
            showAction = !onAppPage;
        }
        else if (st.SafeModeActive != 0)
        {
            faultKey = "safemode";
            severity = InfoBarSeverity.Error;
            title = StringsService.Get("SystemSafeModeBanner.Title");
            message = StringsService.Get("SystemSafeModeBanner.Message");
            showAction = !onAppPage;
        }
        else if (st.ConflictDetected != 0)
        {
            string conflictName = st.GetConflictNameString();
            string displayConflict = string.IsNullOrWhiteSpace(conflictName)
                ? StringsService.Get("MainWindow_ConflictUnknown")
                : conflictName;
            faultKey = $"conflict:{displayConflict}";
            severity = InfoBarSeverity.Warning;
            title = StringsService.Get("SystemConflictBanner.Title");
            message = StringsService.Format("MainWindow_ConflictMessageFormat", displayConflict);
            showAction = true;
        }
        else if (ap.HasValue && ap.Value.FallbackReason != 0u)
        {
            uint reasonCode = ap.Value.FallbackReason;
            faultKey = $"fallback:{reasonCode}";
            severity = InfoBarSeverity.Informational;
            title = StringsService.Get("Fallback_BannerTitle");
            message = PresetCatalog.GetFallbackReasonDisplayName((AppearanceFallbackReason)reasonCode);
            showAction = !onAppPage;
        }

        if (string.IsNullOrEmpty(faultKey))
        {
            _currentFaultKey = string.Empty;
            _dismissedFaultKey = string.Empty;
            GlobalStatusInfoBar.IsOpen = false;
            GlobalStatusInfoBar.Visibility = Visibility.Collapsed;
            return;
        }

        _currentFaultKey = faultKey;
        if (string.Equals(_dismissedFaultKey, faultKey, StringComparison.Ordinal))
        {
            return;
        }

        GlobalStatusInfoBar.Severity = severity;
        GlobalStatusInfoBar.Title = title;
        GlobalStatusInfoBar.Message = message;
        GlobalStatusActionBtn.Content = faultKey.StartsWith("conflict:", StringComparison.Ordinal)
            ? StringsService.Get("AppRestoreButton.Content")
            : StringsService.Get("MainConflictOpenAppBtn.Content");
        GlobalStatusActionBtn.Visibility = showAction ? Visibility.Visible : Visibility.Collapsed;
        GlobalStatusInfoBar.Visibility = Visibility.Visible;
        GlobalStatusInfoBar.IsOpen = true;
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

    private void GlobalStatusInfoBar_CloseButtonClick(InfoBar sender, object args)
    {
        _dismissedFaultKey = _currentFaultKey;
        GlobalStatusInfoBar.Visibility = Visibility.Collapsed;
    }

    private async void GlobalStatusAction_Click(object sender, RoutedEventArgs e)
    {
        if (_currentFaultKey.StartsWith("conflict:", StringComparison.Ordinal))
        {
            GlobalStatusActionBtn.IsEnabled = false;
            try
            {
                _ = await AppStateService.Current.ResetTaskbarAsync();
            }
            finally
            {
                GlobalStatusActionBtn.IsEnabled = true;
            }
            return;
        }
        NavigateToTag("app");
    }

    private void SyncStatusBanner_CloseButtonClick(InfoBar sender, object args)
    {
        _dismissedSyncKey = _currentSyncKey;
        SyncStatusBanner.Visibility = Visibility.Collapsed;
    }

    private async void SyncStatusAction_Click(object sender, RoutedEventArgs e)
    {
        SyncStatusActionBtn.IsEnabled = false;
        try
        {
            if (AppStateService.Current.HasConfigSyncConflict)
            {
                _ = await AppStateService.Current.ReloadFromDaemonDiscardLocalAsync();
            }
            else
            {
                _ = await AppStateService.Current.RetryPushAsync();
            }
        }
        finally
        {
            SyncStatusActionBtn.IsEnabled = true;
        }
    }

    private void NavTabBtn_Click(object sender, RoutedEventArgs e)
    {
        if (sender is FrameworkElement fe && fe.Tag is string tag)
        {
            NavigateToTag(tag);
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
        _uncloakSafetyTimer?.Stop();
        if (_titleBarRestoreSettleTimer is not null)
        {
            _titleBarRestoreSettleTimer.Stop();
            _titleBarRestoreSettleTimer.Tick -= TitleBarRestoreSettleTimer_Tick;
            _titleBarRestoreSettleTimer = null;
        }
        if (_syncPollTimer is not null)
        {
            _syncPollTimer.Stop();
            _syncPollTimer.Tick -= SyncPollTimer_Tick;
            _syncPollTimer = null;
        }
        Activated -= MainWindow_Activated;
        if (_uiSettings != null && _colorValuesChangedHandler != null)
        {
            _uiSettings.ColorValuesChanged -= _colorValuesChangedHandler;
            _uiSettings = null;
            _colorValuesChangedHandler = null;
        }
        if (_subscribedXamlRoot is not null)
        {
            _subscribedXamlRoot.Changed -= XamlRoot_Changed;
            _subscribedXamlRoot = null;
        }
        if (_appWindow != null)
        {
            _appWindow.Changed -= AppWindow_Changed;
            _appWindow.Closing -= AppWindow_Closing;
        }
        AppStateService.Current.ConfigChanged -= OnAppStateChanged;
        AppStateService.Current.ConnectionChanged -= OnAppStateChanged;
        AppStateService.Current.StatusChanged -= OnAppStateChanged;
        AppStateService.Current.AppearanceChanged -= OnAppStateChanged;
        AppStateService.Current.SaveStateChanged -= OnSaveStateChanged;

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

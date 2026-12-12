using System.Runtime.InteropServices;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.Windows.ApplicationModel.DynamicDependency;
using Roundly.Settings.Interop;

namespace Roundly.Settings;

public static partial class Program
{
    private const uint AttachParentProcess = 0xFFFFFFFF;
    public const string SingleInstanceMutexName = @"Local\Roundly.Settings.SingleInstance.v1";
    public const string SingleInstanceWindowClass = "RoundlySettingsSingleInstanceMsgWnd";
    public const string SingleInstanceActivateMsgName = "Roundly.Settings.Activate.v1";

    public static string InitialPageTag { get; private set; } = "appearance";
    public static bool NoAutoLaunchDaemon { get; private set; }

    [LibraryImport("kernel32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool AttachConsole(uint dwProcessId);

    [LibraryImport("user32.dll", EntryPoint = "RegisterWindowMessageW", StringMarshalling = StringMarshalling.Utf16)]
    internal static partial uint RegisterWindowMessageW(string lpString);

    [LibraryImport("user32.dll", EntryPoint = "FindWindowExW", StringMarshalling = StringMarshalling.Utf16)]
    private static partial nint FindWindowExW(nint hWndParent, nint hWndChildAfter, string? lpszClass, string? lpszWindow);

    [LibraryImport("user32.dll")]
    private static partial uint GetWindowThreadProcessId(nint hWnd, out uint lpdwProcessId);

    [LibraryImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool AllowSetForegroundWindow(uint dwProcessId);

    [LibraryImport("user32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool PostMessageW(nint hWnd, uint msg, nuint wParam, nint lParam);

    private static bool TryActivateExistingInstance()
    {
        nint hwndMessage = new(-3);
        nint existing = FindWindowExW(hwndMessage, 0, SingleInstanceWindowClass, null);
        if (existing == 0)
        {
            return false;
        }

        _ = GetWindowThreadProcessId(existing, out uint pid);
        if (pid != 0)
        {
            _ = AllowSetForegroundWindow(pid);
        }

        uint activateMsg = RegisterWindowMessageW(SingleInstanceActivateMsgName);
        if (activateMsg != 0)
        {
            _ = PostMessageW(existing, activateMsg, 0, 0);
        }
        return true;
    }

    [STAThread]
    public static int Main(string[] args)
    {
        ParseStartupArgs(args);

        if (HasFlag(args, "--verify-structs"))
        {
            if (!Console.IsOutputRedirected)
            {
                AttachConsole(AttachParentProcess);
            }

            StructVerificationReport report = NativeStructs.VerifyStructSizes(throwOnMismatch: false);
            Console.WriteLine("Roundly.Settings Native ABI Struct Verification");
            Console.WriteLine("===============================================");
            Console.Write(report.FormatSummary());
            Console.WriteLine(report.AllPassed
                ? "RESULT: ALL STRUCT SIZES MATCH C++ CONTRACT."
                : "RESULT: STRUCT SIZE MISMATCH DETECTED.");
            Console.Out.Flush();
            return report.AllPassed ? 0 : 1;
        }

        using var singleInstanceMutex = new Mutex(initiallyOwned: true, SingleInstanceMutexName, out bool createdNew);
        if (!createdNew)
        {
            TryActivateExistingInstance();
            return 0;
        }

        // Verify ABI struct sizes early before initializing UI
        NativeStructs.VerifyStructSizes(throwOnMismatch: true);

        bool bootstrapInitialized = false;
        try
        {
            uint majorMinor = global::Microsoft.WindowsAppSDK.Release.MajorMinor;
            string versionTag = global::Microsoft.WindowsAppSDK.Release.VersionTag;
            var minVersion = new PackageVersion(0);
            var options = Bootstrap.InitializeOptions.OnNoMatch_ShowUI | Bootstrap.InitializeOptions.OnPackageIdentity_NOOP;

            if (!Bootstrap.TryInitialize(majorMinor, versionTag, minVersion, options, out int hr))
            {
                return hr;
            }
            bootstrapInitialized = true;

            WinRT.ComWrappersSupport.InitializeComWrappers();

            Application.Start(p =>
            {
                var context = new DispatcherQueueSynchronizationContext(DispatcherQueue.GetForCurrentThread());
                SynchronizationContext.SetSynchronizationContext(context);
                _ = new App();
            });

            GC.KeepAlive(singleInstanceMutex);
            return 0;
        }
        finally
        {
            if (bootstrapInitialized)
            {
                Bootstrap.Shutdown();
            }
        }
    }

    private static bool HasFlag(string[] args, string flag)
    {
        for (int i = 0; i < args.Length; i++)
        {
            if (string.Equals(args[i], flag, StringComparison.OrdinalIgnoreCase))
            {
                return true;
            }
        }
        return false;
    }

    private static void ParseStartupArgs(string[] args)
    {
        for (int i = 0; i < args.Length; i++)
        {
            string arg = args[i];
            if (string.Equals(arg, "--no-autolaunch-daemon", StringComparison.OrdinalIgnoreCase))
            {
                NoAutoLaunchDaemon = true;
            }
            else if (arg.StartsWith("--page=", StringComparison.OrdinalIgnoreCase))
            {
                SetInitialPageTag(arg["--page=".Length..]);
            }
            else if (string.Equals(arg, "--page", StringComparison.OrdinalIgnoreCase) && i + 1 < args.Length)
            {
                SetInitialPageTag(args[++i]);
            }
        }
    }

    public static string ResolvePageRoute(string? rawTag)
    {
        if (string.IsNullOrWhiteSpace(rawTag))
        {
            return "appearance";
        }
        return rawTag.Trim().ToLowerInvariant() switch
        {
            "appearance" or "presets" or "material" or "layout" => "appearance",
            "behavior" or "rules" => "behavior",
            "app" or "system" => "app",
            _ => "appearance"
        };
    }

    private static void SetInitialPageTag(string? rawTag)
    {
        InitialPageTag = ResolvePageRoute(rawTag);
    }
}

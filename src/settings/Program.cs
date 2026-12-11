using System.Runtime.InteropServices;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Xaml;
using Microsoft.Windows.ApplicationModel.DynamicDependency;
using Roundly.Settings.Interop;

namespace Roundly.Settings;

public static partial class Program
{
    private const uint AttachParentProcess = 0xFFFFFFFF;

    [LibraryImport("kernel32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool AttachConsole(uint dwProcessId);

    [STAThread]
    public static int Main(string[] args)
    {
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
}

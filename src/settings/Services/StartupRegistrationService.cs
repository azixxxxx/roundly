using System.Runtime.InteropServices;
using Microsoft.Win32;
using Windows.ApplicationModel;

namespace Roundly.Settings.Services;

public static class StartupRegistrationService
{
    private const string RunKeyPath = @"Software\Microsoft\Windows\CurrentVersion\Run";
    private const string ValueName = "Roundly";
    private const string StartupTaskId = "RoundlyDaemonStartup";
    private static readonly Lazy<bool> s_isPackaged = new(DetectPackagedApp);

    public static bool IsAutoStartEnabled()
    {
        try
        {
            using RegistryKey? key = Registry.CurrentUser.OpenSubKey(RunKeyPath, writable: false);
            string? value = key?.GetValue(ValueName) as string;
            return IsAutoStartCommandValid(value, ResolveDaemonExecutablePath());
        }
        catch
        {
            return false;
        }
    }

    public static bool IsPackagedApp()
    {
        try
        {
            return s_isPackaged.Value;
        }
        catch
        {
            return false;
        }
    }

    private static bool DetectPackagedApp()
    {
        try
        {
            _ = Package.Current.Id;
            return true;
        }
        catch
        {
            return false;
        }
    }

    internal static bool IsAutoStartCommandValid(string? command, string? expectedDaemonPath)
    {
        if (string.IsNullOrWhiteSpace(command) || string.IsNullOrWhiteSpace(expectedDaemonPath))
        {
            return false;
        }

        string trimmed = command.Trim();
        if (trimmed.Length >= 2 && trimmed[0] == '"' && trimmed[^1] == '"')
        {
            trimmed = trimmed[1..^1];
        }
        if (trimmed.Length == 0)
        {
            return false;
        }

        string expected = expectedDaemonPath.Trim();
        return string.Equals(trimmed, expected, StringComparison.OrdinalIgnoreCase) &&
               File.Exists(expected);
    }

    internal static string GetBuildPresetForArchitecture(Architecture architecture)
        => architecture == Architecture.Arm64 ? "arm64-release" : "x64-release";

    public static async Task<bool> IsAutoStartEnabledAsync()
    {
        if (IsPackagedApp())
        {
            try
            {
                StartupTask task = await StartupTask.GetAsync(StartupTaskId);
                return task.State is StartupTaskState.Enabled or StartupTaskState.EnabledByPolicy;
            }
            catch
            {
                return false;
            }
        }

        return IsAutoStartEnabled();
    }

    public static async Task<(bool Success, string Message)> SetAutoStartEnabledAsync(bool enable)
    {
        if (IsPackagedApp())
        {
            try
            {
                StartupTask task = await StartupTask.GetAsync(StartupTaskId);
                if (enable)
                {
                    StartupTaskState state = task.State;
                    if (state is StartupTaskState.Disabled or StartupTaskState.DisabledByUser)
                    {
                        if (state == StartupTaskState.DisabledByUser)
                        {
                            return (false, StringsService.Get("Startup_DisabledInSettings"));
                        }
                        state = await task.RequestEnableAsync();
                    }

                    return state switch
                    {
                        StartupTaskState.Enabled or StartupTaskState.EnabledByPolicy =>
                            (true, StringsService.Get("Startup_MsixEnabled")),
                        StartupTaskState.DisabledByUser =>
                            (false, StringsService.Get("Startup_DeclinedInWindows")),
                        StartupTaskState.DisabledByPolicy =>
                            (false, StringsService.Get("Startup_BlockedByPolicy")),
                        _ => (false, StringsService.Format("Startup_EnableFailedFormat", state))
                    };
                }
                else
                {
                    if (task.State == StartupTaskState.Enabled)
                    {
                        task.Disable();
                    }
                    else if (task.State == StartupTaskState.EnabledByPolicy)
                    {
                        return (false, StringsService.Get("Startup_PinnedByPolicy"));
                    }
                    return (true, StringsService.Get("Startup_MsixDisabled"));
                }
            }
            catch (Exception ex)
            {
                return (false, StringsService.Format("Startup_MsixErrorFormat", ex.Message));
            }
        }

        return SetAutoStartEnabled(enable);
    }

    public static (bool Success, string Message) SetAutoStartEnabled(bool enable)
    {
        try
        {
            using RegistryKey? key = Registry.CurrentUser.OpenSubKey(RunKeyPath, writable: true)
                ?? Registry.CurrentUser.CreateSubKey(RunKeyPath);

            if (key == null)
            {
                return (false, StringsService.Get("Startup_HkcuOpenFailed"));
            }

            if (enable)
            {
                string daemonPath = ResolveDaemonExecutablePath();
                key.SetValue(ValueName, $"\"{daemonPath}\"");
                return (true, StringsService.Format("Startup_EnabledPathFormat", daemonPath));
            }
            else
            {
                if (key.GetValue(ValueName) != null)
                {
                    key.DeleteValue(ValueName, throwOnMissingValue: false);
                }
                return (true, StringsService.Get("Startup_Disabled"));
            }
        }
        catch (Exception ex)
        {
            return (false, StringsService.Format("Startup_ErrorFormat", ex.Message));
        }
    }

    public static string ResolveDaemonExecutablePath()
    {
        string baseDir = AppContext.BaseDirectory;
        string besideExe = Path.Combine(baseDir, "roundlyd.exe");
        if (File.Exists(besideExe))
        {
            return besideExe;
        }

        DirectoryInfo? dir = new DirectoryInfo(baseDir);
        string buildPreset = GetBuildPresetForArchitecture(RuntimeInformation.ProcessArchitecture);
        for (int depth = 0; depth < 6 && dir != null; depth++)
        {
            string buildBin = Path.Combine(dir.FullName, "build", buildPreset, "bin", "roundlyd.exe");
            if (File.Exists(buildBin))
            {
                return buildBin;
            }
            dir = dir.Parent;
        }

        return besideExe;
    }
}

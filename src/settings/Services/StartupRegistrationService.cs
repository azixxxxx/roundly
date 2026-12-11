using Microsoft.Win32;
using Windows.ApplicationModel;

namespace Roundly.Settings.Services;

public static class StartupRegistrationService
{
    private const string RunKeyPath = @"Software\Microsoft\Windows\CurrentVersion\Run";
    private const string ValueName = "Roundly";
    private const string StartupTaskId = "RoundlyDaemonStartup";

    public static bool IsAutoStartEnabled()
    {
        try
        {
            using RegistryKey? key = Registry.CurrentUser.OpenSubKey(RunKeyPath, writable: false);
            return key?.GetValue(ValueName) is string value && !string.IsNullOrWhiteSpace(value);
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
            _ = Package.Current.Id;
            return true;
        }
        catch
        {
            return false;
        }
    }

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
                            return (false, "Автозапуск отключён пользователем в параметрах Windows (Диспетчер задач -> Автозагрузка).");
                        }
                        state = await task.RequestEnableAsync();
                    }

                    return state switch
                    {
                        StartupTaskState.Enabled or StartupTaskState.EnabledByPolicy =>
                            (true, "Автозапуск службы Roundly через MSIX StartupTask включён."),
                        StartupTaskState.DisabledByUser =>
                            (false, "Автозапуск отклонён в параметрах Windows."),
                        StartupTaskState.DisabledByPolicy =>
                            (false, "Автозапуск запрещён групповой политикой."),
                        _ => (false, $"Не удалось включить автозапуск ({state}).")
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
                        return (false, "Автозапуск закреплён групповой политикой.");
                    }
                    return (true, "Автозапуск MSIX StartupTask отключён.");
                }
            }
            catch (Exception ex)
            {
                return (false, $"Ошибка MSIX StartupTask: {ex.Message}");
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
                return (false, "Не удалось открыть ветку реестра автозапуска HKCU.");
            }

            if (enable)
            {
                string daemonPath = ResolveDaemonExecutablePath();
                key.SetValue(ValueName, $"\"{daemonPath}\"");
                return (true, $"Автозапуск включён ({daemonPath}).");
            }
            else
            {
                if (key.GetValue(ValueName) != null)
                {
                    key.DeleteValue(ValueName, throwOnMissingValue: false);
                }
                return (true, "Автозапуск с Windows отключён.");
            }
        }
        catch (Exception ex)
        {
            return (false, $"Ошибка изменения автозапуска: {ex.Message}");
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
        for (int depth = 0; depth < 6 && dir != null; depth++)
        {
            string buildBin = Path.Combine(dir.FullName, "build", "x64-release", "bin", "roundlyd.exe");
            if (File.Exists(buildBin))
            {
                return buildBin;
            }
            dir = dir.Parent;
        }

        return besideExe;
    }
}

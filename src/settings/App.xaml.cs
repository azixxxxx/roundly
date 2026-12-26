using Microsoft.UI.Xaml;

namespace Roundly.Settings;

public partial class App : Application
{
    public Window? MainWindowInstance { get; private set; }

    public App()
    {
        InitializeComponent();
        UnhandledException += OnUnhandledException;
    }

    protected override void OnLaunched(LaunchActivatedEventArgs args)
    {
        MainWindowInstance = new MainWindow();
        MainWindowInstance.Activate();
    }

    private static void OnUnhandledException(object sender, Microsoft.UI.Xaml.UnhandledExceptionEventArgs e)
    {
        try
        {
            string logDir = System.IO.Path.Combine(
                System.Environment.GetFolderPath(System.Environment.SpecialFolder.LocalApplicationData),
                "Roundly", "logs");
            System.IO.Directory.CreateDirectory(logDir);
            System.IO.File.AppendAllText(
                System.IO.Path.Combine(logDir, "settings_crash.log"),
                $"[{System.DateTime.Now:yyyy-MM-dd HH:mm:ss.fff}] {e.Message}\r\n{e.Exception}\r\n\r\n");
        }
        catch { }
        System.Diagnostics.Debug.WriteLine($"Roundly.Settings unhandled exception: {e.Exception}");
    }
}

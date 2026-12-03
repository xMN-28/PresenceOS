using Microsoft.UI.Xaml;

namespace PresenceOS.Fluent;

public partial class App : Application
{
    private SettingsWindow? _window;
    public App()
    {
        Trace("Application constructed");
        var theme = Environment.GetEnvironmentVariable("PRESENCEOS_DIAGNOSTIC_THEME");
        if (theme == "Light") RequestedTheme = ApplicationTheme.Light;
        if (theme == "Dark") RequestedTheme = ApplicationTheme.Dark;
        InitializeComponent();
        UnhandledException += (_, args) => Trace($"WinUI exception: {args.Exception}");
        Trace("XAML resources loaded");
    }
    protected override void OnLaunched(LaunchActivatedEventArgs args)
    {
        try
        {
            Trace("Settings activation requested");
            _window = new SettingsWindow();
            Trace("Settings window constructed");
            _window.Activate();
            Trace("Settings window activated");
            _window.InitializeSession();
        }
        catch (Exception error)
        {
            Trace(error.ToString());
            throw;
        }
    }
    internal static void Trace(string message)
    {
        var path = Environment.GetEnvironmentVariable("PRESENCEOS_DIAGNOSTIC_TRACE");
        if (string.IsNullOrWhiteSpace(path)) return;
        try { File.AppendAllText(path, $"[{Environment.ProcessId}] {message}{Environment.NewLine}"); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }
}

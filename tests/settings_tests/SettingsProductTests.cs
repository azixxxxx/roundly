using System.IO.Compression;
using System.Runtime.CompilerServices;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Text.RegularExpressions;
using System.Xml.Linq;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;
using Roundly.Settings.Services;

namespace Roundly.Settings.Tests;

[JsonSourceGenerationOptions(WriteIndented = true, PropertyNamingPolicy = JsonKnownNamingPolicy.CamelCase)]
[JsonSerializable(typeof(RoundlyConfigDto))]
internal sealed partial class TestJsonContext : JsonSerializerContext
{
}

internal static partial class Program
{
    private static int g_passed;
    private static int g_failed;

    [GeneratedRegex(@"[\u0400-\u04FF]")]
    private static partial Regex CyrillicRegex();

    private static void Check(bool condition, string message, [CallerLineNumber] int line = 0)
    {
        if (condition)
        {
            g_passed++;
        }
        else
        {
            g_failed++;
            Console.Error.WriteLine($"[FAIL line {line}] {message}");
        }
    }

    private static string FindRepoRoot()
    {
        string? probe = AppContext.BaseDirectory;
        for (int i = 0; i < 8 && !string.IsNullOrEmpty(probe); i++)
        {
            if (File.Exists(Path.Combine(probe, "CMakeLists.txt")) &&
                Directory.Exists(Path.Combine(probe, "src", "settings", "Strings")))
            {
                return probe;
            }
            probe = Directory.GetParent(probe)?.FullName;
        }
        throw new DirectoryNotFoundException("Could not locate Roundly repository root.");
    }

    private static Dictionary<string, string> ReadResw(string path)
    {
        XDocument doc = XDocument.Load(path);
        var map = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (XElement el in doc.Root?.Elements("data") ?? Enumerable.Empty<XElement>())
        {
            string? key = el.Attribute("name")?.Value;
            string val = el.Element("value")?.Value ?? string.Empty;
            if (!string.IsNullOrEmpty(key))
            {
                map[key] = val;
            }
        }
        return map;
    }

    private static void TestReswParityAndHygiene(string repoRoot)
    {
        Console.WriteLine("[TEST] M5 .resw parity, non-empty values, and zero m-dash...");

        string enPath = Path.Combine(repoRoot, "src", "settings", "Strings", "en-US", "Resources.resw");
        string ruPath = Path.Combine(repoRoot, "src", "settings", "Strings", "ru-RU", "Resources.resw");
        Check(File.Exists(enPath), $"Missing {enPath}");
        Check(File.Exists(ruPath), $"Missing {ruPath}");

        var en = ReadResw(enPath);
        var ru = ReadResw(ruPath);
        Check(en.Count >= 350, $"Expected >= 350 keys in en-US, got {en.Count}");
        Check(en.Count == ru.Count, $"Key count mismatch: en-US={en.Count}, ru-RU={ru.Count}");

        foreach (string key in en.Keys)
        {
            Check(ru.ContainsKey(key), $"Missing key in ru-RU: {key}");
            Check(!string.IsNullOrWhiteSpace(en[key]), $"Empty value in en-US: {key}");
            Check(!en[key].Contains('\u2014'), $"Forbidden m-dash in en-US[{key}]");
        }
        foreach (string key in ru.Keys)
        {
            Check(en.ContainsKey(key), $"Extra key in ru-RU missing from en-US: {key}");
            Check(!string.IsNullOrWhiteSpace(ru[key]), $"Empty value in ru-RU: {key}");
            Check(!ru[key].Contains('\u2014'), $"Forbidden m-dash in ru-RU[{key}]");
        }

        string rcPath = Path.Combine(repoRoot, "src", "daemon", "roundlyd.rc");
        Check(File.Exists(rcPath), "Missing src/daemon/roundlyd.rc");
        string rcText = File.ReadAllText(rcPath, Encoding.UTF8);
        Check(rcText.Contains("LANG_ENGLISH", StringComparison.Ordinal), "roundlyd.rc missing LANG_ENGLISH");
        Check(rcText.Contains("LANG_RUSSIAN", StringComparison.Ordinal), "roundlyd.rc missing LANG_RUSSIAN");
        Check(!rcText.Contains('\u2014'), "Forbidden m-dash in roundlyd.rc");
    }

    private static void TestStringsServiceCultureSwitching()
    {
        Console.WriteLine("[TEST] M5 StringsService runtime locale switching...");
        try
        {
            StringsService.CultureOverride = "en-US";
            Check(StringsService.Get("MainWindow_Title") == "Roundly - Taskbar Settings", "en-US MainWindow_Title mismatch");
            Check(StringsService.Get("NavAppearance.Content") == "Appearance", "en-US NavAppearance.Content mismatch");
            Check(StringsService.Get("NavBehavior.Content") == "Behavior", "en-US NavBehavior.Content mismatch");
            Check(StringsService.Get("NavApp.Content") == "App", "en-US NavApp.Content mismatch");
            Check(StringsService.Get("Shell_StatusActive") == "Active", "en-US Shell_StatusActive mismatch");

            StringsService.CultureOverride = "ru-RU";
            Check(StringsService.Get("MainWindow_Title") == "Roundly - Настройки панели задач", "ru-RU MainWindow_Title mismatch");
            Check(StringsService.Get("NavAppearance.Content") == "Оформление", "ru-RU NavAppearance.Content mismatch");
            Check(StringsService.Get("NavBehavior.Content") == "Поведение", "ru-RU NavBehavior.Content mismatch");
            Check(StringsService.Get("NavApp.Content") == "Приложение", "ru-RU NavApp.Content mismatch");
            Check(StringsService.Get("Shell_StatusPaused") == "На паузе", "ru-RU Shell_StatusPaused mismatch");

            Check(StringsService.GetForCulture("NavBehavior.Content", "de-DE") == "Behavior", "Unsupported culture did not fall back to en-US");
        }
        finally
        {
            StringsService.CultureOverride = null;
        }
    }

    private static void TestZeroCyrillicInSourceAndNoT3InUi(string repoRoot)
    {
        Console.WriteLine("[TEST] M5 zero hardcoded Cyrillic, zero {Binding}, 1:1 x:Uid & T3 hidden (D8)...");

        string settingsDir = Path.Combine(repoRoot, "src", "settings");
        var enResw = ReadResw(Path.Combine(settingsDir, "Strings", "en-US", "Resources.resw"));
        var ruResw = ReadResw(Path.Combine(settingsDir, "Strings", "ru-RU", "Resources.resw"));

        foreach (string file in Directory.EnumerateFiles(settingsDir, "*.*", SearchOption.AllDirectories))
        {
            string norm = file.Replace('\\', '/');
            if (norm.Contains("/bin/", StringComparison.OrdinalIgnoreCase) ||
                norm.Contains("/obj/", StringComparison.OrdinalIgnoreCase) ||
                norm.Contains("/Strings/", StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }
            string ext = Path.GetExtension(file);
            if (!ext.Equals(".cs", StringComparison.OrdinalIgnoreCase) &&
                !ext.Equals(".xaml", StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }
            string content = File.ReadAllText(file, Encoding.UTF8);
            Check(!CyrillicRegex().IsMatch(content), $"Hardcoded Cyrillic found in {norm}");
            if (ext.Equals(".xaml", StringComparison.OrdinalIgnoreCase))
            {
                Check(!content.Contains("{Binding", StringComparison.OrdinalIgnoreCase), $"Forbidden {{Binding}} found in {norm}");
                foreach (Match uidMatch in Regex.Matches(content, @"x:Uid=""([^""]+)"""))
                {
                    string uid = uidMatch.Groups[1].Value;
                    string prefix = uid + ".";
                    Check(enResw.Keys.Any(k => k.StartsWith(prefix, StringComparison.Ordinal)), $"Missing en-US .resw keys for x:Uid=\"{uid}\" in {norm}");
                    Check(ruResw.Keys.Any(k => k.StartsWith(prefix, StringComparison.Ordinal)), $"Missing ru-RU .resw keys for x:Uid=\"{uid}\" in {norm}");
                }
            }
        }

        string daemonDir = Path.Combine(repoRoot, "src", "daemon");
        foreach (string file in Directory.EnumerateFiles(daemonDir, "*.*", SearchOption.TopDirectoryOnly))
        {
            string ext = Path.GetExtension(file);
            if (!ext.Equals(".h", StringComparison.OrdinalIgnoreCase) &&
                !ext.Equals(".cpp", StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }
            string content = File.ReadAllText(file, Encoding.UTF8);
            Check(!CyrillicRegex().IsMatch(content), $"Hardcoded Cyrillic found in {file}");
        }

        string appearanceXaml = File.ReadAllText(Path.Combine(settingsDir, "Pages", "AppearancePage.xaml"), Encoding.UTF8);
        string behaviorXaml = File.ReadAllText(Path.Combine(settingsDir, "Pages", "BehaviorPage.xaml"), Encoding.UTF8);
        string appXaml = File.ReadAllText(Path.Combine(settingsDir, "Pages", "AppPage.xaml"), Encoding.UTF8);
        foreach (var (name, xaml) in new[] { ("AppearancePage.xaml", appearanceXaml), ("BehaviorPage.xaml", behaviorXaml), ("AppPage.xaml", appXaml) })
        {
            Check(!xaml.Contains("T3", StringComparison.Ordinal), $"{name} must not expose T3");
            Check(!xaml.Contains("Live Exact", StringComparison.OrdinalIgnoreCase), $"{name} must not expose Live Exact");
        }

        Match materialTierCombo = Regex.Match(appearanceXaml, @"<ComboBox\s+x:Name=""RenderTierCombo""[\s\S]*?</ComboBox>");
        Check(materialTierCombo.Success, "RenderTierCombo block not found in AppearancePage.xaml");
        Check(!materialTierCombo.Value.Contains("Tag=\"4\"", StringComparison.Ordinal), "RenderTierCombo must not contain Tag=\"4\" (T3)");

        Match rulesTierCombo = Regex.Match(behaviorXaml, @"<ComboBox\s+x:Name=""RuleTierCombo""[\s\S]*?</ComboBox>");
        Check(rulesTierCombo.Success, "RuleTierCombo block not found in BehaviorPage.xaml");
        Check(!rulesTierCombo.Value.Contains("Tag=\"4\"", StringComparison.Ordinal), "RuleTierCombo must not contain Tag=\"4\" (T3)");

        Check(Roundly.Settings.Program.ResolvePageRoute("appearance") == "appearance", "Route appearance failed");
        Check(Roundly.Settings.Program.ResolvePageRoute("presets") == "appearance", "Legacy route presets failed");
        Check(Roundly.Settings.Program.ResolvePageRoute("material") == "appearance", "Legacy route material failed");
        Check(Roundly.Settings.Program.ResolvePageRoute("layout") == "appearance", "Legacy route layout failed");
        Check(Roundly.Settings.Program.ResolvePageRoute("behavior") == "behavior", "Route behavior failed");
        Check(Roundly.Settings.Program.ResolvePageRoute("rules") == "behavior", "Legacy route rules failed");
        Check(Roundly.Settings.Program.ResolvePageRoute("app") == "app", "Route app failed");
        Check(Roundly.Settings.Program.ResolvePageRoute("system") == "app", "Legacy route system failed");
    }

    private static void TestApplyStylePreservingBehavior()
    {
        Console.WriteLine("[TEST] M5 ApplyStylePreservingBehavior non-destructive rule preservation...");
        RoundlyConfigSnapshot current = PresetCatalog.MakePresetConfig(0);
        current.Enabled = 0; // User paused effects
        var customStart = new StateRuleOverride
        {
            Enabled = 1,
            Material = PresetCatalog.MakeMaterialAcrylic(),
            Layout = PresetCatalog.MakeDefaultLayout(LayoutMode.Docked)
        };
        current.SetState(DynamicStateId.StartOpen, in customStart);

        RoundlyConfigSnapshot target = PresetCatalog.MakePresetConfig(3);
        RoundlyConfigSnapshot next = AppStateService.ApplyStylePreservingBehavior(in current, in target);

        Check(next.Enabled == 0, "ApplyStylePreservingBehavior must preserve user Enabled flag");
        Check(next.ActivePresetIndex == 3, "ApplyStylePreservingBehavior must switch ActivePresetIndex");
        Check(next.BaseLayout.Mode == (uint)LayoutMode.ChromebookPill, "ApplyStylePreservingBehavior must switch BaseLayout");
        Check(next.GetState(DynamicStateId.StartOpen).Enabled == 1 &&
              next.GetState(DynamicStateId.StartOpen).Material.Material == (uint)MaterialKind.Acrylic,
              "ApplyStylePreservingBehavior must preserve customized StartOpen rule");
        Check(next.GetState(DynamicStateId.MaximizedWindow).Enabled == 1 &&
              next.GetState(DynamicStateId.MaximizedWindow).Material.Material == target.BaseMaterial.Material,
              "ApplyStylePreservingBehavior must refresh untouched default MaximizedWindow rule");
    }

    private static void TestAbiAndPresetsWithoutT3()
    {
        Console.WriteLine("[TEST] M5 15/15 ABI structs, 8 presets without T3, localized PresetCatalog...");

        StructVerificationReport abi = NativeStructs.VerifyStructSizes(throwOnMismatch: false);
        Check(abi.Items.Count == 15, $"Expected 15 ABI structs, got {abi.Items.Count}");
        Check(abi.AllPassed, $"ABI verification failed:\n{abi.FormatSummary()}");

        Check(PresetCatalog.Presets.Count == 8, $"Expected 8 presets, got {PresetCatalog.Presets.Count}");
        for (uint i = 0; i < 8; i++)
        {
            RoundlyConfigSnapshot cfg = PresetCatalog.MakePresetConfig(i);
            Check(cfg.BaseMaterial.PreferredTier != (uint)RenderTier.T3_LiveExact, $"Preset {i} uses hidden T3_LiveExact");
            for (int s = 0; s < RoundlyProtocol.DynamicStateCount; s++)
            {
                var st = cfg.GetState((DynamicStateId)s);
                Check(st.Material.PreferredTier != (uint)RenderTier.T3_LiveExact, $"Preset {i} state {s} uses hidden T3_LiveExact");
            }
        }

        try
        {
            StringsService.CultureOverride = "en-US";
            Check(PresetCatalog.Presets[6].Name == "Clear Minimal", "Preset 6 en-US Name mismatch");
            Check(PresetCatalog.Presets[0].LayoutBadge == "Islands", "Preset 0 en-US LayoutBadge mismatch");
            Check(PresetCatalog.GetRenderTierDisplayName(RenderTier.T3_LiveExact) == "Auto", "T3 display fallback in en-US mismatch");

            StringsService.CultureOverride = "ru-RU";
            Check(PresetCatalog.Presets[6].Name == "Прозрачная (Clear Minimal)", "Preset 6 ru-RU Name mismatch");
            Check(PresetCatalog.Presets[0].LayoutBadge == "Островки", "Preset 0 ru-RU LayoutBadge mismatch");
            Check(PresetCatalog.GetRenderTierDisplayName(RenderTier.T3_LiveExact) == "Авто (Auto)", "T3 display fallback in ru-RU mismatch");
        }
        finally
        {
            StringsService.CultureOverride = null;
        }
    }

    private static unsafe void TestDiagnosticsExportDefaultAndOptInAndPrivacy(string repoRoot)
    {
        Console.WriteLine("[TEST] M5 Diagnostics ZIP export (default vs opt-in *.dmp + lock-safe + PII redaction)...");

        string tempRoot = Path.Combine(Path.GetTempPath(), $"roundly_settings_diag_test_{Environment.ProcessId}");
        if (Directory.Exists(tempRoot))
        {
            Directory.Delete(tempRoot, recursive: true);
        }

        string dataDir = Path.Combine(tempRoot, "data");
        string logsDir = Path.Combine(dataDir, "logs");
        string dumpsDir = Path.Combine(dataDir, "dumps");
        Directory.CreateDirectory(logsDir);
        Directory.CreateDirectory(dumpsDir);

        try
        {
            File.WriteAllText(Path.Combine(dataDir, "config.json"), "{\"revision\":7}");
            string liveLogPath = Path.Combine(logsDir, "roundlyd.log");
            File.WriteAllText(Path.Combine(dumpsDir, "crash_sample.dmp"), "MINIDUMP_TEST_PAYLOAD");

            string profilesPath = Path.Combine(repoRoot, "profiles", "win11_profiles.json");
            var paths = new DiagnosticsExportPaths
            {
                RoundlyDataDir = dataDir,
                ProfilesFilePath = profilesPath
            };

            RoundlyConfigSnapshot cfg = PresetCatalog.MakePresetConfig(0);
            cfg.Revision = 42;
            var status = new RoundlyStatusSnapshot
            {
                ProtocolVersion = RoundlyProtocol.ProtocolVersion,
                DaemonPid = 1234,
                ExplorerPid = 5678,
                TapAttached = 1,
                ConflictDetected = 1,
                ActiveRenderTier = (uint)RenderTier.T2_BakedExact,
                LastRenderGpuMs = 0.85f,
                AppliedRevision = 42
            };
            byte[] fakeConflictPath = Encoding.UTF8.GetBytes(@"C:\Users\SecretDevUser\AppData\Local\ConflictingMod.dll");
            int copyLen = Math.Min(fakeConflictPath.Length, 63);
            for (int i = 0; i < copyLen; i++)
            {
                status.ConflictName[i] = fakeConflictPath[i];
            }
            status.ConflictName[copyLen] = 0;

            // Keep roundlyd.log open with FileShare.ReadWrite to simulate active daemon handle during export.
            using var lockedLogStream = new FileStream(liveLogPath, FileMode.Create, FileAccess.Write, FileShare.ReadWrite);
            byte[] logBytes = Encoding.UTF8.GetBytes("2026-12-11 INFO daemon ready\n");
            lockedLogStream.Write(logBytes, 0, logBytes.Length);
            lockedLogStream.Flush();

            string zipDefault = Path.Combine(tempRoot, "out_default.zip");
            StringsService.CultureOverride = "en-US";
            DiagnosticsExportResult defRes = DiagnosticsExportService.ExportAsync(
                zipDefault, cfg, status, daemonOnline: true,
                new DiagnosticsExportOptions { IncludeCrashDumps = false }, paths).GetAwaiter().GetResult();

            Check(defRes.Success, $"Default export failed: {defRes.Message}");
            Check(!defRes.IncludedCrashDumps, "Default export must not mark IncludedCrashDumps=true");
            Check(File.Exists(zipDefault), "Default ZIP was not created");

            using (var zip = ZipFile.OpenRead(zipDefault))
            {
                var names = zip.Entries.Select(e => e.FullName).ToHashSet(StringComparer.OrdinalIgnoreCase);
                Check(names.Contains("diagnostics_summary.json"), "Missing diagnostics_summary.json");
                Check(names.Contains("config.json"), "Missing config.json");
                Check(names.Contains("logs/roundlyd.log"), "Missing open-locked logs/roundlyd.log");
                Check(names.Contains("profiles/win11_profiles.json"), "Missing profiles/win11_profiles.json");
                Check(!names.Any(n => n.EndsWith(".dmp", StringComparison.OrdinalIgnoreCase)),
                    "Default diagnostics ZIP MUST NOT include *.dmp unless opt-in is enabled");

                using var reader = new StreamReader(zip.GetEntry("diagnostics_summary.json")!.Open(), Encoding.UTF8);
                string summaryJson = reader.ReadToEnd();
                using JsonDocument doc = JsonDocument.Parse(summaryJson);
                Check(!doc.RootElement.GetProperty("includeCrashDumps").GetBoolean(), "Summary JSON includeCrashDumps should be false");
                Check(doc.RootElement.GetProperty("status").GetProperty("daemonPid").GetUInt32() == 1234, "daemonPid mismatch in summary");
                string conflictOut = doc.RootElement.GetProperty("status").GetProperty("conflictName").GetString() ?? string.Empty;
                Check(!conflictOut.Contains("SecretDevUser", StringComparison.OrdinalIgnoreCase), "PII username leaked in conflictName");
                Check(!summaryJson.Contains(Environment.UserName, StringComparison.OrdinalIgnoreCase), "Host username leaked in diagnostics_summary.json");
            }

            string zipOptIn = Path.Combine(tempRoot, "out_optin.zip");
            DiagnosticsExportResult optRes = DiagnosticsExportService.ExportAsync(
                zipOptIn, cfg, status, daemonOnline: true,
                new DiagnosticsExportOptions { IncludeCrashDumps = true }, paths).GetAwaiter().GetResult();

            Check(optRes.Success, $"Opt-in export failed: {optRes.Message}");
            Check(optRes.IncludedCrashDumps, "Opt-in export should mark IncludedCrashDumps=true");

            using (var zip = ZipFile.OpenRead(zipOptIn))
            {
                var names = zip.Entries.Select(e => e.FullName).ToHashSet(StringComparer.OrdinalIgnoreCase);
                Check(names.Contains("dumps/crash_sample.dmp"), "Opt-in export MUST include dumps/crash_sample.dmp");
                using var reader = new StreamReader(zip.GetEntry("diagnostics_summary.json")!.Open(), Encoding.UTF8);
                using JsonDocument doc = JsonDocument.Parse(reader.ReadToEnd());
                Check(doc.RootElement.GetProperty("includeCrashDumps").GetBoolean(), "Summary JSON includeCrashDumps should be true");
            }
        }
        finally
        {
            StringsService.CultureOverride = null;
            if (Directory.Exists(tempRoot))
            {
                Directory.Delete(tempRoot, recursive: true);
            }
        }
    }

    private static void TestConfigSerializationRoundTrip()
    {
        Console.WriteLine("[TEST] M5 RoundlyConfigDto source-generated JSON round-trip...");
        RoundlyConfigSnapshot original = PresetCatalog.MakePresetConfig(2);
        original.Revision = 99;
        RoundlyConfigDto dto = RoundlyConfigDto.FromNative(in original);
        string json = JsonSerializer.Serialize(dto, TestJsonContext.Default.RoundlyConfigDto);
        RoundlyConfigDto? decoded = JsonSerializer.Deserialize(json, TestJsonContext.Default.RoundlyConfigDto);
        Check(decoded is not null, "JSON deserialization returned null");
        if (decoded is not null)
        {
            RoundlyConfigSnapshot roundTripped = decoded.ToNative();
            Check(roundTripped.Revision == 99, "Revision mismatch after JSON round-trip");
            Check(roundTripped.ActivePresetIndex == 2, "ActivePresetIndex mismatch");
            Check(roundTripped.BaseMaterial.Material == (uint)MaterialKind.Aero7, "Material mismatch");
            Check(roundTripped.BaseLayout.Mode == (uint)LayoutMode.Docked, "Layout mode mismatch");
            Check(roundTripped.GetState(DynamicStateId.MaximizedWindow).Enabled == 1, "MaximizedWindow override lost");
        }
    }

    [STAThread]
    public static int Main()
    {
        string repoRoot = FindRepoRoot();
        TestReswParityAndHygiene(repoRoot);
        TestStringsServiceCultureSwitching();
        TestZeroCyrillicInSourceAndNoT3InUi(repoRoot);
        TestApplyStylePreservingBehavior();
        TestAbiAndPresetsWithoutT3();
        TestDiagnosticsExportDefaultAndOptInAndPrivacy(repoRoot);
        TestConfigSerializationRoundTrip();

        Console.WriteLine($"Roundly Settings Tests: {g_passed} passed, {g_failed} failed");
        return g_failed == 0 ? 0 : 1;
    }
}

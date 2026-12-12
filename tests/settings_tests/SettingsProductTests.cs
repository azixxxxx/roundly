using System.IO.Compression;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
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
            Check(!en[key].Contains("Aero", StringComparison.OrdinalIgnoreCase), $"Forbidden Aero text in en-US[{key}]");
        }
        foreach (string key in ru.Keys)
        {
            Check(en.ContainsKey(key), $"Extra key in ru-RU missing from en-US: {key}");
            Check(!string.IsNullOrWhiteSpace(ru[key]), $"Empty value in ru-RU: {key}");
            Check(!ru[key].Contains('\u2014'), $"Forbidden m-dash in ru-RU[{key}]");
            Check(!ru[key].Contains("Aero", StringComparison.OrdinalIgnoreCase), $"Forbidden Aero text in ru-RU[{key}]");
        }

        string rcPath = Path.Combine(repoRoot, "src", "daemon", "roundlyd.rc");
        Check(File.Exists(rcPath), "Missing src/daemon/roundlyd.rc");
        string rcText = File.ReadAllText(rcPath, Encoding.UTF8);
        Check(rcText.Contains("LANG_ENGLISH", StringComparison.Ordinal), "roundlyd.rc missing LANG_ENGLISH");
        Check(rcText.Contains("LANG_RUSSIAN", StringComparison.Ordinal), "roundlyd.rc missing LANG_RUSSIAN");
        Check(!rcText.Contains('\u2014'), "Forbidden m-dash in roundlyd.rc");
        Check(!rcText.Contains("Aero", StringComparison.OrdinalIgnoreCase), "Forbidden Aero string in roundlyd.rc");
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
            string xamlNoComments = Regex.Replace(xaml, @"<!--[\s\S]*?-->", string.Empty);
            Check(!xamlNoComments.Contains("Aero", StringComparison.OrdinalIgnoreCase), $"{name} must not expose Aero");
        }

        Match materialKindCombo = Regex.Match(appearanceXaml, @"<ComboBox\s+x:Name=""MaterialKindCombo""[\s\S]*?</ComboBox>");
        Check(materialKindCombo.Success, "MaterialKindCombo block not found in AppearancePage.xaml");
        Check(!materialKindCombo.Value.Contains("Tag=\"8\"", StringComparison.Ordinal), "MaterialKindCombo must not contain Tag=\"8\" (Aero7)");

        Match ruleMaterialCombo = Regex.Match(behaviorXaml, @"<ComboBox\s+x:Name=""RuleMaterialCombo""[\s\S]*?</ComboBox>");
        Check(ruleMaterialCombo.Success, "RuleMaterialCombo block not found in BehaviorPage.xaml");
        Check(!ruleMaterialCombo.Value.Contains("Tag=\"8\"", StringComparison.Ordinal), "RuleMaterialCombo must not contain Tag=\"8\" (Aero7)");

        string appearanceCs = File.ReadAllText(Path.Combine(settingsDir, "Pages", "AppearancePage.xaml.cs"), Encoding.UTF8);
        Check(appearanceCs.Contains("Unloaded += AppearancePage_Unloaded", StringComparison.Ordinal),
            "AppearancePage.xaml.cs must attach Unloaded handler for preview lifecycle");
        Check(appearanceCs.Contains("TeardownPreview()", StringComparison.Ordinal) &&
              appearanceCs.Contains("_previewInitAttempted = false;", StringComparison.Ordinal),
            "AppearancePage.xaml.cs must call TeardownPreview() and reset _previewInitAttempted for clean re-navigation");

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

        RoundlyConfigSnapshot target = PresetCatalog.MakePresetConfig(2); // ChromeOS Pill
        RoundlyConfigSnapshot next = AppStateService.ApplyStylePreservingBehavior(in current, in target);

        Check(next.Enabled == 0, "ApplyStylePreservingBehavior must preserve user Enabled flag");
        Check(next.ActivePresetIndex == PresetCodec.EncodeSchema3(2u, 0u), "ApplyStylePreservingBehavior must switch ActivePresetIndex to Schema 3 ChromeOS Pill");
        Check(next.BaseLayout.Mode == (uint)LayoutMode.ChromebookPill, "ApplyStylePreservingBehavior must switch BaseLayout to ChromebookPill");
        Check(next.GetState(DynamicStateId.StartOpen).Enabled == 1 &&
              next.GetState(DynamicStateId.StartOpen).Material.Material == (uint)MaterialKind.Acrylic,
              "ApplyStylePreservingBehavior must preserve customized StartOpen rule");
        Check(next.GetState(DynamicStateId.MaximizedWindow).Enabled == 0 &&
              next.GetState(DynamicStateId.MaximizedWindow).Material.Material == target.BaseMaterial.Material,
              "ApplyStylePreservingBehavior must refresh untouched MaximizedWindow rule while keeping Enabled=0");

        // User explicitly enabling MaximizedWindow on untouched material must keep Enabled=1 across theme switch
        RoundlyConfigSnapshot maxEnabledCur = PresetCatalog.MakePresetConfig(0);
        StateRuleOverride maxOn = maxEnabledCur.GetState(DynamicStateId.MaximizedWindow);
        maxOn.Enabled = 1;
        maxEnabledCur.SetState(DynamicStateId.MaximizedWindow, in maxOn);
        RoundlyConfigSnapshot maxEnabledNext = AppStateService.ApplyStylePreservingBehavior(in maxEnabledCur, in target);
        Check(maxEnabledNext.GetState(DynamicStateId.MaximizedWindow).Enabled == 1,
            "ApplyStylePreservingBehavior must preserve explicit user Enabled=1 on MaximizedWindow");
    }

    private static unsafe void TestAbiAndPresetsWithoutT3()
    {
        Console.WriteLine("[TEST] M5 15/15 ABI structs, 6 permanent presets without T3/Aero, localized PresetCatalog...");

        StructVerificationReport abi = NativeStructs.VerifyStructSizes(throwOnMismatch: false);
        Check(abi.Items.Count == 15, $"Expected 15 ABI structs, got {abi.Items.Count}");
        Check(abi.AllPassed, $"ABI verification failed:\n{abi.FormatSummary()}");
        Check(sizeof(GlassMaterialParams) == 76, $"Expected GlassMaterialParams == 76 B, got {sizeof(GlassMaterialParams)}");
        Check(sizeof(LayoutGeometryParams) == 144, $"Expected LayoutGeometryParams == 144 B, got {sizeof(LayoutGeometryParams)}");
        Check(sizeof(RoundlyConfigSnapshot) == 1804, $"Expected RoundlyConfigSnapshot == 1804 B, got {sizeof(RoundlyConfigSnapshot)}");
        Check(sizeof(RoundlyLayoutFrame) == 2084, $"Expected RoundlyLayoutFrame == 2084 B, got {sizeof(RoundlyLayoutFrame)}");
        Check(sizeof(RoundlyStatusSnapshot) == 144, $"Expected RoundlyStatusSnapshot == 144 B, got {sizeof(RoundlyStatusSnapshot)}");

        Check(PresetCatalog.Presets.Count == 6, $"Expected 6 permanent presets, got {PresetCatalog.Presets.Count}");
        uint[] expectedIds = [0u, 2u, 3u, 4u, 5u, 6u];
        for (int idx = 0; idx < expectedIds.Length; idx++)
        {
            PresetDescriptor desc = PresetCatalog.Presets[idx];
            Check(desc.Index == expectedIds[idx], $"Preset card {idx} expected permanent ID {expectedIds[idx]}, got {desc.Index}");
            Check(!desc.Name.Contains("Aero", StringComparison.OrdinalIgnoreCase), $"Preset {desc.Index} Name contains Aero");
            Check(!desc.MaterialBadge.Contains("Aero", StringComparison.OrdinalIgnoreCase), $"Preset {desc.Index} MaterialBadge contains Aero");

            RoundlyConfigSnapshot cfg = PresetCatalog.MakePresetConfig(desc.Index);
            Check(PresetCodec.GetSchema(cfg.ActivePresetIndex) == PresetCodec.PresetSchemaV3, $"Preset {desc.Index} not encoded as Schema 3");
            Check(PresetCodec.GetTheme(cfg.ActivePresetIndex) == desc.Index, $"Preset {desc.Index} decoded theme mismatch");
            Check(cfg.BaseLayout.StyleTrayOverflow == 0u, $"Preset {desc.Index} StyleTrayOverflow must be 0");
            Check(cfg.BaseMaterial.Material != (uint)MaterialKind.Aero7, $"Preset {desc.Index} uses deprecated Aero7");
            Check((cfg.BaseMaterial.AeroReflections & 1u) == 0u, $"Preset {desc.Index} sets deprecated bit 0");
            Check(cfg.BaseMaterial.PreferredTier != (uint)RenderTier.T3_LiveExact, $"Preset {desc.Index} uses hidden T3_LiveExact");
            Check(cfg.GetState(DynamicStateId.MaximizedWindow).Enabled == 0u, $"Preset {desc.Index} MaximizedWindow default must be disabled");
            for (int s = 0; s < RoundlyProtocol.DynamicStateCount; s++)
            {
                var st = cfg.GetState((DynamicStateId)s);
                Check(st.Layout.StyleTrayOverflow == 0u, $"Preset {desc.Index} state {s} StyleTrayOverflow must be 0");
                Check(st.Material.PreferredTier != (uint)RenderTier.T3_LiveExact, $"Preset {desc.Index} state {s} uses hidden T3_LiveExact");
            }
        }
        Check(PresetCatalog.GetPresetDescriptor(1u) is null, "Reserved ID 1 must not appear in PresetCatalog");

        try
        {
            StringsService.CultureOverride = "en-US";
            PresetDescriptor? clearDesc = PresetCatalog.GetPresetDescriptor(5u);
            Check(clearDesc is not null && clearDesc.Name == "Clear Minimal", "Preset 5 en-US Name mismatch");
            Check(PresetCatalog.Presets[0].LayoutBadge == "Islands", "Preset 0 en-US LayoutBadge mismatch");
            Check(PresetCatalog.GetPresetDescriptor(2u)?.LayoutBadge == "Capsule", "Preset 2 en-US LayoutBadge must be Capsule");
            Check(PresetCatalog.GetRenderTierDisplayName(RenderTier.T3_LiveExact) == "Auto", "T3 display fallback in en-US mismatch");

            StringsService.CultureOverride = "ru-RU";
            clearDesc = PresetCatalog.GetPresetDescriptor(5u);
            Check(clearDesc is not null && clearDesc.Name == "Прозрачная (Clear Minimal)", "Preset 5 ru-RU Name mismatch");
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
        RoundlyConfigSnapshot original = PresetCatalog.MakePresetConfig(6); // Fluent Acrylic
        original.Revision = 99;
        RoundlyConfigDto dto = RoundlyConfigDto.FromNative(in original);
        string json = JsonSerializer.Serialize(dto, TestJsonContext.Default.RoundlyConfigDto);
        RoundlyConfigDto? decoded = JsonSerializer.Deserialize(json, TestJsonContext.Default.RoundlyConfigDto);
        Check(decoded is not null, "JSON deserialization returned null");
        if (decoded is not null)
        {
            RoundlyConfigSnapshot roundTripped = decoded.ToNative();
            Check(roundTripped.Revision == 99, "Revision mismatch after JSON round-trip");
            Check(roundTripped.ActivePresetIndex == PresetCodec.EncodeSchema3(6u, 0u), "ActivePresetIndex mismatch");
            Check(roundTripped.BaseMaterial.Material == (uint)MaterialKind.Acrylic, "Material mismatch");
            Check(roundTripped.BaseLayout.Mode == (uint)LayoutMode.ChromebookPill, "Layout mode mismatch");
            Check(roundTripped.GetState(DynamicStateId.MaximizedWindow).Enabled == 0, "MaximizedWindow default should be disabled");
        }
    }

    private static unsafe void TestPhase3CodecMigrationCacheAndPreview(string repoRoot)
    {
        Console.WriteLine("[TEST] Phase 3 C# PresetCodec parity, migration, LocalConfigCache & RenderPreviewBridge...");

        // 1. PresetCodec Schema 3 & CompactDockPref parity
        Check(PresetCodec.OrderedThemeIds.SequenceEqual(new uint[] { 0u, 2u, 3u, 4u, 5u, 6u }), "OrderedThemeIds mismatch");
        Check(!PresetCodec.IsValidThemeId(1u) && !PresetCodec.IsValidThemeId(7u), "Invalid theme IDs accepted");
        Check(PresetCodec.EncodeSchema3(0u, 100u) == 0x03006400u, "Liquid Glass 100% code mismatch");
        Check(PresetCodec.ResolveCompactDockEnabled(0x03000000u), "Liquid Glass compact default must be true");
        Check(!PresetCodec.ResolveCompactDockEnabled(0x03000002u), "ChromeOS Pill compact default must be false");
        Check(!PresetCodec.ResolveCompactDockEnabled(0x03000005u), "Clear Minimal compact default must be false");
        Check(!PresetCodec.ResolveCompactDockEnabled(PresetCodec.WithCompactPref(0x03000000u, CompactDockPref.ExplicitOff)), "ExplicitOff failed");
        Check(PresetCodec.ResolveCompactDockEnabled(PresetCodec.WithCompactPref(0x03000002u, CompactDockPref.ExplicitOn)), "ExplicitOn failed");
        Check(!PresetCodec.ResolveCompactDockEnabled(0x03030002u), "Reserved compact pref 11 must fall back to theme default");

        // 2. Migration across legacy 0..7 + Schema 1/2 + idempotency + future schema > 3
        uint[] legacyExpected = [0u, 0u, 6u, 2u, 3u, 4u, 5u, 6u];
        for (uint leg = 0; leg <= 7; leg++)
        {
            RoundlyConfigSnapshot cfg = PresetCatalog.MakePresetConfig(0);
            cfg.ActivePresetIndex = leg;
            if (leg == 1u)
            {
                cfg.BaseMaterial = new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.LiquidGlassIos27,
                    PreferredTier = (uint)RenderTier.Auto,
                    Refraction = 14.0f,
                    EdgeWidth = 14.0f,
                    Dispersion = 1.0f,
                    Blur = 4.0f,
                    Saturation = 1.25f,
                    SmoothK = 4.0f,
                    TintR = 0.90f,
                    TintG = 0.93f,
                    TintB = 0.98f,
                    TintOpacity = 0.24f,
                    RimDarkening = 0.28f,
                    SpecularIntensity = 0.85f,
                    SpecularSharpness = 32.0f,
                    Fresnel = 0.85f,
                    LightDirX = -0.6f,
                    LightDirY = -0.8f
                };
            }
            else if (leg == 2u)
            {
                cfg.BaseMaterial = PresetCatalog.MakeMaterialAcrylic();
                cfg.BaseMaterial.Material = (uint)MaterialKind.Aero7;
                cfg.BaseMaterial.AeroReflections = 1u;
            }
            StateRuleOverride rule = cfg.GetState(DynamicStateId.StartOpen);
            rule.Material.Material = (uint)MaterialKind.Aero7;
            rule.Material.AeroReflections = 0x5u;
            rule.Layout.StyleTrayOverflow = 1u;
            cfg.SetState(DynamicStateId.StartOpen, in rule);

            Check(PresetCatalog.MigrateConfigSnapshot(ref cfg), $"Legacy {leg} should migrate");
            Check(PresetCodec.GetSchema(cfg.ActivePresetIndex) == PresetCodec.PresetSchemaV3, $"Legacy {leg} schema != 3");
            Check(PresetCodec.GetTheme(cfg.ActivePresetIndex) == legacyExpected[leg], $"Legacy {leg} theme mismatch");
            if (leg == 1u)
            {
                Check(PresetCodec.GetVariant(cfg.ActivePresetIndex) == 100u, "Legacy 1 variant must be 100");
            }
            Check(cfg.GetState(DynamicStateId.StartOpen).Layout.StyleTrayOverflow == 0u, "Migration must clear StyleTrayOverflow");
            Check(cfg.GetState(DynamicStateId.StartOpen).Material.Material == (uint)MaterialKind.Acrylic, "Migration must convert Aero7 rule to Acrylic");
            Check(cfg.GetState(DynamicStateId.StartOpen).Material.AeroReflections == 0x4u, "Migration must clear bit 0 only");
            Check(!PresetCatalog.MigrateConfigSnapshot(ref cfg), $"Legacy {leg} 2nd pass not idempotent");
        }

        // Exact Schema 1/2 checks + custom color preserved + unknown future schema untouched
        RoundlyConfigSnapshot s2Clear = PresetCatalog.MakePresetConfig(5u);
        s2Clear.ActivePresetIndex = 0x02000005u;
        Check(PresetCatalog.MigrateConfigSnapshot(ref s2Clear), "Schema 2 clear should migrate");
        Check(s2Clear.ActivePresetIndex == 0x03000005u, "0x02000005 must map cleanly to 0x03000005");
        Check(!PresetCatalog.MigrateConfigSnapshot(ref s2Clear), "Schema 2 clear 2nd pass not idempotent");

        RoundlyConfigSnapshot s1Aero = PresetCatalog.MakePresetConfig(6u);
        s1Aero.ActivePresetIndex = 0x01000001u;
        s1Aero.BaseMaterial.TintR = 0.25f;
        Check(PresetCatalog.MigrateConfigSnapshot(ref s1Aero), "Schema 1 Aero custom tint should migrate");
        Check(PresetCodec.GetTheme(s1Aero.ActivePresetIndex) == 6u && PresetCodec.GetVariant(s1Aero.ActivePresetIndex) == PresetCodec.VariantCustom,
            "Custom Schema 1 Aero must preserve custom variant");
        Check(Math.Abs(s1Aero.BaseMaterial.TintR - 0.25f) < 1e-5f, "Custom TintR lost during migration");

        RoundlyConfigSnapshot futureCfg = PresetCatalog.MakePresetConfig(2u);
        futureCfg.ActivePresetIndex = 0x04020302u;
        futureCfg.BaseLayout.StyleTrayOverflow = 1u;
        Check(!PresetCatalog.MigrateConfigSnapshot(ref futureCfg), "Future schema > 3 must remain untouched");
        Check(futureCfg.ActivePresetIndex == 0x04020302u && futureCfg.BaseLayout.StyleTrayOverflow == 1u,
            "Future schema > 3 fields were modified");

        // 3. LocalConfigCache precedence, .bak-pre-schema3 backup & future-schema guard
        string cacheRoot = Path.Combine(Path.GetTempPath(), $"roundly_cs_cache_test_{Environment.ProcessId}");
        if (Directory.Exists(cacheRoot)) Directory.Delete(cacheRoot, recursive: true);
        Directory.CreateDirectory(cacheRoot);
        try
        {
            string mainPath = Path.Combine(cacheRoot, "config.json");
            string cachePath = Path.Combine(cacheRoot, "settings_ui_cache.json");

            RoundlyConfigSnapshot cacheLegacy = PresetCatalog.MakePresetConfig(5u);
            cacheLegacy.ActivePresetIndex = 0x02000005u;
            string preSchemaJson = JsonSerializer.Serialize(RoundlyConfigDto.FromNative(in cacheLegacy), TestJsonContext.Default.RoundlyConfigDto);
            File.WriteAllText(cachePath, preSchemaJson);

            RoundlyConfigSnapshot mainCfg = PresetCatalog.MakePresetConfig(3u);
            mainCfg.Revision = 55;
            File.WriteAllText(mainPath, JsonSerializer.Serialize(RoundlyConfigDto.FromNative(in mainCfg), TestJsonContext.Default.RoundlyConfigDto));

            RoundlyConfigSnapshot? loadedMain = LocalConfigCache.TryLoad(mainPath, cachePath);
            Check(loadedMain.HasValue && loadedMain.Value.Revision == 55 &&
                  loadedMain.Value.ActivePresetIndex == 0x03000003u, "Main config must take precedence over cache");

            RoundlyConfigSnapshot migratedSave = PresetCatalog.MakePresetConfig(5u);
            LocalConfigCache.TrySave(in migratedSave, cachePath, mainConfigPath: null);
            string backupPath = cachePath + LocalConfigCache.PreSchema3BackupSuffix;
            Check(File.Exists(backupPath), "LocalConfigCache.TrySave must create .bak-pre-schema3 backup before overwriting pre-Schema 3 cache");
            Check(File.ReadAllText(backupPath) == preSchemaJson, ".bak-pre-schema3 did not preserve original content");

            string futPath = Path.Combine(cacheRoot, "future_cache.json");
            RoundlyConfigSnapshot futDisk = PresetCatalog.MakePresetConfig(2u);
            futDisk.ActivePresetIndex = 0x05000002u;
            string futJson = JsonSerializer.Serialize(RoundlyConfigDto.FromNative(in futDisk), TestJsonContext.Default.RoundlyConfigDto);
            File.WriteAllText(futPath, futJson);
            LocalConfigCache.TrySave(in migratedSave, futPath, mainConfigPath: null);
            Check(File.ReadAllText(futPath) == futJson, "LocalConfigCache.TrySave must never overwrite future schema > 3 disk file");
        }
        finally
        {
            if (Directory.Exists(cacheRoot)) Directory.Delete(cacheRoot, recursive: true);
        }

        // 4. RenderPreviewBridge lifecycle & native export verification
        using (var bridge = new RenderPreviewBridge())
        {
            Check(!bridge.IsBound, "Fresh RenderPreviewBridge must be unbound");
            Check(!bridge.SetEdge(3u), "Unbound RenderPreviewBridge.SetEdge must return false safely");
            Check(!bridge.RenderFrame(out _), "Unbound RenderPreviewBridge.RenderFrame must return false safely");
            bridge.Dispose();
            bridge.Dispose(); // idempotent Dispose
        }

        string archFolder = RuntimeInformation.ProcessArchitecture == Architecture.Arm64 ? "arm64-release" : "x64-release";
        string expectedNativeDll = Path.Combine(repoRoot, "build", archFolder, "bin", "roundly_render_core.dll");
        if (File.Exists(expectedNativeDll) || File.Exists(Path.Combine(AppContext.BaseDirectory, "roundly_render_core.dll")))
        {
            Check(RenderPreviewBridge.EnsureNativeLibraryLoaded(out string diag), $"EnsureNativeLibraryLoaded failed: {diag}");
            string dllToInspect = File.Exists(expectedNativeDll) ? expectedNativeDll : Path.Combine(AppContext.BaseDirectory, "roundly_render_core.dll");
            Check(NativeLibrary.TryLoad(dllToInspect, out nint mod), $"NativeLibrary.TryLoad failed for {dllToInspect}");
            if (mod != nint.Zero)
            {
                try
                {
                    Check(NativeLibrary.TryGetExport(mod, "RoundlyPreview_SetEdge", out nint setEdgePtr) && setEdgePtr != nint.Zero,
                        "roundly_render_core.dll missing RoundlyPreview_SetEdge export");
                    Check(NativeLibrary.TryGetExport(mod, "RoundlyPreview_Create", out nint createPtr) && createPtr != nint.Zero,
                        "roundly_render_core.dll missing RoundlyPreview_Create export");
                    Check(NativeLibrary.TryGetExport(mod, "RoundlyPreview_SetScale", out nint setScalePtr) && setScalePtr != nint.Zero,
                        "roundly_render_core.dll missing RoundlyPreview_SetScale export");
                    Check(NativeLibrary.TryGetExport(mod, "RoundlyPreview_UpdateConfig", out nint updPtr) && updPtr != nint.Zero,
                        "roundly_render_core.dll missing RoundlyPreview_UpdateConfig export");
                    Check(NativeLibrary.TryGetExport(mod, "RoundlyPreview_RenderFrame", out nint rndPtr) && rndPtr != nint.Zero,
                        "roundly_render_core.dll missing RoundlyPreview_RenderFrame export");
                    Check(NativeLibrary.TryGetExport(mod, "RoundlyPreview_Destroy", out nint destroyPtr) && destroyPtr != nint.Zero,
                        "roundly_render_core.dll missing RoundlyPreview_Destroy export");

                    var fnCreate = (delegate* unmanaged[Stdcall]<uint, uint, nint>)createPtr;
                    var fnSetScale = (delegate* unmanaged[Stdcall]<nint, float, float, int>)setScalePtr;
                    var fnSetEdge = (delegate* unmanaged[Stdcall]<nint, uint, int>)setEdgePtr;
                    var fnUpdateCfg = (delegate* unmanaged[Stdcall]<nint, RoundlyConfigSnapshot*, int>)updPtr;
                    var fnRenderFrame = (delegate* unmanaged[Stdcall]<nint, float*, int>)rndPtr;
                    var fnDestroy = (delegate* unmanaged[Stdcall]<nint, void>)destroyPtr;

                    RoundlyConfigSnapshot prevCfg = PresetCatalog.MakePresetConfig(0);
                    for (int cycle = 0; cycle < 5; cycle++)
                    {
                        nint h = fnCreate(320u, 88u);
                        Check(h != nint.Zero, $"RoundlyPreview_Create returned null at cycle {cycle}");
                        if (h != nint.Zero)
                        {
                            Check(fnSetScale(h, 0.8f, 0.8f) >= 0, $"SetScale failed at cycle {cycle}");
                            Check(fnSetEdge(h, (uint)(cycle % 4)) >= 0, $"SetEdge failed at cycle {cycle}");
                            Check(fnSetEdge(h, 4u) < 0, $"SetEdge(4) should reject invalid edge at cycle {cycle}");
                            Check(fnUpdateCfg(h, &prevCfg) >= 0, $"UpdateConfig failed at cycle {cycle}");
                            float gpuMs = 0f;
                            Check(fnRenderFrame(h, &gpuMs) >= 0, $"RenderFrame failed at cycle {cycle}");
                            fnDestroy(h);
                        }
                    }
                }
                finally
                {
                    NativeLibrary.Free(mod);
                }
            }
        }
    }

    private static void TestV1002UiHelpersAndPriorityParity(string repoRoot)
    {
        Console.WriteLine("[TEST] v1.0.0.2 UI helpers (LightDirectionPadMath, CornerRadiusSentinel, priority order, zero duplicate controls)...");

        // 1. LightDirectionPadMath corners [-1, 1]^2 & round-trip
        var (uTopLeft, vTopLeft) = LightDirectionPadMath.ToNormalized(-1.0f, -1.0f);
        Check(Math.Abs(uTopLeft) < 1e-6 && Math.Abs(vTopLeft) < 1e-6, "(-1,-1) must map to (0,0)");
        var (dxTopLeft, dyTopLeft) = LightDirectionPadMath.FromNormalized(uTopLeft, vTopLeft, snapToStep: false);
        Check(Math.Abs(dxTopLeft - (-1.0f)) < 1e-4f && Math.Abs(dyTopLeft - (-1.0f)) < 1e-4f, "Corner (-1,-1) round-trip mismatch");

        var (uBotRight, vBotRight) = LightDirectionPadMath.ToNormalized(1.0f, 1.0f);
        Check(Math.Abs(uBotRight - 1.0) < 1e-6 && Math.Abs(vBotRight - 1.0) < 1e-6, "(1,1) must map to (1,1)");
        var (dxBotRight, dyBotRight) = LightDirectionPadMath.FromNormalized(uBotRight, vBotRight, snapToStep: false);
        Check(Math.Abs(dxBotRight - 1.0f) < 1e-4f && Math.Abs(dyBotRight - 1.0f) < 1e-4f, "Corner (1,1) round-trip mismatch");

        var (uDef, vDef) = LightDirectionPadMath.ToNormalized(-0.52f, -0.85f);
        var (dxDef, dyDef) = LightDirectionPadMath.FromNormalized(uDef, vDef, snapToStep: false);
        Check(Math.Abs(dxDef - (-0.52f)) < 0.015f && Math.Abs(dyDef - (-0.85f)) < 0.015f, "Default light (-0.52,-0.85) round-trip mismatch");
        Check(Math.Abs(LightDirectionPadMath.QuantizeStep(0.53f) - 0.55f) < 1e-4f, "Light step quantization mismatch");
        Check(LightDirectionPadMath.ClampCoord(float.NaN) == 0.0f && LightDirectionPadMath.ClampCoord(5.0f) == 1.0f, "Light clamp failed");

        // 2. CornerRadiusSentinel preservation
        Check(CornerRadiusSentinel.IsAutoFullRadius(999.0f), "999.0f must be treated as Auto sentinel");
        Check(!CornerRadiusSentinel.IsAutoFullRadius(24.0f), "24.0f must not be Auto sentinel");
        Check(Math.Abs(CornerRadiusSentinel.ToSliderValue(999.0f, 28.0f) - 28.0f) < 1e-4f, "Sentinel slider projection mismatch");
        Check(Math.Abs(CornerRadiusSentinel.ToSliderValue(10.0f, 28.0f) - 10.0f) < 1e-4f, "Numeric radius slider projection mismatch");

        // 3. Priority order parity with state_engine.cpp
        DynamicStateId[] expectedOrder =
        [
            DynamicStateId.FullscreenApp,
            DynamicStateId.BatterySaver,
            DynamicStateId.StartOpen,
            DynamicStateId.SearchOpen,
            DynamicStateId.MaximizedWindow,
            DynamicStateId.VisibleWindow,
            DynamicStateId.Desktop
        ];
        Check(DynamicStatePriorityOrder.OrderedStates.SequenceEqual(expectedOrder), "DynamicStatePriorityOrder mismatch with daemon state_engine.cpp");
        Check(DynamicStatePriorityOrder.OrderedStates.Length == RoundlyProtocol.DynamicStateCount, "OrderedStates count mismatch");

        // 4. Variant B XAML hygiene (zero duplicate editors / banners)
        string settingsDir = Path.Combine(repoRoot, "src", "settings");
        string mainXaml = File.ReadAllText(Path.Combine(settingsDir, "MainWindow.xaml"), Encoding.UTF8);
        string appAppearanceXaml = File.ReadAllText(Path.Combine(settingsDir, "Pages", "AppearancePage.xaml"), Encoding.UTF8);
        string behaviorXaml = File.ReadAllText(Path.Combine(settingsDir, "Pages", "BehaviorPage.xaml"), Encoding.UTF8);
        string appXaml = File.ReadAllText(Path.Combine(settingsDir, "Pages", "AppPage.xaml"), Encoding.UTF8);

        Check(mainXaml.Contains("x:Name=\"GlobalEffectsSwitch\"", StringComparison.Ordinal), "MainWindow missing GlobalEffectsSwitch");
        Check(appAppearanceXaml.Contains("x:Name=\"LightDirectionPadCanvas\"", StringComparison.Ordinal), "AppearancePage missing LightDirectionPadCanvas");
        Check(appAppearanceXaml.Contains("x:Name=\"TintColorPicker\"", StringComparison.Ordinal), "AppearancePage missing ColorPicker");
        Check(!appAppearanceXaml.Contains("CompactGapSlider", StringComparison.Ordinal), "AppearancePage still contains duplicate CompactGapSlider");
        Check(!appAppearanceXaml.Contains("EnableEffectsSwitch", StringComparison.Ordinal), "AppearancePage still contains duplicate EnableEffectsSwitch");
        Check(behaviorXaml.Contains("x:Name=\"InlineRuleEditorPanel\"", StringComparison.Ordinal), "BehaviorPage missing InlineRuleEditorPanel");
        Check(!appXaml.Contains("x:Name=\"ConflictInfoBar\"", StringComparison.Ordinal), "AppPage still contains duplicate ConflictInfoBar");
        Check(appXaml.Contains("x:Name=\"AboutLogoImage\"", StringComparison.Ordinal), "AppPage missing AboutLogoImage");

        // 5. Application & taskbar icon asset wiring
        string icoPath = Path.Combine(repoRoot, "assets", "roundly.ico");
        Check(File.Exists(icoPath), $"Missing application icon asset: {icoPath}");
        if (File.Exists(icoPath))
        {
            byte[] icoBytes = File.ReadAllBytes(icoPath);
            Check(icoBytes.Length >= 22, $"Application icon too small: {icoBytes.Length} bytes");
            Check(icoBytes.Length >= 6 && icoBytes[0] == 0x00 && icoBytes[1] == 0x00 && icoBytes[2] == 0x01 && icoBytes[3] == 0x00,
                "assets/roundly.ico must have valid ICO signature (00 00 01 00)");
            ushort frameCount = icoBytes.Length >= 6 ? BitConverter.ToUInt16(icoBytes, 4) : (ushort)0;
            Check(frameCount >= 4, $"assets/roundly.ico must contain >= 4 resolutions, got {frameCount}");
        }

        string csprojText = File.ReadAllText(Path.Combine(settingsDir, "Roundly.Settings.csproj"), Encoding.UTF8);
        Check(csprojText.Contains("<ApplicationIcon>..\\..\\assets\\roundly.ico</ApplicationIcon>", StringComparison.Ordinal),
            "Roundly.Settings.csproj missing <ApplicationIcon>..\\..\\assets\\roundly.ico</ApplicationIcon>");
        Check(csprojText.Contains("Link=\"Assets\\Roundly.ico\"", StringComparison.Ordinal),
            "Roundly.Settings.csproj missing Content Link=\"Assets\\Roundly.ico\"");

        string? resolvedIcon = RoundlyBrandAssets.TryResolveIconPath();
        Check(!string.IsNullOrEmpty(resolvedIcon) && File.Exists(resolvedIcon),
            "RoundlyBrandAssets.TryResolveIconPath() must resolve an existing .ico path");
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
        TestV1002UiHelpersAndPriorityParity(repoRoot);
        TestDiagnosticsExportDefaultAndOptInAndPrivacy(repoRoot);
        TestConfigSerializationRoundTrip();
        TestPhase3CodecMigrationCacheAndPreview(repoRoot);

        Console.WriteLine($"Roundly Settings Tests: {g_passed} passed, {g_failed} failed");
        return g_failed == 0 ? 0 : 1;
    }
}

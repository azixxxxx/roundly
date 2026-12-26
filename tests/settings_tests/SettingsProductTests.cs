using System.Globalization;
using System.IO.Compression;
using System.Runtime.CompilerServices;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Text.RegularExpressions;
using System.Xml.Linq;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;
using Roundly.Settings.Pages;
using Roundly.Settings.Services;
using Windows.Graphics;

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

    [GeneratedRegex(@"Catppuccin|Tokyo\s*Night|Nord\s*Polar|Dracula|Gruvbox|Rose\s*Pine|One\s*Dark|Monokai|Everforest|Kanagawa|Solarized|LinuxPalettes|LinuxIslands|LinuxCircles", RegexOptions.IgnoreCase)]
    private static partial Regex LegacyThemeBrandRegex();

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

    private static uint ParseHexUInt32(string hex)
    {
        string clean = hex.Trim();
        if (clean.StartsWith("0x", StringComparison.OrdinalIgnoreCase))
        {
            clean = clean[2..];
        }
        return uint.Parse(clean, NumberStyles.HexNumber, CultureInfo.InvariantCulture);
    }

    private static void TestReswParityAndHygiene(string repoRoot)
    {
        Console.WriteLine("[TEST] Material-First .resw 1:1 parity, non-empty values, zero m-dash/Aero/legacy brands...");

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
            Check(!LegacyThemeBrandRegex().IsMatch(en[key]), $"Forbidden legacy palette/theme text in en-US[{key}]: {en[key]}");
        }
        foreach (string key in ru.Keys)
        {
            Check(en.ContainsKey(key), $"Extra key in ru-RU missing from en-US: {key}");
            Check(!string.IsNullOrWhiteSpace(ru[key]), $"Empty value in ru-RU: {key}");
            Check(!ru[key].Contains('\u2014'), $"Forbidden m-dash in ru-RU[{key}]");
            Check(!ru[key].Contains("Aero", StringComparison.OrdinalIgnoreCase), $"Forbidden Aero text in ru-RU[{key}]");
            Check(!LegacyThemeBrandRegex().IsMatch(ru[key]), $"Forbidden legacy palette/theme text in ru-RU[{key}]: {ru[key]}");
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
        Console.WriteLine("[TEST] StringsService runtime locale switching (EN/RU Material-First)...");
        try
        {
            StringsService.CultureOverride = "en-US";
            Check(StringsService.Get("MainWindow_Title") == "Roundly - Taskbar Settings", "en-US MainWindow_Title mismatch");
            Check(StringsService.Get("NavAppearance.Content") == "Appearance", "en-US NavAppearance.Content mismatch");
            Check(StringsService.Get("NavBehavior.Content") == "Behavior", "en-US NavBehavior.Content mismatch");
            Check(StringsService.Get("NavApp.Content") == "App", "en-US NavApp.Content mismatch");
            Check(StringsService.Get("AppearanceMaterialSectionTitle.Text") == "Material", "en-US Material header mismatch");
            Check(StringsService.Get("AppearanceAdaptiveTitle.Text") == "Wallpaper-Adaptive Color", "en-US Adaptive title mismatch");

            StringsService.CultureOverride = "ru-RU";
            Check(StringsService.Get("MainWindow_Title") == "Roundly - \u041d\u0430\u0441\u0442\u0440\u043e\u0439\u043a\u0438 \u043f\u0430\u043d\u0435\u043b\u0438 \u0437\u0430\u0434\u0430\u0447", "ru-RU MainWindow_Title mismatch");
            Check(StringsService.Get("NavAppearance.Content") == "\u041e\u0444\u043e\u0440\u043c\u043b\u0435\u043d\u0438\u0435", "ru-RU NavAppearance.Content mismatch");
            Check(StringsService.Get("NavBehavior.Content") == "\u041f\u043e\u0432\u0435\u0434\u0435\u043d\u0438\u0435", "ru-RU NavBehavior.Content mismatch");
            Check(StringsService.Get("NavApp.Content") == "\u041f\u0440\u0438\u043b\u043e\u0436\u0435\u043d\u0438\u0435", "ru-RU NavApp.Content mismatch");
            Check(StringsService.Get("AppearanceMaterialSectionTitle.Text") == "\u041c\u0430\u0442\u0435\u0440\u0438\u0430\u043b", "ru-RU Material header mismatch");
            Check(StringsService.Get("AppearanceAdaptiveTitle.Text") == "\u0410\u0434\u0430\u043f\u0442\u0438\u0432\u043d\u044b\u0439 \u0446\u0432\u0435\u0442 \u043f\u043e \u043e\u0431\u043e\u044f\u043c", "ru-RU Adaptive title mismatch");

            Check(StringsService.GetForCulture("NavBehavior.Content", "de-DE") == "Behavior", "Unsupported culture did not fall back to en-US");
        }
        finally
        {
            StringsService.CultureOverride = null;
        }
    }

    private static void TestZeroCyrillicInSourceAndMaterialFirstUi(string repoRoot)
    {
        Console.WriteLine("[TEST] Material-First XAML/CS hygiene: zero Cyrillic, zero {Binding}, 1:1 x:Uid & UI invariants...");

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
            Check(!LegacyThemeBrandRegex().IsMatch(content), $"Obsolete Linux/theme brand reference found in {norm}");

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

            if (ext.Equals(".cs", StringComparison.OrdinalIgnoreCase))
            {
                foreach (Match keyMatch in Regex.Matches(content, @"StringsService\.(?:Get|Format)\(\s*""([^""]+)"""))
                {
                    string resKey = keyMatch.Groups[1].Value;
                    Check(enResw.ContainsKey(resKey), $"Missing en-US .resw key \"{resKey}\" referenced in {norm}");
                    Check(ruResw.ContainsKey(resKey), $"Missing ru-RU .resw key \"{resKey}\" referenced in {norm}");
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

        string mainXaml = File.ReadAllText(Path.Combine(settingsDir, "MainWindow.xaml"), Encoding.UTF8);
        string mainCs = File.ReadAllText(Path.Combine(settingsDir, "MainWindow.xaml.cs"), Encoding.UTF8);
        string appearanceXaml = File.ReadAllText(Path.Combine(settingsDir, "Pages", "AppearancePage.xaml"), Encoding.UTF8);
        string appearanceCs = File.ReadAllText(Path.Combine(settingsDir, "Pages", "AppearancePage.xaml.cs"), Encoding.UTF8);
        string behaviorXaml = File.ReadAllText(Path.Combine(settingsDir, "Pages", "BehaviorPage.xaml"), Encoding.UTF8);
        string appXaml = File.ReadAllText(Path.Combine(settingsDir, "Pages", "AppPage.xaml"), Encoding.UTF8);

        foreach (var (name, xaml) in new[] { ("AppearancePage.xaml", appearanceXaml), ("BehaviorPage.xaml", behaviorXaml), ("AppPage.xaml", appXaml) })
        {
            Check(!xaml.Contains("T3", StringComparison.Ordinal), $"{name} must not expose T3");
            Check(!xaml.Contains("Live Exact", StringComparison.OrdinalIgnoreCase), $"{name} must not expose Live Exact");
            string xamlNoComments = Regex.Replace(xaml, @"<!--[\s\S]*?-->", string.Empty);
            Check(!xamlNoComments.Contains("Aero", StringComparison.OrdinalIgnoreCase), $"{name} must not expose Aero");
        }

        // Material-First AppearancePage invariants
        Check(!appearanceXaml.Contains("ThemePickerToggleBtn", StringComparison.Ordinal), "AppearancePage must not contain legacy ThemePickerToggleBtn");
        Check(!appearanceXaml.Contains("MaterialKindCombo", StringComparison.Ordinal), "AppearancePage must not contain duplicate MaterialKindCombo");
        Check(!appearanceXaml.Contains("LinuxPalettes", StringComparison.Ordinal), "AppearancePage must not contain LinuxPalettes");
        Check(!appearanceXaml.Contains("CompactGapSlider", StringComparison.Ordinal), "AppearancePage must not contain duplicate CompactGapSlider");
        Check(!appearanceXaml.Contains("CompactAutoBtn", StringComparison.Ordinal), "AppearancePage must not contain retired CompactAutoBtn");
        Check(!appearanceXaml.Contains("CompactOnBtn", StringComparison.Ordinal), "AppearancePage must not contain retired CompactOnBtn");
        Check(!appearanceXaml.Contains("CompactOffBtn", StringComparison.Ordinal), "AppearancePage must not contain retired CompactOffBtn");
        Check(!appearanceXaml.Contains("CompactDockStatusText", StringComparison.Ordinal), "AppearancePage must not contain retired CompactDockStatusText");
        Check(appearanceXaml.Contains("x:Uid=\"AppearanceCompactGapLabel\"", StringComparison.Ordinal), "AppearancePage must retain AppearanceCompactGapLabel for IslandGapSlider");
        Check(!appearanceXaml.Contains("EnableEffectsSwitch", StringComparison.Ordinal), "AppearancePage must not contain duplicate EnableEffectsSwitch");

        Check(appearanceXaml.Contains("x:Name=\"MatCardLiquidBtn\"", StringComparison.Ordinal), "AppearancePage missing MatCardLiquidBtn");
        Check(appearanceXaml.Contains("x:Name=\"MatCardMicaBtn\"", StringComparison.Ordinal), "AppearancePage missing MatCardMicaBtn");
        Check(appearanceXaml.Contains("x:Name=\"MatCardMicaAltBtn\"", StringComparison.Ordinal), "AppearancePage missing MatCardMicaAltBtn");
        Check(appearanceXaml.Contains("x:Name=\"MatCardAcrylicBtn\"", StringComparison.Ordinal), "AppearancePage missing MatCardAcrylicBtn");
        Check(appearanceXaml.Contains("x:Name=\"MatCardBlurBtn\"", StringComparison.Ordinal), "AppearancePage missing MatCardBlurBtn");
        Check(appearanceXaml.Contains("x:Name=\"AdaptiveColorSwitch\"", StringComparison.Ordinal), "AppearancePage missing AdaptiveColorSwitch");
        Check(appearanceXaml.Contains("x:Name=\"ShapeIslandsBtn\"", StringComparison.Ordinal), "AppearancePage missing ShapeIslandsBtn");
        Check(appearanceXaml.Contains("x:Name=\"ShapePillBtn\"", StringComparison.Ordinal), "AppearancePage missing ShapePillBtn");
        Check(appearanceXaml.Contains("x:Name=\"ShapeCirclesBtn\"", StringComparison.Ordinal), "AppearancePage missing ShapeCirclesBtn");
        Check(appearanceXaml.Contains("x:Name=\"ShapeDockedBtn\"", StringComparison.Ordinal), "AppearancePage missing ShapeDockedBtn");
        Check(appearanceXaml.Contains("x:Name=\"SizeSpacingExpander\"", StringComparison.Ordinal), "AppearancePage missing SizeSpacingExpander");
        Check(appearanceXaml.Contains("x:Name=\"AdvancedOpticsExpander\"", StringComparison.Ordinal), "AppearancePage missing AdvancedOpticsExpander");
        Check(appearanceXaml.Contains("x:Name=\"TechMaterialClearBtn\"", StringComparison.Ordinal), "AppearancePage missing TechMaterialClearBtn");
        Check(appearanceXaml.Contains("x:Name=\"TechMaterialSolidBtn\"", StringComparison.Ordinal), "AppearancePage missing TechMaterialSolidBtn");
        Check(appearanceXaml.Contains("x:Name=\"TintColorPicker\"", StringComparison.Ordinal), "AppearancePage missing TintColorPicker");
        Check(appearanceXaml.Contains("x:Name=\"LightDirectionPadCanvas\"", StringComparison.Ordinal), "AppearancePage missing LightDirectionPadCanvas");
        Check(appearanceXaml.Contains("x:Name=\"LiquidFrostSlider\"", StringComparison.Ordinal), "AppearancePage missing LiquidFrostSlider");
        Check(appearanceXaml.Contains("x:Name=\"MaterialDensitySlider\"", StringComparison.Ordinal), "AppearancePage missing MaterialDensitySlider");
        Check(appearanceXaml.Contains("x:Name=\"PreviewMetaText\"", StringComparison.Ordinal), "AppearancePage missing PreviewMetaText");

        // Preview lifecycle + bounded async backdrop reload checks
        Check(appearanceCs.Contains("Unloaded += AppearancePage_Unloaded", StringComparison.Ordinal),
            "AppearancePage.xaml.cs must attach Unloaded handler");
        Check(appearanceCs.Contains("TeardownPreview()", StringComparison.Ordinal) &&
              appearanceCs.Contains("_previewInitAttempted = false;", StringComparison.Ordinal),
            "AppearancePage.xaml.cs must call TeardownPreview() and reset _previewInitAttempted on unload");
        Check(appearanceCs.Contains("_backdropReloadTimer.Stop()", StringComparison.Ordinal) &&
              appearanceCs.Contains("SetMonitor(", StringComparison.Ordinal) &&
              appearanceCs.Contains("SetDpi(", StringComparison.Ordinal) &&
              appearanceCs.Contains("SetAppearance(", StringComparison.Ordinal) &&
              appearanceCs.Contains("ReloadBackdrop(", StringComparison.Ordinal),
            "AppearancePage.xaml.cs must wire SetMonitor/SetDpi/SetAppearance and bounded ReloadBackdrop");

        // MainWindow Uses AppsUseLightTheme cleanly (not misnamed DetectSystemUsesLightTheme)
        Check(mainCs.Contains("DetectAppsUseLightTheme()", StringComparison.Ordinal) &&
              !mainCs.Contains("DetectSystemUsesLightTheme()", StringComparison.Ordinal),
            "MainWindow.xaml.cs must call ThemeSettingsHelper.DetectAppsUseLightTheme()");
        Check(mainXaml.Contains("x:Name=\"GlobalEffectsSwitch\"", StringComparison.Ordinal), "MainWindow missing GlobalEffectsSwitch");
        Match globalSwitchContainer = Regex.Match(
            mainXaml,
            @"<StackPanel[^>]*Spacing=""16""[^>]*>[\s\S]*?x:Uid=""AppearanceEnableLabel""[\s\S]*?x:Name=""GlobalEffectsSwitch""[\s\S]*?</StackPanel>");
        Check(globalSwitchContainer.Success, "MainWindow GlobalEffectsSwitch container must use Spacing=\"16\" for focus ring clearance");

        Match materialTierCombo = Regex.Match(appearanceXaml, @"<ComboBox\s+x:Name=""RenderTierCombo""[\s\S]*?</ComboBox>");
        Check(materialTierCombo.Success, "RenderTierCombo block not found in AppearancePage.xaml");
        Check(!materialTierCombo.Value.Contains("Tag=\"4\"", StringComparison.Ordinal), "RenderTierCombo must not contain Tag=\"4\" (T3)");

        Match ruleMaterialCombo = Regex.Match(behaviorXaml, @"<ComboBox\s+x:Name=""RuleMaterialCombo""[\s\S]*?</ComboBox>");
        Check(ruleMaterialCombo.Success, "RuleMaterialCombo block not found in BehaviorPage.xaml");
        Check(!ruleMaterialCombo.Value.Contains("Tag=\"8\"", StringComparison.Ordinal), "RuleMaterialCombo must not contain Tag=\"8\" (Aero7)");

        Match rulesTierCombo = Regex.Match(behaviorXaml, @"<ComboBox\s+x:Name=""RuleTierCombo""[\s\S]*?</ComboBox>");
        Check(rulesTierCombo.Success, "RuleTierCombo block not found in BehaviorPage.xaml");
        Check(!rulesTierCombo.Value.Contains("Tag=\"4\"", StringComparison.Ordinal), "RuleTierCombo must not contain Tag=\"4\" (T3)");

        Check(behaviorXaml.Contains("x:Name=\"InlineRuleEditorPanel\"", StringComparison.Ordinal), "BehaviorPage missing InlineRuleEditorPanel");
        Check(!appXaml.Contains("x:Name=\"ConflictInfoBar\"", StringComparison.Ordinal), "AppPage still contains duplicate ConflictInfoBar");
        Check(appXaml.Contains("x:Name=\"AboutLogoImage\"", StringComparison.Ordinal), "AppPage missing AboutLogoImage");

        foreach (string route in new[] { "appearance", "presets", "material", "layout" })
        {
            Check(Roundly.Settings.Program.ResolvePageRoute(route) == "appearance", $"Route {route} failed");
        }
        Check(Roundly.Settings.Program.ResolvePageRoute("behavior") == "behavior", "Route behavior failed");
        Check(Roundly.Settings.Program.ResolvePageRoute("rules") == "behavior", "Legacy route rules failed");
        Check(Roundly.Settings.Program.ResolvePageRoute("app") == "app", "Route app failed");
        Check(Roundly.Settings.Program.ResolvePageRoute("system") == "app", "Legacy route system failed");
    }

    private static unsafe void TestAbi19StructsAndMaterialCatalog()
    {
        Console.WriteLine("[TEST] 19/19 ABI structs & Schema v4 Material Catalog...");

        StructVerificationReport abi = NativeStructs.VerifyStructSizes(throwOnMismatch: false);
        Check(abi.Items.Count == 19, $"Expected 19 ABI structs, got {abi.Items.Count}");
        Check(abi.AllPassed, $"ABI verification failed:\n{abi.FormatSummary()}");

        Check(sizeof(GlassMaterialParams) == 76, $"GlassMaterialParams != 76 ({sizeof(GlassMaterialParams)})");
        Check(sizeof(LayoutGeometryParams) == 144, $"LayoutGeometryParams != 144 ({sizeof(LayoutGeometryParams)})");
        Check(sizeof(RoundlyConfigSnapshot) == 1804, $"RoundlyConfigSnapshot != 1804 ({sizeof(RoundlyConfigSnapshot)})");
        Check(sizeof(RoundlyLayoutFrame) == 2084, $"RoundlyLayoutFrame != 2084 ({sizeof(RoundlyLayoutFrame)})");
        Check(sizeof(RoundlyStatusSnapshot) == 144, $"RoundlyStatusSnapshot != 144 ({sizeof(RoundlyStatusSnapshot)})");
        Check(sizeof(RoundlyMonitorQueryPayload) == 12, $"RoundlyMonitorQueryPayload != 12 ({sizeof(RoundlyMonitorQueryPayload)})");
        Check(sizeof(RoundlyWallpaperAnalysisPayload) == 72, $"RoundlyWallpaperAnalysisPayload != 72 ({sizeof(RoundlyWallpaperAnalysisPayload)})");
        Check(sizeof(RoundlyMonitorAppearancePayload) == 244, $"RoundlyMonitorAppearancePayload != 244 ({sizeof(RoundlyMonitorAppearancePayload)})");
        Check(sizeof(RoundlyWallpaperAnalysisChangedPayload) == 32, $"RoundlyWallpaperAnalysisChangedPayload != 32 ({sizeof(RoundlyWallpaperAnalysisChangedPayload)})");

        Check((int)Marshal.OffsetOf<RoundlyWallpaperAnalysisPayload>(nameof(RoundlyWallpaperAnalysisPayload.WorkerEpoch)) == 16, "WorkerEpoch offset != 16");
        Check((int)Marshal.OffsetOf<RoundlyWallpaperAnalysisPayload>(nameof(RoundlyWallpaperAnalysisPayload.DominantL)) == 40, "DominantL offset != 40");
        Check((int)Marshal.OffsetOf<RoundlyMonitorAppearancePayload>(nameof(RoundlyMonitorAppearancePayload.Analysis)) == 48, "Analysis offset != 48");
        Check((int)Marshal.OffsetOf<RoundlyMonitorAppearancePayload>(nameof(RoundlyMonitorAppearancePayload.Material)) == 120, "Material offset != 120");
        Check((int)Marshal.OffsetOf<RoundlyMonitorAppearancePayload>(nameof(RoundlyMonitorAppearancePayload.TintR)) == 196, "TintR offset != 196");
        Check((int)Marshal.OffsetOf<RoundlyMonitorAppearancePayload>(nameof(RoundlyMonitorAppearancePayload.MaxBackgroundY)) == 240, "MaxBackgroundY offset != 240");

        MaterialId[] expectedPrimary = [MaterialId.LiquidGlass, MaterialId.Mica, MaterialId.MicaAlt, MaterialId.Acrylic, MaterialId.Blur];
        Check(PresetCatalog.PrimaryMaterials.Select(m => m.Id).SequenceEqual(expectedPrimary), "PrimaryMaterials order/IDs mismatch");

        RoundlyConfigSnapshot defCfg = PresetCatalog.MakeDefaultConfig();
        Check(defCfg.ActivePresetIndex == 0x04002300u, $"MakeDefaultConfig expected 0x04002300, got 0x{defCfg.ActivePresetIndex:X8}");
        Check(defCfg.BaseLayout.Mode == (uint)LayoutMode.Islands, "Default config layout should be Islands");
        Check(!PresetCodec.ResolveCompactDockEnabled(defCfg.ActivePresetIndex, LayoutMode.Islands), "Default Islands compact must be false");
        Check(!PresetCodec.ResolveCompactDockEnabled(PresetCodec.EncodeSchema4(MaterialId.Mica), LayoutMode.Docked), "Docked default compact should be false");
        Check(!PresetCodec.DefaultCompactForLayout(LayoutMode.Islands) &&
              !PresetCodec.DefaultCompactForLayout(LayoutMode.IndividualElements) &&
              !PresetCodec.DefaultCompactForLayout(LayoutMode.ChromebookPill) &&
              !PresetCodec.DefaultCompactForLayout(LayoutMode.Docked),
            "DefaultCompactForLayout must always return false");

        // Assert Dark MicaAlt OFF factory baseline uses #121212 (18/255) matching roundly_appearance.h:678
        GlassMaterialParams micaAltFactory = PresetCatalog.MakeMaterial(MaterialId.MicaAlt);
        Check(MathF.Abs(micaAltFactory.TintR - (0x12 / 255.0f)) < 1e-5f &&
              MathF.Abs(micaAltFactory.TintG - (0x12 / 255.0f)) < 1e-5f &&
              MathF.Abs(micaAltFactory.TintB - (0x12 / 255.0f)) < 1e-5f,
            "MakeMaterial(MicaAlt) must use #121212 baseline tint");

        var emptyAnalysisForMica = new RoundlyWallpaperAnalysisPayload { Version = 1u, SizeBytes = 72u };
        ResolvedMaterialAppearance micaAltOffResolved = AppearanceResolver.ResolveMaterialAppearance(
            in micaAltFactory, in emptyAnalysisForMica, systemLight: false, adaptiveWallpaperColor: false, customOverride: false);
        Check(MathF.Abs(micaAltOffResolved.Tint.R - (0x12 / 255.0f)) < 1e-5f &&
              MathF.Abs(micaAltOffResolved.Tint.G - (0x12 / 255.0f)) < 1e-5f &&
              MathF.Abs(micaAltOffResolved.Tint.B - (0x12 / 255.0f)) < 1e-5f,
            "ResolveMaterialAppearance(Dark MicaAlt OFF) must use #121212");

        // Bottom Circles DIP layout parity (96dpi vs 192dpi, icon/orb/tray sizes)
        RoundlyConfigSnapshot circlesCfg = PresetCatalog.MakeMaterialConfig(MaterialId.LiquidGlass, LayoutMode.IndividualElements);
        PreviewShapeLayoutResult circles96 = PreviewShapeLayoutHelper.Compute(in circlesCfg, TaskbarEdge.Bottom, 475, 420, 96u);
        PreviewShapeLayoutResult circles192 = PreviewShapeLayoutHelper.Compute(in circlesCfg, TaskbarEdge.Bottom, 950, 840, 192u);
        int totalCircles = 1 + circles96.AppOrbRects.Count;
        Check(circles96.BtnDip >= 36.0f && circles96.BtnDip <= 42.0f, $"Bottom Circles btnDip={circles96.BtnDip} outside [36, 42]");
        Check(circles96.EdgeInsetDip >= 12.0f && circles96.EdgeInsetDip <= 16.0f, $"Bottom Circles edgeInsetDip={circles96.EdgeInsetDip} outside [12, 16]");
        Check(circles96.BtnGapDip >= 6.0f && circles96.BtnGapDip <= 8.0f, $"Bottom Circles btnGapDip={circles96.BtnGapDip} outside [6, 8]");
        Check(circles96.TrayLenDip >= 94.0f && circles96.TrayLenDip <= 116.0f, $"Bottom Circles trayDip={circles96.TrayLenDip} outside [94, 116]");
        Check(totalCircles is >= 5 and <= 6, $"Bottom Circles total orbs (incl. Start)={totalCircles} outside [5, 6]");
        double startIconDip = PreviewShapeLayoutHelper.ComputeStartIconDimDip(circles96.StartArea);
        double appIconDip = PreviewShapeLayoutHelper.ComputeCircleAppIconDimDip(circles96.AppOrbRects[0]);
        double glyphFontDip = PreviewShapeLayoutHelper.ComputeAppGlyphFontSizeDip(appIconDip);
        Check(startIconDip >= 17.0 && startIconDip <= 21.0, $"Bottom Circles Start glyph={startIconDip:F2} outside [17, 21]");
        Check(appIconDip >= 20.0 && appIconDip <= 24.0, $"Bottom Circles app icon={appIconDip:F2} outside [20, 24]");
        Check(glyphFontDip >= 8.0 && glyphFontDip <= 14.0, $"Bottom Circles glyph FontSize={glyphFontDip:F2} outside [8, 14]");
        Check(MathF.Abs(circles96.BtnDip - circles192.BtnDip) < 0.01f &&
              Math.Abs(circles96.TrayArea.X - circles192.TrayArea.X) < 0.01,
            "192dpi Bottom Circles DIP layout must match 96dpi");

        RoundlyConfigSnapshot islandsCfg = PresetCatalog.MakeMaterialConfig(MaterialId.LiquidGlass, LayoutMode.Islands);
        PreviewShapeLayoutResult islands96 = PreviewShapeLayoutHelper.Compute(in islandsCfg, TaskbarEdge.Bottom, 475, 420, 96u);
        PreviewShapeLayoutResult left144 = PreviewShapeLayoutHelper.Compute(in islandsCfg, TaskbarEdge.Left, 712, 630, 144u);
        PreviewShapeLayoutResult left192 = PreviewShapeLayoutHelper.Compute(in islandsCfg, TaskbarEdge.Left, 950, 840, 192u);
        double expectedIslandsAppsW = Math.Min(
            Math.Max(24.0, (475.0 - 2.0 * 12.0) - islands96.StartArea.W - islands96.TrayArea.W - 2.0 * 8.0),
            (475.0 - 2.0 * 12.0) * 0.48);
        Check(Math.Abs(islands96.StartArea.W - islands96.BarThickDip * 1.10f) < 0.05 &&
              Math.Abs(islands96.AppsArea.W - expectedIslandsAppsW) < 0.05,
            "Bottom Islands Start/Apps lengths must match C++ GlassRenderer::BuildPreviewShapes");
        PreviewShapeLayoutResult leftPill = PreviewShapeLayoutHelper.Compute(
            PresetCatalog.MakeMaterialConfig(MaterialId.Acrylic, LayoutMode.ChromebookPill), TaskbarEdge.Left, 780, 212, 96u);
        Check(leftPill.BgShapes.Count == 3, "Vertical ChromebookPill fallback preview must decompose into 3 Islands shapes");
        Check(Math.Abs(left144.BarThickDip - left192.BarThickDip) < 0.05 &&
              Math.Abs(left144.TrayArea.H - left192.TrayArea.H) < 0.1,
            "Vertical 144dpi/192dpi DIP layout must match GlassRenderer");

        foreach (MaterialId id in Enum.GetValues<MaterialId>())
        {
            RoundlyConfigSnapshot cfg = PresetCatalog.MakeMaterialConfig(id, LayoutMode.Islands);
            Check(PresetCodec.GetSchema(cfg.ActivePresetIndex) == PresetCodec.PresetSchemaV4, $"Material {id} schema != 4");
            Check(PresetCodec.GetMaterialId(cfg.ActivePresetIndex) == id, $"Material {id} decode mismatch");
            Check(cfg.BaseLayout.StyleTrayOverflow == 0u, $"Material {id} StyleTrayOverflow != 0");
            Check(cfg.BaseMaterial.Material != (uint)MaterialKind.Aero7, $"Material {id} uses Aero7");
            Check((cfg.BaseMaterial.AeroReflections & 1u) == 0u, $"Material {id} sets deprecated bit 0");
            Check(cfg.BaseMaterial.PreferredTier != (uint)RenderTier.T3_LiveExact, $"Material {id} exposes T3");
            Check(cfg.GetState(DynamicStateId.MaximizedWindow).Enabled == 0u, $"Material {id} MaximizedWindow default must be 0");
        }
    }

    private static void TestMaterialFirstJsonFixturesParity(string repoRoot)
    {
        Console.WriteLine("[TEST] C++/C# 1:1 parity against tests/fixtures/material_first/*.json...");

        string migPath = Path.Combine(repoRoot, "tests", "fixtures", "material_first", "migration_fixtures.json");
        Check(File.Exists(migPath), $"Missing {migPath}");
        using (JsonDocument doc = JsonDocument.Parse(File.ReadAllText(migPath)))
        {
            JsonElement root = doc.RootElement;
            Check(root.GetProperty("schemaVersion").GetUInt32() == 4u, "migration_fixtures schemaVersion != 4");

            var jsonPrimary = root.GetProperty("primaryMaterials").EnumerateArray().Select(e => e.GetUInt32()).ToArray();
            Check(jsonPrimary.SequenceEqual(PresetCodec.PrimaryMaterials.Select(m => (uint)m)), "JSON primaryMaterials mismatch");

            foreach (JsonElement vec in root.GetProperty("schema4Vectors").EnumerateArray())
            {
                string name = vec.GetProperty("name").GetString()!;
                uint expectedCode = ParseHexUInt32(vec.GetProperty("codeHex").GetString()!);
                var matId = (MaterialId)vec.GetProperty("materialId").GetUInt32();
                uint variant = vec.GetProperty("variant").GetUInt32();
                var compact = (CompactDockPref)vec.GetProperty("compactPref").GetUInt32();
                bool adaptive = vec.GetProperty("adaptiveWallpaperColor").GetBoolean();

                uint encoded = PresetCodec.EncodeSchema4(matId, variant, compact, adaptive);
                uint expectedEncoded = expectedCode & ~PresetCodec.PresetCompactPrefMask;
                Check(encoded == expectedEncoded, $"Vector {name}: EncodeSchema4 got 0x{encoded:X8}, expected 0x{expectedEncoded:X8} (compact bits must be 0)");
                Check((encoded & PresetCodec.PresetCompactPrefMask) == 0u, $"Vector {name}: Settings must never write non-zero compact bits");

                DecodedMaterialCode decoded = PresetCodec.DecodeMaterialCode(expectedCode);
                Check(decoded.Schema == 4u && decoded.MaterialId == matId && decoded.Variant == variant &&
                      decoded.CompactPref == compact && decoded.AdaptiveWallpaperColor == adaptive &&
                      decoded.Valid && !decoded.IsFutureSchema,
                    $"Vector {name}: DecodeMaterialCode mismatch");
                Check(!PresetCodec.ResolveCompactDockEnabled(expectedCode, LayoutMode.Islands) &&
                      !PresetCodec.ResolveCompactDockEnabled(expectedCode, LayoutMode.ChromebookPill),
                    $"Vector {name}: ResolveCompactDockEnabled must ignore legacy compact bits");
            }

            // Build exact matching input snapshots for the 13 C++ golden migration cases
            foreach (JsonElement mc in root.GetProperty("migrationCases").EnumerateArray())
            {
                string name = mc.GetProperty("name").GetString()!;
                uint inputCode = ParseHexUInt32(mc.GetProperty("inputCodeHex").GetString()!);
                uint expectedCode = ParseHexUInt32(mc.GetProperty("expectedCodeHex").GetString()!);
                var expectedMat = (MaterialId)mc.GetProperty("expectedMaterialId").GetUInt32();
                uint expectedVar = mc.GetProperty("expectedVariant").GetUInt32();
                bool expectedAdaptive = mc.GetProperty("expectedAdaptive").GetBoolean();
                bool expectedChanged = mc.GetProperty("expectedChanged").GetBoolean();
                bool isFuture = (inputCode >> PresetCodec.PresetSchemaShift) > PresetCodec.PresetSchemaV4;
                uint expectedSettingsCode = isFuture ? expectedCode : (expectedCode & ~PresetCodec.PresetCompactPrefMask);
                CompactDockPref expectedSettingsCompact = isFuture
                    ? (CompactDockPref)mc.GetProperty("expectedCompactPref").GetUInt32()
                    : CompactDockPref.ThemeDefault;

                RoundlyConfigSnapshot cfg = BuildFixtureMigrationInputConfig(name, inputCode);
                bool changed = PresetCatalog.MigrateConfigSnapshot(ref cfg);
                Check(changed == expectedChanged, $"Migration {name}: changed={changed}, expected={expectedChanged}");
                Check(cfg.ActivePresetIndex == expectedSettingsCode, $"Migration {name}: code=0x{cfg.ActivePresetIndex:X8}, expected=0x{expectedSettingsCode:X8}");

                DecodedMaterialCode dec = PresetCodec.DecodeMaterialCode(cfg.ActivePresetIndex);
                Check(dec.MaterialId == expectedMat && dec.Variant == expectedVar &&
                      dec.CompactPref == expectedSettingsCompact && dec.AdaptiveWallpaperColor == expectedAdaptive,
                    $"Migration {name}: decoded fields mismatch");

                Check(!PresetCatalog.MigrateConfigSnapshot(ref cfg), $"Migration {name}: 2nd pass not idempotent");
            }

            // Verify retired Compact Dock bits: Settings never writes non-zero compact bits and decoder safely ignores legacy ExplicitOn/ExplicitOff.
            foreach (CompactDockPref pref in new[] { CompactDockPref.ThemeDefault, CompactDockPref.ExplicitOff, CompactDockPref.ExplicitOn, CompactDockPref.Reserved })
            {
                uint c = PresetCodec.EncodeSchema4(MaterialId.Acrylic, 0x12u, pref, true, MotionProfile.Calm);
                Check((c & PresetCodec.PresetCompactPrefMask) == 0u, $"EncodeSchema4 wrote non-zero compact bits for {pref}");
                uint w = PresetCodec.WithCompactPref(0x04063200u, pref);
                Check((w & PresetCodec.PresetCompactPrefMask) == 0u, $"WithCompactPref wrote non-zero compact bits for {pref}");
                RoundlyConfigSnapshot mc = PresetCatalog.MakeMaterialConfig(MaterialId.Mica, LayoutMode.Islands, 0u, pref);
                Check((mc.ActivePresetIndex & PresetCodec.PresetCompactPrefMask) == 0u, $"MakeMaterialConfig wrote non-zero compact bits for {pref}");
            }
            foreach (uint legacyCode in new[] { 0x04063200u, 0x04010007u, 0x04030008u, 0x03020006u })
            {
                DecodedMaterialCode dec = PresetCodec.DecodeMaterialCode(legacyCode);
                Check(dec.Valid && !dec.IsFutureSchema, $"Legacy compact code 0x{legacyCode:X8} must still decode validly");
                foreach (LayoutMode lm in Enum.GetValues<LayoutMode>())
                {
                    Check(!PresetCodec.ResolveCompactDockEnabled(legacyCode, lm), $"ResolveCompactDockEnabled must return false for 0x{legacyCode:X8}/{lm}");
                }
                Check((PresetCodec.WithMaterial(legacyCode, MaterialId.Mica) & PresetCodec.PresetCompactPrefMask) == 0u,
                    $"WithMaterial must clear legacy compact bits for 0x{legacyCode:X8}");
                Check((PresetCodec.WithAdaptiveWallpaperColor(legacyCode, true) & PresetCodec.PresetCompactPrefMask) == 0u,
                    $"WithAdaptiveWallpaperColor must clear legacy compact bits for 0x{legacyCode:X8}");
                Check((PresetCodec.WithMotionProfile(legacyCode, MotionProfile.Instant) & PresetCodec.PresetCompactPrefMask) == 0u,
                    $"WithMotionProfile must clear legacy compact bits for 0x{legacyCode:X8}");
            }
            RoundlyConfigSnapshot v4LegacyCompact = PresetCatalog.MakeMaterialConfig(MaterialId.LiquidGlass, LayoutMode.Islands, 50u);
            v4LegacyCompact.ActivePresetIndex = 0x04063200u;
            Check(PresetCatalog.MigrateConfigSnapshot(ref v4LegacyCompact) &&
                  (v4LegacyCompact.ActivePresetIndex & PresetCodec.PresetCompactPrefMask) == 0u &&
                  v4LegacyCompact.ActivePresetIndex == 0x04043200u,
                "MigrateConfigSnapshot must clear legacy Schema v4 compact bits while preserving material/variant/adaptive");
        }

        string appPath = Path.Combine(repoRoot, "tests", "fixtures", "material_first", "appearance_fixtures.json");
        Check(File.Exists(appPath), $"Missing {appPath}");
        using (JsonDocument doc = JsonDocument.Parse(File.ReadAllText(appPath)))
        {
            JsonElement root = doc.RootElement;
            foreach (JsonElement fc in root.GetProperty("frostCurve").EnumerateArray())
            {
                byte lvl = fc.GetProperty("level").GetByte();
                uint expectedMatKind = fc.GetProperty("materialKind").GetUInt32();
                GlassMaterialParams m = PresetCatalog.MakeLiquidGlassMaterial(lvl);
                Check(m.Material == expectedMatKind, $"Frost {lvl} materialKind mismatch");
                Check(MathF.Abs(m.Blur - fc.GetProperty("blur").GetSingle()) < 1e-3f, $"Frost {lvl} blur mismatch");
                Check(MathF.Abs(m.Refraction - fc.GetProperty("refraction").GetSingle()) < 1e-3f, $"Frost {lvl} refraction mismatch");
                Check(MathF.Abs(m.TintOpacity - fc.GetProperty("tintOpacity").GetSingle()) < 1e-3f, $"Frost {lvl} tintOpacity mismatch");
                Check(MathF.Abs(m.Dispersion - fc.GetProperty("dispersion").GetSingle()) < 1e-3f, $"Frost {lvl} dispersion mismatch");
                Check(MathF.Abs(m.Saturation - fc.GetProperty("saturation").GetSingle()) < 1e-3f, $"Frost {lvl} saturation mismatch");
            }

            // Continuity across 49 -> 50 -> 51
            GlassMaterialParams f49 = PresetCatalog.MakeLiquidGlassMaterial(49);
            GlassMaterialParams f50 = PresetCatalog.MakeLiquidGlassMaterial(50);
            GlassMaterialParams f51 = PresetCatalog.MakeLiquidGlassMaterial(51);
            Check(MathF.Abs(f50.Blur - f49.Blur) < 0.2f && MathF.Abs(f51.Blur - f50.Blur) < 0.2f, "Frost 49->50->51 blur jump too large");
            Check(MathF.Abs(f50.TintOpacity - f49.TintOpacity) < 0.02f, "Frost 49->50 opacity jump too large");

            var emptyAnalysis = new RoundlyWallpaperAnalysisPayload { Version = 1u, SizeBytes = 72u };
            foreach (JsonElement rec in root.GetProperty("recipes").EnumerateArray())
            {
                var matKind = (MaterialKind)rec.GetProperty("materialKind").GetUInt32();
                bool light = rec.GetProperty("light").GetBoolean();
                string expectedHex = rec.GetProperty("hex").GetString()!;
                float expectedTintOp = rec.GetProperty("tintOpacity").GetSingle();
                float expectedLumOp = rec.GetProperty("luminosityOpacity").GetSingle();
                float expectedNoiseOp = rec.GetProperty("noiseOpacity").GetSingle();

                GlassMaterialParams mat = PresetCatalog.MakeDefaultMaterial(matKind);
                if (matKind == MaterialKind.LiquidGlassIos26)
                {
                    mat = PresetCatalog.MakeLiquidGlassMaterial(0);
                }

                ResolvedMaterialAppearance res = AppearanceResolver.ResolveMaterialAppearance(
                    in mat, in emptyAnalysis, light, adaptiveWallpaperColor: false, customOverride: false);
                byte r = (byte)MathF.Round(res.Tint.R * 255f);
                byte g = (byte)MathF.Round(res.Tint.G * 255f);
                byte b = (byte)MathF.Round(res.Tint.B * 255f);
                string gotHex = $"#{r:X2}{g:X2}{b:X2}";
                Check(gotHex == expectedHex, $"Recipe ({matKind}, light={light}): got {gotHex}, expected {expectedHex}");
                Check(MathF.Abs(res.TintOpacity - expectedTintOp) < 1e-3f, $"Recipe ({matKind}, light={light}) tintOpacity mismatch");
                Check(MathF.Abs(res.LuminosityOpacity - expectedLumOp) < 1e-3f, $"Recipe ({matKind}, light={light}) luminosityOpacity mismatch");
                Check(MathF.Abs(res.NoiseOpacity - expectedNoiseOp) < 1e-3f, $"Recipe ({matKind}, light={light}) noiseOpacity mismatch");
            }

            // Contrast bounds & adaptive neutral invariance
            JsonElement cb = root.GetProperty("contrastBounds");
            GlassMaterialParams darkLiquid = PresetCatalog.MakeMaterial(MaterialId.LiquidGlass, 35);
            ResolvedMaterialAppearance darkRes = AppearanceResolver.ResolveMaterialAppearance(in darkLiquid, in emptyAnalysis, false, true, false);
            ResolvedMaterialAppearance lightRes = AppearanceResolver.ResolveMaterialAppearance(in darkLiquid, in emptyAnalysis, true, true, false);
            Check(MathF.Abs(darkRes.MaxBackgroundY - cb.GetProperty("darkMaxBackgroundY").GetSingle()) < 1e-4f, "darkMaxBackgroundY mismatch");
            Check(MathF.Abs(lightRes.MinBackgroundY - cb.GetProperty("lightMinBackgroundY").GetSingle()) < 1e-4f, "lightMinBackgroundY mismatch");

            // All 8 colorExtraction entries (including pale_sage) in appearance_fixtures.json
            foreach (JsonElement ce in root.GetProperty("colorExtraction").EnumerateArray())
            {
                string ceName = ce.GetProperty("name").GetString()!;
                byte cr = ce.GetProperty("r").GetByte();
                byte cg = ce.GetProperty("g").GetByte();
                byte ceB = ce.GetProperty("b").GetByte();
                bool expectHue = ce.GetProperty("expectHue").GetBoolean();
                float minConf = ce.GetProperty("minConfidence").GetSingle();

                byte[] solidImg = MakeSolidBgra(64, 64, cr, cg, ceB);
                RoundlyWallpaperAnalysisPayload analyzed = AppearanceResolver.AnalyzeWallpaper(solidImg, 64, 64);
                bool hasHue = (analyzed.Flags & WallpaperAnalysisFlags.HasHue) != 0u;
                Check(hasHue == expectHue, $"colorExtraction {ceName}: hasHue={hasHue}, expected={expectHue}");
                Check(analyzed.Confidence >= minConf - 1e-4f, $"colorExtraction {ceName}: confidence={analyzed.Confidence} < {minConf}");
                if (!expectHue)
                {
                    OklchColorF neuLch = AppearanceResolver.OklabToOklch(new OklabColorF(analyzed.DominantL, analyzed.DominantA, analyzed.DominantB));
                    Check(neuLch.C <= 1e-4f, $"colorExtraction {ceName} must have 0 chroma, got {neuLch.C}");
                }
            }

            // Pale-tint bucket negative coherence & coverage gates + Light Liquid tinted/neutral contour
            byte[] paleUnderCoverage = MakeSolidBgra(100, 100, 255, 255, 255);
            FillRectBgra(paleUnderCoverage, 100, 0, 0, 100, 10, 236, 244, 235); // 10% < 15%
            RoundlyWallpaperAnalysisPayload underRes = AppearanceResolver.AnalyzeWallpaper(paleUnderCoverage, 100, 100);
            Check((underRes.Flags & WallpaperAnalysisFlags.HasHue) == 0u, "Pale < 15% coverage must reject hue");

            byte[] paleSplitConflict = MakeSolidBgra(100, 100, 236, 244, 235);
            FillRectBgra(paleSplitConflict, 100, 0, 0, 100, 50, 244, 235, 244); // opposite hue 50% -> coherence < 0.75
            RoundlyWallpaperAnalysisPayload conflictRes = AppearanceResolver.AnalyzeWallpaper(paleSplitConflict, 100, 100);
            Check((conflictRes.Flags & WallpaperAnalysisFlags.HasHue) == 0u, "Conflicting pale hues (coherence < 0.75) must reject hue");

            byte[] paleCoherent = MakeSolidBgra(100, 100, 255, 255, 255);
            FillRectBgra(paleCoherent, 100, 0, 0, 100, 30, 236, 244, 235); // 30% coherent >= 15%
            RoundlyWallpaperAnalysisPayload coherentRes = AppearanceResolver.AnalyzeWallpaper(paleCoherent, 100, 100);
            Check((coherentRes.Flags & WallpaperAnalysisFlags.HasHue) != 0u, "Coherent pale >= 15% must detect hue");

            GlassMaterialParams lightLiquid = PresetCatalog.MakeMaterial(MaterialId.LiquidGlass, 35);
            ResolvedMaterialAppearance lightLiqPale = AppearanceResolver.ResolveMaterialAppearance(in lightLiquid, in coherentRes, systemLight: true, adaptiveWallpaperColor: true, customOverride: false);
            OklchColorF lightLiqTintLch = AppearanceResolver.OklabToOklch(AppearanceResolver.SrgbToOklab(lightLiqPale.Tint));
            OklchColorF lightLiqStrokeLch = AppearanceResolver.OklabToOklch(AppearanceResolver.SrgbToOklab(lightLiqPale.Stroke));
            Check(lightLiqTintLch.C >= 0.012f && lightLiqTintLch.C <= 0.052f, $"Light Liquid pale chroma out of range: {lightLiqTintLch.C}");
            Check(lightLiqStrokeLch.L >= 0.34f && lightLiqStrokeLch.L <= 0.43f && lightLiqStrokeLch.C <= 0.056f && lightLiqStrokeLch.C >= 0.008f,
                $"Light Liquid tinted stroke L/C out of range: L={lightLiqStrokeLch.L}, C={lightLiqStrokeLch.C}");

            ResolvedMaterialAppearance lightLiqNeu = AppearanceResolver.ResolveMaterialAppearance(in lightLiquid, in emptyAnalysis, systemLight: true, adaptiveWallpaperColor: true, customOverride: false);
            OklchColorF neuStrokeLch = AppearanceResolver.OklabToOklch(AppearanceResolver.SrgbToOklab(lightLiqNeu.Stroke));
            Check(neuStrokeLch.L >= 0.34f && neuStrokeLch.L <= 0.42f && neuStrokeLch.C <= 0.004f,
                $"Neutral Light Liquid stroke must be neutral grey L~0.38, got L={neuStrokeLch.L}, C={neuStrokeLch.C}");

            // Pure black/white/gray neutral wallpaper keeps strictly zero chroma
            foreach (uint flags in new uint[] { WallpaperAnalysisFlags.Valid | WallpaperAnalysisFlags.Solid, WallpaperAnalysisFlags.Valid })
            {
                var neutralAnalysis = new RoundlyWallpaperAnalysisPayload { Version = 1u, SizeBytes = 72u, Flags = flags, DominantL = 0.0f };
                ResolvedMaterialAppearance neutralOut = AppearanceResolver.ResolveMaterialAppearance(in darkLiquid, in neutralAnalysis, false, true, false);
                OklchColorF neutralLch = AppearanceResolver.OklabToOklch(AppearanceResolver.SrgbToOklab(neutralOut.Tint));
                Check(neutralLch.C <= 0.008f, $"Neutral wallpaper chroma must be <= 0.008, got {neutralLch.C}");
            }

            // Light Acrylic with hue applies >= 0.08 adaptive tintOpacity floor
            GlassMaterialParams acrylic = PresetCatalog.MakeMaterial(MaterialId.Acrylic);
            OklabColorF skyLab = AppearanceResolver.SrgbToOklab(new SrgbColorF(74 / 255f, 144 / 255f, 226 / 255f));
            var hueAnalysis = new RoundlyWallpaperAnalysisPayload
            {
                Version = 1u, SizeBytes = 72u,
                Flags = WallpaperAnalysisFlags.Valid | WallpaperAnalysisFlags.HasHue,
                DominantL = skyLab.L, DominantA = skyLab.A, DominantB = skyLab.B, Confidence = 0.9f
            };
            ResolvedMaterialAppearance lightAcrylicAd = AppearanceResolver.ResolveMaterialAppearance(in acrylic, in hueAnalysis, true, true, false);
            Check(lightAcrylicAd.TintOpacity >= 0.0799f, "Light Acrylic adaptive tintOpacity floor >= 0.08 violated");

            foreach (byte level in new byte[] { 0, 49, 50, 51, 100 })
            {
                GlassMaterialParams preset = PresetCatalog.MakeLiquidGlassMaterial(level);
                Check(LiquidFrostCurve.EstimatePercent(preset.Blur, preset.TintOpacity) == level,
                    $"Frost inverse mismatch at {level}%");
            }
            string appearanceXaml = File.ReadAllText(Path.Combine(repoRoot, "src", "settings", "Pages", "AppearancePage.xaml"));
            foreach (string range in new[]
            {
                "x:Name=\"RefractionSlider\" Minimum=\"0\" Maximum=\"1\"",
                "x:Name=\"EdgeWidthSlider\" Minimum=\"8\" Maximum=\"12\"",
                "x:Name=\"DispersionSlider\" Minimum=\"0\" Maximum=\"0.55\"",
                "x:Name=\"SpecularSharpnessSlider\" Minimum=\"14\" Maximum=\"24\"",
                "x:Name=\"FresnelSlider\" Minimum=\"0\" Maximum=\"1\""
            })
            {
                Check(appearanceXaml.Contains(range, StringComparison.Ordinal), $"Optics slider range missing: {range}");
            }
            GlassMaterialParams densityAcrylic = PresetCatalog.MakeMaterial(MaterialId.Acrylic);
            GlassMaterialParams densityBlur = PresetCatalog.MakeMaterial(MaterialId.Blur);
            Check(MaterialDensityMath.Apply(in densityAcrylic, 0.73f).Blur == densityAcrylic.Blur,
                "Acrylic density must not change blur");
            Check(MaterialDensityMath.Apply(in densityBlur, 0.73f).Blur == densityBlur.Blur,
                "Blur density must not change blur");

            foreach (MaterialId densityId in new[] { MaterialId.Acrylic, MaterialId.Blur })
            {
                GlassMaterialParams manual = PresetCatalog.MakeMaterial(densityId);
                manual.TintOpacity = 0.0f;
                ResolvedMaterialAppearance adaptiveOn = AppearanceResolver.ResolveMaterialAppearance(
                    in manual, in hueAnalysis, true, true, true);
                ResolvedMaterialAppearance adaptiveOff = AppearanceResolver.ResolveMaterialAppearance(
                    in manual, in hueAnalysis, true, false, true);
                Check(MathF.Abs(adaptiveOn.TintOpacity) < 1e-6f && MathF.Abs(adaptiveOff.TintOpacity) < 1e-6f,
                    $"{densityId} manual zero opacity must survive adaptive on/off");
                manual.TintOpacity = 0.37f;
                adaptiveOn = AppearanceResolver.ResolveMaterialAppearance(in manual, in hueAnalysis, true, true, true);
                adaptiveOff = AppearanceResolver.ResolveMaterialAppearance(in manual, in hueAnalysis, true, false, true);
                Check(MathF.Abs(adaptiveOn.TintOpacity - 0.37f) < 1e-6f &&
                      MathF.Abs(adaptiveOff.TintOpacity - 0.37f) < 1e-6f,
                    $"{densityId} manual opacity must be independent of adaptive hue");
            }

            // Paired with the C3 vectors in contracts_tests.cpp.
            foreach (var vector in new[]
            {
                (P10: 0.0f, P50: 0.05f, P90: 0.10f, Stroke: 0.25336f, Flags: AppearanceFlags.LumaAdapted | AppearanceFlags.LumaDarkBg),
                (P10: 0.75f, P50: 0.90f, P90: 1.00f, Stroke: 0.13135f, Flags: AppearanceFlags.LumaAdapted | AppearanceFlags.LumaLightBg),
                (P10: 0.45f, P50: 0.50f, P90: 0.55f, Stroke: 0.18052f, Flags: AppearanceFlags.LumaAdapted)
            })
            {
                var lumaAnalysis = new RoundlyWallpaperAnalysisPayload
                {
                    Version = 1u, SizeBytes = 72u,
                    Flags = WallpaperAnalysisFlags.Valid | WallpaperAnalysisFlags.HasLuma,
                    StripLumaP10 = vector.P10, StripLumaP50 = vector.P50, StripLumaP90 = vector.P90
                };
                ResolvedMaterialAppearance resolved = AppearanceResolver.ResolveMaterialAppearance(
                    in darkLiquid, in lumaAnalysis, false, false, false);
                Check(MathF.Abs(resolved.StrokeOpacity - vector.Stroke) < 1e-4f,
                    $"C# luma vector {vector.P50}: stroke {resolved.StrokeOpacity}");
                Check((resolved.Flags & AppearanceFlags.LumaAdapted) == (vector.Flags & AppearanceFlags.LumaAdapted) &&
                      (resolved.Flags & AppearanceFlags.LumaLightBg) == (vector.Flags & AppearanceFlags.LumaLightBg) &&
                      (resolved.Flags & AppearanceFlags.LumaDarkBg) == (vector.Flags & AppearanceFlags.LumaDarkBg),
                    $"C# luma vector {vector.P50}: flags {resolved.Flags:X}");
                Check(MathF.Abs(resolved.NoiseOpacity - (1f / 255f)) < 1e-6f,
                    $"C# luma vector {vector.P50}: dither opacity");
            }
        }
    }

    private static byte[] MakeSolidBgra(int w, int h, byte r, byte g, byte b)
    {
        var buf = new byte[w * h * 4];
        for (int i = 0; i < buf.Length; i += 4)
        {
            buf[i + 0] = b;
            buf[i + 1] = g;
            buf[i + 2] = r;
            buf[i + 3] = 255;
        }
        return buf;
    }

    private static void FillRectBgra(byte[] buf, int stridePx, int x0, int y0, int w, int h, byte r, byte g, byte b)
    {
        for (int y = y0; y < y0 + h; y++)
        {
            for (int x = x0; x < x0 + w; x++)
            {
                int off = (y * stridePx + x) * 4;
                buf[off + 0] = b;
                buf[off + 1] = g;
                buf[off + 2] = r;
                buf[off + 3] = 255;
            }
        }
    }

    private static void TestMaterialCardNonTruncationAndThumbnails(string repoRoot)
    {
        Console.WriteLine("[TEST] Material card non-truncation layout, narrow preview invariants & 5 distinct cached thumbnails...");

        string settingsDir = Path.Combine(repoRoot, "src", "settings");
        string appearanceXaml = File.ReadAllText(Path.Combine(settingsDir, "Pages", "AppearancePage.xaml"), Encoding.UTF8);
        string appearanceCs = File.ReadAllText(Path.Combine(settingsDir, "Pages", "AppearancePage.xaml.cs"), Encoding.UTF8);

        foreach (string tbName in new[] { "MatCardLiquidText", "MatCardMicaText", "MatCardMicaAltText", "MatCardAcrylicText", "MatCardBlurText" })
        {
            Match m = Regex.Match(appearanceXaml, $@"<TextBlock[\s\S]*?x:Name=""{tbName}""[\s\S]*?/>");
            Check(m.Success, $"Missing Material card label {tbName}");
            Check(m.Value.Contains("TextWrapping=\"WrapWholeWords\"", StringComparison.Ordinal), $"{tbName} must use WrapWholeWords");
            Check(m.Value.Contains("TextTrimming=\"None\"", StringComparison.Ordinal), $"{tbName} must use TextTrimming=None");
            Check(m.Value.Contains("MaxLines=\"2\"", StringComparison.Ordinal), $"{tbName} must set MaxLines=2");
            Check(m.Value.Contains("LineHeight=\"15\"", StringComparison.Ordinal), $"{tbName} must set LineHeight=15");
            Check(m.Value.Contains("MinHeight=\"30\"", StringComparison.Ordinal), $"{tbName} must set MinHeight=30");
            Check(m.Value.Contains("FontSize=\"11\"", StringComparison.Ordinal), $"{tbName} must keep FontSize=11");
        }

        foreach (string thumbBrush in new[] { "MatThumbLiquidBrush", "MatThumbMicaBrush", "MatThumbMicaAltBrush", "MatThumbAcrylicBrush", "MatThumbBlurBrush" })
        {
            Check(appearanceXaml.Contains($"x:Name=\"{thumbBrush}\"", StringComparison.Ordinal), $"AppearancePage.xaml missing {thumbBrush}");
        }
        Check(!appearanceXaml.Contains("#FF181E27", StringComparison.Ordinal), "AppearancePage.xaml must not keep hardcoded #FF181E27 flat card fills");

        // Narrow preview conflict + Fluent glyph icons checks
        Check(appearanceXaml.Contains("x:Name=\"PreviewViewportRow\"", StringComparison.Ordinal), "AppearancePage.xaml missing PreviewViewportRow");
        Check(!appearanceCs.Contains("RightCanvasHost.MaxHeight = 320;", StringComparison.Ordinal), "AppearancePage.xaml.cs must not clip PreviewMetaText via MaxHeight = 320");
        Check(appearanceCs.Contains("\\uE701", StringComparison.Ordinal) &&
              appearanceCs.Contains("\\uE767", StringComparison.Ordinal) &&
              appearanceCs.Contains("\\uE83F", StringComparison.Ordinal) &&
              appearanceCs.Contains("\\uEA8F", StringComparison.Ordinal),
            "PopulatePreviewIconsCanvas must render Wi-Fi/Volume/Battery/Bell Fluent glyphs");
        Check(appearanceCs.Contains("PreviewShapeLayoutHelper.Compute(", StringComparison.Ordinal),
            "AppearancePage must use PreviewShapeLayoutHelper.Compute for single DIP parity");
        Check(appearanceCs.Contains("UpdatePreviewModeBadge(gpuMs);", StringComparison.Ordinal) &&
              appearanceCs.Contains("StartBackdropReloadProbe();", StringComparison.Ordinal),
            "AppearancePage must fix async reload race in StartBackdropReloadProbe, Resize, and SetEdge");

        // Bimodal contrasting crop check: must prefer boundary spanning BOTH dark & light over solid regions
        byte[] splitImg = MakeSolidBgra(256, 192, 18, 22, 30);
        FillRectBgra(splitImg, 256, 0, 0, 256, 86, 220, 228, 236); // Bright sky top, dark lower ground, sharp horizon at y=86
        byte[] splitCrop = MaterialCardThumbnailRenderer.PickContrastingCrop(splitImg, 256, 192, 256 * 4, systemLight: false);
        float splitMinL = 1.0f;
        float splitMaxL = 0.0f;
        for (int p = 0; p < splitCrop.Length; p += 4)
        {
            float y = (0.0722f * splitCrop[p] + 0.7152f * splitCrop[p + 1] + 0.2126f * splitCrop[p + 2]) / 255.0f;
            splitMinL = Math.Min(splitMinL, y);
            splitMaxL = Math.Max(splitMaxL, y);
        }
        Check(splitMinL < 0.25f && splitMaxL > 0.75f,
            $"PickContrastingCrop must prefer bimodal dark+light horizon (got minL={splitMinL:F2}, maxL={splitMaxL:F2})");

        // Layout invariant checks across RU & EN, Wide & Narrow, 1.0x..2.0x TextScaleFactor
        string[] cardKeys =
        [
            "MatCardLiquidLabel.Text",
            "MatCardMicaLabel.Text",
            "MatCardMicaAltLabel.Text",
            "MatCardAcrylicLabel.Text",
            "MatCardBlurLabel.Text"
        ];
        foreach (string culture in new[] { "en-US", "ru-RU" })
        {
            string[] labels = cardKeys.Select(k => StringsService.GetForCulture(k, culture)).ToArray();
            foreach (double scale in new[] { 1.0, 1.25, 1.5, 2.0 })
            {
                foreach (double gridW in new[] { 340.0, 420.0, 480.0, 760.0 })
                {
                    int cols = MaterialCardLayoutHelper.ChooseColumnCount(gridW, labels, textScaleFactor: scale);
                    double cardTextW = ((gridW - (cols - 1) * MaterialCardLayoutHelper.DefaultColumnSpacingDip) / cols)
                                       - MaterialCardLayoutHelper.DefaultCardChromeDip;
                    foreach (string lbl in labels)
                    {
                        Check(MaterialCardLayoutHelper.FitsInTwoLinesWithoutTrimming(lbl, cardTextW, textScaleFactor: scale),
                            $"Card label overflow ({culture}, gridW={gridW}, scale={scale}, cols={cols}): \"{lbl}\" into {cardTextW:F1} DIP");
                    }
                }
            }
        }
        string[] ruLabels = cardKeys.Select(k => StringsService.GetForCulture(k, "ru-RU")).ToArray();
        Check(MaterialCardLayoutHelper.ChooseColumnCount(480.0, ruLabels, textScaleFactor: 1.0) == 5,
            "Wide 480 DIP at 1.0x textScale should keep 5-across card row in RU");
        Check(MaterialCardLayoutHelper.ChooseColumnCount(480.0, ruLabels, textScaleFactor: 1.5) == 3,
            "1.5x textScale at 480 DIP should gracefully switch to 3+2 RU layout");
        Check(MaterialCardLayoutHelper.ChooseColumnCount(360.0, ruLabels, textScaleFactor: 1.0) == 3,
            "Tight 360 DIP grid should gracefully switch to 3+2 RU layout");

        // Software thumbnail renderer distinction across contrasting wallpaper AND solid #000000
        var terraceImg = new byte[192 * 108 * 4];
        for (int y = 0; y < 108; y++)
        {
            for (int x = 0; x < 192; x++)
            {
                int off = (y * 192 + x) * 4;
                bool ridge = ((y + (int)(MathF.Sin(x * 0.08f) * 8.0f)) / 14) % 2 == 0;
                terraceImg[off + 0] = (byte)(ridge ? 42 : 18);
                terraceImg[off + 1] = (byte)(ridge ? 132 + (y / 2) : 64);
                terraceImg[off + 2] = (byte)(ridge ? 98 : 34);
                terraceImg[off + 3] = 255;
            }
        }
        RoundlyWallpaperAnalysisPayload terraceAnalysis = AppearanceResolver.AnalyzeWallpaper(terraceImg, 192, 108);
        byte[] terraceCrop = MaterialCardThumbnailRenderer.PickContrastingCrop(terraceImg, 192, 108, 192 * 4, systemLight: false);
        byte[][] thumbs = MaterialCardThumbnailRenderer.RenderAllThumbnails(
            terraceCrop,
            MaterialCardThumbnailRenderer.ThumbWidth,
            MaterialCardThumbnailRenderer.ThumbHeight,
            in terraceAnalysis,
            systemLight: false,
            appsLight: false,
            adaptiveWallpaperColor: true);

        Check(thumbs.Length == 5, "Expected 5 material thumbnails");
        int expectedBytes = MaterialCardThumbnailRenderer.ThumbWidth * MaterialCardThumbnailRenderer.ThumbHeight * 4;
        for (int i = 0; i < 5; i++)
        {
            Check(thumbs[i].Length == expectedBytes, $"Thumbnail {i} byte length mismatch");
        }

        // Pairwise distinctness across all 5 cards
        for (int i = 0; i < 5; i++)
        {
            for (int j = i + 1; j < 5; j++)
            {
                double diff = MeanInteriorChannelDiff(thumbs[i], thumbs[j], MaterialCardThumbnailRenderer.ThumbWidth, MaterialCardThumbnailRenderer.ThumbHeight);
                Check(diff >= 2.0, $"Thumbnails {i} and {j} are too similar (meanDiff={diff:F2})");
            }
        }

        double lumaMica = MeanInteriorLuma(thumbs[1], MaterialCardThumbnailRenderer.ThumbWidth, MaterialCardThumbnailRenderer.ThumbHeight);
        double lumaMicaAlt = MeanInteriorLuma(thumbs[2], MaterialCardThumbnailRenderer.ThumbWidth, MaterialCardThumbnailRenderer.ThumbHeight);
        Check(lumaMicaAlt < lumaMica - 1.5, $"Dark MicaAlt thumbnail ({lumaMicaAlt:F2}) must be visibly deeper than Dark Mica ({lumaMica:F2})");

        double noiseAcrylic = HighFreqGrainScore(thumbs[3], MaterialCardThumbnailRenderer.ThumbWidth, MaterialCardThumbnailRenderer.ThumbHeight);
        double noiseBlur = HighFreqGrainScore(thumbs[4], MaterialCardThumbnailRenderer.ThumbWidth, MaterialCardThumbnailRenderer.ThumbHeight);
        Check(noiseAcrylic > noiseBlur + 0.5 && noiseAcrylic < 4.5,
            $"Acrylic thumbnail sRGB grain ({noiseAcrylic:F2}) must be subtle (+-2.55 8-bit) and > Blur ({noiseBlur:F2})");

        double rimLiquid = PerimeterEdgeContrast(thumbs[0], MaterialCardThumbnailRenderer.ThumbWidth, MaterialCardThumbnailRenderer.ThumbHeight);
        double rimMica = PerimeterEdgeContrast(thumbs[1], MaterialCardThumbnailRenderer.ThumbWidth, MaterialCardThumbnailRenderer.ThumbHeight);
        Check(rimLiquid > rimMica, $"Liquid Glass thumbnail edge highlight ({rimLiquid:F2}) must exceed Mica ({rimMica:F2})");

        // Pure #000000 desktop still produces 5 distinct thumbnails via synthetic depth ramp
        byte[] blackImg = MakeSolidBgra(64, 64, 0, 0, 0);
        RoundlyWallpaperAnalysisPayload blackAnalysis = AppearanceResolver.AnalyzeWallpaper(blackImg, 64, 64);
        byte[] blackCrop = MaterialCardThumbnailRenderer.PickContrastingCrop(blackImg, 64, 64, 64 * 4, systemLight: false, solidColorRgb: 0u);
        byte[][] blackThumbs = MaterialCardThumbnailRenderer.RenderAllThumbnails(
            blackCrop,
            MaterialCardThumbnailRenderer.ThumbWidth,
            MaterialCardThumbnailRenderer.ThumbHeight,
            in blackAnalysis,
            systemLight: false,
            appsLight: true,
            adaptiveWallpaperColor: true);
        for (int i = 0; i < 5; i++)
        {
            for (int j = i + 1; j < 5; j++)
            {
                double diff = MeanInteriorChannelDiff(blackThumbs[i], blackThumbs[j], MaterialCardThumbnailRenderer.ThumbWidth, MaterialCardThumbnailRenderer.ThumbHeight);
                Check(diff >= 1.5, $"Black #000000 thumbnails {i} and {j} must remain distinct (meanDiff={diff:F2})");
            }
        }
        double blackNoiseAcrylic = HighFreqGrainScore(blackThumbs[3], MaterialCardThumbnailRenderer.ThumbWidth, MaterialCardThumbnailRenderer.ThumbHeight);
        double blackNoiseBlur = HighFreqGrainScore(blackThumbs[4], MaterialCardThumbnailRenderer.ThumbWidth, MaterialCardThumbnailRenderer.ThumbHeight);
        Check(blackNoiseAcrylic > blackNoiseBlur + 0.5 && blackNoiseAcrylic < 4.5,
            $"Black Acrylic sRGB grain ({blackNoiseAcrylic:F2}) must be subtle (+-2.55 8-bit) and > Blur ({blackNoiseBlur:F2})");
    }

    private static double MeanInteriorChannelDiff(byte[] a, byte[] b, int w, int h)
    {
        double sum = 0.0;
        int n = 0;
        for (int y = 16; y < h - 16; y++)
        {
            for (int x = 16; x < w - 16; x++)
            {
                int off = (y * w + x) * 4;
                sum += Math.Abs(a[off] - b[off]) + Math.Abs(a[off + 1] - b[off + 1]) + Math.Abs(a[off + 2] - b[off + 2]);
                n += 3;
            }
        }
        return n > 0 ? sum / n : 0.0;
    }

    private static double MeanInteriorLuma(byte[] img, int w, int h)
    {
        double sum = 0.0;
        int n = 0;
        for (int y = 20; y < h - 20; y++)
        {
            for (int x = 22; x < w - 22; x++)
            {
                int off = (y * w + x) * 4;
                sum += 0.0722 * img[off] + 0.7152 * img[off + 1] + 0.2126 * img[off + 2];
                n++;
            }
        }
        return n > 0 ? sum / n : 0.0;
    }

    private static double HighFreqGrainScore(byte[] img, int w, int h)
    {
        double sum = 0.0;
        int n = 0;
        for (int y = 22; y < h - 22; y++)
        {
            for (int x = 24; x < w - 24; x++)
            {
                int c = (y * w + x) * 4;
                int l = c - 4;
                int r = c + 4;
                int u = c - w * 4;
                int d = c + w * 4;
                double lc = 0.0722 * img[c] + 0.7152 * img[c + 1] + 0.2126 * img[c + 2];
                double ll = 0.0722 * img[l] + 0.7152 * img[l + 1] + 0.2126 * img[l + 2];
                double lr = 0.0722 * img[r] + 0.7152 * img[r + 1] + 0.2126 * img[r + 2];
                double lu = 0.0722 * img[u] + 0.7152 * img[u + 1] + 0.2126 * img[u + 2];
                double ld = 0.0722 * img[d] + 0.7152 * img[d + 1] + 0.2126 * img[d + 2];
                sum += Math.Abs(lc - 0.25 * (ll + lr + lu + ld));
                n++;
            }
        }
        return n > 0 ? sum / n : 0.0;
    }

    private static double PerimeterEdgeContrast(byte[] img, int w, int h)
    {
        double sum = 0.0;
        int n = 0;
        int yTop = 12;
        for (int x = 28; x < w - 28; x++)
        {
            int oOut = ((yTop - 3) * w + x) * 4;
            int oRim = (yTop * w + x) * 4;
            double lOut = 0.0722 * img[oOut] + 0.7152 * img[oOut + 1] + 0.2126 * img[oOut + 2];
            double lRim = 0.0722 * img[oRim] + 0.7152 * img[oRim + 1] + 0.2126 * img[oRim + 2];
            sum += Math.Max(0.0, lRim - lOut);
            n++;
        }
        return n > 0 ? sum / n : 0.0;
    }

    private static RoundlyConfigSnapshot BuildFixtureMigrationInputConfig(string caseName, uint inputCode)
    {
        RoundlyConfigSnapshot cfg = PresetCatalog.MakeMaterialConfig(MaterialId.Acrylic, LayoutMode.Docked);
        cfg.ActivePresetIndex = inputCode;

        switch (caseName)
        {
            case "legacy_0_ios26":
                cfg.BaseMaterial = new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.LiquidGlassIos26,
                    PreferredTier = (uint)RenderTier.Auto,
                    Refraction = 26.0f, EdgeWidth = 20.0f, Dispersion = 3.5f, Blur = 1.5f, Saturation = 1.45f, SmoothK = 6.0f,
                    TintR = 0.94f, TintG = 0.96f, TintB = 1.0f, TintOpacity = 0.08f,
                    RimDarkening = 0.0f, SpecularIntensity = 0.50f, SpecularSharpness = 10.0f, Fresnel = 1.15f,
                    LightDirX = -0.6f, LightDirY = -0.8f
                };
                cfg.BaseLayout = PresetCatalog.MakeDefaultLayout(LayoutMode.Islands);
                break;

            case "v3_circles_liquid_radius999":
                cfg.BaseMaterial = PresetCatalog.MakeLiquidGlassMaterial(0);
                cfg.BaseLayout = PresetCatalog.MakeDefaultLayout(LayoutMode.IndividualElements);
                break;

            case "legacy_1_ios27":
                cfg.BaseMaterial = new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.LiquidGlassIos27,
                    PreferredTier = (uint)RenderTier.Auto,
                    Refraction = 14.0f, EdgeWidth = 14.0f, Dispersion = 1.0f, Blur = 4.0f, Saturation = 1.25f, SmoothK = 4.0f,
                    TintR = 0.90f, TintG = 0.93f, TintB = 0.98f, TintOpacity = 0.24f,
                    RimDarkening = 0.28f, SpecularIntensity = 0.85f, SpecularSharpness = 32.0f, Fresnel = 0.85f,
                    LightDirX = -0.6f, LightDirY = -0.8f
                };
                cfg.BaseLayout = PresetCatalog.MakeDefaultLayout(LayoutMode.Islands);
                break;

            case "legacy_2_aero7_docked":
            case "v1_aero7_to_acrylic":
                cfg.BaseMaterial = new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.Aero7,
                    PreferredTier = (uint)RenderTier.Auto,
                    EdgeWidth = 4.0f, Blur = 7.0f, Saturation = 1.15f,
                    TintR = 0.45f, TintG = 0.68f, TintB = 0.92f, TintOpacity = 0.32f,
                    RimDarkening = 0.15f, SpecularIntensity = 0.65f, SpecularSharpness = 24.0f, Fresnel = 0.35f,
                    LightDirX = -0.5f, LightDirY = -0.85f, AeroReflections = 1u
                };
                cfg.BaseLayout = PresetCatalog.MakeDefaultLayout(LayoutMode.Docked);
                break;

            case "v2_clear_minimal":
                cfg.BaseMaterial = PresetCatalog.MakeMaterial(MaterialId.Clear);
                cfg.BaseLayout = PresetCatalog.MakeDefaultLayout(LayoutMode.Docked);
                break;

            case "v3_liquid_0":
                cfg.BaseMaterial = PresetCatalog.MakeLiquidGlassMaterial(0);
                cfg.BaseLayout = PresetCatalog.MakeDefaultLayout(LayoutMode.Islands);
                break;

            case "v3_liquid_50":
                cfg.BaseMaterial = PresetCatalog.MakeLiquidGlassMaterial(50);
                cfg.BaseLayout = PresetCatalog.MakeDefaultLayout(LayoutMode.Islands);
                break;

            case "v3_pill_acrylic":
                cfg.BaseMaterial = new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.Acrylic,
                    PreferredTier = (uint)RenderTier.Auto,
                    Blur = 13.0f, Saturation = 1.04f,
                    TintR = 0x20 / 255.0f, TintG = 0x26 / 255.0f, TintB = 0x2E / 255.0f, TintOpacity = 0.64f,
                    SpecularIntensity = 0.10f, SpecularSharpness = 12.0f, Fresnel = 0.24f,
                    LightDirX = -0.52f, LightDirY = -0.85f
                };
                cfg.BaseLayout = PresetCatalog.MakeDefaultLayout(LayoutMode.ChromebookPill);
                break;

            case "v3_islands_swatch_stripped":
                // Exact unmodified v3 Islands swatch #3 optical fingerprint
                cfg.BaseMaterial = new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.Acrylic,
                    PreferredTier = (uint)RenderTier.T1_CompositionLive,
                    Blur = 7.5f, Saturation = 1.00f,
                    TintR = 0x2E / 255.0f, TintG = 0x34 / 255.0f, TintB = 0x40 / 255.0f, TintOpacity = 0.82f,
                    SpecularIntensity = 0.08f, SpecularSharpness = 12.0f, Fresnel = 0.16f,
                    LightDirX = -0.52f, LightDirY = -0.85f
                };
                cfg.BaseLayout = PresetCatalog.MakeDefaultLayout(LayoutMode.Islands);
                break;

            case "v3_islands_custom_rgb_preserved":
                cfg.BaseMaterial = PresetCatalog.MakeMaterial(MaterialId.Acrylic, 0u, (uint)RenderTier.T1_CompositionLive);
                cfg.BaseMaterial.TintR = 0.42f;
                cfg.BaseMaterial.TintG = 0.18f;
                cfg.BaseMaterial.TintB = 0.77f;
                cfg.BaseLayout = PresetCatalog.MakeDefaultLayout(LayoutMode.Islands);
                break;

            case "v3_fluent_pill_compact_preserved":
            case "future_schema_5_untouched":
            default:
                cfg.BaseMaterial = PresetCatalog.MakeMaterial(MaterialId.Acrylic);
                cfg.BaseLayout = PresetCatalog.MakeDefaultLayout(LayoutMode.ChromebookPill);
                break;
        }
        return cfg;
    }

    private static void TestApplyMaterialAndLayoutSelection()
    {
        Console.WriteLine("[TEST] Orthogonal ApplyMaterialSelection / ApplyLayoutSelection & Adaptive manual tint preservation...");

        RoundlyConfigSnapshot current = PresetCatalog.MakeDefaultConfig();
        current.Enabled = 0; // User paused
        current.BaseLayout = PresetCatalog.MakeDefaultLayout(LayoutMode.ChromebookPill);
        current.BaseLayout.SizeMode = (uint)TaskbarSizeMode.Custom;
        current.BaseLayout.CustomThicknessPx = 56.0f;
        current.BaseLayout.FittsEdgeExtend = 0u;
        current.ActivePresetIndex = PresetCodec.WithAdaptiveWallpaperColor(current.ActivePresetIndex, true);

        var customStart = new StateRuleOverride
        {
            Enabled = 1,
            Material = PresetCatalog.MakeMaterial(MaterialId.Acrylic),
            Layout = PresetCatalog.MakeDefaultLayout(LayoutMode.Docked)
        };
        current.SetState(DynamicStateId.StartOpen, in customStart);

        // Switching material preserves shape, custom thickness, Fitts, adaptive, Enabled, and custom rules
        RoundlyConfigSnapshot nextMat = AppStateService.ApplyMaterialSelection(in current, MaterialId.Mica);
        Check(nextMat.Enabled == 0, "ApplyMaterialSelection must preserve Enabled=0");
        Check(PresetCodec.GetMaterialId(nextMat.ActivePresetIndex) == MaterialId.Mica, "Material should change to Mica");
        Check(PresetCodec.GetAdaptiveWallpaperColor(nextMat.ActivePresetIndex), "ApplyMaterialSelection must preserve Adaptive flag");
        Check(nextMat.BaseLayout.Mode == (uint)LayoutMode.ChromebookPill, "ApplyMaterialSelection must preserve BaseLayout.Mode");
        Check(MathF.Abs(nextMat.BaseLayout.CustomThicknessPx - 56.0f) < 1e-4f, "ApplyMaterialSelection must preserve CustomThicknessPx");
        Check(nextMat.BaseLayout.FittsEdgeExtend == 0u, "ApplyMaterialSelection must preserve FittsEdgeExtend");
        Check(nextMat.GetState(DynamicStateId.StartOpen).Enabled == 1, "ApplyMaterialSelection must preserve custom StartOpen rule");

        // Switching shape preserves material, adaptive, Enabled, sizeMode, custom thickness
        RoundlyConfigSnapshot nextLay = AppStateService.ApplyLayoutSelection(in nextMat, LayoutMode.IndividualElements);
        Check(PresetCodec.GetMaterialId(nextLay.ActivePresetIndex) == MaterialId.Mica, "ApplyLayoutSelection must preserve MaterialId");
        Check(nextLay.BaseMaterial.Material == (uint)MaterialKind.MicaEmulated, "ApplyLayoutSelection must preserve BaseMaterial");
        Check(PresetCodec.GetAdaptiveWallpaperColor(nextLay.ActivePresetIndex), "ApplyLayoutSelection must preserve Adaptive flag");
        Check(nextLay.BaseLayout.Mode == (uint)LayoutMode.IndividualElements, "ApplyLayoutSelection must set IndividualElements");
        Check(nextLay.BaseLayout.SizeMode == (uint)TaskbarSizeMode.Custom, "ApplyLayoutSelection must preserve SizeMode");
        Check(MathF.Abs(nextLay.BaseLayout.CustomThicknessPx - 56.0f) < 1e-4f, "ApplyLayoutSelection must preserve CustomThicknessPx");
        Check(nextLay.BaseLayout.StyleTrayOverflow == 0u, "ApplyLayoutSelection must clear StyleTrayOverflow");

        // Manual tint preserved across Adaptive ON -> OFF toggle
        RoundlyConfigSnapshot manualCfg = PresetCatalog.MakeDefaultConfig();
        manualCfg.BaseMaterial.TintR = 0.88f;
        manualCfg.BaseMaterial.TintG = 0.22f;
        manualCfg.BaseMaterial.TintB = 0.44f;
        manualCfg.ActivePresetIndex = PresetCodec.WithMaterial(manualCfg.ActivePresetIndex, MaterialId.LiquidGlass, PresetCodec.VariantCustom);
        manualCfg.ActivePresetIndex = PresetCodec.WithAdaptiveWallpaperColor(manualCfg.ActivePresetIndex, true);
        manualCfg.ActivePresetIndex = PresetCodec.WithAdaptiveWallpaperColor(manualCfg.ActivePresetIndex, false);
        Check(PresetCodec.GetVariant(manualCfg.ActivePresetIndex) == PresetCodec.VariantCustom, "Toggling Adaptive ON/OFF must preserve VariantCustom");
        Check(MathF.Abs(manualCfg.BaseMaterial.TintR - 0.88f) < 1e-5f, "Toggling Adaptive ON/OFF must preserve manual TintR");
    }

    private static void TestLocalConfigCacheSchema4()
    {
        Console.WriteLine("[TEST] LocalConfigCache precedence, .bak-pre-schema4 on BOTH cache & mainConfig, and future schema > 4 guard...");

        string cacheRoot = Path.Combine(Path.GetTempPath(), $"roundly_cs_cache_v4_{Environment.ProcessId}");
        if (Directory.Exists(cacheRoot)) Directory.Delete(cacheRoot, recursive: true);
        Directory.CreateDirectory(cacheRoot);

        try
        {
            string mainPath = Path.Combine(cacheRoot, "config.json");
            string cachePath = Path.Combine(cacheRoot, "settings_ui_cache.json");

            RoundlyConfigSnapshot v3Cache = PresetCatalog.MakeDefaultConfig();
            v3Cache.ActivePresetIndex = 0x03000005u;
            string preCacheJson = JsonSerializer.Serialize(RoundlyConfigDto.FromNative(in v3Cache), TestJsonContext.Default.RoundlyConfigDto);
            File.WriteAllText(cachePath, preCacheJson);

            RoundlyConfigSnapshot v3Main = PresetCatalog.MakeDefaultConfig();
            v3Main.ActivePresetIndex = 0x03000000u;
            v3Main.Revision = 77;
            string preMainJson = JsonSerializer.Serialize(RoundlyConfigDto.FromNative(in v3Main), TestJsonContext.Default.RoundlyConfigDto);
            File.WriteAllText(mainPath, preMainJson);

            RoundlyConfigSnapshot? loaded = LocalConfigCache.TryLoad(mainPath, cachePath);
            Check(loaded.HasValue && loaded.Value.Revision == 77, "Main config.json must take precedence over settings_ui_cache.json");
            Check(PresetCodec.GetSchema(loaded!.Value.ActivePresetIndex) == 4u, "Loaded pre-v4 config must migrate to Schema 4");

            RoundlyConfigSnapshot v4Save = PresetCatalog.MakeDefaultConfig();
            v4Save.Revision = 88;
            LocalConfigCache.TrySave(in v4Save, cachePath, mainPath);

            string cacheBackup = cachePath + LocalConfigCache.PreSchema4BackupSuffix;
            string mainBackup = mainPath + LocalConfigCache.PreSchema4BackupSuffix;
            Check(File.Exists(cacheBackup), "TrySave must create .bak-pre-schema4 for cachePath");
            Check(File.Exists(mainBackup), "TrySave must create .bak-pre-schema4 for mainConfigPath");
            Check(File.ReadAllText(cacheBackup) == preCacheJson, "cachePath .bak-pre-schema4 must match original bytes");
            Check(File.ReadAllText(mainBackup) == preMainJson, "mainConfigPath .bak-pre-schema4 must match original bytes");

            // Future schema > 4 must NEVER be overwritten on EITHER path
            string futCache = Path.Combine(cacheRoot, "fut_cache.json");
            string futMain = Path.Combine(cacheRoot, "fut_main.json");
            RoundlyConfigSnapshot futDisk = PresetCatalog.MakeDefaultConfig();
            futDisk.ActivePresetIndex = 0x05000000u;
            string futJson = JsonSerializer.Serialize(RoundlyConfigDto.FromNative(in futDisk), TestJsonContext.Default.RoundlyConfigDto);
            File.WriteAllText(futCache, futJson);
            File.WriteAllText(futMain, futJson);

            LocalConfigCache.TrySave(in v4Save, futCache, futMain);
            Check(File.ReadAllText(futCache) == futJson, "Future schema > 4 cachePath was overwritten");
            Check(File.ReadAllText(futMain) == futJson, "Future schema > 4 mainConfigPath was overwritten");

            LocalConfigCache.TrySave(in futDisk, cachePath, mainPath);
            RoundlyConfigSnapshot? reLoaded = LocalConfigCache.TryLoad(mainPath, cachePath);
            Check(reLoaded.HasValue && reLoaded.Value.Revision == 88, "Target schema > 4 TrySave must not overwrite existing configs");
        }
        finally
        {
            if (Directory.Exists(cacheRoot)) Directory.Delete(cacheRoot, recursive: true);
        }
    }

    private static void TestDiagnosticsExportDefaultAndOptInAndPrivacy(string repoRoot)
    {
        Console.WriteLine("[TEST] Diagnostics ZIP export (default vs opt-in *.dmp + lock-safe + PII redaction)...");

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
            File.WriteAllText(Path.Combine(dataDir, "config.json"),
                "{\"revision\":7,\"path\":\"C:\\\\Users\\\\SecretDevUser\\\\Documents\\\\config.json\"}");
            string liveLogPath = Path.Combine(logsDir, "roundlyd.log");
            string privateLogPath = Path.Combine(logsDir, "SecretDevUser.log.1");
            string deniedLogPath = Path.Combine(logsDir, "denied.log");
            File.WriteAllText(privateLogPath,
                "2026-12-13 INFO path=C:\\Users\\SecretDevUser\\Documents\\private.docx user=SecretDevUser\n");
            File.WriteAllText(deniedLogPath, "denied log fixture\n");
            File.WriteAllText(Path.Combine(dumpsDir, "crash_sample.dmp"), "MINIDUMP_TEST_PAYLOAD");

            string profilesPath = Path.Combine(repoRoot, "profiles", "win11_profiles.json");
            var paths = new DiagnosticsExportPaths
            {
                RoundlyDataDir = dataDir,
                ProfilesFilePath = profilesPath
            };

            RoundlyConfigSnapshot cfg = PresetCatalog.MakeDefaultConfig();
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
            unsafe
            {
                byte[] fakeConflictPath = Encoding.UTF8.GetBytes(@"C:\Users\SecretDevUser\AppData\Local\ConflictingMod.dll");
                int copyLen = Math.Min(fakeConflictPath.Length, 63);
                for (int i = 0; i < copyLen; i++)
                {
                    status.ConflictName[i] = fakeConflictPath[i];
                }
                status.ConflictName[copyLen] = 0;
            }

            using var lockedLogStream = new FileStream(liveLogPath, FileMode.Create, FileAccess.Write, FileShare.ReadWrite);
            byte[] logBytes = Encoding.UTF8.GetBytes("2026-12-13 INFO daemon ready\n");
            lockedLogStream.Write(logBytes, 0, logBytes.Length);
            lockedLogStream.Flush();

            string zipDefault = Path.Combine(tempRoot, "out_default.zip");
            StringsService.CultureOverride = "en-US";
            DiagnosticsExportResult defRes;
            using (var deniedLogStream = new FileStream(deniedLogPath, FileMode.Open, FileAccess.ReadWrite, FileShare.None))
            {
                defRes = DiagnosticsExportService.ExportAsync(
                    zipDefault, cfg, status, daemonOnline: true,
                    new DiagnosticsExportOptions { IncludeCrashDumps = false }, paths).GetAwaiter().GetResult();
            }

            Check(defRes.Success, $"Default export failed: {defRes.Message}");
            Check(defRes.Warnings.Count == 1 && defRes.Warnings[0].StartsWith("logs/redacted_", StringComparison.Ordinal),
                "Skipped locked log must be reported");
            Check(!defRes.IncludedCrashDumps, "Default export must not mark IncludedCrashDumps=true");
            Check(File.Exists(zipDefault), "Default ZIP was not created");

            using (var zip = ZipFile.OpenRead(zipDefault))
            {
                var names = zip.Entries.Select(e => e.FullName).ToHashSet(StringComparer.OrdinalIgnoreCase);
                Check(names.Contains("diagnostics_summary.json"), "Missing diagnostics_summary.json");
                Check(names.Contains("config.json"), "Missing config.json");
                Check(names.Contains("logs/roundlyd.log"), "Missing open-locked logs/roundlyd.log");
                Check(names.Any(n => n.StartsWith("logs/redacted_", StringComparison.Ordinal) && n.EndsWith(".log.1", StringComparison.Ordinal)),
                    "Private log filename was not replaced with a stable redacted name");
                Check(!names.Any(n => n.Contains("SecretDevUser", StringComparison.OrdinalIgnoreCase)),
                    "Private username leaked in ZIP entry name");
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
                Check(doc.RootElement.GetProperty("skippedEntries").GetArrayLength() == 1, "Skipped entries missing from summary");
                foreach (var entry in zip.Entries)
                {
                    if (entry.FullName.EndsWith(".dmp", StringComparison.OrdinalIgnoreCase)) continue;
                    using var entryReader = new StreamReader(entry.Open(), Encoding.UTF8);
                    string entryText = entryReader.ReadToEnd();
                    Check(!entryText.Contains("SecretDevUser", StringComparison.OrdinalIgnoreCase),
                        $"Private username leaked in {entry.FullName}");
                    Check(!entryText.Contains(@"C:\Users\", StringComparison.OrdinalIgnoreCase),
                        $"Private profile path leaked in {entry.FullName}");
                    if (entry.FullName.EndsWith(".json", StringComparison.OrdinalIgnoreCase))
                    {
                        using var parsed = JsonDocument.Parse(entryText);
                        Check(parsed.RootElement.ValueKind == JsonValueKind.Object, $"Invalid JSON after sanitizing {entry.FullName}");
                    }
                }
            }

            // P17: excluding dumps from export must not delete local crash files.
            Check(File.Exists(Path.Combine(dumpsDir, "crash_sample.dmp")), "Export changed local dump storage");

            string zipOptIn = Path.Combine(tempRoot, "out_optin.zip");
            DiagnosticsExportResult optRes = DiagnosticsExportService.ExportAsync(
                zipOptIn, cfg, status, daemonOnline: true,
                new DiagnosticsExportOptions { IncludeCrashDumps = true }, paths).GetAwaiter().GetResult();

            Check(optRes.Success, $"Opt-in export failed: {optRes.Message}");
            Check(optRes.IncludedCrashDumps, "Opt-in export should mark IncludedCrashDumps=true");

            using (var zip = ZipFile.OpenRead(zipOptIn))
            {
                var names = zip.Entries.Select(e => e.FullName).ToHashSet(StringComparer.OrdinalIgnoreCase);
                Check(names.Any(n => n.StartsWith("dumps/redacted_", StringComparison.Ordinal) && n.EndsWith(".dmp", StringComparison.Ordinal)),
                    "Opt-in export MUST include the crash dump under a redacted name");
                using var reader = new StreamReader(zip.GetEntry("diagnostics_summary.json")!.Open(), Encoding.UTF8);
                using JsonDocument doc = JsonDocument.Parse(reader.ReadToEnd());
                Check(doc.RootElement.GetProperty("includeCrashDumps").GetBoolean(), "Summary JSON includeCrashDumps should be true");
            }

            byte[] previousArchive = File.ReadAllBytes(zipOptIn);
            using var cancellation = new CancellationTokenSource();
            cancellation.Cancel();
            DiagnosticsExportResult cancelled = DiagnosticsExportService.ExportAsync(
                zipOptIn, cfg, status, daemonOnline: true,
                new DiagnosticsExportOptions { IncludeCrashDumps = true }, paths, cancellation.Token).GetAwaiter().GetResult();
            Check(!cancelled.Success, "Cancelled export must fail");
            Check(File.ReadAllBytes(zipOptIn).SequenceEqual(previousArchive), "Cancelled export replaced the previous archive");
            Check(!Directory.GetFiles(tempRoot, "*.tmp").Any(), "Cancelled export left a temporary archive");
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

    private static void TestFix7PackagingContracts(string repoRoot)
    {
        Console.WriteLine("[TEST] FIX-7 packaging, release, and privacy contracts...");
        string msix = File.ReadAllText(Path.Combine(repoRoot, "packaging", "build_msix.ps1"));
        string portable = File.ReadAllText(Path.Combine(repoRoot, "packaging", "build_portable_zip.ps1"));
        string manifest = File.ReadAllText(Path.Combine(repoRoot, "packaging", "AppxManifest.xml"));
        string project = File.ReadAllText(Path.Combine(repoRoot, "src", "settings", "Roundly.Settings.csproj"));
        string ci = File.ReadAllText(Path.Combine(repoRoot, ".github", "workflows", "ci.yml"));
        string privacy = File.ReadAllText(Path.Combine(repoRoot, "PRIVACY.md"));

        foreach (string script in new[] { msix, portable })
        {
            foreach (string doc in new[] { "LICENSE", "PRIVACY.md", "README.md" })
            {
                Check(script.Contains($"Name = '{doc}'", StringComparison.Ordinal), $"Packaging contract missing {doc}");
                Check(script.Contains($"@{{ Name = '{doc}'", StringComparison.Ordinal), $"Packaging verification missing {doc}");
            }
            Check(script.Contains("Roundly.Settings.dll", StringComparison.Ordinal) &&
                script.Contains("Get-FileHash", StringComparison.Ordinal) &&
                script.Contains("$uiBuildMatches", StringComparison.Ordinal),
                "Packaging must bind XBF/PRI supplementation to the Settings assembly hash");
        }

        Check(manifest.Contains("MinVersion=\"2.7.2.0\"", StringComparison.Ordinal), "Manifest runtime minimum is stale");
        Check(project.Contains("Microsoft.WindowsAppSDK\" Version=\"2.7.2\"", StringComparison.Ordinal), "SDK package version changed");
        Check(msix.Contains("$WinAppRuntimeMinVersion = '2.7.2.0'", StringComparison.Ordinal), "MSIX default runtime minimum is stale");
        Check(!msix.Contains("2.7.0.0", StringComparison.Ordinal) && !manifest.Contains("2.7.0.0", StringComparison.Ordinal),
            "Release packaging still contains the 2.7.0.0 runtime minimum");

        int signatureCheck = ci.IndexOf("Verify MSIX signatures before publication", StringComparison.Ordinal);
        int releaseCreate = ci.IndexOf("Create GitHub Release", StringComparison.Ordinal);
        Check(signatureCheck >= 0 && releaseCreate > signatureCheck, "Release must verify signatures before publication");
        Check(ci.Contains("Get-AuthenticodeSignature", StringComparison.Ordinal), "Release signature verification is missing");
        Check(ci.Contains("NotSigned", StringComparison.Ordinal) &&
            ci.Contains("Refusing to publish corrupt or invalidly signed MSIX", StringComparison.Ordinal),
            "Release must warn on unsigned MSIX and reject corrupt or invalidly signed MSIX");
        Check(ci.Contains("does not match VERSION", StringComparison.Ordinal), "Release tag/VERSION validation is missing");
        Check(ci.Contains("Roundly_${version}_${{ matrix.arch }}_portable.zip", StringComparison.Ordinal),
            "Release archive name must be checked against VERSION");
        Check(privacy.Contains("automatically register crash handlers", StringComparison.Ordinal) &&
            privacy.Contains("separate from diagnostics export", StringComparison.Ordinal),
            "Privacy policy must distinguish local dumps from manual export");
    }

    private static void TestConfigSerializationRoundTrip()
    {
        Console.WriteLine("[TEST] RoundlyConfigDto source-generated JSON round-trip (Schema v4)...");
        RoundlyConfigSnapshot original = PresetCatalog.MakeMaterialConfig(
            MaterialId.MicaAlt, LayoutMode.ChromebookPill, 0u, CompactDockPref.ExplicitOn, adaptive: true);
        original.Revision = 99;
        RoundlyConfigDto dto = RoundlyConfigDto.FromNative(in original);
        string json = JsonSerializer.Serialize(dto, TestJsonContext.Default.RoundlyConfigDto);
        RoundlyConfigDto? decoded = JsonSerializer.Deserialize(json, TestJsonContext.Default.RoundlyConfigDto);
        Check(decoded is not null, "JSON deserialization returned null");
        if (decoded is not null)
        {
            RoundlyConfigSnapshot roundTripped = decoded.ToNative();
            Check(roundTripped.Revision == 99, "Revision mismatch after JSON round-trip");
            Check(roundTripped.ActivePresetIndex == 0x04040009u, $"ActivePresetIndex expected 0x04040009 (compact bits 0), got 0x{roundTripped.ActivePresetIndex:X8}");
            Check(roundTripped.BaseMaterial.Material == (uint)MaterialKind.MicaAltEmulated, "Material mismatch");
            Check(roundTripped.BaseLayout.Mode == (uint)LayoutMode.ChromebookPill, "Layout mode mismatch");
            Check(roundTripped.GetState(DynamicStateId.MaximizedWindow).Enabled == 0, "MaximizedWindow default should be disabled");
        }
    }

    private static unsafe void TestRenderPreviewBridgeSafeExports(string repoRoot)
    {
        Console.WriteLine("[TEST] RenderPreviewBridge safe unbound behavior & native exports...");

        using (var bridge = new RenderPreviewBridge())
        {
            Check(!bridge.IsBound, "Fresh RenderPreviewBridge must be unbound");
            Check(!bridge.SetEdge(3u), "Unbound SetEdge must return false");
            Check(!bridge.SetMonitor(0u), "Unbound SetMonitor must return false");
            Check(!bridge.SetDpi(96u), "Unbound SetDpi must return false");
            Check(!bridge.UpdatePointer(PreviewPointerPhase.Move, 12f, 34f), "Unbound UpdatePointer must return false");
            Check(!bridge.TickMotion(out bool unboundNeedsFrame) && !unboundNeedsFrame, "Unbound TickMotion must return false");
            var dummyAp = new RoundlyMonitorAppearancePayload { Version = 1u, SizeBytes = 244u };
            Check(!bridge.SetAppearance(in dummyAp), "Unbound SetAppearance must return false");
            Check(!bridge.ReloadBackdrop(out bool ready) && !ready, "Unbound ReloadBackdrop must return false");
            Check(!bridge.RenderFrame(out _), "Unbound RenderFrame must return false");
            bridge.Dispose();
            bridge.Dispose();
        }

        string archFolder = RuntimeInformation.ProcessArchitecture == Architecture.Arm64 ? "arm64-release" : "x64-release";
        string expectedNativeDll = Path.Combine(repoRoot, "build", archFolder, "bin", "roundly_render_core.dll");
        if (File.Exists(expectedNativeDll) || File.Exists(Path.Combine(AppContext.BaseDirectory, "roundly_render_core.dll")))
        {
            Check(RenderPreviewBridge.EnsureNativeLibraryLoaded(out string diag), $"EnsureNativeLibraryLoaded failed: {diag}");
            string dllToInspect = File.Exists(expectedNativeDll) ? expectedNativeDll : Path.Combine(AppContext.BaseDirectory, "roundly_render_core.dll");
            if (NativeLibrary.TryLoad(dllToInspect, out nint mod) && mod != nint.Zero)
            {
                try
                {
                    Check(NativeLibrary.TryGetExport(mod, "RoundlyPreview_Create", out nint createPtr) && createPtr != nint.Zero,
                        "roundly_render_core.dll missing RoundlyPreview_Create export");
                    Check(NativeLibrary.TryGetExport(mod, "RoundlyPreview_SetEdge", out nint setEdgePtr) && setEdgePtr != nint.Zero,
                        "roundly_render_core.dll missing RoundlyPreview_SetEdge export");
                    Check(NativeLibrary.TryGetExport(mod, "RoundlyPreview_SetScale", out nint setScalePtr) && setScalePtr != nint.Zero,
                        "roundly_render_core.dll missing RoundlyPreview_SetScale export");
                    Check(NativeLibrary.TryGetExport(mod, "RoundlyPreview_UpdateConfig", out nint updPtr) && updPtr != nint.Zero,
                        "roundly_render_core.dll missing RoundlyPreview_UpdateConfig export");
                    Check(NativeLibrary.TryGetExport(mod, "RoundlyPreview_RenderFrame", out nint rndPtr) && rndPtr != nint.Zero,
                        "roundly_render_core.dll missing RoundlyPreview_RenderFrame export");
                    Check(NativeLibrary.TryGetExport(mod, "RoundlyPreview_UpdateCursor", out nint cursorPtr) && cursorPtr != nint.Zero,
                        "roundly_render_core.dll missing RoundlyPreview_UpdateCursor export");
                    Check(NativeLibrary.TryGetExport(mod, "RoundlyPreview_UpdatePointer", out nint pointerPtr) && pointerPtr != nint.Zero,
                        "roundly_render_core.dll missing RoundlyPreview_UpdatePointer export");
                    Check(NativeLibrary.TryGetExport(mod, "RoundlyPreview_TickMotion", out nint tickPtr) && tickPtr != nint.Zero,
                        "roundly_render_core.dll missing RoundlyPreview_TickMotion export");
                    Check(NativeLibrary.TryGetExport(mod, "RoundlyPreview_Destroy", out nint destroyPtr) && destroyPtr != nint.Zero,
                        "roundly_render_core.dll missing RoundlyPreview_Destroy export");

                    var fnCreate = (delegate* unmanaged[Stdcall]<uint, uint, nint>)createPtr;
                    var fnSetScale = (delegate* unmanaged[Stdcall]<nint, float, float, int>)setScalePtr;
                    var fnSetEdge = (delegate* unmanaged[Stdcall]<nint, uint, int>)setEdgePtr;
                    var fnUpdateCfg = (delegate* unmanaged[Stdcall]<nint, RoundlyConfigSnapshot*, int>)updPtr;
                    var fnUpdatePointer = (delegate* unmanaged[Stdcall]<nint, uint, float, float, int>)pointerPtr;
                    var fnTickMotion = (delegate* unmanaged[Stdcall]<nint, uint*, int>)tickPtr;
                    var fnRenderFrame = (delegate* unmanaged[Stdcall]<nint, float*, int>)rndPtr;
                    var fnDestroy = (delegate* unmanaged[Stdcall]<nint, void>)destroyPtr;

                    nint fallbackHandle = fnCreate(320u, 88u);
                    Check(fallbackHandle != nint.Zero, "Fallback-compatible preview create failed");
                    if (fallbackHandle != nint.Zero)
                    {
                        using var fallbackBridge = new RenderPreviewBridge();
                        FieldInfo fnUpdatePointerField = typeof(RenderPreviewBridge).GetField(
                            "_fnUpdatePointer", BindingFlags.NonPublic | BindingFlags.Static)!;
                        FieldInfo fnTickMotionField = typeof(RenderPreviewBridge).GetField(
                            "_fnTickMotion", BindingFlags.NonPublic | BindingFlags.Static)!;
                        FieldInfo handleField = typeof(RenderPreviewBridge).GetField(
                            "_previewHandle", BindingFlags.NonPublic | BindingFlags.Instance)!;
                        FieldInfo boundField = typeof(RenderPreviewBridge).GetField(
                            "_isBound", BindingFlags.NonPublic | BindingFlags.Instance)!;
                        nint savedUpdatePointer = (nint)fnUpdatePointerField.GetValue(null)!;
                        nint savedTickMotion = (nint)fnTickMotionField.GetValue(null)!;
                        try
                        {
                            fnUpdatePointerField.SetValue(null, nint.Zero);
                            fnTickMotionField.SetValue(null, nint.Zero);
                            handleField.SetValue(fallbackBridge, fallbackHandle);
                            boundField.SetValue(fallbackBridge, true);
                            Check(fallbackBridge.UpdatePointer(PreviewPointerPhase.Down, 24f, 40f),
                                "Old DLL fallback must preserve UpdateCursor without EntryPointNotFoundException");
                            Check(!fallbackBridge.TickMotion(out _), "Old DLL fallback must not report native motion support");
                        }
                        finally
                        {
                            handleField.SetValue(fallbackBridge, nint.Zero);
                            boundField.SetValue(fallbackBridge, false);
                            fnUpdatePointerField.SetValue(null, savedUpdatePointer);
                            fnTickMotionField.SetValue(null, savedTickMotion);
                            fnDestroy(fallbackHandle);
                        }
                    }

                    RoundlyConfigSnapshot prevCfg = PresetCatalog.MakeDefaultConfig();
                    nint h = fnCreate(320u, 88u);
                    Check(h != nint.Zero, "RoundlyPreview_Create returned null");
                    if (h != nint.Zero)
                    {
                        Check(fnSetScale(h, 0.8f, 0.8f) >= 0, "SetScale failed");
                        Check(fnSetEdge(h, 3u) >= 0, "SetEdge failed");
                        Check(fnSetEdge(h, 4u) < 0, "SetEdge(4) should reject invalid edge");
                        Check(fnUpdateCfg(h, &prevCfg) >= 0, "UpdateConfig failed");
                        Check(fnUpdatePointer(nint.Zero, 1u, 1f, 2f) < 0, "UpdatePointer(null) must fail");
                        Check(fnTickMotion(nint.Zero, null) < 0, "TickMotion(null handle) must fail");
                        Check(fnTickMotion(h, null) < 0, "TickMotion(null output) must fail");
                        Check(fnUpdatePointer(h, 99u, 1f, 2f) < 0, "UpdatePointer must reject invalid phase");
                        Check(fnUpdatePointer(h, 1u, 24f, 40f) >= 0, "UpdatePointer(Move) failed");
                        uint needsFrame = 0u;
                        Check(fnTickMotion(h, &needsFrame) >= 0, "TickMotion failed");
                        Check(fnUpdatePointer(h, 2u, 24f, 40f) >= 0, "UpdatePointer(Down) failed");
                        Check(fnUpdatePointer(h, 3u, 24f, 40f) >= 0, "UpdatePointer(Up) failed");
                        Check(fnUpdatePointer(h, 5u, 24f, 40f) >= 0, "UpdatePointer(Cancel) failed");

                        if (NativeLibrary.TryGetExport(mod, "RoundlyPreview_SetMonitor", out nint pMon) &&
                            NativeLibrary.TryGetExport(mod, "RoundlyPreview_SetDpi", out nint pDpi) &&
                            NativeLibrary.TryGetExport(mod, "RoundlyPreview_SetAppearance", out nint pApp) &&
                            NativeLibrary.TryGetExport(mod, "RoundlyPreview_ReloadBackdrop", out nint pRel))
                        {
                            var fnSetMon = (delegate* unmanaged[Stdcall]<nint, uint, int>)pMon;
                            var fnSetDpi = (delegate* unmanaged[Stdcall]<nint, uint, int>)pDpi;
                            var fnSetApp = (delegate* unmanaged[Stdcall]<nint, RoundlyMonitorAppearancePayload*, int>)pApp;
                            var fnReload = (delegate* unmanaged[Stdcall]<nint, int>)pRel;
                            var ap = AppearanceResolver.BuildLocalAppearancePayload(in prevCfg, null, false, true, (uint)RenderTier.T2_BakedExact);
                            Check(fnSetMon(h, 0u) >= 0, "RoundlyPreview_SetMonitor failed");
                            Check(fnSetDpi(h, 96u) >= 0, "RoundlyPreview_SetDpi failed");
                            Check(fnSetApp(h, &ap) >= 0, "RoundlyPreview_SetAppearance failed");
                            Check(fnReload(h) >= 0, "RoundlyPreview_ReloadBackdrop failed");
                        }

                        float gpuMs = 0f;
                        Check(fnRenderFrame(h, &gpuMs) >= 0, "RenderFrame failed");
                        fnDestroy(h);
                    }
                }
                finally
                {
                    NativeLibrary.Free(mod);
                }
            }
        }
    }

    private static void TestUiHelpersPriorityAndBrandAssets(string repoRoot)
    {
        Console.WriteLine("[TEST] UI helpers (LightDirectionPadMath, CornerRadiusSentinel, priority order, brand icon)...");

        var (uTopLeft, vTopLeft) = LightDirectionPadMath.ToNormalized(-1.0f, -1.0f);
        Check(Math.Abs(uTopLeft) < 1e-6 && Math.Abs(vTopLeft) < 1e-6, "(-1,-1) must map to (0,0)");
        var (dxTopLeft, dyTopLeft) = LightDirectionPadMath.FromNormalized(uTopLeft, vTopLeft, snapToStep: false);
        Check(Math.Abs(dxTopLeft - (-1.0f)) < 1e-4f && Math.Abs(dyTopLeft - (-1.0f)) < 1e-4f, "Corner (-1,-1) round-trip mismatch");

        var (uBotRight, vBotRight) = LightDirectionPadMath.ToNormalized(1.0f, 1.0f);
        Check(Math.Abs(uBotRight - 1.0) < 1e-6 && Math.Abs(vBotRight - 1.0) < 1e-6, "(1,1) must map to (1,1)");
        Check(Math.Abs(LightDirectionPadMath.QuantizeStep(0.53f) - 0.55f) < 1e-4f, "Light step quantization mismatch");
        Check(LightDirectionPadMath.ClampCoord(float.NaN) == 0.0f && LightDirectionPadMath.ClampCoord(5.0f) == 1.0f, "Light clamp failed");

        Check(CornerRadiusSentinel.IsAutoFullRadius(999.0f), "999.0f must be treated as Auto sentinel");
        Check(!CornerRadiusSentinel.IsAutoFullRadius(24.0f), "24.0f must not be Auto sentinel");
        Check(Math.Abs(CornerRadiusSentinel.ToSliderValue(999.0f, 28.0f) - 28.0f) < 1e-4f, "Sentinel slider projection mismatch");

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
        Check(DynamicStatePriorityOrder.OrderedStates.SequenceEqual(expectedOrder), "DynamicStatePriorityOrder mismatch");

        string icoPath = Path.Combine(repoRoot, "assets", "roundly.ico");
        Check(File.Exists(icoPath), $"Missing application icon asset: {icoPath}");
        string csprojText = File.ReadAllText(Path.Combine(repoRoot, "src", "settings", "Roundly.Settings.csproj"), Encoding.UTF8);
        Check(csprojText.Contains("<ApplicationIcon>..\\..\\assets\\roundly.ico</ApplicationIcon>", StringComparison.Ordinal),
            "Roundly.Settings.csproj missing ApplicationIcon");
        string? resolvedIcon = RoundlyBrandAssets.TryResolveIconPath();
        Check(!string.IsNullOrEmpty(resolvedIcon) && File.Exists(resolvedIcon), "RoundlyBrandAssets.TryResolveIconPath() failed");
    }

    private static void TestFix1StateRuleInheritance()
    {
        Console.WriteLine("[TEST] FIX-1 K02/K08 state rule per-parameter inheritance...");

        RoundlyConfigSnapshot cfg = PresetCatalog.MakeDefaultConfig();
        StateRuleOverride max = cfg.GetState(DynamicStateId.MaximizedWindow);
        max.Enabled = 1u;
        max.Material.PreferredTier = (uint)RenderTier.T1_CompositionLive;
        max.Layout.FittsEdgeExtend = 0u;
        cfg.SetState(DynamicStateId.MaximizedWindow, in max);

        StateRuleOverride bat = cfg.GetState(DynamicStateId.BatterySaver);
        bat.Layout.CustomThicknessPx = 61.0f;
        bat.Layout.ClickThroughBetweenIcons = 1u;
        cfg.SetState(DynamicStateId.BatterySaver, in bat);

        RoundlyConfigSnapshot afterMat = AppStateService.ApplyMaterialSelection(in cfg, MaterialId.Mica);
        StateRuleOverride maxAfterMat = afterMat.GetState(DynamicStateId.MaximizedWindow);
        StateRuleOverride batAfterMat = afterMat.GetState(DynamicStateId.BatterySaver);
        Check(maxAfterMat.Material.Material == (uint)MaterialKind.MicaEmulated,
            "Max rule inherited material should follow base material change");
        Check(maxAfterMat.Material.PreferredTier == (uint)RenderTier.T1_CompositionLive,
            "Max rule custom tier must survive material change");
        Check(maxAfterMat.Layout.FittsEdgeExtend == 0u, "Max rule custom Fitts must survive material change");
        Check(maxAfterMat.Enabled == 1u, "Max rule enabled flag must survive material change");
        Check(batAfterMat.Layout.CustomThicknessPx == 61.0f, "Battery custom thickness must survive material change");
        Check(batAfterMat.Material.Material == (uint)MaterialKind.Clear, "Battery material remains Clear T0");

        RoundlyConfigSnapshot afterLay = AppStateService.ApplyLayoutSelection(in afterMat, LayoutMode.Docked);
        StateRuleOverride maxAfterLay = afterLay.GetState(DynamicStateId.MaximizedWindow);
        StateRuleOverride batAfterLay = afterLay.GetState(DynamicStateId.BatterySaver);
        Check(afterLay.BaseLayout.Mode == (uint)LayoutMode.Docked, "Base layout mode must change to Docked");
        Check(batAfterLay.Layout.Mode == (uint)LayoutMode.Docked, "Battery inherited layout mode must follow base");
        Check(batAfterLay.Layout.CustomThicknessPx == 61.0f, "Battery custom thickness must survive layout change");
        Check(batAfterLay.Layout.ClickThroughBetweenIcons == 1u, "Battery custom click-through must survive layout change");
        Check(maxAfterLay.Layout.FittsEdgeExtend == 0u, "Max custom Fitts must survive layout change");
        Check(maxAfterLay.Layout.Mode == (uint)LayoutMode.Docked, "Max rule stays Docked");
    }

    private static void TestFix1PartialStatesAndValidation()
    {
        Console.WriteLine("[TEST] FIX-1 K05/K06 partial states defaults, validator, and newer cache selection...");

        RoundlyConfigSnapshot def = PresetCatalog.MakeDefaultConfig();
        def.Revision = 7;
        StateRuleOverride[] defaults = PresetCatalog.MakeDefaultStates(in def.BaseMaterial, in def.BaseLayout);

        foreach (int count in new[] { 0, 1, 6, 7 })
        {
            RoundlyConfigDto dto = RoundlyConfigDto.FromNative(in def);
            dto.States = dto.States.Take(count).ToList();
            string json = JsonSerializer.Serialize(dto, TestJsonContext.Default.RoundlyConfigDto);
            RoundlyConfigDto? decoded = JsonSerializer.Deserialize(json, TestJsonContext.Default.RoundlyConfigDto);
            Check(decoded != null, $"Partial states {count}: JSON did not deserialize");
            RoundlyConfigSnapshot cfg = decoded!.ToNative();
            for (int i = 0; i < RoundlyProtocol.DynamicStateCount; i++)
            {
                StateRuleOverride st = cfg.GetState((DynamicStateId)i);
                Check(st.Enabled == defaults[i].Enabled, $"Partial states {count}: state {i} enabled default mismatch");
                Check(AppStateService.AreStateRulesEqual(in st, in defaults[i]),
                    $"Partial states {count}: state {i} must match canonical defaults");
            }
        }

        string tempRoot = Path.Combine(Path.GetTempPath(), $"roundly_fix1_validate_{Environment.ProcessId}");
        if (Directory.Exists(tempRoot)) Directory.Delete(tempRoot, recursive: true);
        Directory.CreateDirectory(tempRoot);
        try
        {
            string mainPath = Path.Combine(tempRoot, "config.json");
            string cachePath = Path.Combine(tempRoot, "settings_ui_cache.json");

            RoundlyConfigSnapshot mainOld = PresetCatalog.MakeDefaultConfig();
            mainOld.Revision = 10;
            RoundlyConfigSnapshot cacheNew = PresetCatalog.MakeDefaultConfig();
            cacheNew.Revision = 11;
            cacheNew.Enabled = 0u;
            RoundlyConfigSnapshot copyMain = mainOld;
            RoundlyConfigSnapshot copyCache = cacheNew;
            LocalConfigCache.TrySave(in copyMain, cachePath: Path.Combine(tempRoot, "main_only.json"), mainConfigPath: null);
            File.WriteAllText(mainPath, File.ReadAllText(Path.Combine(tempRoot, "main_only.json")));
            LocalConfigCache.TrySave(in copyCache, cachePath, mainConfigPath: null);

            RoundlyConfigSnapshot? loaded = LocalConfigCache.TryLoad(mainPath, cachePath);
            Check(loaded.HasValue && loaded.Value.Revision == 11 && loaded.Value.Enabled == 0u,
                "K03: TryLoad must choose newer settings_ui_cache.json over older main config");

            string before = File.ReadAllText(cachePath);
            RoundlyConfigSnapshot bad = cacheNew;
            bad.BaseMaterial.Blur = float.NaN;
            RoundlyConfigSnapshot badCopy = bad;
            LocalConfigCache.TrySave(in badCopy, cachePath, mainPath);
            Check(File.ReadAllText(cachePath) == before, "K06: invalid NaN config must not overwrite cache");

            bad = cacheNew;
            bad.BaseLayout.Mode = 99u;
            badCopy = bad;
            LocalConfigCache.TrySave(in badCopy, cachePath, mainPath);
            Check(File.ReadAllText(cachePath) == before, "K06: unknown enum must not overwrite cache");
        }
        finally
        {
            if (Directory.Exists(tempRoot)) Directory.Delete(tempRoot, recursive: true);
        }
    }

    private static AppStateTransport MakeFix1Transport(
        Func<RoundlyConfigSnapshot> getConfig,
        Func<RoundlyConfigSnapshot, CancellationToken, Task<IpcResult>> setConfig,
        Func<CancellationToken, Task<IpcResult>>? ping = null)
    {
        return new AppStateTransport
        {
            GetConfig = _ => Task.FromResult(new IpcResult<RoundlyConfigSnapshot>(true, false, getConfig(), "ok")),
            SetConfig = setConfig,
            GetStatus = _ => Task.FromResult(new IpcResult<RoundlyStatusSnapshot>(true, false, new RoundlyStatusSnapshot
            {
                ProtocolVersion = RoundlyProtocol.ProtocolVersion,
                AppliedRevision = getConfig().Revision
            }, "ok")),
            GetMonitorAppearance = (_, _) => Task.FromResult(new IpcResult<RoundlyMonitorAppearancePayload>(false, false, default, "none")),
            ResetTaskbar = _ => Task.FromResult(new IpcResult(true, false, "ok")),
            ExitSafeMode = _ => Task.FromResult(new IpcResult(true, false, "ok")),
            Ping = ping ?? new Func<CancellationToken, Task<IpcResult>>(_ => Task.FromResult(new IpcResult(true, false, "ok"))),
            IsConnected = () => true
        };
    }

    private static AppStateStorage MakeFix1Storage(string mainPath, string cachePath)
    {
        return new AppStateStorage
        {
            Load = () => LocalConfigCache.TryLoad(mainPath, cachePath),
            Save = (cfg, syncMain) =>
            {
                RoundlyConfigSnapshot copy = cfg;
                LocalConfigCache.TrySave(in copy, cachePath, syncMain ? mainPath : null);
            }
        };
    }

    private static bool WaitFor(Func<bool> predicate, int timeoutMs = 2500)
    {
        var sw = System.Diagnostics.Stopwatch.StartNew();
        while (sw.ElapsedMilliseconds < timeoutMs)
        {
            if (predicate()) return true;
            Thread.Sleep(10);
        }
        return predicate();
    }

    private static void TestFix1AppStatePersistence()
    {
        Console.WriteLine("[TEST] FIX-1 K03/K04/K10 persistence, flush and confirmation state...");
        TestFix1AppStatePersistenceCoreAsync().GetAwaiter().GetResult();
    }

    private static async Task TestFix1AppStatePersistenceCoreAsync()
    {
        string tempRoot = Path.Combine(Path.GetTempPath(), $"roundly_fix1_state_{Environment.ProcessId}");
        if (Directory.Exists(tempRoot)) Directory.Delete(tempRoot, recursive: true);
        Directory.CreateDirectory(tempRoot);
        try
        {
            string mainPath = Path.Combine(tempRoot, "config.json");
            string cachePath = Path.Combine(tempRoot, "settings_ui_cache.json");

            RoundlyConfigSnapshot daemonCfg = PresetCatalog.MakeDefaultConfig();
            daemonCfg.Revision = 10;
            RoundlyConfigSnapshot daemonCopy = daemonCfg;
            LocalConfigCache.TrySave(in daemonCopy, cachePath: mainPath, mainConfigPath: null);
            LocalConfigCache.TrySave(in daemonCopy, cachePath, mainConfigPath: null);

            // K03: failed online SetConfig leaves edit in cache, restart loads newer cache and retries push.
            var failTransport = MakeFix1Transport(
                () => daemonCfg,
                (cfg, _) => Task.FromResult(new IpcResult(false, false, "save failed")));
            var storage = MakeFix1Storage(mainPath, cachePath);
            using (var svc = new AppStateService(failTransport, storage))
            {
                await svc.RefreshFromDaemonAsync();
                svc.UpdateConfig(c => { c.Enabled = 0u; return c; }, debouncePush: false);
                await svc.FlushPendingSaveAsync();
                Check(svc.HasUnconfirmedChanges, "K03: failed online push must remain unconfirmed");
                Check(!string.IsNullOrEmpty(svc.LastActionFeedback), "K10: failure must expose feedback");
            }

            RoundlyConfigSnapshot? restartedPushed = null;
            var okTransport = MakeFix1Transport(
                () => daemonCfg,
                (cfg, _) =>
                {
                    restartedPushed = cfg;
                    return Task.FromResult(new IpcResult(true, false, "ok"));
                });
            using (var svc2 = new AppStateService(okTransport, storage))
            {
                Check(svc2.GetConfig().Revision == 11u && svc2.GetConfig().Enabled == 0u,
                    "K03: restart must load newer cache edit over stale main");
                await svc2.RefreshFromDaemonAsync();
                bool pushedOk = WaitFor(() => restartedPushed.HasValue && !svc2.HasUnconfirmedChanges);
                Check(pushedOk, "K03: newer local cache edit must be pushed after restart");
                Check(restartedPushed.HasValue && restartedPushed.Value.Revision == 11u && restartedPushed.Value.Enabled == 0u,
                    "K03: pushed snapshot must carry unconfirmed revision");
            }

            // K03: fresher tray change from daemon is adopted and not overwritten.
            daemonCfg.Revision = 12;
            daemonCfg.BaseLayout.Mode = (uint)LayoutMode.Docked;
            int setCalls = 0;
            var trayTransport = MakeFix1Transport(
                () => daemonCfg,
                (_, _) => { Interlocked.Increment(ref setCalls); return Task.FromResult(new IpcResult(true, false, "ok")); });
            using (var svc3 = new AppStateService(trayTransport, storage))
            {
                await svc3.RefreshFromDaemonAsync();
                Check(svc3.GetConfig().Revision == 12u, "K03: fresher daemon tray change must be adopted");
                Check(svc3.GetConfig().BaseLayout.Mode == (uint)LayoutMode.Docked, "K03: tray layout must be visible");
                await Task.Delay(80);
                Check(setCalls == 0, "K03: fresher tray change must not be overwritten by stale local push");
            }

            // K04: both immediate and debounced paths wait for delayed Ack and persist latest revision.
            RoundlyConfigSnapshot latestDaemon = PresetCatalog.MakeDefaultConfig();
            latestDaemon.Revision = 20;
            foreach (bool debounce in new[] { false, true })
            {
                int calls = 0;
                RoundlyConfigSnapshot captured = default;
                uint expectedRevision = latestDaemon.Revision + 1u;
                var delayedTransport = MakeFix1Transport(
                    () => latestDaemon,
                    async (cfg, _) =>
                    {
                        Interlocked.Increment(ref calls);
                        await Task.Delay(150).ConfigureAwait(false);
                        captured = cfg;
                        latestDaemon = cfg;
                        return new IpcResult(true, false, "ok");
                    });
                using var svc4 = new AppStateService(delayedTransport, storage);
                await svc4.RefreshFromDaemonAsync();
                svc4.UpdateConfig(c => { c.Enabled = 0u; return c; }, debouncePush: debounce);
                await svc4.FlushPendingSaveAsync();
                Check(calls >= 1, $"K04: flush must push (debounce={debounce})");
                Check(captured.Revision == expectedRevision, $"K04: latest revision must reach daemon (debounce={debounce})");
                Check(!svc4.HasUnconfirmedChanges, $"K04: flush must confirm latest revision (debounce={debounce})");
            }

            // K10: material/shape async result failure is visible through confirmation state.
            var failMatTransport = MakeFix1Transport(
                () => latestDaemon,
                (_, _) => Task.FromResult(new IpcResult(false, false, "daemon rejected")));
            using var svc5 = new AppStateService(failMatTransport, storage);
            await svc5.RefreshFromDaemonAsync();
            IpcResult matRes = await svc5.ApplyMaterialSelectionAsync(MaterialId.Mica);
            Check(!matRes.Success, "K10: failing material apply returns failure");
            Check(svc5.HasUnconfirmedChanges && !svc5.IsConfigConfirmed, "K10: confirmation state must expose unconfirmed edit");
            Check(!string.IsNullOrEmpty(svc5.LastActionFeedback), "K10: feedback text must be set on rejection");

            // U10: canonical scenario template for Reset is independent from disabling and base customizations.
            RoundlyConfigSnapshot customBase = PresetCatalog.MakeDefaultConfig();
            customBase.BaseLayout = PresetCatalog.MakeDefaultLayout(LayoutMode.IndividualElements);
            customBase.BaseLayout.CustomThicknessPx = 60.0f;
            customBase.BaseLayout.FittsEdgeExtend = 0u;
            customBase.BaseLayout.ClickThroughBetweenIcons = 1u;
            customBase.BaseMaterial = PresetCatalog.MakeMaterial(MaterialId.Mica);
            StateRuleOverride resetMax = AppStateService.MakeDefaultScenarioRule(DynamicStateId.MaximizedWindow, in customBase);
            resetMax.Enabled = 0u;
            Check(resetMax.Layout.Mode == (uint)LayoutMode.Docked, "U10: Max reset template keeps Docked scenario");
            Check(resetMax.Layout.CustomThicknessPx == 60.0f && resetMax.Layout.FittsEdgeExtend == 0u &&
                  resetMax.Layout.ClickThroughBetweenIcons == 1u, "U10: Max reset template inherits base flags/size");
            Check(resetMax.Material.Material == (uint)MaterialKind.MicaEmulated, "U10: Max reset template uses base material");
            StateRuleOverride resetBat = AppStateService.MakeDefaultScenarioRule(DynamicStateId.BatterySaver, in customBase);
            resetBat.Enabled = 0u;
            Check(resetBat.Material.Material == (uint)MaterialKind.Clear &&
                  resetBat.Material.PreferredTier == (uint)RenderTier.T0_Static,
                "U10: Battery reset template uses Clear T0 scenario material");
            Check(resetBat.Layout.Mode == (uint)LayoutMode.IndividualElements &&
                  resetBat.Layout.CustomThicknessPx == 60.0f,
                "U10: Battery reset template uses base layout scenario");
            // Re-enable path: scenario template already non-zero, so enabling preserves it.
            resetBat.Enabled = 1u;
            Check(resetBat.Material.Material == (uint)MaterialKind.Clear &&
                  resetBat.Layout.Mode == (uint)LayoutMode.IndividualElements,
                "U10: re-enabled Battery rule must keep scenario template");
        }
        finally
        {
            if (Directory.Exists(tempRoot)) Directory.Delete(tempRoot, recursive: true);
        }
    }

    private static void TestFix2IpcValidation()
    {
        Console.WriteLine("[TEST] FIX-2 IPC response validation and C++/C# appearance parity...");

        static RoundlyMonitorAppearancePayload MakeValidAppearance()
        {
            var ap = new RoundlyMonitorAppearancePayload
            {
                Version = RoundlyProtocol.AppearancePayloadVersion,
                SizeBytes = (uint)Unsafe.SizeOf<RoundlyMonitorAppearancePayload>(),
                DaemonEpoch = 1000UL,
                Serial = 1UL,
                ConfigRevision = 1u,
                ActiveState = 0u,
                EffectiveTier = (uint)RenderTier.T1_CompositionLive,
                Flags = AppearanceFlags.Adaptive,
                FallbackReason = (uint)AppearanceFallbackReason.None,
                Phase = (uint)AppearancePhase.ApplyTap,
                Analysis = new RoundlyWallpaperAnalysisPayload
                {
                    Version = RoundlyProtocol.AppearancePayloadVersion,
                    SizeBytes = (uint)Unsafe.SizeOf<RoundlyWallpaperAnalysisPayload>(),
                    MonitorKey = 1001u,
                    Flags = WallpaperAnalysisFlags.Valid | WallpaperAnalysisFlags.HasLuma,
                    ColorSource = (uint)WallpaperColorSource.StaticWallpaper,
                    Edge = (uint)TaskbarEdge.Left,
                    Confidence = 0.8f,
                    StripLumaP10 = 0.1f,
                    StripLumaP50 = 0.2f,
                    StripLumaP90 = 0.4f
                },
                Material = new GlassMaterialParams
                {
                    Material = (uint)MaterialKind.MicaEmulated,
                    PreferredTier = (uint)RenderTier.Auto,
                    Refraction = 14.0f,
                    EdgeWidth = 14.0f,
                    Dispersion = 1.0f,
                    Blur = 4.0f,
                    Saturation = 1.25f,
                    SmoothK = 4.0f,
                    TintR = 0.9f,
                    TintG = 0.93f,
                    TintB = 0.98f,
                    TintOpacity = 0.24f,
                    RimDarkening = 0.28f,
                    SpecularIntensity = 0.85f,
                    SpecularSharpness = 32.0f,
                    Fresnel = 0.85f,
                    LightDirX = -0.6f,
                    LightDirY = -0.8f
                },
                TintR = 0.13f,
                TintG = 0.14f,
                TintB = 0.16f,
                TintOpacity = 0.80f,
                LuminosityOpacity = 1.0f,
                NoiseOpacity = 0.0f,
                StrokeR = 1.0f,
                StrokeG = 1.0f,
                StrokeB = 1.0f,
                StrokeOpacity = 0.08f,
                MinBackgroundY = 0.0f,
                MaxBackgroundY = 0.183f
            };
            return ap;
        }

        var valid = MakeValidAppearance();
        Check(AppearancePayloadValidator.IsValidMonitorAppearancePayload(in valid), "Valid appearance payload must pass");

        var lumaValid = valid;
        lumaValid.Flags |= AppearanceFlags.LumaAdapted | AppearanceFlags.LumaLightBg | AppearanceFlags.LumaDarkBg;
        Check(AppearancePayloadValidator.IsValidMonitorAppearancePayload(in lumaValid), "Luma-adapted appearance flags must pass");

        var bad = valid;
        bad.TintR = float.NaN;
        Check(!AppearancePayloadValidator.IsValidMonitorAppearancePayload(in bad), "NaN tint must fail");

        bad = valid;
        bad.Analysis.DominantL = float.NaN;
        Check(!AppearancePayloadValidator.IsValidMonitorAppearancePayload(in bad), "NaN nested analysis must fail");

        bad = valid;
        bad.Analysis.Edge = 4u;
        Check(!AppearancePayloadValidator.IsValidMonitorAppearancePayload(in bad), "Unknown analysis edge must fail");

        bad = valid;
        bad.Analysis.Flags |= 1u << 20;
        Check(!AppearancePayloadValidator.IsValidMonitorAppearancePayload(in bad), "Unknown analysis flag must fail");

        bad = valid;
        bad.Flags |= 1u << 20;
        Check(!AppearancePayloadValidator.IsValidMonitorAppearancePayload(in bad), "Unknown appearance flag must fail");

        bad = valid;
        bad.ActiveState = 7u;
        Check(!AppearancePayloadValidator.IsValidMonitorAppearancePayload(in bad), "Invalid activeState must fail");

        bad = valid;
        bad.EffectiveTier = 5u;
        Check(!AppearancePayloadValidator.IsValidMonitorAppearancePayload(in bad), "Invalid tier must fail");

        bad = valid;
        bad.FallbackReason = 14u;
        Check(!AppearancePayloadValidator.IsValidMonitorAppearancePayload(in bad), "Invalid fallback reason must fail");

        bad = valid;
        bad.Phase = 3u;
        Check(!AppearancePayloadValidator.IsValidMonitorAppearancePayload(in bad), "Invalid phase must fail");

        bad = valid;
        bad.Material.Blur = float.NaN;
        Check(!AppearancePayloadValidator.IsValidMonitorAppearancePayload(in bad), "NaN material must fail");

        bad = valid;
        bad.TintR = 1.5f;
        Check(!AppearancePayloadValidator.IsValidMonitorAppearancePayload(in bad), "Out-of-range tint must fail");

        bad = valid;
        bad.MinBackgroundY = 0.5f;
        bad.MaxBackgroundY = 0.2f;
        Check(!AppearancePayloadValidator.IsValidMonitorAppearancePayload(in bad), "minBackgroundY > maxBackgroundY must fail");

        bad = valid;
        bad.Analysis.StripLumaP10 = 0.5f;
        bad.Analysis.StripLumaP50 = 0.2f;
        Check(!AppearancePayloadValidator.IsValidMonitorAppearancePayload(in bad), "Luma ordering must fail");

        // I13: explicit response header/type/version matrix.
        var ackHdr = new RoundlyIpcHeader
        {
            Magic = RoundlyProtocol.IpcMagic,
            Version = RoundlyProtocol.ProtocolVersion,
            Type = (uint)RoundlyIpcMsgType.Ack,
            PayloadSize = 0
        };
        Check(IpcProtocolValidator.IsExpectedResponseHeader(in ackHdr, RoundlyIpcMsgType.Ack), "Ack header must pass");
        Check(!IpcProtocolValidator.IsExpectedResponseHeader(in ackHdr, RoundlyIpcMsgType.GetConfig), "Wrong expected opcode must fail");
        var wrongType = ackHdr;
        wrongType.Type = (uint)RoundlyIpcMsgType.GetConfig;
        Check(!IpcProtocolValidator.IsExpectedResponseHeader(in wrongType, RoundlyIpcMsgType.Ack), "Non-Ack response type must fail");
        var wrongVersion = ackHdr;
        wrongVersion.Version = RoundlyProtocol.ProtocolVersion + 1u;
        Check(!IpcProtocolValidator.IsExpectedResponseHeader(in wrongVersion, RoundlyIpcMsgType.Ack), "Wrong header version must fail");

        var cfg = PresetCatalog.MakeDefaultConfig();
        byte[] cfgBytes = NativeStructs.ToBytes(in cfg);
        Check(IpcProtocolValidator.TryParseConfig(cfgBytes, out var parsedCfg) && parsedCfg.ProtocolVersion == RoundlyProtocol.ProtocolVersion,
            "Valid config payload must parse");
        byte[] shortCfg = new byte[cfgBytes.Length - 4];
        Check(!IpcProtocolValidator.TryParseConfig(shortCfg, out _), "Wrong config length must fail");
        cfg.ProtocolVersion = RoundlyProtocol.ProtocolVersion + 1u;
        byte[] wrongProtoCfg = NativeStructs.ToBytes(in cfg);
        Check(!IpcProtocolValidator.TryParseConfig(wrongProtoCfg, out _), "Wrong inner config protocolVersion must fail");

        var status = new RoundlyStatusSnapshot { ProtocolVersion = RoundlyProtocol.ProtocolVersion };
        byte[] statusBytes = NativeStructs.ToBytes(in status);
        Check(IpcProtocolValidator.TryParseStatus(statusBytes, out var parsedStatus) && parsedStatus.ProtocolVersion == RoundlyProtocol.ProtocolVersion,
            "Valid status payload must parse");
        status.ProtocolVersion = RoundlyProtocol.ProtocolVersion + 1u;
        byte[] wrongStatus = NativeStructs.ToBytes(in status);
        Check(!IpcProtocolValidator.TryParseStatus(wrongStatus, out _), "Wrong inner status protocolVersion must fail");

        byte[] apBytes = NativeStructs.ToBytes(in valid);
        Check(IpcProtocolValidator.TryParseAppearance(apBytes, out _), "Valid appearance bytes must parse");
        bad = valid;
        bad.Analysis.Edge = 4u;
        byte[] badApBytes = NativeStructs.ToBytes(in bad);
        Check(!IpcProtocolValidator.TryParseAppearance(badApBytes, out _), "Invalid appearance bytes must fail");
        Check(IpcProtocolValidator.TryParseOptionalPresetConfig(ReadOnlySpan<byte>.Empty, out var none) && none is null,
            "Empty ApplyPreset payload must be accepted");
        Check(IpcProtocolValidator.TryParseOptionalPresetConfig(cfgBytes, out var optCfg) && optCfg is not null,
            "Config ApplyPreset payload must parse");
        Check(!IpcProtocolValidator.TryParseOptionalPresetConfig(shortCfg, out _), "Wrong ApplyPreset payload length must fail");
    }

    private static (double R, double G, double B, double A) ParseColorArgb(string? hex)
    {
        if (string.IsNullOrWhiteSpace(hex))
        {
            return (0, 0, 0, 0);
        }
        string clean = hex.Trim().TrimStart('#');
        if (clean.Length == 6)
        {
            clean = "FF" + clean;
        }
        if (clean.Length != 8)
        {
            return (0, 0, 0, 0);
        }
        uint value = uint.Parse(clean, NumberStyles.HexNumber, CultureInfo.InvariantCulture);
        double a = ((value >> 24) & 0xFF) / 255.0;
        double r = ((value >> 16) & 0xFF) / 255.0;
        double g = ((value >> 8) & 0xFF) / 255.0;
        double b = (value & 0xFF) / 255.0;
        return (r, g, b, a);
    }

    private static (double R, double G, double B) CompositeOver(
        (double R, double G, double B, double A) fg,
        (double R, double G, double B) bg)
        => (fg.R * fg.A + bg.R * (1.0 - fg.A),
            fg.G * fg.A + bg.G * (1.0 - fg.A),
            fg.B * fg.A + bg.B * (1.0 - fg.A));

    private static double RelativeLuminance((double R, double G, double B) c)
    {
        static double Lin(double v) => v <= 0.03928 ? v / 12.92 : Math.Pow((v + 0.055) / 1.055, 2.4);
        return 0.2126 * Lin(c.R) + 0.7152 * Lin(c.G) + 0.0722 * Lin(c.B);
    }

    private static double ContrastRatio((double R, double G, double B) a, (double R, double G, double B) b)
    {
        double la = RelativeLuminance(a);
        double lb = RelativeLuminance(b);
        return (Math.Max(la, lb) + 0.05) / (Math.Min(la, lb) + 0.05);
    }

    private static Dictionary<string, string> ReadThemeBrushColors(string appXamlPath, string themeKey)
    {
        var map = new Dictionary<string, string>(StringComparer.Ordinal);
        XDocument doc = XDocument.Load(appXamlPath);
        XNamespace x = "http://schemas.microsoft.com/winfx/2006/xaml";
        XElement? theme = doc.Descendants()
            .Where(e => e.Name.LocalName == "ResourceDictionary" && (string?)e.Attribute(x + "Key") == themeKey)
            .FirstOrDefault();
        if (theme == null)
        {
            return map;
        }
        foreach (XElement brush in theme.Elements().Where(e => e.Name.LocalName == "SolidColorBrush"))
        {
            string? key = (string?)brush.Attribute(x + "Key");
            string? color = (string?)brush.Attribute("Color");
            if (!string.IsNullOrEmpty(key) && !string.IsNullOrEmpty(color))
            {
                map[key] = color!;
            }
        }
        return map;
    }

    private static void TestFix10SettingsResponsivenessAndAccessibility(string repoRoot)
    {
        Console.WriteLine("[TEST] FIX-10 U01/U02/U03/U05/U06/U08/U12/U13/U14/U15/U16/U17...");

        string settingsDir = Path.Combine(repoRoot, "src", "settings");
        string appXamlPath = Path.Combine(settingsDir, "App.xaml");
        string appXaml = File.ReadAllText(appXamlPath, Encoding.UTF8);
        string appearanceCs = File.ReadAllText(Path.Combine(settingsDir, "Pages", "AppearancePage.xaml.cs"), Encoding.UTF8);
        string appearanceXaml = File.ReadAllText(Path.Combine(settingsDir, "Pages", "AppearancePage.xaml"), Encoding.UTF8);
        string appPageCs = File.ReadAllText(Path.Combine(settingsDir, "Pages", "AppPage.xaml.cs"), Encoding.UTF8);
        string mainCs = File.ReadAllText(Path.Combine(settingsDir, "MainWindow.xaml.cs"), Encoding.UTF8);
        string behaviorCs = File.ReadAllText(Path.Combine(settingsDir, "Pages", "BehaviorPage.xaml.cs"), Encoding.UTF8);

        // U01: local calculation receives disabled/HC/saver flags and shows paused mode.
        {
            RoundlyConfigSnapshot cfg = PresetCatalog.MakeDefaultConfig();
            cfg.Enabled = 0u;
            var disabled = AppearanceResolver.BuildLocalAppearancePayload(
                in cfg, null, false, true, (uint)RenderTier.T2_BakedExact, false, false, true);
            Check((disabled.Flags & AppearanceFlags.Disabled) != 0u, "U01 disabled local payload must set Disabled flag");
            Check(disabled.TintOpacity == 0f && disabled.StrokeOpacity == 0f, "U01 disabled local payload must clear tint/stroke");

            cfg.Enabled = 1u;
            var hc = AppearanceResolver.BuildLocalAppearancePayload(
                in cfg, null, false, true, (uint)RenderTier.T2_BakedExact, true, false, false);
            Check((hc.Flags & AppearanceFlags.HighContrast) != 0u && hc.TintOpacity == 1f,
                "U01 high-contrast local payload must set HC flag and opaque tint");

            var saver = AppearanceResolver.BuildLocalAppearancePayload(
                in cfg, null, false, true, (uint)RenderTier.T2_BakedExact, false, true, false);
            Check((saver.Flags & AppearanceFlags.Saver) != 0u, "U01 battery-saver local payload must set Saver flag");
            Check(appearanceCs.Contains("BuildLocalAppearancePayload(", StringComparison.Ordinal) &&
                  appearanceCs.Contains("highContrast,", StringComparison.Ordinal) &&
                  appearanceCs.Contains("batterySaver,", StringComparison.Ordinal) &&
                  appearanceCs.Contains("effectsDisabled);", StringComparison.Ordinal),
                "U01 ResolveEffectiveAppearanceForUi must pass flags into local calculation");
            Check(appearanceCs.Contains("Shell_StatusPaused", StringComparison.Ordinal),
                "U01 paused preview mode must be labelled");
        }

        // U02/U03: HighContrast theme dictionary, focus brushes, and badge contrast in both themes.
        {
            Check(appXaml.Contains("x:Key=\"HighContrast\"", StringComparison.Ordinal),
                "U02 App.xaml missing HighContrast ThemeDictionary");
            Check(appXaml.Contains("SystemColorWindowTextColor", StringComparison.Ordinal) &&
                  appXaml.Contains("SystemColorHighlightColor", StringComparison.Ordinal),
                "U02 HighContrast dictionary must use system contrast colors");
            Check(appXaml.Contains("SystemControlFocusVisualPrimaryBrush", StringComparison.Ordinal) &&
                  appXaml.Contains("SystemControlFocusVisualSecondaryBrush", StringComparison.Ordinal),
                "U02 HighContrast dictionary missing focus system brushes");
            Check(behaviorCs.Contains("BehaviorNowBadgeStyle", StringComparison.Ordinal) &&
                  !behaviorCs.Contains("s_nowPillBrush", StringComparison.Ordinal),
                "U03 Now badge must use theme-aware style instead of hardcoded light accent");

            foreach (var (themeKey, baseRgb) in new[]
            {
                ("Dark", (0x10 / 255.0, 0x14 / 255.0, 0x1C / 255.0)),
                ("Light", (0xF4 / 255.0, 0xF6 / 255.0, 0xFA / 255.0))
            })
            {
                var brushes = ReadThemeBrushColors(appXamlPath, themeKey);
                Check(brushes.ContainsKey("BehaviorNowPillBackgroundBrush") &&
                      brushes.ContainsKey("BehaviorNowPillBorderBrush") &&
                      brushes.ContainsKey("BehaviorNowTextBrush"),
                    $"U03 {themeKey} missing BehaviorNow theme brushes");
                if (!brushes.TryGetValue("BehaviorNowPillBackgroundBrush", out string? pillBgHex) ||
                    !brushes.TryGetValue("BehaviorNowPillBorderBrush", out string? borderHex) ||
                    !brushes.TryGetValue("BehaviorNowTextBrush", out string? textHex) ||
                    !brushes.TryGetValue("CardBackgroundFillColorDefaultBrush", out string? cardHex))
                {
                    continue;
                }
                var cardColor = ParseColorArgb(cardHex);
                var card = CompositeOver(cardColor, baseRgb);
                var pillBg = CompositeOver(ParseColorArgb(pillBgHex), card);
                var pillBorder = CompositeOver(ParseColorArgb(borderHex), pillBg);
                var text = ParseColorArgb(textHex);
                var textColor = (text.R, text.G, text.B);
                double textContrast = ContrastRatio(textColor, pillBg);
                double borderContrast = ContrastRatio(pillBorder, pillBg);
                Check(textContrast >= 4.5, $"U03 {themeKey} Now text contrast {textContrast:F2} < 4.5");
                Check(borderContrast >= 3.0, $"U03 {themeKey} Now border contrast {borderContrast:F2} < 3.0");
            }
        }

        // U05: slider bursts coalesce storage writes off the calling thread and flush persists latest revision.
        TestFix10CoalescedSaveAsync().GetAwaiter().GetResult();

        // U06: one decode per key with cancellation.
        {
            var gate = new SingleFlightKeyGate<string>();
            Check(gate.TryBegin("key-a"), "U06 first request for key must start decode");
            Check(!gate.TryBegin("key-a"), "U06 duplicate request for same key must coalesce");
            Check(gate.TryBegin("key-b"), "U06 new key must start new decode");
            gate.Complete("key-a");
            Check(!gate.TryBegin("key-b"), "U06 stale completion must not clear active key");
            gate.Complete("key-b");
            Check(gate.TryBegin("key-b"), "U06 completed key may decode again");
            gate.Clear();
            Check(appearanceCs.Contains("_thumbnailGate.TryBegin", StringComparison.Ordinal) &&
                  appearanceCs.Contains("CancellationTokenSource", StringComparison.Ordinal) &&
                  appearanceCs.Contains("_thumbnailDecodeCts?.Cancel()", StringComparison.Ordinal),
                "U06 thumbnails must use single-flight gate and cancellation");
        }

        // U08: bounded retry and combined initial monitor+edge.
        {
            Check(appearanceCs.Contains("_previewInitAttempts < 3", StringComparison.Ordinal) &&
                  appearanceCs.Contains("PreviewInitRetryTimer_Tick", StringComparison.Ordinal) &&
                  appearanceCs.Contains("SetBackdropParams", StringComparison.Ordinal),
                "U08 preview init must retry boundedly and combine monitor+edge");
        }

        // U12: async single source, path/arch validation and request generation.
        {
            string temp = Path.GetTempFileName();
            try
            {
                Check(StartupRegistrationService.IsAutoStartCommandValid($"\"{temp}\"", temp),
                    "U12 quoted matching command must be valid");
                Check(StartupRegistrationService.IsAutoStartCommandValid(temp, temp),
                    "U12 unquoted matching command must be valid");
                Check(!StartupRegistrationService.IsAutoStartCommandValid($"\"{temp}\" --extra", temp),
                    "U12 command with extra args must not match expected path");
                Check(!StartupRegistrationService.IsAutoStartCommandValid("\"C:\\missing\\roundlyd.exe\"", temp),
                    "U12 command pointing elsewhere must not match");
                Check(!StartupRegistrationService.IsAutoStartCommandValid("", temp),
                    "U12 empty command must not match");
            }
            finally
            {
                File.Delete(temp);
            }
            Check(StartupRegistrationService.GetBuildPresetForArchitecture(Architecture.X64) == "x64-release",
                "U12 x64 dev preset mismatch");
            Check(StartupRegistrationService.GetBuildPresetForArchitecture(Architecture.Arm64) == "arm64-release",
                "U12 arm64 dev preset mismatch");
            Check(!appPageCs.Contains("IsAutoStartEnabled()", StringComparison.Ordinal) &&
                  appPageCs.Contains("RefreshAutoStartAsync", StringComparison.Ordinal) &&
                  appPageCs.Contains("_autoStartGeneration", StringComparison.Ordinal),
                "U12 AppPage must use async startup source with generation");
        }

        // U13: system theme updates while window is open and unsubscribes on close.
        {
            Check(mainCs.Contains("ColorValuesChanged +=", StringComparison.Ordinal) &&
                  mainCs.Contains("ColorValuesChanged -=", StringComparison.Ordinal) &&
                  mainCs.Contains("ApplySystemTheme", StringComparison.Ordinal),
                "U13 MainWindow must subscribe/unsubscribe system theme changes");
        }

        // U14: accessible names and LabeledBy for icon-only buttons and sliders.
        {
            Check(appearanceCs.Contains("InitializeAccessibility", StringComparison.Ordinal) &&
                  appearanceCs.Contains("AutomationProperties.SetName", StringComparison.Ordinal) &&
                  appearanceCs.Contains("AutomationProperties.SetLabeledBy", StringComparison.Ordinal),
                "U14 AppearancePage missing accessibility names/labels");
            foreach (string name in new[]
            {
                "EdgeLeftBtn", "EdgeTopBtn", "EdgeRightBtn", "EdgeBottomBtn", "PreviewInfoBtn", "ResetMaterialDefaultsBtn",
                "CustomThicknessSlider", "QuickRoundnessSlider", "LiquidFrostSlider", "MaterialDensitySlider", "FresnelSlider"
            })
            {
                Check(appearanceCs.Contains(name, StringComparison.Ordinal), $"U14 accessibility missing control {name}");
            }
            Check(appearanceXaml.Contains("x:Name=\"LiquidFrostLabel\"", StringComparison.Ordinal) &&
                  appearanceXaml.Contains("x:Name=\"Swatch0Btn\"", StringComparison.Ordinal),
                "U14 XAML labels/swatches need names for LabeledBy");
        }

        // U15: pointer frame coalescing and motion restrictions.
        {
            Check(!AppearancePage.IsPreviewMotionAllowed(false, true, 0u, false, true),
                "U15 animations disabled must block preview pointer frames");
            Check(!AppearancePage.IsPreviewMotionAllowed(true, true, (uint)DynamicStateId.BatterySaver, false, true),
                "U15 battery saver must block preview pointer frames");
            Check(!AppearancePage.IsPreviewMotionAllowed(true, true, (uint)DynamicStateId.FullscreenApp, false, true),
                "U15 fullscreen must block preview pointer frames");
            Check(!AppearancePage.IsPreviewMotionAllowed(true, true, 0u, true, true),
                "U15 safe mode must block preview pointer frames");
            Check(!AppearancePage.IsPreviewMotionAllowed(true, true, 0u, false, false),
                "U15 disabled effects must block preview pointer frames");
            Check(AppearancePage.IsPreviewMotionAllowed(true, true, 0u, false, true),
                "U15 normal state must allow preview pointer frames");
            Check(appearanceCs.Contains("_pointerFrameQueued", StringComparison.Ordinal) &&
                  appearanceCs.Contains("QueuePointerPreviewFrame", StringComparison.Ordinal) &&
                  appearanceCs.Contains("DispatcherQueuePriority.Low", StringComparison.Ordinal),
                "U15 old-DLL pointer fallback must coalesce cursor frames");
        }

        // U16: text scale change invalidates card column layout.
        {
            Check(appearanceCs.Contains("TextScaleFactorChanged +=", StringComparison.Ordinal) &&
                  appearanceCs.Contains("TextScaleFactorChanged -=", StringComparison.Ordinal) &&
                  appearanceCs.Contains("_cardColumnsApplied = 0", StringComparison.Ordinal),
                "U16 text scale change must invalidate layout");
            string[] labels = ["Liquid Glass", "Mica", "Mica Alt", "Acrylic", "Blur"];
            int cols100 = MaterialCardLayoutHelper.ChooseColumnCount(420.0, labels, null, 11.0, 1.0);
            int cols200 = MaterialCardLayoutHelper.ChooseColumnCount(420.0, labels, null, 11.0, 2.0);
            Check(cols200 <= cols100 && cols200 >= 2, $"U16 text scale column layout mismatch {cols100}->{cols200}");
        }

        // U17: DIP-consistent startup bounds clamped to small/high-DPI work areas.
        {
            RectInt32 small = MainWindow.ComputeInitialWindowRect(new RectInt32(0, 0, 1280, 720), 2.0);
            Check(small.Width <= 1280 && small.Height <= 720 && small.X >= 0 && small.Y >= 0 &&
                  small.X + small.Width <= 1280 && small.Y + small.Height <= 720,
                $"U17 small 200% work area overflow: {small.X},{small.Y},{small.Width},{small.Height}");
            RectInt32 normal = MainWindow.ComputeInitialWindowRect(new RectInt32(0, 0, 1920, 1080), 1.0);
            Check(normal.Width == 1160 && normal.Height == 780 && normal.X == 380 && normal.Y == 150,
                $"U17 normal 100% rect mismatch: {normal.X},{normal.Y},{normal.Width},{normal.Height}");
        }
    }

    private static async Task TestFix10CoalescedSaveAsync()
    {
        string tempRoot = Path.Combine(Path.GetTempPath(), $"roundly_fix10_save_{Environment.ProcessId}");
        if (Directory.Exists(tempRoot)) Directory.Delete(tempRoot, recursive: true);
        Directory.CreateDirectory(tempRoot);
        try
        {
            int saveCount = 0;
            int mainThread = Environment.CurrentManagedThreadId;
            var saveThreads = new List<int>();
            var saveLock = new object();
            RoundlyConfigSnapshot lastSaved = default;
            RoundlyConfigSnapshot daemonCfg = PresetCatalog.MakeDefaultConfig();
            daemonCfg.Revision = 1;
            var storage = new AppStateStorage
            {
                Load = () =>
                {
                    RoundlyConfigSnapshot initial = PresetCatalog.MakeDefaultConfig();
                    initial.Revision = 1;
                    return initial;
                },
                Save = (cfg, syncMain) =>
                {
                    lock (saveLock)
                    {
                        Interlocked.Increment(ref saveCount);
                        saveThreads.Add(Environment.CurrentManagedThreadId);
                        lastSaved = cfg;
                    }
                }
            };
            var transport = MakeFix1Transport(
                () => daemonCfg,
                (_, _) => Task.FromResult(new IpcResult(true, false, "ok")));
            using var svc = new AppStateService(transport, storage);
            var sw = System.Diagnostics.Stopwatch.StartNew();
            for (int i = 0; i < 25; i++)
            {
                int value = i;
                svc.UpdateConfig(c => { c.BaseMaterial.Blur = 1.0f + value * 0.1f; return c; }, debouncePush: true);
            }
            long enqueueMs = sw.ElapsedMilliseconds;
            Check(enqueueMs < 1500, $"U05 UpdateConfig burst blocked calling thread ({enqueueMs} ms)");
            Check(WaitFor(() => Volatile.Read(ref saveCount) >= 1, 2500), "U05 background save did not run");
            int burstSaves = Volatile.Read(ref saveCount);
            Check(burstSaves >= 1 && burstSaves < 25,
                $"U05 slider burst must coalesce writes (saves={burstSaves})");
            lock (saveLock)
            {
                Check(saveThreads.Count > 0 && saveThreads.All(id => id != mainThread),
                    "U05 coalesced storage writes must run off the calling UI thread");
            }
            await svc.FlushPendingSaveAsync();
            Check(lastSaved.Revision == svc.GetConfig().Revision,
                $"U05 flush must persist latest revision (saved={lastSaved.Revision}, current={svc.GetConfig().Revision})");
        }
        finally
        {
            if (Directory.Exists(tempRoot)) Directory.Delete(tempRoot, recursive: true);
        }
    }

    private static void TestMotionWireMirrorLayouts()
    {
        Console.WriteLine("[TEST] v1.2 motion wire mirror layouts (messages 25..28, sizes and offsets)...");

        StructVerificationReport motionAbi = NativeStructs.VerifyMotionStructSizes(throwOnMismatch: false);
        Check(motionAbi.Items.Count == 5, $"Expected 5 motion wire structs, got {motionAbi.Items.Count}");
        Check(motionAbi.AllPassed, $"Motion wire ABI verification failed:\n{motionAbi.FormatSummary()}");

        Check((uint)RoundlyIpcMsgType.TransferSurfaceCancel == 21u, "TransferSurfaceCancel enum != 21");
        Check((uint)RoundlyIpcMsgType.MotionCaps == 25u, "MotionCaps enum != 25");
        Check((uint)RoundlyIpcMsgType.MotionPlan == 26u, "MotionPlan enum != 26");
        Check((uint)RoundlyIpcMsgType.MotionPointer == 27u, "MotionPointer enum != 27");
        Check((uint)RoundlyIpcMsgType.SurfaceState == 28u, "SurfaceState enum != 28");

        Check(Unsafe.SizeOf<RoundlyMotionCapsPayload>() == 8, "RoundlyMotionCapsPayload != 8");
        Check(Unsafe.SizeOf<RoundlyMotionPlanHeader>() == 40, "RoundlyMotionPlanHeader != 40");
        Check(Unsafe.SizeOf<RoundlyMotionPlanRecord>() == 80, "RoundlyMotionPlanRecord != 80");
        Check(Unsafe.SizeOf<RoundlyMotionPointerPayload>() == 32, "RoundlyMotionPointerPayload != 32");
        Check(Unsafe.SizeOf<RoundlySurfaceStatePayload>() == 24, "RoundlySurfaceStatePayload != 24");

        Check((int)Marshal.OffsetOf<RoundlyMotionPlanHeader>(nameof(RoundlyMotionPlanHeader.TransitionId)) == 24, "TransitionId offset != 24");
        Check((int)Marshal.OffsetOf<RoundlyMotionPlanHeader>(nameof(RoundlyMotionPlanHeader.StartQpc)) == 32, "StartQpc offset != 32");
        Check((int)Marshal.OffsetOf<RoundlyMotionPlanRecord>(nameof(RoundlyMotionPlanRecord.Token)) == 0, "Token offset != 0");
        Check((int)Marshal.OffsetOf<RoundlyMotionPlanRecord>(nameof(RoundlyMotionPlanRecord.Role)) == 8, "Role offset != 8");
        Check((int)Marshal.OffsetOf<RoundlyMotionPlanRecord>(nameof(RoundlyMotionPlanRecord.From)) == 16, "From offset != 16");
        Check((int)Marshal.OffsetOf<RoundlyMotionPlanRecord>(nameof(RoundlyMotionPlanRecord.To)) == 48, "To offset != 48");
        Check((int)Marshal.OffsetOf<RoundlyMotionPointerPayload>(nameof(RoundlyMotionPointerPayload.XPx)) == 16, "XPx offset != 16");
        Check((int)Marshal.OffsetOf<RoundlyMotionPointerPayload>(nameof(RoundlyMotionPointerPayload.Qpc)) == 24, "Qpc offset != 24");
        Check((int)Marshal.OffsetOf<RoundlySurfaceStatePayload>(nameof(RoundlySurfaceStatePayload.TransitionId)) == 16, "Surface TransitionId offset != 16");

        Check(RoundlyProtocol.MotionCapsVersion == 1u, "MotionCapsVersion != 1");
        Check(RoundlyProtocol.MotionMaxPlanRecords == 64u, "MotionMaxPlanRecords != 64");
        Check(RoundlyProtocol.MotionPlanHeaderBytes == 40, "MotionPlanHeaderBytes != 40");
        Check(RoundlyProtocol.MotionPlanRecordBytes == 80, "MotionPlanRecordBytes != 80");
        Check(RoundlyProtocol.MotionPlanMaxWireBytes == 5160, "MotionPlanMaxWireBytes != 5160");
        Check((uint)RoundlyProtocol.MotionPlanMaxWireBytes <= RoundlyProtocol.MaxIpcPayloadBytes, "MotionPlanMaxWireBytes exceeds 1 MiB");

        var header = new RoundlyMotionPlanHeader
        {
            MonitorKey = 1001u,
            Epoch = 1u,
            Generation = 2u,
            DurationMs = 160u,
            Count = 2u,
            Flags = 0u,
            TransitionId = 7u,
            StartQpc = 123456u
        };
        byte[] bytes = NativeStructs.ToBytes(in header);
        Check(bytes.Length == 40, $"Serialized plan header length {bytes.Length} != 40");
        RoundlyMotionPlanHeader roundTrip = NativeStructs.FromBytes<RoundlyMotionPlanHeader>(bytes);
        Check(roundTrip.TransitionId == 7u && roundTrip.StartQpc == 123456u && roundTrip.Count == 2u, "Plan header byte round-trip failed");

        var ptr = new RoundlyMotionPointerPayload
        {
            MonitorKey = 1001u,
            Epoch = 1u,
            Generation = 2u,
            Phase = 1u,
            XPx = 24.0f,
            YPx = 413.0f,
            Qpc = 987654u
        };
        byte[] ptrBytes = NativeStructs.ToBytes(in ptr);
        Check(ptrBytes.Length == 32, $"Serialized pointer length {ptrBytes.Length} != 32");
        RoundlyMotionPointerPayload ptrRoundTrip = NativeStructs.FromBytes<RoundlyMotionPointerPayload>(ptrBytes);
        Check(ptrRoundTrip.XPx == 24.0f && ptrRoundTrip.Qpc == 987654u, "Pointer byte round-trip failed");
    }

    private static void TestGpuDataAndPreviewContracts(string repoRoot)
    {
        Console.WriteLine("[TEST] v1.3 packed GPU flags, raw layers and preview lifecycle contracts...");
        string header = File.ReadAllText(Path.Combine(repoRoot, "src", "render", "glass_renderer.h"));
        string renderer = File.ReadAllText(Path.Combine(repoRoot, "src", "render", "glass_renderer.cpp"));
        string api = File.ReadAllText(Path.Combine(repoRoot, "src", "shared", "roundly_render_api.h"));
        string bridge = File.ReadAllText(Path.Combine(repoRoot, "src", "settings", "Interop", "RenderPreviewBridge.cs"));
        string page = File.ReadAllText(Path.Combine(repoRoot, "src", "settings", "Pages", "AppearancePage.xaml.cs"));
        string xaml = File.ReadAllText(Path.Combine(repoRoot, "src", "settings", "Pages", "AppearancePage.xaml"));

        Check(header.Contains("uint32_t packedFlags;", StringComparison.Ordinal), "GPU flags must remain uint32_t");
        Check(header.Contains("offsetof(GlassShapeGpu, packedFlags) == 28", StringComparison.Ordinal), "packedFlags offset must stay 28");
        Check(header.Contains("const ShapeVisualState* visualStates", StringComparison.Ordinal), "SetShapes must accept parallel visual states");
        Check(renderer.Contains("wireFlags & 0xFFu", StringComparison.Ordinal), "Wire high flag bits must be rejected");
        Check(renderer.Contains("std::stable_sort", StringComparison.Ordinal), "Shape groups must use stable_sort");
        Check(renderer.Contains("m_suppressGpuTiming = true", StringComparison.Ordinal), "Raw layer capture must bypass GPU timing");
        Check(renderer.Contains("m_material = make_material_clear()", StringComparison.Ordinal), "Raw layer capture must bypass lighting");
        Check(api.Contains("RoundlyPreview_UpdatePointer", StringComparison.Ordinal) &&
            api.Contains("RoundlyPreview_TickMotion", StringComparison.Ordinal), "Compatible preview motion exports missing");
        Check(bridge.Contains("SupportsPointerMotionApi", StringComparison.Ordinal), "Bridge must detect both motion exports before use");
        Check(bridge.Contains("Old DLL: preserve cursor tracking only", StringComparison.Ordinal), "Old DLL fallback must not synthesize press");
        Check(xaml.Contains("PointerPressed=\"PreviewHostGrid_PointerPressed\"", StringComparison.Ordinal) &&
            xaml.Contains("PointerCaptureLost=\"PreviewHostGrid_PointerCaptureLost\"", StringComparison.Ordinal), "Preview pointer lifecycle events missing");
        Check(page.Contains("CompositionTarget.Rendering += PreviewCompositionTarget_Rendering", StringComparison.Ordinal) &&
            page.Contains("CompositionTarget.Rendering -= PreviewCompositionTarget_Rendering", StringComparison.Ordinal), "Preview Rendering handler must subscribe and unsubscribe symmetrically");
        Check(page.Contains("StopPreviewRendering();", StringComparison.Ordinal) &&
            page.Contains("TeardownPreview();", StringComparison.Ordinal), "Unloaded must stop preview rendering");
        Check(!page.Contains("PointerCaptureLost += PreviewHostGrid_PointerCaptureLost", StringComparison.Ordinal), "XAML lifecycle handlers must not be double-attached");
        Check((uint)PreviewPointerPhase.Down == 2u && (uint)PreviewPointerPhase.Up == 3u &&
            (uint)PreviewPointerPhase.CaptureLost == 6u, "Preview pointer phase values must match native MotionPointerPhase");
    }

    private static void TestRound13SettingsCraft(string repoRoot)
    {
        Console.WriteLine("[TEST] R13 Settings craft: MotionProfile codec, normalized rule refraction, light readout math, preview controls & consumer copy...");

        string settingsDir = Path.Combine(repoRoot, "src", "settings");
        string enPath = Path.Combine(settingsDir, "Strings", "en-US", "Resources.resw");
        string ruPath = Path.Combine(settingsDir, "Strings", "ru-RU", "Resources.resw");
        var enResw = ReadResw(enPath);
        var ruResw = ReadResw(ruPath);
        string appearanceXaml = File.ReadAllText(Path.Combine(settingsDir, "Pages", "AppearancePage.xaml"), Encoding.UTF8);
        string appearanceCs = File.ReadAllText(Path.Combine(settingsDir, "Pages", "AppearancePage.xaml.cs"), Encoding.UTF8);
        string behaviorXaml = File.ReadAllText(Path.Combine(settingsDir, "Pages", "BehaviorPage.xaml"), Encoding.UTF8);
        string behaviorCs = File.ReadAllText(Path.Combine(settingsDir, "Pages", "BehaviorPage.xaml.cs"), Encoding.UTF8);

        // --- MotionProfile codec (Schema v4 bits 19..20) ---
        Check(PresetCodec.SanitizeMotionProfile(0u) == MotionProfile.Fluid, "Motion 0 -> Fluid");
        Check(PresetCodec.SanitizeMotionProfile(1u) == MotionProfile.Calm, "Motion 1 -> Calm");
        Check(PresetCodec.SanitizeMotionProfile(2u) == MotionProfile.Instant, "Motion 2 -> Instant");
        Check(PresetCodec.SanitizeMotionProfile(3u) == MotionProfile.Fluid, "Motion reserved 3 -> Fluid");
        Check(PresetCodec.SanitizeMotionProfile(0xFFu) == MotionProfile.Fluid, "Motion masked reserved -> Fluid");
        Check(PresetCodec.PresetMotionProfileShift == 19, "PresetMotionProfileShift != 19");
        Check(PresetCodec.PresetMotionProfileMask == 0x00180000u, "PresetMotionProfileMask != 0x00180000");
        Check(PresetCodec.PresetReservedMask == 0x00E00000u, "PresetReservedMask != 0x00E00000");
        Check((PresetCodec.PresetMotionProfileMask & PresetCodec.PresetReservedMask) == 0u, "Motion bits overlap reserved mask");

        uint fluidMica = PresetCodec.EncodeSchema4(MaterialId.Mica);
        uint calmMica = PresetCodec.EncodeSchema4(MaterialId.Mica, PresetCodec.VariantDefault, CompactDockPref.ThemeDefault, false, MotionProfile.Calm);
        uint instantMica = PresetCodec.EncodeSchema4(MaterialId.Mica, PresetCodec.VariantDefault, CompactDockPref.ThemeDefault, false, MotionProfile.Instant);
        uint reservedMica = PresetCodec.EncodeSchema4(MaterialId.Mica, PresetCodec.VariantDefault, CompactDockPref.ThemeDefault, false, (MotionProfile)3u);
        Check(fluidMica == 0x04000008u, $"Fluid Mica golden 0x{fluidMica:X8}");
        Check(calmMica == 0x04080008u, $"Calm Mica golden 0x{calmMica:X8}");
        Check(instantMica == 0x04100008u, $"Instant Mica golden 0x{instantMica:X8}");
        Check(reservedMica == fluidMica, "Reserved motion bits must encode as Fluid");

        foreach (MotionProfile profile in new[] { MotionProfile.Fluid, MotionProfile.Calm, MotionProfile.Instant })
        {
            uint code = PresetCodec.EncodeSchema4(MaterialId.Acrylic, 0x42u, CompactDockPref.ExplicitOn, true, profile);
            DecodedMaterialCode d = PresetCodec.DecodeMaterialCode(code);
            Check(d.Valid && !d.IsFutureSchema && d.Schema == 4u && d.MaterialId == MaterialId.Acrylic &&
                  d.Variant == 0x42u && d.CompactPref == CompactDockPref.ThemeDefault &&
                  (code & PresetCodec.PresetCompactPrefMask) == 0u &&
                  d.AdaptiveWallpaperColor && d.MotionProfile == profile,
                $"Motion round-trip failed for {profile}");
            Check(PresetCodec.GetMotionProfile(code) == profile, $"GetMotionProfile failed for {profile}");
            Check(PresetCodec.WithMotionProfile(code, profile) == code, $"WithMotionProfile idempotent failed for {profile}");
        }

        uint baseCode = PresetCodec.EncodeSchema4(MaterialId.Acrylic, 0x42u, CompactDockPref.ExplicitOn, true, MotionProfile.Instant);
        uint wm = PresetCodec.WithMaterial(baseCode, MaterialId.Mica, 7u);
        Check(PresetCodec.GetMotionProfile(wm) == MotionProfile.Instant && PresetCodec.GetMaterialId(wm) == MaterialId.Mica && PresetCodec.GetVariant(wm) == 7u,
            "WithMaterial must preserve MotionProfile");
        uint wc = PresetCodec.WithCompactPref(baseCode, CompactDockPref.ExplicitOff);
        Check(PresetCodec.GetMotionProfile(wc) == MotionProfile.Instant && PresetCodec.GetCompactPref(wc) == CompactDockPref.ThemeDefault,
            "WithCompactPref must preserve MotionProfile and clear compact bits");
        uint wa = PresetCodec.WithAdaptiveWallpaperColor(baseCode, false);
        Check(PresetCodec.GetMotionProfile(wa) == MotionProfile.Instant && !PresetCodec.GetAdaptiveWallpaperColor(wa),
            "WithAdaptiveWallpaperColor must preserve MotionProfile");
        uint changed = PresetCodec.WithMotionProfile(baseCode, MotionProfile.Calm);
        Check(PresetCodec.GetMotionProfile(changed) == MotionProfile.Calm &&
              PresetCodec.GetMaterialId(changed) == MaterialId.Acrylic &&
              PresetCodec.GetVariant(changed) == 0x42u &&
              PresetCodec.GetCompactPref(changed) == CompactDockPref.ThemeDefault &&
              PresetCodec.GetAdaptiveWallpaperColor(changed),
            "WithMotionProfile must preserve all other fields and keep compact bits 0");

        uint rawReserved = 0x04180008u;
        Check(PresetCodec.GetMotionProfile(rawReserved) == MotionProfile.Fluid, "Raw reserved motion bits must sanitize to Fluid");

        uint futureCode = 0x05080008u;
        DecodedMaterialCode futureDecoded = PresetCodec.DecodeMaterialCode(futureCode);
        Check(futureDecoded.IsFutureSchema && futureDecoded.MotionProfile == MotionProfile.Calm, "Future schema must decode MotionProfile");
        Check(PresetCodec.WithMotionProfile(futureCode, MotionProfile.Instant) == futureCode &&
              PresetCodec.WithMaterial(futureCode, MaterialId.Mica) == futureCode &&
              PresetCodec.WithCompactPref(futureCode, CompactDockPref.ExplicitOn) == futureCode &&
              PresetCodec.WithAdaptiveWallpaperColor(futureCode, true) == futureCode,
            "Future schema code must be preserved untouched");

        Check(PresetCodec.GetMotionProfile(0x03000005u) == MotionProfile.Fluid, "Legacy V3 must decode Fluid");
        Check(PresetCodec.GetMotionProfile(0x00000000u) == MotionProfile.Fluid, "Legacy 0 must decode Fluid");

        RoundlyConfigSnapshot motionCfg = PresetCatalog.MakeMaterialConfig(
            MaterialId.LiquidGlass, LayoutMode.Islands, 35u, CompactDockPref.ThemeDefault, false, MotionProfile.Calm);
        Check(PresetCodec.GetMotionProfile(motionCfg.ActivePresetIndex) == MotionProfile.Calm, "MakeMaterialConfig must encode MotionProfile");
        PresetCatalog.ApplyMaterialSelection(ref motionCfg, MaterialId.Mica);
        Check(PresetCodec.GetMotionProfile(motionCfg.ActivePresetIndex) == MotionProfile.Calm &&
              PresetCodec.GetMaterialId(motionCfg.ActivePresetIndex) == MaterialId.Mica,
            "ApplyMaterialSelection must preserve MotionProfile");
        RoundlyConfigSnapshot applied = AppStateService.ApplyMaterialSelection(motionCfg, MaterialId.Acrylic);
        Check(PresetCodec.GetMotionProfile(applied.ActivePresetIndex) == MotionProfile.Calm,
            "AppStateService.ApplyMaterialSelection must preserve MotionProfile");

        RoundlyConfigSnapshot v4Mig = motionCfg;
        bool v4Changed = PresetCatalog.MigrateConfigSnapshot(ref v4Mig);
        Check(!v4Changed && PresetCodec.GetMotionProfile(v4Mig.ActivePresetIndex) == MotionProfile.Calm,
            "Schema 4 migration must preserve MotionProfile and stay idempotent");
        Check(RoundlyConfigValidator.IsValid(in v4Mig), "Validator must accept MotionProfile bits");

        RoundlyConfigSnapshot legacyMig = PresetCatalog.MakeMaterialConfig(MaterialId.LiquidGlass, LayoutMode.Islands);
        legacyMig.ActivePresetIndex = 0x00000000u;
        PresetCatalog.MigrateConfigSnapshot(ref legacyMig);
        Check(PresetCodec.GetMotionProfile(legacyMig.ActivePresetIndex) == MotionProfile.Fluid,
            "Legacy migration must default MotionProfile to Fluid");
        Check(Unsafe.SizeOf<RoundlyConfigSnapshot>() == 1804, "RoundlyConfigSnapshot ABI size must remain 1804");

        // --- RuleRefractionSlider normalized range ---
        Match ruleRefraction = Regex.Match(behaviorXaml, @"<Slider\s+x:Name=""RuleRefractionSlider""[^>]*/>");
        Check(ruleRefraction.Success, "RuleRefractionSlider not found in BehaviorPage.xaml");
        Check(ruleRefraction.Value.Contains("Maximum=\"1.0\"", StringComparison.Ordinal) &&
              ruleRefraction.Value.Contains("StepFrequency=\"0.01\"", StringComparison.Ordinal),
            "RuleRefractionSlider must use normalized 0..1.0 range with 0.01 step");
        Check(!behaviorXaml.Contains("x:Name=\"RuleRefractionSlider\" Minimum=\"0\" Maximum=\"40\"", StringComparison.Ordinal),
            "RuleRefractionSlider must not use legacy 0..40 range");
        Check(behaviorCs.Contains("Math.Clamp(mat.Refraction, 0f, 1f)", StringComparison.Ordinal),
            "BehaviorPage must clamp rule refraction to 0..1");
        Check(behaviorCs.Contains("RuleRefractionText.Text = $\"{mat.Refraction:F2}\"", StringComparison.Ordinal) &&
              behaviorCs.Contains("RuleRefractionText.Text = $\"{RuleRefractionSlider.Value:F2}\"", StringComparison.Ordinal),
            "BehaviorPage must format rule refraction with F2");
        Check(appearanceCs.Contains("RefractionValueText.Text = $\"{m.Refraction:F2}\"", StringComparison.Ordinal) &&
              appearanceCs.Contains("RefractionValueText.Text = $\"{v:F2}\"", StringComparison.Ordinal),
            "AppearancePage must format refraction readouts with F2");

        // --- Light direction azimuth/elevation math & readout ---
        Check(LightDirectionPadMath.DefaultDirX == -0.52f && LightDirectionPadMath.DefaultDirY == -0.85f,
            "Default light direction constants mismatch");
        var (azTop, elTop) = LightDirectionPadMath.ToAzimuthElevation(0f, -1f);
        Check(Math.Abs(azTop) < 1e-4 && Math.Abs(elTop) < 1e-4, $"Top light expected 0/0, got {azTop}/{elTop}");
        var (azRight, _) = LightDirectionPadMath.ToAzimuthElevation(1f, 0f);
        Check(Math.Abs(azRight - 90.0) < 1e-4, $"Right light azimuth {azRight}");
        var (azBottom, _) = LightDirectionPadMath.ToAzimuthElevation(0f, 1f);
        Check(Math.Abs(azBottom - 180.0) < 1e-4, $"Bottom light azimuth {azBottom}");
        var (azLeft, _) = LightDirectionPadMath.ToAzimuthElevation(-1f, 0f);
        Check(Math.Abs(azLeft - 270.0) < 1e-4, $"Left light azimuth {azLeft}");
        var (azCenter, elCenter) = LightDirectionPadMath.ToAzimuthElevation(0f, 0f);
        Check(Math.Abs(azCenter) < 1e-6 && Math.Abs(elCenter - 90.0) < 1e-4, $"Center light expected 0/90, got {azCenter}/{elCenter}");
        var (azDefault, elDefault) = LightDirectionPadMath.ToAzimuthElevation(LightDirectionPadMath.DefaultDirX, LightDirectionPadMath.DefaultDirY);
        Check(Math.Abs(azDefault - 328.52) < 0.5 && Math.Abs(elDefault - 4.83) < 0.5,
            $"Default light angles unexpected: {azDefault:F2}/{elDefault:F2}");
        var (azClamped, elClamped) = LightDirectionPadMath.ToAzimuthElevation(float.NaN, 5f);
        Check(Math.Abs(azClamped - 180.0) < 1e-4 && Math.Abs(elClamped) < 1e-4,
            $"Clamped light angles unexpected: {azClamped}/{elClamped}");

        Check(!appearanceXaml.Contains("LightDirXBox", StringComparison.Ordinal) &&
              !appearanceXaml.Contains("LightDirYBox", StringComparison.Ordinal),
            "AppearancePage.xaml must remove LightDirXBox/LightDirYBox spinboxes");
        Check(!appearanceCs.Contains("LightDirXBox", StringComparison.Ordinal) &&
              !appearanceCs.Contains("LightDirYBox", StringComparison.Ordinal) &&
              !appearanceCs.Contains("LightDirBox_ValueChanged", StringComparison.Ordinal),
            "AppearancePage.xaml.cs must remove LightDirBox handlers");
        Check(appearanceXaml.Contains("x:Name=\"LightDirAzimuthText\"", StringComparison.Ordinal) &&
              appearanceXaml.Contains("x:Name=\"LightDirElevationText\"", StringComparison.Ordinal) &&
              appearanceXaml.Contains("x:Name=\"LightDirResetBtn\"", StringComparison.Ordinal) &&
              appearanceXaml.Contains("Click=\"LightDirResetBtn_Click\"", StringComparison.Ordinal),
            "AppearancePage.xaml missing light direction readout/reset controls");
        Check(appearanceCs.Contains("LightDirectionPadMath.ToAzimuthElevation(", StringComparison.Ordinal) &&
              appearanceCs.Contains("LightDirectionPadMath.DefaultDirX", StringComparison.Ordinal) &&
              appearanceCs.Contains("LightDirectionPadMath.DefaultDirY", StringComparison.Ordinal) &&
              appearanceCs.Contains("private void LightDirResetBtn_Click", StringComparison.Ordinal),
            "AppearancePage.xaml.cs must wire light readout math and reset handler");

        // --- Motion & Feel selector + preview controls ---
        Check(appearanceXaml.Contains("x:Name=\"MotionFluidBtn\"", StringComparison.Ordinal) &&
              appearanceXaml.Contains("x:Name=\"MotionCalmBtn\"", StringComparison.Ordinal) &&
              appearanceXaml.Contains("x:Name=\"MotionInstantBtn\"", StringComparison.Ordinal) &&
              appearanceXaml.Contains("Click=\"MotionProfileBtn_Click\"", StringComparison.Ordinal),
            "AppearancePage.xaml missing Motion & Feel segmented controls");
        Check(appearanceCs.Contains("private void MotionProfileBtn_Click", StringComparison.Ordinal) &&
              appearanceCs.Contains("PresetCodec.WithMotionProfile(", StringComparison.Ordinal) &&
              appearanceCs.Contains("_previewBridge?.UpdateConfig(in updated)", StringComparison.Ordinal),
            "AppearancePage.xaml.cs must update ActivePresetIndex, preview bridge and push config on motion selection");

        Check(appearanceXaml.Contains("x:Name=\"PreviewSplitBtn\"", StringComparison.Ordinal) &&
              appearanceXaml.Contains("x:Name=\"PreviewSplitOverlay\"", StringComparison.Ordinal) &&
              appearanceXaml.Contains("x:Name=\"PreviewAppsMinusBtn\"", StringComparison.Ordinal) &&
              appearanceXaml.Contains("x:Name=\"PreviewAppsPlusBtn\"", StringComparison.Ordinal) &&
              appearanceXaml.Contains("x:Name=\"PreviewAppCountText\"", StringComparison.Ordinal),
            "AppearancePage.xaml missing interactive preview controls");
        Check(Regex.IsMatch(appearanceXaml, @"<Grid\s+x:Name=""PreviewSplitOverlay""[^>]*IsHitTestVisible=""False"""),
            "PreviewSplitOverlay must be non-interactive (IsHitTestVisible=False)");
        Check(appearanceCs.Contains("private void PreviewSplitBtn_Click", StringComparison.Ordinal) &&
              appearanceCs.Contains("private void PreviewAppsMinusBtn_Click", StringComparison.Ordinal) &&
              appearanceCs.Contains("private void PreviewAppsPlusBtn_Click", StringComparison.Ordinal) &&
              appearanceCs.Contains("PreviewAppCountMath.Step(", StringComparison.Ordinal) &&
              appearanceCs.Contains("TickMotion(", StringComparison.Ordinal),
            "AppearancePage.xaml.cs missing preview split/app count handlers or motion tick");
        Check(PreviewAppCountMath.DefaultCount == 5 && PreviewAppCountMath.Clamp(0) == 2 && PreviewAppCountMath.Clamp(99) == 8,
            "PreviewAppCountMath clamp/default mismatch");
        Check(PreviewAppCountMath.Step(5, 1) == 6 && PreviewAppCountMath.Step(8, 1) == 8 &&
              PreviewAppCountMath.Step(2, -1) == 2 && PreviewAppCountMath.Step(2, -1) == PreviewAppCountMath.MinCount,
            "PreviewAppCountMath step mismatch");

        foreach (string key in new[] { "PreviewSplitToggle", "PreviewAppsFewer", "PreviewAppsMore", "AppearanceLightReset.Content" })
        {
            Check(enResw.ContainsKey(key) && ruResw.ContainsKey(key), $"Missing resw key {key}");
            Check(appearanceCs.Contains($"StringsService.Get(\"{key}\")", StringComparison.Ordinal),
                $"AppearancePage.xaml.cs must localize tooltip/automation for {key}");
        }

        // --- Tabular numeral alignment on live slider readouts ---
        string[] appearanceReadouts =
        [
            "CustomThicknessValueText", "QuickRoundnessValueText", "IslandGapValueText",
            "OuterMarginEdgeValueText", "OuterMarginEndsValueText", "SquircleExpValueText",
            "StartRadiusValueText", "AppRadiusValueText", "TrayRadiusValueText", "NotifRadiusValueText",
            "QuickOpacityValueText", "QuickBlurValueText", "RefractionValueText", "EdgeWidthValueText",
            "DispersionValueText", "SmoothKValueText", "QuickSpecularValueText", "SaturationValueText",
            "RimDarkeningValueText", "SpecularSharpnessValueText", "FresnelValueText",
            "LiquidFrostValueText", "MaterialDensityValueText",
            "LightDirAzimuthText", "LightDirElevationText"
        ];
        foreach (string name in appearanceReadouts)
        {
            Match m = Regex.Match(appearanceXaml, $@"<TextBlock\b[^>]*x:Name=""{name}""[^>]*/>");
            Check(m.Success && m.Value.Contains("Typography.NumeralAlignment=\"Tabular\"", StringComparison.Ordinal),
                $"{name} must use Typography.NumeralAlignment=Tabular");
        }
        string[] behaviorReadouts =
        [
            "RuleRefractionText", "RuleBlurText", "RuleTintOpacityText", "RuleSpecularText", "RuleRimText",
            "RuleOuterMarginText", "RuleOuterMarginEndsText", "RuleIslandGapText"
        ];
        foreach (string name in behaviorReadouts)
        {
            Match m = Regex.Match(behaviorXaml, $@"<TextBlock\b[^>]*x:Name=""{name}""[^>]*/>");
            Check(m.Success && m.Value.Contains("Typography.NumeralAlignment=\"Tabular\"", StringComparison.Ordinal),
                $"{name} must use Typography.NumeralAlignment=Tabular");
        }

        // --- Consumer-facing copy: no raw T0/T1/T2 or shader jargon ---
        Check(enResw["TierItemAuto.Content"] == "Auto (Recommended)", "TierItemAuto copy mismatch");
        Check(enResw["TierItemT0.Content"] == "Battery Saver", "TierItemT0 copy mismatch");
        Check(enResw["TierItemT1.Content"] == "Balanced", "TierItemT1 copy mismatch");
        Check(enResw["TierItemT2.Content"] == "Optical GPU", "TierItemT2 copy mismatch");
        Check(enResw["MaterialTierLabel.Text"] == "Quality Mode" && enResw["RulesTierLabel.Text"] == "Quality Mode",
            "Tier labels must be renamed to Quality Mode");
        Check(enResw["MaterialSmoothKLabel.Text"] == "Liquid Coalescence", "SmoothK label must be renamed to Liquid Coalescence");
        Check(enResw["AppearanceMotionTitle.Text"] == "Motion & Feel", "Motion card title mismatch");

        foreach (var (lang, map) in new[] { ("en-US", enResw), ("ru-RU", ruResw) })
        {
            foreach (var kv in map)
            {
                Check(!Regex.IsMatch(kv.Value, @"(?<![A-Za-z0-9])T[012](?![A-Za-z0-9])"),
                    $"Raw T0/T1/T2 jargon in {lang}[{kv.Key}]: {kv.Value}");
                Check(!kv.Value.Contains("smooth-min", StringComparison.OrdinalIgnoreCase) &&
                      !kv.Value.Contains("SmoothK", StringComparison.Ordinal) &&
                      !kv.Value.Contains("HostBackdrop", StringComparison.OrdinalIgnoreCase) &&
                      !kv.Value.Contains("Baked Exact", StringComparison.OrdinalIgnoreCase) &&
                      !kv.Value.Contains("Tier", StringComparison.OrdinalIgnoreCase),
                    $"Technical jargon in {lang}[{kv.Key}]: {kv.Value}");
            }
        }

        foreach (string banned in new[]
        {
            "Text=\"T2\"", "(T0)", "(T1)", "(T2)", "smooth-min", "Rendering Engine",
            "Minimal / Battery", "Standard Composition", "High Quality Shader", "Liquid Blend"
        })
        {
            Check(!appearanceXaml.Contains(banned, StringComparison.OrdinalIgnoreCase),
                $"AppearancePage.xaml still exposes technical copy: {banned}");
            Check(!behaviorXaml.Contains(banned, StringComparison.OrdinalIgnoreCase),
                $"BehaviorPage.xaml still exposes technical copy: {banned}");
        }

        // --- Carbon High review regressions ---
        int splitIdx = appearanceXaml.IndexOf("x:Name=\"PreviewSplitOverlay\"", StringComparison.Ordinal);
        int fallbackIdx = appearanceXaml.IndexOf("x:Name=\"FallbackPreviewLayer\"", StringComparison.Ordinal);
        int nativeIconIdx = appearanceXaml.IndexOf("x:Name=\"NativePreviewIconCanvas\"", StringComparison.Ordinal);
        Check(splitIdx > 0 && splitIdx < fallbackIdx && splitIdx < nativeIconIdx,
            "PreviewSplitOverlay must render behind FallbackPreviewLayer and NativePreviewIconCanvas");
        Check(appearanceXaml.Contains("x:Name=\"PreviewToolsPill\"", StringComparison.Ordinal),
            "Second preview floating pill must be named PreviewToolsPill for edge/hint collision avoidance");
        foreach (string lbl in new[] { "RefractionLabel", "EdgeWidthLabel", "DispersionLabel", "SmoothKLabel" })
        {
            Match rowMatch = Regex.Match(appearanceXaml, $@"<Grid Grid\.Column=""0"" ColumnSpacing=""6"">[\s\S]*?x:Name=""{lbl}""[\s\S]*?</Grid>");
            Check(rowMatch.Success, $"{lbl} must sit inside a Grid (not horizontal StackPanel) so TextTrimming works");
        }

        var circlesCfg = PresetCatalog.MakeMaterialConfig(MaterialId.LiquidGlass, LayoutMode.IndividualElements);
        var c2 = PreviewShapeLayoutHelper.ComputeFromDip(in circlesCfg, TaskbarEdge.Bottom, 520f, 260f, requestedAppCount: 2);
        var c5 = PreviewShapeLayoutHelper.ComputeFromDip(in circlesCfg, TaskbarEdge.Bottom, 520f, 260f, requestedAppCount: 5);
        Check(c2.AppOrbRects.Count == 2 && c5.AppOrbRects.Count == 5,
            $"Circles preview must honor requestedAppCount (got {c2.AppOrbRects.Count} and {c5.AppOrbRects.Count})");
        var cVertNative = PreviewShapeLayoutHelper.ComputeFromDip(in circlesCfg, TaskbarEdge.Left, 260f, 520f, requestedAppCount: null);
        Check(cVertNative.AppOrbRects.Count <= 3,
            $"Native vertical Circles preview must match glass_renderer desiredMax=3 (got {cVertNative.AppOrbRects.Count})");
        Check(appearanceCs.Contains("nativeCirclesFixedCount = !useFallback && mode == LayoutMode.IndividualElements", StringComparison.Ordinal) &&
              appearanceCs.Contains("StopPreviewPulseStoryboard()", StringComparison.Ordinal),
            "AppearancePage must sync native Circles icon count with D3D11 orbs and stop active pulse storyboard on Instant/disabled motion");
    }

    [STAThread]
    public static int Main()
    {
        string repoRoot = FindRepoRoot();
        TestReswParityAndHygiene(repoRoot);
        TestStringsServiceCultureSwitching();
        TestZeroCyrillicInSourceAndMaterialFirstUi(repoRoot);
        TestAbi19StructsAndMaterialCatalog();
        TestMotionWireMirrorLayouts();
        TestGpuDataAndPreviewContracts(repoRoot);
        TestMaterialFirstJsonFixturesParity(repoRoot);
        TestMaterialCardNonTruncationAndThumbnails(repoRoot);
        TestApplyMaterialAndLayoutSelection();
        TestLocalConfigCacheSchema4();
        TestUiHelpersPriorityAndBrandAssets(repoRoot);
        TestDiagnosticsExportDefaultAndOptInAndPrivacy(repoRoot);
        TestFix7PackagingContracts(repoRoot);
        TestConfigSerializationRoundTrip();
        TestRenderPreviewBridgeSafeExports(repoRoot);
        TestFix1StateRuleInheritance();
        TestFix1PartialStatesAndValidation();
        TestFix1AppStatePersistence();
        TestFix2IpcValidation();
        TestFix10SettingsResponsivenessAndAccessibility(repoRoot);
        TestRound13SettingsCraft(repoRoot);

        Console.WriteLine($"Roundly Settings Tests: {g_passed} passed, {g_failed} failed");
        return g_failed == 0 ? 0 : 1;
    }
}
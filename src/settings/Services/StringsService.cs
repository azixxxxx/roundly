using System.Collections.Concurrent;
using System.Globalization;
using System.Xml.Linq;
using Microsoft.Windows.ApplicationModel.Resources;

namespace Roundly.Settings.Services;

public static class StringsService
{
    private static readonly Lazy<ResourceLoader?> NativeLoader = new(TryCreateNativeLoader);
    private static readonly ConcurrentDictionary<string, IReadOnlyDictionary<string, string>> ReswCache = new(StringComparer.OrdinalIgnoreCase);

    /// <summary>
    /// Optional explicit UI culture override used in tests (e.g., "en-US" or "ru-RU").
    /// </summary>
    public static string? CultureOverride { get; set; }

    public static string ActiveLanguageTag
    {
        get
        {
            string? explicitCulture = CultureOverride;
            if (!string.IsNullOrWhiteSpace(explicitCulture))
            {
                return NormalizeLanguageTag(explicitCulture);
            }
            return NormalizeLanguageTag(CultureInfo.CurrentUICulture.Name);
        }
    }

    public static string Get(string key)
    {
        if (string.IsNullOrEmpty(key))
        {
            return string.Empty;
        }

        if (string.IsNullOrWhiteSpace(CultureOverride))
        {
            var loader = NativeLoader.Value;
            if (loader is not null)
            {
                try
                {
                    string lookup = key.Replace('.', '/');
                    string value = loader.GetString(lookup);
                    if (!string.IsNullOrEmpty(value))
                    {
                        return value;
                    }
                }
                catch
                {
                }
            }
        }

        return GetForCulture(key, ActiveLanguageTag);
    }

    public static string Format(string key, params object?[] args)
    {
        string pattern = Get(key);
        try
        {
            return string.Format(CultureInfo.CurrentCulture, pattern, args);
        }
        catch
        {
            return pattern;
        }
    }

    public static string GetForCulture(string key, string cultureName)
    {
        if (string.IsNullOrEmpty(key))
        {
            return string.Empty;
        }

        string normalized = NormalizeLanguageTag(cultureName);
        var map = GetReswDictionary(normalized);
        if (map.TryGetValue(key, out string? localized) && !string.IsNullOrEmpty(localized))
        {
            return localized;
        }

        if (!string.Equals(normalized, "en-US", StringComparison.OrdinalIgnoreCase))
        {
            var enMap = GetReswDictionary("en-US");
            if (enMap.TryGetValue(key, out string? fallback) && !string.IsNullOrEmpty(fallback))
            {
                return fallback;
            }
        }

        return key;
    }

    public static IReadOnlyDictionary<string, string> GetReswDictionary(string cultureName)
    {
        string normalized = NormalizeLanguageTag(cultureName);
        return ReswCache.GetOrAdd(normalized, LoadReswDictionaryFromDisk);
    }

    public static string NormalizeLanguageTag(string? cultureName)
    {
        if (string.IsNullOrWhiteSpace(cultureName))
        {
            return "en-US";
        }
        return cultureName.StartsWith("ru", StringComparison.OrdinalIgnoreCase) ? "ru-RU" : "en-US";
    }

    private static ResourceLoader? TryCreateNativeLoader()
    {
        try
        {
            return new ResourceLoader();
        }
        catch
        {
            return null;
        }
    }

    private static IReadOnlyDictionary<string, string> LoadReswDictionaryFromDisk(string normalizedCulture)
    {
        var dict = new Dictionary<string, string>(StringComparer.Ordinal);
        string? reswPath = ResolveReswFilePath(normalizedCulture);
        if (reswPath is null || !File.Exists(reswPath))
        {
            return dict;
        }

        try
        {
            XDocument doc = XDocument.Load(reswPath);
            if (doc.Root is null)
            {
                return dict;
            }

            foreach (XElement dataEl in doc.Root.Elements("data"))
            {
                string? name = dataEl.Attribute("name")?.Value;
                if (string.IsNullOrEmpty(name))
                {
                    continue;
                }
                string value = dataEl.Element("value")?.Value ?? string.Empty;
                dict[name] = value;
            }
        }
        catch
        {
        }

        return dict;
    }

    private static string? ResolveReswFilePath(string normalizedCulture)
    {
        string relPath = Path.Combine("Strings", normalizedCulture, "Resources.resw");
        string? probe = AppContext.BaseDirectory;
        for (int i = 0; i < 10 && !string.IsNullOrEmpty(probe); i++)
        {
            string candidate = Path.Combine(probe, relPath);
            if (File.Exists(candidate))
            {
                return candidate;
            }

            string settingsCandidate = Path.Combine(probe, "src", "settings", relPath);
            if (File.Exists(settingsCandidate))
            {
                return settingsCandidate;
            }

            probe = Directory.GetParent(probe)?.FullName;
        }
        return null;
    }
}

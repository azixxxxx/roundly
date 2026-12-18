using System.IO.Compression;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using Roundly.Settings.Interop;

namespace Roundly.Settings.Services;

public sealed class DiagnosticsExportOptions
{
    public bool IncludeCrashDumps { get; set; }
}

public sealed class DiagnosticsExportPaths
{
    public string RoundlyDataDir { get; init; } = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "Roundly");

    public string? ProfilesFilePath { get; init; }
}

public sealed record DiagnosticsExportResult(
    bool Success,
    string ZipPath,
    int FileCount,
    long TotalBytes,
    bool IncludedCrashDumps,
    string Message)
{
    public IReadOnlyList<string> Warnings { get; init; } = Array.Empty<string>();
}

public static partial class DiagnosticsExportService
{
    [GeneratedRegex(@"[A-Za-z]:[\\/]+Users[\\/]+[^\\/\r\n""']+", RegexOptions.IgnoreCase)]
    private static partial Regex WindowsUserProfileRegex();

    public static string GetDefaultDownloadsDirectory()
    {
        string userProfile = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        if (!string.IsNullOrWhiteSpace(userProfile))
        {
            string downloads = Path.Combine(userProfile, "Downloads");
            if (Directory.Exists(downloads))
            {
                return downloads;
            }
        }

        string docs = Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments);
        if (!string.IsNullOrWhiteSpace(docs))
        {
            return docs;
        }

        return Path.GetTempPath();
    }

    public static string BuildDefaultZipPath(string? directory = null, DateTimeOffset? utcNow = null)
    {
        string targetDir = string.IsNullOrWhiteSpace(directory) ? GetDefaultDownloadsDirectory() : directory;
        DateTimeOffset ts = utcNow ?? DateTimeOffset.UtcNow;
        string fileName = $"Roundly_Diagnostics_{ts:yyyyMMdd_HHmmss}.zip";
        return Path.Combine(targetDir, fileName);
    }

    public static string SanitizeForTelemetry(string? value)
    {
        if (string.IsNullOrEmpty(value))
        {
            return string.Empty;
        }

        string sanitized = value;
        string localAppData = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
        if (!string.IsNullOrEmpty(localAppData))
        {
            sanitized = sanitized.Replace(localAppData, "%LOCALAPPDATA%", StringComparison.OrdinalIgnoreCase);
        }

        string userProfile = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        if (!string.IsNullOrEmpty(userProfile))
        {
            sanitized = sanitized.Replace(userProfile, "%USERPROFILE%", StringComparison.OrdinalIgnoreCase);
        }

        sanitized = WindowsUserProfileRegex().Replace(sanitized, "%USERPROFILE%");
        sanitized = Regex.Replace(
            sanitized,
            @"(?i)\b(user(?:name)?|account(?:name)?)\s*[=:]\s*[^\s,;]+",
            "$1=<redacted>");
        if (Environment.UserName.Length >= 3)
        {
            sanitized = Regex.Replace(
                sanitized,
                $@"(?i)(?<![A-Za-z0-9_.-]){Regex.Escape(Environment.UserName)}(?![A-Za-z0-9_.-])",
                "<user>");
        }
        if (Environment.MachineName.Length >= 3)
        {
            sanitized = Regex.Replace(
                sanitized,
                $@"(?i)(?<![A-Za-z0-9_.-]){Regex.Escape(Environment.MachineName)}(?![A-Za-z0-9_.-])",
                "<machine>");
        }
        return sanitized;
    }

    internal static string SanitizeArchiveEntryName(string fileName)
    {
        string safeName = SanitizeForTelemetry(Path.GetFileName(fileName));
        if (Regex.IsMatch(safeName, @"^(?:roundlyd|roundly_render)\.log(?:\.[0-9]+)?$", RegexOptions.IgnoreCase))
        {
            return safeName;
        }
        string suffix = Regex.Match(safeName, @"(?:\.log(?:\.[0-9]+)?|\.dmp)$", RegexOptions.IgnoreCase).Value;
        string digest = Convert.ToHexString(
            System.Security.Cryptography.SHA256.HashData(Encoding.UTF8.GetBytes(fileName)))[..12];
        return "redacted_" + digest + suffix;
    }

    internal static string SanitizeArchiveText(string text) => SanitizeForTelemetry(text);

    public static async Task<DiagnosticsExportResult> ExportAsync(
        string outputZipPath,
        RoundlyConfigSnapshot config,
        RoundlyStatusSnapshot? status,
        bool daemonOnline,
        DiagnosticsExportOptions? options = null,
        DiagnosticsExportPaths? paths = null,
        CancellationToken cancellationToken = default)
    {
        options ??= new DiagnosticsExportOptions();
        paths ??= new DiagnosticsExportPaths();

        if (string.IsNullOrWhiteSpace(outputZipPath))
        {
            return new DiagnosticsExportResult(false, string.Empty, 0, 0, options.IncludeCrashDumps, StringsService.Get("Diag_ErrorEmptyOutput"));
        }

        try
        {
            return await Task.Run(() =>
                CreateArchive(outputZipPath, config, status, daemonOnline, options, paths, cancellationToken),
                cancellationToken).ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            return new DiagnosticsExportResult(
                false,
                outputZipPath,
                0,
                0,
                options.IncludeCrashDumps,
                SanitizeForTelemetry(ex.Message));
        }
    }

    private static DiagnosticsExportResult CreateArchive(
        string outputZipPath,
        RoundlyConfigSnapshot config,
        RoundlyStatusSnapshot? status,
        bool daemonOnline,
        DiagnosticsExportOptions options,
        DiagnosticsExportPaths paths,
        CancellationToken cancellationToken)
    {
        string fullOutputPath = Path.GetFullPath(outputZipPath);
        string? parentDir = Path.GetDirectoryName(fullOutputPath);
        if (!string.IsNullOrEmpty(parentDir))
        {
            Directory.CreateDirectory(parentDir);
        }

        var includedEntries = new List<string>();
        var warnings = new List<string>();
        string tempZipPath = fullOutputPath + "." + Guid.NewGuid().ToString("N") + ".tmp";

        try
        {
            cancellationToken.ThrowIfCancellationRequested();
            using (var zipStream = new FileStream(tempZipPath, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            using (var archive = new ZipArchive(zipStream, ZipArchiveMode.Create, leaveOpen: false))
            {
                string configPath = Path.Combine(paths.RoundlyDataDir, "config.json");
                TryAddFile(archive, configPath, "config.json", includedEntries, warnings, cancellationToken);

                string logsDir = Path.Combine(paths.RoundlyDataDir, "logs");
                if (Directory.Exists(logsDir))
                {
                    foreach (string logFile in Directory.EnumerateFiles(logsDir, "*.log*", SearchOption.TopDirectoryOnly))
                    {
                        cancellationToken.ThrowIfCancellationRequested();
                        string entryName = "logs/" + SanitizeArchiveEntryName(Path.GetFileName(logFile));
                        TryAddFile(archive, logFile, entryName, includedEntries, warnings, cancellationToken);
                    }
                }

                string? profilesPath = ResolveProfilesPath(paths.ProfilesFilePath);
                if (!string.IsNullOrEmpty(profilesPath))
                {
                    TryAddFile(archive, profilesPath, "profiles/win11_profiles.json", includedEntries, warnings, cancellationToken);
                }

                if (options.IncludeCrashDumps)
                {
                    string dumpsDir = Path.Combine(paths.RoundlyDataDir, "dumps");
                    if (Directory.Exists(dumpsDir))
                    {
                        foreach (string dumpFile in Directory.EnumerateFiles(dumpsDir, "*.dmp", SearchOption.TopDirectoryOnly))
                        {
                            cancellationToken.ThrowIfCancellationRequested();
                            string entryName = "dumps/" + SanitizeArchiveEntryName(Path.GetFileName(dumpFile));
                            TryAddFile(archive, dumpFile, entryName, includedEntries, warnings, cancellationToken, sanitizeText: false);
                        }
                    }
                }

                includedEntries.Add("diagnostics_summary.json");
                WriteSummaryEntry(archive, config, status, daemonOnline, options.IncludeCrashDumps, includedEntries, warnings);
            }

            // Replace the previous export only after the new archive is complete.
            File.Move(tempZipPath, fullOutputPath, overwrite: true);
            var info = new FileInfo(fullOutputPath);
            return new DiagnosticsExportResult(
                true,
                fullOutputPath,
                includedEntries.Count,
                info.Length,
                options.IncludeCrashDumps,
                fullOutputPath)
            {
                Warnings = warnings.ToArray()
            };
        }
        catch
        {
            try
            {
                if (File.Exists(tempZipPath))
                {
                    File.Delete(tempZipPath);
                }
            }
            catch
            {
            }
            throw;
        }
    }

    private static void TryAddFile(
        ZipArchive archive,
        string sourcePath,
        string entryName,
        List<string> includedEntries,
        List<string> warnings,
        CancellationToken cancellationToken,
        bool sanitizeText = true)
    {
        cancellationToken.ThrowIfCancellationRequested();
        if (!File.Exists(sourcePath))
        {
            return;
        }

        try
        {
            using var src = new FileStream(sourcePath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            byte[]? textBytes = null;
            if (sanitizeText)
            {
                using var reader = new StreamReader(src, Encoding.UTF8, detectEncodingFromByteOrderMarks: true);
                textBytes = Encoding.UTF8.GetBytes(SanitizeArchiveText(reader.ReadToEnd()));
            }
            var entry = archive.CreateEntry(entryName, CompressionLevel.Optimal);
            using Stream dst = entry.Open();
            if (textBytes is not null)
            {
                dst.Write(textBytes, 0, textBytes.Length);
            }
            else
            {
                src.CopyTo(dst);
            }
            includedEntries.Add(entryName);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or OperationCanceledException)
        {
            if (ex is OperationCanceledException)
            {
                throw;
            }
            warnings.Add(entryName + ": " + SanitizeForTelemetry(ex.Message));
        }
    }

    private static void WriteSummaryEntry(
        ZipArchive archive,
        RoundlyConfigSnapshot config,
        RoundlyStatusSnapshot? status,
        bool daemonOnline,
        bool includeCrashDumps,
        IReadOnlyList<string> includedEntries,
        IReadOnlyList<string> warnings)
    {
        var entry = archive.CreateEntry("diagnostics_summary.json", CompressionLevel.Optimal);
        using Stream stream = entry.Open();
        using var writer = new Utf8JsonWriter(stream, new JsonWriterOptions { Indented = true });

        writer.WriteStartObject();
        writer.WriteString("exportedAtUtc", DateTimeOffset.UtcNow.ToString("O"));
        writer.WriteString("appVersion", typeof(DiagnosticsExportService).Assembly.GetName().Version?.ToString() ?? "1.2.0.0");
        writer.WriteString("osVersion", Environment.OSVersion.VersionString);
        writer.WriteString("osArchitecture", RuntimeInformation.OSArchitecture.ToString());
        writer.WriteString("processArchitecture", RuntimeInformation.ProcessArchitecture.ToString());
        writer.WriteString("uiCulture", StringsService.ActiveLanguageTag);
        writer.WriteBoolean("isPackaged", StartupRegistrationService.IsPackagedApp());
        writer.WriteBoolean("daemonOnline", daemonOnline);
        writer.WriteBoolean("includeCrashDumps", includeCrashDumps);

        writer.WriteStartObject("status");
        if (status.HasValue)
        {
            RoundlyStatusSnapshot st = status.Value;
            writer.WriteBoolean("available", true);
            writer.WriteNumber("daemonPid", st.DaemonPid);
            writer.WriteNumber("explorerPid", st.ExplorerPid);
            writer.WriteBoolean("tapAttached", st.TapAttached != 0);
            writer.WriteBoolean("safeModeActive", st.SafeModeActive != 0);
            writer.WriteBoolean("conflictDetected", st.ConflictDetected != 0);
            writer.WriteString("conflictName", SanitizeForTelemetry(st.GetConflictNameString()));
            writer.WriteString("osBuild", SanitizeForTelemetry(st.GetOsBuildString()));
            writer.WriteString("activeState", ((DynamicStateId)st.ActiveState).ToString());
            writer.WriteString("activeRenderTier", ((RenderTier)st.ActiveRenderTier).ToString());
            writer.WriteNumber("appliedRevision", st.AppliedRevision);
            writer.WriteString("taskbarEdge", ((TaskbarEdge)st.TaskbarEdge).ToString());
            writer.WriteNumber("lastRenderGpuMs", st.LastRenderGpuMs);
            writer.WriteBoolean("liveWallpaperDetected", st.LiveWallpaperDetected != 0);
        }
        else
        {
            writer.WriteBoolean("available", false);
        }
        writer.WriteEndObject();

        writer.WriteStartObject("configSummary");
        writer.WriteNumber("protocolVersion", config.ProtocolVersion);
        writer.WriteNumber("revision", config.Revision);
        writer.WriteBoolean("enabled", config.Enabled != 0);
        writer.WriteNumber("activePresetIndex", config.ActivePresetIndex);
        writer.WriteString("baseMaterialKind", ((MaterialKind)config.BaseMaterial.Material).ToString());
        writer.WriteString("basePreferredTier", ((RenderTier)config.BaseMaterial.PreferredTier).ToString());
        writer.WriteString("baseLayoutMode", ((LayoutMode)config.BaseLayout.Mode).ToString());
        writer.WriteBoolean("clickThroughBetweenIslands", config.BaseLayout.ClickThroughBetweenIslands != 0);
        writer.WriteBoolean("clickThroughBetweenIcons", config.BaseLayout.ClickThroughBetweenIcons != 0);
        writer.WriteBoolean("fittsEdgeExtend", config.BaseLayout.FittsEdgeExtend != 0);
        writer.WriteBoolean("styleTrayOverflow", config.BaseLayout.StyleTrayOverflow != 0);
        writer.WriteEndObject();

        writer.WriteStartArray("includedEntries");
        foreach (string item in includedEntries)
        {
            writer.WriteStringValue(item);
        }
        writer.WriteEndArray();

        writer.WriteStartArray("skippedEntries");
        foreach (string warning in warnings)
        {
            writer.WriteStringValue(SanitizeForTelemetry(warning));
        }
        writer.WriteEndArray();

        writer.WriteEndObject();
        writer.Flush();
    }

    private static string? ResolveProfilesPath(string? overridePath)
    {
        if (!string.IsNullOrWhiteSpace(overridePath) && File.Exists(overridePath))
        {
            return overridePath;
        }

        string? probe = AppContext.BaseDirectory;
        for (int i = 0; i < 6 && !string.IsNullOrEmpty(probe); i++)
        {
            string direct = Path.Combine(probe, "profiles", "win11_profiles.json");
            if (File.Exists(direct))
            {
                return direct;
            }
            probe = Directory.GetParent(probe)?.FullName;
        }

        return null;
    }
}

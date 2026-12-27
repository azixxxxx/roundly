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
    internal const int MaxTextFileBytes = 4 * 1024 * 1024;
    internal const long MaxBinaryFileBytes = 64L * 1024 * 1024;
    internal const string CrashDumpsPrivacyNoteText =
        "Binary crash dumps (.dmp) cannot be automatically scrubbed for personal data (PII) and may contain process memory.";

    [GeneratedRegex(@"[A-Za-z]:[\\/]+Users[\\/]+[^\\/\r\n""']+", RegexOptions.IgnoreCase)]
    private static partial Regex WindowsUserProfileRegex();

    [GeneratedRegex(@"\\\\\\\\[A-Za-z0-9._-]+\\{2,4}[^\\/\r\n""'\s]+(?:\\{2,4}[^\\/\r\n""'\s]*)*", RegexOptions.IgnoreCase)]
    private static partial Regex JsonEscapedUncPathRegex();

    [GeneratedRegex(@"(?<!\\)\\\\[A-Za-z0-9._-]+\\[^\\/\r\n""'\s]+(?:\\[^\\/\r\n""'\s]*)*", RegexOptions.IgnoreCase)]
    private static partial Regex UncPathRegex();

    [GeneratedRegex(@"(?i)\b(user(?:name)?|account(?:name)?|host(?:name)?|computer(?:name)?|machine(?:name)?)\s*[=:]\s*[^\s,;""']+")]
    private static partial Regex KeyValueIdentityRegex();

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
        string fileName = $"Roundly_Diagnostics_{ts:yyyyMMdd_HHmmss_fff}.zip";
        return Path.Combine(targetDir, fileName);
    }

    public static string SanitizeForTelemetry(string? value)
        => SanitizeForTelemetry(
            value,
            Environment.UserName,
            Environment.MachineName,
            Environment.GetFolderPath(Environment.SpecialFolder.UserProfile),
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData));

    internal static string SanitizeForTelemetry(
        string? value,
        string? userName,
        string? machineName,
        string? userProfile = null,
        string? localAppData = null)
    {
        if (string.IsNullOrEmpty(value))
        {
            return string.Empty;
        }

        string sanitized = value;
        if (!string.IsNullOrEmpty(localAppData))
        {
            sanitized = sanitized.Replace(localAppData, "%LOCALAPPDATA%", StringComparison.OrdinalIgnoreCase);
            string escapedLocal = localAppData.Replace("\\", "\\\\", StringComparison.Ordinal);
            if (!string.Equals(escapedLocal, localAppData, StringComparison.Ordinal))
            {
                sanitized = sanitized.Replace(escapedLocal, "%LOCALAPPDATA%", StringComparison.OrdinalIgnoreCase);
            }
            string slashLocal = localAppData.Replace('\\', '/');
            if (!string.Equals(slashLocal, localAppData, StringComparison.Ordinal))
            {
                sanitized = sanitized.Replace(slashLocal, "%LOCALAPPDATA%", StringComparison.OrdinalIgnoreCase);
            }
        }

        if (!string.IsNullOrEmpty(userProfile))
        {
            sanitized = sanitized.Replace(userProfile, "%USERPROFILE%", StringComparison.OrdinalIgnoreCase);
            string escapedProfile = userProfile.Replace("\\", "\\\\", StringComparison.Ordinal);
            if (!string.Equals(escapedProfile, userProfile, StringComparison.Ordinal))
            {
                sanitized = sanitized.Replace(escapedProfile, "%USERPROFILE%", StringComparison.OrdinalIgnoreCase);
            }
            string slashProfile = userProfile.Replace('\\', '/');
            if (!string.Equals(slashProfile, userProfile, StringComparison.Ordinal))
            {
                sanitized = sanitized.Replace(slashProfile, "%USERPROFILE%", StringComparison.OrdinalIgnoreCase);
            }
        }

        sanitized = WindowsUserProfileRegex().Replace(sanitized, "%USERPROFILE%");
        sanitized = JsonEscapedUncPathRegex().Replace(sanitized, @"\\\\<host>\\<share>");
        sanitized = UncPathRegex().Replace(sanitized, @"\\<host>\<share>");
        sanitized = KeyValueIdentityRegex().Replace(sanitized, "$1=<redacted>");
        sanitized = RedactIdentifierToken(sanitized, userName, "<user>");
        sanitized = RedactIdentifierToken(sanitized, machineName, "<machine>");
        return sanitized;
    }

    private static string RedactIdentifierToken(string input, string? token, string replacement)
    {
        if (string.IsNullOrEmpty(token))
        {
            return input;
        }

        string escaped = Regex.Escape(token);
        if (token.Length == 1 && char.IsDigit(token[0]))
        {
            // Avoid corrupting standalone JSON numbers when a 1-char identifier is a digit.
            return Regex.Replace(
                input,
                $@"(?i)([\\/=@:])({escaped})(?=[\\/\s,;""']|$)",
                $"$1{replacement}");
        }

        return Regex.Replace(
            input,
            $@"(?i)(?<![A-Za-z0-9_.\p{{L}}-]){escaped}(?![A-Za-z0-9_.\p{{L}}-])",
            replacement);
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
                    try
                    {
                        foreach (string logFile in Directory.EnumerateFiles(logsDir, "*.log*", SearchOption.TopDirectoryOnly))
                        {
                            cancellationToken.ThrowIfCancellationRequested();
                            string entryName = "logs/" + SanitizeArchiveEntryName(Path.GetFileName(logFile));
                            TryAddFile(archive, logFile, entryName, includedEntries, warnings, cancellationToken);
                        }
                    }
                    catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
                    {
                        warnings.Add("logs/: " + SanitizeForTelemetry(ex.Message));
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
                        try
                        {
                            foreach (string dumpFile in Directory.EnumerateFiles(dumpsDir, "*.dmp", SearchOption.TopDirectoryOnly))
                            {
                                cancellationToken.ThrowIfCancellationRequested();
                                string entryName = "dumps/" + SanitizeArchiveEntryName(Path.GetFileName(dumpFile));
                                TryAddFile(archive, dumpFile, entryName, includedEntries, warnings, cancellationToken, sanitizeText: false);
                            }
                        }
                        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
                        {
                            warnings.Add("dumps/: " + SanitizeForTelemetry(ex.Message));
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
            var entry = archive.CreateEntry(entryName, CompressionLevel.Optimal);
            using Stream dst = entry.Open();
            if (sanitizeText)
            {
                bool truncated = CopySanitizedTextBounded(src, dst, MaxTextFileBytes, cancellationToken);
                if (truncated)
                {
                    warnings.Add($"{entryName}: truncated after {MaxTextFileBytes} bytes");
                }
            }
            else
            {
                bool truncated = CopyBinaryBounded(src, dst, MaxBinaryFileBytes, cancellationToken);
                if (truncated)
                {
                    warnings.Add($"{entryName}: truncated after {MaxBinaryFileBytes} bytes");
                }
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

    private static bool CopySanitizedTextBounded(
        Stream src,
        Stream dst,
        int maxBytes,
        CancellationToken cancellationToken)
    {
        using var reader = new StreamReader(src, Encoding.UTF8, detectEncodingFromByteOrderMarks: true, bufferSize: 16384, leaveOpen: true);
        using var writer = new StreamWriter(dst, new UTF8Encoding(encoderShouldEmitUTF8Identifier: false), bufferSize: 16384, leaveOpen: true);

        int writtenBytes = 0;
        bool truncated = false;
        var lineBuf = new StringBuilder(256);
        char[] chunk = new char[4096];

        while (true)
        {
            cancellationToken.ThrowIfCancellationRequested();
            int read = reader.Read(chunk, 0, chunk.Length);
            if (read <= 0)
            {
                break;
            }

            for (int i = 0; i < read; i++)
            {
                char ch = chunk[i];
                lineBuf.Append(ch);
                if (ch == '\n' || lineBuf.Length >= 8192)
                {
                    if (!WriteSanitizedSegment(writer, lineBuf.ToString(), maxBytes, ref writtenBytes))
                    {
                        truncated = true;
                        break;
                    }
                    lineBuf.Clear();
                }
            }

            if (truncated)
            {
                break;
            }
        }

        if (!truncated && lineBuf.Length > 0)
        {
            if (!WriteSanitizedSegment(writer, lineBuf.ToString(), maxBytes, ref writtenBytes))
            {
                truncated = true;
            }
        }

        if (truncated)
        {
            writer.Write("\n... [truncated for size cap] ...\n");
        }
        writer.Flush();
        return truncated;
    }

    private static bool WriteSanitizedSegment(StreamWriter writer, string segment, int maxBytes, ref int writtenBytes)
    {
        string clean = SanitizeArchiveText(segment);
        int segBytes = Encoding.UTF8.GetByteCount(clean);
        if (writtenBytes + segBytes > maxBytes)
        {
            int remaining = maxBytes - writtenBytes;
            if (remaining > 0)
            {
                byte[] utf8 = Encoding.UTF8.GetBytes(clean);
                int cut = Math.Min(remaining, utf8.Length);
                while (cut > 0 && (utf8[cut - 1] & 0xC0) == 0x80)
                {
                    cut--;
                }
                if (cut > 0)
                {
                    writer.Write(Encoding.UTF8.GetString(utf8, 0, cut));
                    writtenBytes += cut;
                }
            }
            return false;
        }
        writer.Write(clean);
        writtenBytes += segBytes;
        return true;
    }

    private static bool CopyBinaryBounded(
        Stream src,
        Stream dst,
        long maxBytes,
        CancellationToken cancellationToken)
    {
        byte[] buffer = new byte[65536];
        long remaining = maxBytes;
        while (remaining > 0)
        {
            cancellationToken.ThrowIfCancellationRequested();
            int toRead = (int)Math.Min(buffer.Length, remaining);
            int read = src.Read(buffer, 0, toRead);
            if (read <= 0)
            {
                return false;
            }
            dst.Write(buffer, 0, read);
            remaining -= read;
        }
        return src.Read(buffer, 0, 1) > 0;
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
        writer.WriteString("appVersion", typeof(DiagnosticsExportService).Assembly.GetName().Version?.ToString() ?? "1.3.0.0");
        writer.WriteString("osVersion", Environment.OSVersion.VersionString);
        writer.WriteString("osArchitecture", RuntimeInformation.OSArchitecture.ToString());
        writer.WriteString("processArchitecture", RuntimeInformation.ProcessArchitecture.ToString());
        writer.WriteString("uiCulture", StringsService.ActiveLanguageTag);
        writer.WriteBoolean("isPackaged", StartupRegistrationService.IsPackagedApp());
        writer.WriteBoolean("daemonOnline", daemonOnline);
        writer.WriteBoolean("includeCrashDumps", includeCrashDumps);
        if (includeCrashDumps)
        {
            writer.WriteBoolean("crashDumpsScrubbed", false);
            writer.WriteString("crashDumpsPrivacyNote", CrashDumpsPrivacyNoteText);
        }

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

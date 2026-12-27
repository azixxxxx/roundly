using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;

namespace Roundly.Settings.Services;

public sealed class GlassMaterialDto
{
    public uint Material { get; set; }
    public uint PreferredTier { get; set; }
    public float Refraction { get; set; }
    public float EdgeWidth { get; set; }
    public float Dispersion { get; set; }
    public float Blur { get; set; }
    public float Saturation { get; set; }
    public float SmoothK { get; set; }
    public float TintR { get; set; }
    public float TintG { get; set; }
    public float TintB { get; set; }
    public float TintOpacity { get; set; }
    public float RimDarkening { get; set; }
    public float SpecularIntensity { get; set; }
    public float SpecularSharpness { get; set; }
    public float Fresnel { get; set; }
    public float LightDirX { get; set; }
    public float LightDirY { get; set; }
    public uint AeroReflections { get; set; }

    public static GlassMaterialDto FromNative(in GlassMaterialParams m) => new()
    {
        Material = m.Material,
        PreferredTier = m.PreferredTier,
        Refraction = m.Refraction,
        EdgeWidth = m.EdgeWidth,
        Dispersion = m.Dispersion,
        Blur = m.Blur,
        Saturation = m.Saturation,
        SmoothK = m.SmoothK,
        TintR = m.TintR,
        TintG = m.TintG,
        TintB = m.TintB,
        TintOpacity = m.TintOpacity,
        RimDarkening = m.RimDarkening,
        SpecularIntensity = m.SpecularIntensity,
        SpecularSharpness = m.SpecularSharpness,
        Fresnel = m.Fresnel,
        LightDirX = m.LightDirX,
        LightDirY = m.LightDirY,
        AeroReflections = m.AeroReflections
    };

    public GlassMaterialParams ToNative() => new()
    {
        Material = Material,
        PreferredTier = PreferredTier,
        Refraction = Refraction,
        EdgeWidth = EdgeWidth,
        Dispersion = Dispersion,
        Blur = Blur,
        Saturation = Saturation,
        SmoothK = SmoothK,
        TintR = TintR,
        TintG = TintG,
        TintB = TintB,
        TintOpacity = TintOpacity,
        RimDarkening = RimDarkening,
        SpecularIntensity = SpecularIntensity,
        SpecularSharpness = SpecularSharpness,
        Fresnel = Fresnel,
        LightDirX = LightDirX,
        LightDirY = LightDirY,
        AeroReflections = AeroReflections
    };
}

public sealed class ElementStyleDto
{
    public uint Shape { get; set; }
    public float CornerRadius { get; set; }
    public float SquircleExp { get; set; }
    public float Padding { get; set; }
    public float Margin { get; set; }
    public uint ShowOwnBackdrop { get; set; }

    public static ElementStyleDto FromNative(in ElementStyleParams e) => new()
    {
        Shape = e.Shape,
        CornerRadius = e.CornerRadius,
        SquircleExp = e.SquircleExp,
        Padding = e.Padding,
        Margin = e.Margin,
        ShowOwnBackdrop = e.ShowOwnBackdrop
    };

    public ElementStyleParams ToNative() => new()
    {
        Shape = Shape,
        CornerRadius = CornerRadius,
        SquircleExp = SquircleExp,
        Padding = Padding,
        Margin = Margin,
        ShowOwnBackdrop = ShowOwnBackdrop
    };
}

public sealed class LayoutGeometryDto
{
    public uint Mode { get; set; }
    public uint SizeMode { get; set; }
    public float CustomThicknessPx { get; set; }
    public float OuterMarginEdge { get; set; }
    public float OuterMarginEnds { get; set; }
    public float IslandGap { get; set; }
    public float CapsuleCornerRadius { get; set; }
    public float SquircleExp { get; set; }
    public uint ClickThroughBetweenIslands { get; set; }
    public uint ClickThroughBetweenIcons { get; set; }
    public uint FittsEdgeExtend { get; set; }
    public uint StyleTrayOverflow { get; set; }
    public ElementStyleDto StartButton { get; set; } = new();
    public ElementStyleDto AppButtons { get; set; } = new();
    public ElementStyleDto TrayArea { get; set; } = new();
    public ElementStyleDto NotificationArea { get; set; } = new();

    public static LayoutGeometryDto FromNative(in LayoutGeometryParams l) => new()
    {
        Mode = l.Mode,
        SizeMode = l.SizeMode,
        CustomThicknessPx = l.CustomThicknessPx,
        OuterMarginEdge = l.OuterMarginEdge,
        OuterMarginEnds = l.OuterMarginEnds,
        IslandGap = l.IslandGap,
        CapsuleCornerRadius = l.CapsuleCornerRadius,
        SquircleExp = l.SquircleExp,
        ClickThroughBetweenIslands = l.ClickThroughBetweenIslands,
        ClickThroughBetweenIcons = l.ClickThroughBetweenIcons,
        FittsEdgeExtend = l.FittsEdgeExtend,
        StyleTrayOverflow = l.StyleTrayOverflow,
        StartButton = ElementStyleDto.FromNative(in l.StartButton),
        AppButtons = ElementStyleDto.FromNative(in l.AppButtons),
        TrayArea = ElementStyleDto.FromNative(in l.TrayArea),
        NotificationArea = ElementStyleDto.FromNative(in l.NotificationArea)
    };

    public LayoutGeometryParams ToNative() => new()
    {
        Mode = Mode,
        SizeMode = SizeMode,
        CustomThicknessPx = CustomThicknessPx,
        OuterMarginEdge = OuterMarginEdge,
        OuterMarginEnds = OuterMarginEnds,
        IslandGap = IslandGap,
        CapsuleCornerRadius = CapsuleCornerRadius,
        SquircleExp = SquircleExp,
        ClickThroughBetweenIslands = ClickThroughBetweenIslands,
        ClickThroughBetweenIcons = ClickThroughBetweenIcons,
        FittsEdgeExtend = FittsEdgeExtend,
        StyleTrayOverflow = StyleTrayOverflow,
        StartButton = StartButton.ToNative(),
        AppButtons = AppButtons.ToNative(),
        TrayArea = TrayArea.ToNative(),
        NotificationArea = NotificationArea.ToNative()
    };
}

public sealed class StateRuleOverrideDto
{
    public uint Enabled { get; set; }
    public GlassMaterialDto Material { get; set; } = new();
    public LayoutGeometryDto Layout { get; set; } = new();

    public static StateRuleOverrideDto FromNative(in StateRuleOverride s) => new()
    {
        Enabled = s.Enabled,
        Material = GlassMaterialDto.FromNative(in s.Material),
        Layout = LayoutGeometryDto.FromNative(in s.Layout)
    };

    public StateRuleOverride ToNative() => new()
    {
        Enabled = Enabled,
        Material = Material.ToNative(),
        Layout = Layout.ToNative()
    };
}

public sealed class RoundlyConfigDto
{
    public uint ProtocolVersion { get; set; } = RoundlyProtocol.ProtocolVersion;
    public uint Revision { get; set; }
    public uint Enabled { get; set; } = 1;
    public uint ActivePresetIndex { get; set; }
    public GlassMaterialDto BaseMaterial { get; set; } = new();
    public LayoutGeometryDto BaseLayout { get; set; } = new();
    public List<StateRuleOverrideDto> States { get; set; } = new(RoundlyProtocol.DynamicStateCount);

    public static RoundlyConfigDto FromNative(in RoundlyConfigSnapshot cfg)
    {
        var dto = new RoundlyConfigDto
        {
            ProtocolVersion = cfg.ProtocolVersion,
            Revision = cfg.Revision,
            Enabled = cfg.Enabled,
            ActivePresetIndex = cfg.ActivePresetIndex,
            BaseMaterial = GlassMaterialDto.FromNative(in cfg.BaseMaterial),
            BaseLayout = LayoutGeometryDto.FromNative(in cfg.BaseLayout),
            States = new List<StateRuleOverrideDto>(RoundlyProtocol.DynamicStateCount)
        };
        for (int i = 0; i < RoundlyProtocol.DynamicStateCount; i++)
        {
            var st = cfg.GetState((DynamicStateId)i);
            dto.States.Add(StateRuleOverrideDto.FromNative(in st));
        }
        return dto;
    }

    public RoundlyConfigSnapshot ToNative()
    {
        var cfg = new RoundlyConfigSnapshot
        {
            ProtocolVersion = ProtocolVersion == 0 ? RoundlyProtocol.ProtocolVersion : ProtocolVersion,
            Revision = Revision,
            Enabled = Enabled,
            ActivePresetIndex = ActivePresetIndex,
            BaseMaterial = BaseMaterial.ToNative(),
            BaseLayout = BaseLayout.ToNative()
        };
        StateRuleOverride[] defaults = PresetCatalog.MakeDefaultStates(in cfg.BaseMaterial, in cfg.BaseLayout);
        int count = States == null ? 0 : Math.Min(States.Count, RoundlyProtocol.DynamicStateCount);
        for (int i = 0; i < RoundlyProtocol.DynamicStateCount; i++)
        {
            if (i < count && States![i] != null)
            {
                var st = States[i].ToNative();
                cfg.SetState((DynamicStateId)i, in st);
            }
            else
            {
                StateRuleOverride st = defaults[i];
                cfg.SetState((DynamicStateId)i, in st);
            }
        }
        return cfg;
    }
}

[JsonSourceGenerationOptions(WriteIndented = true, PropertyNamingPolicy = JsonKnownNamingPolicy.CamelCase)]
[JsonSerializable(typeof(RoundlyConfigDto))]
internal sealed partial class RoundlyJsonContext : JsonSerializerContext
{
}

public static class RoundlyConfigValidator
{
    private static bool InRange(float v, float lo, float hi)
        => float.IsFinite(v) && v >= lo && v <= hi;

    private static bool IsValidMaterial(in GlassMaterialParams m)
    {
        if (m.Material > (uint)MaterialKind.Aero7) return false;
        if (m.PreferredTier > (uint)RenderTier.T3_LiveExact) return false;
        return InRange(m.Refraction, 0f, 64f) &&
               InRange(m.EdgeWidth, 0f, 128f) &&
               InRange(m.Dispersion, 0f, 64f) &&
               InRange(m.Blur, 0f, 128f) &&
               InRange(m.Saturation, 0f, 8f) &&
               InRange(m.SmoothK, 0f, 64f) &&
               InRange(m.TintR, 0f, 1f) &&
               InRange(m.TintG, 0f, 1f) &&
               InRange(m.TintB, 0f, 1f) &&
               InRange(m.TintOpacity, 0f, 1f) &&
               InRange(m.RimDarkening, 0f, 1f) &&
               InRange(m.SpecularIntensity, 0f, 4f) &&
               InRange(m.SpecularSharpness, 0f, 256f) &&
               InRange(m.Fresnel, 0f, 8f) &&
               InRange(m.LightDirX, -1f, 1f) &&
               InRange(m.LightDirY, -1f, 1f);
    }

    private static bool IsValidElement(in ElementStyleParams e)
        => e.Shape <= (uint)ElementShapeKind.Capsule &&
           InRange(e.CornerRadius, 0f, 2048f) &&
           InRange(e.SquircleExp, 0f, 16f) &&
           InRange(e.Padding, 0f, 128f) &&
           InRange(e.Margin, 0f, 128f) &&
           e.ShowOwnBackdrop <= 1u;

    private static bool IsValidLayout(in LayoutGeometryParams l)
        => l.Mode <= (uint)LayoutMode.IndividualElements &&
           l.SizeMode <= (uint)TaskbarSizeMode.Custom &&
           InRange(l.CustomThicknessPx, 0f, 512f) &&
           InRange(l.OuterMarginEdge, 0f, 256f) &&
           InRange(l.OuterMarginEnds, 0f, 512f) &&
           InRange(l.IslandGap, 0f, 256f) &&
           InRange(l.CapsuleCornerRadius, 0f, 2048f) &&
           InRange(l.SquircleExp, 0f, 16f) &&
           l.ClickThroughBetweenIslands <= 1u &&
           l.ClickThroughBetweenIcons <= 1u &&
           l.FittsEdgeExtend <= 1u &&
           l.StyleTrayOverflow <= 1u &&
           IsValidElement(in l.StartButton) &&
           IsValidElement(in l.AppButtons) &&
           IsValidElement(in l.TrayArea) &&
           IsValidElement(in l.NotificationArea);

    public static bool IsValid(in RoundlyConfigSnapshot cfg)
    {
        if (cfg.ProtocolVersion != RoundlyProtocol.ProtocolVersion) return false;
        if (cfg.Enabled > 1u) return false;
        uint schema = PresetCodec.GetSchema(cfg.ActivePresetIndex);
        if (schema <= PresetCodec.PresetSchemaV4)
        {
            DecodedMaterialCode decoded = PresetCodec.DecodeMaterialCode(cfg.ActivePresetIndex);
            if (!decoded.Valid) return false;
            if (schema == PresetCodec.PresetSchemaLegacy && cfg.ActivePresetIndex > 7u) return false;
            if ((schema == PresetCodec.PresetSchemaV1 || schema == PresetCodec.PresetSchemaV2) &&
                (cfg.ActivePresetIndex & PresetCodec.PresetThemeIdMask) == PresetCodec.ReservedRemovedAeroThemeId)
            {
                return false;
            }
        }
        if (!IsValidMaterial(in cfg.BaseMaterial)) return false;
        if (!IsValidLayout(in cfg.BaseLayout)) return false;
        for (int i = 0; i < RoundlyProtocol.DynamicStateCount; i++)
        {
            StateRuleOverride st = cfg.GetState((DynamicStateId)i);
            if (st.Enabled > 1u) return false;
            if (!IsValidMaterial(in st.Material)) return false;
            if (!IsValidLayout(in st.Layout)) return false;
        }
        return true;
    }
}

public static class LocalConfigCache
{
    public const string PreSchema4BackupSuffix = ".bak-pre-schema4";

    public static string CacheFilePath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "Roundly",
        "settings_ui_cache.json");

    public static string PreSchema4BackupFilePath => CacheFilePath + PreSchema4BackupSuffix;

    public static string MainDaemonConfigPath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "Roundly",
        "config.json");

    public static RoundlyConfigSnapshot? TryLoad()
        => TryLoad(MainDaemonConfigPath, CacheFilePath);

    public static RoundlyConfigSnapshot? TryLoad(string mainConfigPath, string cachePath)
    {
        RoundlyConfigSnapshot? mainCfg = TryLoadFile(mainConfigPath);
        RoundlyConfigSnapshot? cacheCfg = TryLoadFile(cachePath);
        if (mainCfg.HasValue && cacheCfg.HasValue)
        {
            // K03: prefer the newer unconfirmed UI edit over a stale main config.
            return cacheCfg.Value.Revision > mainCfg.Value.Revision ? cacheCfg : mainCfg;
        }
        return mainCfg ?? cacheCfg;
    }

    private static RoundlyConfigSnapshot? TryLoadFile(string path)
    {
        try
        {
            if (string.IsNullOrWhiteSpace(path) || !File.Exists(path))
            {
                return null;
            }
            string json = File.ReadAllText(path);
            var dto = JsonSerializer.Deserialize(json, RoundlyJsonContext.Default.RoundlyConfigDto);
            if (dto == null)
            {
                return null;
            }
            RoundlyConfigSnapshot cfg = dto.ToNative();
            if (PresetCodec.GetSchema(cfg.ActivePresetIndex) <= PresetCodec.PresetSchemaV4)
            {
                PresetCatalog.MigrateConfigSnapshot(ref cfg);
            }
            cfg.ProtocolVersion = RoundlyProtocol.ProtocolVersion;
            if (!RoundlyConfigValidator.IsValid(in cfg))
            {
                return null;
            }
            return cfg;
        }
        catch
        {
            // Fall back to secondary cache or material defaults
            return null;
        }
    }

    public static void TrySave(in RoundlyConfigSnapshot cfg, bool syncMainConfig = false)
        => TrySave(in cfg, CacheFilePath, syncMainConfig ? MainDaemonConfigPath : null);

    public static void TrySave(in RoundlyConfigSnapshot cfg, string cachePath, string? mainConfigPath = null)
    {
        try
        {
            uint targetSchema = PresetCodec.GetSchema(cfg.ActivePresetIndex);
            if (targetSchema > PresetCodec.PresetSchemaV4)
            {
                return;
            }
            if (!RoundlyConfigValidator.IsValid(in cfg))
            {
                return;
            }

            var dto = RoundlyConfigDto.FromNative(in cfg);
            string json = JsonSerializer.Serialize(dto, RoundlyJsonContext.Default.RoundlyConfigDto);

            if (!string.IsNullOrWhiteSpace(cachePath))
            {
                WriteFileWithSchema4Guard(cachePath, json, targetSchema);
            }

            if (!string.IsNullOrWhiteSpace(mainConfigPath))
            {
                WriteFileWithSchema4Guard(mainConfigPath, json, targetSchema);
            }
        }
        catch
        {
            // Ignore local cache write failures
        }
    }

    private static void WriteFileWithSchema4Guard(string targetPath, string json, uint targetSchema)
    {
        bool hasDiskSchema = TryReadDiskSchema(targetPath, out uint diskSchema);
        if (hasDiskSchema && diskSchema > PresetCodec.PresetSchemaV4)
        {
            return;
        }

        if (File.Exists(targetPath) &&
            hasDiskSchema &&
            diskSchema < PresetCodec.PresetSchemaV4 &&
            targetSchema >= PresetCodec.PresetSchemaV4)
        {
            string backupPath = targetPath + PreSchema4BackupSuffix;
            if (!File.Exists(backupPath))
            {
                try
                {
                    byte[] originalBytes = File.ReadAllBytes(targetPath);
                    WriteAtomicBytes(backupPath, originalBytes);
                }
                catch
                {
                    // Do not let a transient backup-copy failure abort saving the updated config.
                }
            }
        }

        WriteAtomic(targetPath, json);
    }

    private static bool TryReadDiskSchema(string filePath, out uint schema)
    {
        schema = 0;
        try
        {
            if (!File.Exists(filePath))
            {
                return false;
            }

            string raw = File.ReadAllText(filePath);
            using JsonDocument doc = JsonDocument.Parse(raw);
            if (doc.RootElement.ValueKind != JsonValueKind.Object)
            {
                return false;
            }

            if (TryGetUInt32Property(doc.RootElement, "activePresetIndex", out uint presetCode) ||
                TryGetUInt32Property(doc.RootElement, "ActivePresetIndex", out presetCode))
            {
                schema = PresetCodec.GetSchema(presetCode);
                return true;
            }

            // Valid JSON config object without activePresetIndex corresponds to legacy schema 0.
            schema = PresetCodec.PresetSchemaLegacy;
            return true;
        }
        catch
        {
            return false;
        }
    }

    private static bool TryGetUInt32Property(JsonElement obj, string name, out uint value)
    {
        value = 0;
        if (obj.TryGetProperty(name, out JsonElement prop))
        {
            if (prop.ValueKind == JsonValueKind.Number && prop.TryGetUInt32(out value))
            {
                return true;
            }
        }
        return false;
    }

    private static readonly UTF8Encoding Utf8NoBom = new(encoderShouldEmitUTF8Identifier: false);

    private static void WriteAtomic(string targetPath, string content)
    {
        WriteAtomicBytes(targetPath, Utf8NoBom.GetBytes(content));
    }

    private static void WriteAtomicBytes(string targetPath, byte[] bytes)
    {
        string? dir = Path.GetDirectoryName(targetPath);
        if (!string.IsNullOrEmpty(dir))
        {
            Directory.CreateDirectory(dir);
        }
        string tmpPath = $"{targetPath}.tmp.{Environment.ProcessId}.{Guid.NewGuid():N}";
        try
        {
            using (var fs = new FileStream(
                tmpPath,
                FileMode.Create,
                FileAccess.Write,
                FileShare.None,
                bufferSize: 4096,
                FileOptions.WriteThrough))
            {
                fs.Write(bytes, 0, bytes.Length);
                fs.Flush(flushToDisk: true);
            }

            MoveFileWithTransientRetry(tmpPath, targetPath);
        }
        catch
        {
            try
            {
                if (File.Exists(tmpPath))
                {
                    File.Delete(tmpPath);
                }
            }
            catch
            {
                // Best-effort temp cleanup
            }
            throw;
        }
    }

    private static void MoveFileWithTransientRetry(string tmpPath, string targetPath)
    {
        const int maxAttempts = 5;
        for (int attempt = 0; attempt < maxAttempts; attempt++)
        {
            try
            {
                File.Move(tmpPath, targetPath, overwrite: true);
                return;
            }
            catch (Exception ex) when ((ex is IOException || ex is UnauthorizedAccessException) && attempt + 1 < maxAttempts)
            {
                if (File.Exists(targetPath))
                {
                    FileAttributes attrs = File.GetAttributes(targetPath);
                    if ((attrs & (FileAttributes.ReadOnly | FileAttributes.Directory)) != 0)
                    {
                        throw;
                    }
                }
                Thread.Sleep(10 + attempt * 5);
            }
        }
    }
}

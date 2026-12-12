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
        int count = Math.Min(States.Count, RoundlyProtocol.DynamicStateCount);
        for (int i = 0; i < count; i++)
        {
            var st = States[i].ToNative();
            cfg.SetState((DynamicStateId)i, in st);
        }
        return cfg;
    }
}

[JsonSourceGenerationOptions(WriteIndented = true, PropertyNamingPolicy = JsonKnownNamingPolicy.CamelCase)]
[JsonSerializable(typeof(RoundlyConfigDto))]
internal sealed partial class RoundlyJsonContext : JsonSerializerContext
{
}

public static class LocalConfigCache
{
    public const string PreSchema3BackupSuffix = ".bak-pre-schema3";

    public static string CacheFilePath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "Roundly",
        "settings_ui_cache.json");

    public static string PreSchema3BackupFilePath => CacheFilePath + PreSchema3BackupSuffix;

    public static string MainDaemonConfigPath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "Roundly",
        "config.json");

    public static RoundlyConfigSnapshot? TryLoad()
        => TryLoad(MainDaemonConfigPath, CacheFilePath);

    public static RoundlyConfigSnapshot? TryLoad(string mainConfigPath, string cachePath)
    {
        foreach (string path in new[] { mainConfigPath, cachePath })
        {
            try
            {
                if (string.IsNullOrWhiteSpace(path) || !File.Exists(path))
                {
                    continue;
                }
                string json = File.ReadAllText(path);
                var dto = JsonSerializer.Deserialize(json, RoundlyJsonContext.Default.RoundlyConfigDto);
                if (dto != null)
                {
                    RoundlyConfigSnapshot cfg = dto.ToNative();
                    if (PresetCodec.GetSchema(cfg.ActivePresetIndex) <= PresetCodec.PresetSchemaV3)
                    {
                        PresetCatalog.MigrateConfigSnapshot(ref cfg);
                    }
                    return cfg;
                }
            }
            catch
            {
                // Fall back to secondary cache or preset defaults
            }
        }
        return null;
    }

    public static void TrySave(in RoundlyConfigSnapshot cfg, bool syncMainConfig = false)
        => TrySave(in cfg, CacheFilePath, syncMainConfig ? MainDaemonConfigPath : null);

    public static void TrySave(in RoundlyConfigSnapshot cfg, string cachePath, string? mainConfigPath = null)
    {
        try
        {
            uint targetSchema = PresetCodec.GetSchema(cfg.ActivePresetIndex);
            if (targetSchema > PresetCodec.PresetSchemaV3)
            {
                return;
            }

            var dto = RoundlyConfigDto.FromNative(in cfg);
            string json = JsonSerializer.Serialize(dto, RoundlyJsonContext.Default.RoundlyConfigDto);

            if (!string.IsNullOrWhiteSpace(cachePath))
            {
                bool hasDiskSchema = TryReadDiskSchema(cachePath, out uint diskSchema);
                if (hasDiskSchema && diskSchema > PresetCodec.PresetSchemaV3)
                {
                    return;
                }

                if (File.Exists(cachePath) &&
                    hasDiskSchema &&
                    diskSchema < PresetCodec.PresetSchemaV3 &&
                    targetSchema >= PresetCodec.PresetSchemaV3)
                {
                    string backupPath = cachePath + PreSchema3BackupSuffix;
                    if (!File.Exists(backupPath))
                    {
                        byte[] originalBytes = File.ReadAllBytes(cachePath);
                        WriteAtomicBytes(backupPath, originalBytes);
                    }
                }

                WriteAtomic(cachePath, json);
            }

            if (!string.IsNullOrWhiteSpace(mainConfigPath))
            {
                if (TryReadDiskSchema(mainConfigPath, out uint mainDiskSchema) &&
                    mainDiskSchema > PresetCodec.PresetSchemaV3)
                {
                    return;
                }

                WriteAtomic(mainConfigPath, json);
            }
        }
        catch
        {
            // Ignore local cache write failures
        }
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

    private static void WriteAtomic(string targetPath, string content)
    {
        string? dir = Path.GetDirectoryName(targetPath);
        if (!string.IsNullOrEmpty(dir))
        {
            Directory.CreateDirectory(dir);
        }
        string tmpPath = $"{targetPath}.tmp.{Environment.ProcessId}.{Guid.NewGuid():N}";
        File.WriteAllText(tmpPath, content);
        File.Move(tmpPath, targetPath, overwrite: true);
    }

    private static void WriteAtomicBytes(string targetPath, byte[] bytes)
    {
        string? dir = Path.GetDirectoryName(targetPath);
        if (!string.IsNullOrEmpty(dir))
        {
            Directory.CreateDirectory(dir);
        }
        string tmpPath = $"{targetPath}.tmp.{Environment.ProcessId}.{Guid.NewGuid():N}";
        File.WriteAllBytes(tmpPath, bytes);
        File.Move(tmpPath, targetPath, overwrite: true);
    }
}

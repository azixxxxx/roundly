using System;
using System.IO;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Roundly.Settings.Interop;

namespace Roundly.Settings.Models;

/// <summary>
/// Pure helper math for the interactive 2D Light Direction Pad mapped onto [-1, 1]^2.
/// </summary>
public static class LightDirectionPadMath
{
    public const float MinCoord = -1.0f;
    public const float MaxCoord = 1.0f;
    public const float DefaultStep = 0.05f;

    public static float ClampCoord(float value)
        => float.IsNaN(value) || float.IsInfinity(value)
            ? 0.0f
            : Math.Clamp(value, MinCoord, MaxCoord);

    public static float QuantizeStep(float value, float step = DefaultStep)
    {
        float clamped = ClampCoord(value);
        if (step <= 0.0f)
        {
            return clamped;
        }
        float snapped = MathF.Round(clamped / step) * step;
        return Math.Clamp(MathF.Round(snapped, 2), MinCoord, MaxCoord);
    }

    public static (double NormalizedU, double NormalizedV) ToNormalized(float dirX, float dirY)
    {
        double u = Math.Clamp((ClampCoord(dirX) + 1.0) * 0.5, 0.0, 1.0);
        double v = Math.Clamp((ClampCoord(dirY) + 1.0) * 0.5, 0.0, 1.0);
        return (u, v);
    }

    public static (float DirX, float DirY) FromNormalized(double normalizedU, double normalizedV, bool snapToStep = true)
    {
        double u = Math.Clamp(normalizedU, 0.0, 1.0);
        double v = Math.Clamp(normalizedV, 0.0, 1.0);
        float rawX = (float)(u * 2.0 - 1.0);
        float rawY = (float)(v * 2.0 - 1.0);
        if (!snapToStep)
        {
            return (Math.Clamp(MathF.Round(rawX, 2), MinCoord, MaxCoord),
                    Math.Clamp(MathF.Round(rawY, 2), MinCoord, MaxCoord));
        }
        return (QuantizeStep(rawX), QuantizeStep(rawY));
    }
}

/// <summary>
/// Preserves factory 999 full-stadium/circle radius sentinels instead of clamping them down when unrelated controls change.
/// </summary>
public static class CornerRadiusSentinel
{
    public const float SentinelThreshold = 900.0f;

    public static bool IsAutoFullRadius(float cornerRadius)
        => cornerRadius >= SentinelThreshold;

    public static float ToSliderValue(float actualRadius, float sliderMax)
        => IsAutoFullRadius(actualRadius) ? sliderMax : Math.Clamp(actualRadius, 0.0f, sliderMax);
}

/// <summary>
/// Canonical evaluation priority from src/daemon/state_engine.cpp (highest priority first).
/// </summary>
public static class DynamicStatePriorityOrder
{
    public static DynamicStateId[] OrderedStates { get; } =
    [
        DynamicStateId.FullscreenApp,
        DynamicStateId.BatterySaver,
        DynamicStateId.StartOpen,
        DynamicStateId.SearchOpen,
        DynamicStateId.MaximizedWindow,
        DynamicStateId.VisibleWindow,
        DynamicStateId.Desktop
    ];
}

public static class RoundlyBrandAssets
{
    private static string? ResolveFirstExistingPath(string[] relativeCandidates, string devSubPath)
    {
        string baseDir = AppContext.BaseDirectory;
        foreach (string rel in relativeCandidates)
        {
            string full = Path.Combine(baseDir, rel);
            if (File.Exists(full))
            {
                return full;
            }
        }

        string? probe = baseDir;
        for (int i = 0; i < 8 && !string.IsNullOrEmpty(probe); i++)
        {
            string devAsset = Path.Combine(probe, devSubPath);
            if (File.Exists(devAsset))
            {
                return devAsset;
            }
            probe = Directory.GetParent(probe)?.FullName;
        }

        return null;
    }

    public static ImageSource? TryLoadLogoBitmap()
    {
        string? path = ResolveFirstExistingPath(
            [
                Path.Combine("Assets", "RoundlyLogo.png"),
                Path.Combine("Assets", "Square150x150Logo.png"),
                Path.Combine("Assets", "Square44x44Logo.targetsize-48_altform-unplated.png"),
                "RoundlyLogo.png"
            ],
            Path.Combine("assets", "StoreAppIcon300x300.png"));

        return !string.IsNullOrEmpty(path) ? new BitmapImage(new Uri(path)) : null;
    }

    public static string? TryResolveIconPath()
        => ResolveFirstExistingPath(
            [
                Path.Combine("Assets", "Roundly.ico"),
                "Roundly.ico"
            ],
            Path.Combine("assets", "roundly.ico"));
}

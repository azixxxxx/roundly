using System;
using System.IO;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Microsoft.Win32;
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
    public const float DefaultDirX = -0.52f;
    public const float DefaultDirY = -0.85f;

    public static float ClampCoord(float value)
        => float.IsNaN(value) || float.IsInfinity(value)
            ? 0.0f
            : Math.Clamp(value, MinCoord, MaxCoord);

    public static (double AzimuthDeg, double ElevationDeg) ToAzimuthElevation(float dirX, float dirY)
    {
        double x = ClampCoord(dirX);
        double y = ClampCoord(dirY);
        double magnitude = Math.Sqrt(x * x + y * y);
        double elevation = Math.Acos(Math.Clamp(magnitude, 0.0, 1.0)) * (180.0 / Math.PI);
        double azimuth = magnitude < 1e-5
            ? 0.0
            : Math.Atan2(x, -y) * (180.0 / Math.PI);
        if (azimuth < 0.0)
        {
            azimuth += 360.0;
        }
        if (azimuth >= 360.0)
        {
            azimuth -= 360.0;
        }
        return (azimuth, elevation);
    }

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

public static class PreviewAppCountMath
{
    public const int MinCount = 2;
    public const int MaxCount = 8;
    public const int DefaultCount = 5;

    public static int Clamp(int count) => Math.Clamp(count, MinCount, MaxCount);

    public static int Step(int count, int delta) => Clamp(count + delta);
}

/// <summary>
/// Pure helper math for custom title bar right-inset floor preservation across SW_MINIMIZE/SW_RESTORE
/// and DPI-scaled minimum window dimensions.
/// </summary>
public static class TitleBarLayoutMath
{
    public const double MinCaptionInsetDip = 138.0;
    public const double ActionHorizontalPaddingDip = 12.0;
    public const double ActionToggleSlotWidthDip = 48.0;
    public const double LeftBrandMinWidthDip = 112.0;
    public const double MinWindowWidthDip = 660.0;
    public const double MinWindowHeightDip = 520.0;

    public static double ConvertRawInsetToDip(int rawInsetPx, double dpiScale)
    {
        if (rawInsetPx <= 0 || !double.IsFinite(dpiScale) || dpiScale <= 0.01)
        {
            return 0.0;
        }
        return Math.Ceiling(rawInsetPx / dpiScale);
    }

    public static double ComputeSafeCaptionInsetDip(
        double reportedInsetDip,
        double lastKnownInsetDip,
        bool customTitleBar)
    {
        double reported = double.IsFinite(reportedInsetDip) && reportedInsetDip > 0.0
            ? reportedInsetDip
            : 0.0;
        if (!customTitleBar)
        {
            return reported;
        }

        double fallback = double.IsFinite(lastKnownInsetDip) && lastKnownInsetDip > 0.0
            ? lastKnownInsetDip
            : 0.0;
        double candidate = reported > 0.0 ? reported : fallback;
        return Math.Max(candidate, MinCaptionInsetDip);
    }

    public static double ComputeSafeRightPaddingDip(
        double reportedInsetDip,
        double lastKnownInsetDip,
        bool customTitleBar)
        => ComputeSafeCaptionInsetDip(reportedInsetDip, lastKnownInsetDip, customTitleBar) +
           ActionHorizontalPaddingDip;

    public static double ComputeRightColumnMinWidthDip(double safeRightPaddingDip)
    {
        double pad = double.IsFinite(safeRightPaddingDip) && safeRightPaddingDip > 0.0
            ? safeRightPaddingDip
            : (MinCaptionInsetDip + ActionHorizontalPaddingDip);
        return pad + ActionToggleSlotWidthDip;
    }

    public static (int MinWidthPx, int MinHeightPx) ComputePreferredMinSizePx(
        double dpiScale,
        double minWidthDip = MinWindowWidthDip,
        double minHeightDip = MinWindowHeightDip)
    {
        double safeScale = double.IsFinite(dpiScale) && dpiScale > 0.01 ? dpiScale : 1.0;
        int minW = Math.Max(1, (int)Math.Round(minWidthDip * safeScale));
        int minH = Math.Max(1, (int)Math.Round(minHeightDip * safeScale));
        return (minW, minH);
    }
}

public static class MaterialDensityMath
{
    public static GlassMaterialParams Apply(in GlassMaterialParams material, float opacity)
    {
        GlassMaterialParams next = material;
        next.TintOpacity = float.IsFinite(opacity) ? Math.Clamp(opacity, 0f, 1f) : 0f;
        return next;
    }
}

public static class LiquidFrostCurve
{
    private static float EvalQuad(float y0, float yMid, float y1, float t)
    {
        float u = 1.0f - t;
        float ctrl = 2.0f * yMid - 0.5f * (y0 + y1);
        return u * u * y0 + 2.0f * u * t * ctrl + t * t * y1;
    }

    public static int EstimatePercent(float blur, float tintOpacity)
    {
        float[] targets = [blur, tintOpacity];
        float[] starts = [1.2f, 0.08f];
        float[] mids = [4.5f, 0.18f];
        float[] ends = [10.0f, 0.38f];
        float bestT = 0.0f;
        for (int i = 0; i < targets.Length; i++)
        {
            if (!float.IsFinite(targets[i])) continue;
            float lo = 0.0f;
            float hi = 1.0f;
            for (int iter = 0; iter < 24; iter++)
            {
                float mid = 0.5f * (lo + hi);
                if (EvalQuad(starts[i], mids[i], ends[i], mid) < targets[i]) lo = mid;
                else hi = mid;
            }
            bestT = Math.Max(bestT, 0.5f * (lo + hi));
        }
        return Math.Clamp((int)MathF.Round(bestT * 100.0f), 0, 100);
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

public static class ThemeSettingsHelper
{
    private const string PersonalizeSubKey = @"Software\Microsoft\Windows\CurrentVersion\Themes\Personalize";

    public static bool DetectAppsUseLightTheme() => ReadBoolDword(PersonalizeSubKey, "AppsUseLightTheme", defaultValue: false);

    public static bool DetectSystemUsesLightTheme() => ReadBoolDword(PersonalizeSubKey, "SystemUsesLightTheme", defaultValue: false);

    public static bool DetectTransparencyEnabled() => ReadBoolDword(PersonalizeSubKey, "EnableTransparency", defaultValue: true);

    private static bool ReadBoolDword(string subKey, string valueName, bool defaultValue)
    {
        try
        {
            using RegistryKey? key = Registry.CurrentUser.OpenSubKey(subKey);
            object? val = key?.GetValue(valueName);
            return val is int iv ? iv != 0 : defaultValue;
        }
        catch
        {
            return defaultValue;
        }
    }
}

public readonly record struct SrgbColorF(float R, float G, float B);

public readonly record struct OklabColorF(float L, float A, float B);

public readonly record struct OklchColorF(float L, float C, float H);

public readonly record struct ResolvedMaterialAppearance(
    SrgbColorF Tint,
    float TintOpacity,
    float LuminosityOpacity,
    float NoiseOpacity,
    SrgbColorF Stroke,
    float StrokeOpacity,
    float MinBackgroundY,
    float MaxBackgroundY,
    uint Flags);

/// <summary>
/// Pure C# mirror of roundly_appearance.h OKLab/OKLCH gamut mapping and Material-First recipe resolution.
/// Used for offline / pre-daemon-confirmation preview updates without snap-back.
/// </summary>
public static class AppearanceResolver
{
    public const float DarkMaxBackgroundY = 0.175f;
    public const float DarkTextCorridorMaxBackgroundY = 0.175f;
    public const float DarkIconZoneMaxBackgroundY = 0.30f;
    public const float LightMinBackgroundY = 0.238f;

    private const float TwoPi = 6.28318530717958647692f;

    private static float FiniteClamp01(float value, float fallback = 0.0f)
        => float.IsFinite(value) ? Math.Clamp(value, 0.0f, 1.0f) : fallback;

    private static float FiniteOr(float value, float fallback)
        => float.IsFinite(value) ? value : fallback;

    public static float SrgbToLinear(float c)
    {
        c = Math.Clamp(c, 0.0f, 1.0f);
        return c <= 0.04045f ? c / 12.92f : MathF.Pow((c + 0.055f) / 1.055f, 2.4f);
    }

    public static float LinearToSrgb(float c)
    {
        c = Math.Clamp(c, 0.0f, 1.0f);
        return c <= 0.0031308f ? c * 12.92f : 1.055f * MathF.Pow(c, 1.0f / 2.4f) - 0.055f;
    }

    public static float RelativeLuminance(SrgbColorF c) =>
        0.2126f * SrgbToLinear(c.R) +
        0.7152f * SrgbToLinear(c.G) +
        0.0722f * SrgbToLinear(c.B);

    public static OklabColorF SrgbToOklab(SrgbColorF c)
    {
        float r = SrgbToLinear(c.R);
        float g = SrgbToLinear(c.G);
        float b = SrgbToLinear(c.B);

        float l = 0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b;
        float m = 0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b;
        float s = 0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b;

        float l_ = MathF.Cbrt(Math.Max(0.0f, l));
        float m_ = MathF.Cbrt(Math.Max(0.0f, m));
        float s_ = MathF.Cbrt(Math.Max(0.0f, s));

        return new OklabColorF(
            0.2104542553f * l_ + 0.7936177850f * m_ - 0.0040720468f * s_,
            1.9779984951f * l_ - 2.4285922050f * m_ + 0.4505937099f * s_,
            0.0259040371f * l_ + 0.7827717662f * m_ - 0.8086757660f * s_);
    }

    public static OklchColorF OklabToOklch(OklabColorF lab)
    {
        float c = MathF.Sqrt(lab.A * lab.A + lab.B * lab.B);
        float h = c > 1e-6f ? NormalizeAngle(MathF.Atan2(lab.B, lab.A)) : 0.0f;
        return new OklchColorF(lab.L, c, h);
    }

    public static OklabColorF OklchToOklab(OklchColorF lch)
    {
        float h = NormalizeAngle(lch.H);
        return new OklabColorF(lch.L, lch.C * MathF.Cos(h), lch.C * MathF.Sin(h));
    }

    public static SrgbColorF OklabToSrgb(OklabColorF lab)
    {
        var (r, g, b) = OklabToLinearRgb(lab);
        return new SrgbColorF(LinearToSrgb(r), LinearToSrgb(g), LinearToSrgb(b));
    }

    public static SrgbColorF GamutMapOklch(OklchColorF lch)
    {
        float l = Math.Clamp(lch.L, 0.0f, 1.0f);
        float c = Math.Max(0.0f, lch.C);
        float h = NormalizeAngle(lch.H);

        OklabColorF fullLab = OklchToOklab(new OklchColorF(l, c, h));
        if (LinearInGamut(OklabToLinearRgb(fullLab)))
        {
            return OklabToSrgb(fullLab);
        }

        float lo = 0.0f;
        float hi = c;
        for (int iter = 0; iter < 8; iter++)
        {
            float mid = 0.5f * (lo + hi);
            OklabColorF probe = OklchToOklab(new OklchColorF(l, mid, h));
            if (LinearInGamut(OklabToLinearRgb(probe)))
            {
                lo = mid;
            }
            else
            {
                hi = mid;
            }
        }
        return OklabToSrgb(OklchToOklab(new OklchColorF(l, lo, h)));
    }

    public static ResolvedMaterialAppearance ResolveMaterialAppearance(
        in GlassMaterialParams material,
        in RoundlyWallpaperAnalysisPayload analysis,
        bool systemLight,
        bool adaptiveWallpaperColor,
        bool customOverride,
        bool transparencyEnabled = true,
        bool highContrast = false,
        bool batterySaver = false,
        bool effectsDisabled = false,
        bool nativeMica = false,
        bool surfaceReady = false)
    {
        float minBgY = systemLight ? LightMinBackgroundY : 0.0f;
        float maxBgY = !systemLight ? DarkMaxBackgroundY : 1.0f;

        uint flags = 0u;
        if (adaptiveWallpaperColor) flags |= AppearanceFlags.Adaptive;
        if (systemLight) flags |= AppearanceFlags.Light;
        if (batterySaver) flags |= AppearanceFlags.Saver;
        if (nativeMica) flags |= AppearanceFlags.NativeMica;
        if (surfaceReady) flags |= AppearanceFlags.SurfaceReady;
        if (customOverride) flags |= AppearanceFlags.Custom;

        if (effectsDisabled)
        {
            return new ResolvedMaterialAppearance(default, 0f, 0f, 0f, default, 0f, minBgY, maxBgY, flags | AppearanceFlags.Disabled);
        }

        if (highContrast)
        {
            var hcTint = systemLight ? new SrgbColorF(1f, 1f, 1f) : new SrgbColorF(0f, 0f, 0f);
            var hcStroke = systemLight ? new SrgbColorF(0f, 0f, 0f) : new SrgbColorF(1f, 1f, 1f);
            return new ResolvedMaterialAppearance(hcTint, 1f, 1f, 0f, hcStroke, 1f, minBgY, maxBgY, flags | AppearanceFlags.HighContrast);
        }

        var kind = (MaterialKind)material.Material;
        if (kind == MaterialKind.Clear)
        {
            var clearTint = material.TintOpacity > 0.001f
                ? new SrgbColorF(material.TintR, material.TintG, material.TintB)
                : new SrgbColorF(0f, 0f, 0f);
            float clearOp = material.TintOpacity > 0.001f ? Math.Clamp(material.TintOpacity, 0f, 1f) : 0f;
            return new ResolvedMaterialAppearance(clearTint, clearOp, 0f, 0f, new SrgbColorF(0f, 0f, 0f), 0f, minBgY, maxBgY, flags);
        }

        SrgbColorF baseTint;
        float tintOpacity;
        float luminosityOpacity;
        float noiseOpacity;
        float cMax;
        float targetL;
        SrgbColorF stroke;
        float strokeOpacity;
        bool supportsAdaptive = true;

        switch (kind)
        {
            case MaterialKind.MicaEmulated:
                baseTint = systemLight ? new SrgbColorF(0xED / 255f, 0xF0 / 255f, 0xF5 / 255f) : new SrgbColorF(0x2B / 255f, 0x30 / 255f, 0x3A / 255f);
                tintOpacity = systemLight ? 0.48f : 0.56f;
                luminosityOpacity = systemLight ? 0.80f : 0.72f;
                noiseOpacity = 0.0f;
                cMax = systemLight ? 0.036f : 0.048f;
                targetL = systemLight ? 0.93f : 0.34f;
                stroke = systemLight ? new SrgbColorF(0f, 0f, 0f) : new SrgbColorF(1f, 1f, 1f);
                strokeOpacity = systemLight ? 0.08f : 0.12f;
                break;

            case MaterialKind.MicaAltEmulated:
                baseTint = systemLight ? new SrgbColorF(0xD8 / 255f, 0xDF / 255f, 0xE8 / 255f) : new SrgbColorF(0x1B / 255f, 0x20 / 255f, 0x28 / 255f);
                tintOpacity = systemLight ? 0.36f : 0.44f;
                luminosityOpacity = systemLight ? 0.74f : 0.68f;
                noiseOpacity = 0.0f;
                cMax = systemLight ? 0.044f : 0.056f;
                targetL = systemLight ? 0.86f : 0.26f;
                stroke = systemLight ? new SrgbColorF(0f, 0f, 0f) : new SrgbColorF(1f, 1f, 1f);
                strokeOpacity = systemLight ? 0.09f : 0.13f;
                break;

            case MaterialKind.Acrylic:
            case MaterialKind.Aero7:
                baseTint = systemLight ? new SrgbColorF(0xF4 / 255f, 0xF7 / 255f, 0xFB / 255f) : new SrgbColorF(0x2A / 255f, 0x31 / 255f, 0x3C / 255f);
                tintOpacity = systemLight ? 0.24f : 0.22f;
                luminosityOpacity = 0.74f;
                noiseOpacity = systemLight ? 0.020f : 0.022f;
                cMax = systemLight ? 0.032f : 0.044f;
                targetL = systemLight ? 0.94f : 0.31f;
                stroke = systemLight ? new SrgbColorF(0f, 0f, 0f) : new SrgbColorF(1f, 1f, 1f);
                strokeOpacity = systemLight ? 0.12f : 0.16f;
                break;

            case MaterialKind.WindowsBlur:
                baseTint = systemLight ? new SrgbColorF(0xF5 / 255f, 0xF8 / 255f, 0xFC / 255f) : new SrgbColorF(0x1E / 255f, 0x26 / 255f, 0x32 / 255f);
                tintOpacity = 0.14f;
                luminosityOpacity = 0.0f;
                noiseOpacity = 0.0f;
                cMax = systemLight ? 0.028f : 0.036f;
                targetL = systemLight ? 0.93f : 0.29f;
                stroke = systemLight ? new SrgbColorF(0f, 0f, 0f) : new SrgbColorF(1f, 1f, 1f);
                strokeOpacity = systemLight ? 0.10f : 0.12f;
                break;

            case MaterialKind.Solid:
            {
                bool isDefaultDarkSolid =
                    MathF.Abs(material.TintR - (0x18 / 255f)) <= (1f / 255f) &&
                    MathF.Abs(material.TintG - (0x1B / 255f)) <= (1f / 255f) &&
                    MathF.Abs(material.TintB - (0x22 / 255f)) <= (1f / 255f);
                baseTint = (!customOverride && systemLight && isDefaultDarkSolid)
                    ? new SrgbColorF(0xF3 / 255f, 0xF5 / 255f, 0xF8 / 255f)
                    : new SrgbColorF(Math.Clamp(material.TintR, 0f, 1f), Math.Clamp(material.TintG, 0f, 1f), Math.Clamp(material.TintB, 0f, 1f));
                tintOpacity = Math.Clamp(material.TintOpacity, 0f, 1f);
                luminosityOpacity = 0.0f;
                noiseOpacity = 0.0f;
                cMax = 0.025f;
                targetL = systemLight ? 0.90f : 0.24f;
                stroke = systemLight ? new SrgbColorF(0f, 0f, 0f) : new SrgbColorF(1f, 1f, 1f);
                strokeOpacity = systemLight ? 0.10f : 0.12f;
                supportsAdaptive = false;
                break;
            }

            case MaterialKind.LiquidGlassIos26:
            case MaterialKind.LiquidGlassIos27:
            default:
            {
                float frostT = FiniteClamp01((material.Blur - 1.2f) / 8.8f);
                float manualTintOpacity = FiniteOr(material.TintOpacity, 0.0f);
                baseTint = systemLight ? new SrgbColorF(0xEB / 255f, 0xF3 / 255f, 0xFA / 255f) : new SrgbColorF(0x22 / 255f, 0x30 / 255f, 0x3D / 255f);
                tintOpacity = Math.Clamp(
                    manualTintOpacity > 0.001f ? manualTintOpacity : Lerp(0.08f, 0.38f, frostT),
                    0.08f,
                    0.38f);
                luminosityOpacity = Lerp(0.06f, 0.42f, frostT);
                noiseOpacity = 0.0f;
                cMax = systemLight ? 0.052f : 0.058f;
                targetL = systemLight ? 0.88f : 0.34f;
                if (systemLight)
                {
                    bool hasHue = adaptiveWallpaperColor && ((analysis.Flags & WallpaperAnalysisFlags.HasHue) != 0u);
                    if (hasHue)
                    {
                        OklchColorF domLch = OklabToOklch(new OklabColorF(analysis.DominantL, analysis.DominantA, analysis.DominantB));
                        float strokeC = Math.Min(
                            0.055f,
                            Math.Clamp(0.85f * domLch.C, 0.018f, 0.055f) * Math.Clamp(analysis.Confidence, 0f, 1f));
                        stroke = GamutMapOklch(new OklchColorF(0.38f, strokeC, domLch.H));
                    }
                    else
                    {
                        stroke = GamutMapOklch(new OklchColorF(0.38f, 0f, 0f));
                    }
                    strokeOpacity = Lerp(0.26f, 0.34f, frostT);
                }
                else
                {
                    stroke = new SrgbColorF(1f, 1f, 1f);
                    strokeOpacity = Lerp(0.28f, 0.18f, frostT);
                }
                break;
            }
        }

        SrgbColorF resTint = baseTint;
        float resTintOpacity = tintOpacity;

        if (customOverride)
        {
            if (!adaptiveWallpaperColor)
            {
                resTint = new SrgbColorF(FiniteClamp01(material.TintR), FiniteClamp01(material.TintG), FiniteClamp01(material.TintB));
            }
            // Adaptive wallpaper selection changes hue, never the user's manual opacity.
            resTintOpacity = FiniteClamp01(material.TintOpacity);
        }

        if (adaptiveWallpaperColor && supportsAdaptive)
        {
            if ((analysis.Flags & WallpaperAnalysisFlags.HasHue) != 0u)
            {
                OklchColorF src = OklabToOklch(new OklabColorF(analysis.DominantL, analysis.DominantA, analysis.DominantB));
                float conf = Math.Clamp(analysis.Confidence, 0f, 1f);
                bool isLightLiquid = systemLight &&
                    (kind == MaterialKind.LiquidGlassIos26 || kind == MaterialKind.LiquidGlassIos27);
                float c = isLightLiquid
                    ? (Math.Clamp(0.85f * src.C, 0.018f, 0.052f) * conf)
                    : (Math.Min(cMax, 0.65f * src.C) * conf);
                resTint = GamutMapOklch(new OklchColorF(targetL, c, src.H));
                flags |= AppearanceFlags.TintApplied;
                if (kind == MaterialKind.Acrylic && systemLight && !customOverride)
                {
                    resTintOpacity = Math.Max(resTintOpacity, 0.08f);
                }
            }
            else
            {
                resTint = GamutMapOklch(new OklchColorF(targetL, 0f, 0f));
            }
        }

        if (!transparencyEnabled)
        {
            resTintOpacity = 1.0f;
            luminosityOpacity = 1.0f;
            noiseOpacity = 0.0f;
            flags |= AppearanceFlags.TransparencyOff;
        }

        if (kind == MaterialKind.LiquidGlassIos26 || kind == MaterialKind.LiquidGlassIos27)
        {
            if ((analysis.Flags & WallpaperAnalysisFlags.HasLuma) != 0u)
            {
                float p10 = FiniteClamp01(analysis.StripLumaP10);
                float p50 = FiniteClamp01(analysis.StripLumaP50);
                float p90 = FiniteClamp01(analysis.StripLumaP90);
                float lo = Math.Min(p10, Math.Min(p50, p90));
                float hi = Math.Max(p10, Math.Max(p50, p90));
                float spread = hi - lo;
                float brightnessT = Smoothstep01(0.15f, 0.75f, p50);
                float contrastT = Smoothstep01(0.05f, 0.50f, spread);
                float reflectionGain = Lerp(1.15f, 0.62f, brightnessT) * (1.0f - 0.10f * contrastT);
                bool lightBackground = p50 >= 0.55f;
                bool darkBackground = p50 <= 0.15f;

                strokeOpacity = Math.Clamp(strokeOpacity * reflectionGain, 0f, 1f);
                if (noiseOpacity <= 0.0005f)
                {
                    noiseOpacity = spread > 0.04f && spread < 0.85f && p50 > 0.03f && p50 < 0.97f
                        ? 1.0f / 255.0f
                        : 0.0f;
                }
                flags |= AppearanceFlags.LumaAdapted;
                if (lightBackground) flags |= AppearanceFlags.LumaLightBg;
                if (darkBackground) flags |= AppearanceFlags.LumaDarkBg;
            }
        }

        return new ResolvedMaterialAppearance(
            resTint,
            resTintOpacity,
            luminosityOpacity,
            noiseOpacity,
            stroke,
            strokeOpacity,
            minBgY,
            maxBgY,
            flags);
    }

    public static RoundlyMonitorAppearancePayload BuildLocalAppearancePayload(
        in RoundlyConfigSnapshot cfg,
        RoundlyMonitorAppearancePayload? daemonBase,
        bool systemLight,
        bool transparencyEnabled,
        uint fallbackEffectiveTier,
        bool highContrast = false,
        bool batterySaver = false,
        bool effectsDisabled = false)
    {
        DecodedMaterialCode decoded = PresetCodec.DecodeMaterialCode(cfg.ActivePresetIndex);
        bool customOverride = decoded.Variant == PresetCodec.VariantCustom;
        RoundlyWallpaperAnalysisPayload analysis = daemonBase.HasValue
            ? daemonBase.Value.Analysis
            : new RoundlyWallpaperAnalysisPayload
            {
                Version = RoundlyProtocol.AppearancePayloadVersion,
                SizeBytes = 72u
            };

        ResolvedMaterialAppearance resolved = ResolveMaterialAppearance(
            in cfg.BaseMaterial,
            in analysis,
            systemLight,
            decoded.AdaptiveWallpaperColor,
            customOverride,
            transparencyEnabled,
            highContrast,
            batterySaver,
            effectsDisabled);

        return new RoundlyMonitorAppearancePayload
        {
            Version = RoundlyProtocol.AppearancePayloadVersion,
            SizeBytes = 244u,
            DaemonEpoch = daemonBase?.DaemonEpoch ?? 0ul,
            Serial = daemonBase?.Serial ?? 0ul,
            ConfigRevision = cfg.Revision,
            ActiveState = daemonBase?.ActiveState ?? (uint)DynamicStateId.Desktop,
            EffectiveTier = fallbackEffectiveTier,
            Flags = resolved.Flags,
            FallbackReason = daemonBase?.FallbackReason ?? 0u,
            Phase = (uint)AppearancePhase.PrepareRender,
            Analysis = analysis,
            Material = cfg.BaseMaterial,
            TintR = resolved.Tint.R,
            TintG = resolved.Tint.G,
            TintB = resolved.Tint.B,
            TintOpacity = resolved.TintOpacity,
            LuminosityOpacity = resolved.LuminosityOpacity,
            NoiseOpacity = resolved.NoiseOpacity,
            StrokeR = resolved.Stroke.R,
            StrokeG = resolved.Stroke.G,
            StrokeB = resolved.Stroke.B,
            StrokeOpacity = resolved.StrokeOpacity,
            MinBackgroundY = resolved.MinBackgroundY,
            MaxBackgroundY = resolved.MaxBackgroundY
        };
    }

    private static readonly float[] s_srgbByteToLinearLut = BuildSrgbByteToLinearLut();

    private static float[] BuildSrgbByteToLinearLut()
    {
        var lut = new float[256];
        for (int i = 0; i < 256; i++)
        {
            lut[i] = SrgbToLinear(i / 255.0f);
        }
        return lut;
    }

    private sealed class HistAccum
    {
        public const int HueSectors = 24;
        public const int LBands = 3;
        public const int CBands = 2;
        public const int Buckets = HueSectors * LBands * CBands;

        public readonly double[] W = new double[Buckets];
        public readonly double[] SumL = new double[Buckets];
        public readonly double[] SumA = new double[Buckets];
        public readonly double[] SumB = new double[Buckets];
        public double TotalWeight;
        public double MeanL;
        public ulong TotalSamples;
        public ulong ChromaSamples;
        public double PaleWeight;
        public double PaleSumL;
        public double PaleSumA;
        public double PaleSumB;
        public double PaleUnitX;
        public double PaleUnitY;
        public ulong PaleSamples;
    }

    private static int PickSampleStep(int w, int h)
    {
        long pixels = (long)w * h;
        if (pixels <= 65536L)
        {
            return 1;
        }
        double ratio = pixels / 65536.0;
        int s = (int)Math.Floor(Math.Sqrt(ratio));
        return Math.Clamp(s, 1, 4);
    }

    private static bool IsValidImageView(ReadOnlySpan<byte> bgra, int width, int height, int strideBytes, out int effectiveStride)
    {
        effectiveStride = 0;
        if (width <= 0 || height <= 0)
        {
            return false;
        }
        int minStride = width * 4;
        effectiveStride = strideBytes == 0 ? minStride : strideBytes;
        if (effectiveStride < minStride)
        {
            return false;
        }
        long required = (long)(height - 1) * effectiveStride + minStride;
        return bgra.Length >= required;
    }

    private static void AccumulateView(ReadOnlySpan<byte> bgra, int width, int height, int stride, HistAccum acc)
    {
        int step = PickSampleStep(width, height);
        float[] lut = s_srgbByteToLinearLut;
        double sumMeanL = 0.0;

        for (int y = 0; y < height; y += step)
        {
            int rowOff = y * stride;
            for (int x = 0; x < width; x += step)
            {
                int px = rowOff + x * 4;
                float bLin = lut[bgra[px]];
                float gLin = lut[bgra[px + 1]];
                float rLin = lut[bgra[px + 2]];

                float l = 0.4122214708f * rLin + 0.5363325363f * gLin + 0.0514459929f * bLin;
                float m = 0.2119034982f * rLin + 0.6806995451f * gLin + 0.1073969566f * bLin;
                float s = 0.0883024619f * rLin + 0.2817188376f * gLin + 0.6299787005f * bLin;

                float l_ = MathF.Cbrt(Math.Max(0.0f, l));
                float m_ = MathF.Cbrt(Math.Max(0.0f, m));
                float s_ = MathF.Cbrt(Math.Max(0.0f, s));

                float labL = 0.2104542553f * l_ + 0.7936177850f * m_ - 0.0040720468f * s_;
                float labA = 1.9779984951f * l_ - 2.4285922050f * m_ + 0.4505937099f * s_;
                float labB = 0.0259040371f * l_ + 0.7827717662f * m_ - 0.8086757660f * s_;

                acc.TotalSamples++;
                sumMeanL += labL;

                float c = MathF.Sqrt(labA * labA + labB * labB);
                if (c >= 0.010f && c < 0.018f && labL >= 0.75f && labL <= 0.985f)
                {
                    acc.PaleSamples++;
                    double pWt = c;
                    acc.PaleWeight += pWt;
                    acc.PaleSumL += pWt * labL;
                    acc.PaleSumA += pWt * labA;
                    acc.PaleSumB += pWt * labB;
                    acc.PaleUnitX += pWt * (labA / c);
                    acc.PaleUnitY += pWt * (labB / c);
                    continue;
                }
                if (c < 0.018f || labL < 0.08f || labL > 0.97f)
                {
                    continue;
                }

                acc.ChromaSamples++;
                float rolloff = 1.0f;
                if (labL < 0.20f)
                {
                    rolloff = 0.35f + 0.65f * ((labL - 0.08f) / 0.12f);
                }
                else if (labL > 0.85f)
                {
                    rolloff = 0.35f + 0.65f * ((0.97f - labL) / 0.12f);
                }
                double wt = Math.Min(c, 0.12f) * Math.Clamp(rolloff, 0.2f, 1.0f);

                float h = MathF.Atan2(labB, labA);
                if (h < 0.0f)
                {
                    h += TwoPi;
                }
                int sector = Math.Min(
                    HistAccum.HueSectors - 1,
                    (int)Math.Floor((h / TwoPi) * HistAccum.HueSectors));
                int lBand = labL < 0.38f ? 0 : (labL < 0.70f ? 1 : 2);
                int cBand = c < 0.075f ? 0 : 1;
                int idx = (sector * HistAccum.LBands + lBand) * HistAccum.CBands + cBand;

                acc.W[idx] += wt;
                acc.SumL[idx] += wt * labL;
                acc.SumA[idx] += wt * labA;
                acc.SumB[idx] += wt * labB;
                acc.TotalWeight += wt;
            }
        }

        if (acc.TotalSamples > 0)
        {
            acc.MeanL = sumMeanL / acc.TotalSamples;
        }
    }

    public static RoundlyWallpaperAnalysisPayload AnalyzeWallpaper(
        ReadOnlySpan<byte> monitorBgra,
        int monitorWidth,
        int monitorHeight,
        int monitorStrideBytes = 0,
        ReadOnlySpan<byte> taskbarStripBgra = default,
        int stripWidth = 0,
        int stripHeight = 0,
        int stripStrideBytes = 0)
    {
        var outPayload = new RoundlyWallpaperAnalysisPayload
        {
            Version = RoundlyProtocol.AppearancePayloadVersion,
            SizeBytes = 72u
        };

        if (!IsValidImageView(monitorBgra, monitorWidth, monitorHeight, monitorStrideBytes, out int monStride))
        {
            return outPayload;
        }

        outPayload.Flags = WallpaperAnalysisFlags.Valid;
        outPayload.ColorSource = (uint)WallpaperColorSource.StaticWallpaper;

        var monAcc = new HistAccum();
        AccumulateView(monitorBgra, monitorWidth, monitorHeight, monStride, monAcc);

        bool hasStrip = IsValidImageView(taskbarStripBgra, stripWidth, stripHeight, stripStrideBytes, out int stripStride);
        var stripAcc = new HistAccum();
        if (hasStrip)
        {
            AccumulateView(taskbarStripBgra, stripWidth, stripHeight, stripStride, stripAcc);

            var lumaHist = new ulong[256];
            float[] lut = s_srgbByteToLinearLut;
            ulong totalStripPx = 0;
            for (int y = 0; y < stripHeight; y++)
            {
                int rowOff = y * stripStride;
                for (int x = 0; x < stripWidth; x++)
                {
                    int px = rowOff + x * 4;
                    float yLin = 0.2126f * lut[taskbarStripBgra[px + 2]] +
                                 0.7152f * lut[taskbarStripBgra[px + 1]] +
                                 0.0722f * lut[taskbarStripBgra[px]];
                    int bin = Math.Clamp((int)MathF.Round(yLin * 255.0f), 0, 255);
                    lumaHist[bin]++;
                    totalStripPx++;
                }
            }

            if (totalStripPx > 0)
            {
                float Percentile(double q)
                {
                    double target = q * totalStripPx;
                    ulong cum = 0;
                    for (int b = 0; b < 256; b++)
                    {
                        cum += lumaHist[b];
                        if (cum >= target)
                        {
                            return b / 255.0f;
                        }
                    }
                    return 1.0f;
                }
                outPayload.StripLumaP10 = Percentile(0.10);
                outPayload.StripLumaP50 = Percentile(0.50);
                outPayload.StripLumaP90 = Percentile(0.90);
                outPayload.Flags |= WallpaperAnalysisFlags.HasStrip | WallpaperAnalysisFlags.HasLuma;
            }
        }

        bool hasMonChroma = monAcc.TotalWeight > 1e-9;
        bool hasStripChroma = hasStrip && stripAcc.TotalWeight > 1e-9;
        double monRatio = monAcc.TotalSamples > 0 ? (double)monAcc.ChromaSamples / monAcc.TotalSamples : 0.0;
        double stripRatio = hasStrip && stripAcc.TotalSamples > 0 ? (double)stripAcc.ChromaSamples / stripAcc.TotalSamples : monRatio;
        double combinedRatio = hasStrip ? (0.65 * monRatio + 0.35 * stripRatio) : monRatio;

        if (combinedRatio < 0.05 || (!hasMonChroma && !hasStripChroma))
        {
            double paleMonRatio = monAcc.TotalSamples > 0 ? (double)monAcc.PaleSamples / monAcc.TotalSamples : 0.0;
            double paleStripRatio = hasStrip && stripAcc.TotalSamples > 0 ? (double)stripAcc.PaleSamples / stripAcc.TotalSamples : paleMonRatio;
            double combinedPaleRatio = hasStrip ? (0.65 * paleMonRatio + 0.35 * paleStripRatio) : paleMonRatio;
            bool hasMonPale = monAcc.PaleWeight > 1e-9;
            bool hasStripPale = hasStrip && stripAcc.PaleWeight > 1e-9;
            if (combinedPaleRatio >= 0.15 && (hasMonPale || hasStripPale))
            {
                double pWMon = hasStripPale ? (hasMonPale ? 0.65 : 0.0) : (hasMonPale ? 1.0 : 0.0);
                double pWStrip = hasStripPale ? (hasMonPale ? 0.35 : 1.0) : 0.0;
                double monNorm = hasMonPale ? pWMon / monAcc.PaleWeight : 0.0;
                double stripNorm = hasStripPale ? pWStrip / stripAcc.PaleWeight : 0.0;
                double totalW = (hasMonPale ? pWMon : 0.0) + (hasStripPale ? pWStrip : 0.0);
                double sumL = (hasMonPale ? monAcc.PaleSumL * monNorm : 0.0) + (hasStripPale ? stripAcc.PaleSumL * stripNorm : 0.0);
                double sumA = (hasMonPale ? monAcc.PaleSumA * monNorm : 0.0) + (hasStripPale ? stripAcc.PaleSumA * stripNorm : 0.0);
                double sumB = (hasMonPale ? monAcc.PaleSumB * monNorm : 0.0) + (hasStripPale ? stripAcc.PaleSumB * stripNorm : 0.0);
                double ux = (hasMonPale ? monAcc.PaleUnitX * monNorm : 0.0) + (hasStripPale ? stripAcc.PaleUnitX * stripNorm : 0.0);
                double uy = (hasMonPale ? monAcc.PaleUnitY * monNorm : 0.0) + (hasStripPale ? stripAcc.PaleUnitY * stripNorm : 0.0);
                double coherence = totalW > 1e-9 ? Math.Sqrt(ux * ux + uy * uy) / totalW : 0.0;
                if (coherence >= 0.75)
                {
                    outPayload.DominantL = (float)(sumL / totalW);
                    outPayload.DominantA = (float)(sumA / totalW);
                    outPayload.DominantB = (float)(sumB / totalW);
                    double ratioScore = Math.Min(1.0, combinedPaleRatio / 0.50);
                    outPayload.Confidence = (float)Math.Clamp(0.45 * ratioScore + 0.55 * coherence, 0.0, 1.0);
                    outPayload.Flags |= WallpaperAnalysisFlags.HasHue;
                    return outPayload;
                }
            }

            outPayload.DominantL = (float)monAcc.MeanL;
            outPayload.DominantA = 0.0f;
            outPayload.DominantB = 0.0f;
            outPayload.Confidence = 0.0f;
            outPayload.Flags &= ~WallpaperAnalysisFlags.HasHue;
            return outPayload;
        }

        double wMon = hasStripChroma ? (hasMonChroma ? 0.65 : 0.0) : (hasMonChroma ? 1.0 : 0.0);
        double wStrip = hasStripChroma ? (hasMonChroma ? 0.35 : 1.0) : 0.0;

        var combW = new double[HistAccum.Buckets];
        var combL = new double[HistAccum.Buckets];
        var combA = new double[HistAccum.Buckets];
        var combB = new double[HistAccum.Buckets];
        double totalCombW = 0.0;
        int bestBucket = 0;
        double bestBucketW = -1.0;

        for (int i = 0; i < HistAccum.Buckets; i++)
        {
            double cw = 0.0, cl = 0.0, ca = 0.0, cb = 0.0;
            if (wMon > 0.0 && monAcc.W[i] > 0.0)
            {
                double norm = wMon / monAcc.TotalWeight;
                cw += monAcc.W[i] * norm;
                cl += monAcc.SumL[i] * norm;
                ca += monAcc.SumA[i] * norm;
                cb += monAcc.SumB[i] * norm;
            }
            if (wStrip > 0.0 && stripAcc.W[i] > 0.0)
            {
                double norm = wStrip / stripAcc.TotalWeight;
                cw += stripAcc.W[i] * norm;
                cl += stripAcc.SumL[i] * norm;
                ca += stripAcc.SumA[i] * norm;
                cb += stripAcc.SumB[i] * norm;
            }
            combW[i] = cw;
            combL[i] = cl;
            combA[i] = ca;
            combB[i] = cb;
            totalCombW += cw;
            if (cw > bestBucketW)
            {
                bestBucketW = cw;
                bestBucket = i;
            }
        }

        if (totalCombW <= 1e-9 || bestBucketW <= 1e-9)
        {
            outPayload.DominantL = (float)monAcc.MeanL;
            return outPayload;
        }

        const int strideSector = HistAccum.LBands * HistAccum.CBands;
        int winSector = bestBucket / strideSector;
        int prevSector = (winSector + HistAccum.HueSectors - 1) % HistAccum.HueSectors;
        int nextSector = (winSector + 1) % HistAccum.HueSectors;

        double clusterW = 0.0, clusterL = 0.0, clusterA = 0.0, clusterB = 0.0;
        int[] sectors = [prevSector, winSector, nextSector];
        foreach (int sec in sectors)
        {
            for (int sub = 0; sub < strideSector; sub++)
            {
                int idx = sec * strideSector + sub;
                clusterW += combW[idx];
                clusterL += combL[idx];
                clusterA += combA[idx];
                clusterB += combB[idx];
            }
        }

        if (clusterW <= 1e-9)
        {
            outPayload.DominantL = (float)monAcc.MeanL;
            return outPayload;
        }

        outPayload.DominantL = (float)(clusterL / clusterW);
        outPayload.DominantA = (float)(clusterA / clusterW);
        outPayload.DominantB = (float)(clusterB / clusterW);
        double clusterShare = clusterW / totalCombW;
        double richRatioScore = Math.Min(1.0, combinedRatio / 0.35);
        outPayload.Confidence = (float)Math.Clamp(0.45 * richRatioScore + 0.55 * clusterShare, 0.0, 1.0);
        outPayload.Flags |= WallpaperAnalysisFlags.HasHue;
        return outPayload;
    }

    private static float Lerp(float a, float b, float t) => a + (b - a) * t;

    private static float Smoothstep01(float edge0, float edge1, float value)
    {
        if (edge1 <= edge0)
        {
            return value >= edge1 ? 1.0f : 0.0f;
        }
        float t = Math.Clamp((value - edge0) / (edge1 - edge0), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    private static float NormalizeAngle(float rad)
    {
        if (!float.IsFinite(rad))
        {
            return 0.0f;
        }
        float h = rad % TwoPi;
        if (h < 0.0f)
        {
            h += TwoPi;
        }
        if (h >= TwoPi)
        {
            h = 0.0f;
        }
        return h;
    }

    private static (float R, float G, float B) OklabToLinearRgb(OklabColorF lab)
    {
        float l_ = lab.L + 0.3963377774f * lab.A + 0.2158037573f * lab.B;
        float m_ = lab.L - 0.1055613458f * lab.A - 0.0638541728f * lab.B;
        float s_ = lab.L - 0.0894841775f * lab.A - 1.2914855480f * lab.B;

        float l = l_ * l_ * l_;
        float m = m_ * m_ * m_;
        float s = s_ * s_ * s_;

        return (
            +4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s,
            -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s,
            -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s);
    }

    private static bool LinearInGamut((float R, float G, float B) rgb)
    {
        const float Eps = 1e-4f;
        return rgb.R >= -Eps && rgb.R <= 1.0f + Eps &&
               rgb.G >= -Eps && rgb.G <= 1.0f + Eps &&
               rgb.B >= -Eps && rgb.B <= 1.0f + Eps;
    }
}

public readonly record struct PreviewRectDip(double X, double Y, double W, double H, double CornerRadius);

public readonly record struct VerticalTrayPreviewPlan(
    int GlyphColumns,
    int GlyphRows,
    int VisibleGlyphCount,
    double GlyphFontSizeDip,
    double ClockFontSizeDip,
    double ColumnGapDip,
    double RowGapDip,
    double SectionGapDip,
    double MaxContentWidthDip,
    double MaxContentHeightDip,
    double EstimatedWidthDip,
    double EstimatedHeightDip,
    double InsetMarginDip);

public sealed record PreviewShapeLayoutResult(
    IReadOnlyList<PreviewRectDip> BgShapes,
    IReadOnlyList<PreviewRectDip> AppOrbRects,
    PreviewRectDip StartArea,
    PreviewRectDip AppsArea,
    PreviewRectDip TrayArea,
    PreviewRectDip BarBounds,
    bool IsVertical,
    bool IsDocked,
    float BarThickDip,
    float EdgeInsetDip,
    float BtnDip,
    float BtnGapDip,
    float TrayLenDip);

/// <summary>
/// Pure DPI-normalized (DIP) preview geometry layout matching GlassRenderer::BuildPreviewShapes.
/// </summary>
public static class PreviewShapeLayoutHelper
{
    public static double ComputeStartIconDimDip(PreviewRectDip startArea)
        => Math.Clamp(Math.Min(startArea.W, startArea.H) * 0.48, 12.0, 21.0);

    public static double ComputeCircleAppIconDimDip(PreviewRectDip orbArea)
        => Math.Clamp(Math.Min(orbArea.W, orbArea.H) * 0.56, 13.0, 24.0);

    public static double ComputeBarAppIconDimDip(bool isVertical, double thickDip)
        => isVertical
            ? Math.Clamp(thickDip * 0.50, 14.0, 22.0)
            : Math.Clamp(thickDip * 0.54, 15.0, 24.0);

    public static double ComputeAppGlyphFontSizeDip(double badgeSizeDip)
        => Math.Clamp(badgeSizeDip * 0.56, 8.0, 14.0);

    public static VerticalTrayPreviewPlan ComputeVerticalTrayPlan(PreviewRectDip trayArea)
    {
        double safeW = Math.Max(16.0, trayArea.W);
        double safeH = Math.Max(20.0, trayArea.H);
        double inset = Math.Clamp(Math.Min(safeW, safeH) * 0.10, 2.5, 5.0);
        double maxW = Math.Max(8.0, safeW - 2.0 * inset);
        double maxH = Math.Max(10.0, safeH - 2.0 * inset);

        double clockFont = Math.Clamp(Math.Min(maxW / 2.85, maxH * 0.27), 6.2, 9.0);
        double clockHeight = clockFont * 1.28;
        double clockWidth = Math.Min(maxW, clockFont * 2.68);
        double sectionGap = maxH >= 32.0 ? 2.5 : 1.5;
        double availGlyphH = Math.Max(6.0, maxH - clockHeight - sectionGap);

        int cols;
        int rows;
        int count;
        double colGap;
        double rowGap;
        double glyphFont;

        if (availGlyphH >= 34.0)
        {
            // Tall vertical tray: single vertical column of 4 status/bell glyphs above clock.
            cols = 1;
            rows = 4;
            count = 4;
            colGap = 0.0;
            rowGap = 2.0;
            glyphFont = Math.Clamp(
                Math.Min(maxW * 0.42, (availGlyphH - 3.0 * rowGap) / 4.2),
                6.0,
                9.0);
        }
        else if (availGlyphH >= 13.5 && maxW >= 14.5)
        {
            // Standard 180 DIP vertical preview tray: 2x2 grid (Wi-Fi, Volume / Battery, Bell) above clock.
            cols = 2;
            rows = 2;
            count = 4;
            colGap = maxW >= 20.0 ? 2.5 : 1.5;
            rowGap = availGlyphH >= 16.0 ? 1.5 : 1.0;
            glyphFont = Math.Clamp(
                Math.Min((maxW - colGap) * 0.46, (availGlyphH - rowGap) * 0.46),
                5.8,
                8.5);
        }
        else
        {
            // Ultra-compact vertical tray: 2 glyphs (Wi-Fi + Bell) above clock.
            cols = 2;
            rows = 1;
            count = 2;
            colGap = 2.0;
            rowGap = 0.0;
            glyphFont = Math.Clamp(
                Math.Min((maxW - colGap) * 0.46, availGlyphH * 0.88),
                5.5,
                8.0);
        }

        double glyphBlockW = cols * glyphFont + Math.Max(0, cols - 1) * colGap;
        double glyphBlockH = rows * glyphFont + Math.Max(0, rows - 1) * rowGap;
        double estW = Math.Min(maxW, Math.Max(glyphBlockW, clockWidth));
        double estH = Math.Min(maxH, glyphBlockH + sectionGap + clockHeight);

        return new VerticalTrayPreviewPlan(
            cols,
            rows,
            count,
            glyphFont,
            clockFont,
            colGap,
            rowGap,
            sectionGap,
            maxW,
            maxH,
            estW,
            estH,
            inset);
    }

    public static PreviewShapeLayoutResult Compute(
        in RoundlyConfigSnapshot cfg,
        TaskbarEdge edge,
        double widthPx,
        double heightPx,
        uint dpi = 96u,
        int? requestedAppCount = null)
    {
        float dpiScale = Math.Max(0.5f, dpi / 96.0f);
        float wDip = (float)(widthPx / dpiScale);
        float hDip = (float)(heightPx / dpiScale);
        return ComputeFromDip(in cfg, edge, wDip, hDip, requestedAppCount);
    }

    private static float SafeClamp(float value, float min, float max)
        => Math.Clamp(value, min, Math.Max(min, max));

    public static PreviewShapeLayoutResult ComputeFromDip(
        in RoundlyConfigSnapshot cfg,
        TaskbarEdge edge,
        float wDip,
        float hDip,
        int? requestedAppCount = null)
    {
        LayoutGeometryParams l = cfg.BaseLayout;
        var mode = (LayoutMode)l.Mode;
        bool isVertical = edge is TaskbarEdge.Left or TaskbarEdge.Right;
        bool isDocked = mode == LayoutMode.Docked;

        float mainLen = isVertical ? hDip : wDip;
        float crossLen = isVertical ? wDip : hDip;

        float sizeFactor = (TaskbarSizeMode)l.SizeMode switch
        {
            TaskbarSizeMode.Compact => 0.84f,
            TaskbarSizeMode.Spacious => 1.16f,
            TaskbarSizeMode.Custom => Math.Clamp(l.CustomThicknessPx / 48.0f, 0.72f, 1.38f),
            _ => 1.0f
        };

        float baseThick;
        float barThick;
        if (isVertical)
        {
            baseThick = SafeClamp(Math.Min(wDip, hDip) * 0.165f, 28.0f, 52.0f);
            barThick = SafeClamp(baseThick * sizeFactor, 26.0f, Math.Min(crossLen * 0.45f, 132.0f));
        }
        else
        {
            float dDip = SafeClamp(wDip * 0.082f, 32.0f, 44.0f);
            baseThick = Math.Min(dDip + 4.0f, hDip * 0.42f);
            barThick = SafeClamp(baseThick * sizeFactor, 30.0f, Math.Min(hDip * 0.45f, 56.0f));
        }

        float uiScale = isVertical
            ? SafeClamp(barThick / 48.0f, 0.72f, 1.35f)
            : 1.0f;

        float edgeInset = isDocked
            ? 0.0f
            : (isVertical
                ? SafeClamp(Math.Max(l.OuterMarginEdge, 3.0f) * uiScale * 1.4f, 6.0f, crossLen * 0.12f)
                : SafeClamp(Math.Max(l.OuterMarginEdge, 3.0f) * 2.0f, 12.0f, 16.0f));

        float crossStart = edge switch
        {
            TaskbarEdge.Left => edgeInset,
            TaskbarEdge.Top => edgeInset,
            TaskbarEdge.Right => Math.Max(0.0f, wDip - barThick - edgeInset),
            _ => Math.Max(0.0f, hDip - barThick - edgeInset)
        };

        PreviewRectDip MakeRect(float mainStart, float mainSize, float cornerR)
        {
            float rx = isVertical ? crossStart : mainStart;
            float ry = isVertical ? mainStart : crossStart;
            float rw = isVertical ? barThick : mainSize;
            float rh = isVertical ? mainSize : barThick;
            float cr = Math.Clamp(cornerR, 0.0f, Math.Min(rw, rh) * 0.5f);
            return new PreviewRectDip(rx, ry, rw, rh, cr);
        }

        float endMargin = isDocked
            ? 0.0f
            : (isVertical
                ? SafeClamp(l.OuterMarginEnds * uiScale, 8.0f, mainLen * 0.10f)
                : SafeClamp(l.OuterMarginEnds, 10.0f, 18.0f));
        float availMain = Math.Max(40.0f, mainLen - 2.0f * endMargin);
        float gap = isVertical
            ? SafeClamp(l.IslandGap * uiScale, 4.0f * uiScale, availMain * 0.055f)
            : SafeClamp(Math.Max(l.IslandGap, 6.0f), 6.0f, 10.0f);

        var bgShapes = new List<PreviewRectDip>(12);
        var appOrbRects = new List<PreviewRectDip>(8);
        PreviewRectDip startArea;
        PreviewRectDip appsArea;
        PreviewRectDip trayArea;
        PreviewRectDip barBounds;
        float outBtnDip = Math.Max(16.0f, barThick - 4.0f);
        float outBtnGap = 6.0f;
        float outTrayLen;

        if (mode == LayoutMode.Docked)
        {
            PreviewRectDip bar = MakeRect(0.0f, mainLen, 0.0f);
            bgShapes.Add(bar);
            barBounds = bar;

            float pad = SafeClamp(barThick * 0.16f, 4.0f, 10.0f);
            float startLen = isVertical ? barThick * 0.9f : SafeClamp(barThick * 1.0f, 32.0f, availMain * 0.16f);
            outTrayLen = isVertical ? barThick * 1.4f : SafeClamp(barThick * 2.45f, 90.0f, 120.0f);
            startArea = MakeRect(pad, startLen, 0.0f);
            trayArea = MakeRect(mainLen - pad - outTrayLen, outTrayLen, 0.0f);
            float maxDockedApps = Math.Max(barThick, mainLen - 2.0f * pad - startLen - outTrayLen - 2.0f * gap);
            float appsSpan = isVertical
                ? Math.Min(barThick * 2.4f, maxDockedApps)
                : SafeClamp(barThick * 4.8f, barThick * 3.2f, Math.Max(barThick * 3.2f, maxDockedApps));
            float minAppsOrigin = pad + startLen + gap;
            float maxAppsOrigin = Math.Max(minAppsOrigin, mainLen - pad - outTrayLen - gap - appsSpan);
            float appsOrigin = SafeClamp((mainLen - appsSpan) * 0.5f, minAppsOrigin, maxAppsOrigin);
            appsArea = MakeRect(appsOrigin, appsSpan, 0.0f);
        }
        else if (mode == LayoutMode.ChromebookPill && !isVertical)
        {
            bool isStadiumCap = l.CapsuleCornerRadius >= (barThick * 0.45f);
            float pillR = isStadiumCap ? (barThick * 0.5f) : Math.Clamp(l.CapsuleCornerRadius, 0.0f, barThick * 0.5f);
            outTrayLen = Math.Clamp(barThick * 2.45f, 90.0f, 120.0f);
            float pillStart = endMargin;
            float pillLen = availMain;
            PreviewRectDip bar = MakeRect(pillStart, pillLen, pillR);
            bgShapes.Add(bar);
            barBounds = bar;

            float pad = Math.Clamp(barThick * 0.14f, 4.0f, 10.0f);
            float startLen = barThick * 0.90f;
            startArea = MakeRect(pillStart + pad, startLen, pillR);
            trayArea = MakeRect(pillStart + pillLen - pad - outTrayLen, outTrayLen, pillR);
            float appsStart = pillStart + pad + startLen + gap * 0.5f;
            float appsSpan = Math.Max(barThick, (pillStart + pillLen - pad - outTrayLen - gap * 0.5f) - appsStart);
            appsArea = MakeRect(appsStart, appsSpan, pillR);
        }
        else if (mode == LayoutMode.Islands || (mode == LayoutMode.ChromebookPill && isVertical))
        {
            float scaledCapsR = isVertical ? (l.CapsuleCornerRadius * uiScale) : l.CapsuleCornerRadius;
            bool isPillVertStadium = (mode == LayoutMode.ChromebookPill) && (scaledCapsR >= (barThick * 0.45f));
            float radius = isPillVertStadium
                ? (barThick * 0.5f)
                : Math.Clamp(scaledCapsR, 0.0f, barThick * 0.5f);
            float startLen = isVertical
                ? SafeClamp(barThick * 0.88f, 22.0f, availMain * 0.18f)
                : SafeClamp(barThick * 1.10f, 28.0f, availMain * 0.20f);
            outTrayLen = isVertical
                ? SafeClamp(availMain * 0.21f, barThick * 1.05f, barThick * 1.65f)
                : SafeClamp(barThick * 2.45f, 90.0f, 120.0f);
            float maxApps = Math.Max(24.0f, availMain - startLen - outTrayLen - 2.0f * gap);
            float appsLen = isVertical
                ? Math.Min(maxApps * 0.82f, availMain * 0.44f)
                : Math.Min(maxApps, availMain * 0.48f);

            float s0 = endMargin;
            float s2 = mainLen - endMargin - outTrayLen;
            float minCenter = s0 + startLen + gap;
            float maxCenter = Math.Max(minCenter, s2 - gap - appsLen);
            float s1 = Math.Clamp((mainLen - appsLen) * 0.5f, minCenter, maxCenter);

            startArea = MakeRect(s0, startLen, radius);
            appsArea = MakeRect(s1, appsLen, radius);
            trayArea = MakeRect(s2, outTrayLen, radius);
            bgShapes.Add(startArea);
            bgShapes.Add(appsArea);
            bgShapes.Add(trayArea);
            barBounds = MakeRect(s0, (s2 + outTrayLen) - s0, radius);
        }
        else
        {
            bool compactVertPreview = isVertical && (hDip < 360.0f);
            float rawBtnSize = isVertical ? (barThick - 4.0f * uiScale) : (barThick - 4.0f);
            float btnSize = isVertical
                ? (compactVertPreview
                    ? SafeClamp(rawBtnSize, 16.0f, (availMain * 0.84f) / 6.2f)
                    : Math.Max(16.0f, rawBtnSize))
                : SafeClamp(rawBtnSize, 28.0f, 44.0f);
            outBtnDip = btnSize;

            float btnCrossOff = (barThick - btnSize) * 0.5f;
            float btnGap = isVertical
                ? (compactVertPreview
                    ? SafeClamp(l.AppButtons.Margin * 2.0f * uiScale, 3.5f * uiScale, 6.0f * uiScale)
                    : Math.Max(l.AppButtons.Margin * 2.0f * uiScale, 5.0f * uiScale))
                : SafeClamp(Math.Max(l.AppButtons.Margin * 2.0f, 6.0f), 6.0f, 8.0f);
            outBtnGap = btnGap;

            float grpGap = isVertical
                ? (compactVertPreview
                    ? SafeClamp(Math.Max(gap, btnGap), btnGap, 8.5f * uiScale)
                    : Math.Max(gap, btnGap))
                : SafeClamp(Math.Max(l.IslandGap, btnGap), 6.0f, 10.0f);

            outTrayLen = isVertical
                ? SafeClamp(availMain * 0.21f, btnSize * 1.35f, btnSize * 1.75f)
                : SafeClamp(btnSize * 2.65f, 94.0f, 116.0f);

            PreviewRectDip MakeBtn(float mainStart, float cornerR)
            {
                float rx = isVertical ? (crossStart + btnCrossOff) : mainStart;
                float ry = isVertical ? mainStart : (crossStart + btnCrossOff);
                float cr = Math.Clamp(cornerR, 0.0f, btnSize * 0.5f);
                return new PreviewRectDip(rx, ry, btnSize, btnSize, cr);
            }

            float ResolveElemRadiusDip(in ElementStyleParams st, float w, float h) => (ElementShapeKind)st.Shape switch
            {
                ElementShapeKind.Circle => Math.Min(w, h) * 0.5f,
                ElementShapeKind.Square => 0.0f,
                ElementShapeKind.Capsule => Math.Min(w, h) * 0.5f,
                ElementShapeKind.Squircle => Math.Clamp(st.CornerRadius * uiScale, 0.0f, Math.Min(w, h) * 0.5f),
                _ => Math.Clamp(l.CapsuleCornerRadius * uiScale, 0.0f, Math.Min(w, h) * 0.5f)
            };

            float maxAppsSpan = Math.Max(btnSize, availMain - btnSize - outTrayLen - 2.0f * grpGap);
            int desiredMax = isVertical ? 3 : 5;
            int maxFit = Math.Max(1, (int)((maxAppsSpan + btnGap) / (btnSize + btnGap)));
            int cap = requestedAppCount.HasValue
                ? Math.Min(maxFit, PreviewAppCountMath.Clamp(requestedAppCount.Value))
                : Math.Min(maxFit, desiredMax);
            int nApps = Math.Clamp(cap, 1, maxFit);
            float appsSpan = nApps * btnSize + (nApps - 1) * btnGap;

            float startPos = endMargin;
            float trayPos = mainLen - endMargin - outTrayLen;
            float minApps = startPos + btnSize + grpGap;
            float maxApps = Math.Max(minApps, trayPos - grpGap - appsSpan);
            float appsStart = Math.Clamp((mainLen - appsSpan) * 0.5f, minApps, maxApps);

            startArea = MakeBtn(startPos, ResolveElemRadiusDip(in l.StartButton, btnSize, btnSize));
            bgShapes.Add(startArea);

            float appR = ResolveElemRadiusDip(in l.AppButtons, btnSize, btnSize);
            for (int i = 0; i < nApps; i++)
            {
                PreviewRectDip orb = MakeBtn(appsStart + i * (btnSize + btnGap), appR);
                appOrbRects.Add(orb);
                bgShapes.Add(orb);
            }

            float trayR = isVertical
                ? ResolveElemRadiusDip(in l.TrayArea, barThick, outTrayLen)
                : ResolveElemRadiusDip(in l.TrayArea, outTrayLen, barThick);
            trayArea = MakeRect(trayPos, outTrayLen, trayR);
            bgShapes.Add(trayArea);

            appsArea = MakeRect(appsStart, appsSpan, appR);
            barBounds = MakeRect(startPos, (trayPos + outTrayLen) - startPos, appR);
        }

        return new PreviewShapeLayoutResult(
            bgShapes,
            appOrbRects,
            startArea,
            appsArea,
            trayArea,
            barBounds,
            isVertical,
            isDocked,
            barThick,
            edgeInset,
            outBtnDip,
            outBtnGap,
            outTrayLen);
    }
}

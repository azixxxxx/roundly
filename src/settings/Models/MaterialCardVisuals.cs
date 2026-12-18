using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using Microsoft.Win32;
using Roundly.Settings.Interop;

namespace Roundly.Settings.Models;

/// <summary>
/// Computes responsive column layout (5-across vs 3+2) for Material cards using
/// localized word lengths, DPI/text scaling, and available container width so
/// labels never truncate with ellipsis or break mid-word.
/// </summary>
public static partial class MaterialCardLayoutHelper
{
    public const double DefaultColumnSpacingDip = 8.0;
    public const double DefaultCardChromeDip = 18.0;

    public static double EstimateWordWidthDip(string text, double fontSizeDip = 11.0, double textScaleFactor = 1.0)
    {
        if (string.IsNullOrEmpty(text))
        {
            return 0.0;
        }

        double scale = (fontSizeDip / 11.0) * Math.Clamp(textScaleFactor, 0.85, 3.0);
        double width = 0.0;
        foreach (char ch in text)
        {
            double em = ch switch
            {
                ' ' or '\u00A0' => 3.1,
                'i' or 'l' or 'I' or '1' or '.' or ',' => 3.5,
                'j' or 't' or 'f' or 'r' or '-' => 4.2,
                'W' or 'M' or 'm' or 'w' or '\u0416' or '\u0436' or '\u0428' or '\u0448' or '\u0429' or '\u0449' or '\u0424' or '\u0444' or '\u042E' or '\u044E' => 8.2,
                >= 'A' and <= 'Z' => 6.8,
                >= '\u0410' and <= '\u042F' => 6.9,
                >= '0' and <= '9' => 6.0,
                _ => 5.7
            };
            width += em * scale;
        }

        return width + 2.0;
    }

    public static double ComputeMaxRequiredLineWidthDip(
        string label,
        Func<string, double>? measureDip = null,
        double fontSizeDip = 11.0,
        double textScaleFactor = 1.0)
    {
        if (string.IsNullOrWhiteSpace(label))
        {
            return 0.0;
        }

        Func<string, double> measure = measureDip ?? (s => EstimateWordWidthDip(s, fontSizeDip, textScaleFactor));
        string[] tokens = label.Split(' ', StringSplitOptions.RemoveEmptyEntries);
        if (tokens.Length == 0)
        {
            return 0.0;
        }

        double maxToken = 0.0;
        for (int i = 0; i < tokens.Length; i++)
        {
            maxToken = Math.Max(maxToken, measure(tokens[i]));
        }

        if (tokens.Length == 1)
        {
            return maxToken;
        }

        double bestTwoLine = measure(string.Join(" ", tokens));
        for (int split = 1; split < tokens.Length; split++)
        {
            string first = string.Join(" ", tokens, 0, split);
            string second = string.Join(" ", tokens, split, tokens.Length - split);
            double maxOfSplit = Math.Max(measure(first), measure(second));
            if (maxOfSplit < bestTwoLine)
            {
                bestTwoLine = maxOfSplit;
            }
        }

        return Math.Max(maxToken, bestTwoLine);
    }

    public static bool FitsInTwoLinesWithoutTrimming(
        string label,
        double availableTextWidthDip,
        Func<string, double>? measureDip = null,
        double fontSizeDip = 11.0,
        double textScaleFactor = 1.0)
    {
        if (string.IsNullOrWhiteSpace(label))
        {
            return true;
        }

        Func<string, double> measure = measureDip ?? (s => EstimateWordWidthDip(s, fontSizeDip, textScaleFactor));
        string[] tokens = label.Split(' ', StringSplitOptions.RemoveEmptyEntries);
        if (tokens.Length == 0)
        {
            return true;
        }

        for (int i = 0; i < tokens.Length; i++)
        {
            if (measure(tokens[i]) > availableTextWidthDip)
            {
                return false;
            }
        }

        if (tokens.Length == 1)
        {
            return measure(tokens[0]) <= availableTextWidthDip;
        }

        // Greedy 2-line WrapWholeWords simulation matching XAML layout engine.
        int linesUsed = 1;
        string currentLine = tokens[0];
        for (int i = 1; i < tokens.Length; i++)
        {
            string candidate = currentLine + " " + tokens[i];
            if (measure(candidate) <= availableTextWidthDip)
            {
                currentLine = candidate;
            }
            else
            {
                linesUsed++;
                if (linesUsed > 2)
                {
                    return false;
                }
                currentLine = tokens[i];
            }
        }

        return linesUsed <= 2;
    }

    public static int ChooseColumnCount(
        double gridWidthDip,
        IReadOnlyList<string> labels,
        Func<string, double>? measureDip = null,
        double fontSizeDip = 11.0,
        double textScaleFactor = 1.0,
        double columnSpacingDip = DefaultColumnSpacingDip,
        double cardChromeDip = DefaultCardChromeDip)
    {
        if (gridWidthDip < 32.0 || labels.Count == 0)
        {
            return 5;
        }

        Func<string, double> measure = measureDip ?? (s => EstimateWordWidthDip(s, fontSizeDip, textScaleFactor));
        const double SafetyMarginDip = 2.0;

        bool AllLabelsFitForColumns(int columns)
        {
            double textW = ((gridWidthDip - (columns - 1) * columnSpacingDip) / columns) - cardChromeDip;
            if (textW <= 20.0)
            {
                return false;
            }
            for (int i = 0; i < labels.Count; i++)
            {
                if (!FitsInTwoLinesWithoutTrimming(labels[i], textW - SafetyMarginDip, measure, fontSizeDip, textScaleFactor))
                {
                    return false;
                }
            }
            return true;
        }

        if (AllLabelsFitForColumns(5))
        {
            return 5;
        }
        return AllLabelsFitForColumns(3) ? 3 : 2;
    }
}

/// <summary>
/// Generates 5 cached BGRA8 miniature card thumbnails sharing ONE high-contrast desktop
/// wallpaper crop (or a rich atmospheric depth ramp on uniform/black solid desktops).
/// Zero GPU SwapChain allocations.
/// </summary>
public static partial class MaterialCardThumbnailRenderer
{
    public const int ThumbWidth = 144;
    public const int ThumbHeight = 76;

    private const uint SpiGetDeskWallpaper = 0x0073u;

    [LibraryImport("user32.dll", EntryPoint = "SystemParametersInfoW", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static unsafe partial bool SystemParametersInfoW(uint uiAction, uint uiParam, char* pvParam, uint fWinIni);

    public static readonly MaterialId[] OrderedMaterials =
    [
        MaterialId.LiquidGlass,
        MaterialId.Mica,
        MaterialId.MicaAlt,
        MaterialId.Acrylic,
        MaterialId.Blur
    ];

    public static unsafe bool TryReadDesktopWallpaperInfo(out string wallpaperPath, out long timestampUtcTicks, out uint solidColorRgb)
    {
        wallpaperPath = string.Empty;
        timestampUtcTicks = 0L;
        solidColorRgb = ReadDesktopBackgroundRgb();

        char* buf = stackalloc char[260];
        if (SystemParametersInfoW(SpiGetDeskWallpaper, 260u, buf, 0u))
        {
            string raw = new string(buf).TrimEnd('\0').Trim();
            if (!string.IsNullOrEmpty(raw) && File.Exists(raw))
            {
                wallpaperPath = raw;
            }
        }

        if (string.IsNullOrEmpty(wallpaperPath))
        {
            try
            {
                using RegistryKey? key = Registry.CurrentUser.OpenSubKey(@"Control Panel\Desktop");
                if (key?.GetValue("WallPaper") is string regPath &&
                    !string.IsNullOrWhiteSpace(regPath) &&
                    File.Exists(regPath))
                {
                    wallpaperPath = regPath;
                }
            }
            catch
            {
            }
        }

        if (!string.IsNullOrEmpty(wallpaperPath))
        {
            try
            {
                timestampUtcTicks = File.GetLastWriteTimeUtc(wallpaperPath).Ticks;
            }
            catch
            {
                timestampUtcTicks = 0L;
            }
            return true;
        }

        return false;
    }

    private static uint ReadDesktopBackgroundRgb()
    {
        try
        {
            using RegistryKey? key = Registry.CurrentUser.OpenSubKey(@"Control Panel\Colors");
            if (key?.GetValue("Background") is string raw)
            {
                string[] parts = raw.Split(' ', StringSplitOptions.RemoveEmptyEntries);
                if (parts.Length >= 3 &&
                    byte.TryParse(parts[0], NumberStyles.Integer, CultureInfo.InvariantCulture, out byte r) &&
                    byte.TryParse(parts[1], NumberStyles.Integer, CultureInfo.InvariantCulture, out byte g) &&
                    byte.TryParse(parts[2], NumberStyles.Integer, CultureInfo.InvariantCulture, out byte b))
                {
                    return ((uint)r << 16) | ((uint)g << 8) | b;
                }
            }
        }
        catch
        {
        }
        return (18u << 16) | (22u << 8) | 30u;
    }

    public static byte[] PickContrastingCrop(
        ReadOnlySpan<byte> imageBgra,
        int imgW,
        int imgH,
        int strideBytes,
        bool systemLight,
        uint solidColorRgb = 0x0012161Eu,
        int targetW = ThumbWidth,
        int targetH = ThumbHeight)
    {
        int w = Math.Max(32, targetW);
        int h = Math.Max(20, targetH);

        if (imgW < 4 || imgH < 4 || strideBytes < imgW * 4 || imageBgra.Length < (imgH - 1) * strideBytes + imgW * 4)
        {
            return BuildSyntheticDepthCrop(w, h, systemLight, solidColorRgb);
        }

        double targetAspect = (double)w / h;
        double imgAspect = (double)imgW / imgH;

        float baseCropW;
        float baseCropH;
        if (imgAspect > targetAspect)
        {
            baseCropH = imgH;
            baseCropW = (float)(imgH * targetAspect);
        }
        else
        {
            baseCropW = imgW;
            baseCropH = (float)(imgW / targetAspect);
        }

        // Use a balanced zoom window so horizons spanning light and dark regions remain bold inside small cards.
        float zoom = Math.Min(imgW, imgH) >= 120 ? 0.78f : 1.0f;
        float winW = Math.Clamp(baseCropW * zoom, Math.Min(imgW, 16f), imgW);
        float winH = Math.Clamp(winW / (float)targetAspect, Math.Min(imgH, 10f), imgH);
        winW = Math.Min(imgW, winH * (float)targetAspect);

        float maxStartX = Math.Max(0.0f, imgW - winW);
        float maxStartY = Math.Max(0.0f, imgH - winH);

        float bestScore = -1.0f;
        float bestX0 = maxStartX * 0.5f;
        float bestY0 = maxStartY * 0.50f;
        float minGlobalL = 1.0f;
        float maxGlobalL = 0.0f;

        const int GridSteps = 4;
        Span<float> prevRowL = stackalloc float[12];
        for (int gy = 0; gy < GridSteps; gy++)
        {
            float fy = GridSteps > 1 ? gy / (float)(GridSteps - 1) : 0.5f;
            float y0 = maxStartY * fy;
            for (int gx = 0; gx < GridSteps; gx++)
            {
                float fx = GridSteps > 1 ? gx / (float)(GridSteps - 1) : 0.5f;
                float x0 = maxStartX * fx;

                float sumL = 0.0f;
                float sumL2 = 0.0f;
                float sumGrad = 0.0f;
                float winMinL = 1.0f;
                float winMaxL = 0.0f;
                int darkCount = 0;
                int lightCount = 0;
                float prevL = 0.0f;
                int count = 0;

                for (int sy = 0; sy < 8; sy++)
                {
                    int py = Math.Clamp((int)(y0 + ((sy + 0.5f) / 8.0f) * winH), 0, imgH - 1);
                    int rowOff = py * strideBytes;
                    for (int sx = 0; sx < 12; sx++)
                    {
                        int px = Math.Clamp((int)(x0 + ((sx + 0.5f) / 12.0f) * winW), 0, imgW - 1);
                        int off = rowOff + px * 4;
                        float lum = (0.0722f * imageBgra[off] + 0.7152f * imageBgra[off + 1] + 0.2126f * imageBgra[off + 2]) / 255.0f;
                        minGlobalL = Math.Min(minGlobalL, lum);
                        maxGlobalL = Math.Max(maxGlobalL, lum);
                        winMinL = Math.Min(winMinL, lum);
                        winMaxL = Math.Max(winMaxL, lum);
                        if (lum < 0.42f) darkCount++;
                        if (lum > 0.55f) lightCount++;
                        sumL += lum;
                        sumL2 += lum * lum;
                        if (sx > 0)
                        {
                            sumGrad += MathF.Abs(lum - prevL);
                        }
                        if (sy > 0)
                        {
                            sumGrad += MathF.Abs(lum - prevRowL[sx]);
                        }
                        prevRowL[sx] = lum;
                        prevL = lum;
                        count++;
                    }
                }

                float mean = sumL / count;
                float variance = Math.Max(0.0f, (sumL2 / count) - mean * mean);
                float stdDev = MathF.Sqrt(variance);
                float winRange = winMaxL - winMinL;
                float darkFrac = darkCount / (float)count;
                float lightFrac = lightCount / (float)count;
                // Reward regions containing BOTH dark and bright zones + crisp edges + variance.
                float bimodalSpan = 4.0f * darkFrac * lightFrac;
                float score = bimodalSpan * 0.45f + winRange * 0.40f + stdDev * 1.4f + (sumGrad / count) * 0.65f;
                if (score > bestScore)
                {
                    bestScore = score;
                    bestX0 = x0;
                    bestY0 = y0;
                }
            }
        }

        if ((maxGlobalL - minGlobalL) < 0.025f)
        {
            int centerOff = (imgH / 2) * strideBytes + (imgW / 2) * 4;
            uint sampleRgb = ((uint)imageBgra[centerOff + 2] << 16) | ((uint)imageBgra[centerOff + 1] << 8) | imageBgra[centerOff];
            return BuildSyntheticDepthCrop(w, h, systemLight, sampleRgb);
        }

        var crop = new byte[w * h * 4];
        for (int y = 0; y < h; y++)
        {
            float srcY = bestY0 + ((y + 0.5f) / h) * winH;
            int iy0 = Math.Clamp((int)MathF.Floor(srcY), 0, imgH - 1);
            int iy1 = Math.Clamp(iy0 + 1, 0, imgH - 1);
            float ty = Math.Clamp(srcY - iy0, 0.0f, 1.0f);

            for (int x = 0; x < w; x++)
            {
                float srcX = bestX0 + ((x + 0.5f) / w) * winW;
                int ix0 = Math.Clamp((int)MathF.Floor(srcX), 0, imgW - 1);
                int ix1 = Math.Clamp(ix0 + 1, 0, imgW - 1);
                float tx = Math.Clamp(srcX - ix0, 0.0f, 1.0f);

                int p00 = iy0 * strideBytes + ix0 * 4;
                int p10 = iy0 * strideBytes + ix1 * 4;
                int p01 = iy1 * strideBytes + ix0 * 4;
                int p11 = iy1 * strideBytes + ix1 * 4;

                float w00 = (1.0f - tx) * (1.0f - ty);
                float w10 = tx * (1.0f - ty);
                float w01 = (1.0f - tx) * ty;
                float w11 = tx * ty;

                int dst = (y * w + x) * 4;
                crop[dst + 0] = (byte)Math.Clamp((int)MathF.Round(w00 * imageBgra[p00] + w10 * imageBgra[p10] + w01 * imageBgra[p01] + w11 * imageBgra[p11]), 0, 255);
                crop[dst + 1] = (byte)Math.Clamp((int)MathF.Round(w00 * imageBgra[p00 + 1] + w10 * imageBgra[p10 + 1] + w01 * imageBgra[p01 + 1] + w11 * imageBgra[p11 + 1]), 0, 255);
                crop[dst + 2] = (byte)Math.Clamp((int)MathF.Round(w00 * imageBgra[p00 + 2] + w10 * imageBgra[p10 + 2] + w01 * imageBgra[p01 + 2] + w11 * imageBgra[p11 + 2]), 0, 255);
                crop[dst + 3] = 255;
            }
        }

        return crop;
    }

    public static byte[] BuildSyntheticDepthCrop(int width, int height, bool systemLight, uint baseRgb = 0)
    {
        int w = Math.Max(32, width);
        int h = Math.Max(20, height);
        float br = ((baseRgb >> 16) & 0xFF) / 255.0f;
        float bg = ((baseRgb >> 8) & 0xFF) / 255.0f;
        float bb = (baseRgb & 0xFF) / 255.0f;

        float lum = 0.2126f * br + 0.7152f * bg + 0.0722f * bb;
        bool brightBase = systemLight || lum > 0.55f;

        SrgbColorF cTop = brightBase
            ? new SrgbColorF(Math.Clamp(br * 0.45f + 0.42f, 0.55f, 0.88f), Math.Clamp(bg * 0.45f + 0.47f, 0.62f, 0.92f), Math.Clamp(bb * 0.45f + 0.52f, 0.68f, 0.96f))
            : new SrgbColorF(Math.Clamp(br * 0.55f + 0.05f, 0.04f, 0.28f), Math.Clamp(bg * 0.55f + 0.08f, 0.07f, 0.34f), Math.Clamp(bb * 0.55f + 0.13f, 0.11f, 0.42f));
        SrgbColorF cMid = brightBase
            ? new SrgbColorF(Math.Clamp(br * 0.40f + 0.50f, 0.68f, 0.95f), Math.Clamp(bg * 0.40f + 0.54f, 0.74f, 0.97f), Math.Clamp(bb * 0.40f + 0.56f, 0.78f, 0.99f))
            : new SrgbColorF(Math.Clamp(br * 0.60f + 0.14f, 0.12f, 0.45f), Math.Clamp(bg * 0.60f + 0.22f, 0.18f, 0.52f), Math.Clamp(bb * 0.60f + 0.32f, 0.26f, 0.62f));
        SrgbColorF cBot = brightBase
            ? new SrgbColorF(0.84f, 0.90f, 0.96f)
            : new SrgbColorF(0.06f, 0.09f, 0.14f);

        var crop = new byte[w * h * 4];
        for (int y = 0; y < h; y++)
        {
            float v = y / (float)Math.Max(1, h - 1);
            for (int x = 0; x < w; x++)
            {
                float u = x / (float)Math.Max(1, w - 1);
                float ridge = 0.5f + 0.14f * MathF.Sin(u * 4.5f + 0.6f) + 0.06f * MathF.Cos(u * 9.0f);
                float band = MathF.Exp(-MathF.Pow((v - ridge) * 4.2f, 2.0f));
                float diag = Math.Clamp(0.65f * v + 0.35f * (1.0f - u), 0.0f, 1.0f);

                float r = Lerp(cTop.R, cBot.R, diag) + (cMid.R - cTop.R) * band * 0.85f;
                float g = Lerp(cTop.G, cBot.G, diag) + (cMid.G - cTop.G) * band * 0.85f;
                float b = Lerp(cTop.B, cBot.B, diag) + (cMid.B - cTop.B) * band * 0.85f;

                int off = (y * w + x) * 4;
                crop[off + 0] = (byte)Math.Clamp((int)MathF.Round(b * 255.0f), 0, 255);
                crop[off + 1] = (byte)Math.Clamp((int)MathF.Round(g * 255.0f), 0, 255);
                crop[off + 2] = (byte)Math.Clamp((int)MathF.Round(r * 255.0f), 0, 255);
                crop[off + 3] = 255;
            }
        }
        return crop;
    }

    /// <summary>
    /// Renders all 5 primary Material thumbnails in OrderedMaterials order:
    /// [0] Liquid Glass, [1] Mica, [2] Mica Alt, [3] WinUI 3 Acrylic, [4] WinUI 3 Blur.
    /// </summary>
    public static byte[][] RenderAllThumbnails(
        ReadOnlySpan<byte> cropBgra,
        int width,
        int height,
        in RoundlyWallpaperAnalysisPayload analysis,
        bool systemLight,
        bool appsLight,
        bool adaptiveWallpaperColor)
    {
        int w = Math.Max(32, width);
        int h = Math.Max(20, height);
        byte[] baseCrop = cropBgra.Length >= w * h * 4
            ? cropBgra[..(w * h * 4)].ToArray()
            : BuildSyntheticDepthCrop(w, h, systemLight);

        float[] baseLinear = ToLinearRgbPlanar(baseCrop, w, h);
        float[] softBlur = BoxBlurLinear(baseLinear, w, h, radius: 2);
        float[] mediumBlur = BoxBlurLinear(baseLinear, w, h, radius: 5);
        float[] deepBlur = BoxBlurLinear(baseLinear, w, h, radius: 11);

        var results = new byte[OrderedMaterials.Length][];
        for (int i = 0; i < OrderedMaterials.Length; i++)
        {
            MaterialId id = OrderedMaterials[i];
            GlassMaterialParams mat = id == MaterialId.LiquidGlass
                ? PresetCatalog.MakeLiquidGlassMaterial(35)
                : PresetCatalog.MakeMaterial(id);

            ResolvedMaterialAppearance resolved = AppearanceResolver.ResolveMaterialAppearance(
                in mat,
                in analysis,
                systemLight,
                adaptiveWallpaperColor,
                customOverride: false);

            results[i] = RenderSingleMaterialThumbnail(
                id,
                w,
                h,
                baseLinear,
                softBlur,
                mediumBlur,
                deepBlur,
                in resolved,
                systemLight,
                appsLight);
        }

        return results;
    }

    private static byte[] RenderSingleMaterialThumbnail(
        MaterialId id,
        int w,
        int h,
        float[] crispBg,
        float[] softBlur,
        float[] mediumBlur,
        float[] deepBlur,
        in ResolvedMaterialAppearance resolved,
        bool systemLight,
        bool appsLight)
    {
        var output = new byte[w * h * 4];

        float cx = w * 0.5f;
        float cy = h * 0.5f;
        float halfW = w * 0.39f; // ~78% pill width leaving visible wallpaper context and clean top-right badge clearance
        float halfH = h * 0.5f - Math.Max(7.0f, h * 0.16f);
        float cornerR = Math.Clamp(Math.Min(halfW, halfH) * 0.52f, 6.0f, 13.0f);

        float tintLinR = AppearanceResolver.SrgbToLinear(resolved.Tint.R);
        float tintLinG = AppearanceResolver.SrgbToLinear(resolved.Tint.G);
        float tintLinB = AppearanceResolver.SrgbToLinear(resolved.Tint.B);
        float strokeLinR = AppearanceResolver.SrgbToLinear(resolved.Stroke.R);
        float strokeLinG = AppearanceResolver.SrgbToLinear(resolved.Stroke.G);
        float strokeLinB = AppearanceResolver.SrgbToLinear(resolved.Stroke.B);

        const float LensWidthPx = 9.5f;

        for (int y = 0; y < h; y++)
        {
            for (int x = 0; x < w; x++)
            {
                float px = x + 0.5f;
                float py = y + 0.5f;
                float sdf = RoundedRectSdf(px - cx, py - cy, halfW, halfH, cornerR, out float gradX, out float gradY);
                float cov = Math.Clamp(0.5f - sdf, 0.0f, 1.0f);

                int idx3 = (y * w + x) * 3;
                float outR = crispBg[idx3];
                float outG = crispBg[idx3 + 1];
                float outB = crispBg[idx3 + 2];

                if (cov > 0.001f)
                {
                    float edgeDist = Math.Max(0.0f, -sdf);
                    float matR;
                    float matG;
                    float matB;

                    if (id == MaterialId.LiquidGlass)
                    {
                        float u = Math.Clamp(1.0f - edgeDist / LensWidthPx, 0.0f, 1.0f);
                        float shiftPx = 5.4f * MathF.Pow(u, 1.55f);
                        float sampX = px - gradX * shiftPx;
                        float sampY = py - gradY * shiftPx;
                        (float cR, float cG, float cB) = SampleLinearBilinear(softBlur, w, h, sampX, sampY);
                        (float fR, float fG, float fB) = SampleLinearBilinear(mediumBlur, w, h, sampX, sampY);

                        float frostMix = 0.35f + 0.25f * u * u;
                        float bgR = Lerp(cR, fR, frostMix);
                        float bgG = Lerp(cG, fG, frostMix);
                        float bgB = Lerp(cB, fB, frostMix);

                        // Apply soft glass luminosity + subtle adaptive tint while keeping clear depth.
                        (float lr, float lg, float lb) = ApplyLuminosityAndTint(
                            bgR, bgG, bgB,
                            tintLinR, tintLinG, tintLinB,
                            resolved.LuminosityOpacity,
                            Math.Min(0.24f, resolved.TintOpacity));

                        // Twin diagonal glints + curved optical rim highlight along bezel.
                        float normX = (px - cx) / Math.Max(1.0f, halfW);
                        float normY = (py - cy) / Math.Max(1.0f, halfH);
                        float lightDot = Math.Clamp(-(gradX * 0.65f + gradY * 0.76f), 0.0f, 1.0f);
                        float oppDot = Math.Clamp((gradX * 0.65f + gradY * 0.76f), 0.0f, 1.0f);
                        float rimFactor = MathF.Exp(-edgeDist * 0.42f) * (0.28f + 0.72f * MathF.Pow(lightDot, 1.6f));
                        float oppRim = MathF.Exp(-edgeDist * 0.52f) * MathF.Pow(oppDot, 2.2f);
                        float diagGlint = MathF.Exp(-MathF.Pow((normX * 0.55f + normY * 0.83f + 0.32f) * 3.8f, 2.0f)) * 0.07f
                                        + MathF.Exp(-MathF.Pow((normX * 0.55f + normY * 0.83f - 0.58f) * 4.4f, 2.0f)) * 0.045f;

                        float rimLift = systemLight ? 0.38f : 0.48f;
                        matR = lr + rimFactor * rimLift + oppRim * 0.16f + diagGlint;
                        matG = lg + rimFactor * (rimLift * 1.04f) + oppRim * 0.20f + diagGlint;
                        matB = lb + rimFactor * (rimLift * 1.12f) + oppRim * 0.26f + diagGlint * 1.08f;

                        // Crisp optical stroke on the outermost 1.3px bezel.
                        float rimBorder = Math.Clamp(1.35f - edgeDist, 0.0f, 1.0f);
                        float strokeW = rimBorder * Math.Max(0.45f, resolved.StrokeOpacity + 0.28f);
                        matR = Lerp(matR, strokeLinR, strokeW);
                        matG = Lerp(matG, strokeLinG, strokeW);
                        matB = Lerp(matB, strokeLinB, strokeW);
                    }
                    else if (id is MaterialId.Mica or MaterialId.MicaAlt)
                    {
                        float bgR = deepBlur[idx3];
                        float bgG = deepBlur[idx3 + 1];
                        float bgB = deepBlur[idx3 + 2];

                        (matR, matG, matB) = ApplyLuminosityAndTint(
                            bgR, bgG, bgB,
                            tintLinR, tintLinG, tintLinB,
                            resolved.LuminosityOpacity,
                            resolved.TintOpacity);

                        float strokeOp = systemLight
                            ? Math.Max(0.14f, resolved.StrokeOpacity)
                            : Math.Clamp(resolved.StrokeOpacity + 0.06f, 0.12f, 0.16f);
                        float border = Math.Clamp(1.1f - edgeDist, 0.0f, 1.0f) * strokeOp;
                        matR = Lerp(matR, strokeLinR, border);
                        matG = Lerp(matG, strokeLinG, border);
                        matB = Lerp(matB, strokeLinB, border);
                    }
                    else if (id == MaterialId.Acrylic)
                    {
                        float bgR = mediumBlur[idx3];
                        float bgG = mediumBlur[idx3 + 1];
                        float bgB = mediumBlur[idx3 + 2];

                        (matR, matG, matB) = ApplyLuminosityAndTint(
                            bgR, bgG, bgB,
                            tintLinR, tintLinG, tintLinB,
                            resolved.LuminosityOpacity,
                            resolved.TintOpacity);

                        float border = Math.Clamp(1.25f - edgeDist, 0.0f, 1.0f) * Math.Max(0.28f, resolved.StrokeOpacity + 0.14f);
                        matR = Lerp(matR, strokeLinR, border);
                        matG = Lerp(matG, strokeLinG, border);
                        matB = Lerp(matB, strokeLinB, border);
                    }
                    else
                    {
                        // WinUI 3 Blur: lighter translucent real-time blur, zero noise, zero luminosity flatten.
                        float bgR = Lerp(softBlur[idx3], mediumBlur[idx3], 0.45f);
                        float bgG = Lerp(softBlur[idx3 + 1], mediumBlur[idx3 + 1], 0.45f);
                        float bgB = Lerp(softBlur[idx3 + 2], mediumBlur[idx3 + 2], 0.45f);

                        float op = Math.Clamp(resolved.TintOpacity, 0.12f, 0.28f);
                        matR = Lerp(bgR, tintLinR, op);
                        matG = Lerp(bgG, tintLinG, op);
                        matB = Lerp(bgB, tintLinB, op);

                        float border = Math.Clamp(1.1f - edgeDist, 0.0f, 1.0f) * Math.Max(0.20f, resolved.StrokeOpacity + 0.08f);
                        matR = Lerp(matR, strokeLinR, border);
                        matG = Lerp(matG, strokeLinG, border);
                        matB = Lerp(matB, strokeLinB, border);
                    }

                    // Keep contrast clamps realistic against extreme backgrounds inside the center capsule.
                    float centerMask = id == MaterialId.LiquidGlass
                        ? SmoothStep(1.5f, 8.0f, edgeDist)
                        : 1.0f;
                    float yVal = 0.2126f * matR + 0.7152f * matG + 0.0722f * matB;
                    float targetY = Math.Clamp(yVal, resolved.MinBackgroundY, resolved.MaxBackgroundY);
                    if (MathF.Abs(targetY - yVal) > 1e-4f)
                    {
                        float cR = targetY < yVal
                            ? matR * (targetY / Math.Max(yVal, 1e-5f))
                            : Lerp(matR, 1.0f, Math.Clamp((targetY - yVal) / Math.Max(1.0f - yVal, 1e-5f), 0.0f, 1.0f));
                        float cG = targetY < yVal
                            ? matG * (targetY / Math.Max(yVal, 1e-5f))
                            : Lerp(matG, 1.0f, Math.Clamp((targetY - yVal) / Math.Max(1.0f - yVal, 1e-5f), 0.0f, 1.0f));
                        float cB = targetY < yVal
                            ? matB * (targetY / Math.Max(yVal, 1e-5f))
                            : Lerp(matB, 1.0f, Math.Clamp((targetY - yVal) / Math.Max(1.0f - yVal, 1e-5f), 0.0f, 1.0f));
                        matR = Lerp(matR, cR, centerMask);
                        matG = Lerp(matG, cG, centerMask);
                        matB = Lerp(matB, cB, centerMask);
                    }

                    outR = Lerp(outR, matR, cov);
                    outG = Lerp(outG, matG, cov);
                    outB = Lerp(outB, matB, cov);
                }

                // Subtle 1px outer frame tuned to AppsUseLightTheme contrast.
                if (x == 0 || y == 0 || x == w - 1 || y == h - 1)
                {
                    float frameTarget = appsLight ? 0.14f : 0.30f;
                    float frameAlpha = appsLight ? 0.22f : 0.18f;
                    outR = Lerp(outR, frameTarget, frameAlpha);
                    outG = Lerp(outG, frameTarget, frameAlpha);
                    outB = Lerp(outB, frameTarget, frameAlpha);
                }

                // Convert to sRGB first, then apply monochrome Acrylic grain (+-2.55 8-bit levels at 0.02) matching roundly_glass.hlsl.
                float srgbR = AppearanceResolver.LinearToSrgb(outR);
                float srgbG = AppearanceResolver.LinearToSrgb(outG);
                float srgbB = AppearanceResolver.LinearToSrgb(outB);
                float noiseSrgb = (id == MaterialId.Acrylic && resolved.NoiseOpacity > 0.0005f)
                    ? (HashNoise(x, y) - 0.5f) * resolved.NoiseOpacity * cov
                    : 0.0f;
                srgbR = Math.Clamp(srgbR + noiseSrgb, 0.0f, 1.0f);
                srgbG = Math.Clamp(srgbG + noiseSrgb, 0.0f, 1.0f);
                srgbB = Math.Clamp(srgbB + noiseSrgb, 0.0f, 1.0f);

                int dst = (y * w + x) * 4;
                output[dst + 0] = (byte)Math.Clamp((int)MathF.Round(srgbB * 255.0f), 0, 255);
                output[dst + 1] = (byte)Math.Clamp((int)MathF.Round(srgbG * 255.0f), 0, 255);
                output[dst + 2] = (byte)Math.Clamp((int)MathF.Round(srgbR * 255.0f), 0, 255);
                output[dst + 3] = 255;
            }
        }

        return output;
    }

    private static (float R, float G, float B) ApplyLuminosityAndTint(
        float bgR, float bgG, float bgB,
        float tintR, float tintG, float tintB,
        float lumOpacity, float tintOpacity)
    {
        float yBg = 0.2126f * bgR + 0.7152f * bgG + 0.0722f * bgB;
        float yTint = 0.2126f * tintR + 0.7152f * tintG + 0.0722f * tintB;

        // Soft Luminosity transfer towards resolved tint luminance, then source-over tint.
        float ratio = yBg > 1e-4f ? (yTint / yBg) : 1.0f;
        float clampedRatio = Math.Clamp(ratio, 0.02f, 2.5f);
        float lumR = Math.Clamp(bgR * clampedRatio, 0.0f, 1.0f);
        float lumG = Math.Clamp(bgG * clampedRatio, 0.0f, 1.0f);
        float lumB = Math.Clamp(bgB * clampedRatio, 0.0f, 1.0f);

        // If bg was pure black, nudge proportionally toward tint luminance.
        if (yBg < 0.008f)
        {
            lumR = tintR * 0.55f;
            lumG = tintG * 0.55f;
            lumB = tintB * 0.55f;
        }

        // Prevent (1 - lumOpacity) * bg linear gamma jump on bright areas when Dark MicaAlt preserves 4% backdrop.
        float resBgScale = yTint < 0.05f ? Math.Min(1.0f, 0.22f) : 1.0f;
        float mR = Lerp(bgR * resBgScale, lumR, Math.Clamp(lumOpacity, 0.0f, 1.0f));
        float mG = Lerp(bgG * resBgScale, lumG, Math.Clamp(lumOpacity, 0.0f, 1.0f));
        float mB = Lerp(bgB * resBgScale, lumB, Math.Clamp(lumOpacity, 0.0f, 1.0f));

        float tOp = Math.Clamp(tintOpacity, 0.0f, 1.0f);
        return (Lerp(mR, tintR, tOp), Lerp(mG, tintG, tOp), Lerp(mB, tintB, tOp));
    }

    private static float[] ToLinearRgbPlanar(byte[] bgra, int w, int h)
    {
        var lin = new float[w * h * 3];
        for (int i = 0, p = 0; i < w * h; i++, p += 4)
        {
            int dst = i * 3;
            lin[dst + 0] = AppearanceResolver.SrgbToLinear(bgra[p + 2] / 255.0f);
            lin[dst + 1] = AppearanceResolver.SrgbToLinear(bgra[p + 1] / 255.0f);
            lin[dst + 2] = AppearanceResolver.SrgbToLinear(bgra[p + 0] / 255.0f);
        }
        return lin;
    }

    private static float[] BoxBlurLinear(float[] src, int w, int h, int radius)
    {
        var tmp = new float[w * h * 3];
        var dst = new float[w * h * 3];

        // 2-pass separable tent-like box blur with hard clamp borders.
        void Horiz(float[] input, float[] output)
        {
            float inv = 1.0f / (2 * radius + 1);
            for (int y = 0; y < h; y++)
            {
                for (int x = 0; x < w; x++)
                {
                    float sr = 0, sg = 0, sb = 0;
                    for (int k = -radius; k <= radius; k++)
                    {
                        int sx = Math.Clamp(x + k, 0, w - 1);
                        int off = (y * w + sx) * 3;
                        sr += input[off];
                        sg += input[off + 1];
                        sb += input[off + 2];
                    }
                    int d = (y * w + x) * 3;
                    output[d] = sr * inv;
                    output[d + 1] = sg * inv;
                    output[d + 2] = sb * inv;
                }
            }
        }

        void Vert(float[] input, float[] output)
        {
            float inv = 1.0f / (2 * radius + 1);
            for (int y = 0; y < h; y++)
            {
                for (int x = 0; x < w; x++)
                {
                    float sr = 0, sg = 0, sb = 0;
                    for (int k = -radius; k <= radius; k++)
                    {
                        int sy = Math.Clamp(y + k, 0, h - 1);
                        int off = (sy * w + x) * 3;
                        sr += input[off];
                        sg += input[off + 1];
                        sb += input[off + 2];
                    }
                    int d = (y * w + x) * 3;
                    output[d] = sr * inv;
                    output[d + 1] = sg * inv;
                    output[d + 2] = sb * inv;
                }
            }
        }

        Horiz(src, tmp);
        Vert(tmp, dst);
        return dst;
    }

    private static (float R, float G, float B) SampleLinearBilinear(float[] img, int w, int h, float x, float y)
    {
        float cx = Math.Clamp(x - 0.5f, 0.0f, w - 1.0f);
        float cy = Math.Clamp(y - 0.5f, 0.0f, h - 1.0f);
        int x0 = (int)MathF.Floor(cx);
        int y0 = (int)MathF.Floor(cy);
        int x1 = Math.Min(x0 + 1, w - 1);
        int y1 = Math.Min(y0 + 1, h - 1);
        float tx = cx - x0;
        float ty = cy - y0;

        int i00 = (y0 * w + x0) * 3;
        int i10 = (y0 * w + x1) * 3;
        int i01 = (y1 * w + x0) * 3;
        int i11 = (y1 * w + x1) * 3;

        float w00 = (1.0f - tx) * (1.0f - ty);
        float w10 = tx * (1.0f - ty);
        float w01 = (1.0f - tx) * ty;
        float w11 = tx * ty;

        return (
            w00 * img[i00] + w10 * img[i10] + w01 * img[i01] + w11 * img[i11],
            w00 * img[i00 + 1] + w10 * img[i10 + 1] + w01 * img[i01 + 1] + w11 * img[i11 + 1],
            w00 * img[i00 + 2] + w10 * img[i10 + 2] + w01 * img[i01 + 2] + w11 * img[i11 + 2]);
    }

    private static float RoundedRectSdf(float px, float py, float halfW, float halfH, float r, out float gradX, out float gradY)
    {
        float innerW = Math.Max(0.0f, halfW - r);
        float innerH = Math.Max(0.0f, halfH - r);
        float qx = MathF.Abs(px) - innerW;
        float qy = MathF.Abs(py) - innerH;
        float mx = Math.Max(qx, 0.0f);
        float my = Math.Max(qy, 0.0f);
        float outside = MathF.Sqrt(mx * mx + my * my);
        float inside = Math.Min(Math.Max(qx, qy), 0.0f);
        float sdf = outside + inside - r;

        float sx = px >= 0.0f ? 1.0f : -1.0f;
        float sy = py >= 0.0f ? 1.0f : -1.0f;
        if (outside > 1e-4f)
        {
            gradX = sx * (mx / outside);
            gradY = sy * (my / outside);
        }
        else if (qx > qy)
        {
            gradX = sx;
            gradY = 0.0f;
        }
        else
        {
            gradX = 0.0f;
            gradY = sy;
        }

        return sdf;
    }

    private static float HashNoise(int x, int y)
    {
        uint h = (uint)(x * 374761393 + y * 668265263 + 1442695041);
        h = (h ^ (h >> 13)) * 1274126177u;
        h ^= h >> 16;
        return (h & 0xFFFFu) / 65535.0f;
    }

    private static float SmoothStep(float e0, float e1, float x)
    {
        float t = Math.Clamp((x - e0) / Math.Max(1e-5f, e1 - e0), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    private static float Lerp(float a, float b, float t) => a + (b - a) * t;
}

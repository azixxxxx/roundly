using System;
using System.Collections.Generic;
using Roundly.Settings.Interop;

namespace Roundly.Settings.Models;

/// <summary>
/// Computes responsive column layout (4-across vs 2x2) for the 4 flagship Material cards
/// using localized word lengths, DPI/text scaling, and available container width so
/// labels never truncate with ellipsis or break mid-word.
/// </summary>
public static class MaterialCardLayoutHelper
{
    public const double DefaultColumnSpacingDip = 10.0;
    public const double DefaultCardChromeDip = 18.0;

    public static double EstimateWordWidthDip(string text, double fontSizeDip = 12.0, double textScaleFactor = 1.0)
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
        double fontSizeDip = 12.0,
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
        double fontSizeDip = 12.0,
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
        double fontSizeDip = 12.0,
        double textScaleFactor = 1.0,
        double columnSpacingDip = DefaultColumnSpacingDip,
        double cardChromeDip = DefaultCardChromeDip)
    {
        if (gridWidthDip < 32.0 || labels.Count == 0)
        {
            return 4;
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

        return AllLabelsFitForColumns(4) ? 4 : 2;
    }
}

/// <summary>
/// Thin unified HLSL material swatch loader backed by RoundlyPreview_RenderMaterialSwatches
/// inside roundly_render_core.dll. Renders all 4 flagship cards using the real active monitor
/// wallpaper, edge, DPI, adaptive color mode, and system theme.
/// </summary>
public static class MaterialCardThumbnailRenderer
{
    public const int ThumbWidth = 144;
    public const int ThumbHeight = 76;

    public static readonly MaterialId[] OrderedMaterials =
    [
        MaterialId.LiquidGlass,
        MaterialId.Acrylic,
        MaterialId.Mica,
        MaterialId.Solid
    ];

    public static bool TryRenderFlagshipSwatches(
        uint monitorKey,
        uint edge,
        uint dpi,
        bool adaptiveColor,
        bool systemLight,
        out byte[][] swatches,
        uint liquidFrostVariant = PresetCatalog.DefaultLiquidFrostVariant,
        int widthPx = ThumbWidth,
        int heightPx = ThumbHeight)
    {
        int w = Math.Max(32, widthPx);
        int h = Math.Max(20, heightPx);
        uint safeDpi = dpi > 0u ? dpi : 96u;
        uint adaptFlag = adaptiveColor ? 1u : 0u;
        uint lightFlag = systemLight ? 1u : 0u;

        var requests = new RoundlyMaterialSwatchRequest[OrderedMaterials.Length];
        for (int i = 0; i < OrderedMaterials.Length; i++)
        {
            MaterialId id = OrderedMaterials[i];
            requests[i] = new RoundlyMaterialSwatchRequest
            {
                MaterialId = (uint)id,
                Variant = id == MaterialId.LiquidGlass
                    ? Math.Min(liquidFrostVariant, PresetCodec.LiquidFrostMax)
                    : 0u,
                AdaptiveColor = adaptFlag,
                SystemLight = lightFlag
            };
        }

        return RenderPreviewBridge.TryRenderMaterialSwatches(
            monitorKey,
            edge,
            safeDpi,
            w,
            h,
            requests,
            out swatches);
    }

    public static byte[][] RenderFlagshipSwatchesOrPlaceholders(
        uint monitorKey,
        uint edge,
        uint dpi,
        bool adaptiveColor,
        bool systemLight,
        out bool usedNativeHlsl,
        uint liquidFrostVariant = PresetCatalog.DefaultLiquidFrostVariant,
        int widthPx = ThumbWidth,
        int heightPx = ThumbHeight)
    {
        int w = Math.Max(32, widthPx);
        int h = Math.Max(20, heightPx);
        if (TryRenderFlagshipSwatches(monitorKey, edge, dpi, adaptiveColor, systemLight, out byte[][] native, liquidFrostVariant, w, h) &&
            native.Length == OrderedMaterials.Length)
        {
            usedNativeHlsl = true;
            return native;
        }

        usedNativeHlsl = false;
        var placeholders = new byte[OrderedMaterials.Length][];
        for (int i = 0; i < OrderedMaterials.Length; i++)
        {
            placeholders[i] = BuildPlaceholderSwatch(OrderedMaterials[i], w, h, systemLight);
        }
        return placeholders;
    }

    /// <summary>
    /// Minimal soft neutral tinted pill placeholder used ONLY when roundly_render_core.dll
    /// is unavailable (for example, headless unit tests without the native render library).
    /// </summary>
    public static byte[] BuildPlaceholderSwatch(
        MaterialId id,
        int width = ThumbWidth,
        int height = ThumbHeight,
        bool systemLight = false)
    {
        int w = Math.Max(32, width);
        int h = Math.Max(20, height);
        var buffer = new byte[w * h * 4];

        (byte bgR, byte bgG, byte bgB) = systemLight
            ? ((byte)0xE8, (byte)0xEE, (byte)0xF5)
            : ((byte)0x14, (byte)0x1A, (byte)0x23);

        (byte pillR, byte pillG, byte pillB) = (id, systemLight) switch
        {
            (MaterialId.LiquidGlass, true) => ((byte)0xEB, (byte)0xF3, (byte)0xFA),
            (MaterialId.LiquidGlass, false) => ((byte)0x22, (byte)0x30, (byte)0x3D),
            (MaterialId.Acrylic, true) => ((byte)0xF4, (byte)0xF7, (byte)0xFB),
            (MaterialId.Acrylic, false) => ((byte)0x2A, (byte)0x31, (byte)0x3C),
            (MaterialId.Blur, true) => ((byte)0xF5, (byte)0xF8, (byte)0xFC),
            (MaterialId.Blur, false) => ((byte)0x1E, (byte)0x26, (byte)0x32),
            (MaterialId.Mica, true) => ((byte)0xED, (byte)0xF0, (byte)0xF5),
            (MaterialId.Mica, false) => ((byte)0x2B, (byte)0x30, (byte)0x3A),
            (MaterialId.MicaAlt, true) => ((byte)0xD8, (byte)0xDF, (byte)0xE8),
            (MaterialId.MicaAlt, false) => ((byte)0x1B, (byte)0x20, (byte)0x28),
            (MaterialId.Solid, true) => ((byte)0xF3, (byte)0xF5, (byte)0xF8),
            (MaterialId.Solid, false) => ((byte)0x18, (byte)0x1B, (byte)0x22),
            _ => systemLight ? ((byte)0xEB, (byte)0xF0, (byte)0xF5) : ((byte)0x22, (byte)0x28, (byte)0x32)
        };

        (byte borderR, byte borderG, byte borderB) = systemLight
            ? ((byte)0xC8, (byte)0xD2, (byte)0xDF)
            : ((byte)0x3A, (byte)0x46, (byte)0x57);

        float cx = w * 0.5f;
        float cy = h * 0.5f;
        float halfW = w * 0.36f;
        float halfH = h * 0.28f;
        float radius = MathF.Min(halfW, halfH) * 0.65f;
        float innerW = Math.Max(0.0f, halfW - radius);
        float innerH = Math.Max(0.0f, halfH - radius);

        for (int y = 0; y < h; y++)
        {
            float py = y + 0.5f;
            float ay = MathF.Abs(py - cy) - innerH;
            float my = Math.Max(ay, 0.0f);
            for (int x = 0; x < w; x++)
            {
                float px = x + 0.5f;
                float ax = MathF.Abs(px - cx) - innerW;
                float mx = Math.Max(ax, 0.0f);
                float dist = MathF.Sqrt(mx * mx + my * my) + Math.Min(Math.Max(ax, ay), 0.0f) - radius;

                byte r = bgR;
                byte g = bgG;
                byte b = bgB;
                if (dist <= 0.0f)
                {
                    if (dist >= -1.0f)
                    {
                        r = borderR;
                        g = borderG;
                        b = borderB;
                    }
                    else
                    {
                        r = pillR;
                        g = pillG;
                        b = pillB;
                    }
                }

                int off = (y * w + x) * 4;
                buffer[off + 0] = b;
                buffer[off + 1] = g;
                buffer[off + 2] = r;
                buffer[off + 3] = 255;
            }
        }

        return buffer;
    }
}

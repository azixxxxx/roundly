param(
    [switch]$DryRun,
    [int]$SettleMs = 900,
    [double]$MinLumaStdDev = 0.012,
    [double]$MinPairwiseDeltaE = 3.5,
    [string]$ScreenshotDir = ''
)

$ErrorActionPreference = 'Stop'

# Surface v2 / T2 Live Truth Gate
# Verifies that T2 materials (LiquidGlass, Acrylic, Blur) render on the real
# D3D11/DComp worker surface (useExt=1 / kAppearanceSurfaceReady), produce
# non-flat interior variance, remain perceptually distinct across materials
# (CIE76 DeltaE), and trigger zero Explorer.EXE Event ID 1000 crashes.

$kMsgGetConfig = 2
$kMsgSetConfig = 3
$kMsgGetStatus = 4
$kMsgApplyPreset = 6
$kMsgGetMonitorAppearance = 20
$kMsgAck = 100

$kTierT2BakedExact = 3
$kPhaseApplied = 2
$kAppearanceSurfaceReady = 0x80
$kAppearanceApplied = 0x100
$kFallbackNone = 0

# Schema v4 material codes (roundly_preset_codec.h) + expected MaterialKind values (roundly_types.h)
$kProbeMaterials = @(
    @{ Name = 'LiquidGlass'; Code = [uint32]0x04002300; Kinds = @([uint32]6, [uint32]7) },
    @{ Name = 'Acrylic';     Code = [uint32]0x04000006; Kinds = @([uint32]2) },
    @{ Name = 'Blur';        Code = [uint32]0x04000007; Kinds = @([uint32]3) }
)

$truthHelperSource = @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

public sealed class MaterialSample
{
    public string Name;
    public double LumaStdDev;
    public double MeanR;
    public double MeanG;
    public double MeanB;
    public double LabL;
    public double LabA;
    public double LabB;
    public uint EffectiveTier;
    public uint Phase;
    public uint MaterialKind;
    public bool MaterialMatched;
    public uint Flags;
    public uint FallbackReason;
    public ulong WorkerEpoch;
    public ulong AnalysisGeneration;
}

public static class RoundlyTruthGateEvaluator
{
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int Left, Top, Right, Bottom; }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr FindWindowW(string lpClassName, string lpWindowName);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);

    [DllImport("user32.dll")]
    private static extern bool SetProcessDPIAware();

    [DllImport("shcore.dll")]
    private static extern int SetProcessDpiAwareness(int awareness);

    [DllImport("user32.dll")]
    private static extern IntPtr GetDC(IntPtr hWnd);

    [DllImport("user32.dll")]
    private static extern int ReleaseDC(IntPtr hWnd, IntPtr hDC);

    [DllImport("gdi32.dll")]
    private static extern IntPtr CreateCompatibleDC(IntPtr hdc);

    [DllImport("gdi32.dll")]
    private static extern IntPtr CreateCompatibleBitmap(IntPtr hdc, int cx, int cy);

    [DllImport("gdi32.dll")]
    private static extern IntPtr SelectObject(IntPtr hdc, IntPtr h);

    [DllImport("gdi32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool BitBlt(IntPtr hdc, int x, int y, int cx, int cy, IntPtr hdcSrc, int x1, int y1, int rop);

    [DllImport("gdi32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool DeleteObject(IntPtr ho);

    [DllImport("gdi32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool DeleteDC(IntPtr hdc);

    [DllImport("gdi32.dll")]
    private static extern int GetDIBits(IntPtr hdc, IntPtr hbm, uint start, uint cLines, byte[] lpvBits, ref BITMAPINFO lpbmi, uint usage);

    [StructLayout(LayoutKind.Sequential)]
    private struct BITMAPINFOHEADER
    {
        public uint biSize;
        public int biWidth;
        public int biHeight;
        public ushort biPlanes;
        public ushort biBitCount;
        public uint biCompression;
        public uint biSizeImage;
        public int biXPelsPerMeter;
        public int biYPelsPerMeter;
        public uint biClrUsed;
        public uint biClrImportant;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct BITMAPINFO
    {
        public BITMAPINFOHEADER bmiHeader;
        public uint bmiColors;
    }

    private const int SRCCOPY = 0x00CC0020;
    private const int CAPTUREBLT = 0x40000000;

    public static void InitDpiAwareness()
    {
        try { SetProcessDpiAwareness(2); } catch { }
        try { SetProcessDPIAware(); } catch { }
    }

    private static double SrgbToLinear(double c)
    {
        c = Math.Max(0.0, Math.Min(1.0, c));
        return c <= 0.04045 ? (c / 12.92) : Math.Pow((c + 0.055) / 1.055, 2.4);
    }

    private static double LabF(double t)
    {
        const double delta = 6.0 / 29.0;
        const double delta3 = delta * delta * delta;
        return t > delta3 ? Math.Pow(t, 1.0 / 3.0) : (t / (3.0 * delta * delta) + 4.0 / 29.0);
    }

    public static void RgbToLab(double r01, double g01, double b01, out double L, out double a, out double b)
    {
        double lr = SrgbToLinear(r01);
        double lg = SrgbToLinear(g01);
        double lb = SrgbToLinear(b01);

        // sRGB D65 to XYZ
        double x = (0.4124564 * lr + 0.3575761 * lg + 0.1804375 * lb) / 0.95047;
        double y = (0.2126729 * lr + 0.7151522 * lg + 0.0721750 * lb) / 1.00000;
        double z = (0.0193339 * lr + 0.1191920 * lg + 0.9503041 * lb) / 1.08883;

        double fx = LabF(x);
        double fy = LabF(y);
        double fz = LabF(z);

        L = 116.0 * fy - 16.0;
        a = 500.0 * (fx - fy);
        b = 200.0 * (fy - fz);
    }

    public static double DeltaE76(MaterialSample s1, MaterialSample s2)
    {
        double dL = s1.LabL - s2.LabL;
        double dA = s1.LabA - s2.LabA;
        double dB = s1.LabB - s2.LabB;
        return Math.Sqrt(dL * dL + dA * dA + dB * dB);
    }

    public static MaterialSample MeasureRgbaBuffer(string name, byte[] bgra, int width, int height)
    {
        if (bgra == null || width <= 0 || height <= 0 || bgra.Length < width * height * 4)
            throw new ArgumentException("Invalid BGRA buffer");

        int x0 = Math.Max(0, width / 16);
        int x1 = Math.Min(width, width - x0);
        int y0 = Math.Max(0, height / 6);
        int y1 = Math.Min(height, height - y0);
        if (x1 <= x0) { x0 = 0; x1 = width; }
        if (y1 <= y0) { y0 = 0; y1 = height; }

        double sumL = 0.0, sumL2 = 0.0;
        double sumR = 0.0, sumG = 0.0, sumB = 0.0;
        long count = 0;
        for (int y = y0; y < y1; y++)
        {
            int row = y * width * 4;
            for (int x = x0; x < x1; x++)
            {
                int off = row + x * 4;
                double b = bgra[off] / 255.0;
                double g = bgra[off + 1] / 255.0;
                double r = bgra[off + 2] / 255.0;
                double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                sumL += luma;
                sumL2 += luma * luma;
                sumR += r;
                sumG += g;
                sumB += b;
                count++;
            }
        }
        double inv = 1.0 / Math.Max(1L, count);
        double meanL = sumL * inv;
        double varL = Math.Max(0.0, sumL2 * inv - meanL * meanL);
        double mr = sumR * inv;
        double mg = sumG * inv;
        double mb = sumB * inv;
        double labL, labA, labB;
        RgbToLab(mr, mg, mb, out labL, out labA, out labB);
        return new MaterialSample
        {
            Name = name,
            LumaStdDev = Math.Sqrt(varL),
            MeanR = mr,
            MeanG = mg,
            MeanB = mb,
            LabL = labL,
            LabA = labA,
            LabB = labB
        };
    }

    private static void SaveBgraAsBmp(string path, byte[] bgra, int width, int height)
    {
        int rowBytes = width * 4;
        int imgBytes = rowBytes * height;
        byte[] file = new byte[54 + imgBytes];
        file[0] = (byte)'B';
        file[1] = (byte)'M';
        Array.Copy(BitConverter.GetBytes(file.Length), 0, file, 2, 4);
        Array.Copy(BitConverter.GetBytes(54), 0, file, 10, 4);
        Array.Copy(BitConverter.GetBytes(40), 0, file, 14, 4);
        Array.Copy(BitConverter.GetBytes(width), 0, file, 18, 4);
        Array.Copy(BitConverter.GetBytes(-height), 0, file, 22, 4);
        Array.Copy(BitConverter.GetBytes((ushort)1), 0, file, 26, 2);
        Array.Copy(BitConverter.GetBytes((ushort)32), 0, file, 28, 2);
        Array.Copy(BitConverter.GetBytes(imgBytes), 0, file, 34, 4);
        Array.Copy(bgra, 0, file, 54, imgBytes);
        System.IO.File.WriteAllBytes(path, file);
    }

    public static MaterialSample CaptureTaskbarSample(string name, string savePath)
    {
        InitDpiAwareness();
        IntPtr hwnd = FindWindowW("Shell_TrayWnd", null);
        if (hwnd == IntPtr.Zero)
            throw new InvalidOperationException("Shell_TrayWnd not found");
        RECT rc;
        if (!GetWindowRect(hwnd, out rc))
            throw new InvalidOperationException("GetWindowRect(Shell_TrayWnd) failed");
        int w = rc.Right - rc.Left;
        int h = rc.Bottom - rc.Top;
        if (w <= 0 || h <= 0)
            throw new InvalidOperationException("Invalid Shell_TrayWnd bounds");

        IntPtr screenDc = GetDC(IntPtr.Zero);
        if (screenDc == IntPtr.Zero)
            throw new InvalidOperationException("GetDC(screen) failed");
        IntPtr memDc = IntPtr.Zero;
        IntPtr hBmp = IntPtr.Zero;
        IntPtr oldObj = IntPtr.Zero;
        try
        {
            memDc = CreateCompatibleDC(screenDc);
            hBmp = CreateCompatibleBitmap(screenDc, w, h);
            if (memDc == IntPtr.Zero || hBmp == IntPtr.Zero)
                throw new InvalidOperationException("CreateCompatibleBitmap failed");
            oldObj = SelectObject(memDc, hBmp);
            if (!BitBlt(memDc, 0, 0, w, h, screenDc, rc.Left, rc.Top, SRCCOPY | CAPTUREBLT))
                throw new InvalidOperationException("BitBlt(Shell_TrayWnd) failed");

            var bi = new BITMAPINFO();
            bi.bmiHeader.biSize = (uint)Marshal.SizeOf(typeof(BITMAPINFOHEADER));
            bi.bmiHeader.biWidth = w;
            bi.bmiHeader.biHeight = -h; // top-down
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            byte[] buf = new byte[w * h * 4];
            int lines = GetDIBits(memDc, hBmp, 0, (uint)h, buf, ref bi, 0);
            if (lines <= 0)
                throw new InvalidOperationException("GetDIBits failed");
            if (!string.IsNullOrEmpty(savePath))
            {
                SaveBgraAsBmp(savePath, buf, w, h);
            }
            return MeasureRgbaBuffer(name, buf, w, h);
        }
        finally
        {
            if (oldObj != IntPtr.Zero && memDc != IntPtr.Zero) SelectObject(memDc, oldObj);
            if (hBmp != IntPtr.Zero) DeleteObject(hBmp);
            if (memDc != IntPtr.Zero) DeleteDC(memDc);
            ReleaseDC(IntPtr.Zero, screenDc);
        }
    }

    public static List<string> EvaluateTruthGate(
        IList<MaterialSample> samples,
        double minLumaStdDev,
        double minPairwiseDeltaE,
        int explorerCrashCount,
        uint expectedTier,
        uint requiredPhase,
        uint requiredReadyFlag,
        uint requiredAppliedFlag)
    {
        var failures = new List<string>();
        if (explorerCrashCount != 0)
        {
            failures.Add(string.Format("Explorer.EXE Event ID 1000 crash count={0} (expected 0)", explorerCrashCount));
        }
        if (samples == null || samples.Count < 2)
        {
            failures.Add("At least 2 material samples are required for truth gate evaluation");
            return failures;
        }
        for (int i = 0; i < samples.Count; i++)
        {
            var s = samples[i];
            if (!s.MaterialMatched)
            {
                failures.Add(string.Format("{0}: materialKind={1} did not match requested material (stale Applied appearance)",
                    s.Name, s.MaterialKind));
            }
            if (s.Phase != requiredPhase)
            {
                failures.Add(string.Format("{0}: phase={1} (expected {2} Applied; unconfirmed PrepareRender/ApplyTap request cannot prove useExt=1)",
                    s.Name, s.Phase, requiredPhase));
            }
            if (s.EffectiveTier != expectedTier)
            {
                failures.Add(string.Format("{0}: effectiveTier={1} (expected {2})", s.Name, s.EffectiveTier, expectedTier));
            }
            if ((s.Flags & requiredAppliedFlag) == 0u)
            {
                failures.Add(string.Format("{0}: flags=0x{1:X} missing Applied bit 0x{2:X}", s.Name, s.Flags, requiredAppliedFlag));
            }
            if ((s.Flags & requiredReadyFlag) == 0u)
            {
                failures.Add(string.Format("{0}: flags=0x{1:X} missing SurfaceReady bit 0x{2:X} (useExt=0)", s.Name, s.Flags, requiredReadyFlag));
            }
            if (s.FallbackReason != 0u)
            {
                failures.Add(string.Format("{0}: fallbackReason={1} (expected 0)", s.Name, s.FallbackReason));
            }
            if (s.WorkerEpoch == 0ul || s.AnalysisGeneration < 1ul)
            {
                failures.Add(string.Format("{0}: workerEpoch={1} generation={2} (worker scene missing)", s.Name, s.WorkerEpoch, s.AnalysisGeneration));
            }
            if (s.LumaStdDev < minLumaStdDev)
            {
                failures.Add(string.Format("{0}: lumaStdDev={1:F5} < min {2:F5} (flat/collapsed strip)", s.Name, s.LumaStdDev, minLumaStdDev));
            }
        }
        for (int i = 0; i < samples.Count; i++)
        {
            for (int j = i + 1; j < samples.Count; j++)
            {
                double de = DeltaE76(samples[i], samples[j]);
                if (de < minPairwiseDeltaE)
                {
                    failures.Add(string.Format("Pair ({0}, {1}): DeltaE76={2:F2} < min {3:F2} (identical fallback)",
                        samples[i].Name, samples[j].Name, de, minPairwiseDeltaE));
                }
            }
        }
        return failures;
    }

    public static byte[] BuildSyntheticBuffer(int width, int height, byte baseR, byte baseG, byte baseB, int amp)
    {
        byte[] buf = new byte[width * height * 4];
        for (int y = 0; y < height; y++)
        {
            for (int x = 0; x < width; x++)
            {
                int wave = 0;
                if (amp > 0)
                {
                    double fx = Math.Sin((x / 17.0) + (y / 9.0));
                    wave = (int)Math.Round(fx * amp);
                }
                int r = Math.Max(0, Math.Min(255, baseR + wave));
                int g = Math.Max(0, Math.Min(255, baseG + wave));
                int b = Math.Max(0, Math.Min(255, baseB - (wave / 2)));
                int off = (y * width + x) * 4;
                buf[off] = (byte)b;
                buf[off + 1] = (byte)g;
                buf[off + 2] = (byte)r;
                buf[off + 3] = 255;
            }
        }
        return buf;
    }
}
'@

if (-not ('RoundlyTruthGateEvaluator' -as [type])) {
    Add-Type -TypeDefinition $truthHelperSource
}

function Get-ExplorerCrashEventCount {
    param([datetime]$SinceUtc)
    $startLocal = $SinceUtc.ToLocalTime()
    $events = @(Get-WinEvent -FilterHashtable @{
        LogName = 'Application'
        Id = 1000
        StartTime = $startLocal
    } -ErrorAction SilentlyContinue)
    $count = 0
    foreach ($ev in $events) {
        $xml = $ev.ToXml()
        if ($xml -and $xml.IndexOf('explorer.exe', [System.StringComparison]::OrdinalIgnoreCase) -ge 0) {
            $count++
        }
    }
    return $count
}

function Invoke-RoundlyIpc {
    param(
        [string]$PeerExe,
        [int]$MsgType,
        [byte[]]$Payload = $null
    )
    $b64 = if ($Payload -and $Payload.Length -gt 0) { [Convert]::ToBase64String($Payload) } else { '' }
    $out = if ($b64.Length -gt 0) { & $PeerExe $MsgType $b64 2>&1 } else { & $PeerExe $MsgType 2>&1 }
    if ($LASTEXITCODE -ne 0) {
        throw "IPC call msgType=$MsgType failed: $($out -join ' ')"
    }
    $line = ($out | Where-Object { $_ -like 'OK *' } | Select-Object -Last 1)
    if (-not $line) {
        throw "IPC call msgType=$MsgType returned unexpected output: $($out -join ' ')"
    }
    $parts = $line -split ' ', 3
    $respType = [uint32]$parts[1]
    $respBytes = if ($parts.Length -ge 3 -and $parts[2].Length -gt 0) {
        [Convert]::FromBase64String($parts[2])
    } else {
        [byte[]]@()
    }
    return [pscustomobject]@{
        Type = $respType
        Payload = $respBytes
    }
}

if ($DryRun) {
    $w = 240
    $h = 48

    # 1. Flat identical T1-fallback buffers must fail variance, DeltaE, tier, and ready checks.
    $flatA = [RoundlyTruthGateEvaluator]::BuildSyntheticBuffer($w, $h, 128, 128, 128, 0)
    $flatB = [RoundlyTruthGateEvaluator]::BuildSyntheticBuffer($w, $h, 128, 128, 128, 0)
    $badSampleA = [RoundlyTruthGateEvaluator]::MeasureRgbaBuffer('LiquidGlass', $flatA, $w, $h)
    $badSampleA.EffectiveTier = 2
    $badSampleA.Flags = 0
    $badSampleA.FallbackReason = 10
    $badSampleA.WorkerEpoch = 0
    $badSampleA.AnalysisGeneration = 0
    $badSampleB = [RoundlyTruthGateEvaluator]::MeasureRgbaBuffer('Acrylic', $flatB, $w, $h)
    $badSampleB.EffectiveTier = 2
    $badSampleB.Flags = 0
    $badSampleB.FallbackReason = 10
    $badSampleB.WorkerEpoch = 0
    $badSampleB.AnalysisGeneration = 0
    $badSamples = [MaterialSample[]]@($badSampleA, $badSampleB)
    $badFailures = [RoundlyTruthGateEvaluator]::EvaluateTruthGate(
        $badSamples,
        $MinLumaStdDev,
        $MinPairwiseDeltaE,
        0,
        [uint32]$kTierT2BakedExact,
        [uint32]$kPhaseApplied,
        [uint32]$kAppearanceSurfaceReady,
        [uint32]$kAppearanceApplied)
    if ($badFailures.Count -lt 4) {
        throw "DryRun self-test failed: flat/identical fallback produced only $($badFailures.Count) failure(s)"
    }
    $sawVarianceFail = ($badFailures | Where-Object { $_ -like '*lumaStdDev*' }).Count -gt 0
    $sawDeltaEFail = ($badFailures | Where-Object { $_ -like '*DeltaE76*' }).Count -gt 0
    $sawReadyFail = ($badFailures | Where-Object { $_ -like '*SurfaceReady*' }).Count -gt 0
    $sawPhaseFail = ($badFailures | Where-Object { $_ -like '*phase=*Applied*' }).Count -gt 0
    if (-not ($sawVarianceFail -and $sawDeltaEFail -and $sawReadyFail -and $sawPhaseFail)) {
        throw "DryRun self-test failed: missing expected failure detectors ($($badFailures -join '; '))"
    }

    # 1b. Proxy requestedAppearance (phase=PrepareRender/ApplyTap with SurfaceReady bit set
    #     before TAP confirms Applied) MUST be rejected so hasExt=1 useExt=0 never false-passes.
    $proxyA = [RoundlyTruthGateEvaluator]::MeasureRgbaBuffer(
        'LiquidGlass',
        [RoundlyTruthGateEvaluator]::BuildSyntheticBuffer($w, $h, 70, 125, 190, 22),
        $w, $h)
    $proxyA.EffectiveTier = [uint32]$kTierT2BakedExact
    $proxyA.Phase = 0 # PrepareRender
    $proxyA.Flags = [uint32]$kAppearanceSurfaceReady
    $proxyA.FallbackReason = [uint32]$kFallbackNone
    $proxyA.WorkerEpoch = [uint64]133900000000000001
    $proxyA.AnalysisGeneration = [uint64]2

    $proxyB = [RoundlyTruthGateEvaluator]::MeasureRgbaBuffer(
        'Acrylic',
        [RoundlyTruthGateEvaluator]::BuildSyntheticBuffer($w, $h, 140, 145, 152, 14),
        $w, $h)
    $proxyB.EffectiveTier = [uint32]$kTierT2BakedExact
    $proxyB.Phase = 1 # ApplyTap
    $proxyB.Flags = [uint32]$kAppearanceSurfaceReady
    $proxyB.FallbackReason = [uint32]$kFallbackNone
    $proxyB.WorkerEpoch = [uint64]133900000000000001
    $proxyB.AnalysisGeneration = [uint64]2

    $proxyFailures = [RoundlyTruthGateEvaluator]::EvaluateTruthGate(
        [MaterialSample[]]@($proxyA, $proxyB),
        $MinLumaStdDev,
        $MinPairwiseDeltaE,
        0,
        [uint32]$kTierT2BakedExact,
        [uint32]$kPhaseApplied,
        [uint32]$kAppearanceSurfaceReady,
        [uint32]$kAppearanceApplied)
    $sawProxyPhaseA = ($proxyFailures | Where-Object { $_ -like 'LiquidGlass: phase=0*' }).Count -eq 1
    $sawProxyPhaseB = ($proxyFailures | Where-Object { $_ -like 'Acrylic: phase=1*' }).Count -eq 1
    $sawProxyAppliedBit = ($proxyFailures | Where-Object { $_ -like '*missing Applied bit*' }).Count -eq 2
    if (-not ($sawProxyPhaseA -and $sawProxyPhaseB -and $sawProxyAppliedBit)) {
        throw "DryRun self-test failed: proxy requestedAppearance was not rejected ($($proxyFailures -join '; '))"
    }

    # 2. Distinct textured T2 buffers with phase=Applied, kAppearanceApplied|kAppearanceSurfaceReady and valid worker epoch must pass.
    $goodFlags = [uint32]($kAppearanceSurfaceReady -bor $kAppearanceApplied)
    $goodLg = [RoundlyTruthGateEvaluator]::MeasureRgbaBuffer(
        'LiquidGlass',
        [RoundlyTruthGateEvaluator]::BuildSyntheticBuffer($w, $h, 70, 125, 190, 22),
        $w, $h)
    $goodLg.EffectiveTier = [uint32]$kTierT2BakedExact
    $goodLg.Phase = [uint32]$kPhaseApplied
    $goodLg.MaterialKind = 6
    $goodLg.MaterialMatched = $true
    $goodLg.Flags = $goodFlags
    $goodLg.FallbackReason = [uint32]$kFallbackNone
    $goodLg.WorkerEpoch = [uint64]133900000000000001
    $goodLg.AnalysisGeneration = [uint64]2

    $goodAc = [RoundlyTruthGateEvaluator]::MeasureRgbaBuffer(
        'Acrylic',
        [RoundlyTruthGateEvaluator]::BuildSyntheticBuffer($w, $h, 140, 145, 152, 14),
        $w, $h)
    $goodAc.EffectiveTier = [uint32]$kTierT2BakedExact
    $goodAc.Phase = [uint32]$kPhaseApplied
    $goodAc.MaterialKind = 2
    $goodAc.MaterialMatched = $true
    $goodAc.Flags = $goodFlags
    $goodAc.FallbackReason = [uint32]$kFallbackNone
    $goodAc.WorkerEpoch = [uint64]133900000000000001
    $goodAc.AnalysisGeneration = [uint64]2

    $goodBl = [RoundlyTruthGateEvaluator]::MeasureRgbaBuffer(
        'Blur',
        [RoundlyTruthGateEvaluator]::BuildSyntheticBuffer($w, $h, 52, 58, 72, 18),
        $w, $h)
    $goodBl.EffectiveTier = [uint32]$kTierT2BakedExact
    $goodBl.Phase = [uint32]$kPhaseApplied
    $goodBl.MaterialKind = 3
    $goodBl.MaterialMatched = $true
    $goodBl.Flags = $goodFlags
    $goodBl.FallbackReason = [uint32]$kFallbackNone
    $goodBl.WorkerEpoch = [uint64]133900000000000001
    $goodBl.AnalysisGeneration = [uint64]2

    $goodSamples = [MaterialSample[]]@($goodLg, $goodAc, $goodBl)
    $goodFailures = [RoundlyTruthGateEvaluator]::EvaluateTruthGate(
        $goodSamples,
        $MinLumaStdDev,
        $MinPairwiseDeltaE,
        0,
        [uint32]$kTierT2BakedExact,
        [uint32]$kPhaseApplied,
        [uint32]$kAppearanceSurfaceReady,
        [uint32]$kAppearanceApplied)
    if ($goodFailures.Count -ne 0) {
        throw "DryRun self-test failed: valid synthetic T2 samples were rejected ($($goodFailures -join '; '))"
    }

    # 3. Read-only check that Windows Event Log query for Explorer.EXE Event ID 1000 executes cleanly.
    $probeStartUtc = (Get-Date).ToUniversalTime().AddMinutes(-1)
    $null = Get-ExplorerCrashEventCount -SinceUtc $probeStartUtc

    Write-Output '[PASS] live_truth_gate DryRun self-test passed'
    exit 0
}

# Live verification mode
. (Join-Path $PSScriptRoot 'roundly_ipc_peer.ps1')
$peerExe = $null
$origConfigBytes = $null
$startUtc = (Get-Date).ToUniversalTime()

try {
    $peerExe = New-RoundlyIpcPeerClient
    if (-not [string]::IsNullOrWhiteSpace($ScreenshotDir)) {
        New-Item -ItemType Directory -Force -Path $ScreenshotDir | Out-Null
    }

    $cfgResp = Invoke-RoundlyIpc -PeerExe $peerExe -MsgType $kMsgGetConfig
    if (($cfgResp.Type -ne $kMsgAck -and $cfgResp.Type -ne $kMsgGetConfig) -or $cfgResp.Payload.Length -lt 1804) {
        throw "GetConfig returned unexpected type=$($cfgResp.Type) len=$($cfgResp.Payload.Length)"
    }
    $origConfigBytes = $cfgResp.Payload

    $samples = New-Object 'System.Collections.Generic.List[MaterialSample]'
    foreach ($mat in $kProbeMaterials) {
        $presetPayload = [BitConverter]::GetBytes([uint32]$mat.Code)
        $applyResp = Invoke-RoundlyIpc -PeerExe $peerExe -MsgType $kMsgApplyPreset -Payload $presetPayload
        if ($applyResp.Type -ne $kMsgAck) {
            throw "ApplyPreset($($mat.Name)) rejected with type=$($applyResp.Type)"
        }
        Start-Sleep -Milliseconds $SettleMs

        $statusResp = Invoke-RoundlyIpc -PeerExe $peerExe -MsgType $kMsgGetStatus
        if (($statusResp.Type -ne $kMsgAck -and $statusResp.Type -ne $kMsgGetStatus) -or $statusResp.Payload.Length -lt 144) {
            throw "GetStatus returned unexpected type=$($statusResp.Type) len=$($statusResp.Payload.Length)"
        }
        $tapAttached = [BitConverter]::ToUInt32($statusResp.Payload, 12)
        $safeMode = [BitConverter]::ToUInt32($statusResp.Payload, 16)
        $conflict = [BitConverter]::ToUInt32($statusResp.Payload, 20)
        if ($tapAttached -ne 1 -or $safeMode -ne 0 -or $conflict -ne 0) {
            throw "Health check failed during $($mat.Name): tapAttached=$tapAttached safeMode=$safeMode conflict=$conflict"
        }

        $queryBytes = New-Object byte[] 12
        [Array]::Copy([BitConverter]::GetBytes([uint32]1), 0, $queryBytes, 0, 4)
        [Array]::Copy([BitConverter]::GetBytes([uint32]12), 0, $queryBytes, 4, 4)
        [Array]::Copy([BitConverter]::GetBytes([uint32]0), 0, $queryBytes, 8, 4)
        $requiredFlags = [uint32]($kAppearanceSurfaceReady -bor $kAppearanceApplied)
        $apResp = $null
        $pollDeadline = [DateTime]::UtcNow.AddMilliseconds(2000)
        while ($true) {
            $apResp = Invoke-RoundlyIpc -PeerExe $peerExe -MsgType $kMsgGetMonitorAppearance -Payload $queryBytes
            if ($apResp.Type -ne $kMsgAck -or $apResp.Payload.Length -lt 244) {
                throw "GetMonitorAppearance($($mat.Name)) failed with type=$($apResp.Type) len=$($apResp.Payload.Length)"
            }
            $curTier = [BitConverter]::ToUInt32($apResp.Payload, 32)
            $curFlags = [BitConverter]::ToUInt32($apResp.Payload, 36)
            $curPhase = [BitConverter]::ToUInt32($apResp.Payload, 44)
            $curMatKind = [BitConverter]::ToUInt32($apResp.Payload, 120)
            $matOk = $mat.Kinds -contains $curMatKind
            if ($matOk -and
                $curPhase -eq $kPhaseApplied -and
                $curTier -eq $kTierT2BakedExact -and
                (($curFlags -band $requiredFlags) -eq $requiredFlags)) {
                break
            }
            if ([DateTime]::UtcNow -ge $pollDeadline) {
                break
            }
            Start-Sleep -Milliseconds 100
        }

        $savePath = if ([string]::IsNullOrWhiteSpace($ScreenshotDir)) {
            ''
        } else {
            Join-Path $ScreenshotDir ("truth_{0}.bmp" -f $mat.Name.ToLowerInvariant())
        }
        $sample = [RoundlyTruthGateEvaluator]::CaptureTaskbarSample($mat.Name, $savePath)
        $sample.EffectiveTier = [BitConverter]::ToUInt32($apResp.Payload, 32)
        $sample.Flags = [BitConverter]::ToUInt32($apResp.Payload, 36)
        $sample.FallbackReason = [BitConverter]::ToUInt32($apResp.Payload, 40)
        $sample.Phase = [BitConverter]::ToUInt32($apResp.Payload, 44)
        $sample.WorkerEpoch = [BitConverter]::ToUInt64($apResp.Payload, 64)
        $sample.AnalysisGeneration = [BitConverter]::ToUInt64($apResp.Payload, 72)
        $sample.MaterialKind = [BitConverter]::ToUInt32($apResp.Payload, 120)
        $sample.MaterialMatched = ($mat.Kinds -contains $sample.MaterialKind)
        $samples.Add($sample)
        Write-Output ("[INFO] {0}: phase={1} tier={2} flags=0x{3:X} fallback={4} epoch={5} gen={6} lumaStd={7:F4} rgb=({8:F3},{9:F3},{10:F3})" -f `
            $sample.Name, $sample.Phase, $sample.EffectiveTier, $sample.Flags, $sample.FallbackReason, `
            $sample.WorkerEpoch, $sample.AnalysisGeneration, $sample.LumaStdDev, `
            $sample.MeanR, $sample.MeanG, $sample.MeanB)
    }

    $explorerCrashes = Get-ExplorerCrashEventCount -SinceUtc $startUtc
    $failures = [RoundlyTruthGateEvaluator]::EvaluateTruthGate(
        $samples,
        $MinLumaStdDev,
        $MinPairwiseDeltaE,
        $explorerCrashes,
        [uint32]$kTierT2BakedExact,
        [uint32]$kPhaseApplied,
        [uint32]$kAppearanceSurfaceReady,
        [uint32]$kAppearanceApplied)
    if ($failures.Count -ne 0) {
        foreach ($f in $failures) {
            Write-Error "[FAIL] $f" -ErrorAction Continue
        }
        exit 1
    }
    Write-Output "[PASS] live_truth_gate passed ($($samples.Count) T2 materials verified, 0 Explorer crashes)"
    exit 0
}
finally {
    if ($peerExe -and $origConfigBytes) {
        try {
            $null = Invoke-RoundlyIpc -PeerExe $peerExe -MsgType $kMsgSetConfig -Payload $origConfigBytes
        } catch {
            Write-Warning "Failed to restore original config: $($_.Exception.Message)"
        }
    }
    if ($peerExe) {
        Remove-RoundlyIpcPeerClient -ExePath $peerExe
    }
}

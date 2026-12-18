param(
    [int]$IdleSeconds = 15,
    [string]$ScreenshotDir = '',
    [switch]$ForceDetach,
    [switch]$DumpOnly,
    [switch]$UseRunningDaemon,
    [switch]$SelfTest
)

$ErrorActionPreference = 'Stop'

function Get-ProcessOwner {
    param([int]$ProcessId, [string]$ExpectedPath, [datetime]$NotBefore = [datetime]::MinValue)
    $p = Get-Process -Id $ProcessId -ErrorAction SilentlyContinue
    if (-not $p) { return $null }
    try {
        if ($p.Path -ine $ExpectedPath -or $p.StartTime.ToUniversalTime() -lt $NotBefore.ToUniversalTime()) { return $null }
        return [pscustomobject]@{ Process = $p; Path = $p.Path; StartTime = $p.StartTime.ToUniversalTime() }
    } catch { return $null }
}

function Stop-OwnedProcess {
    param([int]$ProcessId, [string]$ExpectedPath, [datetime]$NotBefore = [datetime]::MinValue)
    $owner = Get-ProcessOwner -ProcessId $ProcessId -ExpectedPath $ExpectedPath -NotBefore $NotBefore
    if (-not $owner) { return }
    if (-not $owner.Process.CloseMainWindow()) {
        Start-Sleep -Milliseconds 100
        if (-not $owner.Process.CloseMainWindow()) { return }
    }
    if (-not $owner.Process.WaitForExit(5000)) {
        throw "Owned process $ProcessId did not exit after WM_CLOSE; left running for inspection."
    }
}

function Get-OwnedRenderProcesses {
    param([string]$ExpectedPath, [datetime]$NotBefore = [datetime]::MinValue)
        @(Get-Process -Name 'roundly_render' -ErrorAction SilentlyContinue | ForEach-Object {
        $owner = Get-ProcessOwner -ProcessId $_.Id -ExpectedPath $ExpectedPath -NotBefore $NotBefore
        if ($owner) { $owner.Process }
    })
}

function Restore-ConfigIfUnchanged {
    param([string]$Path, [bool]$HadOriginal, [byte[]]$OriginalBytes)
    if (-not (Test-Path -LiteralPath $Path)) { return }
    $current = [System.IO.File]::ReadAllBytes($Path)
    $same = $HadOriginal -and $null -ne $OriginalBytes -and $current.Length -eq $OriginalBytes.Length
    if ($same) {
        for ($i = 0; $i -lt $current.Length; ++$i) { if ($current[$i] -ne $OriginalBytes[$i]) { $same = $false; break } }
    }
    if ($same) { return }
    # The script never owns a revision it did not write. Preserve concurrent changes and both copies.
    $conflict = "$Path.roundly-conflict-$PID-$(Get-Date -Format 'yyyyMMddHHmmss')"
    Copy-Item -LiteralPath $Path -Destination $conflict -Force
    if ($HadOriginal -and $null -ne $OriginalBytes) {
        [System.IO.File]::WriteAllBytes("$conflict.original", $OriginalBytes)
    }
    Write-Warning "Config changed outside this run; preserved current and original copies at $conflict"
}


$root = Split-Path -Parent $PSScriptRoot
$binDir = Join-Path $root 'build\x64-release\bin'
$daemonExe = Join-Path $binDir 'roundlyd.exe'
$settingsExe = Join-Path $root 'src\settings\bin\x64\Release\net10.0-windows10.0.26100.0\Roundly.Settings.exe'

. (Join-Path $PSScriptRoot 'roundly_ipc_peer.ps1')
$ipcPeerExe = New-RoundlyIpcPeerClient

# Resolve .NET 10 runtime location for framework-dependent Roundly.Settings.exe
$localDotnet = Join-Path $env:LOCALAPPDATA 'Microsoft\dotnet\dotnet.exe'
$globalDotnet = 'C:\Program Files\dotnet\dotnet.exe'
$dotnetExe = $null
if (Test-Path $localDotnet) {
    $dotnetExe = $localDotnet
} elseif (Test-Path $globalDotnet) {
    $dotnetExe = $globalDotnet
}
if ($dotnetExe) {
    $dotnetDir = Split-Path -Parent $dotnetExe
    $env:DOTNET_ROOT = $dotnetDir
    $env:PATH = "$dotnetDir;$env:PATH"
}

$helperSource = @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.Globalization;
using System.IO;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows.Forms;

public sealed class LiveStatus
{
    public uint ProtocolVersion;
    public uint DaemonPid;
    public uint ExplorerPid;
    public uint TapAttached;
    public uint SafeModeActive;
    public uint ConflictDetected;
    public uint ActiveState;
    public uint ActiveRenderTier;
    public uint TaskbarEdge;
    public uint LiveWallpaperDetected;
    public float LastRenderGpuMs;
    public uint AppliedRevision;
    public string ConflictName;
    public string OsBuild;
}

public static class LiveSoakNative
{
    private const uint Magic = 0x524E4459u;
    private const uint ProtocolVersion = 1u;
    private const uint WmClose = 0x0010u;

    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int Left, Top, Right, Bottom; }

    [DllImport("user32.dll")]
    private static extern bool SetProcessDPIAware();

    [DllImport("shcore.dll")]
    private static extern int SetProcessDpiAwareness(int awareness);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr FindWindowW(string lpClassName, string lpWindowName);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);

    [DllImport("user32.dll")]
    private static extern int GetWindowRgn(IntPtr hWnd, IntPtr hRgn);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool PostMessageW(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool SetCursorPos(int X, int Y);

    [DllImport("gdi32.dll")]
    private static extern IntPtr CreateRectRgn(int x1, int y1, int x2, int y2);

    [DllImport("gdi32.dll")]
    private static extern int GetRgnBox(IntPtr hrgn, out RECT lprc);

    [DllImport("gdi32.dll")]
    private static extern uint GetRegionData(IntPtr hrgn, uint nCount, IntPtr lpRgnData);

    [DllImport("gdi32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool DeleteObject(IntPtr ho);

    public static void InitDpiAwareness()
    {
        try { SetProcessDpiAwareness(2); } catch { }
        try { SetProcessDPIAware(); } catch { }
    }

    public static string GetWindowSummary(string className)
    {
        IntPtr hwnd = FindWindowW(className, null);
        if (hwnd == IntPtr.Zero) return "missing";
        RECT rc;
        GetWindowRect(hwnd, out rc);
        IntPtr rgn = CreateRectRgn(0, 0, 0, 0);
        int rgnType = GetWindowRgn(hwnd, rgn);
        RECT rgnBox = new RECT();
        if (rgnType != 0)
        {
            GetRgnBox(rgn, out rgnBox);
        }
        DeleteObject(rgn);
        return string.Format(
            "hwnd=0x{0:X} rect=({1},{2})-({3},{4}) rgnType={5} rgnBox=({6},{7})-({8},{9})",
            hwnd.ToInt64(), rc.Left, rc.Top, rc.Right, rc.Bottom,
            rgnType, rgnBox.Left, rgnBox.Top, rgnBox.Right, rgnBox.Bottom);
    }

    public static int QueryWindowRgnType(string className)
    {
        IntPtr hwnd = FindWindowW(className, null);
        if (hwnd == IntPtr.Zero) return -1;
        IntPtr rgn = CreateRectRgn(0, 0, 0, 0);
        int rgnType = GetWindowRgn(hwnd, rgn);
        DeleteObject(rgn);
        return rgnType;
    }

    public static bool IsWindowUnclipped(string className)
    {
        IntPtr hwnd = FindWindowW(className, null);
        if (hwnd == IntPtr.Zero) return false;
        RECT rc;
        GetWindowRect(hwnd, out rc);
        int w = rc.Right - rc.Left;
        int h = rc.Bottom - rc.Top;
        IntPtr rgn = CreateRectRgn(0, 0, 0, 0);
        int rgnType = GetWindowRgn(hwnd, rgn);
        RECT box = new RECT();
        if (rgnType != 0) GetRgnBox(rgn, out box);
        DeleteObject(rgn);
        if (rgnType == 0) return true;
        return rgnType == 2 && box.Left <= 0 && box.Top <= 0 && box.Right >= w && box.Bottom >= h;
    }

    public static int QueryWindowRgnRectCount(string className)
    {
        IntPtr hwnd = FindWindowW(className, null);
        if (hwnd == IntPtr.Zero) return -1;
        IntPtr rgn = CreateRectRgn(0, 0, 0, 0);
        int rgnType = GetWindowRgn(hwnd, rgn);
        int rectCount = 0;
        if (rgnType != 0)
        {
            uint bytes = GetRegionData(rgn, 0, IntPtr.Zero);
            if (bytes >= 32)
            {
                IntPtr buf = Marshal.AllocHGlobal((int)bytes);
                try
                {
                    if (GetRegionData(rgn, bytes, buf) == bytes)
                    {
                        rectCount = Marshal.ReadInt32(buf, 8); // RGNDATAHEADER.nCount
                    }
                }
                finally
                {
                    Marshal.FreeHGlobal(buf);
                }
            }
        }
        DeleteObject(rgn);
        return rectCount;
    }

    public static string ValidateCapturedStrip(string pngPath, string label)
    {
        using (var bmp = new Bitmap(pngPath))
        {
            double minL = 255.0, maxL = 0.0, sum = 0.0, sumSq = 0.0;
            int n = 0;
            int stepX = Math.Max(1, bmp.Width / 48);
            int stepY = Math.Max(1, bmp.Height / 120);
            for (int y = 0; y < bmp.Height; y += stepY)
            {
                for (int x = 0; x < bmp.Width; x += stepX)
                {
                    Color c = bmp.GetPixel(x, y);
                    double l = 0.2126 * c.R + 0.7152 * c.G + 0.0722 * c.B;
                    if (l < minL) minL = l;
                    if (l > maxL) maxL = l;
                    sum += l;
                    sumSq += l * l;
                    n++;
                }
            }
            double mean = sum / Math.Max(1, n);
            double var = Math.Max(0.0, (sumSq / Math.Max(1, n)) - (mean * mean));
            double std = Math.Sqrt(var);
            if (maxL - minL < 12.0 || std < 2.0)
            {
                throw new InvalidOperationException(string.Format(
                    "L3-L6 pixel invariant failed for {0}: flat strip (minL={1:F1}, maxL={2:F1}, std={3:F2})",
                    label, minL, maxL, std));
            }
            return string.Format("luma=[{0:F0}..{1:F0}] std={2:F1}", minL, maxL, std);
        }
    }

    private static void GetStripOrigin(uint edge, Rectangle screen, int bmpW, int bmpH, out int originX, out int originY)
    {
        originX = edge == 2u ? screen.Right - bmpW : screen.Left;
        originY = edge == 3u ? screen.Bottom - bmpH : screen.Top;
    }

    private static void GetTaskbarBand(Bitmap bmp, uint edge, Rectangle screen, RECT rc, out int bandStart, out int bandEnd)
    {
        bool vertical = edge == 0u || edge == 2u;
        int originX, originY;
        GetStripOrigin(edge, screen, bmp.Width, bmp.Height, out originX, out originY);
        if (vertical)
        {
            bandStart = Math.Max(0, Math.Min(bmp.Width, rc.Left - originX));
            bandEnd = Math.Max(bandStart, Math.Min(bmp.Width, rc.Right - originX));
        }
        else
        {
            bandStart = Math.Max(0, Math.Min(bmp.Height, rc.Top - originY));
            bandEnd = Math.Max(bandStart, Math.Min(bmp.Height, rc.Bottom - originY));
        }
    }

    private static bool IsBackgroundNeutral(Bitmap bmp, uint edge, int bandStart, int bandEnd, out double spread, out double range)
    {
        bool vertical = edge == 0u || edge == 2u;
        double sum = 0.0, sumSq = 0.0, minL = 255.0, maxL = 0.0;
        int n = 0;
        for (int y = 0; y < bmp.Height; y++)
        {
            for (int x = 0; x < bmp.Width; x++)
            {
                int cross = vertical ? x : y;
                if (cross >= bandStart && cross < bandEnd) continue;
                Color c = bmp.GetPixel(x, y);
                double l = 0.2126 * c.R + 0.7152 * c.G + 0.0722 * c.B;
                if (l < minL) minL = l;
                if (l > maxL) maxL = l;
                sum += l;
                sumSq += l * l;
                n++;
            }
        }
        if (n < 32)
        {
            spread = 0.0;
            range = 0.0;
            return true;
        }
        double mean = sum / n;
        spread = Math.Sqrt(Math.Max(0.0, (sumSq / n) - (mean * mean)));
        range = maxL - minL;
        return spread <= 8.0 && range <= 24.0;
    }

    private static List<Tuple<int, int>> MeasureIslands(Bitmap bmp, uint edge, int bandStart, int bandEnd)
    {
        bool vertical = edge == 0u || edge == 2u;
        int mainLen = vertical ? bmp.Height : bmp.Width;
        var bandLuma = new List<double>();
        var rows = new double[mainLen][];
        for (int main = 0; main < mainLen; main++)
        {
            var row = new double[Math.Max(1, bandEnd - bandStart)];
            int k = 0;
            for (int cross = bandStart; cross < bandEnd; cross++)
            {
                int x = vertical ? cross : main;
                int y = vertical ? main : cross;
                Color c = bmp.GetPixel(x, y);
                double l = 0.2126 * c.R + 0.7152 * c.G + 0.0722 * c.B;
                row[k++] = l;
                bandLuma.Add(l);
            }
            rows[main] = row;
        }
        if (bandLuma.Count == 0) return new List<Tuple<int, int>>();
        var sorted = bandLuma.ToArray();
        Array.Sort(sorted);
        double baseline = sorted[sorted.Length / 2];
        var islands = new List<Tuple<int, int>>();
        bool inIsland = false;
        int islandStart = 0;
        for (int main = 0; main < mainLen; main++)
        {
            bool active = false;
            var row = rows[main];
            for (int i = 0; i < row.Length; i++)
            {
                if (Math.Abs(row[i] - baseline) >= 12.0) { active = true; break; }
            }
            if (active && !inIsland) { inIsland = true; islandStart = main; }
            else if (!active && inIsland)
            {
                inIsland = false;
                if (main - islandStart >= 24) islands.Add(Tuple.Create(islandStart, main));
            }
        }
        if (inIsland && mainLen - islandStart >= 24) islands.Add(Tuple.Create(islandStart, mainLen));
        return islands;
    }

    public static string QueryWindowRgnMainAxisSpans(string className, uint edge, out int spanCount, out int minGap)
    {
        spanCount = 0;
        minGap = 0;
        IntPtr hwnd = FindWindowW(className, null);
        if (hwnd == IntPtr.Zero) return "missing";
        IntPtr rgn = CreateRectRgn(0, 0, 0, 0);
        int rgnType = GetWindowRgn(hwnd, rgn);
        if (rgnType == 0)
        {
            DeleteObject(rgn);
            return "rgnType=0";
        }
        var spans = new List<Tuple<int, int>>();
        uint bytes = GetRegionData(rgn, 0, IntPtr.Zero);
        if (bytes >= 32)
        {
            IntPtr buf = Marshal.AllocHGlobal((int)bytes);
            try
            {
                if (GetRegionData(rgn, bytes, buf) == bytes)
                {
                    int count = Marshal.ReadInt32(buf, 8);
                    bool vertical = edge == 0u || edge == 2u;
                    for (int i = 0; i < count; i++)
                    {
                        int off = 32 + i * 16;
                        int left = Marshal.ReadInt32(buf, off);
                        int top = Marshal.ReadInt32(buf, off + 4);
                        int right = Marshal.ReadInt32(buf, off + 8);
                        int bottom = Marshal.ReadInt32(buf, off + 12);
                        if (right <= left || bottom <= top) continue;
                        int s = vertical ? top : left;
                        int e = vertical ? bottom : right;
                        spans.Add(Tuple.Create(s, e));
                    }
                }
            }
            finally
            {
                Marshal.FreeHGlobal(buf);
            }
        }
        DeleteObject(rgn);
        spans.Sort((a, b) => a.Item1.CompareTo(b.Item1));
        var merged = new List<Tuple<int, int>>();
        foreach (var sp in spans)
        {
            if (merged.Count == 0 || sp.Item1 > merged[merged.Count - 1].Item2)
            {
                merged.Add(sp);
            }
            else if (sp.Item2 > merged[merged.Count - 1].Item2)
            {
                merged[merged.Count - 1] = Tuple.Create(merged[merged.Count - 1].Item1, sp.Item2);
            }
        }
        var major = new List<Tuple<int, int>>();
        foreach (var sp in merged)
        {
            if (sp.Item2 - sp.Item1 >= 24) major.Add(sp);
        }
        spanCount = major.Count;
        int gap = 0;
        for (int i = 1; i < major.Count; i++)
        {
            int g = major[i].Item1 - major[i - 1].Item2;
            if (i == 1 || g < gap) gap = g;
        }
        minGap = gap;
        return string.Format("rgnSpans={0} rgnMinGap={1}px rgnRects={2}", spanCount, minGap, spans.Count);
    }

    public static string ValidateIslandsGapAndHover(string pngPath, out int hoverX, out int hoverY)
    {
        IntPtr hwnd = FindWindowW("Shell_TrayWnd", null);
        RECT rc = RequireWindowRect(hwnd);
        Rectangle screen = Screen.FromHandle(hwnd).Bounds;
        uint edge = DetectTaskbarEdge(rc, screen);
        using (var bmp = new Bitmap(pngPath))
        {
            return ValidateIslandsGapAndHover(bmp, edge, screen, rc, out hoverX, out hoverY, true);
        }
    }

    public static string ValidateIslandsGapAndHover(Bitmap bmp, uint edge, Rectangle screen, RECT rc, out int hoverX, out int hoverY)
    {
        return ValidateIslandsGapAndHover(bmp, edge, screen, rc, out hoverX, out hoverY, false);
    }

    private static string ValidateIslandsGapAndHover(Bitmap bmp, uint edge, Rectangle screen, RECT rc, out int hoverX, out int hoverY, bool validateWindowRgn)
    {
        hoverX = -1;
        hoverY = -1;
        bool vertical = edge == 0u || edge == 2u;
        int bandStart, bandEnd;
        GetTaskbarBand(bmp, edge, screen, rc, out bandStart, out bandEnd);
        if (bandEnd - bandStart < 8)
        {
            throw new InvalidOperationException(string.Format(
                "Invariant L5 failed: taskbar band is empty on edge {0} (band={1}..{2})", edge, bandStart, bandEnd));
        }

        int rgnSpans = 0, rgnMinGap = 0;
        string rgnInfo = "n/a";
        if (validateWindowRgn)
        {
            rgnInfo = QueryWindowRgnMainAxisSpans("Shell_TrayWnd", edge, out rgnSpans, out rgnMinGap);
            if (rgnSpans < 3)
            {
                throw new InvalidOperationException(string.Format(
                    "Invariant L5 failed: expected 3 separated islands in window region on edge {0} ({1})", edge, rgnInfo));
            }
            if (rgnMinGap < 6)
            {
                throw new InvalidOperationException(string.Format(
                    "Invariant L5 failed: window region island gaps collapsed on edge {0} ({1})", edge, rgnInfo));
            }
        }

        double spread, range;
        bool neutral = IsBackgroundNeutral(bmp, edge, bandStart, bandEnd, out spread, out range);
        List<Tuple<int, int>> islands;
        string source;
        if (neutral)
        {
            islands = MeasureIslands(bmp, edge, bandStart, bandEnd);
            if (islands.Count < 3)
            {
                throw new InvalidOperationException(string.Format(
                    "Invariant L5 failed: expected 3 separated islands on edge {0}, found {1} (band={2}..{3})",
                    edge, islands.Count, bandStart, bandEnd));
            }
            int gap01 = islands[1].Item1 - islands[0].Item2;
            int gap12 = islands[2].Item1 - islands[1].Item2;
            if (gap01 < 6 || gap12 < 6)
            {
                throw new InvalidOperationException(string.Format(
                    "Invariant L5 failed: island gaps collapsed on edge {0} (gap01={1}px, gap12={2}px)",
                    edge, gap01, gap12));
            }
            source = string.Format("pixel islands=3 gaps={0}/{1}px", gap01, gap12);
        }
        else
        {
            if (!validateWindowRgn)
            {
                throw new InvalidOperationException(string.Format(
                    "Invariant L5 failed: patterned background (std={0:F1}, range={1:F1}) without window region fallback", spread, range));
            }
            // Busy wallpaper breaks luma segmentation; gaps are validated from the real window region above.
            int spanStart = -1, spanEnd = -1;
            int seen = 0;
            var rgn = QueryWindowRgnMainAxisSpans("Shell_TrayWnd", edge, out rgnSpans, out rgnMinGap);
            // Recompute the middle major span for the hover target from the region data.
            IntPtr hwnd = FindWindowW("Shell_TrayWnd", null);
            IntPtr region = CreateRectRgn(0, 0, 0, 0);
            try
            {
                if (GetWindowRgn(hwnd, region) != 0)
                {
                    var spans = new List<Tuple<int, int>>();
                    uint bytes = GetRegionData(region, 0, IntPtr.Zero);
                    if (bytes >= 32)
                    {
                        IntPtr buf = Marshal.AllocHGlobal((int)bytes);
                        try
                        {
                            if (GetRegionData(region, bytes, buf) == bytes)
                            {
                                int count = Marshal.ReadInt32(buf, 8);
                                for (int i = 0; i < count; i++)
                                {
                                    int off = 32 + i * 16;
                                    int left = Marshal.ReadInt32(buf, off), top = Marshal.ReadInt32(buf, off + 4);
                                    int right = Marshal.ReadInt32(buf, off + 8), bottom = Marshal.ReadInt32(buf, off + 12);
                                    if (right <= left || bottom <= top) continue;
                                    spans.Add(Tuple.Create(vertical ? top : left, vertical ? bottom : right));
                                }
                            }
                        }
                        finally { Marshal.FreeHGlobal(buf); }
                    }
                    spans.Sort((a, b) => a.Item1.CompareTo(b.Item1));
                    var merged = new List<Tuple<int, int>>();
                    foreach (var sp in spans)
                    {
                        if (merged.Count == 0 || sp.Item1 > merged[merged.Count - 1].Item2) merged.Add(sp);
                        else if (sp.Item2 > merged[merged.Count - 1].Item2) merged[merged.Count - 1] = Tuple.Create(merged[merged.Count - 1].Item1, sp.Item2);
                    }
                    foreach (var sp in merged)
                    {
                        if (sp.Item2 - sp.Item1 < 24) continue;
                        if (seen == 1) { spanStart = sp.Item1; spanEnd = sp.Item2; break; }
                        seen++;
                    }
                }
            }
            finally { DeleteObject(region); }
            if (spanStart < 0)
            {
                throw new InvalidOperationException("Invariant L5 failed: could not resolve middle island span from window region");
            }
            islands = new List<Tuple<int, int>> { Tuple.Create(spanStart, spanEnd) };
            source = string.Format("pixel island segmentation skipped: patterned background (std={0:F1}, range={1:F1}); {2}", spread, range, rgnInfo);
        }

        int mainCenter = neutral
            ? (islands[1].Item1 + islands[1].Item2) / 2
            : (islands[0].Item1 + islands[0].Item2) / 2;
        int originX, originY;
        GetStripOrigin(edge, screen, bmp.Width, bmp.Height, out originX, out originY);
        int crossCenter = vertical
            ? Math.Max(0, Math.Min(bmp.Width - 1, (rc.Left + rc.Right) / 2 - originX))
            : Math.Max(0, Math.Min(bmp.Height - 1, (rc.Top + rc.Bottom) / 2 - originY));
        int imageX = vertical ? crossCenter : mainCenter;
        int imageY = vertical ? mainCenter : crossCenter;
        hoverX = originX + imageX;
        hoverY = originY + imageY;
        return source;
    }

    public static bool IsDesktopMeasurement(LiveStatus status, byte[] cfg, uint materialId)
    {
        return status != null && status.TapAttached != 0 && status.ActiveState == 0u &&
            cfg != null && cfg.Length >= 16 && (BitConverter.ToUInt32(cfg, 12) & 0xFFu) == materialId;
    }

    public static int SelfTest()
    {
        byte[] cfg = new byte[1804];
        WriteSchema4Material(cfg, 9u, 0u);
        WriteUInt32(cfg, 12, 9u);
        if (Math.Round(BitConverter.ToSingle(cfg, 48) * 255.0) != 0x12 ||
            Math.Round(BitConverter.ToSingle(cfg, 52) * 255.0) != 0x12 ||
            Math.Round(BitConverter.ToSingle(cfg, 56) * 255.0) != 0x12)
            throw new InvalidOperationException("SelfTest: MicaAlt must serialize #121212.");
        var status = new LiveStatus { TapAttached = 1, ActiveState = 0 };
        if (!IsDesktopMeasurement(status, cfg, 9u)) throw new InvalidOperationException("SelfTest: desktop measurement rejected.");
        status.ActiveState = 5;
        if (IsDesktopMeasurement(status, cfg, 9u)) throw new InvalidOperationException("SelfTest: Battery Saver measurement accepted.");
        status.ActiveState = 0;
        if (IsDesktopMeasurement(status, cfg, 8u)) throw new InvalidOperationException("SelfTest: wrong applied material accepted.");
        for (uint edge = 0; edge < 4; edge++)
        {
            bool vertical = edge == 0u || edge == 2u;
            int width = vertical ? 64 : 192;
            int height = vertical ? 192 : 64;
            using (var bmp = new Bitmap(width, height, PixelFormat.Format32bppArgb))
            using (var g = Graphics.FromImage(bmp))
            {
                g.Clear(Color.Black);
                for (int i = 0; i < 3; i++)
                {
                    int start = 10 + i * 60;
                    var rect = vertical
                        ? new Rectangle(edge == 2u ? 38 : 6, start, 20, 40)
                        : new Rectangle(start, edge == 3u ? 38 : 6, 40, 20);
                    using (var brush = new SolidBrush(Color.White)) g.FillRectangle(brush, rect);
                }
                var rc = new RECT {
                    Left = edge == 2u ? 160 : 0, Right = edge == 2u ? 192 : 32,
                    Top = edge == 3u ? 160 : 0, Bottom = edge == 3u ? 192 : 32
                };
                int hx, hy;
                string l5 = ValidateIslandsGapAndHover(bmp, edge, new Rectangle(0, 0, 192, 192), rc, out hx, out hy);
                if (!l5.StartsWith("pixel islands=3")) throw new InvalidOperationException("SelfTest: expected neutral pixel path, got: " + l5);
                int expectedX = vertical ? (edge == 2u ? 176 : 16) : 90;
                int expectedY = vertical ? 90 : (edge == 3u ? 176 : 16);
                if (hx != expectedX || hy != expectedY)
                    throw new InvalidOperationException(string.Format("SelfTest: hover mapping edge {0} got ({1},{2}), expected ({3},{4}).", edge, hx, hy, expectedX, expectedY));
            }
        }
        return 0;
    }

    public static string ValidateSettingsScreenNotFlat(string pngPath, string routeTag)
    {
        string info = ValidateCapturedStrip(pngPath, "Settings-" + routeTag);
        return info;
    }

    public static bool PostCloseByTitle(string title)
    {
        IntPtr hwnd = FindWindowW(null, title);
        if (hwnd == IntPtr.Zero) return false;
        return PostMessageW(hwnd, WmClose, IntPtr.Zero, IntPtr.Zero);
    }

    private static uint DetectTaskbarEdge(RECT rc, Rectangle screen)
    {
        int[] distance = {
            Math.Abs(rc.Left - screen.Left),
            Math.Abs(rc.Top - screen.Top),
            Math.Abs(rc.Right - screen.Right),
            Math.Abs(rc.Bottom - screen.Bottom)
        };
        uint best = 0u;
        for (uint i = 1; i < distance.Length; i++) if (distance[i] < distance[best]) best = i;
        return best;
    }

    private static RECT RequireWindowRect(IntPtr hwnd)
    {
        RECT rc;
        if (hwnd == IntPtr.Zero || !GetWindowRect(hwnd, out rc) || rc.Right <= rc.Left || rc.Bottom <= rc.Top)
            throw new InvalidOperationException("Shell_TrayWnd is unavailable.");
        return rc;
    }

    public static uint GetTaskbarEdge()
    {
        IntPtr hwnd = FindWindowW("Shell_TrayWnd", null);
        RECT rc = RequireWindowRect(hwnd);
        return DetectTaskbarEdge(rc, Screen.FromHandle(hwnd).Bounds);
    }

    public static void CaptureTaskbarStrip(string outPath, uint edge, int maxStripWidthPx)
    {
        IntPtr hwnd = FindWindowW("Shell_TrayWnd", null);
        RECT rc = RequireWindowRect(hwnd);
        Rectangle bounds = Screen.FromHandle(hwnd).Bounds;
        edge = DetectTaskbarEdge(rc, bounds); // actual window/monitor wins over caller default
        int x = bounds.Left;
        int y = bounds.Top;
        int w = bounds.Width;
        int h = bounds.Height;

        if (maxStripWidthPx > 0)
        {
            if (edge == 0u) // Left
            {
                w = Math.Min(bounds.Width, maxStripWidthPx);
            }
            else if (edge == 2u) // Right
            {
                w = Math.Min(bounds.Width, maxStripWidthPx);
                x = bounds.Right - w;
            }
            else if (edge == 1u) // Top
            {
                h = Math.Min(bounds.Height, maxStripWidthPx);
            }
            else // Bottom
            {
                h = Math.Min(bounds.Height, maxStripWidthPx);
                y = bounds.Bottom - h;
            }
        }

        using (var bmp = new Bitmap(w, h, PixelFormat.Format32bppArgb))
        using (var g = Graphics.FromImage(bmp))
        {
            g.CopyFromScreen(x, y, 0, 0, new Size(w, h), CopyPixelOperation.SourceCopy);
            bmp.Save(outPath, ImageFormat.Png);
        }
    }

    public static void CaptureWindowRect(string outPath, IntPtr hwnd)
    {
        RECT rc;
        if (hwnd == IntPtr.Zero || !GetWindowRect(hwnd, out rc) || rc.Right <= rc.Left || rc.Bottom <= rc.Top)
        {
            CaptureTaskbarStrip(outPath, 0u, 0);
            return;
        }
        Rectangle screen = Screen.FromHandle(hwnd).Bounds;
        int left = Math.Max(screen.Left, rc.Left);
        int top = Math.Max(screen.Top, rc.Top);
        int right = Math.Min(screen.Right, rc.Right);
        int bottom = Math.Min(screen.Bottom, rc.Bottom);
        int w = Math.Max(1, right - left);
        int h = Math.Max(1, bottom - top);
        using (var bmp = new Bitmap(w, h, PixelFormat.Format32bppArgb))
        using (var g = Graphics.FromImage(bmp))
        {
            g.CopyFromScreen(left, top, 0, 0, new Size(w, h), CopyPixelOperation.SourceCopy);
            bmp.Save(outPath, ImageFormat.Png);
        }
    }

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool WaitNamedPipeW(string lpNamedPipeName, uint nTimeOut);

    public static bool DetachStaleTap()
    {
        try
        {
            using (var client = new NamedPipeClientStream(".", "RoundlyTapIpc", PipeDirection.InOut))
            {
                client.Connect(200);
                byte[] req = new byte[16];
                Array.Copy(BitConverter.GetBytes(Magic), 0, req, 0, 4);
                Array.Copy(BitConverter.GetBytes(999u), 0, req, 4, 4);
                Array.Copy(BitConverter.GetBytes(12u), 0, req, 8, 4);
                Array.Copy(BitConverter.GetBytes(0u), 0, req, 12, 4);
                client.Write(req, 0, req.Length);
                client.Flush();
                byte[] hdr = new byte[16];
                ReadExact(client, hdr, DateTime.UtcNow.AddSeconds(5));
                if (BitConverter.ToUInt32(hdr, 0) != Magic || BitConverter.ToUInt32(hdr, 12) != 0 ||
            BitConverter.ToUInt32(hdr, 8) != 100u)
            throw new InvalidDataException("Invalid Detach response");
            }
            for (int i = 0; i < 50; i++)
            {
                if (!WaitNamedPipeW("\\\\.\\pipe\\RoundlyTapIpc", 50u) && Marshal.GetLastWin32Error() == 2)
                {
                    System.Threading.Thread.Sleep(500);
                    return true;
                }
                System.Threading.Thread.Sleep(50);
            }
            return false;
        }
        catch
        {
            return false;
        }
    }

    private static void ReadExact(Stream s, byte[] buf, DateTime deadline)
    {
        int off = 0;
        while (off < buf.Length)
        {
            double remaining = (deadline - DateTime.UtcNow).TotalMilliseconds;
            if (remaining <= 0) throw new TimeoutException("IPC read deadline exceeded");
            int n; if (s is NamedPipeClientStream) { var task = System.Threading.Tasks.Task.Factory.StartNew(() => s.Read(buf, off, buf.Length - off)); if (!task.Wait((int)Math.Max(1, Math.Min(remaining, 250)))) throw new TimeoutException("IPC read deadline exceeded"); n = task.Result; } else { if (s.CanTimeout) s.ReadTimeout = (int)Math.Max(1, Math.Min(remaining, 250)); n = s.Read(buf, off, buf.Length - off); }
            if (n <= 0) throw new EndOfStreamException("Unexpected EOF from RoundlyDaemonIpc");
            off += n;
        }
    }

    private static string ReadUtf8Z(byte[] buf, int offset, int maxLen)
    {
        int len = 0;
        while (len < maxLen && buf[offset + len] != 0) len++;
        return Encoding.UTF8.GetString(buf, offset, len);
    }

    public static byte[] SendIpc(uint msgType, byte[] payload, out uint respType)
    {
        if (string.IsNullOrEmpty(IpcClientPath))
            throw new InvalidOperationException("IPC peer client path is not configured");
        byte[] body = payload ?? new byte[0];
        var psi = new ProcessStartInfo();
        psi.FileName = IpcClientPath;
        psi.Arguments = msgType.ToString(CultureInfo.InvariantCulture) + " " + Convert.ToBase64String(body);
        psi.UseShellExecute = false;
        psi.RedirectStandardOutput = true;
        psi.RedirectStandardError = true;
        psi.CreateNoWindow = true;
        using (var proc = Process.Start(psi))
        {
            if (proc == null) throw new InvalidOperationException("Failed to start IPC peer client");
            string stdout = proc.StandardOutput.ReadToEnd();
            string stderr = proc.StandardError.ReadToEnd();
            if (!proc.WaitForExit(9000))
            {
                try { proc.Kill(); } catch { }
                throw new TimeoutException("IPC peer client timed out");
            }
            if (proc.ExitCode != 0)
                throw new IOException("IPC peer client failed: " + stderr.Trim());
            string line = stdout.Trim();
            string[] parts = line.Split(new char[] { ' ' }, 3);
            if (parts.Length < 2 || parts[0] != "OK")
                throw new InvalidDataException("Unexpected IPC peer output");
            respType = uint.Parse(parts[1], CultureInfo.InvariantCulture);
            string b64 = parts.Length > 2 ? parts[2] : string.Empty;
            return b64.Length == 0 ? new byte[0] : Convert.FromBase64String(b64);
        }
    }

    public static string IpcClientPath;

    public static LiveStatus GetStatus()
    {
        uint respType;
        byte[] payload = SendIpc(4u, null, out respType);
        if (respType == 101u)
        {
            throw new InvalidOperationException("Daemon returned Error: " + Encoding.UTF8.GetString(payload));
        }
        if (payload.Length != 144)
        {
            throw new InvalidDataException("Unexpected status payload size: " + payload.Length);
        }

        var st = new LiveStatus();
        st.ProtocolVersion = BitConverter.ToUInt32(payload, 0);
        st.DaemonPid = BitConverter.ToUInt32(payload, 4);
        st.ExplorerPid = BitConverter.ToUInt32(payload, 8);
        st.TapAttached = BitConverter.ToUInt32(payload, 12);
        st.SafeModeActive = BitConverter.ToUInt32(payload, 16);
        st.ConflictDetected = BitConverter.ToUInt32(payload, 20);
        st.ActiveState = BitConverter.ToUInt32(payload, 24);
        st.ActiveRenderTier = BitConverter.ToUInt32(payload, 28);
        st.TaskbarEdge = BitConverter.ToUInt32(payload, 32);
        st.LiveWallpaperDetected = BitConverter.ToUInt32(payload, 36);
        st.LastRenderGpuMs = BitConverter.ToSingle(payload, 40);
        st.AppliedRevision = BitConverter.ToUInt32(payload, 44);
        st.ConflictName = ReadUtf8Z(payload, 48, 64);
        st.OsBuild = ReadUtf8Z(payload, 112, 32);
        return st;
    }

    public static void ApplyPreset(uint presetIndex)
    {
        uint respType;
        byte[] body = BitConverter.GetBytes(presetIndex);
        byte[] payload = SendIpc(6u, body, out respType);
        if (respType == 101u)
        {
            throw new InvalidOperationException("ApplyPreset failed: " + Encoding.UTF8.GetString(payload));
        }
    }

    public static byte[] GetConfig()
    {
        uint respType;
        byte[] payload = SendIpc(2u, null, out respType);
        if (respType == 101u)
        {
            throw new InvalidOperationException("GetConfig failed: " + Encoding.UTF8.GetString(payload));
        }
        if (payload.Length != 1804)
        {
            throw new InvalidDataException("Unexpected config payload size: " + payload.Length);
        }
        return payload;
    }

    private static void WriteUInt32(byte[] buf, int offset, uint val)
    {
        Array.Copy(BitConverter.GetBytes(val), 0, buf, offset, 4);
    }

    private static void WriteFloat(byte[] buf, int offset, float val)
    {
        Array.Copy(BitConverter.GetBytes(val), 0, buf, offset, 4);
    }

    private static float EvalQuad(float y0, float yMid, float y1, float t)
    {
        float u = 1.0f - t;
        float ctrl = 2.0f * yMid - 0.5f * (y0 + y1);
        return u * u * y0 + 2.0f * u * t * ctrl + t * t * y1;
    }

    private static float LerpF(float a, float b, float t)
    {
        return a + (b - a) * t;
    }

    private static uint EncodeSchema4(uint materialId, uint variant, uint compactPref, bool adaptive)
    {
        uint safeId = materialId & 0xFFu;
        uint safeVar = variant & 0xFFu;
        uint safeCompact = compactPref & 0x3u;
        uint adaptBit = adaptive ? 0x00040000u : 0u;
        return 0x04000000u | adaptBit | (safeCompact << 16) | (safeVar << 8) | safeId;
    }

    private static void WriteSchema4Material(byte[] cfg, uint materialId, uint variant)
    {
        // Offsets match RoundlyConfigSnapshot.baseMaterial (offset 16, 76 bytes) and roundly_presets.h
        uint kind = 6u;
        uint preferredTier = 0u; // Auto
        float refraction = 0.0f, edgeWidth = 0.0f, dispersion = 0.0f, blur = 0.0f;
        float saturation = 1.0f, smoothK = 0.0f;
        float tintR = 0x20 / 255.0f, tintG = 0x20 / 255.0f, tintB = 0x20 / 255.0f, tintOpacity = 0.0f;
        float rimDarkening = 0.0f, specIntensity = 0.0f, specSharpness = 0.0f, fresnel = 0.0f;

        if (materialId == 0u) // LiquidGlass (0..100 frost in variant, default 35)
        {
            uint clamped = variant <= 100u ? variant : 35u;
            float f = clamped / 100.0f;
            kind = (clamped >= 50u) ? 7u : 6u;
            refraction = EvalQuad(1.00f, 0.72f, 0.32f, f);
            edgeWidth = LerpF(12.0f, 8.0f, f);
            dispersion = EvalQuad(0.55f, 0.30f, 0.08f, f);
            blur = EvalQuad(1.2f, 4.5f, 10.0f, f);
            saturation = EvalQuad(1.08f, 1.03f, 1.00f, f);
            tintR = 0x26 / 255.0f; tintG = 0x31 / 255.0f; tintB = 0x3B / 255.0f;
            tintOpacity = EvalQuad(0.08f, 0.18f, 0.38f, f);
            rimDarkening = LerpF(0.045f, 0.14f, f);
            specIntensity = LerpF(0.45f, 0.20f, f);
            specSharpness = LerpF(24.0f, 14.0f, f);
            fresnel = LerpF(1.00f, 0.60f, f);
        }
        else if (materialId == 8u) // Mica
        {
            kind = 4u; saturation = 1.00f;
            tintR = 0x20 / 255.0f; tintG = 0x20 / 255.0f; tintB = 0x20 / 255.0f; tintOpacity = 0.80f;
            specIntensity = 0.08f; specSharpness = 16.0f; fresnel = 0.16f;
        }
        else if (materialId == 9u) // MicaAlt (must match roundly_presets.h #121212)
        {
            kind = 5u; saturation = 1.00f;
            tintR = 0x12 / 255.0f; tintG = 0x12 / 255.0f; tintB = 0x12 / 255.0f; tintOpacity = 0.55f;
            specIntensity = 0.09f; specSharpness = 16.0f; fresnel = 0.18f;
        }
        else if (materialId == 7u) // WindowsBlur
        {
            kind = 3u; blur = 14.0f; saturation = 1.04f;
            tintR = 0x20 / 255.0f; tintG = 0x24 / 255.0f; tintB = 0x2A / 255.0f; tintOpacity = 0.18f;
            specIntensity = 0.08f; specSharpness = 14.0f; fresnel = 0.16f;
        }
        else if (materialId == 5u) // Clear
        {
            kind = 0u; preferredTier = 1u; saturation = 1.00f;
            tintR = 0.0f; tintG = 0.0f; tintB = 0.0f; tintOpacity = 0.0f;
        }
        else if (materialId == 10u) // Solid
        {
            kind = 1u; saturation = 1.00f;
            tintR = 0x20 / 255.0f; tintG = 0x20 / 255.0f; tintB = 0x20 / 255.0f; tintOpacity = 0.92f;
        }
        else // Acrylic (6)
        {
            kind = 2u; blur = 16.0f; saturation = 1.06f;
            tintR = 0x2C / 255.0f; tintG = 0x2C / 255.0f; tintB = 0x2C / 255.0f; tintOpacity = 0.15f;
            specIntensity = 0.09f; specSharpness = 16.0f; fresnel = 0.20f;
        }

        WriteUInt32(cfg, 16, kind);
        WriteUInt32(cfg, 20, preferredTier);
        WriteFloat(cfg, 24, refraction);
        WriteFloat(cfg, 28, edgeWidth);
        WriteFloat(cfg, 32, dispersion);
        WriteFloat(cfg, 36, blur);
        WriteFloat(cfg, 40, saturation);
        WriteFloat(cfg, 44, smoothK);
        WriteFloat(cfg, 48, tintR);
        WriteFloat(cfg, 52, tintG);
        WriteFloat(cfg, 56, tintB);
        WriteFloat(cfg, 60, tintOpacity);
        WriteFloat(cfg, 64, rimDarkening);
        WriteFloat(cfg, 68, specIntensity);
        WriteFloat(cfg, 72, specSharpness);
        WriteFloat(cfg, 76, fresnel);
        WriteFloat(cfg, 80, -0.52f);
        WriteFloat(cfg, 84, -0.85f);
        WriteUInt32(cfg, 88, 0u);
    }

    private static void WriteElementStyle(byte[] cfg, int offset, uint shape, float cornerRadius, float squircleExp, float padding, float margin, uint showOwnBackdrop)
    {
        WriteUInt32(cfg, offset + 0, shape);
        WriteFloat(cfg, offset + 4, cornerRadius);
        WriteFloat(cfg, offset + 8, squircleExp);
        WriteFloat(cfg, offset + 12, padding);
        WriteFloat(cfg, offset + 16, margin);
        WriteUInt32(cfg, offset + 20, showOwnBackdrop);
    }

    private static void WriteLayoutMode(byte[] cfg, uint mode)
    {
        // Preserves sizeMode(96), customThicknessPx(100), clickThrough*(124,128), fittsEdgeExtend(132)
        float outerMarginEdge = (mode == 0u) ? 0.0f : 5.0f;
        float outerMarginEnds = (mode == 0u) ? 0.0f : 12.0f;
        float islandGap = (mode == 1u) ? 10.0f : ((mode == 3u) ? 9.0f : 8.0f);
        float capsuleCornerRadius = (mode == 1u || mode == 3u) ? 999.0f : ((mode == 0u) ? 0.0f : 10.0f);
        float squircleExp = (mode == 2u) ? 3.8f : 2.0f;

        WriteUInt32(cfg, 92, mode);
        WriteFloat(cfg, 104, outerMarginEdge);
        WriteFloat(cfg, 108, outerMarginEnds);
        WriteFloat(cfg, 112, islandGap);
        WriteFloat(cfg, 116, capsuleCornerRadius);
        WriteFloat(cfg, 120, squircleExp);
        WriteUInt32(cfg, 136, 0u); // styleTrayOverflow = 0

        uint elemShape = (mode == 2u) ? 3u : ((mode == 3u) ? 1u : 0u);
        float elemCorner = (mode == 2u) ? 10.0f : ((mode == 3u) ? 999.0f : 0.0f);
        float elemExp = (mode == 2u) ? 3.8f : 2.0f;
        uint ownBackdrop = (mode == 3u) ? 1u : 0u;

        WriteElementStyle(cfg, 140, elemShape, elemCorner, elemExp, 2.0f, 2.0f, ownBackdrop); // startButton
        WriteElementStyle(cfg, 164, elemShape, elemCorner, elemExp, 2.0f, 2.0f, ownBackdrop); // appButtons
        uint trayShape = (mode == 3u) ? 4u : elemShape;
        WriteElementStyle(cfg, 188, trayShape, elemCorner, elemExp, 2.0f, 2.0f, ownBackdrop); // trayArea
        WriteElementStyle(cfg, 212, trayShape, elemCorner, elemExp, 2.0f, 2.0f, ownBackdrop); // notificationArea
    }

    public static void ApplySchema4(uint materialId, uint variant, bool adaptive, uint layoutMode, uint compactPref, bool disableMaximizedOverride)
    {
        byte[] cfg = GetConfig();
        uint rev = BitConverter.ToUInt32(cfg, 4);
        WriteUInt32(cfg, 4, rev + 1u);
        WriteUInt32(cfg, 8, 1u);
        WriteUInt32(cfg, 12, EncodeSchema4(materialId, variant, compactPref, adaptive));
        WriteSchema4Material(cfg, materialId, variant);
        WriteLayoutMode(cfg, layoutMode);
        if (disableMaximizedOverride)
        {
            WriteUInt32(cfg, 684, 0u); // MaximizedWindow disabled
        }
        uint respType;
        byte[] payload = SendIpc(3u, cfg, out respType);
        if (respType == 101u)
        {
            throw new InvalidOperationException("SetConfig failed: " + Encoding.UTF8.GetString(payload));
        }
    }

    public static void SetAdaptiveOnly(bool adaptive, bool disableMaximizedOverride)
    {
        byte[] cfg = GetConfig();
        uint rev = BitConverter.ToUInt32(cfg, 4);
        WriteUInt32(cfg, 4, rev + 1u);
        uint cur = BitConverter.ToUInt32(cfg, 12);
        if ((cur >> 24) == 4u)
        {
            uint next = adaptive ? (cur | 0x00040000u) : (cur & ~0x00040000u);
            WriteUInt32(cfg, 12, next);
        }
        else
        {
            WriteUInt32(cfg, 12, EncodeSchema4(0u, 35u, 0u, adaptive));
            WriteSchema4Material(cfg, 0u, 35u);
        }
        if (disableMaximizedOverride)
        {
            WriteUInt32(cfg, 684, 0u);
        }
        uint respType;
        byte[] payload = SendIpc(3u, cfg, out respType);
        if (respType == 101u)
        {
            throw new InvalidOperationException("SetConfig failed: " + Encoding.UTF8.GetString(payload));
        }
    }

    public static void DisableMaximizedOverride()
    {
        byte[] cfg = GetConfig();
        uint rev = BitConverter.ToUInt32(cfg, 4);
        WriteUInt32(cfg, 4, rev + 1u);
        // RoundlyConfigSnapshot.states[2] (MaximizedWindow) starts at byte offset 236 + 2 * 224 = 684.
        WriteUInt32(cfg, 684, 0u);
        uint respType;
        byte[] payload = SendIpc(3u, cfg, out respType);
        if (respType == 101u)
        {
            throw new InvalidOperationException("SetConfig failed: " + Encoding.UTF8.GetString(payload));
        }
    }

    public static void ResetTaskbar()
    {
        uint respType;
        byte[] payload = SendIpc(5u, null, out respType);
        if (respType == 101u)
        {
            throw new InvalidOperationException("ResetTaskbar failed: " + Encoding.UTF8.GetString(payload));
        }
    }

    public static void SetConfigRaw(byte[] cfg)
    {
        uint respType;
        byte[] payload = SendIpc(3u, cfg, out respType);
        if (respType == 101u)
        {
            throw new InvalidOperationException("SetConfig failed: " + Encoding.UTF8.GetString(payload));
        }
    }

    public static bool ConfigsEqualIgnoringRevision(byte[] a, byte[] b)
    {
        if (a == null || b == null || a.Length != 1804 || b.Length != 1804) return false;
        for (int i = 0; i < 1804; i++)
        {
            if (i >= 4 && i < 8) continue; // revision counter
            if (a[i] != b[i]) return false;
        }
        return true;
    }
}
'@

Add-Type -ReferencedAssemblies @('System', 'System.Core', 'System.Runtime', 'System.Collections', 'System.ComponentModel.Primitives', 'System.Diagnostics.Process', 'System.Threading', 'System.Threading.Thread', 'System.Drawing', 'System.Drawing.Common', 'System.Drawing.Primitives', 'System.Private.Windows.Core', 'System.Private.Windows.GdiPlus', 'System.Windows.Forms', 'System.IO.Pipes') -TypeDefinition $helperSource
[LiveSoakNative]::IpcClientPath = $ipcPeerExe
[LiveSoakNative]::InitDpiAwareness()

if ($SelfTest) {
    $peerIdentity = (& $ipcPeerExe --identity | Out-String).Trim()
    if ($LASTEXITCODE -ne 0 -or $peerIdentity -ne 'Roundly.Settings') {
        throw "IPC peer client identity check failed: '$peerIdentity' (exit=$LASTEXITCODE)"
    }
    $selfTestExit = [LiveSoakNative]::SelfTest()
    if ($selfTestExit -ne 0) { exit $selfTestExit }
    Write-Host 'live_soak.ps1 SelfTest: PASS (four edges, relative luma, MicaAlt, applied-state guard, IPC peer=Roundly.Settings.exe)'
    Remove-RoundlyIpcPeerClient -ExePath $ipcPeerExe
    exit 0
}

foreach ($req in @($daemonExe, $settingsExe)) {
    if (-not (Test-Path $req)) {
        throw "Required binary missing for live_soak: $req"
    }
}
if ([string]::IsNullOrWhiteSpace($ScreenshotDir)) {
    $ScreenshotDir = Join-Path ([System.IO.Path]::GetTempPath()) 'roundly_live_soak'
}
New-Item -ItemType Directory -Force -Path $ScreenshotDir | Out-Null

# Abort cleanly if another roundlyd / roundly_render instance is already active
$existingDaemon = Get-Process -Name 'roundlyd' -ErrorAction SilentlyContinue
if ($existingDaemon -and -not $UseRunningDaemon) {
    throw "Existing roundlyd process is already running (PID=$($existingDaemon.Id -join ',')). Stop it before live_soak or pass -UseRunningDaemon."
}
if ($UseRunningDaemon -and -not $existingDaemon) {
    throw "UseRunningDaemon requested but no running roundlyd process was found."
}

$soakStartTime = Get-Date
$explorerBefore = Get-Process -Name 'explorer' -ErrorAction Stop | Select-Object -First 1
$baselineExplorerPid = [uint32]$explorerBefore.Id
$baselineSummary = [LiveSoakNative]::GetWindowSummary('Shell_TrayWnd')
$baselineRgn = [LiveSoakNative]::QueryWindowRgnType('Shell_TrayWnd')
Write-Host "=== Roundly Live Desktop Soak ==="
Write-Host ("Baseline explorer PID={0}, {1}" -f $baselineExplorerPid, $baselineSummary)
if ($baselineRgn -ne 0) {
    Write-Warning ("Baseline Shell_TrayWnd has non-zero region (rgnType={0}) before soak started." -f $baselineRgn)
}

# Capture baseline strip screenshot (160 px wide on current edge)
$baselinePng = Join-Path $ScreenshotDir '00_baseline.png'
[LiveSoakNative]::CaptureTaskbarStrip($baselinePng, [uint32]0, 160)

$daemonLogSrc = Join-Path $env:LOCALAPPDATA 'Roundly\logs\roundlyd.log'
$logStartLine = if (Test-Path $daemonLogSrc) { @(Get-Content -LiteralPath $daemonLogSrc).Count } else { 0 }
$floatingSettledLine = -1

$userConfigPath = Join-Path $env:LOCALAPPDATA 'Roundly\config.json'
$hadOriginalConfig = Test-Path -LiteralPath $userConfigPath
$originalConfigBytes = if ($hadOriginalConfig) { [System.IO.File]::ReadAllBytes($userConfigPath) } else { $null }

$daemonProc = $null
$settingsProc = $null
$baselineIpcConfig = $null
$ipcRestoreOk = $true

try {
    $daemonStartedAt = [datetime]::UtcNow
    if ($ForceDetach -and -not $UseRunningDaemon) {
        if (-not [LiveSoakNative]::DetachStaleTap()) {
            throw 'Prior TAP pipe is still active; refusing to start live soak.'
        }
        Write-Host 'Detached prior passive RoundlyTAP instance before fresh injection.'
    }
    if ($UseRunningDaemon) {
        Write-Host 'Using existing running daemon (no spawn, no shutdown).'
    } else {
        Write-Host "Starting live daemon: $daemonExe"
        $daemonStartedAt = [datetime]::UtcNow
        $daemonProc = Start-Process -FilePath $daemonExe -WorkingDirectory $binDir -PassThru
        $null = Get-ProcessOwner -ProcessId $daemonProc.Id -ExpectedPath $daemonExe -NotBefore $daemonStartedAt.AddSeconds(-2)
        Start-Sleep -Milliseconds 300
    }

    # Wait up to 12s for TAP attachment
    $attachedStatus = $null
    $deadline = [DateTime]::UtcNow.AddSeconds(12)
    while ([DateTime]::UtcNow -lt $deadline) {
        if ($daemonProc -and $daemonProc.HasExited) {
            throw "roundlyd exited prematurely during attach (exit=$($daemonProc.ExitCode))"
        }
        try {
            $st = [LiveSoakNative]::GetStatus()
            if ($st.TapAttached -ne 0) {
                $attachedStatus = $st
                break
            }
            if ($st.SafeModeActive -ne 0) {
                throw "roundlyd entered Safe Mode during attach!"
            }
            if ($st.ConflictDetected -ne 0) {
                throw "Conflict detected during live soak: '$($st.ConflictName)'"
            }
        } catch {
            if ($_.Exception.Message -match 'Safe Mode|Conflict detected') { throw }
        }
        Start-Sleep -Milliseconds 250
    }

    if ($null -eq $attachedStatus) {
        $lastSt = $null
        try { $lastSt = [LiveSoakNative]::GetStatus() } catch {}
        throw ("Timed out waiting for TapAttached==1 within 12s. Last status: TapAttached={0}, SafeMode={1}, Conflict={2} ('{3}')" -f `
            $lastSt.TapAttached, $lastSt.SafeModeActive, $lastSt.ConflictDetected, $lastSt.ConflictName)
    }

    Write-Host ("TAP attached: DaemonPID={0} ExplorerPID={1} State={2} Edge={3} Tier={4} GPU={5:F3}ms Rev={6} Build={7}" -f `
        $attachedStatus.DaemonPid, $attachedStatus.ExplorerPid, $attachedStatus.ActiveState, $attachedStatus.TaskbarEdge, `
        $attachedStatus.ActiveRenderTier, $attachedStatus.LastRenderGpuMs, $attachedStatus.AppliedRevision, $attachedStatus.OsBuild)
    if ($attachedStatus.ExplorerPid -ne $baselineExplorerPid) {
        throw "Explorer PID changed unexpectedly ($baselineExplorerPid -> $($attachedStatus.ExplorerPid))"
    }
    $baselineIpcConfig = [LiveSoakNative]::GetConfig()
    [System.IO.File]::WriteAllBytes((Join-Path $ScreenshotDir 'original_ipc_config.bin'), $baselineIpcConfig)

    # Schema v4 Material-First orthogonal sweep via SetConfig (Material x Shape + Adaptive)
    $materialSweep = @(
        @{ Mat = [uint32]0; Var = [uint32]0;   Adapt = $false; Mode = [uint32]2; Label = 'LiquidGlass 0% (Islands)';   File = '01_mat_liquid_0.png' },
        @{ Mat = [uint32]0; Var = [uint32]50;  Adapt = $false; Mode = [uint32]2; Label = 'LiquidGlass 50% (Islands)';  File = '01b_mat_liquid_50.png' },
        @{ Mat = [uint32]0; Var = [uint32]100; Adapt = $false; Mode = [uint32]2; Label = 'LiquidGlass 100% (Islands)'; File = '01c_mat_liquid_100.png' },
        @{ Mat = [uint32]8; Var = [uint32]0;   Adapt = $false; Mode = [uint32]2; Label = 'Mica (Islands)';             File = '02_mat_mica.png' },
        @{ Mat = [uint32]9; Var = [uint32]0;   Adapt = $false; Mode = [uint32]2; Label = 'MicaAlt (Islands)';          File = '03_mat_mica_alt.png' },
        @{ Mat = [uint32]6; Var = [uint32]0;   Adapt = $false; Mode = [uint32]2; Label = 'Acrylic (Islands)';          File = '04_mat_acrylic.png' },
        @{ Mat = [uint32]7; Var = [uint32]0;   Adapt = $false; Mode = [uint32]2; Label = 'Blur (Islands)';             File = '05_mat_blur.png' }
    )

    $edge = $attachedStatus.TaskbarEdge
    if ($DumpOnly) {
        [LiveSoakNative]::ApplySchema4([uint32]0, [uint32]35, $false, [uint32]2, [uint32]0, $true)
        $dumpDeadline = [DateTime]::UtcNow.AddSeconds(6)
        while ([DateTime]::UtcNow -lt $dumpDeadline) {
            if ([LiveSoakNative]::QueryWindowRgnType('Shell_TrayWnd') -ne 0) {
                break
            }
            Start-Sleep -Milliseconds 200
        }
        Start-Sleep -Milliseconds 800
        $dst = Join-Path $ScreenshotDir '01_dump_islands.png'
        [LiveSoakNative]::CaptureTaskbarStrip($dst, $edge, 140)
    } else {
    Write-Host "Running Schema v4 Material sweep (Liquid 0/50/100, Mica, MicaAlt, Acrylic, Blur)..."
    $measurementSuitable = $true
    foreach ($entry in $materialSweep) {
        [LiveSoakNative]::ApplySchema4($entry.Mat, $entry.Var, $entry.Adapt, $entry.Mode, [uint32]0, $true)
        Start-Sleep -Milliseconds 650
        $st = [LiveSoakNative]::GetStatus()
        $winSummary = [LiveSoakNative]::GetWindowSummary('Shell_TrayWnd')
        Write-Host ("  Material {0}: State={1} Tap={2} SafeMode={3} Tier={4} GPU={5:F3}ms Rev={6} | {7}" -f `
            $entry.Label, $st.ActiveState, $st.TapAttached, $st.SafeModeActive, $st.ActiveRenderTier, $st.LastRenderGpuMs, $st.AppliedRevision, $winSummary)

        if ($st.TapAttached -eq 0 -or $st.SafeModeActive -ne 0) {
            throw "Material $($entry.Label) failed health check (TapAttached=$($st.TapAttached), SafeMode=$($st.SafeModeActive))"
        }
        $cfgApplied = [LiveSoakNative]::GetConfig()
        $entrySuitable = [LiveSoakNative]::IsDesktopMeasurement($st, $cfgApplied, $entry.Mat)
        if (-not $entrySuitable) {
            $measurementSuitable = $false
            Write-Warning ("Material {0}: measurement unsuitable (ActiveState={1}, applied material does not match)." -f $entry.Label, $st.ActiveState)
        }
        if ($entry.Mat -eq [uint32]9) {
            # MicaAlt serialized round-trip must match canonical roundly_presets.h #121212.
            $tintByte = [int][math]::Round(([BitConverter]::ToSingle($cfgApplied, 48)) * 255.0)
            if ($tintByte -ne 0x12) {
                throw ("MicaAlt serialized tint mismatch: got 0x{0:X2}, expected 0x12" -f $tintByte)
            }
        }
        if (-not [string]::IsNullOrEmpty($entry.File) -and $entrySuitable) {
            $pngPath = Join-Path $ScreenshotDir $entry.File
            [LiveSoakNative]::CaptureTaskbarStrip($pngPath, $edge, 160)
            [LiveSoakNative]::ValidateCapturedStrip($pngPath, $entry.Label)
        }
    }

    # Adaptive Wallpaper Color toggle sweep via SetConfig
    Write-Host "Testing Schema v4 Adaptive Wallpaper Color toggle..."
    [LiveSoakNative]::ApplySchema4([uint32]0, [uint32]35, $false, [uint32]2, [uint32]0, $true)
    Start-Sleep -Milliseconds 500
    [LiveSoakNative]::SetAdaptiveOnly($true, $true)
    Start-Sleep -Milliseconds 650
    $stAdaptLiquid = [LiveSoakNative]::GetStatus()
    Write-Host ("  Adaptive ON (LiquidGlass 35%): Tap={0} SafeMode={1} Tier={2} GPU={3:F3}ms Rev={4}" -f `
        $stAdaptLiquid.TapAttached, $stAdaptLiquid.SafeModeActive, $stAdaptLiquid.ActiveRenderTier, $stAdaptLiquid.LastRenderGpuMs, $stAdaptLiquid.AppliedRevision)
    if ($stAdaptLiquid.TapAttached -eq 0 -or $stAdaptLiquid.SafeModeActive -ne 0) {
        throw "Adaptive ON (LiquidGlass) failed health check"
    }
    [LiveSoakNative]::CaptureTaskbarStrip((Join-Path $ScreenshotDir '05a_adaptive_on_liquid.png'), $edge, 160)

    [LiveSoakNative]::ApplySchema4([uint32]8, [uint32]0, $true, [uint32]2, [uint32]0, $true)
    Start-Sleep -Milliseconds 550
    $stAdaptMica = [LiveSoakNative]::GetStatus()
    if ($stAdaptMica.TapAttached -eq 0 -or $stAdaptMica.SafeModeActive -ne 0) {
        throw "Adaptive ON (Mica) failed health check"
    }
    [LiveSoakNative]::SetAdaptiveOnly($false, $true)
    Start-Sleep -Milliseconds 450

    # Independent Shape sweep (Islands, Capsule, Circles, Docked) + Material x Shape combinations
    Write-Host "Testing Schema v4 independent Shapes (Islands, Capsule, Circles, Docked) across materials..."
    $shapeChecks = @(
        @{ Mat = [uint32]0; Var = [uint32]35; Mode = [uint32]2; Floating = $true;  File = '06_shape_islands_liquid.png';  Label = 'Islands (LiquidGlass 35%)' },
        @{ Mat = [uint32]0; Var = [uint32]35; Mode = [uint32]1; Floating = $true;  File = '06b_shape_capsule_liquid.png'; Label = 'Capsule (LiquidGlass 35%)' },
        @{ Mat = [uint32]0; Var = [uint32]35; Mode = [uint32]3; Floating = $true;  File = '06c_shape_circles_liquid.png'; Label = 'Circles (LiquidGlass 35%)' },
        @{ Mat = [uint32]6; Var = [uint32]0;  Mode = [uint32]0; Floating = $false; File = '06d_shape_docked_acrylic.png'; Label = 'Docked (Acrylic)' },
        @{ Mat = [uint32]8; Var = [uint32]0;  Mode = [uint32]1; Floating = $true;  File = '';                             Label = 'Capsule (Mica)' },
        @{ Mat = [uint32]9; Var = [uint32]0;  Mode = [uint32]3; Floating = $true;  File = '';                             Label = 'Circles (MicaAlt)' },
        @{ Mat = [uint32]7; Var = [uint32]0;  Mode = [uint32]2; Floating = $true;  File = '';                             Label = 'Islands (Blur)' }
    )
    foreach ($sc in $shapeChecks) {
        [LiveSoakNative]::ApplySchema4($sc.Mat, $sc.Var, $false, $sc.Mode, [uint32]0, $true)
        # Account for CompactDock 2-frame hysteresis + fitcheck_settle 360ms + threadpool coalescing (~930ms on Circles m=3)
        Start-Sleep -Milliseconds ($(if ($sc.Floating) { 1350 } else { 700 }))
        $fst = [LiveSoakNative]::GetStatus()
        $fWinSummary = [LiveSoakNative]::GetWindowSummary('Shell_TrayWnd')
        $fRgn = [LiveSoakNative]::QueryWindowRgnType('Shell_TrayWnd')
        $fRgnRects = [LiveSoakNative]::QueryWindowRgnRectCount('Shell_TrayWnd')
        $shotPath = if (-not [string]::IsNullOrEmpty($sc.File)) { Join-Path $ScreenshotDir $sc.File } else { '' }
        $shapeSuitable = [LiveSoakNative]::IsDesktopMeasurement($fst, [LiveSoakNative]::GetConfig(), $sc.Mat)
        if (-not $shapeSuitable) {
            $measurementSuitable = $false
            Write-Warning ("Shape {0}: measurement unsuitable (ActiveState={1}, applied material does not match)." -f $sc.Label, $fst.ActiveState)
        }
        if ($shotPath -and $shapeSuitable) {
            [LiveSoakNative]::CaptureTaskbarStrip($shotPath, $edge, 160)
            $lumaStats = [LiveSoakNative]::ValidateCapturedStrip($shotPath, $sc.Label)
        } else {
            $lumaStats = 'telemetry-only'
        }
        Write-Host ("  Shape {0}: State={1} Tap={2} Tier={3} GPU={4:F3}ms Rev={5} rgnRects={6} {7} | {8}" -f `
            $sc.Label, $fst.ActiveState, $fst.TapAttached, $fst.ActiveRenderTier, $fst.LastRenderGpuMs, $fst.AppliedRevision, $fRgnRects, $lumaStats, $fWinSummary)

        if ($fst.TapAttached -eq 0 -or $fst.SafeModeActive -ne 0) {
            throw "Shape '$($sc.Label)' failed health check (Tap=$($fst.TapAttached), SafeMode=$($fst.SafeModeActive))"
        }
        if ($sc.Floating) {
            if ($fRgn -eq 0) {
                throw "Expected custom clipped HRGN (rgnType!=0) for floating layout '$($sc.Label)', got rgnType=$fRgn"
            }
            if ($fRgnRects -lt 1 -or $fRgnRects -gt 8) {
                throw "Invariant L1 failed for '$($sc.Label)': expected rectangular HRGN rect count in 1..8, got $fRgnRects"
            }
            if ($fst.ActiveRenderTier -eq 3 -and $fst.LastRenderGpuMs -ge 2.0) {
                throw ("Invariant L2 failed for '{0}': GPU time {1:F3}ms >= 2.0ms" -f $sc.Label, $fst.LastRenderGpuMs)
            }
            if ($sc.Mode -eq 2 -and $sc.Mat -eq 0 -and $shotPath -and $shapeSuitable) {
                $hx = -1; $hy = -1
                $l5Info = [LiveSoakNative]::ValidateIslandsGapAndHover($shotPath, [ref]$hx, [ref]$hy)
                if ($l5Info -like 'pixel island segmentation skipped*') {
                    Write-Warning ("Islands L5: {0}" -f $l5Info)
                } else {
                    Write-Host ("  Islands L5: {0} ({1})" -f $l5Info, (Split-Path -Leaf $shotPath))
                }
                if ($hx -gt 0 -and $hy -gt 0) {
                    [void][LiveSoakNative]::SetCursorPos($hx, $hy)
                    Start-Sleep -Milliseconds 350
                    $hoverShotPath = Join-Path $ScreenshotDir '06_shape_islands_hover.png'
                    [LiveSoakNative]::CaptureTaskbarStrip($hoverShotPath, $edge, 160)
                    $hoverStats = [LiveSoakNative]::ValidateCapturedStrip($hoverShotPath, 'Islands Hover')
                    Write-Host ("  Hover capture at ({0},{1}): {2}" -f $hx, $hy, $hoverStats)
                    [void][LiveSoakNative]::SetCursorPos($hx + 320, $hy + 120)
                    Start-Sleep -Milliseconds 150
                } else {
                    Write-Warning "Could not locate Apps island hover target in 06_shape_islands_liquid.png"
                }
            }
        } else {
            if (-not [LiveSoakNative]::IsWindowUnclipped('Shell_TrayWnd')) {
                throw "Expected Docked layout '$($sc.Label)' to restore unclipped Shell_TrayWnd (rgnType=$fRgn)"
            }
        }
    }
    Write-Host ("Measurement suitability: {0}" -f $(if ($measurementSuitable) { 'PASS' } else { 'DEGRADED' }))

    if (Test-Path $daemonLogSrc) {
        $floatingSettledLine = @(Get-Content -LiteralPath $daemonLogSrc).Count
    }

    # Rapid-switch orthogonal stress burst (16 Material x Shape x Adaptive transitions via SetConfig)
    Write-Host "Running 16-switch rapid Schema v4 orthogonal burst..."
    $burstSteps = @(
        @{ Mat = [uint32]0; Var = [uint32]0;   Adapt = $false; Mode = [uint32]2 },
        @{ Mat = [uint32]0; Var = [uint32]50;  Adapt = $true;  Mode = [uint32]1 },
        @{ Mat = [uint32]0; Var = [uint32]100; Adapt = $false; Mode = [uint32]3 },
        @{ Mat = [uint32]8; Var = [uint32]0;   Adapt = $false; Mode = [uint32]2 },
        @{ Mat = [uint32]9; Var = [uint32]0;   Adapt = $true;  Mode = [uint32]0 },
        @{ Mat = [uint32]6; Var = [uint32]0;   Adapt = $false; Mode = [uint32]1 },
        @{ Mat = [uint32]7; Var = [uint32]0;   Adapt = $true;  Mode = [uint32]3 },
        @{ Mat = [uint32]0; Var = [uint32]35;  Adapt = $false; Mode = [uint32]2 }
    )
    for ($burst = 0; $burst -lt 16; $burst++) {
        $bs = $burstSteps[$burst % $burstSteps.Count]
        [LiveSoakNative]::ApplySchema4($bs.Mat, $bs.Var, $bs.Adapt, $bs.Mode, [uint32]0, $true)
        Start-Sleep -Milliseconds 100
    }
    [LiveSoakNative]::ApplySchema4([uint32]0, [uint32]35, $false, [uint32]2, [uint32]0, $true)
    Start-Sleep -Milliseconds 900
    $postBurst = [LiveSoakNative]::GetStatus()
    Write-Host ("Post-burst status: State={0} Tap={1} SafeMode={2} Tier={3} GPU={4:F3}ms Rev={5}" -f `
        $postBurst.ActiveState, $postBurst.TapAttached, $postBurst.SafeModeActive, $postBurst.ActiveRenderTier, $postBurst.LastRenderGpuMs, $postBurst.AppliedRevision)

    # Measure live idle CPU & WorkingSet across roundlyd.exe + roundly_render.exe
    Write-Host ("Measuring live idle CPU & RAM for {0}s..." -f $IdleSeconds)
    $idleDaemon = if ($UseRunningDaemon) { $existingDaemon | Select-Object -First 1 } else { $daemonProc }
    $d0 = Get-Process -Id $idleDaemon.Id -ErrorAction Stop
    $rProc = if ($UseRunningDaemon) {
        Get-Process -Name 'roundly_render' -ErrorAction SilentlyContinue | Select-Object -First 1
    } else {
        Get-OwnedRenderProcesses -ExpectedPath $renderExe -NotBefore $daemonStartedAt.AddSeconds(-2) | Select-Object -First 1
    }
    $dCpu0 = $d0.TotalProcessorTime.TotalSeconds
    $rCpu0 = if ($rProc) { $rProc.TotalProcessorTime.TotalSeconds } else { 0.0 }

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    Start-Sleep -Seconds $IdleSeconds
    $sw.Stop()
    $wallSec = [Math]::Max(0.1, $sw.Elapsed.TotalSeconds)

    $d1 = Get-Process -Id $idleDaemon.Id -ErrorAction Stop
    $dCpuPct = ([Math]::Max(0.0, ($d1.TotalProcessorTime.TotalSeconds - $dCpu0)) / $wallSec) * 100.0
    $dWsMb = [Math]::Round($d1.WorkingSet64 / 1MB, 2)
    Write-Host ("  Live roundlyd.exe idle: singleCore={0:F4}% (<0.5%) ws={1:F2}MB (<120MB)" -f $dCpuPct, $dWsMb)
    if ($dCpuPct -ge 0.5 -or $dWsMb -ge 120.0) {
        throw "Live roundlyd idle gate exceeded: cpu=$dCpuPct% ws=${dWsMb}MB"
    }

    if ($rProc) {
        $r1 = Get-Process -Id $rProc.Id -ErrorAction Stop
        $rCpuPct = ([Math]::Max(0.0, ($r1.TotalProcessorTime.TotalSeconds - $rCpu0)) / $wallSec) * 100.0
        $rWsMb = [Math]::Round($r1.WorkingSet64 / 1MB, 2)
        Write-Host ("  Live roundly_render.exe idle: singleCore={0:F4}% (<0.5%) ws={1:F2}MB (<120MB)" -f $rCpuPct, $rWsMb)
        if ($rCpuPct -ge 0.5 -or $rWsMb -ge 120.0) {
            throw "Live roundly_render idle gate exceeded: cpu=$rCpuPct% ws=${rWsMb}MB"
        }
    } else {
        Write-Warning "No live roundly_render.exe process found during idle window (Tier T1 fallback active?)."
    }

    # Live WinUI 3 Settings UI multi-page smoke test (3 new consumer pages + legacy route aliases)
    $settingsPages = @(
        @{ Tag = 'appearance'; File = '06_settings_appearance.png'; WaitSec = 4; Capture = $true },
        @{ Tag = 'behavior';   File = '06b_settings_behavior.png';  WaitSec = 3; Capture = $true },
        @{ Tag = 'app';        File = '06c_settings_app.png';       WaitSec = 3; Capture = $true },
        @{ Tag = 'rules';      File = '';                           WaitSec = 2; Capture = $false },
        @{ Tag = 'system';     File = '';                           WaitSec = 2; Capture = $false }
    )
    foreach ($sp in $settingsPages) {
        Write-Host ("Launching live Roundly.Settings.exe --page={0} smoke check..." -f $sp.Tag)
        $settingsProc = Start-Process -FilePath $settingsExe -ArgumentList @("--page=$($sp.Tag)") -WorkingDirectory (Split-Path -Parent $settingsExe) -PassThru
        Start-Sleep -Seconds $sp.WaitSec
        $settingsAlive = -not $settingsProc.HasExited
        Write-Host ("  Roundly.Settings page '{0}' alive after {1}s: {2}" -f $sp.Tag, $sp.WaitSec, $settingsAlive)
        if (-not $settingsAlive) {
            throw ("Roundly.Settings.exe (--page=$($sp.Tag)) exited early with code 0x{0:X8}" -f $settingsProc.ExitCode)
        }
        $settingsProc.Refresh()
        if ($sp.Capture -and -not [string]::IsNullOrEmpty($sp.File)) {
            $settingsPng = Join-Path $ScreenshotDir $sp.File
            [LiveSoakNative]::CaptureWindowRect($settingsPng, $settingsProc.MainWindowHandle)
            $uiLuma = [LiveSoakNative]::ValidateSettingsScreenNotFlat($settingsPng, $sp.Tag)
            Write-Host ("  Settings capture '{0}': {1}" -f $sp.File, $uiLuma)
        }
        [void]$settingsProc.CloseMainWindow()
        if (-not $settingsProc.WaitForExit(5000)) {
            Stop-Process -Id $settingsProc.Id -Force -ErrorAction SilentlyContinue
            throw "Roundly.Settings.exe (--page=$($sp.Tag)) did not exit cleanly after CloseMainWindow"
        }
        if ($settingsProc.ExitCode -ne 0) {
            throw ("Roundly.Settings.exe (--page=$($sp.Tag)) exited with non-zero code {0} (0x{0:X8})" -f $settingsProc.ExitCode)
        }
        Write-Host ("  Roundly.Settings page '{0}' exited cleanly (code={1})" -f $sp.Tag, $settingsProc.ExitCode)
        $settingsProc = $null
    }
    }

    # Emergency ResetTaskbar + Verify Clean Window Region Rollback
    Write-Host "Testing ResetTaskbar rollback..."
    [LiveSoakNative]::ResetTaskbar()
    Start-Sleep -Milliseconds 1000
    $postResetRgn = [LiveSoakNative]::QueryWindowRgnType('Shell_TrayWnd')
    $postResetUnclipped = [LiveSoakNative]::IsWindowUnclipped('Shell_TrayWnd')
    $postResetSummary = [LiveSoakNative]::GetWindowSummary('Shell_TrayWnd')
    Write-Host ("Post-ResetTaskbar Shell_TrayWnd: {0}" -f $postResetSummary)
    $postResetPng = Join-Path $ScreenshotDir '07_post_reset.png'
    [LiveSoakNative]::CaptureTaskbarStrip($postResetPng, $edge, 160)
    if (-not $postResetUnclipped) {
        throw "ResetTaskbar did not restore stock unclipped Shell_TrayWnd region (rgnType=$postResetRgn)"
    }

    if ($UseRunningDaemon) {
        Write-Host "UseRunningDaemon: skipping daemon WM_CLOSE shutdown (restoring config via IPC in finally)."
    } else {
        # Graceful daemon shutdown via WM_CLOSE
        Write-Host "Sending graceful WM_CLOSE to Roundly Daemon..."
        $posted = [LiveSoakNative]::PostCloseByTitle('Roundly Daemon')
        if (-not $posted -or -not $daemonProc.WaitForExit(6000)) {
            throw "roundlyd.exe did not respond to graceful WM_CLOSE within 6s"
        }
        Start-Sleep -Milliseconds 800
        $orphanRender = Get-OwnedRenderProcesses -ExpectedPath $renderExe -NotBefore $daemonStartedAt.AddSeconds(-2)
        if ($orphanRender) {
            throw "Orphan roundly_render.exe still running after roundlyd shutdown (PID=$($orphanRender.Id -join ','))"
        }
        Write-Host "Daemon & render worker exited gracefully with 0 orphan processes."
        $daemonProc = $null
    }
}
finally {
    $cleanupErrors = New-Object System.Collections.Generic.List[string]
    try {
        if ($settingsProc -and -not $settingsProc.HasExited) { Stop-OwnedProcess -ProcessId $settingsProc.Id -ExpectedPath $settingsExe }
        if (-not $UseRunningDaemon) {
            if ($daemonProc -and -not $daemonProc.HasExited) {
                try { [LiveSoakNative]::ResetTaskbar() } catch { $cleanupErrors.Add("ResetTaskbar: $($_.Exception.Message)") }
                Start-Sleep -Milliseconds 800
                if (-not [LiveSoakNative]::IsWindowUnclipped('Shell_TrayWnd')) { $cleanupErrors.Add('Taskbar region not restored in finally') }
                Stop-OwnedProcess -ProcessId $daemonProc.Id -ExpectedPath $daemonExe -NotBefore $daemonStartedAt.AddSeconds(-2)
            }
            foreach ($owned in @(Get-OwnedRenderProcesses -ExpectedPath $renderExe -NotBefore $daemonStartedAt.AddSeconds(-2))) {
                Stop-OwnedProcess -ProcessId $owned.Id -ExpectedPath $renderExe -NotBefore $daemonStartedAt.AddSeconds(-2)
            }
        }
    } catch { $cleanupErrors.Add($_.Exception.Message) }
    if (-not $UseRunningDaemon) {
        try { Restore-ConfigIfUnchanged -Path $userConfigPath -HadOriginal $hadOriginalConfig -OriginalBytes $originalConfigBytes } catch { $cleanupErrors.Add($_.Exception.Message) }
    } elseif ($null -ne $baselineIpcConfig) {
        try {
            $restoreCfg = [byte[]]$baselineIpcConfig.Clone()
            $restoreRev = [BitConverter]::ToUInt32($restoreCfg, 4)
            $revBytes = [BitConverter]::GetBytes([uint32]($restoreRev + 1u))
            [Array]::Copy($revBytes, 0, $restoreCfg, 4, 4)
            [LiveSoakNative]::SetConfigRaw($restoreCfg)
            Start-Sleep -Milliseconds 600
            $afterRestoreCfg = [LiveSoakNative]::GetConfig()
            $ipcRestoreOk = [LiveSoakNative]::ConfigsEqualIgnoringRevision($baselineIpcConfig, $afterRestoreCfg)
            if (-not $ipcRestoreOk) {
                Write-Warning 'GetConfig after restore differs from baseline beyond revision bytes.'
            }
        } catch {
            $ipcRestoreOk = $false
            Write-Warning ("Failed to restore config via IPC: " + $_.Exception.Message)
        }
    }
    Remove-RoundlyIpcPeerClient -ExePath $ipcPeerExe
    if ($cleanupErrors.Count -gt 0) { throw "Live soak cleanup failed: $($cleanupErrors -join '; ')" }

    $daemonLogSrc = Join-Path $env:LOCALAPPDATA 'Roundly\logs\roundlyd.log'
    if (Test-Path $daemonLogSrc) {
        Copy-Item -LiteralPath $daemonLogSrc -Destination (Join-Path $ScreenshotDir 'roundlyd.log') -Force -ErrorAction SilentlyContinue
    }
}

if ($UseRunningDaemon -and -not $ipcRestoreOk) {
    throw 'Config restore verification failed after running-daemon soak.'
}

# Verify [FITCHECK] settled invariants from this soak run's roundlyd.log lines
$copiedLog = Join-Path $ScreenshotDir 'roundlyd.log'
if (-not $DumpOnly -and (Test-Path $copiedLog)) {
    $allRunLines = @(Get-Content -LiteralPath $copiedLog | Select-Object -Skip $logStartLine)
    $fitLinesAll = @($allRunLines | Select-String '\[FITCHECK\]' | ForEach-Object { $_.Line })
    Write-Host ("Captured {0} [FITCHECK] log entries in this run:" -f $fitLinesAll.Count)
    foreach ($fl in $fitLinesAll) { Write-Host "  $fl" }
    if ($fitLinesAll.Count -eq 0) {
        throw "Invariant L4 failed: expected [FITCHECK] log lines during floating layout soak, got 0"
    }

    $preBurstLines = if ($floatingSettledLine -gt $logStartLine) {
        @($allRunLines | Select-Object -First ($floatingSettledLine - $logStartLine) | Select-String '\[FITCHECK\]' | ForEach-Object { $_.Line })
    } else {
        $fitLinesAll
    }

    $lastPreBurstByMode = @{}
    foreach ($fl in $preBurstLines) {
        if ($fl -match 'm=(\d+)\s+.*viol=(\d+)\s+vsm=(\d+)') {
            $lastPreBurstByMode[$Matches[1]] = @{ Viol = [int]$Matches[2]; Vsm = [int]$Matches[3] }
        }
    }
    foreach ($reqMode in @('1', '2', '3')) {
        if (-not $lastPreBurstByMode.ContainsKey($reqMode)) {
            throw "Invariant L4 failed: missing [FITCHECK] telemetry for floating mode m=$reqMode"
        }
        $entry = $lastPreBurstByMode[$reqMode]
        if ($entry.Viol -ne 0 -or $entry.Vsm -ne 0) {
            throw "Invariant L4 failed: settled floating mode m=$reqMode reported viol=$($entry.Viol) vsm=$($entry.Vsm)"
        }
    }

    $finalFit = $fitLinesAll[$fitLinesAll.Count - 1]
    if ($finalFit -match 'viol=(\d+)\s+vsm=(\d+)') {
        if ([int]$Matches[1] -ne 0 -or [int]$Matches[2] -ne 0) {
            throw "Invariant L4 failed: final settled [FITCHECK] reported viol=$($Matches[1]) vsm=$($Matches[2]) ($finalFit)"
        }
    }
}

# Post-flight Explorer & Event Log 1000 crash audit
$explorerAfter = Get-Process -Name 'explorer' -ErrorAction Stop | Select-Object -First 1
if ([uint32]$explorerAfter.Id -ne $baselineExplorerPid) {
    throw "explorer.exe restarted during soak ($baselineExplorerPid -> $($explorerAfter.Id))"
}

$crashEvents = @()
try {
    $crashEvents = @(Get-WinEvent -FilterHashtable @{
        LogName = 'Application'
        Id = 1000
        StartTime = $soakStartTime
    } -ErrorAction Stop | Where-Object {
        $_.Message -match 'explorer\.exe|roundlyd\.exe|roundly_render\.exe|Roundly\.Settings\.exe|RoundlyTAP'
    })
} catch {
    $errId = [string]$_.FullyQualifiedErrorId
    $errMsg = [string]$_.Exception.Message
    # Empty filtered result is a valid "0 crash events" outcome on localized Windows:
    # Get-WinEvent throws NoMatchingEventsFound ("No events were found..."/"Не найдены события...").
    $noMatchingEvents = ($errId -like 'NoMatchingEventsFound*') -or
        ($errMsg -match 'No events were found|No events found|Не найдены события')
    if (-not $noMatchingEvents) {
        throw "Application Event Log audit failed: $errMsg"
    }
    $crashEvents = @()
}

Write-Host ("Post-flight explorer PID={0} (unchanged), Event ID 1000 crashes={1}" -f $explorerAfter.Id, $crashEvents.Count)
if ($crashEvents.Count -gt 0) {
    $crashEvents | ForEach-Object { Write-Host $_.Message }
    throw "Detected $($crashEvents.Count) crash event(s) during live soak!"
}

Write-Host "Screenshots saved under: $ScreenshotDir"
Write-Host "=== LIVE SOAK PASSED ==="

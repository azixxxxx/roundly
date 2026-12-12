param(
    [int]$IdleSeconds = 15,
    [string]$ScreenshotDir = '',
    [switch]$ForceDetach,
    [switch]$DumpOnly
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$binDir = Join-Path $root 'build\x64-release\bin'
$daemonExe = Join-Path $binDir 'roundlyd.exe'
$settingsExe = Join-Path $root 'src\settings\bin\x64\Release\net10.0-windows10.0.26100.0\Roundly.Settings.exe'

foreach ($req in @($daemonExe, $settingsExe)) {
    if (-not (Test-Path $req)) {
        throw "Required binary missing for live_soak: $req"
    }
}

if ([string]::IsNullOrWhiteSpace($ScreenshotDir)) {
    $ScreenshotDir = Join-Path ([System.IO.Path]::GetTempPath()) 'roundly_live_soak'
}
New-Item -ItemType Directory -Force -Path $ScreenshotDir | Out-Null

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
using System.Drawing;
using System.Drawing.Imaging;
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

    public static void ValidateIslandsGapAndHover(string pngPath, out int hoverX, out int hoverY)
    {
        hoverX = -1;
        hoverY = -1;
        IntPtr hwnd = FindWindowW("Shell_TrayWnd", null);
        RECT rc = new RECT();
        if (hwnd != IntPtr.Zero) GetWindowRect(hwnd, out rc);

        using (var bmp = new Bitmap(pngPath))
        {
            int barW = rc.Right - rc.Left;
            int barMidX = Math.Max(12, Math.Min(bmp.Width - 13, (barW > 16 ? barW : bmp.Width) / 2));
            int xStart = Math.Max(2, barMidX - 18);
            int xEnd = Math.Min(bmp.Width - 3, barMidX + 18);
            bool inIsland = false;
            int islandStart = 0;
            var islands = new System.Collections.Generic.List<Tuple<int, int>>();
            for (int y = 0; y < bmp.Height; y++)
            {
                bool active = false;
                for (int x = xStart; x <= xEnd; x += 4)
                {
                    Color c = bmp.GetPixel(x, y);
                    double l = 0.2126 * c.R + 0.7152 * c.G + 0.0722 * c.B;
                    if (l > 14.0)
                    {
                        active = true;
                        break;
                    }
                }
                if (active && !inIsland) { inIsland = true; islandStart = y; }
                else if (!active && inIsland)
                {
                    inIsland = false;
                    if (y - islandStart >= 24) islands.Add(Tuple.Create(islandStart, y));
                }
            }
            if (inIsland && bmp.Height - islandStart >= 24) islands.Add(Tuple.Create(islandStart, bmp.Height));
            if (islands.Count < 3)
            {
                throw new InvalidOperationException(string.Format(
                    "Invariant L5 failed for {0}: expected 3 separated islands (Start/Apps/System), found {1}",
                    pngPath, islands.Count));
            }
            int gap01 = islands[1].Item1 - islands[0].Item2;
            int gap12 = islands[2].Item1 - islands[1].Item2;
            if (gap01 < 6 || gap12 < 6)
            {
                throw new InvalidOperationException(string.Format(
                    "Invariant L5 failed for {0}: island dark gap collapsed (gap01={1}px, gap12={2}px)",
                    pngPath, gap01, gap12));
            }

            if (hwnd != IntPtr.Zero)
            {
                int appsTop = islands[1].Item1;
                int appsH = islands[1].Item2 - islands[1].Item1;
                int btnCenter = Math.Max(24, Math.Min(appsH / 2, (barW > 16 ? barW : 96) * 2 / 5));
                hoverX = rc.Left + Math.Max(16, (rc.Right - rc.Left) / 2);
                hoverY = rc.Top + appsTop + btnCenter;
            }
        }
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

    public static void CaptureTaskbarStrip(string outPath, uint edge, int maxStripWidthPx)
    {
        Rectangle bounds = Screen.PrimaryScreen.Bounds;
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
                ReadExact(client, hdr);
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
            System.Threading.Thread.Sleep(500);
            return true;
        }
        catch
        {
            return false;
        }
    }

    private static void ReadExact(Stream s, byte[] buf)
    {
        int off = 0;
        while (off < buf.Length)
        {
            int n = s.Read(buf, off, buf.Length - off);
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
        byte[] body = payload ?? new byte[0];
        using (var client = new NamedPipeClientStream(".", "RoundlyDaemonIpc", PipeDirection.InOut))
        {
            client.Connect(2000);
            byte[] hdr = new byte[16];
            Array.Copy(BitConverter.GetBytes(Magic), 0, hdr, 0, 4);
            Array.Copy(BitConverter.GetBytes(ProtocolVersion), 0, hdr, 4, 4);
            Array.Copy(BitConverter.GetBytes(msgType), 0, hdr, 8, 4);
            Array.Copy(BitConverter.GetBytes((uint)body.Length), 0, hdr, 12, 4);
            client.Write(hdr, 0, 16);
            if (body.Length > 0) client.Write(body, 0, body.Length);
            client.Flush();

            byte[] rHdr = new byte[16];
            ReadExact(client, rHdr);
            uint rMagic = BitConverter.ToUInt32(rHdr, 0);
            if (rMagic != Magic) throw new InvalidDataException("Invalid IPC response magic");
            respType = BitConverter.ToUInt32(rHdr, 8);
            uint rSize = BitConverter.ToUInt32(rHdr, 12);
            byte[] rBody = new byte[rSize];
            if (rSize > 0) ReadExact(client, rBody);
            return rBody;
        }
    }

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

    public static void DisableMaximizedOverride()
    {
        byte[] cfg = GetConfig();
        uint rev = BitConverter.ToUInt32(cfg, 4);
        Array.Copy(BitConverter.GetBytes(rev + 1u), 0, cfg, 4, 4);
        // RoundlyConfigSnapshot.states[2] (MaximizedWindow) starts at byte offset 236 + 2 * 224 = 684.
        Array.Copy(BitConverter.GetBytes(0u), 0, cfg, 684, 4);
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
}
'@

Add-Type -ReferencedAssemblies @('System.Drawing', 'System.Windows.Forms') -TypeDefinition $helperSource
[LiveSoakNative]::InitDpiAwareness()

# Abort cleanly if another roundlyd / roundly_render instance is already active
$existingDaemon = Get-Process -Name 'roundlyd' -ErrorAction SilentlyContinue
if ($existingDaemon) {
    throw "Existing roundlyd process is already running (PID=$($existingDaemon.Id -join ',')). Stop it before live_soak."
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

$daemonProc = $null
$settingsProc = $null

try {
    if ($ForceDetach -and [LiveSoakNative]::DetachStaleTap()) {
        Write-Host 'Detached prior passive RoundlyTAP instance before fresh injection.'
    }
    Write-Host "Starting live daemon: $daemonExe"
    $daemonProc = Start-Process -FilePath $daemonExe -WorkingDirectory $binDir -PassThru
    Start-Sleep -Milliseconds 300

    # Wait up to 12s for TAP attachment
    $attachedStatus = $null
    $deadline = [DateTime]::UtcNow.AddSeconds(12)
    while ([DateTime]::UtcNow -lt $deadline) {
        if ($daemonProc.HasExited) {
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

    # Preset sweep across all permanent Schema 3 theme IDs {0, 2, 3, 4, 5, 6} + Liquid 0% & 100%
    $soakSweep = @(
        @{ Code = [uint32]0x03000000; Label = '0x03000000 (Liquid 0%)';   File = '01_preset0_liquid_0.png' },
        @{ Code = [uint32]0x03006400; Label = '0x03006400 (Liquid 100%)'; File = '01a_preset0_liquid_100.png' },
        @{ Code = [uint32]0x03000002; Label = '0x03000002 (ChromeOS Pill)'; File = '02_preset2_chromeos_pill.png' },
        @{ Code = [uint32]0x03000003; Label = '0x03000003 (Floating Glass)'; File = '03_preset3_floating_glass.png' },
        @{ Code = [uint32]0x03000004; Label = '0x03000004 (Floating Circles)'; File = '04_preset4_floating_circles.png' },
        @{ Code = [uint32]0x03000005; Label = '0x03000005 (Clear Minimal)'; File = '05_preset5_clear_minimal.png' },
        @{ Code = [uint32]0x03000006; Label = '0x03000006 (Fluent Acrylic)'; File = '05a_preset6_fluent_acrylic.png' }
    )

    $edge = $attachedStatus.TaskbarEdge
    if ($DumpOnly) {
        [LiveSoakNative]::ApplyPreset([uint32]0x03000000)
        [LiveSoakNative]::DisableMaximizedOverride()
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
    foreach ($entry in $soakSweep) {
        [LiveSoakNative]::ApplyPreset([uint32]$entry.Code)
        Start-Sleep -Milliseconds 700
        $st = [LiveSoakNative]::GetStatus()
        $winSummary = [LiveSoakNative]::GetWindowSummary('Shell_TrayWnd')
        Write-Host ("  Preset {0}: State={1} Tap={2} SafeMode={3} Tier={4} GPU={5:F3}ms Rev={6} | {7}" -f `
            $entry.Label, $st.ActiveState, $st.TapAttached, $st.SafeModeActive, $st.ActiveRenderTier, $st.LastRenderGpuMs, $st.AppliedRevision, $winSummary)

        if ($st.TapAttached -eq 0 -or $st.SafeModeActive -ne 0) {
            throw "Preset $($entry.Label) failed health check (TapAttached=$($st.TapAttached), SafeMode=$($st.SafeModeActive))"
        }
        if (-not [string]::IsNullOrEmpty($entry.File)) {
            $pngPath = Join-Path $ScreenshotDir $entry.File
            [LiveSoakNative]::CaptureTaskbarStrip($pngPath, $edge, 160)
        }
    }

    # Floating layout checks (bypassing MaximizedWindow -> Docked override so Islands, Pill, Circles render live)
    Write-Host "Testing floating non-docked layouts (MaximizedWindow override temporarily cleared)..."
    $floatingChecks = @(
        @{ Preset = [uint32]0x03000000; File = '01b_islands_live.png'; Label = 'Islands (Liquid Glass)' },
        @{ Preset = [uint32]0x03000002; File = '02b_pill_live.png';    Label = 'ChromebookPill' },
        @{ Preset = [uint32]0x03000004; File = '04b_circles_live.png'; Label = 'IndividualElements (Circles)' }
    )
    foreach ($fc in $floatingChecks) {
        [LiveSoakNative]::ApplyPreset([uint32]$fc.Preset)
        [LiveSoakNative]::DisableMaximizedOverride()
        Start-Sleep -Milliseconds 700
        $fst = [LiveSoakNative]::GetStatus()
        $fWinSummary = [LiveSoakNative]::GetWindowSummary('Shell_TrayWnd')
        $fRgn = [LiveSoakNative]::QueryWindowRgnType('Shell_TrayWnd')
        $fRgnRects = [LiveSoakNative]::QueryWindowRgnRectCount('Shell_TrayWnd')
        $shotPath = Join-Path $ScreenshotDir $fc.File
        [LiveSoakNative]::CaptureTaskbarStrip($shotPath, $edge, 160)
        $lumaStats = [LiveSoakNative]::ValidateCapturedStrip($shotPath, $fc.Label)
        Write-Host ("  Floating {0}: State={1} Tap={2} Tier={3} GPU={4:F3}ms Rev={5} rgnRects={6} {7} | {8}" -f `
            $fc.Label, $fst.ActiveState, $fst.TapAttached, $fst.ActiveRenderTier, $fst.LastRenderGpuMs, $fst.AppliedRevision, $fRgnRects, $lumaStats, $fWinSummary)
        if ($fRgn -eq 0) {
            throw "Expected custom clipped HRGN (rgnType!=0) for floating layout '$($fc.Label)', got rgnType=$fRgn"
        }
        if ($fRgnRects -lt 1 -or $fRgnRects -gt 8) {
            throw "Invariant L1 failed for '$($fc.Label)': expected rectangular HRGN rect count in 1..8, got $fRgnRects"
        }
        if ($fst.ActiveRenderTier -eq 3 -and $fst.LastRenderGpuMs -ge 2.0) {
            throw ("Invariant L2 failed for '{0}': GPU time {1:F3}ms >= 2.0ms" -f $fc.Label, $fst.LastRenderGpuMs)
        }
        if (($fc.Preset -band 0xFF) -eq 0) {
            $hx = -1; $hy = -1
            [LiveSoakNative]::ValidateIslandsGapAndHover($shotPath, [ref]$hx, [ref]$hy)
            if ($hx -gt 0 -and $hy -gt 0) {
                [void][LiveSoakNative]::SetCursorPos($hx, $hy)
                Start-Sleep -Milliseconds 350
                $hoverShotPath = Join-Path $ScreenshotDir '01c_islands_hover_t3.png'
                [LiveSoakNative]::CaptureTaskbarStrip($hoverShotPath, $edge, 160)
                $hoverStats = [LiveSoakNative]::ValidateCapturedStrip($hoverShotPath, 'Islands Hover')
                Write-Host ("  Hover capture at ({0},{1}): {2}" -f $hx, $hy, $hoverStats)
                [void][LiveSoakNative]::SetCursorPos($hx + 320, $hy + 120)
                Start-Sleep -Milliseconds 150
            } else {
                Write-Warning "Could not locate Apps island hover target in 01b_islands_live.png"
            }
        }
    }

    if (Test-Path $daemonLogSrc) {
        $floatingSettledLine = @(Get-Content -LiteralPath $daemonLogSrc).Count
    }

    # Rapid-switch stress burst (16 preset transitions at ~100ms cadence)
    Write-Host "Running 16-switch rapid preset burst..."
    $burstCodes = @(
        [uint32]0x03000000,
        [uint32]0x03006400,
        [uint32]0x03000002,
        [uint32]0x03000003,
        [uint32]0x03000004,
        [uint32]0x03000005,
        [uint32]0x03000006
    )
    for ($burst = 0; $burst -lt 16; $burst++) {
        [LiveSoakNative]::ApplyPreset($burstCodes[$burst % $burstCodes.Count])
        Start-Sleep -Milliseconds 100
    }
    [LiveSoakNative]::ApplyPreset([uint32]0x03000000)
    [LiveSoakNative]::DisableMaximizedOverride()
    Start-Sleep -Milliseconds 600
    $postBurst = [LiveSoakNative]::GetStatus()
    Write-Host ("Post-burst status: State={0} Tap={1} SafeMode={2} Tier={3} GPU={4:F3}ms Rev={5}" -f `
        $postBurst.ActiveState, $postBurst.TapAttached, $postBurst.SafeModeActive, $postBurst.ActiveRenderTier, $postBurst.LastRenderGpuMs, $postBurst.AppliedRevision)

    # Measure live idle CPU & WorkingSet across roundlyd.exe + roundly_render.exe
    Write-Host ("Measuring live idle CPU & RAM for {0}s..." -f $IdleSeconds)
    $d0 = Get-Process -Id $daemonProc.Id -ErrorAction Stop
    $rProc = Get-Process -Name 'roundly_render' -ErrorAction SilentlyContinue | Select-Object -First 1
    $dCpu0 = $d0.TotalProcessorTime.TotalSeconds
    $rCpu0 = if ($rProc) { $rProc.TotalProcessorTime.TotalSeconds } else { 0.0 }

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    Start-Sleep -Seconds $IdleSeconds
    $sw.Stop()
    $wallSec = [Math]::Max(0.1, $sw.Elapsed.TotalSeconds)

    $d1 = Get-Process -Id $daemonProc.Id -ErrorAction Stop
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

    # Graceful daemon shutdown via WM_CLOSE
    Write-Host "Sending graceful WM_CLOSE to Roundly Daemon..."
    $posted = [LiveSoakNative]::PostCloseByTitle('Roundly Daemon')
    if (-not $posted -or -not $daemonProc.WaitForExit(6000)) {
        throw "roundlyd.exe did not respond to graceful WM_CLOSE within 6s"
    }
    Start-Sleep -Milliseconds 800
    $orphanRender = Get-Process -Name 'roundly_render' -ErrorAction SilentlyContinue
    if ($orphanRender) {
        throw "Orphan roundly_render.exe still running after roundlyd shutdown (PID=$($orphanRender.Id -join ','))"
    }
    Write-Host "Daemon & render worker exited gracefully with 0 orphan processes."
    $daemonProc = $null
}
finally {
    if ($settingsProc -and -not $settingsProc.HasExited) {
        Stop-Process -Id $settingsProc.Id -Force -ErrorAction SilentlyContinue
    }
    if ($daemonProc -and -not $daemonProc.HasExited) {
        [void][LiveSoakNative]::PostCloseByTitle('Roundly Daemon')
        if (-not $daemonProc.WaitForExit(3000)) {
            Stop-Process -Id $daemonProc.Id -Force -ErrorAction SilentlyContinue
        }
    }
    Get-Process -Name 'roundly_render' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue

    $daemonLogSrc = Join-Path $env:LOCALAPPDATA 'Roundly\logs\roundlyd.log'
    if (Test-Path $daemonLogSrc) {
        Copy-Item -LiteralPath $daemonLogSrc -Destination (Join-Path $ScreenshotDir 'roundlyd.log') -Force -ErrorAction SilentlyContinue
    }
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
    $crashEvents = @()
}

Write-Host ("Post-flight explorer PID={0} (unchanged), Event ID 1000 crashes={1}" -f $explorerAfter.Id, $crashEvents.Count)
if ($crashEvents.Count -gt 0) {
    $crashEvents | ForEach-Object { Write-Host $_.Message }
    throw "Detected $($crashEvents.Count) crash event(s) during live soak!"
}

Write-Host "Screenshots saved under: $ScreenshotDir"
Write-Host "=== LIVE SOAK PASSED ==="

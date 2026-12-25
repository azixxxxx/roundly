<#
.SYNOPSIS
    Non-destructive Windows 11 high-FPS taskbar motion frame capture harness.

.DESCRIPTION
    Captures the taskbar strip (or an explicit rectangle) at high frame rates
    using ffmpeg ddagrab (primary, DXGI Desktop Duplication), ffmpeg gdigrab
    (fallback), or a compiled Win32 GDI BitBlt loop (last resort).  Emits
    timestamped PNG frames plus metadata.json for analyze_motion_gate.py.

    -DryRun validates parameters, probes backends, detects the target rect,
    prints the planned capture command and metadata schema, optionally writes
    a plan JSON, and exits 0 WITHOUT acquiring the live lock or touching the
    desktop.

    The live lock (.wiki/locks/live-desktop.lock) is acquired atomically only
    in real capture mode and always released in a finally block.

.EXAMPLE
    pwsh -File scripts/capture_motion_gate.ps1 -Scenario All -DryRun
    pwsh -File scripts/capture_motion_gate.ps1 -Scenario OpenApp -TargetFps 120 -DurationMs 1200 -RunAnalyzer
#>
param(
    [ValidateSet('OpenApp', 'CloseApp', 'Hover', 'CompactDockPopupStart', 'All')]
    [string]$Scenario = 'All',

    [string]$OutDir = '',

    [ValidateRange(60, 240)]
    [int]$TargetFps = 120,

    [ValidateRange(200, 10000)]
    [int]$DurationMs = 1200,

    [int]$TaskbarHeightPx = 72,

    [int]$CaptureX = -1,
    [int]$CaptureY = -1,
    [int]$CaptureWidth = -1,
    [int]$CaptureHeight = -1,

    [int]$ButtonX = -1,
    [int]$ButtonY = -1,
    [int]$ButtonWidth = -1,
    [int]$ButtonHeight = -1,

    [string]$LockPath = '',

    [ValidateSet('Auto', 'FfmpegDdagrab', 'FfmpegGdigrab', 'Win32Gdi')]
    [string]$Backend = 'Auto',

    [switch]$DryRun,

    [switch]$RunAnalyzer,

    [switch]$EnforceTiming,

    [string]$AnalyzerScript = ''
)

$ErrorActionPreference = 'Stop'

# ---------------------------------------------------------------------------
# Repository root and default paths
# ---------------------------------------------------------------------------
$root = Split-Path -Parent $PSScriptRoot
if (-not $LockPath) {
    $LockPath = Join-Path $root '.wiki\locks\live-desktop.lock'
}
if (-not $AnalyzerScript) {
    $AnalyzerScript = Join-Path $PSScriptRoot 'analyze_motion_gate.py'
}

# ---------------------------------------------------------------------------
# Helper: probe ffmpeg capture backends
# ---------------------------------------------------------------------------
function Get-FFmpegFilters {
    $ffmpeg = Get-Command ffmpeg -ErrorAction SilentlyContinue
    if (-not $ffmpeg) { return $null }
    try {
        $out = & ffmpeg -hide_banner -filters 2>&1 | Out-String
        return $out
    } catch {
        return $null
    }
}

function Get-FFmpegDevices {
    $ffmpeg = Get-Command ffmpeg -ErrorAction SilentlyContinue
    if (-not $ffmpeg) { return $null }
    try {
        $out = & ffmpeg -hide_banner -devices 2>&1 | Out-String
        return $out
    } catch {
        return $null
    }
}

function Test-FFmpegBackend {
    param([string]$Output, [string]$Name)
    if (-not $Output) { return $false }
    return ($Output -match ('\b' + [regex]::Escape($Name) + '\b'))
}

function Test-Win32GdiAvailable {
    try {
        Add-Type -AssemblyName System.Drawing -ErrorAction Stop
        return $true
    } catch {
        return $false
    }
}

# ---------------------------------------------------------------------------
# Helper: detect taskbar rectangle via Win32
# ---------------------------------------------------------------------------
function Get-TaskbarRect {
    try {
        $sig = @"
using System;
using System.Runtime.InteropServices;
public static class TaskbarNative {
    private static readonly IntPtr DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = new IntPtr(-4);
    private const int DESKTOPHORZRES = 118;
    private const int DESKTOPVERTRES = 117;

    [DllImport("user32.dll")]
    public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr dpiContext);
    [DllImport("user32.dll")]
    public static extern IntPtr FindWindow(string lpClassName, string lpWindowName);
    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);
    [DllImport("user32.dll")]
    public static extern uint GetDpiForWindow(IntPtr hWnd);
    [DllImport("user32.dll")]
    public static extern IntPtr GetDC(IntPtr hWnd);
    [DllImport("user32.dll")]
    public static extern int ReleaseDC(IntPtr hWnd, IntPtr hDC);
    [DllImport("gdi32.dll")]
    public static extern int GetDeviceCaps(IntPtr hdc, int index);
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int Left; public int Top; public int Right; public int Bottom; }

    public static int[] GetTaskbarRectAndDpi() {
        IntPtr prev = IntPtr.Zero;
        try {
            try { prev = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); } catch { }
            IntPtr hWnd = FindWindow("Shell_TrayWnd", null);
            if (hWnd == IntPtr.Zero) return null;
            RECT r;
            if (!GetWindowRect(hWnd, out r)) return null;
            uint dpi = 96;
            try {
                uint d = GetDpiForWindow(hWnd);
                if (d >= 96) dpi = d;
            } catch { }
            return new int[] { r.Left, r.Top, r.Right - r.Left, r.Bottom - r.Top, (int)dpi };
        } finally {
            if (prev != IntPtr.Zero) {
                try { SetThreadDpiAwarenessContext(prev); } catch { }
            }
        }
    }

    public static int[] GetPrimaryPhysicalSize() {
        IntPtr prev = IntPtr.Zero;
        IntPtr hdc = IntPtr.Zero;
        try {
            try { prev = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); } catch { }
            hdc = GetDC(IntPtr.Zero);
            if (hdc == IntPtr.Zero) return null;
            int w = GetDeviceCaps(hdc, DESKTOPHORZRES);
            int h = GetDeviceCaps(hdc, DESKTOPVERTRES);
            if (w <= 0 || h <= 0) return null;
            return new int[] { w, h };
        } finally {
            if (hdc != IntPtr.Zero) ReleaseDC(IntPtr.Zero, hdc);
            if (prev != IntPtr.Zero) {
                try { SetThreadDpiAwarenessContext(prev); } catch { }
            }
        }
    }
}
"@
        Add-Type -TypeDefinition $sig -ErrorAction Stop
        $rect = [TaskbarNative]::GetTaskbarRectAndDpi()
        if ($rect -and $rect.Length -eq 5 -and $rect[2] -gt 0 -and $rect[3] -gt 0) {
            return @{ X = $rect[0]; Y = $rect[1]; Width = $rect[2]; Height = $rect[3]; Dpi = $rect[4] }
        }
        $phys = [TaskbarNative]::GetPrimaryPhysicalSize()
        if ($phys -and $phys.Length -eq 2) {
            return @{ X = 0; Y = [Math]::Max(0, $phys[1] - $TaskbarHeightPx); Width = $phys[0]; Height = $TaskbarHeightPx; Dpi = 96 }
        }
    } catch {
        # Fall through to screen-based fallback
    }
    # Fallback: primary screen bottom strip
    try {
        Add-Type -AssemblyName System.Windows.Forms -ErrorAction Stop
        $screen = [System.Windows.Forms.Screen]::PrimaryScreen
        $b = $screen.Bounds
        return @{ X = $b.Left; Y = $b.Bottom - $TaskbarHeightPx; Width = $b.Width; Height = $TaskbarHeightPx; Dpi = 96 }
    } catch {
        return @{ X = 0; Y = 0; Width = 1920; Height = $TaskbarHeightPx; Dpi = 96 }
    }
}

# ---------------------------------------------------------------------------
# Helper: atomic lock acquisition
# ---------------------------------------------------------------------------
function Acquire-LiveLock {
    param([string]$Path, [string]$ScenarioName)
    $dir = Split-Path -Parent $Path
    if (-not (Test-Path $dir)) {
        New-Item -ItemType Directory -Path $dir -Force | Out-Null
    }
    if (Test-Path $Path) {
        $existing = $null
        try {
            $existing = Get-Content -Raw -Path $Path | ConvertFrom-Json
        } catch { }
        $ownerInfo = if ($existing) {
            "pid=$($existing.pid) script=$($existing.script) scenario=$($existing.scenario) startedUtc=$($existing.startedUtc)"
        } else { "unparseable content" }
        throw "Live desktop lock already held: $Path ($ownerInfo). Refusing to start capture."
    }
    $meta = [ordered]@{
        pid        = $PID
        script     = 'capture_motion_gate.ps1'
        scenario   = $ScenarioName
        startedUtc = [DateTime]::UtcNow.ToString('o')
    }
    $json = $meta | ConvertTo-Json -Compress
    # Atomic create: FileMode.CreateNew fails if the file already exists.
    $fs = $null
    try {
        $fs = [System.IO.File]::Open($Path, [System.IO.FileMode]::CreateNew, [System.IO.FileAccess]::Write, [System.IO.FileShare]::None)
        $bytes = [System.Text.Encoding]::UTF8.GetBytes($json)
        $fs.Write($bytes, 0, $bytes.Length)
        $fs.Flush()
    } catch [System.IO.IOException] {
        throw "Live desktop lock already held (atomic create failed): $Path"
    } finally {
        if ($fs) { $fs.Dispose() }
    }
}

function Release-LiveLock {
    param([string]$Path)
    if (Test-Path $Path) {
        Remove-Item -Path $Path -Force -ErrorAction SilentlyContinue
    }
}

# ---------------------------------------------------------------------------
# Resolve capture rectangle
# ---------------------------------------------------------------------------
$taskbarRect = Get-TaskbarRect
$taskbarDpi = if ($taskbarRect.ContainsKey('Dpi') -and $taskbarRect.Dpi -ge 96) { [int]$taskbarRect.Dpi } else { 96 }
$dpiScale = $taskbarDpi / 96.0
$scaledTaskbarThickness = if ($TaskbarHeightPx -gt 0) { [int][Math]::Round($TaskbarHeightPx * $dpiScale) } else { 0 }

if ($CaptureX -ge 0 -and $CaptureY -ge 0 -and $CaptureWidth -gt 0 -and $CaptureHeight -gt 0) {
    $captureRect = @{ X = $CaptureX; Y = $CaptureY; Width = $CaptureWidth; Height = $CaptureHeight }
    $rectSource = 'explicit'
} else {
    $capW = $taskbarRect.Width
    $capH = $taskbarRect.Height
    $capX = $taskbarRect.X
    $capY = $taskbarRect.Y
    if ($scaledTaskbarThickness -gt 0) {
        if ($taskbarRect.Height -gt $taskbarRect.Width) {
            # Vertical taskbar (Left/Right edge): preserve full height, expand thickness horizontally.
            $capW = [Math]::Max($taskbarRect.Width, $scaledTaskbarThickness)
            if ($taskbarRect.X -gt 0) {
                $capX = [Math]::Max(0, ($taskbarRect.X + $taskbarRect.Width) - $capW)
            }
        } else {
            # Horizontal taskbar (Top/Bottom edge): preserve full width, bottom-anchor unless Top edge (Y==0).
            $capH = [Math]::Max($taskbarRect.Height, $scaledTaskbarThickness)
            if ($taskbarRect.Y -gt 0) {
                $capY = [Math]::Max(0, ($taskbarRect.Y + $taskbarRect.Height) - $capH)
            }
        }
    }
    $captureRect = @{
        X      = $capX
        Y      = $capY
        Width  = $capW
        Height = $capH
    }
    $rectSource = 'taskbar-auto'
}

# For CompactDockPopupStart, extend away from the docked edge to include the popup region.
$popupRegionRect = $null
if ($Scenario -eq 'CompactDockPopupStart' -or $Scenario -eq 'All') {
    $popupExtent = [int][Math]::Round(340 * $dpiScale)
    if ($captureRect.Height -gt $captureRect.Width) {
        # Vertical taskbar: extend horizontally away from the docked edge.
        $px = if ($taskbarRect.X -gt 0) { [Math]::Max(0, $captureRect.X - $popupExtent) } else { $captureRect.X }
        $popupRegionRect = @{
            X      = $px
            Y      = $captureRect.Y
            Width  = $captureRect.Width + $popupExtent
            Height = $captureRect.Height
        }
    } else {
        # Horizontal taskbar: extend vertically away from the docked edge.
        $py = if ($taskbarRect.Y -gt 0) { [Math]::Max(0, $captureRect.Y - $popupExtent) } else { $captureRect.Y }
        $popupRegionRect = @{
            X      = $captureRect.X
            Y      = $py
            Width  = $captureRect.Width
            Height = $captureRect.Height + $popupExtent
        }
    }
}

# ---------------------------------------------------------------------------
# Probe backends
# ---------------------------------------------------------------------------
$ffmpegFilters = Get-FFmpegFilters
$ffmpegDevices = Get-FFmpegDevices
$hasDdagrab = Test-FFmpegBackend -Output $ffmpegFilters -Name 'ddagrab'
$hasGdigrab = Test-FFmpegBackend -Output $ffmpegDevices -Name 'gdigrab'
$hasWin32Gdi = Test-Win32GdiAvailable

$resolvedBackend = $Backend
if ($Backend -eq 'Auto') {
    if ($hasDdagrab) { $resolvedBackend = 'FfmpegDdagrab' }
    elseif ($hasGdigrab) { $resolvedBackend = 'FfmpegGdigrab' }
    elseif ($hasWin32Gdi) { $resolvedBackend = 'Win32Gdi' }
    else { $resolvedBackend = 'None' }
}

# ---------------------------------------------------------------------------
# Resolve output directory
# ---------------------------------------------------------------------------
$resolvedOutDir = $OutDir
if (-not $resolvedOutDir) {
    $stamp = [DateTime]::Now.ToString('yyyyMMdd-HHmmss')
    $resolvedOutDir = Join-Path $root "build\motion-gate\$Scenario-$stamp"
}

# ---------------------------------------------------------------------------
# Build planned ffmpeg command (for display / dry-run plan)
# ---------------------------------------------------------------------------
function Get-PlannedCaptureCommand {
    param([string]$BackendName, [string]$OutPath)
    $framePattern = Join-Path $OutPath 'frame_%04d.png'
    $durationSec = [math]::Round($DurationMs / 1000.0, 3).ToString([System.Globalization.CultureInfo]::InvariantCulture)
    $dupFrames = if ($EnforceTiming) { 'true' } else { 'false' }
    switch ($BackendName) {
        'FfmpegDdagrab' {
            $fc = "ddagrab=output_idx=0:framerate=$TargetFps`:video_size=$($captureRect.Width)x$($captureRect.Height):offset_x=$($captureRect.X):offset_y=$($captureRect.Y):dup_frames=$dupFrames,hwdownload,format=bgra,showinfo"
            return "ffmpeg -y -hide_banner -filter_complex `"$fc`" -t $durationSec -fps_mode passthrough `"$framePattern`""
        }
        'FfmpegGdigrab' {
            return "ffmpeg -y -hide_banner -f gdigrab -framerate $TargetFps -video_size $($captureRect.Width)x$($captureRect.Height) -offset_x $($captureRect.X) -offset_y $($captureRect.Y) -i desktop -vf showinfo -t $durationSec -fps_mode passthrough `"$framePattern`""
        }
        'Win32Gdi' {
            return "Win32GDI BitBlt loop -> $framePattern (Add-Type compiled, Per-Monitor DPI v2, real QPC timestamps)"
        }
        default {
            return 'NO CAPTURE BACKEND AVAILABLE'
        }
    }
}

# ---------------------------------------------------------------------------
# metadata.json schema description
# ---------------------------------------------------------------------------
$metadataSchema = @{
    schemaVersion   = '1.0'
    scenario        = $Scenario
    backend         = $resolvedBackend
    targetFps       = $TargetFps
    durationMs      = $DurationMs
    captureRect     = @{ x = $captureRect.X; y = $captureRect.Y; w = $captureRect.Width; h = $captureRect.Height }
    taskbarRect     = @{ x = $taskbarRect.X; y = $taskbarRect.Y; w = $taskbarRect.Width; h = $taskbarRect.Height }
    buttonRect      = $null
    popupRegionRect = $popupRegionRect
    createdUtc      = '<ISO-8601 UTC timestamp>'
    frames          = @(@{ index = 0; file = 'frame_0001.png'; qpcTicks = 0; timestampMs = 0.0 })
}

# ---------------------------------------------------------------------------
# DRY RUN: validate, probe, plan, exit 0. No lock, no capture.
# ---------------------------------------------------------------------------
if ($DryRun) {
    $plan = [ordered]@{
        dryRun           = $true
        scenario         = $Scenario
        backend          = $resolvedBackend
        backendProbes    = @{
            ffmpegAvailable = ($null -ne $ffmpegFilters)
            ddagrab         = $hasDdagrab
            gdigrab         = $hasGdigrab
            win32Gdi        = $hasWin32Gdi
        }
        targetFps        = $TargetFps
        durationMs       = $DurationMs
        rectSource       = $rectSource
        captureRect      = $captureRect
        taskbarRect      = $taskbarRect
        popupRegionRect  = $popupRegionRect
        lockPath         = $LockPath
        lockStatus       = if (Test-Path $LockPath) { 'exists (not acquired in dry-run)' } else { 'absent (would be acquired in real run)' }
        plannedCommand   = Get-PlannedCaptureCommand -BackendName $resolvedBackend -OutPath $resolvedOutDir
        metadataSchema   = $metadataSchema
        outDir           = $resolvedOutDir
    }

    Write-Host '[DRY-RUN] Motion gate capture plan:'
    Write-Host ("  scenario       : {0}" -f $Scenario)
    Write-Host ("  backend        : {0}" -f $resolvedBackend)
    Write-Host ("  targetFps      : {0}" -f $TargetFps)
    Write-Host ("  durationMs     : {0}" -f $DurationMs)
    Write-Host ("  rectSource     : {0}" -f $rectSource)
    Write-Host ("  captureRect    : x={0} y={1} w={2} h={3}" -f $captureRect.X, $captureRect.Y, $captureRect.Width, $captureRect.Height)
    Write-Host ("  taskbarRect    : x={0} y={1} w={2} h={3}" -f $taskbarRect.X, $taskbarRect.Y, $taskbarRect.Width, $taskbarRect.Height)
    if ($popupRegionRect) {
        Write-Host ("  popupRegion    : x={0} y={1} w={2} h={3}" -f $popupRegionRect.X, $popupRegionRect.Y, $popupRegionRect.Width, $popupRegionRect.Height)
    }
    Write-Host ("  lockPath       : {0}" -f $LockPath)
    Write-Host ("  lockStatus     : {0}" -f $plan.lockStatus)
    Write-Host ("  plannedCommand : {0}" -f $plan.plannedCommand)
    Write-Host '  metadataSchema :'
    Write-Host ($metadataSchema | ConvertTo-Json -Depth 6)

    if ($OutDir) {
        New-Item -ItemType Directory -Force -Path $resolvedOutDir | Out-Null
        $planPath = Join-Path $resolvedOutDir 'dryrun-plan.json'
        ($plan | ConvertTo-Json -Depth 8) | Set-Content -Path $planPath -Encoding UTF8
        Write-Host ("[DRY-RUN] Plan written: {0}" -f $planPath)
    }

    Write-Host '[DRY-RUN] OK - no lock acquired, no capture started.'
    exit 0
}

# ---------------------------------------------------------------------------
# REAL CAPTURE MODE
# ---------------------------------------------------------------------------
if ($resolvedBackend -eq 'None') {
    throw 'No capture backend available. Install ffmpeg with ddagrab/gdigrab or ensure System.Drawing is available.'
}

$lockAcquired = $false
$capDir = $null

try {
    # Acquire the live desktop lock atomically.
    Acquire-LiveLock -Path $LockPath -ScenarioName $Scenario
    $lockAcquired = $true
    Write-Host ("[capture] Lock acquired: {0}" -f $LockPath)

    # Determine concrete scenarios to run.
    $scenariosToRun = @()
    if ($Scenario -eq 'All') {
        $scenariosToRun = @('OpenApp', 'CloseApp', 'Hover', 'CompactDockPopupStart')
    } else {
        $scenariosToRun = @($Scenario)
    }

    $overallExit = 0
    foreach ($scen in $scenariosToRun) {
        $scenDir = Join-Path $resolvedOutDir $scen
        New-Item -ItemType Directory -Force -Path $scenDir | Out-Null
        $capDir = $scenDir

        # Adjust capture rect for popup scenario.
        $scenRect = $captureRect
        $scenPopupRect = $null
        if ($scen -eq 'CompactDockPopupStart' -and $popupRegionRect) {
            $scenRect = $popupRegionRect
            $scenPopupRect = $popupRegionRect
        }

        Write-Host ("[capture] Scenario={0} backend={1} fps={2} durationMs={3} dpi={4}" -f $scen, $resolvedBackend, $TargetFps, $DurationMs, $taskbarDpi)
        Write-Host ("[capture] Rect: x={0} y={1} w={2} h={3}" -f $scenRect.X, $scenRect.Y, $scenRect.Width, $scenRect.Height)

        $frames = @()
        $qpcFreq = [System.Diagnostics.Stopwatch]::Frequency
        $dupFrames = if ($EnforceTiming) { 'true' } else { 'false' }

        if ($resolvedBackend -eq 'FfmpegDdagrab' -or $resolvedBackend -eq 'FfmpegGdigrab') {
            $framePattern = Join-Path $scenDir 'frame_%04d.png'
            $durationSec = [math]::Round($DurationMs / 1000.0, 3).ToString([System.Globalization.CultureInfo]::InvariantCulture)
            $fpsStr = $TargetFps.ToString([System.Globalization.CultureInfo]::InvariantCulture)
            $wxh = "$($scenRect.Width)x$($scenRect.Height)"

            if ($resolvedBackend -eq 'FfmpegDdagrab') {
                $fc = "ddagrab=output_idx=0:framerate=$fpsStr`:video_size=$wxh`:offset_x=$($scenRect.X):offset_y=$($scenRect.Y):dup_frames=$dupFrames,hwdownload,format=bgra,showinfo"
                $ffmpegArgs = @(
                    '-y', '-hide_banner', '-loglevel', 'info',
                    '-filter_complex', $fc,
                    '-t', $durationSec,
                    '-fps_mode', 'passthrough',
                    $framePattern
                )
            } else {
                $ffmpegArgs = @(
                    '-y', '-hide_banner', '-loglevel', 'info',
                    '-f', 'gdigrab',
                    '-framerate', $fpsStr,
                    '-video_size', $wxh,
                    '-offset_x', $scenRect.X.ToString(),
                    '-offset_y', $scenRect.Y.ToString(),
                    '-i', 'desktop',
                    '-vf', 'showinfo',
                    '-t', $durationSec,
                    '-fps_mode', 'passthrough',
                    $framePattern
                )
            }

            Write-Host ("[capture] Running: ffmpeg {0}" -f ($ffmpegArgs -join ' '))
            $startTicks = [System.Diagnostics.Stopwatch]::GetTimestamp()
            $ptsTimesMs = New-Object System.Collections.Generic.List[double]
            $prevEap = $ErrorActionPreference
            $ErrorActionPreference = 'Continue'
            try {
                & ffmpeg @ffmpegArgs 2>&1 | ForEach-Object {
                    $line = "$_"
                    if ($line -match 'pts_time:([0-9]+(?:\.[0-9]+)?)') {
                        $ptsSec = [double]::Parse($Matches[1], [System.Globalization.CultureInfo]::InvariantCulture)
                        $ptsTimesMs.Add($ptsSec * 1000.0)
                    } elseif ($line -match '(?i)error|invalid|failed') {
                        Write-Host ("[ffmpeg] {0}" -f $line)
                    }
                }
            } finally {
                $ErrorActionPreference = $prevEap
            }
            if ($LASTEXITCODE -ne 0) {
                throw "ffmpeg exited with code $LASTEXITCODE"
            }

            $pngFiles = @(Get-ChildItem -Path $scenDir -Filter 'frame_*.png' | Sort-Object Name)
            $useRealPts = ($ptsTimesMs.Count -ge $pngFiles.Count -and $pngFiles.Count -gt 0)
            $ptsBaseMs = if ($useRealPts) { $ptsTimesMs[0] } else { 0.0 }
            $expectedIntervalMs = 1000.0 / $TargetFps
            for ($i = 0; $i -lt $pngFiles.Count; $i++) {
                $tsMs = if ($useRealPts) { $ptsTimesMs[$i] - $ptsBaseMs } else { $i * $expectedIntervalMs }
                $qpcTicks = $startTicks + [long]($tsMs * $qpcFreq / 1000.0)
                $frames += [ordered]@{
                    index       = $i
                    file        = $pngFiles[$i].Name
                    qpcTicks    = $qpcTicks
                    timestampMs = [math]::Round($tsMs, 3)
                }
            }
            if (-not $useRealPts -and $pngFiles.Count -gt 0) {
                Write-Warning "[capture] showinfo PTS count ($($ptsTimesMs.Count)) < frames ($($pngFiles.Count)); fell back to nominal timestamps."
            }
        }
        elseif ($resolvedBackend -eq 'Win32Gdi') {
            # Compiled C# Win32 GDI BitBlt loop returning real QPC timestamps per frame.
            $gdiSource = @"
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.Runtime.InteropServices;
using System.Diagnostics;

public static class GdiCapture {
    private static readonly IntPtr DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = new IntPtr(-4);
    [DllImport("user32.dll")]
    private static extern IntPtr SetThreadDpiAwarenessContext(IntPtr dpiContext);
    [DllImport("user32.dll")]
    private static extern IntPtr GetDC(IntPtr hWnd);
    [DllImport("user32.dll")]
    private static extern int ReleaseDC(IntPtr hWnd, IntPtr hDC);
    [DllImport("gdi32.dll")]
    private static extern bool BitBlt(IntPtr hdcDest, int nXDest, int nYDest, int nWidth, int nHeight,
        IntPtr hdcSrc, int nXSrc, int nYSrc, int dwRop);
    private const int SRCCOPY = 0x00CC0020;

    public static long[] Capture(string outDir, int x, int y, int w, int h, int fps, int durationMs) {
        IntPtr prevDpi = IntPtr.Zero;
        try { prevDpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); } catch { }
        IntPtr screenDc = GetDC(IntPtr.Zero);
        if (screenDc == IntPtr.Zero) {
            if (prevDpi != IntPtr.Zero) { try { SetThreadDpiAwarenessContext(prevDpi); } catch { } }
            return null;
        }
        var qpcTimestamps = new List<long>();
        double intervalMs = 1000.0 / fps;
        long freq = Stopwatch.Frequency;
        int frameIndex = 0;
        var sw = Stopwatch.StartNew();
        try {
            while (sw.ElapsedMilliseconds < durationMs) {
                long frameStart = Stopwatch.GetTimestamp();
                using (Bitmap bmp = new Bitmap(w, h, PixelFormat.Format24bppRgb)) {
                    using (Graphics g = Graphics.FromImage(bmp)) {
                        IntPtr destDc = g.GetHdc();
                        BitBlt(destDc, 0, 0, w, h, screenDc, x, y, SRCCOPY);
                        g.ReleaseHdc(destDc);
                    }
                    frameIndex++;
                    string name = "frame_" + frameIndex.ToString("D4") + ".png";
                    bmp.Save(Path.Combine(outDir, name), ImageFormat.Png);
                    qpcTimestamps.Add(frameStart);
                }
                double elapsedMs = (Stopwatch.GetTimestamp() - frameStart) * 1000.0 / freq;
                double sleepMs = intervalMs - elapsedMs;
                if (sleepMs > 0) System.Threading.Thread.Sleep((int)sleepMs);
            }
        } finally {
            ReleaseDC(IntPtr.Zero, screenDc);
            if (prevDpi != IntPtr.Zero) { try { SetThreadDpiAwarenessContext(prevDpi); } catch { } }
        }
        return qpcTimestamps.ToArray();
    }
}
"@
            Add-Type -TypeDefinition $gdiSource -ReferencedAssemblies @('System.Drawing') -ErrorAction Stop

            $qpcSamples = [GdiCapture]::Capture($scenDir, $scenRect.X, $scenRect.Y, $scenRect.Width, $scenRect.Height, $TargetFps, $DurationMs)
            if ($null -eq $qpcSamples) { throw 'Win32Gdi capture failed to acquire screen DC' }

            $pngFiles = @(Get-ChildItem -Path $scenDir -Filter 'frame_*.png' | Sort-Object Name)
            $count = [Math]::Min($pngFiles.Count, $qpcSamples.Length)
            $startTicks = if ($count -gt 0) { $qpcSamples[0] } else { [System.Diagnostics.Stopwatch]::GetTimestamp() }
            for ($i = 0; $i -lt $count; $i++) {
                $qpcTicks = $qpcSamples[$i]
                $tsMs = ($qpcTicks - $startTicks) * 1000.0 / $qpcFreq
                $frames += [ordered]@{
                    index       = $i
                    file        = $pngFiles[$i].Name
                    qpcTicks    = $qpcTicks
                    timestampMs = [math]::Round($tsMs, 3)
                }
            }
        }

        # Convert optional explicit buttonRect to capture-relative image coordinates.
        $metaButtonRect = $null
        if ($ButtonX -ge 0 -and $ButtonY -ge 0 -and $ButtonWidth -gt 0 -and $ButtonHeight -gt 0) {
            $metaButtonRect = @{
                x = $ButtonX - $scenRect.X
                y = $ButtonY - $scenRect.Y
                w = $ButtonWidth
                h = $ButtonHeight
            }
        }

        # Write metadata.json for this scenario.
        $meta = [ordered]@{
            schemaVersion   = '1.0'
            scenario        = $scen
            backend         = $resolvedBackend
            targetFps       = $TargetFps
            durationMs      = $DurationMs
            dpi             = $taskbarDpi
            captureRect     = @{ x = $scenRect.X; y = $scenRect.Y; w = $scenRect.Width; h = $scenRect.Height }
            taskbarRect     = @{ x = $taskbarRect.X; y = $taskbarRect.Y; w = $taskbarRect.Width; h = $taskbarRect.Height }
            buttonRect      = $metaButtonRect
            popupRegionRect = $scenPopupRect
            createdUtc      = [DateTime]::UtcNow.ToString('o')
            frames          = $frames
        }
        $metaPath = Join-Path $scenDir 'metadata.json'
        ($meta | ConvertTo-Json -Depth 8) | Set-Content -Path $metaPath -Encoding UTF8
        Write-Host ("[capture] Wrote {0} frames + metadata.json to {1}" -f $frames.Count, $scenDir)

        # Optionally run the analyzer.
        if ($RunAnalyzer) {
            if (-not (Test-Path $AnalyzerScript)) {
                Write-Warning "Analyzer script not found: $AnalyzerScript"
            } else {
                $reportPath = Join-Path $scenDir 'analysis-report.json'
                $analyzerArgs = @($AnalyzerScript, '--input', $scenDir, '--scenario', $scen, '--out', $reportPath)
                if ($EnforceTiming) { $analyzerArgs += '--enforce-timing' }
                Write-Host ("[capture] Running analyzer on {0}" -f $scenDir)
                & python @analyzerArgs
                $analyzerExit = $LASTEXITCODE
                Write-Host ("[capture] Analyzer exit code: {0}" -f $analyzerExit)
                if ($analyzerExit -gt $overallExit) {
                    $overallExit = $analyzerExit
                }
            }
        }
    }

    if ($overallExit -ne 0) {
        Write-Host ("[capture] Completed with analyzer exit code {0}." -f $overallExit)
        exit $overallExit
    }
    Write-Host '[capture] All scenarios completed.'
    exit 0
}
catch {
    Write-Error ("[capture] FAILED: {0}" -f $_.Exception.Message)
    exit 1
}
finally {
    if ($lockAcquired) {
        Release-LiveLock -Path $LockPath
        Write-Host ("[capture] Lock released: {0}" -f $LockPath)
    }
}

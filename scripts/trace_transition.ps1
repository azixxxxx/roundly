param(
    [string]$TraceFile = '',
    [string]$AuditDir = '',
    [string]$OutDir = '',
    [ValidateSet('open', 'close', 'morph', 'material')]
    [string]$Seq = 'open',
    [switch]$SelfTest,
    [switch]$AnalyzeAudit
)

# Roundly v1.2 stream A (anim-sync) offline transition trace helper.
# - TraceFile: [TRACE] lines produced by the TAP/daemon trace ring (numeric only).
# - AuditDir : read-only directory with reference seq CSV/PNG frames (offline analysis).
# - OutDir   : optional writable directory for evidence output (never AuditDir).
# Live desktop capture is PENDING_LIVE and is executed only by the coordinator
# after offline PASS (see docs/v1.2/anim-sync.md).

$ErrorActionPreference = 'Stop'

$script:AllowedStages = @(
    'xaml_mut', 'layout_req', 'solver', 'geom', 'hrgn', 'layout_q',
    'layout_sent', 'layout_recv', 'render_prep', 'present', 'surface_ready',
    'pointer', 'remove_fade'
)
$script:ForbiddenTokens = @('hwnd=', 'title=', '0x', 'window=', 'app=')

function Assert-TraceLinePrivate {
    param([string]$Line)
    foreach ($tok in $script:ForbiddenTokens) {
        if ($Line.IndexOf($tok, [System.StringComparison]::OrdinalIgnoreCase) -ge 0) {
            throw "Trace line contains forbidden private token '$tok'"
        }
    }
}

function ConvertFrom-TraceLine {
    param([string]$Line)
    Assert-TraceLinePrivate -Line $Line
    $pattern = '^\[TRACE\]\s+stage=([a-z_]+)\s+mon=(\d+)\s+gen=(\d+)\s+tid=(\d+)\s+qpc=(\d+)\s+v=(-?\d+(?:\.\d+)?)\s+f=(\d+)$'
    if ($Line -notmatch $pattern) {
        throw "Malformed trace line: $Line"
    }
    $stage = $Matches[1]
    if ($script:AllowedStages -notcontains $stage) {
        throw "Unknown trace stage: $stage"
    }
    [pscustomobject]@{
        Stage        = $stage
        MonitorKey   = [uint64]$Matches[2]
        Generation   = [uint64]$Matches[3]
        TransitionId = [uint64]$Matches[4]
        Qpc          = [uint64]$Matches[5]
        Value        = [double]$Matches[6]
        Flags        = [uint32]$Matches[7]
        Raw          = $Line
    }
}

function Read-TraceEvents {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) { throw "Trace file not found: $Path" }
    $events = @()
    foreach ($raw in Get-Content -LiteralPath $Path) {
        $line = $raw.Trim()
        if ([string]::IsNullOrWhiteSpace($line)) { continue }
        if ($line -match '^\d+,') { continue } # skip CSV frame rows if mixed
        $events += ConvertFrom-TraceLine -Line $line
    }
    return ,$events
}

function Get-TransitionLatencySummary {
    param(
        [object[]]$Events,
        [double]$QpcFrequency = [double][System.Diagnostics.Stopwatch]::Frequency
    )
    if ($QpcFrequency -le 0) { $QpcFrequency = 10000000.0 }
    $byTid = @{}
    # Local TAP events have process-local counters and must never be merged
    # into a cross-process chain. Shared events are keyed by full context.
    foreach ($ev in @($Events | Where-Object { ($_.Flags -band 1) -eq 0 })) {
        $key = '{0}|{1}|{2}' -f $ev.MonitorKey, $ev.Generation, $ev.TransitionId
        if (-not $byTid.ContainsKey($key)) { $byTid[$key] = New-Object System.Collections.ArrayList }
        [void]$byTid[$key].Add($ev)
    }
    $summary = @()
    foreach ($key in ($byTid.Keys | Sort-Object { [uint64]($_ -split '\|')[2] })) {
        $list = @($byTid[$key] | Sort-Object Qpc)
        $firstByStage = @{}
        $monotonic = $true
        [uint64]$prevQpc = 0
        foreach ($ev in $list) {
            if ($prevQpc -ne 0 -and $ev.Qpc -lt $prevQpc) { $monotonic = $false }
            $prevQpc = $ev.Qpc
            if (-not $firstByStage.ContainsKey($ev.Stage)) { $firstByStage[$ev.Stage] = $ev.Qpc }
        }
        $firstQpc = $list[0].Qpc
        $lastQpc = $list[-1].Qpc
        $deltaMs = {
            param([string]$a, [string]$b)
            if ($firstByStage.ContainsKey($a) -and $firstByStage.ContainsKey($b)) {
                return [math]::Round((([double]$firstByStage[$b] - [double]$firstByStage[$a]) / $QpcFrequency) * 1000.0, 3)
            }
            return $null
        }
        $summary += [pscustomobject]@{
            TransitionId       = $list[0].TransitionId
            MonitorKey         = $list[0].MonitorKey
            Events             = $list.Count
            MonotonicQpc       = $monotonic
            XamlToSolverMs     = & $deltaMs 'xaml_mut' 'solver'
            SolverToGeomMs     = & $deltaMs 'solver' 'geom'
            GeomToHrgnMs       = & $deltaMs 'geom' 'hrgn'
            HrgnToLayoutQMs    = & $deltaMs 'hrgn' 'layout_q'
            LayoutQToSentMs    = & $deltaMs 'layout_q' 'layout_sent'
            TotalMs            = [math]::Round((([double]$lastQpc - [double]$firstQpc) / $QpcFrequency) * 1000.0, 3)
        }
    }
    return ,$summary
}

function Read-SeqCsv {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) { throw "Sequence CSV not found: $Path" }
    $trigger = 0.0
    $frames = @()
    foreach ($line in Get-Content -LiteralPath $Path) {
        if ($line -match '^trigger\(ms\)=([0-9.]+)') { $trigger = [double]$Matches[1]; continue }
        if ($line -match '^(\d+),([0-9.]+),([0-9.]+),(\d+)$') {
            $frames += [pscustomobject]@{
                Index     = [int]$Matches[1]
                StartMs   = [double]$Matches[2]
                EndMs     = [double]$Matches[3]
                CaptureMs = [math]::Round([double]$Matches[3] - [double]$Matches[2], 2)
                OffsetMs  = [math]::Round([double]$Matches[2] - $trigger, 2)
            }
        }
    }
    return [pscustomobject]@{ TriggerMs = $trigger; Frames = $frames }
}

function Get-StartTopY {
    param([string]$PngPath, [int]$ColumnX = 24)
    Add-Type -AssemblyName System.Drawing
    $bmp = [System.Drawing.Bitmap]::FromFile($PngPath)
    try {
        if ($ColumnX -ge $bmp.Width) { return -1 }
        for ($y = 0; $y -lt $bmp.Height; $y++) {
            $c = $bmp.GetPixel($ColumnX, $y)
            if ($c.B -gt 20) { return $y }
        }
        return -1
    } finally {
        $bmp.Dispose()
    }
}

function Test-PathWithin {
    param([string]$Path, [string]$Root)
    $fullPath = [System.IO.Path]::GetFullPath($Path).TrimEnd('\', '/')
    $fullRoot = [System.IO.Path]::GetFullPath($Root).TrimEnd('\', '/')
    if ($fullRoot -eq [System.IO.Path]::GetPathRoot($fullRoot)) {
        return $fullPath.Equals($fullRoot, [System.StringComparison]::OrdinalIgnoreCase) -or
            $fullPath.StartsWith($fullRoot, [System.StringComparison]::OrdinalIgnoreCase)
    }
    return $fullPath.Equals($fullRoot, [System.StringComparison]::OrdinalIgnoreCase) -or
        $fullPath.StartsWith($fullRoot + [System.IO.Path]::DirectorySeparatorChar, [System.StringComparison]::OrdinalIgnoreCase)
}

function Invoke-SelfTest {
    $freq = 10000000.0
    $lines = @(
        '[TRACE] stage=xaml_mut mon=7 gen=1 tid=42 qpc=1000000 v=1.000 f=0',
        '[TRACE] stage=solver mon=7 gen=1 tid=42 qpc=1200000 v=0.000 f=0',
        '[TRACE] stage=geom mon=7 gen=1 tid=42 qpc=1300000 v=3.000 f=0',
        '[TRACE] stage=hrgn mon=7 gen=1 tid=42 qpc=1400000 v=3.000 f=0',
        '[TRACE] stage=layout_q mon=7 gen=1 tid=42 qpc=1500000 v=3.000 f=0',
        '[TRACE] stage=layout_sent mon=7 gen=1 tid=42 qpc=1700000 v=3.000 f=0',
        '[TRACE] stage=solver mon=7 gen=1 tid=42 qpc=1800000 v=9.000 f=1',
        '[TRACE] stage=solver mon=8 gen=1 tid=42 qpc=1900000 v=4.000 f=0'
    )
    $events = @()
    foreach ($l in $lines) { $events += ConvertFrom-TraceLine -Line $l }
    if ($events.Count -ne 8) { throw 'SelfTest: expected 8 events' }

    $rejected = $false
    try { [void](ConvertFrom-TraceLine -Line '[TRACE] stage=solver hwnd=0x1234') } catch { $rejected = $true }
    if (-not $rejected) { throw 'SelfTest: privacy guard did not reject hwnd/hex line' }

    $summary = Get-TransitionLatencySummary -Events $events -QpcFrequency $freq
    if ($summary.Count -ne 2) { throw 'SelfTest: expected 2 context-separated transitions' }
    $s = @($summary | Where-Object { $_.MonitorKey -eq 7 })[0]
    if ($null -eq $s -or $s.Events -ne 6) { throw 'SelfTest: local event was merged into shared transition' }
    if (-not $s.MonotonicQpc) { throw 'SelfTest: QPC should be monotonic' }
    if ([math]::Abs($s.XamlToSolverMs - 20.0) -gt 0.01) { throw "SelfTest: XamlToSolverMs=$($s.XamlToSolverMs)" }
    if ([math]::Abs($s.LayoutQToSentMs - 20.0) -gt 0.01) { throw "SelfTest: LayoutQToSentMs=$($s.LayoutQToSentMs)" }
    if ([math]::Abs($s.TotalMs - 70.0) -gt 0.01) { throw "SelfTest: TotalMs=$($s.TotalMs)" }

    $tmpCsv = Join-Path ([System.IO.Path]::GetTempPath()) ("roundly_trace_selftest_" + [guid]::NewGuid().ToString('N') + '.csv')
    try {
        @(
            'trigger(ms)=101.1858',
            '0,2.57,13.47,2238264',
            '1,37.67,48.34,2238264',
            '2,69.36,75.99,2238264'
        ) | Set-Content -LiteralPath $tmpCsv -Encoding ASCII
        $seq = Read-SeqCsv -Path $tmpCsv
        if ($seq.Frames.Count -ne 3) { throw 'SelfTest: expected 3 frames' }
        if ([math]::Abs($seq.Frames[1].OffsetMs - (37.67 - 101.1858)) -gt 0.01) { throw 'SelfTest: frame offset math' }
        if ([math]::Abs($seq.Frames[1].CaptureMs - 10.67) -gt 0.01) { throw 'SelfTest: capture duration math' }
    } finally {
        Remove-Item -LiteralPath $tmpCsv -Force -ErrorAction SilentlyContinue
    }
    if (-not (Test-PathWithin -Path 'C:\audit\frames' -Root 'C:\audit')) { throw 'SelfTest: child path rejected' }
    if (Test-PathWithin -Path 'C:\audit-old\frames' -Root 'C:\audit') { throw 'SelfTest: prefix sibling accepted' }
    Write-Host 'trace_transition.ps1 SelfTest: PASS (privacy, context isolation, QPC deltas, CSV offsets, path boundary)'
    return 0
}

function Invoke-AuditAnalysis {
    param([string]$Dir, [string]$SeqName, [string]$Out)
    if ([string]::IsNullOrWhiteSpace($Dir) -or -not (Test-Path -LiteralPath $Dir)) {
        throw "AuditDir is required for -AnalyzeAudit and must exist."
    }
    if (-not [string]::IsNullOrWhiteSpace($Out)) {
        $fullAudit = [System.IO.Path]::GetFullPath($Dir)
        $fullOut = [System.IO.Path]::GetFullPath($Out)
        if (Test-PathWithin -Path $fullOut -Root $fullAudit) {
            throw 'OutDir must not be inside AuditDir (audit data is read-only).'
        }
        New-Item -ItemType Directory -Force -Path $Out | Out-Null
    }
    $csvPath = Join-Path $Dir ($SeqName + '.csv')
    $seq = Read-SeqCsv -Path $csvPath
    $frames = @($seq.Frames)
    $startDeltas = @()
    for ($i = 1; $i -lt $frames.Count; $i++) {
        $startDeltas += [math]::Round($frames[$i].StartMs - $frames[$i - 1].StartMs, 2)
    }
    $sortedDeltas = @($startDeltas | Sort-Object)
    $median = if ($sortedDeltas.Count -gt 0) { $sortedDeltas[[int]($sortedDeltas.Count / 2)] } else { 0 }
    $rows = @()
    foreach ($f in $frames) {
        $png = Join-Path $Dir ("{0}{1}.png" -f $SeqName, $f.Index)
        $topY = if (Test-Path -LiteralPath $png) { Get-StartTopY -PngPath $png -ColumnX 24 } else { -1 }
        $rows += [pscustomobject]@{
            Frame      = $f.Index
            StartMs    = $f.StartMs
            EndMs      = $f.EndMs
            CaptureMs  = $f.CaptureMs
            OffsetMs   = $f.OffsetMs
            StartTopY  = $topY
        }
    }
    $validY = @($rows | Where-Object { $_.StartTopY -ge 0 } | ForEach-Object { $_.StartTopY })
    $minY = if ($validY.Count -gt 0) { ($validY | Measure-Object -Minimum).Minimum } else { -1 }
    $maxY = if ($validY.Count -gt 0) { ($validY | Measure-Object -Maximum).Maximum } else { -1 }

    $minDelta = if ($sortedDeltas.Count -gt 0) { $sortedDeltas[0] } else { 0 }
    $maxDelta = if ($sortedDeltas.Count -gt 0) { $sortedDeltas[-1] } else { 0 }
    Write-Host ("Audit seq={0} frames={1} triggerMs={2} startDeltaMedianMs={3} startDeltaMinMs={4} startDeltaMaxMs={5}" -f `
        $SeqName, $frames.Count, $seq.TriggerMs, $median, $minDelta, $maxDelta)
    Write-Host ("StartTopY (x=24, B>20): framesWithPixel={0}/{1} minY={2} maxY={3} stepPx={4}" -f `
        $validY.Count, $frames.Count, $minY, $maxY, ($maxY - $minY))

    if (-not [string]::IsNullOrWhiteSpace($Out)) {
        $rows | Export-Csv -LiteralPath (Join-Path $Out ("trace_transition_{0}.csv" -f $SeqName)) -Encoding UTF8
        $summaryPath = Join-Path $Out ("trace_transition_{0}.txt" -f $SeqName)
        @(
            ("seq={0}" -f $SeqName),
            ("frames={0}" -f $frames.Count),
            ("triggerMs={0}" -f $seq.TriggerMs),
            ("startDeltaMedianMs={0}" -f $median),
            ("startTopY_min={0}" -f $minY),
            ("startTopY_max={0}" -f $maxY),
            ("startTopY_stepPx={0}" -f ($maxY - $minY))
        ) | Set-Content -LiteralPath $summaryPath -Encoding UTF8
        Write-Host ("Wrote evidence to {0}" -f $Out)
    }
    return 0
}

if ($SelfTest) {
    exit (Invoke-SelfTest)
}

$exitCode = 0
if (-not [string]::IsNullOrWhiteSpace($TraceFile)) {
    $events = Read-TraceEvents -Path $TraceFile
    $summary = Get-TransitionLatencySummary -Events $events
    $summary | Format-Table -AutoSize | Out-String | Write-Host
    if (-not [string]::IsNullOrWhiteSpace($OutDir)) {
        New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
        $summary | Export-Csv -LiteralPath (Join-Path $OutDir 'trace_transition_summary.csv') -Encoding UTF8
    }
}
if ($AnalyzeAudit) {
    $exitCode = Invoke-AuditAnalysis -Dir $AuditDir -SeqName $Seq -Out $OutDir
}
if ([string]::IsNullOrWhiteSpace($TraceFile) -and -not $AnalyzeAudit -and -not $SelfTest) {
    Write-Host 'Usage: trace_transition.ps1 -SelfTest | -TraceFile <path> [-OutDir <dir>] | -AnalyzeAudit -AuditDir <dir> [-Seq open|close|morph|material] [-OutDir <dir>]'
}
exit $exitCode

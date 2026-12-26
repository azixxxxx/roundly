param([string]$AnalyzerScript = '', [string]$CaptureScript = '')
$ErrorActionPreference = 'Stop'

if (-not $AnalyzerScript) {
    $AnalyzerScript = Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'scripts\analyze_motion_gate.py'
}
if (-not $CaptureScript) {
    $CaptureScript = Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'scripts\capture_motion_gate.ps1'
}

$temp = Join-Path ([System.IO.Path]::GetTempPath()) ('roundly-motion-gate-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $temp | Out-Null

$passed = 0
$failed = 0

function Write-CasePass { param([string]$Name, [string]$Detail = '')
    $script:passed++
    if ($Detail) { Write-Host "[PASS] $Name $Detail" } else { Write-Host "[PASS] $Name" }
}
function Write-CaseFail { param([string]$Name, [string]$Reason)
    $script:failed++
    Write-Host "[FAIL] $Name : $Reason"
}

try {
    # -----------------------------------------------------------------------
    # Python fixture generator: writes synthetic PNG frames + metadata.json
    # for each test case into subdirectories of $temp.
    # -----------------------------------------------------------------------
    $generatorPath = Join-Path $temp 'gen_fixtures.py'
    $generatorCode = @'
import json, os, sys, math
from PIL import Image, ImageDraw

OUT = sys.argv[1]

# Visual language (shared contract with analyze_motion_gate.py):
#   background      (25, 25, 35)   dark blue-gray, low saturation
#   glass ring      (200,200,200)  bright gray, low sat, 3px border
#   glass interior  (45, 45, 55)   slightly elevated from bg
#   icon            (230, 80, 60)  saturated red-orange circle
#   popup panel     (180,180,190)  bright neutral rectangle
#   empty interior  (25, 25, 35)   same as background (hollow)

BG        = (25, 25, 35)
RING      = (200, 200, 200)
FILL      = (45, 45, 55)
ICON      = (230, 80, 60)
POPUP     = (180, 180, 190)
ICON2     = (60, 140, 230)   # secondary icon color (blue)

W, H = 800, 140
DOCK_CY = 70          # dock band center y
CELL = 44             # glass cell outer size
RING_W = 3
ICON_R = 8            # icon circle radius

def new_frame():
    return Image.new('RGB', (W, H), BG)

def draw_glass_cell(draw, cx, cy, size=CELL, ring=RING, fill=FILL, icon_color=ICON, icon_r=ICON_R, empty=False):
    half = size // 2
    x0, y0 = cx - half, cy - half
    x1, y1 = cx + half - 1, cy + half - 1
    # interior fill
    interior = BG if empty else fill
    draw.rectangle([x0 + RING_W, y0 + RING_W, x1 - RING_W, y1 - RING_W], fill=interior)
    # ring (4 sides)
    draw.rectangle([x0, y0, x1, y0 + RING_W - 1], fill=ring)
    draw.rectangle([x0, y1 - RING_W + 1, x1, y1], fill=ring)
    draw.rectangle([x0, y0, x0 + RING_W - 1, y1], fill=ring)
    draw.rectangle([x1 - RING_W + 1, y0, x1, y1], fill=ring)
    # icon
    if not empty and icon_color is not None:
        draw.ellipse([cx - icon_r, cy - icon_r, cx + icon_r, cy + icon_r], fill=icon_color)

def draw_popup(draw, x, y, w, h):
    draw.rectangle([x, y, x + w - 1, y + h - 1], fill=POPUP)

def draw_stray(draw, cx, cy, r=10, color=ICON):
    draw.ellipse([cx - r, cy - r, cx + r, cy + r], fill=color)

def write_case(name, frames, meta_extra=None, target_fps=120, interval_ms=None, scenario='OpenApp'):
    d = os.path.join(OUT, name)
    os.makedirs(d, exist_ok=True)
    if interval_ms is None:
        interval_ms = 1000.0 / target_fps
    frames_meta = []
    for i, img in enumerate(frames):
        fname = 'frame_%04d.png' % (i + 1)
        img.save(os.path.join(d, fname))
        frames_meta.append({
            'index': i,
            'file': fname,
            'qpcTicks': i * 16667,
            'timestampMs': round(i * interval_ms, 3),
        })
    meta = {
        'schemaVersion': '1.0',
        'scenario': scenario,
        'backend': 'Synthetic',
        'targetFps': target_fps,
        'durationMs': int(len(frames) * interval_ms),
        'captureRect': {'x': 0, 'y': 0, 'w': W, 'h': H},
        'taskbarRect': {'x': 0, 'y': DOCK_CY - 22, 'w': W, 'h': CELL},
        'buttonRect': None,
        'popupRegionRect': None,
        'createdUtc': '2026-01-01T00:00:00Z',
        'frames': frames_meta,
        'analysisHints': {
            'backgroundColor': list(BG),
            'backgroundTolerance': 24,
            'glassBorderMinLum': 140,
            'glassBorderMaxSat': 40,
            'iconSaturationThreshold': 40,
            'popupMinLum': 120,
            'popupMinArea': 2000,
            'dockBand': {'yMin': DOCK_CY - 30, 'yMax': DOCK_CY + 30},
            'maxPairDistance': 80,
        },
    }
    if meta_extra:
        meta.update(meta_extra)
        if 'analysisHints' in meta_extra:
            meta['analysisHints'].update(meta_extra['analysisHints'])
    with open(os.path.join(d, 'metadata.json'), 'w') as f:
        json.dump(meta, f, indent=2)
    return d

N_FRAMES = 10

# --- 1. clean-open-app: 3 cells slide right in sync, icons centered ---
frames = []
for i in range(N_FRAMES):
    img = new_frame()
    d = ImageDraw.Draw(img)
    offset = i * 3
    for cx in (60, 160, 260):
        draw_glass_cell(d, cx + offset, DOCK_CY)
    frames.append(img)
write_case('clean-open-app', frames, scenario='OpenApp')

# --- 2. clean-hover: cells static, one cell has brighter ring + icon pulse ---
frames = []
for i in range(N_FRAMES):
    img = new_frame()
    d = ImageDraw.Draw(img)
    for j, cx in enumerate((60, 160, 260)):
        if j == 1:
            # hover: brighter ring, slightly larger icon
            draw_glass_cell(d, cx, DOCK_CY, ring=(255, 255, 255), icon_r=ICON_R + (i % 3))
        else:
            draw_glass_cell(d, cx, DOCK_CY)
    frames.append(img)
write_case('clean-hover', frames, scenario='Hover')

# --- 3. clean-close-app: cells converge toward center in sync ---
frames = []
for i in range(N_FRAMES):
    img = new_frame()
    d = ImageDraw.Draw(img)
    t = i / float(N_FRAMES - 1)
    for cx in (60, 160, 260):
        # converge toward x=160
        new_cx = int(cx + (160 - cx) * t * 0.5)
        draw_glass_cell(d, new_cx, DOCK_CY)
    frames.append(img)
write_case('clean-close-app', frames, scenario='CloseApp')

# --- 4. invalid-open-app-static: static pre-opened window in OpenApp -> INVALID_SCENARIO ---
frames = []
for i in range(N_FRAMES):
    img = new_frame()
    d = ImageDraw.Draw(img)
    for cx in (60, 160, 260):
        draw_glass_cell(d, cx, DOCK_CY)
    frames.append(img)
write_case('invalid-open-app-static', frames, scenario='OpenApp')

# --- 4b. invalid-close-app-static: zero slot change and zero motion in CloseApp -> INVALID_SCENARIO ---
frames = []
for i in range(N_FRAMES):
    img = new_frame()
    d = ImageDraw.Draw(img)
    for cx in (60, 160, 260):
        draw_glass_cell(d, cx, DOCK_CY)
    frames.append(img)
write_case('invalid-close-app-static', frames, scenario='CloseApp')

# --- 4c. valid-open-app-slot-added: 4th icon cell added mid-sequence -> PASS ---
frames = []
for i in range(N_FRAMES):
    img = new_frame()
    d = ImageDraw.Draw(img)
    for cx in (60, 160, 260):
        draw_glass_cell(d, cx, DOCK_CY)
    if i >= 4:
        draw_glass_cell(d, 360, DOCK_CY, icon_color=ICON2)
    frames.append(img)
write_case('valid-open-app-slot-added', frames, scenario='OpenApp')

# --- 5. defect-empty-glass-circle: one cell has hollow interior ---
frames = []
for i in range(N_FRAMES):
    img = new_frame()
    d = ImageDraw.Draw(img)
    draw_glass_cell(d, 60, DOCK_CY)
    draw_glass_cell(d, 160, DOCK_CY, empty=True)   # hollow!
    draw_glass_cell(d, 260, DOCK_CY)
    frames.append(img)
write_case('defect-empty-glass-circle', frames, scenario='OpenApp')

# --- 6. defect-icon-glass-jump-22px: icon offset 22px from glass in mid frames ---
frames = []
for i in range(N_FRAMES):
    img = new_frame()
    d = ImageDraw.Draw(img)
    jump = 22 if 3 <= i <= 6 else 0
    for cx in (60, 160, 260):
        # draw glass cell without icon, then icon at offset
        draw_glass_cell(d, cx, DOCK_CY, icon_color=None)
        if jump:
            d.ellipse([cx + jump - ICON_R, DOCK_CY - ICON_R, cx + jump + ICON_R, DOCK_CY + ICON_R], fill=ICON)
        else:
            d.ellipse([cx - ICON_R, DOCK_CY - ICON_R, cx + ICON_R, DOCK_CY + ICON_R], fill=ICON)
    frames.append(img)
write_case('defect-icon-glass-jump-22px', frames, scenario='OpenApp')

# --- 7. defect-flying-cell-on-close: stray blob above dock band ---
frames = []
for i in range(N_FRAMES):
    img = new_frame()
    d = ImageDraw.Draw(img)
    t = i / float(N_FRAMES - 1)
    for cx in (60, 160, 260):
        new_cx = int(cx + (160 - cx) * t * 0.5)
        draw_glass_cell(d, new_cx, DOCK_CY)
    if i >= 4:
        # stray detached cell flying above the dock row
        draw_stray(d, 200, 15, r=12)
    frames.append(img)
write_case('defect-flying-cell-on-close', frames, scenario='CloseApp')

# --- 11. timing-p95-and-dropped: 33ms spikes in timestamps ---
frames = []
for i in range(N_FRAMES):
    img = new_frame()
    d = ImageDraw.Draw(img)
    for cx in (60, 160, 260):
        draw_glass_cell(d, cx, DOCK_CY)
    frames.append(img)
# Build custom timestamps: mostly 8.33ms, with 33ms spikes
d = os.path.join(OUT, 'timing-p95-and-dropped')
os.makedirs(d, exist_ok=True)
frames_meta = []
ts = 0.0
for i, img in enumerate(frames):
    fname = 'frame_%04d.png' % (i + 1)
    img.save(os.path.join(d, fname))
    frames_meta.append({'index': i, 'file': fname, 'qpcTicks': i * 16667, 'timestampMs': round(ts, 3)})
    if i in (2, 5, 8):
        ts += 33.0   # spike
    else:
        ts += 8.333
meta = {
    'schemaVersion': '1.0',
    'scenario': 'Hover',
    'backend': 'Synthetic',
    'targetFps': 120,
    'durationMs': 200,
    'captureRect': {'x': 0, 'y': 0, 'w': W, 'h': H},
    'taskbarRect': {'x': 0, 'y': DOCK_CY - 22, 'w': W, 'h': CELL},
    'buttonRect': None,
    'popupRegionRect': None,
    'createdUtc': '2026-01-01T00:00:00Z',
    'frames': frames_meta,
    'analysisHints': {
        'backgroundColor': list(BG),
        'backgroundTolerance': 24,
        'glassBorderMinLum': 140,
        'glassBorderMaxSat': 40,
        'iconSaturationThreshold': 40,
        'popupMinLum': 120,
        'popupMinArea': 2000,
        'dockBand': {'yMin': DOCK_CY - 30, 'yMax': DOCK_CY + 30},
        'maxPairDistance': 80,
    },
}
with open(os.path.join(d, 'metadata.json'), 'w') as f:
    json.dump(meta, f, indent=2)

# --- 12. composite-start-icon: 4-square Windows Start logo inside glass cell ---
frames = []
for i in range(N_FRAMES):
    img = new_frame()
    d = ImageDraw.Draw(img)
    draw_glass_cell(d, 60, DOCK_CY, icon_color=None)
    # 4 separate blue panes symmetrically centered inside the cell
    for ox in (-7, 2):
        for oy in (-7, 2):
            d.rectangle([60 + ox, DOCK_CY + oy, 60 + ox + 5, DOCK_CY + oy + 5], fill=(0, 140, 240))
    draw_glass_cell(d, 160, DOCK_CY)
    draw_glass_cell(d, 260, DOCK_CY)
    frames.append(img)
write_case('composite-start-icon', frames, scenario='Hover')

# --- 13. monochrome-glyph-circle: white monochrome icon glyph inside glass cell ---
frames = []
for i in range(N_FRAMES):
    img = new_frame()
    d = ImageDraw.Draw(img)
    draw_glass_cell(d, 60, DOCK_CY, icon_color=None)
    # high-contrast white monochrome glyph (saturation=0)
    d.ellipse([52, DOCK_CY - 8, 68, DOCK_CY + 8], fill=(245, 245, 245))
    draw_glass_cell(d, 160, DOCK_CY)
    frames.append(img)
write_case('monochrome-glyph-circle', frames, scenario='Hover')

print('fixtures generated in ' + OUT)
'@
    Set-Content -Path $generatorPath -Value $generatorCode -Encoding UTF8

    Write-Host '[setup] Generating synthetic fixtures...'
    & python $generatorPath $temp 2>&1 | ForEach-Object { Write-Host ("  {0}" -f $_) }
    if ($LASTEXITCODE -ne 0) { throw "Fixture generator failed with exit $LASTEXITCODE" }

    # -----------------------------------------------------------------------
    # Helper: run analyzer and parse JSON output
    # -----------------------------------------------------------------------
    function Invoke-Analyzer {
        param([string]$CaseDir, [string]$Scenario = 'Auto', [switch]$EnforceTiming, [string[]]$ExtraArgs = @())
        $args = @($AnalyzerScript, '--input', $CaseDir, '--scenario', $Scenario)
        if ($EnforceTiming) { $args += '--enforce-timing' }
        $args += $ExtraArgs
        $output = & python @args 2>&1 | Out-String
        $code = $LASTEXITCODE
        $json = $null
        try { $json = $output | ConvertFrom-Json } catch { }
        return @{ ExitCode = $code; Output = $output; Json = $json }
    }

    # -----------------------------------------------------------------------
    # Test 1: clean-open-app
    # -----------------------------------------------------------------------
    $r = Invoke-Analyzer -CaseDir (Join-Path $temp 'clean-open-app')
    if ($r.ExitCode -eq 0 -and $r.Json -and $r.Json.metrics.emptyCellFrames -eq 0 -and
        $r.Json.metrics.maxIconGlassDriftPx -le 1.0 -and $r.Json.metrics.flyingDetachedCells -eq 0 -and
        $r.Json.metrics.droppedFrameRatio -eq 0) {
        Write-CasePass 'clean-open-app' "drift=$($r.Json.metrics.maxIconGlassDriftPx) empty=$($r.Json.metrics.emptyCellFrames)"
    } else {
        Write-CaseFail 'clean-open-app' "exit=$($r.ExitCode) output=$($r.Output)"
    }

    # -----------------------------------------------------------------------
    # Test 2: clean-hover
    # -----------------------------------------------------------------------
    $r = Invoke-Analyzer -CaseDir (Join-Path $temp 'clean-hover')
    if ($r.ExitCode -eq 0 -and $r.Json -and $r.Json.metrics.emptyCellFrames -eq 0 -and
        $r.Json.metrics.maxIconGlassDriftPx -le 1.0 -and $r.Json.metrics.flyingDetachedCells -eq 0) {
        Write-CasePass 'clean-hover' "drift=$($r.Json.metrics.maxIconGlassDriftPx)"
    } else {
        Write-CaseFail 'clean-hover' "exit=$($r.ExitCode) output=$($r.Output)"
    }

    # -----------------------------------------------------------------------
    # Test 3: clean-close-app
    # -----------------------------------------------------------------------
    $r = Invoke-Analyzer -CaseDir (Join-Path $temp 'clean-close-app')
    if ($r.ExitCode -eq 0 -and $r.Json -and $r.Json.metrics.emptyCellFrames -eq 0 -and
        $r.Json.metrics.maxIconGlassDriftPx -le 1.0 -and $r.Json.metrics.flyingDetachedCells -eq 0) {
        Write-CasePass 'clean-close-app' "drift=$($r.Json.metrics.maxIconGlassDriftPx) strays=$($r.Json.metrics.flyingDetachedCells)"
    } else {
        Write-CaseFail 'clean-close-app' "exit=$($r.ExitCode) output=$($r.Output)"
    }

    # -----------------------------------------------------------------------
    # Test 4: invalid-open-app-static (pre-opened window -> INVALID_SCENARIO)
    # -----------------------------------------------------------------------
    $r = Invoke-Analyzer -CaseDir (Join-Path $temp 'invalid-open-app-static')
    if ($r.ExitCode -eq 3 -and $r.Json -and $r.Json.verdict -eq 'INVALID_SCENARIO' -and $r.Json.passed -eq $false -and
        $r.Json.metrics.slotDelta -eq 0 -and $r.Json.metrics.maxCellMotionPx -eq 0) {
        Write-CasePass 'invalid-open-app-static' "verdict=$($r.Json.verdict) exit=$($r.ExitCode)"
    } else {
        Write-CaseFail 'invalid-open-app-static' "exit=$($r.ExitCode) output=$($r.Output)"
    }

    # -----------------------------------------------------------------------
    # Test 4b: invalid-close-app-static (no removal/motion -> INVALID_SCENARIO)
    # -----------------------------------------------------------------------
    $r = Invoke-Analyzer -CaseDir (Join-Path $temp 'invalid-close-app-static')
    if ($r.ExitCode -eq 3 -and $r.Json -and $r.Json.verdict -eq 'INVALID_SCENARIO' -and $r.Json.passed -eq $false) {
        Write-CasePass 'invalid-close-app-static' "verdict=$($r.Json.verdict) exit=$($r.ExitCode)"
    } else {
        Write-CaseFail 'invalid-close-app-static' "exit=$($r.ExitCode) output=$($r.Output)"
    }

    # -----------------------------------------------------------------------
    # Test 4c: valid-open-app-slot-added (slotDelta >= 1 -> PASS)
    # -----------------------------------------------------------------------
    $r = Invoke-Analyzer -CaseDir (Join-Path $temp 'valid-open-app-slot-added')
    if ($r.ExitCode -eq 0 -and $r.Json -and $r.Json.verdict -eq 'PASS' -and $r.Json.metrics.slotDelta -ge 1) {
        Write-CasePass 'valid-open-app-slot-added' "verdict=$($r.Json.verdict) slotDelta=$($r.Json.metrics.slotDelta)"
    } else {
        Write-CaseFail 'valid-open-app-slot-added' "exit=$($r.ExitCode) output=$($r.Output)"
    }

    # -----------------------------------------------------------------------
    # Test 5: defect-empty-glass-circle
    # -----------------------------------------------------------------------
    $r = Invoke-Analyzer -CaseDir (Join-Path $temp 'defect-empty-glass-circle')
    if ($r.ExitCode -eq 1 -and $r.Json -and $r.Json.metrics.emptyCellFrames -ge 1) {
        Write-CasePass 'defect-empty-glass-circle' "emptyFrames=$($r.Json.metrics.emptyCellFrames)"
    } else {
        Write-CaseFail 'defect-empty-glass-circle' "exit=$($r.ExitCode) output=$($r.Output)"
    }

    # -----------------------------------------------------------------------
    # Test 6: defect-icon-glass-jump-22px
    # -----------------------------------------------------------------------
    $r = Invoke-Analyzer -CaseDir (Join-Path $temp 'defect-icon-glass-jump-22px')
    if ($r.ExitCode -eq 1 -and $r.Json -and $r.Json.metrics.maxIconGlassDriftPx -ge 18.0) {
        Write-CasePass 'defect-icon-glass-jump-22px' "drift=$($r.Json.metrics.maxIconGlassDriftPx)"
    } else {
        Write-CaseFail 'defect-icon-glass-jump-22px' "exit=$($r.ExitCode) drift=$($r.Json.metrics.maxIconGlassDriftPx) output=$($r.Output)"
    }

    # -----------------------------------------------------------------------
    # Test 7: defect-flying-cell-on-close
    # -----------------------------------------------------------------------
    $r = Invoke-Analyzer -CaseDir (Join-Path $temp 'defect-flying-cell-on-close')
    if ($r.ExitCode -eq 1 -and $r.Json -and $r.Json.metrics.flyingDetachedCells -ge 1) {
        Write-CasePass 'defect-flying-cell-on-close' "strays=$($r.Json.metrics.flyingDetachedCells)"
    } else {
        Write-CaseFail 'defect-flying-cell-on-close' "exit=$($r.ExitCode) output=$($r.Output)"
    }

    # -----------------------------------------------------------------------
    # Test 9: capture-dryrun-all
    # -----------------------------------------------------------------------
    $dryrunDir = Join-Path $temp 'dryrun-out'
    $mockLock = Join-Path $temp 'mock-locks' 'live-desktop.lock'
    $captureOut = & pwsh -NoProfile -File $CaptureScript -Scenario All -DryRun -OutDir $dryrunDir -LockPath $mockLock 2>&1 | Out-String
    $captureCode = $LASTEXITCODE
    $planPath = Join-Path $dryrunDir 'dryrun-plan.json'
    if ($captureCode -eq 0 -and (Test-Path $planPath) -and (-not (Test-Path $mockLock))) {
        Write-CasePass 'capture-dryrun-all' "plan=$planPath lockNotCreated=True"
    } else {
        Write-CaseFail 'capture-dryrun-all' "exit=$captureCode planExists=$(Test-Path $planPath) lockExists=$(Test-Path $mockLock) output=$captureOut"
    }

    # -----------------------------------------------------------------------
    # Test 10: capture-dryrun-lock-conflict
    #   Pre-create a mock lock file; dry-run must NOT overwrite it, must
    #   report its existence, and must still exit 0.
    # -----------------------------------------------------------------------
    $conflictDir = Join-Path $temp 'conflict-locks'
    New-Item -ItemType Directory -Force -Path $conflictDir | Out-Null
    $conflictLock = Join-Path $conflictDir 'live-desktop.lock'
    $mockLockContent = (@{ pid = 9999; script = 'other.ps1'; scenario = 'OpenApp'; startedUtc = '2026-01-01T00:00:00Z' } | ConvertTo-Json -Compress)
    [System.IO.File]::WriteAllText($conflictLock, $mockLockContent)
    $conflictOutDir = Join-Path $temp 'dryrun-conflict-out'
    $captureOut2 = & pwsh -NoProfile -File $CaptureScript -Scenario All -DryRun -OutDir $conflictOutDir -LockPath $conflictLock 2>&1 | Out-String
    $captureCode2 = $LASTEXITCODE
    $lockStillThere = Test-Path $conflictLock
    $lockContentAfter = if ($lockStillThere) { [System.IO.File]::ReadAllText($conflictLock) } else { '' }
    $lockUnchanged = ($lockContentAfter -eq $mockLockContent)
    $reportsLock = ($captureOut2 -match 'exists')
    if ($captureCode2 -eq 0 -and $lockStillThere -and $lockUnchanged -and $reportsLock) {
        Write-CasePass 'capture-dryrun-lock-conflict' "lockPreserved=True reported=True"
    } else {
        Write-CaseFail 'capture-dryrun-lock-conflict' "exit=$captureCode2 lockThere=$lockStillThere unchanged=$lockUnchanged reported=$reportsLock output=$captureOut2"
    }

    # -----------------------------------------------------------------------
    # Test 11: timing-p95-and-dropped
    # -----------------------------------------------------------------------
    # First without --enforce-timing: should pass (timing is informational)
    $r = Invoke-Analyzer -CaseDir (Join-Path $temp 'timing-p95-and-dropped')
    $infoOnlyPass = ($r.ExitCode -eq 0)
    $p95 = if ($r.Json) { $r.Json.metrics.frameIntervalP95Ms } else { -1 }
    $dropRatio = if ($r.Json) { $r.Json.metrics.droppedFrameRatio } else { -1 }

    # Then with --enforce-timing: should fail (33ms > 12ms p95 threshold)
    $r2 = Invoke-Analyzer -CaseDir (Join-Path $temp 'timing-p95-and-dropped') -EnforceTiming
    $enforcedFail = ($r2.ExitCode -eq 1)

    if ($infoOnlyPass -and $enforcedFail -and $p95 -gt 12.0 -and $dropRatio -gt 0.10) {
        Write-CasePass 'timing-p95-and-dropped' "p95=$p95 dropRatio=$dropRatio infoExit=0 enforceExit=1"
    } else {
        Write-CaseFail 'timing-p95-and-dropped' "infoPass=$infoOnlyPass enforcedFail=$enforcedFail p95=$p95 dropRatio=$dropRatio"
    }

    # -----------------------------------------------------------------------
    # Test 12: composite-start-icon (4-square Start glyph must not cause false drift)
    # -----------------------------------------------------------------------
    $r = Invoke-Analyzer -CaseDir (Join-Path $temp 'composite-start-icon')
    if ($r.ExitCode -eq 0 -and $r.Json -and $r.Json.metrics.maxIconGlassDriftPx -le 1.0 -and $r.Json.metrics.emptyCellFrames -eq 0) {
        Write-CasePass 'composite-start-icon' "drift=$($r.Json.metrics.maxIconGlassDriftPx) empty=$($r.Json.metrics.emptyCellFrames)"
    } else {
        Write-CaseFail 'composite-start-icon' "exit=$($r.ExitCode) output=$($r.Output)"
    }

    # -----------------------------------------------------------------------
    # Test 13: monochrome-glyph-circle (white glyph must not trigger emptyCellFrames)
    # -----------------------------------------------------------------------
    $r = Invoke-Analyzer -CaseDir (Join-Path $temp 'monochrome-glyph-circle')
    if ($r.ExitCode -eq 0 -and $r.Json -and $r.Json.metrics.emptyCellFrames -eq 0) {
        Write-CasePass 'monochrome-glyph-circle' "empty=$($r.Json.metrics.emptyCellFrames)"
    } else {
        Write-CaseFail 'monochrome-glyph-circle' "exit=$($r.ExitCode) output=$($r.Output)"
    }

    # -----------------------------------------------------------------------
    # Test 14: capture-rejects-compact-popup-scenario
    # -----------------------------------------------------------------------
    $rejectOut = & pwsh -NoProfile -File $CaptureScript -Scenario CompactDockPopupStart -DryRun 2>&1 | Out-String
    $rejectCode = $LASTEXITCODE
    if ($rejectCode -ne 0) {
        Write-CasePass 'capture-rejects-compact-popup-scenario' "exit=$rejectCode"
    } else {
        Write-CaseFail 'capture-rejects-compact-popup-scenario' "expected non-zero exit, got 0 out=$rejectOut"
    }

    # -----------------------------------------------------------------------
    # Test 15: capture-dryrun-physical-dpi (plan includes dpi + dup_frames under EnforceTiming)
    # -----------------------------------------------------------------------
    $dpiOutDir = Join-Path $temp 'dryrun-dpi'
    $dpiLock = Join-Path $temp 'dpi-locks' 'live-desktop.lock'
    $dpiOut = & pwsh -NoProfile -File $CaptureScript -Scenario OpenApp -DryRun -EnforceTiming -OutDir $dpiOutDir -LockPath $dpiLock 2>&1 | Out-String
    $dpiCode = $LASTEXITCODE
    $dpiPlanPath = Join-Path $dpiOutDir 'dryrun-plan.json'
    $dpiPlan = if (Test-Path $dpiPlanPath) { Get-Content -Raw -Path $dpiPlanPath | ConvertFrom-Json } else { $null }
    $hasDupTrue = ($dpiPlan -and ($dpiPlan.backend -ne 'FfmpegDdagrab' -or $dpiPlan.plannedCommand -match 'dup_frames=true'))
    if ($dpiCode -eq 0 -and $dpiPlan -and $dpiPlan.taskbarRect.Dpi -ge 96 -and $hasDupTrue -and (-not (Test-Path $dpiLock))) {
        Write-CasePass 'capture-dryrun-physical-dpi' "dpi=$($dpiPlan.taskbarRect.Dpi) rect=$($dpiPlan.captureRect.Width)x$($dpiPlan.captureRect.Height)"
    } else {
        Write-CaseFail 'capture-dryrun-physical-dpi' "exit=$dpiCode dpi=$($dpiPlan.taskbarRect.Dpi) cmd=$($dpiPlan.plannedCommand) out=$dpiOut"
    }

    # -----------------------------------------------------------------------
    # Summary
    # -----------------------------------------------------------------------
    Write-Host ''
    Write-Host ("Results: {0} passed, {1} failed" -f $passed, $failed)
    if ($failed -gt 0) { exit 1 }
    exit 0
}
finally {
    Remove-Item -Recurse -Force $temp -ErrorAction SilentlyContinue
}

param(
    [ValidateSet('x64', 'arm64')]
    [string]$Arch = 'x64',
    [string]$OutDir = '',
    [string]$ImagePath = '',
    [string]$ReferenceImage = '',
    [string]$TestContractsExe = '',
    [string]$TestRenderExe = '',
    [string]$TestRenderBin = '',
    [int]$ProfileY = 827,
    $ProfileX = '5,6,7,10,12,24',
    [switch]$SkipTests
)

# Offline optics measurement for v1.2 glass-optics (C1-C4).
# Runs isolated contract/render tests, parses GPU/contrast telemetry, and optionally extracts
# a rounded sRGB Y' profile from a screenshot without touching the live desktop.
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $root ("build\{0}-release" -f $Arch)
$contractsExe = Join-Path $buildDir 'tests\contracts_tests\roundly_contracts_tests.exe'
$renderExe = Join-Path $buildDir 'tests\render_tests\roundly_render_tests.exe'
$renderBin = Join-Path $buildDir 'bin\roundly_render.exe'
if ($TestContractsExe) { $contractsExe = $TestContractsExe }
if ($TestRenderExe) { $renderExe = $TestRenderExe }
if ($TestRenderBin) { $renderBin = $TestRenderBin }
if (-not $OutDir) {
    $OutDir = Join-Path ([System.IO.Path]::GetTempPath()) 'roundly-measure-optics'
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

function Invoke-Captured {
    param([string]$Exe, [string[]]$Arguments = @())
    $prev = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $text = (& $Exe @Arguments 2>&1 | ForEach-Object { $_.ToString() } | Out-String)
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prev
    }
    return [pscustomobject]@{ ExitCode = $code; Output = $text }
}

$result = [ordered]@{
    timestampUtc = [DateTime]::UtcNow.ToString('o')
    arch = $Arch
    contracts = $null
    render = $null
    metrics = [ordered]@{}
    imageProfile = $null
    ok = $true
}

if (-not $SkipTests) {
    if (-not (Test-Path $contractsExe)) { throw "Missing contracts test binary: $contractsExe" }
    if (-not (Test-Path $renderExe)) { throw "Missing render test binary: $renderExe" }

    $c = Invoke-Captured -Exe $contractsExe
    $result.contracts = [ordered]@{ exitCode = $c.ExitCode; summary = (($c.Output -split "`r?`n" | Where-Object { $_ -match 'roundly_contracts_tests:' }) | Select-Object -Last 1) }
    if ($c.ExitCode -ne 0) { $result.ok = $false }
    Write-Host ("contracts: exit={0} {1}" -f $c.ExitCode, $result.contracts.summary)

    $r = Invoke-Captured -Exe $renderExe
    $result.render = [ordered]@{ exitCode = $r.ExitCode }
    if ($r.ExitCode -ne 0) { $result.ok = $false }
    $lines = $r.Output -split "`r?`n"

    $m24 = ($lines | Where-Object { $_ -match 'Benchmark24Sdf2880x96:.*avgGpuMs=([0-9.]+),\s*p95=([0-9.]+)' } | Select-Object -First 1)
    if ($m24 -and $m24 -match 'avgGpuMs=([0-9.]+),\s*p95=([0-9.]+)') {
        $result.metrics['bench24AvgMs'] = [double]::Parse($Matches[1], [System.Globalization.CultureInfo]::InvariantCulture)
        $result.metrics['bench24P95Ms'] = [double]::Parse($Matches[2], [System.Globalization.CultureInfo]::InvariantCulture)
        if ($result.metrics['bench24AvgMs'] -ge 2.0 -or $result.metrics['bench24P95Ms'] -gt 1.2) { $result.ok = $false }
    }
    $m64 = ($lines | Where-Object { $_ -match 'Benchmark64Sdf3840x96:.*avgGpuMs=([0-9.]+),\s*p95=([0-9.]+)' } | Select-Object -First 1)
    if ($m64 -and $m64 -match 'avgGpuMs=([0-9.]+),\s*p95=([0-9.]+)') {
        $result.metrics['bench64AvgMs'] = [double]::Parse($Matches[1], [System.Globalization.CultureInfo]::InvariantCulture)
        $result.metrics['bench64P95Ms'] = [double]::Parse($Matches[2], [System.Globalization.CultureInfo]::InvariantCulture)
    }
    $mcf = ($lines | Where-Object { $_ -match 'BenchmarkCrossfade2880x96:.*avgGpuMs=([0-9.]+),\s*p95=([0-9.]+)' } | Select-Object -First 1)
    if ($mcf -and $mcf -match 'avgGpuMs=([0-9.]+),\s*p95=([0-9.]+)') {
        $result.metrics['crossfadeAvgMs'] = [double]::Parse($Matches[1], [System.Globalization.CultureInfo]::InvariantCulture)
        $result.metrics['crossfadeP95Ms'] = [double]::Parse($Matches[2], [System.Globalization.CultureInfo]::InvariantCulture)
    }
    $liquidLines = @($lines | Where-Object { $_ -match 'Liquid\((\d+)% neutral\) center=\((\d+),(\d+),(\d+),a=(\d+)\) luma=([0-9.]+) rimTop=([0-9.]+)' })
    $liquidMetrics = @()
    foreach ($ln in $liquidLines) {
        if ($ln -match 'Liquid\((\d+)% neutral\) center=\((\d+),(\d+),(\d+),a=(\d+)\) luma=([0-9.]+) rimTop=([0-9.]+)') {
            $liquidMetrics += [ordered]@{
                frost = [int]$Matches[1]
                r = [int]$Matches[2]; g = [int]$Matches[3]; b = [int]$Matches[4]; a = [int]$Matches[5]
                centerLuma = [double]::Parse($Matches[6], [System.Globalization.CultureInfo]::InvariantCulture)
                rimTopLuma = [double]::Parse($Matches[7], [System.Globalization.CultureInfo]::InvariantCulture)
            }
        }
    }
    $result.metrics['liquidNeutral'] = $liquidMetrics
    $bench3 = ($lines | Where-Object { $_ -match 'bench3=([0-9.]+)\s*ms' } | Select-Object -First 1)
    if ($bench3 -and $bench3 -match 'bench3=([0-9.]+)\s*ms') {
        $result.metrics['bench3Ms'] = [double]::Parse($Matches[1], [System.Globalization.CultureInfo]::InvariantCulture)
    }
    $requiredMetrics = @(
        'bench24AvgMs', 'bench24P95Ms',
        'bench64AvgMs', 'bench64P95Ms',
        'crossfadeAvgMs', 'crossfadeP95Ms',
        'bench3Ms'
    )
    $missingMetrics = @($requiredMetrics | Where-Object { -not $result.metrics.Contains($_) })
    if ($missingMetrics.Count -gt 0) {
        $result.ok = $false
        $result['missingMetrics'] = $missingMetrics
        throw "Missing required optics metrics: $($missingMetrics -join ', ')"
    }
    foreach ($requiredFrost in 0, 50, 100) {
        if (@($liquidMetrics | Where-Object { $_.frost -eq $requiredFrost }).Count -eq 0) {
            $result.ok = $false
            throw "Missing required optics metric: Liquid($requiredFrost% neutral)"
        }
    }
    Write-Host ("render: exit={0} bench24={1}/{2}ms bench64={3}/{4}ms crossfade={5}/{6}ms" -f `
        $r.ExitCode, $result.metrics['bench24AvgMs'], $result.metrics['bench24P95Ms'], `
        $result.metrics['bench64AvgMs'], $result.metrics['bench64P95Ms'], `
        $result.metrics['crossfadeAvgMs'], $result.metrics['crossfadeP95Ms'])
}

if (Test-Path $renderBin) {
    $st = Invoke-Captured -Exe $renderBin -Arguments @('--self-test')
    $result['selfTest'] = [ordered]@{ exitCode = $st.ExitCode; summary = (($st.Output -split "`r?`n" | Where-Object { $_ -match 'Self-test OK' }) | Select-Object -Last 1) }
    if ($st.ExitCode -ne 0) { $result.ok = $false }
    Write-Host ("self-test: exit={0} {1}" -f $st.ExitCode, $result['selfTest'].summary)
}

function Get-RoundedYProfile {
    param([string]$Path, [int]$RowY, $Xs)
    Add-Type -AssemblyName System.Drawing
    $bmp = [System.Drawing.Bitmap]::new($Path)
    try {
        if ($RowY -lt 0 -or $RowY -ge $bmp.Height) { throw "ProfileY $RowY outside image height $($bmp.Height)" }
        $xsFlat = @()
        foreach ($item in @($Xs)) {
            foreach ($part in ([string]$item -split '[,;\s]+')) {
                if ($part -ne '' -and $part -match '^\d+$') { $xsFlat += [int]$part }
            }
        }
        $samples = @()
        foreach ($x in $xsFlat) {
            if ($x -lt 0 -or $x -ge $bmp.Width) { continue }
            $c = $bmp.GetPixel($x, $RowY)
            $yPrime = [Math]::Round(0.2126 * $c.R + 0.7152 * $c.G + 0.0722 * $c.B, 2)
            $samples += [ordered]@{ x = $x; r = $c.R; g = $c.G; b = $c.B; yPrime = $yPrime }
        }
        return [ordered]@{ path = (Split-Path -Leaf $Path); width = $bmp.Width; height = $bmp.Height; rowY = $RowY; samples = $samples }
    } finally {
        $bmp.Dispose()
    }
}

if ($ImagePath) {
    if (-not (Test-Path $ImagePath)) { throw "ImagePath not found: $ImagePath" }
    $result.imageProfile = Get-RoundedYProfile -Path $ImagePath -RowY $ProfileY -Xs $ProfileX
    Write-Host ("image profile row={0}: {1}" -f $ProfileY, (($result.imageProfile.samples | ForEach-Object { "x{0}={1}" -f $_.x, $_.yPrime }) -join ' '))
    if ($ReferenceImage) {
        if (-not (Test-Path $ReferenceImage)) { throw "ReferenceImage not found: $ReferenceImage" }
        $refProfile = Get-RoundedYProfile -Path $ReferenceImage -RowY $ProfileY -Xs $ProfileX
        $diffs = @()
        for ($i = 0; $i -lt [Math]::Min($result.imageProfile.samples.Count, $refProfile.samples.Count); $i++) {
            $diffs += [Math]::Abs($result.imageProfile.samples[$i].yPrime - $refProfile.samples[$i].yPrime)
        }
        $result.imageProfile['reference'] = $refProfile
        $result.imageProfile['absDiffYPrime'] = $diffs
    }
}

$jsonPath = Join-Path $OutDir 'measure_optics.json'
($result | ConvertTo-Json -Depth 8) | Set-Content -Path $jsonPath -Encoding UTF8
Write-Host ("saved: {0}" -f $jsonPath)
if (-not $result.ok) { exit 1 }
exit 0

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

function ConvertTo-FinitePositiveDouble {
    param([string]$Text, [string]$MetricName, [string]$Kind)
    $value = 0.0
    if (-not [double]::TryParse($Text, [System.Globalization.NumberStyles]::Float, [System.Globalization.CultureInfo]::InvariantCulture, [ref]$value) -or
        [double]::IsNaN($value) -or [double]::IsInfinity($value) -or $value -le 0.0) {
        throw ("Invalid required optics metric: {0} ({1}={2})" -f $MetricName, $Kind, $Text)
    }
    return $value
}

function Get-GpuSceneMetric {
    param([string[]]$Lines, [string]$SceneName, [string]$MetricKey, [int]$MinSamples)
    $escaped = [regex]::Escape($SceneName)
    $line = ($Lines | Where-Object { $_ -match ("(^|\s)" + $escaped + ":.*avgGpuMs=") } | Select-Object -First 1)
    if (-not $line) {
        throw "Missing required optics metric: $MetricKey ($SceneName)"
    }
    $pattern = $escaped + ':.*samples=(\d+),\s*frames=(\d+),\s*avgGpuMs=([-0-9.eE+]+),\s*p95=([-0-9.eE+]+),\s*median=([-0-9.eE+]+),\s*min=([-0-9.eE+]+),\s*max=([-0-9.eE+]+)'
    if ($line -notmatch $pattern) {
        throw "Missing required optics metric: $MetricKey ($SceneName format mismatch)"
    }
    $samplesCount = [int]$Matches[1]
    $frames = [int]$Matches[2]
    if ($samplesCount -lt $MinSamples) {
        throw ("Invalid required optics metric: {0} (samples={1} < {2})" -f $MetricKey, $samplesCount, $MinSamples)
    }
    $avg = ConvertTo-FinitePositiveDouble -Text $Matches[3] -MetricName $MetricKey -Kind 'avgGpuMs'
    $p95 = ConvertTo-FinitePositiveDouble -Text $Matches[4] -MetricName $MetricKey -Kind 'p95'
    $median = ConvertTo-FinitePositiveDouble -Text $Matches[5] -MetricName $MetricKey -Kind 'median'
    $min = ConvertTo-FinitePositiveDouble -Text $Matches[6] -MetricName $MetricKey -Kind 'min'
    $max = ConvertTo-FinitePositiveDouble -Text $Matches[7] -MetricName $MetricKey -Kind 'max'
    if ($p95 -lt $median -or $max -lt $p95 -or $min -gt $median) {
        throw "Invalid required optics metric: $MetricKey (inconsistent order statistics)"
    }
    $rawLine = ($Lines | Where-Object { $_ -match ("^\[SAMPLES\] " + $escaped + ":\s*(.+)$") } | Select-Object -First 1)
    if (-not $rawLine -or $rawLine -notmatch ("^\[SAMPLES\] " + $escaped + ":\s*(.+)$")) {
        throw "Missing required optics sample: $MetricKey ($SceneName)"
    }
    $rawTokens = @($Matches[1] -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne '' })
    if ($rawTokens.Count -ne $samplesCount) {
        throw ("Invalid required optics sample: {0} (raw={1} != samples={2})" -f $MetricKey, $rawTokens.Count, $samplesCount)
    }
    $samples = @()
    foreach ($tok in $rawTokens) {
        $samples += ConvertTo-FinitePositiveDouble -Text $tok -MetricName $MetricKey -Kind 'sample'
    }
    return [ordered]@{
        name = $SceneName
        samples = $samplesCount
        frames = $frames
        avgGpuMs = $avg
        p95Ms = $p95
        medianMs = $median
        minMs = $min
        maxMs = $max
        samplesMs = $samples
    }
}

function Get-StripBudgetMetric {
    param([string[]]$Lines, [string]$LineName, [string]$MetricKey, [bool]$ExpectDownscaled)
    $line = ($Lines | Where-Object { $_ -match ("(^|\s)" + [regex]::Escape($LineName) + ":.*sharpBytes=") } | Select-Object -First 1)
    if (-not $line) {
        throw "Missing required optics metric: $MetricKey ($LineName)"
    }
    $pattern = [regex]::Escape($LineName) + ':\s*sharpBytes=(\d+),\s*blurredBytes=(\d+),\s*micaBytes=(\d+),\s*totalBytes=(\d+),\s*budgetBytes=(\d+),\s*requestedBytes=(\d+),\s*tex=(\d+)x(\d+),\s*margin=(\d+),\s*downscaled=(\d+)'
    if ($line -notmatch $pattern) {
        throw "Missing required optics metric: $MetricKey ($LineName format mismatch)"
    }
    $sharp = [uint64]$Matches[1]
    $blur = [uint64]$Matches[2]
    $mica = [uint64]$Matches[3]
    $total = [uint64]$Matches[4]
    $budget = [uint64]$Matches[5]
    $requested = [uint64]$Matches[6]
    $texW = [uint32]$Matches[7]
    $texH = [uint32]$Matches[8]
    $margin = [int]$Matches[9]
    $downscaled = [int]$Matches[10]
    if ($budget -ne 4194304 -or $sharp -eq 0 -or $sharp -gt $budget -or $blur -eq 0 -or $mica -eq 0) {
        throw "Invalid required optics metric: $MetricKey (byte budget values)"
    }
    if ($total -ne ($sharp + $blur + $mica) -or $requested -le $budget) {
        throw "Invalid required optics metric: $MetricKey (total/requested accounting)"
    }
    if ((($texW * $texH) * 4) -ne $sharp) {
        throw "Invalid required optics metric: $MetricKey (texture dimensions do not match sharpBytes)"
    }
    if ($ExpectDownscaled -and $downscaled -ne 1) {
        throw "Invalid required optics metric: $MetricKey (expected downscaled=1)"
    }
    if (-not $ExpectDownscaled -and $downscaled -ne 0) {
        throw "Invalid required optics metric: $MetricKey (expected downscaled=0)"
    }
    if ($margin -lt 32 -or $margin -gt 48) {
        throw "Invalid required optics metric: $MetricKey (margin=$margin outside 32..48)"
    }
    return [ordered]@{
        sharpBytes = $sharp
        blurredBytes = $blur
        micaBytes = $mica
        totalBytes = $total
        budgetBytes = $budget
        requestedBytes = $requested
        texWidth = $texW
        texHeight = $texH
        margin = $margin
        downscaled = $downscaled
    }
}

$result = [ordered]@{
    timestampUtc = [DateTime]::UtcNow.ToString('o')
    arch = $Arch
    contracts = $null
    render = $null
    metrics = [ordered]@{}
    scenes = [ordered]@{}
    stripBudget = [ordered]@{}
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

    $requiredScenes = @(
        @{ Name = 'Benchmark24Sdf2880x96'; Key = 'bench24'; MinSamples = 60 },
        @{ Name = 'Benchmark64Sdf3840x96'; Key = 'bench64'; MinSamples = 30 },
        @{ Name = 'BenchmarkCrossfade2880x96'; Key = 'crossfade'; MinSamples = 30 },
        @{ Name = 'OpticsFrost0_2880x96'; Key = 'opticsFrost0'; MinSamples = 60 },
        @{ Name = 'OpticsFrost35_2880x96'; Key = 'opticsFrost35'; MinSamples = 60 },
        @{ Name = 'OpticsFrost100_2880x96'; Key = 'opticsFrost100'; MinSamples = 60 },
        @{ Name = 'OpticsHoverPress_2880x96'; Key = 'opticsHoverPress'; MinSamples = 60 },
        @{ Name = 'OpticsMorph_2880x96'; Key = 'opticsMorph'; MinSamples = 60 },
        @{ Name = 'OpticsTwoPyramids_2880x96'; Key = 'opticsTwoPyramids'; MinSamples = 60 },
        @{ Name = 'OpticsNoBlur_2880x96'; Key = 'opticsNoBlur'; MinSamples = 60 },
        @{ Name = 'OpticsMoving64_3840x96'; Key = 'opticsMoving64'; MinSamples = 60 }
    )
    foreach ($scene in $requiredScenes) {
        $sceneMetric = Get-GpuSceneMetric -Lines $lines -SceneName $scene.Name -MetricKey $scene.Key -MinSamples $scene.MinSamples
        $result.scenes[$scene.Key] = $sceneMetric
        $result.metrics[($scene.Key + 'AvgMs')] = $sceneMetric.avgGpuMs
        $result.metrics[($scene.Key + 'P95Ms')] = $sceneMetric.p95Ms
        $result.metrics[($scene.Key + 'MedianMs')] = $sceneMetric.medianMs
    }
    if ($result.metrics['bench24AvgMs'] -ge 2.0 -or $result.metrics['bench24P95Ms'] -gt 1.2) { $result.ok = $false }

    $strip8k = Get-StripBudgetMetric -Lines $lines -LineName 'StripBudget8K' -MetricKey 'strip8k' -ExpectDownscaled $false
    $stripDown = Get-StripBudgetMetric -Lines $lines -LineName 'StripBudgetDownscale' -MetricKey 'stripDownscale' -ExpectDownscaled $true
    $result.stripBudget['strip8k'] = $strip8k
    $result.stripBudget['stripDownscale'] = $stripDown
    $result.metrics['strip8kSharpBytes'] = $strip8k.sharpBytes
    $result.metrics['strip8kBlurredBytes'] = $strip8k.blurredBytes
    $result.metrics['strip8kMicaBytes'] = $strip8k.micaBytes
    $result.metrics['strip8kTotalBytes'] = $strip8k.totalBytes
    $result.metrics['stripDownscaleSharpBytes'] = $stripDown.sharpBytes
    $result.metrics['stripDownscaleTotalBytes'] = $stripDown.totalBytes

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
    $bench3 = ($lines | Where-Object { $_ -match 'bench3=([-0-9.eE+]+)\s*ms' } | Select-Object -First 1)
    if (-not $bench3 -or $bench3 -notmatch 'bench3=([-0-9.eE+]+)\s*ms') {
        throw "Missing required optics metric: bench3Ms"
    }
    $result.metrics['bench3Ms'] = ConvertTo-FinitePositiveDouble -Text $Matches[1] -MetricName 'bench3Ms' -Kind 'bench3'

    foreach ($requiredFrost in 0, 50, 100) {
        if (@($liquidMetrics | Where-Object { $_.frost -eq $requiredFrost }).Count -eq 0) {
            $result.ok = $false
            throw "Missing required optics metric: Liquid($requiredFrost% neutral)"
        }
    }
    Write-Host ("render: exit={0} bench24={1}/{2}ms bench64={3}/{4}ms crossfade={5}/{6}ms scenes={7} strip8k={8}B" -f `
        $r.ExitCode, $result.metrics['bench24AvgMs'], $result.metrics['bench24P95Ms'], `
        $result.metrics['bench64AvgMs'], $result.metrics['bench64P95Ms'], `
        $result.metrics['crossfadeAvgMs'], $result.metrics['crossfadeP95Ms'], `
        $result.scenes.Count, $result.metrics['strip8kSharpBytes'])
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

param([string]$MeasureScript = '')
$ErrorActionPreference = 'Stop'
if (-not $MeasureScript) {
    $MeasureScript = Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'scripts\measure_optics.ps1'
}
$temp = Join-Path ([System.IO.Path]::GetTempPath()) ('roundly-optics-metrics-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $temp | Out-Null
try {
    $contracts = Join-Path $temp 'contracts.cmd'
    $render = Join-Path $temp 'render.cmd'
    $selfTest = Join-Path $temp 'self.cmd'
    Set-Content -Path $contracts -Value '@echo off& echo roundly_contracts_tests: PASS' -Encoding ASCII
    Set-Content -Path $selfTest -Value '@echo off& echo Self-test OK' -Encoding ASCII

    function New-SceneLines {
        param([string]$Name, [int]$Samples, [double]$Avg, [double]$P95, [double]$Median, [double]$Min, [double]$Max)
        $raw = @()
        for ($i = 0; $i -lt $Samples; $i++) {
            $v = $Avg + (($i - ($Samples / 2.0)) * 0.001)
            if ($v -le 0.001) { $v = 0.001 }
            $raw += $v.ToString('F4', [System.Globalization.CultureInfo]::InvariantCulture)
        }
        return @(
            ('[INFO] {0}: adapter="fixture", samples={1}, frames=132, avgGpuMs={2}, p95={3}, median={4}, min={5}, max={6}' -f `
                $Name, $Samples, $Avg.ToString('F4', [System.Globalization.CultureInfo]::InvariantCulture), `
                $P95.ToString('F4', [System.Globalization.CultureInfo]::InvariantCulture), `
                $Median.ToString('F4', [System.Globalization.CultureInfo]::InvariantCulture), `
                $Min.ToString('F4', [System.Globalization.CultureInfo]::InvariantCulture), `
                $Max.ToString('F4', [System.Globalization.CultureInfo]::InvariantCulture)),
            ('[SAMPLES] {0}: {1}' -f $Name, ($raw -join ','))
        )
    }

    $valid = @()
    $valid += New-SceneLines 'Benchmark24Sdf2880x96' 60 0.500 0.700 0.480 0.300 0.900
    $valid += New-SceneLines 'Benchmark64Sdf3840x96' 60 0.900 1.100 0.850 0.500 1.300
    $valid += New-SceneLines 'BenchmarkCrossfade2880x96' 60 0.300 0.400 0.280 0.200 0.500
    $valid += New-SceneLines 'OpticsFrost0_2880x96' 60 0.420 0.620 0.400 0.250 0.700
    $valid += New-SceneLines 'OpticsFrost35_2880x96' 60 0.480 0.690 0.460 0.300 0.750
    $valid += New-SceneLines 'OpticsFrost100_2880x96' 60 0.520 0.720 0.500 0.310 0.800
    $valid += New-SceneLines 'OpticsHoverPress_2880x96' 60 0.550 0.760 0.530 0.320 0.820
    $valid += New-SceneLines 'OpticsMorph_2880x96' 60 0.510 0.710 0.490 0.310 0.780
    $valid += New-SceneLines 'OpticsTwoPyramids_2880x96' 60 0.650 0.860 0.630 0.400 0.950
    $valid += New-SceneLines 'OpticsNoBlur_2880x96' 60 0.580 0.790 0.560 0.350 0.900
    $valid += New-SceneLines 'OpticsMoving64_3840x96' 60 1.050 1.300 1.000 0.600 1.600
    $valid += @(
        'adapter="fixture", bench3=0.200 ms',
        'Liquid(0% neutral) center=(1,2,3,a=255) luma=2.0 rimTop=3.0',
        'Liquid(50% neutral) center=(1,2,3,a=255) luma=2.0 rimTop=3.0',
        'Liquid(100% neutral) center=(1,2,3,a=255) luma=2.0 rimTop=3.0',
        '[INFO] StripBudget8K: sharpBytes=4177920, blurredBytes=1386240, micaBytes=36864, totalBytes=5601024, budgetBytes=4194304, requestedBytes=4423680, tex=7680x136, margin=40, downscaled=0',
        '[INFO] StripBudgetDownscale: sharpBytes=4193680, blurredBytes=1388452, micaBytes=36864, totalBytes=5618996, budgetBytes=4194304, requestedBytes=7127040, tex=5890x178, margin=32, downscaled=1'
    )

    function Invoke-Case {
        param(
            [string]$Name,
            [string[]]$Lines,
            [int]$ExpectedExit,
            [string]$ExpectedPattern = 'Missing required optics metric',
            [switch]$VerifyJson
        )
        $batchLines = @($Lines | ForEach-Object { 'echo ' + $_.Replace('%', '%%') })
        Set-Content -Path $render -Value (("@echo off`n" + ($batchLines -join "`n"))) -Encoding ASCII
        $out = Join-Path $temp $Name
        $output = (& pwsh -NoProfile -File $MeasureScript -Arch x64 -OutDir $out -TestContractsExe $contracts -TestRenderExe $render -TestRenderBin $selfTest 2>&1 | Out-String)
        $code = $LASTEXITCODE
        if ($code -ne $ExpectedExit) {
            throw "$Name expected exit $ExpectedExit, got $code. Output: $output"
        }
        if ($ExpectedPattern -and $output -notmatch $ExpectedPattern) {
            throw "$Name did not report expected '$ExpectedPattern'. Output: $output"
        }
        if ($VerifyJson) {
            $jsonPath = Join-Path $out 'measure_optics.json'
            if (-not (Test-Path $jsonPath)) { throw "$Name did not write measure_optics.json" }
            $parsed = Get-Content -Raw -Path $jsonPath | ConvertFrom-Json
            if ($parsed.scenes.opticsFrost35.samplesMs.Count -ne 60) { throw "$Name raw samples missing in JSON" }
            if ($parsed.stripBudget.strip8k.sharpBytes -ne 4177920) { throw "$Name strip budget missing in JSON" }
            if ($parsed.metrics.bench24MedianMs -ne 0.48) { throw "$Name median metric missing in JSON" }
        }
        Write-Host "[PASS] $Name exit=$code"
    }

    Invoke-Case -Name 'complete' -Lines $valid -ExpectedExit 0 -ExpectedPattern '' -VerifyJson
    Invoke-Case -Name 'missing-bench24' -Lines ($valid | Where-Object { $_ -notmatch 'Benchmark24Sdf2880x96' }) -ExpectedExit 1
    Invoke-Case -Name 'changed-format' -Lines (($valid | Where-Object { $_ -notmatch 'Benchmark24Sdf2880x96' }) + 'Benchmark24Sdf2880x96 avgGpuMs 0.5 p95 0.7') -ExpectedExit 1
    Invoke-Case -Name 'missing-liquid' -Lines ($valid | Where-Object { $_ -notmatch 'Liquid\(100%' }) -ExpectedExit 1
    Invoke-Case -Name 'missing-optics-frost35' -Lines ($valid | Where-Object { $_ -notmatch 'OpticsFrost35_2880x96' }) -ExpectedExit 1
    Invoke-Case -Name 'missing-strip-budget' -Lines ($valid | Where-Object { $_ -notmatch 'StripBudget8K' }) -ExpectedExit 1
    Invoke-Case -Name 'missing-samples' -Lines ($valid | Where-Object { $_ -notmatch '^\[SAMPLES\] OpticsNoBlur_2880x96' }) -ExpectedExit 1 -ExpectedPattern 'Missing required optics sample'
    Invoke-Case -Name 'zero-gpu-metric' -Lines ($valid | ForEach-Object { $_ -replace 'avgGpuMs=0\.4200', 'avgGpuMs=0.0000' }) -ExpectedExit 1 -ExpectedPattern 'Invalid required optics metric'
    Invoke-Case -Name 'bad-strip-budget' -Lines ($valid | ForEach-Object { $_ -replace 'sharpBytes=4177920', 'sharpBytes=4423680' }) -ExpectedExit 1 -ExpectedPattern 'Invalid required optics metric'
}
finally {
    Remove-Item -Recurse -Force $temp -ErrorAction SilentlyContinue
}

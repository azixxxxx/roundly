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

    $valid = @(
        'Benchmark24Sdf2880x96: avgGpuMs=0.500, p95=0.700',
        'Benchmark64Sdf3840x96: avgGpuMs=0.900, p95=1.100',
        'BenchmarkCrossfade2880x96: avgGpuMs=0.300, p95=0.400',
        'adapter="fixture", bench3=0.200 ms',
        'Liquid(0% neutral) center=(1,2,3,a=255) luma=2.0 rimTop=3.0',
        'Liquid(50% neutral) center=(1,2,3,a=255) luma=2.0 rimTop=3.0',
        'Liquid(100% neutral) center=(1,2,3,a=255) luma=2.0 rimTop=3.0'
    )

    function Invoke-Case {
        param([string]$Name, [string[]]$Lines, [int]$ExpectedExit)
        $batchLines = @($Lines | ForEach-Object { 'echo ' + $_.Replace('%', '%%') })
        Set-Content -Path $render -Value (("@echo off`n" + ($batchLines -join "`n"))) -Encoding ASCII
        $out = Join-Path $temp $Name
        $output = (& pwsh -NoProfile -File $MeasureScript -Arch x64 -OutDir $out -TestContractsExe $contracts -TestRenderExe $render -TestRenderBin $selfTest 2>&1 | Out-String)
        $code = $LASTEXITCODE
        if ($code -ne $ExpectedExit) {
            throw "$Name expected exit $ExpectedExit, got $code. Output: $output"
        }
        if ($ExpectedExit -ne 0 -and $output -notmatch 'Missing required optics metric') {
            throw "$Name did not report the missing metric. Output: $output"
        }
        Write-Host "[PASS] $Name exit=$code"
    }

    Invoke-Case -Name 'complete' -Lines $valid -ExpectedExit 0
    Invoke-Case -Name 'missing-bench24' -Lines ($valid | Where-Object { $_ -notmatch '^Benchmark24' }) -ExpectedExit 1
    Invoke-Case -Name 'changed-format' -Lines (($valid | Where-Object { $_ -notmatch '^Benchmark24' }) + 'Benchmark24Sdf2880x96 avgGpuMs 0.5 p95 0.7') -ExpectedExit 1
    Invoke-Case -Name 'missing-liquid' -Lines ($valid | Where-Object { $_ -notmatch 'Liquid\(100%' }) -ExpectedExit 1
}
finally {
    Remove-Item -Recurse -Force $temp -ErrorAction SilentlyContinue
}

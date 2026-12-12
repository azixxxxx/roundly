param(
    [int]$IdleSeconds = 5,
    [switch]$SkipBuild,
    [switch]$LivePresentMon
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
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
$buildDir = Join-Path $root 'build\x64-release'
$binDir = Join-Path $buildDir 'bin'
$settingsExe = Join-Path $root 'src\settings\bin\x64\Release\net10.0-windows10.0.26100.0\Roundly.Settings.exe'
$settingsTestsExe = Join-Path $root 'tests\settings_tests\bin\x64\Release\net10.0-windows10.0.26100.0\Roundly.Settings.Tests.exe'
$renderTestsExe = Join-Path $buildDir 'tests\render_tests\roundly_render_tests.exe'
$tapTestsExe = Join-Path $buildDir 'tests\tap_tests\roundly_tap_tests.exe'
$daemonTestsExe = Join-Path $buildDir 'tests\daemon_tests\roundly_daemon_tests.exe'
$renderExe = Join-Path $binDir 'roundly_render.exe'
$daemonExe = Join-Path $binDir 'roundlyd.exe'

$gates = New-Object System.Collections.Generic.List[object]

function Add-GateResult {
    param(
        [string]$Gate,
        [bool]$Passed,
        [string]$Detail
    )
    $script:gates.Add([pscustomobject]@{
        Gate   = $Gate
        Status = $(if ($Passed) { 'PASS' } else { 'FAIL' })
        Detail = $Detail
    })
}

if (-not $SkipBuild) {
    $buildScript = Join-Path $PSScriptRoot 'build_all.ps1'
    Write-Host "=== [perf_gate] Running Release build ==="
    & $buildScript
    if ($LASTEXITCODE -ne 0) {
        throw "build_all.ps1 failed with exit code $LASTEXITCODE"
    }
}

foreach ($required in @($renderTestsExe, $tapTestsExe, $daemonTestsExe, $settingsTestsExe, $renderExe, $daemonExe, $settingsExe)) {
    if (-not (Test-Path $required)) {
        throw "Required binary missing for perf_gate: $required"
    }
}

function Invoke-NativeCaptured {
    param(
        [string]$ExePath,
        [string[]]$Arguments = @()
    )
    $prevPref = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        # Pipe directly into Out-String so WinExe subprocesses (Roundly.Settings.exe) wait & flush redirected stdout cleanly
        $text = (& $ExePath @Arguments 2>&1 | ForEach-Object { $_.ToString() } | Out-String)
        $exitCode = $LASTEXITCODE
        return [pscustomobject]@{
            ExitCode = $exitCode
            Output   = $text
        }
    } finally {
        $ErrorActionPreference = $prevPref
    }
}

# 1. GPU 24-SDF Benchmark & Render Tests
Write-Host "=== [perf_gate] Running roundly_render_tests.exe ==="
$renderRes = Invoke-NativeCaptured -ExePath $renderTestsExe
$renderOut = $renderRes.Output
$renderExit = $renderRes.ExitCode
Write-Host $renderOut.TrimEnd()

$avgGpuMs = $null
$p95GpuMs = $null
if ($renderOut -match 'Benchmark24Sdf2880x96:.*avgGpuMs=([0-9]+(?:\.[0-9]+)?),\s*p95=([0-9]+(?:\.[0-9]+)?)') {
    $avgGpuMs = [double]::Parse($Matches[1], [System.Globalization.CultureInfo]::InvariantCulture)
    $p95GpuMs = [double]::Parse($Matches[2], [System.Globalization.CultureInfo]::InvariantCulture)
}
$renderGateOk = ($renderExit -eq 0) -and ($null -ne $avgGpuMs) -and ($avgGpuMs -lt 2.0) -and ($p95GpuMs -lt 2.5)
Add-GateResult -Gate 'RenderTests + 24-SDF 2880x96 GPU' -Passed $renderGateOk -Detail ($(if ($null -ne $avgGpuMs) { "exit=$renderExit avg=${avgGpuMs}ms (<2.0) p95=${p95GpuMs}ms (<2.5)" } else { "exit=$renderExit benchmark parse failed" }))

# 2. TAP Tests (incl. M4 Persistent Composition Tree)
Write-Host "=== [perf_gate] Running roundly_tap_tests.exe ==="
$tapRes = Invoke-NativeCaptured -ExePath $tapTestsExe
$tapOut = $tapRes.Output
$tapExit = $tapRes.ExitCode
Write-Host $tapOut.TrimEnd()
$tapSummary = (($tapOut -split "`r?`n" | Where-Object { $_ -match 'roundly_tap_tests:' }) | Select-Object -Last 1)
Add-GateResult -Gate 'TAP Tests + Persistent Tree (D4)' -Passed ($tapExit -eq 0) -Detail ($(if ($tapSummary) { $tapSummary.Trim() } else { "exit=$tapExit" }))

# 3. Daemon Tests
Write-Host "=== [perf_gate] Running roundly_daemon_tests.exe ==="
$daemonTestRes = Invoke-NativeCaptured -ExePath $daemonTestsExe
$daemonTestOut = $daemonTestRes.Output
$daemonTestExit = $daemonTestRes.ExitCode
Write-Host $daemonTestOut.TrimEnd()
$daemonSummary = (($daemonTestOut -split "`r?`n" | Where-Object { $_ -match 'Roundly Daemon Tests:' }) | Select-Object -Last 1)
Add-GateResult -Gate 'Daemon Tests' -Passed ($daemonTestExit -eq 0) -Detail ($(if ($daemonSummary) { $daemonSummary.Trim() } else { "exit=$daemonTestExit" }))

# 4. Settings Product Tests (Localization, Diagnostics ZIP, T3 Hiding, Hygiene)
Write-Host "=== [perf_gate] Running Roundly.Settings.Tests.exe ==="
$settingsTestRes = Invoke-NativeCaptured -ExePath $settingsTestsExe
$settingsTestOut = $settingsTestRes.Output
$settingsTestExit = $settingsTestRes.ExitCode
Write-Host $settingsTestOut.TrimEnd()
$settingsSummary = (($settingsTestOut -split "`r?`n" | Where-Object { $_ -match 'Roundly Settings Tests:' }) | Select-Object -Last 1)
Add-GateResult -Gate 'Settings Product Tests (M5)' -Passed ($settingsTestExit -eq 0) -Detail ($(if ($settingsSummary) { $settingsSummary.Trim() } else { "exit=$settingsTestExit" }))

# 4. ABI Struct Verification (15/15) & Daemon Self-Check
Write-Host "=== [perf_gate] Running ABI & Daemon Self-Check ==="
$abiRes = Invoke-NativeCaptured -ExePath $settingsExe -Arguments @('--verify-structs')
$abiOut = $abiRes.Output
$abiExit = $abiRes.ExitCode
$abiCount = ([regex]::Matches($abiOut, '(?m)^\s*\[OK\]')).Count
$abiContractOk = ($abiOut -match 'RESULT:\s*ALL STRUCT SIZES MATCH')
Add-GateResult -Gate 'C++/C# Packed ABI Structs' -Passed ($abiExit -eq 0 -and $abiCount -eq 15 -and $abiContractOk) -Detail "matched=$abiCount/15 exit=$abiExit"

$daemonScRes = Invoke-NativeCaptured -ExePath $daemonExe -Arguments @('--self-check')
$daemonScExit = $daemonScRes.ExitCode
Add-GateResult -Gate 'Daemon --self-check' -Passed ($daemonScExit -eq 0) -Detail "exit=$daemonScExit"

# 5. Render Worker Self-Test (strip VRAM <= 4 MB + startup 3-frame bench < 2.0 ms)
Write-Host "=== [perf_gate] Running roundly_render.exe --self-test ==="
$selfTestRes = Invoke-NativeCaptured -ExePath $renderExe -Arguments @('--self-test')
$selfTestOut = $selfTestRes.Output
$selfTestExit = $selfTestRes.ExitCode
Write-Host $selfTestOut.TrimEnd()

$stripVram = $null
$bench3 = $null
$tierVal = $null
if ($selfTestOut -match 'stripVram=([0-9]+(?:\.[0-9]+)?)\s*MB') {
    $stripVram = [double]::Parse($Matches[1], [System.Globalization.CultureInfo]::InvariantCulture)
}
if ($selfTestOut -match 'bench3=([0-9]+(?:\.[0-9]+)?)\s*ms,\s*tier=([0-9]+)') {
    $bench3 = [double]::Parse($Matches[1], [System.Globalization.CultureInfo]::InvariantCulture)
    $tierVal = [int]::Parse($Matches[2], [System.Globalization.CultureInfo]::InvariantCulture)
}
$selfTestOk = ($selfTestExit -eq 0) -and ($null -ne $stripVram) -and ($stripVram -le 4.0) -and ($null -ne $bench3) -and ($bench3 -lt 2.0)
Add-GateResult -Gate 'Render --self-test (VRAM & Bench3)' -Passed $selfTestOk -Detail "stripVram=${stripVram}MB (<=4.0) bench3=${bench3}ms (<2.0) tier=$tierVal exit=$selfTestExit"

# 6. Isolated Idle CPU & Working Set Gate (strictly isolated pipe, never touches explorer.exe or TranslucentTB)
Write-Host "=== [perf_gate] Waiting for isolated roundly_render.exe Ping ready, then measuring idle CPU over ${IdleSeconds}s ==="
$isolatedPipeShort = "RoundlyPerfGate_$PID"
$isolatedPipe = "\\.\pipe\$isolatedPipeShort"
$proc = Start-Process -FilePath $renderExe -ArgumentList @('--pipe', $isolatedPipe) -PassThru -WindowStyle Hidden
$idleGateOk = $false
$idleDetail = 'not measured'
try {
    # Wait until RenderWorker::Initialize() + RunStartupMiniBenchmark() finish and RunPipeServer() answers Ping
    $ready = $false
    $pingDeadline = [DateTime]::UtcNow.AddSeconds(30)
    while ([DateTime]::UtcNow -lt $pingDeadline -and -not $proc.HasExited) {
        try {
            $pipeClient = New-Object System.IO.Pipes.NamedPipeClientStream('.', $isolatedPipeShort, [System.IO.Pipes.PipeDirection]::InOut)
            try {
                $pipeClient.Connect(250)
                # RoundlyIpcHeader: magic=0x524E4459, version=1, type=1(Ping), payloadSize=0 (LE uint32 x 4)
                $pingBytes = [byte[]](
                    0x59, 0x44, 0x4E, 0x52,
                    0x01, 0x00, 0x00, 0x00,
                    0x01, 0x00, 0x00, 0x00,
                    0x00, 0x00, 0x00, 0x00
                )
                $pipeClient.Write($pingBytes, 0, $pingBytes.Length)
                $pipeClient.Flush()
                $ack = New-Object byte[] 16
                $read = $pipeClient.Read($ack, 0, 16)
                if ($read -eq 16 -and $ack[8] -eq 100) {
                    $ready = $true
                    break
                }
            } finally {
                $pipeClient.Dispose()
            }
        } catch {
            Start-Sleep -Milliseconds 100
        }
    }
    if (-not $ready) {
        throw "Isolated roundly_render.exe did not answer Ping within 30s (hasExited=$($proc.HasExited))."
    }

    # Allow async D3D11 driver startup threads to settle before measuring steady-state idle CPU
    Start-Sleep -Seconds 2
    $p0 = Get-Process -Id $proc.Id -ErrorAction Stop
    $cpu0 = $p0.TotalProcessorTime.TotalSeconds
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    Start-Sleep -Seconds $IdleSeconds
    $sw.Stop()
    $p1 = Get-Process -Id $proc.Id -ErrorAction Stop
    $cpu1 = $p1.TotalProcessorTime.TotalSeconds

    $wallSec = [Math]::Max(0.1, $sw.Elapsed.TotalSeconds)
    $deltaCpu = [Math]::Max(0.0, ($cpu1 - $cpu0))
    $singleCorePct = ($deltaCpu / $wallSec) * 100.0
    $totalPct = ($deltaCpu / ($wallSec * [Environment]::ProcessorCount)) * 100.0
    $wsMb = [Math]::Round($p1.WorkingSet64 / 1MB, 2)

    $idleGateOk = (-not $p1.HasExited) -and ($singleCorePct -lt 0.1) -and ($wsMb -lt 120.0)
    $idleDetail = [string]::Format(
        [System.Globalization.CultureInfo]::InvariantCulture,
        "singleCore={0:F4}% total={1:F4}% (<0.1%) ws={2:F2}MB (<120MB) window={3:F2}s",
        $singleCorePct, $totalPct, $wsMb, $wallSec)
} finally {
    if ($proc -and -not $proc.HasExited) {
        Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
        $proc.WaitForExit(3000) | Out-Null
    }
}
Add-GateResult -Gate 'Isolated Render Idle CPU & RAM' -Passed $idleGateOk -Detail $idleDetail

# 7. Optional PresentMon gate (opt-in only)
if ($LivePresentMon) {
    $pm = Get-Command 'PresentMon' -ErrorAction SilentlyContinue
    if ($pm) {
        Write-Host "=== [perf_gate] Running PresentMon on dwm.exe (30s) ==="
        & $pm.Source --process_name dwm.exe --timed 30
        Add-GateResult -Gate 'PresentMon dwm.exe 30s' -Passed ($LASTEXITCODE -eq 0) -Detail "exit=$LASTEXITCODE"
    } else {
        Write-Warning "PresentMon requested via -LivePresentMon but not found in PATH."
        Add-GateResult -Gate 'PresentMon dwm.exe 30s' -Passed $true -Detail 'skipped (PresentMon not in PATH)'
    }
}

Write-Host ""
Write-Host "=== Roundly Performance Gate Summary ==="
$gates | Format-Table -AutoSize | Out-String | Write-Host

$failed = @($gates | Where-Object { $_.Status -ne 'PASS' })
if ($failed.Count -gt 0) {
    throw "Performance gate failed ($($failed.Count) failing check(s))."
}

Write-Host "perf_gate PASSED."
exit 0

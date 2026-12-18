param(
    [ValidateSet('x64', 'arm64')]
    [string]$Arch = 'x64',
    [int]$IdleSeconds = 5,
    [switch]$SkipBuild,
    [switch]$LivePresentMon
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$dotnetPlatform = if ($Arch -eq 'arm64') { 'ARM64' } else { 'x64' }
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
$buildDir = Join-Path $root ("build\${Arch}-release")
$binDir = Join-Path $buildDir 'bin'
$settingsExe = Join-Path $root "src\settings\bin\${dotnetPlatform}\Release\net10.0-windows10.0.26100.0\Roundly.Settings.exe"
$settingsTestsExe = Join-Path $root "tests\settings_tests\bin\${dotnetPlatform}\Release\net10.0-windows10.0.26100.0\Roundly.Settings.Tests.exe"
$contractsTestsExe = Join-Path $buildDir 'tests\contracts_tests\roundly_contracts_tests.exe'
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

function Read-IpcExact {
    param(
        [System.IO.Stream]$Stream,
        [int]$Count,
        [DateTime]$Deadline
    )
    if ($Count -lt 0 -or $Count -gt 1048576) { throw 'Invalid IPC frame size' }
    $buffer = New-Object byte[] $Count
    $offset = 0
    while ($offset -lt $Count) {
        $remaining = ($Deadline - [DateTime]::UtcNow).TotalMilliseconds
        if ($remaining -le 0) { throw 'IPC read deadline exceeded' }
        if ($Stream -is [System.IO.Pipes.NamedPipeClientStream]) {
            while ($Stream.Available -eq 0) {
                if ([DateTime]::UtcNow -ge $Deadline) { throw 'IPC read deadline exceeded' }
                Start-Sleep -Milliseconds 1
            }
        } else {
            $Stream.ReadTimeout = [Math]::Max(1, [int][Math]::Min([Math]::Max(1, $remaining), 250))
        }
        $read = $Stream.Read($buffer, $offset, $Count - $offset)
        if ($read -le 0) { throw 'Unexpected EOF from IPC peer' }
        $offset += $read
    }
    return ,$buffer
}

function Read-IpcResponse {
    param([System.IO.Stream]$Stream, [DateTime]$Deadline)
    $header = Read-IpcExact -Stream $Stream -Count 16 -Deadline $Deadline
    if ([BitConverter]::ToUInt32($header, 0) -ne 0x524E4459) { throw 'Invalid IPC response magic' }
    if ([BitConverter]::ToUInt32($header, 4) -ne 1) { throw 'Unsupported IPC response version' }
    $type = [BitConverter]::ToUInt32($header, 8)
    $size = [BitConverter]::ToUInt32($header, 12)
    if ($size -gt 1048576) { throw 'IPC response payload too large' }
    $payload = Read-IpcExact -Stream $Stream -Count $size -Deadline $Deadline
    return [pscustomobject]@{ Type = $type; Payload = $payload }
}

function Test-OwnedProcess {
    param([int]$ProcessId, [string]$ExpectedPath)
    $process = Get-Process -Id $ProcessId -ErrorAction SilentlyContinue
    if (-not $process) { return $false }
    try {
        return $process.Path -ieq $ExpectedPath
    } catch {
        return $false
    }
}

if (-not $SkipBuild) {
    $buildScript = Join-Path $PSScriptRoot 'build_all.ps1'
    Write-Host "=== [perf_gate] Running Release build ($Arch) ==="
    & $buildScript -Arch $Arch
    if ($LASTEXITCODE -ne 0) {
        throw "build_all.ps1 failed with exit code $LASTEXITCODE"
    }
}

foreach ($required in @($contractsTestsExe, $renderTestsExe, $tapTestsExe, $daemonTestsExe, $settingsTestsExe, $renderExe, $daemonExe, $settingsExe)) {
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

# 0. Shared Contracts Tests (Schema v4, IPC 17..20, OKLab & Lens Formulas)
Write-Host "=== [perf_gate] Running roundly_contracts_tests.exe ==="
$contractsRes = Invoke-NativeCaptured -ExePath $contractsTestsExe
$contractsOut = $contractsRes.Output
$contractsExit = $contractsRes.ExitCode
Write-Host $contractsOut.TrimEnd()
$contractsSummary = (($contractsOut -split "`r?`n" | Where-Object { $_ -match 'roundly_contracts_tests:' }) | Select-Object -Last 1)
Add-GateResult -Gate 'Shared Contracts Tests (Schema v4)' -Passed ($contractsExit -eq 0) -Detail ($(if ($contractsSummary) { $contractsSummary.Trim() } else { "exit=$contractsExit" }))

# 1. GPU 24-SDF Benchmark & Render Tests (strict Material-First p95 <= 1.2 ms + 64-SDF/crossfade telemetry)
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
$bench64Line = (($renderOut -split "`r?`n" | Where-Object { $_ -match '(?i)(64[- ]?Sdf.*3840x96|3840x96.*64[- ]?Sdf)' }) | Select-Object -First 1)
$benchCrossfadeLine = (($renderOut -split "`r?`n" | Where-Object { $_ -match '(?i)Benchmark.*Crossfade|Crossfade.*avgGpuMs|Crossfade.*p95' }) | Select-Object -First 1)
Write-Host ("  [perf_gate telemetry] 64-SDF 3840x96: {0}" -f $(if ($bench64Line) { $bench64Line.Trim() } else { 'not reported in render_tests output' }))
Write-Host ("  [perf_gate telemetry] Crossfade bench: {0}" -f $(if ($benchCrossfadeLine) { $benchCrossfadeLine.Trim() } else { 'not reported in render_tests output' }))

$renderGateOk = ($renderExit -eq 0) -and ($null -ne $avgGpuMs) -and ($avgGpuMs -lt 2.0) -and ($p95GpuMs -le 1.2)
Add-GateResult -Gate 'RenderTests + 24-SDF 2880x96 GPU' -Passed $renderGateOk -Detail ($(if ($null -ne $avgGpuMs) { "exit=$renderExit avg=${avgGpuMs}ms (<2.0) p95=${p95GpuMs}ms (<=1.2)" } else { "exit=$renderExit benchmark parse failed" }))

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

# 5. ABI Struct Verification (19/19) & Daemon Self-Check
Write-Host "=== [perf_gate] Running ABI & Daemon Self-Check ==="
$abiRes = Invoke-NativeCaptured -ExePath $settingsExe -Arguments @('--verify-structs')
$abiOut = $abiRes.Output
$abiExit = $abiRes.ExitCode
$abiCount = ([regex]::Matches($abiOut, '(?m)^\s*\[OK\]')).Count
$abiContractOk = ($abiOut -match 'RESULT:\s*ALL STRUCT SIZES MATCH')
Add-GateResult -Gate 'C++/C# Packed ABI Structs' -Passed ($abiExit -eq 0 -and $abiCount -eq 19 -and $abiContractOk) -Detail "matched=$abiCount/19 exit=$abiExit"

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
                $response = Read-IpcResponse -Stream $pipeClient -Deadline ([DateTime]::UtcNow.AddSeconds(2))
                if ($response.Type -eq 100 -and $response.Payload.Count -eq 0) {
                    $ready = $true
                    break
                }
            } finally {
                $pipeClient.Dispose()
            }
        } catch {
            $pingLastError = $_.Exception.Message
            Start-Sleep -Milliseconds 100
        }
    }
    if (-not $ready) {
        throw "Isolated roundly_render.exe did not answer Ping within 30s (hasExited=$($proc.HasExited), lastError=$pingLastError)."
    }

    if (-not ('RoundlyPerfCpuNative' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.Diagnostics;
using System.Runtime.InteropServices;

public static class RoundlyPerfCpuNative
{
    [DllImport("kernel32.dll")]
    public static extern IntPtr GetCurrentThread();

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool QueryThreadCycleTime(IntPtr ThreadHandle, out ulong CycleTime);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool QueryProcessCycleTime(IntPtr ProcessHandle, out ulong CycleTime);

    public static double CalibrateThreadCycleHz(double fallbackMaxHz)
    {
        IntPtr th = GetCurrentThread();
        ulong c0 = 0, c1 = 0;
        var sw = Stopwatch.StartNew();
        bool ok0 = QueryThreadCycleTime(th, out c0);
        double sink = 0.0;
        while (sw.Elapsed.TotalMilliseconds < 25.0)
        {
            sink += 1.0;
        }
        bool ok1 = QueryThreadCycleTime(th, out c1);
        sw.Stop();
        if (sink < 0.0) Console.WriteLine(sink);

        if (ok0 && ok1 && c1 > c0 && sw.Elapsed.TotalSeconds > 0.01)
        {
            double calHz = (c1 - c0) / sw.Elapsed.TotalSeconds;
            if (fallbackMaxHz <= 0.0 || (calHz >= fallbackMaxHz * 0.5 && calHz <= fallbackMaxHz * 2.5))
            {
                return calHz;
            }
        }
        return (fallbackMaxHz > 0.0) ? fallbackMaxHz : 3000000000.0;
    }
}
'@
    }

    $maxClockMhz = 0.0
    try {
        $cpuInfo = Get-CimInstance Win32_Processor -ErrorAction Stop | Select-Object -First 1
        if ($cpuInfo -and $cpuInfo.MaxClockSpeed) {
            $maxClockMhz = [double]$cpuInfo.MaxClockSpeed
        }
    } catch {}
    $fallbackHz = if ($maxClockMhz -gt 0.0) { $maxClockMhz * 1000000.0 } else { 3000000000.0 }
    $tscHz = [RoundlyPerfCpuNative]::CalibrateThreadCycleHz($fallbackHz)

    # Allow async D3D11 driver startup threads to settle before measuring steady-state idle CPU
    Start-Sleep -Seconds 2
    $p0 = Get-Process -Id $proc.Id -ErrorAction Stop
    $cpu0 = $p0.TotalProcessorTime.TotalSeconds
    [uint64]$cyc0 = 0
    $cycOk0 = [RoundlyPerfCpuNative]::QueryProcessCycleTime($p0.Handle, [ref]$cyc0)
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    Start-Sleep -Seconds $IdleSeconds
    $sw.Stop()
    $p1 = Get-Process -Id $proc.Id -ErrorAction Stop
    $cpu1 = $p1.TotalProcessorTime.TotalSeconds
    [uint64]$cyc1 = 0
    $cycOk1 = [RoundlyPerfCpuNative]::QueryProcessCycleTime($p1.Handle, [ref]$cyc1)

    $wallSec = [Math]::Max(0.1, $sw.Elapsed.TotalSeconds)
    $deltaCpuSec = [Math]::Max(0.0, ($cpu1 - $cpu0))
    $deltaCpuMs = $deltaCpuSec * 1000.0
    $kernelSingleCorePct = ($deltaCpuSec / $wallSec) * 100.0
    $dCycles = if ($cycOk0 -and $cycOk1 -and $cyc1 -ge $cyc0) { [double]($cyc1 - $cyc0) } else { [double]::PositiveInfinity }
    $cycleSingleCorePct = if ([double]::IsInfinity($dCycles)) { 999.0 } else { ($dCycles / ($tscHz * $wallSec)) * 100.0 }
    $wsMb = [Math]::Round($p1.WorkingSet64 / 1MB, 2)

    # Strict <0.1% hardware cycle budget plus bounded <=1 OS 15.625ms kernel sampling quantum tolerance
    $idleGateOk = (-not $p1.HasExited) -and
                  ($cycleSingleCorePct -lt 0.1) -and
                  ($deltaCpuSec -le ($wallSec * 0.001 + 0.0165)) -and
                  ($wsMb -lt 120.0)
    $idleDetail = [string]::Format(
        [System.Globalization.CultureInfo]::InvariantCulture,
        "cycleSingleCore={0:F4}% (<0.1%) kernelSingleCore={1:F4}% deltaCpuMs={2:F3} ws={3:F2}MB (<120MB) window={4:F2}s",
        $cycleSingleCorePct, $kernelSingleCorePct, $deltaCpuMs, $wsMb, $wallSec)
} finally {
    if ($proc -and (Test-OwnedProcess -ProcessId $proc.Id -ExpectedPath $renderExe)) {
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

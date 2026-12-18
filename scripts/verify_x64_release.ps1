param(
    [switch]$SkipBuild,
    [int]$PerfIdleSeconds = 5
)

$ErrorActionPreference = 'Stop'

function Get-ProcessOwner {
    param([int]$ProcessId, [string]$ExpectedPath, [datetime]$NotBefore = [datetime]::MinValue)
    $p = Get-Process -Id $ProcessId -ErrorAction SilentlyContinue
    if (-not $p) { return $null }
    try {
        if ($p.Path -ine $ExpectedPath -or $p.StartTime.ToUniversalTime() -lt $NotBefore.ToUniversalTime()) { return $null }
        return [pscustomobject]@{ Process = $p; Path = $p.Path; StartTime = $p.StartTime.ToUniversalTime() }
    } catch { return $null }
}

function Stop-OwnedProcess {
    param([int]$ProcessId, [string]$ExpectedPath, [datetime]$NotBefore = [datetime]::MinValue)
    $owner = Get-ProcessOwner -ProcessId $ProcessId -ExpectedPath $ExpectedPath -NotBefore $NotBefore
    if (-not $owner) { return }
    if (-not $owner.Process.CloseMainWindow()) {
        Start-Sleep -Milliseconds 100
        if (-not $owner.Process.CloseMainWindow()) { return }
    }
    if (-not $owner.Process.WaitForExit(5000)) {
        throw "Owned process $ProcessId did not exit after WM_CLOSE; left running for inspection."
    }
}

function Get-OwnedRenderProcesses {
    param([string]$ExpectedPath, [datetime]$NotBefore = [datetime]::MinValue)
    @(Get-Process -Name 'roundly_render' -ErrorAction SilentlyContinue | ForEach-Object {
        $owner = Get-ProcessOwner -ProcessId $_.Id -ExpectedPath $ExpectedPath -NotBefore $NotBefore
        if ($owner) { $owner }
    })
}

function Restore-ConfigIfUnchanged {
    param([string]$Path, [bool]$HadOriginal, [byte[]]$OriginalBytes)
    if (-not (Test-Path -LiteralPath $Path)) { return }
    $current = [System.IO.File]::ReadAllBytes($Path)
    $same = $HadOriginal -and $null -ne $OriginalBytes -and $current.Length -eq $OriginalBytes.Length
    if ($same) {
        for ($i = 0; $i -lt $current.Length; ++$i) { if ($current[$i] -ne $OriginalBytes[$i]) { $same = $false; break } }
    }
    if ($same) { return }
    # The script never owns a revision it did not write. Preserve concurrent changes and both copies.
    $conflict = "$Path.roundly-conflict-$PID-$(Get-Date -Format 'yyyyMMddHHmmss')"
    Copy-Item -LiteralPath $Path -Destination $conflict -Force
    if ($HadOriginal -and $null -ne $OriginalBytes) {
        [System.IO.File]::WriteAllBytes("$conflict.original", $OriginalBytes)
    }
    Write-Warning "Config changed outside this run; preserved current and original copies at $conflict"
}


function Test-ArchiveDocuments {
    param([string]$ArchivePath)
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [System.IO.Compression.ZipFile]::OpenRead($ArchivePath)
    try {
        foreach ($name in @('LICENSE', 'PRIVACY.md', 'README.md')) {
            $entry = $archive.GetEntry($name)
            if (-not $entry) { throw "Missing required document $name in $ArchivePath" }
            $sourceHash = (Get-FileHash -LiteralPath (Join-Path $repoRoot $name) -Algorithm SHA256).Hash
            $stream = $entry.Open()
            $sha = [System.Security.Cryptography.SHA256]::Create()
            try { $entryHash = [Convert]::ToHexString($sha.ComputeHash($stream)) }
            finally { $stream.Dispose(); $sha.Dispose() }
            if ($entryHash -ne $sourceHash) { throw "Document $name differs from repository source in $ArchivePath" }
        }
    } finally { $archive.Dispose() }
}

$repoRoot = Split-Path -Parent $PSScriptRoot
$versionFile = Join-Path $repoRoot 'VERSION'
$version = if (Test-Path $versionFile) { (Get-Content -Path $versionFile -Raw).Trim() } else { '1.0.0.0' }
$outDir = Join-Path $repoRoot 'packaging\out'

$existingDaemon = Get-Process -Name 'roundlyd' -ErrorAction SilentlyContinue
if ($existingDaemon) {
    throw "Existing roundlyd process is running (PID=$($existingDaemon.Id -join ',')). Stop it before verify_x64_release.ps1."
}

if (-not $SkipBuild) {
    Write-Host '=== [verify_x64] 1/5 Building x64 & running all offline suites ==='
    & (Join-Path $PSScriptRoot 'build_all.ps1') -Arch x64 -RunTests
    if ($LASTEXITCODE -ne 0) { throw "build_all.ps1 failed ($LASTEXITCODE)" }
}

Write-Host "=== [verify_x64] 2/5 Running perf_gate.ps1 (-SkipBuild -IdleSeconds $PerfIdleSeconds) ==="
& (Join-Path $PSScriptRoot 'perf_gate.ps1') -SkipBuild -IdleSeconds $PerfIdleSeconds
if ($LASTEXITCODE -ne 0) { throw "perf_gate.ps1 failed ($LASTEXITCODE)" }

Write-Host '=== [verify_x64] 3/5 Building MSIX + .appxsym + Portable ZIP + SHA256SUMS.txt ==='
& (Join-Path $repoRoot 'packaging\build_msix.ps1') -Arch x64
if ($LASTEXITCODE -ne 0) { throw "build_msix.ps1 failed ($LASTEXITCODE)" }
& (Join-Path $repoRoot 'packaging\build_portable_zip.ps1') -Arch x64
if ($LASTEXITCODE -ne 0) { throw "build_portable_zip.ps1 failed ($LASTEXITCODE)" }

Write-Host '=== [verify_x64] 4/5 Verifying SHA256SUMS.txt & zero-PDB invariants ==='
$msixPath = Join-Path $outDir 'Roundly_x64.msix'
$symPath  = Join-Path $outDir 'Roundly_x64.appxsym'
$zipName  = "Roundly_${version}_x64_portable.zip"
$zipPath  = Join-Path $outDir $zipName
$sumsPath = Join-Path $outDir 'SHA256SUMS.txt'

foreach ($artifact in @($msixPath, $symPath, $zipPath, $sumsPath)) {
    if (-not (Test-Path $artifact)) {
        throw "Missing expected release artifact: $artifact"
    }
}

Test-ArchiveDocuments -ArchivePath $msixPath
Test-ArchiveDocuments -ArchivePath $zipPath

Add-Type -AssemblyName System.IO.Compression.FileSystem
$msixManifestArchive = [System.IO.Compression.ZipFile]::OpenRead($msixPath)
try {
    $manifestEntry = $msixManifestArchive.GetEntry('AppxManifest.xml')
    if (-not $manifestEntry) { throw 'MSIX is missing AppxManifest.xml' }
    $manifestReader = [System.IO.StreamReader]::new($manifestEntry.Open())
    try { [xml]$releaseManifest = $manifestReader.ReadToEnd() } finally { $manifestReader.Dispose() }
    $manifestNs = New-Object System.Xml.XmlNamespaceManager($releaseManifest.NameTable)
    $manifestNs.AddNamespace('m', 'http://schemas.microsoft.com/appx/manifest/foundation/windows10')
    $runtimeDependency = $releaseManifest.SelectSingleNode('//m:PackageDependency[@Name="Microsoft.WindowsAppRuntime.2"]', $manifestNs)
    if (-not $runtimeDependency -or $runtimeDependency.GetAttribute('MinVersion') -ne '2.7.2.0') {
        throw 'MSIX WindowsAppRuntime.2 MinVersion must be 2.7.2.0'
    }
} finally { $msixManifestArchive.Dispose() }

$layoutPdbs = @(Get-ChildItem -Path (Join-Path $outDir 'layout') -Recurse -Filter '*.pdb' -ErrorAction SilentlyContinue)
if ($layoutPdbs.Count -ne 0) {
    throw "MSIX layout must contain 0 PDB files, found $($layoutPdbs.Count)"
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
$zipCheck = [System.IO.Compression.ZipFile]::OpenRead($zipPath)
try {
    $zipPdbs = @($zipCheck.Entries | Where-Object { $_.FullName -match '(?i)\.pdb$' })
    if ($zipPdbs.Count -ne 0) {
        throw "Portable ZIP must contain 0 PDB files, found $($zipPdbs.Count)"
    }
} finally {
    $zipCheck.Dispose()
}

$sumLines = @(Get-Content -Path $sumsPath -Encoding UTF8 | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
$sumMap = @{}
foreach ($line in $sumLines) {
    if ($line -match '^([0-9a-f]{64})  ([^\\/]+)$') {
        $sumMap[$Matches[2]] = $Matches[1]
    } else {
        throw "Invalid line in SHA256SUMS.txt: '$line'"
    }
}

foreach ($expectedName in @('Roundly_x64.msix', 'Roundly_x64.appxsym', $zipName)) {
    if (-not $sumMap.ContainsKey($expectedName)) {
        throw "SHA256SUMS.txt missing entry for $expectedName"
    }
    $actualHash = (Get-FileHash -Path (Join-Path $outDir $expectedName) -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actualHash -ne $sumMap[$expectedName]) {
        throw "SHA-256 mismatch for ${expectedName}: expected $($sumMap[$expectedName]), got $actualHash"
    }
    Write-Host ("  [OK] {0} SHA-256={1}" -f $expectedName, $actualHash)
}

Write-Host '=== [verify_x64] 5/5 Real Extracted Portable ZIP E2E (without DOTNET_ROOT) ==='
$nativeSrc = @'
using System;
using System.IO;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using System.Text;

public static class PortableE2ENative
{
    public const uint Magic = 0x524E4459u;
    public const uint ProtoVersion = 1u;

    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int left, top, right, bottom; }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr FindWindowW(string lpClassName, string lpWindowName);

    [DllImport("user32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool PostMessageW(IntPtr hWnd, uint Msg, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);

    [DllImport("user32.dll")]
    public static extern int GetWindowRgn(IntPtr hWnd, IntPtr hRgn);

    [DllImport("gdi32.dll")]
    public static extern IntPtr CreateRectRgn(int x1, int y1, int x2, int y2);

    [DllImport("gdi32.dll")]
    public static extern int GetRgnBox(IntPtr hrgn, out RECT lprc);

    [DllImport("gdi32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool DeleteObject(IntPtr ho);

    public struct DaemonStatus
    {
        public uint DaemonPid;
        public uint ExplorerPid;
        public uint TapAttached;
        public uint SafeModeActive;
        public uint ActiveState;
    }

    private static bool ReadExact(Stream s, byte[] buf, int count, DateTime deadline)
    {
        int off = 0;
        while (off < count)
        {
            double remaining = (deadline - DateTime.UtcNow).TotalMilliseconds;
            if (remaining <= 0) throw new TimeoutException("IPC read deadline exceeded");
            int n; if (s is NamedPipeClientStream) { var task = System.Threading.Tasks.Task.Factory.StartNew(() => s.Read(buf, off, buf.Length - off)); if (!task.Wait((int)Math.Max(1, Math.Min(remaining, 250)))) throw new TimeoutException("IPC read deadline exceeded"); n = task.Result; } else { if (s.CanTimeout) s.ReadTimeout = (int)Math.Max(1, Math.Min(remaining, 250)); n = s.Read(buf, off, buf.Length - off); }
            if (n <= 0) throw new EndOfStreamException("Truncated IPC response");
            off += n;
        }
        return true;
    }

    private static byte[] ReadResponse(Stream pipe)
    {
        var deadline = DateTime.UtcNow.AddSeconds(5);
        byte[] hdr = new byte[16];
        if (!ReadExact(pipe, hdr, 16, deadline)) throw new IOException("Truncated IPC header");
        if (BitConverter.ToUInt32(hdr, 0) != Magic || BitConverter.ToUInt32(hdr, 4) != ProtoVersion)
            throw new InvalidDataException("Invalid IPC response header");
        uint type = BitConverter.ToUInt32(hdr, 8);
        uint len = BitConverter.ToUInt32(hdr, 12);
        if (len > 1048576) throw new InvalidDataException("IPC payload too large");
        byte[] payload = new byte[len];
        if (len > 0 && !ReadExact(pipe, payload, (int)len, deadline)) throw new IOException("Truncated IPC payload");
        if (type == 101u) throw new InvalidOperationException("Daemon returned Error");
        return payload;
    }

    public static DaemonStatus GetStatus()
    {
        using (var pipe = new NamedPipeClientStream(".", "RoundlyDaemonIpc", PipeDirection.InOut))
        {
            pipe.Connect(1500);
            var deadline = DateTime.UtcNow.AddSeconds(5);
            byte[] req = new byte[16];
            Array.Copy(BitConverter.GetBytes(Magic), 0, req, 0, 4);
            Array.Copy(BitConverter.GetBytes(ProtoVersion), 0, req, 4, 4);
            Array.Copy(BitConverter.GetBytes(4u), 0, req, 8, 4);
            Array.Copy(BitConverter.GetBytes(0u), 0, req, 12, 4);
            pipe.Write(req, 0, req.Length);
            pipe.Flush();

            byte[] payload = ReadResponse(pipe);
            if (payload.Length != 144)
            {
                throw new InvalidOperationException("GetStatus returned invalid payload");
            }
            var st = new DaemonStatus();
            st.DaemonPid = BitConverter.ToUInt32(payload, 4);
            st.ExplorerPid = BitConverter.ToUInt32(payload, 8);
            st.TapAttached = BitConverter.ToUInt32(payload, 12);
            st.SafeModeActive = BitConverter.ToUInt32(payload, 16);
            st.ActiveState = BitConverter.ToUInt32(payload, 24);
            return st;
        }
    }

    public static void ResetTaskbar()
    {
        using (var pipe = new NamedPipeClientStream(".", "RoundlyDaemonIpc", PipeDirection.InOut))
        {
            pipe.Connect(1500);
            var deadline = DateTime.UtcNow.AddSeconds(5);
            byte[] req = new byte[16];
            Array.Copy(BitConverter.GetBytes(Magic), 0, req, 0, 4);
            Array.Copy(BitConverter.GetBytes(ProtoVersion), 0, req, 4, 4);
            Array.Copy(BitConverter.GetBytes(5u), 0, req, 8, 4);
            Array.Copy(BitConverter.GetBytes(0u), 0, req, 12, 4);
            pipe.Write(req, 0, req.Length);
            pipe.Flush();
            if (ReadResponse(pipe).Length != 0) throw new InvalidDataException("Unexpected ResetTaskbar payload");
        }
    }

    public static int QueryShellTrayRgnType()
    {
        IntPtr hwnd = FindWindowW("Shell_TrayWnd", null);
        if (hwnd == IntPtr.Zero) return -1;
        IntPtr hrgn = CreateRectRgn(0, 0, 1, 1);
        int t = GetWindowRgn(hwnd, hrgn);
        DeleteObject(hrgn);
        return t;
    }

    public static bool IsShellTrayUnclipped()
    {
        IntPtr hwnd = FindWindowW("Shell_TrayWnd", null);
        if (hwnd == IntPtr.Zero) return false;
        RECT rc;
        GetWindowRect(hwnd, out rc);
        int w = rc.right - rc.left;
        int h = rc.bottom - rc.top;
        IntPtr hrgn = CreateRectRgn(0, 0, 1, 1);
        int t = GetWindowRgn(hwnd, hrgn);
        RECT box = new RECT();
        if (t != 0) GetRgnBox(hrgn, out box);
        DeleteObject(hrgn);
        if (t == 0) return true;
        return t == 2 && box.left <= 0 && box.top <= 0 && box.right >= w && box.bottom >= h;
    }

    public static bool PostCloseByTitle(string title)
    {
        IntPtr hwnd = FindWindowW(null, title);
        if (hwnd == IntPtr.Zero) return false;
        return PostMessageW(hwnd, 0x0010u, IntPtr.Zero, IntPtr.Zero);
    }
}
'@
Add-Type -TypeDefinition $nativeSrc

$extractDir = Join-Path ([System.IO.Path]::GetTempPath()) ("roundly_portable_e2e_$PID")
if (Test-Path -LiteralPath $extractDir) { [System.IO.Directory]::Delete($extractDir, $true) }
[System.IO.Compression.ZipFile]::ExtractToDirectory($zipPath, $extractDir)

$origDotnetRoot = $env:DOTNET_ROOT
$origPath = $env:PATH
$runRegPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$hadPreExistingAutostart = $false
$preExistingAutostartVal = $null
$installedAutostartVal = $null
$autostartTouched = $false
$userConfigPath = Join-Path $env:LOCALAPPDATA 'Roundly\config.json'
$hadPreExistingConfig = Test-Path -LiteralPath $userConfigPath
$preExistingConfigBytes = if ($hadPreExistingConfig) { [System.IO.File]::ReadAllBytes($userConfigPath) } else { $null }
try {
    Push-Location $extractDir
    $existingProp = Get-ItemProperty -Path $runRegPath -Name 'Roundly' -ErrorAction SilentlyContinue
    if ($null -ne $existingProp) {
        $hadPreExistingAutostart = $true
        $preExistingAutostartVal = $existingProp.Roundly
    }

    # Clear DOTNET_ROOT and filter out custom .dotnet/dotnet entries to prove true self-contained execution
    $env:DOTNET_ROOT = ''
    $filteredPathParts = @($origPath -split ';' | Where-Object {
        -not [string]::IsNullOrWhiteSpace($_) -and ($_ -notmatch '(?i)\\dotnet(\\|$)')
    })
    $env:PATH = ($filteredPathParts -join ';')

    $pSettings = Join-Path $extractDir 'Roundly.Settings.exe'
    $pDaemon   = Join-Path $extractDir 'roundlyd.exe'
    $pRender   = Join-Path $extractDir 'roundly_render.exe'

    # a) --verify-structs self-contained without DOTNET_ROOT
    $prevPref = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $abiOut = (& $pSettings --verify-structs 2>&1 | ForEach-Object { $_.ToString() } | Out-String)
    $abiExit = $LASTEXITCODE
    $ErrorActionPreference = $prevPref
    if ($abiExit -ne 0 -or $abiOut -notmatch 'RESULT:\s*ALL STRUCT SIZES MATCH') {
        throw "Extracted portable Roundly.Settings.exe --verify-structs failed (exit=$abiExit)"
    }
    Write-Host '  [OK] Extracted Roundly.Settings.exe --verify-structs passed with empty DOTNET_ROOT'

    # b) --self-check and --self-test
    $scProc = Start-Process -FilePath $pDaemon -ArgumentList @('--self-check') -WorkingDirectory $extractDir -Wait -PassThru
    if ($scProc.ExitCode -ne 0) { throw "Extracted roundlyd.exe --self-check failed ($($scProc.ExitCode))" }
    $stOut = (& $pRender --self-test 2>&1 | Out-String)
    if ($LASTEXITCODE -ne 0 -or $stOut -notmatch 'Self-test OK') {
        throw "Extracted roundly_render.exe --self-test failed ($LASTEXITCODE)"
    }
    Write-Host '  [OK] Extracted roundlyd --self-check & roundly_render --self-test passed'

    # c) --install-autostart / --uninstall-autostart round-trip
    $iaProc = Start-Process -FilePath $pDaemon -ArgumentList @('--install-autostart') -WorkingDirectory $extractDir -Wait -PassThru
    if ($iaProc.ExitCode -ne 0) { throw "roundlyd --install-autostart failed ($($iaProc.ExitCode))" }
    $regAfterInstall = (Get-ItemProperty -Path $runRegPath -Name 'Roundly' -ErrorAction Stop).Roundly
    $installedAutostartVal = $regAfterInstall
    $autostartTouched = $true
    if ($regAfterInstall -notmatch [regex]::Escape($pDaemon)) {
        throw "HKCU Run Roundly value mismatch: '$regAfterInstall'"
    }
    $uaProc = Start-Process -FilePath $pDaemon -ArgumentList @('--uninstall-autostart') -WorkingDirectory $extractDir -Wait -PassThru
    if ($uaProc.ExitCode -ne 0) { throw "roundlyd --uninstall-autostart failed ($($uaProc.ExitCode))" }
    $regAfterUninstall = Get-ItemProperty -Path $runRegPath -Name 'Roundly' -ErrorAction SilentlyContinue
    if ($null -ne $regAfterUninstall) {
        throw "HKCU Run Roundly key was not removed by --uninstall-autostart"
    }
    Write-Host '  [OK] Autostart registry install/uninstall round-trip verified'

    # d) First-launch UX: start ONLY Roundly.Settings.exe --page=system -> verifies roundlyd auto-launches & attaches TAP
    $settingsProc = $null
    try {
        $settingsStartedAt = [datetime]::UtcNow
        $settingsProc = Start-Process -FilePath $pSettings -ArgumentList @('--page=system') -WorkingDirectory $extractDir -PassThru
        $deadline = [DateTime]::UtcNow.AddSeconds(10)
        $autoStatus = $null
        while ([DateTime]::UtcNow -lt $deadline) {
            if ($settingsProc.HasExited) {
                throw ("Extracted Roundly.Settings.exe exited unexpectedly (0x{0:X8})" -f $settingsProc.ExitCode)
            }
            try {
                $st = [PortableE2ENative]::GetStatus()
                if ($st.TapAttached -ne 0 -and $st.DaemonPid -gt 0) {
                    $autoStatus = $st
                    break
                }
            } catch {}
            Start-Sleep -Milliseconds 250
        }
        if ($null -eq $autoStatus) {
            throw 'Roundly.Settings.exe did not auto-launch roundlyd.exe & attach TAP within 10s'
        }
        $spawnedDaemonProc = Get-Process -Id $autoStatus.DaemonPid -ErrorAction Stop
        if (-not (Get-ProcessOwner -ProcessId $autoStatus.DaemonPid -ExpectedPath $pDaemon -NotBefore $settingsStartedAt.AddSeconds(-2))) {
            throw "Auto-launched roundlyd path mismatch: '$($spawnedDaemonProc.Path)' vs '$pDaemon'"
        }
        Write-Host ("  [OK] First-launch UX: Roundly.Settings auto-started portable roundlyd (PID={0}, TapAttached=1)" -f $autoStatus.DaemonPid)

        [void]$settingsProc.CloseMainWindow()
        if (-not $settingsProc.WaitForExit(5000)) {
            throw 'Extracted Roundly.Settings.exe did not exit cleanly after CloseMainWindow'
        }
        $settingsExit = $settingsProc.ExitCode
        $settingsProc = $null
        if ($settingsExit -ne 0) {
            throw "Extracted Roundly.Settings.exe returned non-zero exit code: $settingsExit"
        }

        [PortableE2ENative]::ResetTaskbar()
        Start-Sleep -Milliseconds 800
        $rgnAfter = [PortableE2ENative]::QueryShellTrayRgnType()
        $unclippedAfter = [PortableE2ENative]::IsShellTrayUnclipped()
        if (-not $unclippedAfter) {
            throw "ResetTaskbar did not restore unclipped Shell_TrayWnd region after portable E2E (rgnType=$rgnAfter)"
        }

        $closed = [PortableE2ENative]::PostCloseByTitle('Roundly Daemon')
        if (-not $closed -or -not $spawnedDaemonProc.WaitForExit(6000)) {
            throw 'Auto-launched portable roundlyd.exe did not exit cleanly on WM_CLOSE'
        }
        Start-Sleep -Milliseconds 800
        $orphanDaemon = Get-ProcessOwner -ProcessId $autoStatus.DaemonPid -ExpectedPath $pDaemon -NotBefore $settingsStartedAt.AddSeconds(-2)
        $orphanRender = Get-OwnedRenderProcesses -ExpectedPath $pRender -NotBefore $settingsStartedAt.AddSeconds(-2)
        if ($orphanDaemon -or $orphanRender) {
            throw 'Orphan roundlyd/roundly_render processes remain after portable E2E shutdown'
        }
        Write-Host ("  [OK] Portable E2E ResetTaskbar (unclipped rgnType={0}) & clean WM_CLOSE (0 orphans)" -f $rgnAfter)
    } finally {
        $cleanupErrors = New-Object System.Collections.Generic.List[string]
        try {
            if ($settingsProc -and -not $settingsProc.HasExited) { Stop-OwnedProcess -ProcessId $settingsProc.Id -ExpectedPath $pSettings }
            if ($autoStatus -and (Get-ProcessOwner -ProcessId $autoStatus.DaemonPid -ExpectedPath $pDaemon -NotBefore $settingsStartedAt.AddSeconds(-2))) {
                try {
                    [PortableE2ENative]::ResetTaskbar()
                    Start-Sleep -Milliseconds 800
                    if (-not [PortableE2ENative]::IsShellTrayUnclipped()) { $cleanupErrors.Add('Taskbar region not restored in finally') }
                } catch { $cleanupErrors.Add($_.Exception.Message) }
                Stop-OwnedProcess -ProcessId $autoStatus.DaemonPid -ExpectedPath $pDaemon -NotBefore $settingsStartedAt.AddSeconds(-2)
            }
            foreach ($owned in @(Get-OwnedRenderProcesses -ExpectedPath $pRender -NotBefore $settingsStartedAt.AddSeconds(-2))) {
                Stop-OwnedProcess -ProcessId $owned.Id -ExpectedPath $pRender -NotBefore $settingsStartedAt.AddSeconds(-2)
            }
        } catch { $cleanupErrors.Add($_.Exception.Message) }
        if ($cleanupErrors.Count -gt 0) { throw "Portable E2E cleanup failed: $($cleanupErrors -join '; ')" }
    }
} finally {
    Pop-Location
    $env:DOTNET_ROOT = $origDotnetRoot
    $env:PATH = $origPath
    $currentAutostart = Get-ItemProperty -Path $runRegPath -Name 'Roundly' -ErrorAction SilentlyContinue
    $currentAutostartVal = if ($null -ne $currentAutostart) { $currentAutostart.Roundly } else { $null }
    if ($autostartTouched -and $currentAutostartVal -eq $installedAutostartVal) {
        if ($hadPreExistingAutostart) {
            Set-ItemProperty -Path $runRegPath -Name 'Roundly' -Value $preExistingAutostartVal
        } elseif ($null -ne $currentAutostart) {
            Remove-ItemProperty -Path $runRegPath -Name 'Roundly'
        }
    } elseif ($autostartTouched) {
        Write-Warning 'Autostart value changed outside this run; preserved the concurrent revision.'
    }
    Restore-ConfigIfUnchanged -Path $userConfigPath -HadOriginal $hadPreExistingConfig -OriginalBytes $preExistingConfigBytes
    if (Test-Path -LiteralPath $extractDir) {
        try { [System.IO.Directory]::Delete($extractDir, $true) } catch {}
    }
}

Write-Host '=== verify_x64_release PASSED ==='

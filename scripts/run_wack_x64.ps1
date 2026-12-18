param(
    [string]$MsixPath = '',
    [string]$ReportPath = '',
    [switch]$SelfSign,
    [switch]$SelfTest,
    [string]$SignCertThumbprint = '',
    [string]$IdentityName = 'Roundly.TaskbarGlass',
    [string]$Publisher = 'CN=Roundly',
    [string]$PublisherDisplayName = 'Roundly',
    [string]$WinAppRuntimeMinVersion = '2.7.2.0'
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot

function Test-WackReport {
    param(
        [string]$ReportPath,
        [string]$PackagePath,
        [string]$PackageHash,
        [DateTime]$TestStartedUtc,
        [int]$AppcertExitCode
    )
    if ($AppcertExitCode -ne 0) { throw "appcert.exe failed with exit code $AppcertExitCode." }
    if (-not (Test-Path -LiteralPath $ReportPath -PathType Leaf)) { throw 'WACK report was not generated.' }
    $report = Get-Item -LiteralPath $ReportPath
    $package = Get-Item -LiteralPath $PackagePath
    $hashPrefix = $PackageHash.Substring(0, 16)
    if (-not $report.Name.Contains($hashPrefix)) { throw 'WACK report identity does not match the tested package hash.' }
    if ($report.LastWriteTimeUtc -lt $TestStartedUtc -or $report.LastWriteTimeUtc -lt $package.LastWriteTimeUtc) {
        throw 'WACK report is stale or predates the tested package.'
    }
    [xml]$repXml = Get-Content -LiteralPath $ReportPath -Encoding UTF8
    $overall = $repXml.DocumentElement.GetAttribute('OVERALL_RESULT')
    if ($overall -ne 'PASSED') { throw "WACK OVERALL_RESULT=$overall; expected PASSED." }
    return $overall
}

function Invoke-WackSelfTest {
    $tempRoot = Join-Path ([IO.Path]::GetTempPath()) ("roundly-wack-selftest-" + [guid]::NewGuid().ToString('N'))
    try {
        New-Item -ItemType Directory -Force -Path $tempRoot | Out-Null
        $package = Join-Path $tempRoot 'fixture.msix'
        [IO.File]::WriteAllText($package, 'fixture')
        $hash = (Get-FileHash -LiteralPath $package -Algorithm SHA256).Hash
        $report = Join-Path $tempRoot ("wack_x64_" + $hash.Substring(0, 16) + "_fixture.xml")
        [IO.File]::WriteAllText($report, '<REPORT OVERALL_RESULT="PASSED" />')
        $started = [DateTime]::UtcNow.AddSeconds(-1)
        if ((Test-WackReport -ReportPath $report -PackagePath $package -PackageHash $hash -TestStartedUtc $started -AppcertExitCode 0) -ne 'PASSED') {
            throw 'Fresh WACK PASSED fixture was rejected.'
        }
        $failed = $false
        try { Test-WackReport -ReportPath $report -PackagePath $package -PackageHash $hash -TestStartedUtc $started -AppcertExitCode 1 } catch { $failed = $true }
        if (-not $failed) { throw 'WACK self-test accepted a failed appcert exit code.' }
        $failed = $false
        try { Test-WackReport -ReportPath $report -PackagePath $package -PackageHash $hash -TestStartedUtc ([DateTime]::UtcNow.AddHours(1)) -AppcertExitCode 0 } catch { $failed = $true }
        if (-not $failed) { throw 'WACK self-test accepted a stale report.' }
        $wrongIdentity = Join-Path $tempRoot 'wack_x64_0000000000000000_fixture.xml'
        [IO.File]::WriteAllText($wrongIdentity, '<REPORT OVERALL_RESULT="PASSED" />')
        $failed = $false
        try { Test-WackReport -ReportPath $wrongIdentity -PackagePath $package -PackageHash $hash -TestStartedUtc $started -AppcertExitCode 0 } catch { $failed = $true }
        if (-not $failed) { throw 'WACK self-test accepted a report for another package.' }
        [IO.File]::WriteAllText($report, '<REPORT OVERALL_RESULT="FAILED" />')
        $failed = $false
        try { Test-WackReport -ReportPath $report -PackagePath $package -PackageHash $hash -TestStartedUtc $started -AppcertExitCode 0 } catch { $failed = $true }
        if (-not $failed) { throw 'WACK self-test accepted a FAILED report.' }
    } finally {
        if (Test-Path -LiteralPath $tempRoot) { Remove-Item -LiteralPath $tempRoot -Recurse -Force }
    }
    Write-Host 'run_wack_x64 self-test PASSED (fresh PASS, failed exit, stale report, package identity, FAILED XML).'
}

if ($SelfTest) {
    Invoke-WackSelfTest
    exit 0
}

if ([string]::IsNullOrWhiteSpace($MsixPath)) {
    $MsixPath = Join-Path $repoRoot 'packaging\out\Roundly_x64.msix'
}
$MsixPath = [IO.Path]::GetFullPath($MsixPath)

$appcert = 'C:\Program Files (x86)\Windows Kits\10\App Certification Kit\appcert.exe'
if (-not (Test-Path -LiteralPath $appcert)) {
    $cmd = Get-Command appcert.exe -ErrorAction SilentlyContinue
    if ($cmd) { $appcert = $cmd.Source }
}
if (-not (Test-Path -LiteralPath $appcert)) {
    throw 'appcert.exe (Windows App Certification Kit) not found.'
}

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
$isAdmin = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    Write-Host 'WACK (appcert.exe) requires an elevated (Administrator) PowerShell session.'
    Write-Host 'Run from an Administrator terminal:'
    Write-Host ("  powershell -ExecutionPolicy Bypass -File `"{0}`" -SelfSign" -f $PSCommandPath)
    exit 2
}

$addedToTrustedPeople = $false
$createdCert = $null
if ($SelfSign) {
    $existingCert = Get-ChildItem Cert:\CurrentUser\My -CodeSigningCert -ErrorAction SilentlyContinue |
        Where-Object { $_.Subject -eq $Publisher -and $_.HasPrivateKey -and $_.NotAfter -gt [DateTime]::UtcNow } |
        Sort-Object NotAfter -Descending | Select-Object -First 1
    if (-not $existingCert) {
        $existingCert = New-SelfSignedCertificate -Type Custom -Subject $Publisher `
            -KeyUsage DigitalSignature -FriendlyName 'Roundly Local Dev Signing' `
            -CertStoreLocation 'Cert:\CurrentUser\My' `
            -TextExtension @('2.5.29.37={text}1.3.6.1.5.5.7.3.3', '2.5.29.19={text}')
        $createdCert = $existingCert
    }
    $SignCertThumbprint = $existingCert.Thumbprint
    $trustedStore = New-Object System.Security.Cryptography.X509Certificates.X509Store('TrustedPeople', 'LocalMachine')
    $trustedStore.Open('ReadWrite')
    try {
        if ($trustedStore.Certificates.Find('FindByThumbprint', $SignCertThumbprint, $false).Count -eq 0) {
            $trustedStore.Add($existingCert)
            $addedToTrustedPeople = $true
        }
    } finally {
        $trustedStore.Close()
    }
}

try {
    if (-not [string]::IsNullOrWhiteSpace($SignCertThumbprint)) {
        $packageDirectory = Split-Path -Parent $MsixPath
        if (-not (Test-Path -LiteralPath $packageDirectory)) {
            New-Item -ItemType Directory -Force -Path $packageDirectory | Out-Null
        }
        Write-Host "=== Packaging & signing $MsixPath with cert $SignCertThumbprint ==="
        & (Join-Path $repoRoot 'packaging\build_msix.ps1') -Arch x64 `
            -OutputDir $packageDirectory `
            -IdentityName $IdentityName `
            -Publisher $Publisher `
            -PublisherDisplayName $PublisherDisplayName `
            -WinAppRuntimeMinVersion $WinAppRuntimeMinVersion `
            -SignCertThumbprint $SignCertThumbprint
        if ($LASTEXITCODE -ne 0) { throw "build_msix.ps1 signing failed ($LASTEXITCODE)" }
        $builtPackage = Join-Path $packageDirectory 'Roundly_x64.msix'
        $builtSignature = Get-AuthenticodeSignature -LiteralPath $builtPackage
        if ($builtSignature.Status -ne 'Valid') { throw "Signed package failed trust validation: $($builtSignature.Status)" }
        if ([IO.Path]::GetFullPath($builtPackage) -ine $MsixPath) {
            Copy-Item -LiteralPath $builtPackage -Destination $MsixPath -Force
        }
    }

    if (-not (Test-Path -LiteralPath $MsixPath -PathType Leaf)) {
        throw "MSIX package not found at $MsixPath"
    }
    $signature = Get-AuthenticodeSignature -LiteralPath $MsixPath
    if ($signature.Status -ne 'Valid') {
        throw "WACK requires a valid signed MSIX: $($signature.Status) $($signature.StatusMessage)"
    }

    $packageHash = (Get-FileHash -LiteralPath $MsixPath -Algorithm SHA256).Hash
    $reportDirectory = if ([string]::IsNullOrWhiteSpace($ReportPath)) {
        Split-Path -Parent $MsixPath
    } else {
        Split-Path -Parent ([IO.Path]::GetFullPath($ReportPath))
    }
    if (-not (Test-Path -LiteralPath $reportDirectory)) {
        New-Item -ItemType Directory -Force -Path $reportDirectory | Out-Null
    }
    $reportBase = if ([string]::IsNullOrWhiteSpace($ReportPath)) { 'wack_x64' } else { [IO.Path]::GetFileNameWithoutExtension($ReportPath) }
    $uniqueReport = Join-Path $reportDirectory (
        $reportBase + '_' + $packageHash.Substring(0, 16) + '_' +
        [DateTime]::UtcNow.ToString('yyyyMMddHHmmssfff') + '_' + [guid]::NewGuid().ToString('N') + '.xml')

    Write-Host '=== Running Windows App Certification Kit (appcert.exe) ==='
    & $appcert reset | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "appcert.exe reset failed ($LASTEXITCODE)" }
    $testStartedUtc = [DateTime]::UtcNow
    & $appcert test -appxpackagepath $MsixPath -reportoutputpath $uniqueReport
    $appcertExit = $LASTEXITCODE
    $metadataPath = $uniqueReport + '.meta.json'
    $metadata = [ordered]@{
        packageSha256 = $packageHash
        testStartedUtc = $testStartedUtc.ToString('O')
        appcertExitCode = $appcertExit
    }
    [IO.File]::WriteAllText($metadataPath, ($metadata | ConvertTo-Json), [Text.UTF8Encoding]::new($false))
    $overall = Test-WackReport -ReportPath $uniqueReport -PackagePath $MsixPath `
        -PackageHash $packageHash -TestStartedUtc $testStartedUtc -AppcertExitCode $appcertExit
    Write-Host ("WACK OVERALL_RESULT={0} (report: {1})" -f $overall, $uniqueReport)
    exit 0
} finally {
    if ($addedToTrustedPeople -and -not [string]::IsNullOrWhiteSpace($SignCertThumbprint)) {
        $cleanupStore = New-Object System.Security.Cryptography.X509Certificates.X509Store('TrustedPeople', 'LocalMachine')
        $cleanupStore.Open('ReadWrite')
        try {
            $toRemove = $cleanupStore.Certificates.Find('FindByThumbprint', $SignCertThumbprint, $false)
            foreach ($cert in $toRemove) { $cleanupStore.Remove($cert) }
        } finally {
            $cleanupStore.Close()
        }
    }
    if ($createdCert) {
        Remove-Item -LiteralPath ("Cert:\CurrentUser\My\" + $createdCert.Thumbprint) -Force -ErrorAction SilentlyContinue
    }
}

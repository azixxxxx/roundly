param(
    [string]$MsixPath = '',
    [string]$ReportPath = '',
    [switch]$SelfSign,
    [string]$SignCertThumbprint = '',
    [string]$IdentityName = 'Roundly.TaskbarGlass',
    [string]$Publisher = 'CN=Roundly',
    [string]$PublisherDisplayName = 'Roundly',
    [string]$WinAppRuntimeMinVersion = '2.7.2.0'
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($MsixPath)) {
    $MsixPath = Join-Path $repoRoot 'packaging\out\Roundly_x64.msix'
}
if ([string]::IsNullOrWhiteSpace($ReportPath)) {
    $ReportPath = Join-Path $repoRoot 'packaging\out\wack_x64.xml'
}

$appcert = 'C:\Program Files (x86)\Windows Kits\10\App Certification Kit\appcert.exe'
if (-not (Test-Path $appcert)) {
    $cmd = Get-Command appcert.exe -ErrorAction SilentlyContinue
    if ($cmd) { $appcert = $cmd.Source }
}
if (-not (Test-Path $appcert)) {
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
if ($SelfSign) {
    $existingCert = Get-ChildItem Cert:\CurrentUser\My -CodeSigningCert -ErrorAction SilentlyContinue |
        Where-Object { $_.Subject -eq $Publisher } |
        Select-Object -First 1
    if (-not $existingCert) {
        $existingCert = New-SelfSignedCertificate -Type Custom -Subject $Publisher `
            -KeyUsage DigitalSignature -FriendlyName 'Roundly Local Dev Signing' `
            -CertStoreLocation 'Cert:\CurrentUser\My' `
            -TextExtension @('2.5.29.37={text}1.3.6.1.5.5.7.3.3', '2.5.29.19={text}')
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
        Write-Host "=== Packaging & signing $MsixPath with cert $SignCertThumbprint ==="
        & (Join-Path $repoRoot 'packaging\build_msix.ps1') -Arch x64 `
            -IdentityName $IdentityName `
            -Publisher $Publisher `
            -PublisherDisplayName $PublisherDisplayName `
            -WinAppRuntimeMinVersion $WinAppRuntimeMinVersion `
            -SignCertThumbprint $SignCertThumbprint
        if ($LASTEXITCODE -ne 0) { throw "build_msix.ps1 signing failed ($LASTEXITCODE)" }
    }

    if (-not (Test-Path $MsixPath)) {
        throw "MSIX package not found at $MsixPath"
    }
    $signature = Get-AuthenticodeSignature -LiteralPath $MsixPath
    if ($signature.Status -ne 'Valid') {
        throw "WACK requires a valid signed MSIX: $($signature.Status) $($signature.StatusMessage)"
    }

    $reportDir = Split-Path -Parent $ReportPath
    if ($reportDir -and -not (Test-Path $reportDir)) {
        New-Item -ItemType Directory -Force -Path $reportDir | Out-Null
    }

    Write-Host '=== Running Windows App Certification Kit (appcert.exe) ==='
    & $appcert reset | Out-Null
    & $appcert test -appxpackagepath $MsixPath -reportoutputpath $ReportPath
    $appcertExit = $LASTEXITCODE
    if (-not (Test-Path $ReportPath)) {
        throw "WACK report was not generated at $ReportPath (appcert exit=$appcertExit)"
    }

    [xml]$repXml = Get-Content -Path $ReportPath -Encoding UTF8
    $overall = $repXml.DocumentElement.GetAttribute('OVERALL_RESULT')
    Write-Host ("WACK OVERALL_RESULT={0} (report: {1})" -f $overall, $ReportPath)
    if ($overall -ne 'PASSED') {
        exit 1
    }
    exit 0
} finally {
    if ($addedToTrustedPeople -and -not [string]::IsNullOrWhiteSpace($SignCertThumbprint)) {
        $cleanupStore = New-Object System.Security.Cryptography.X509Certificates.X509Store('TrustedPeople', 'LocalMachine')
        $cleanupStore.Open('ReadWrite')
        try {
            $toRemove = $cleanupStore.Certificates.Find('FindByThumbprint', $SignCertThumbprint, $false)
            foreach ($cert in $toRemove) {
                $cleanupStore.Remove($cert)
            }
        } finally {
            $cleanupStore.Close()
        }
    }
}

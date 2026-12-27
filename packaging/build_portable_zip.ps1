param(
    [ValidateSet('x64', 'arm64')]
    [string]$Arch = 'x64',
    [string]$BuildDir = '',
    [string]$SettingsDir = '',
    [string]$OutputDir = '',
    [string]$Version = '',
    [switch]$SkipChecksums
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$dotnetPlatform = if ($Arch -eq 'arm64') { 'ARM64' } else { 'x64' }

$versionFile = Join-Path $repoRoot 'VERSION'
if (-not (Test-Path -LiteralPath $versionFile)) { throw "Release VERSION file is missing: $versionFile" }
$sourceVersion = (Get-Content -LiteralPath $versionFile -Raw).Trim()
if ($sourceVersion -notmatch '^\d+\.\d+\.\d+\.\d+$') { throw 'Release VERSION must contain four numeric components.' }
if ([string]::IsNullOrWhiteSpace($Version)) { $Version = $sourceVersion }
if ($Version -ne $sourceVersion) { throw "Package Version '$Version' does not match VERSION '$sourceVersion'." }
if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path $repoRoot ("build\${Arch}-release\bin")
}
if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $OutputDir = Join-Path $repoRoot 'packaging\out'
}

function Find-Dotnet10 {
    $rootDotnet = if ($env:DOTNET_ROOT) { Join-Path $env:DOTNET_ROOT 'dotnet.exe' } else { $null }
    $cmdDotnetObj = Get-Command dotnet.exe -ErrorAction SilentlyContinue
    $cmdDotnet = if ($cmdDotnetObj) { $cmdDotnetObj.Source } else { $null }
    $localDotnet = Join-Path $env:LOCALAPPDATA 'Microsoft\dotnet\dotnet.exe'
    $globalDotnet = Join-Path $env:ProgramFiles 'dotnet\dotnet.exe'
    foreach ($candidate in @($localDotnet, $rootDotnet, $cmdDotnet, $globalDotnet)) {
        if ($candidate -and (Test-Path $candidate)) {
            $sdks = & $candidate --list-sdks 2>$null
            if ($sdks -match '^10\.') {
                return $candidate
            }
        }
    }
    return $null
}

$dotnet = Find-Dotnet10
if ($dotnet) {
    $env:DOTNET_ROOT = Split-Path -Parent $dotnet
    $env:PATH = "$($env:DOTNET_ROOT);$env:PATH"
}

$settingsProj = Join-Path $repoRoot 'src\settings\Roundly.Settings.csproj'
$shaderHlsl   = Join-Path $repoRoot 'src\render\shaders\roundly_glass.hlsl'
$profilesJson = Join-Path $repoRoot 'profiles\win11_profiles.json'
$licenseFile  = Join-Path $repoRoot 'LICENSE'
$privacyFile  = Join-Path $repoRoot 'PRIVACY.md'
$readmeFile   = Join-Path $repoRoot 'README.md'

$portableStageDir = Join-Path $OutputDir ("portable_${Arch}")
$publishDir       = Join-Path $OutputDir ("publish_settings_${Arch}")
if ($Arch -eq 'x64') {
    $publishDir = Join-Path $OutputDir 'publish_settings'
}
$zipName = "Roundly_${Version}_${Arch}_portable.zip"
$zipPath = Join-Path $OutputDir $zipName

$requiredPayloads = @(
    @{ Name = 'roundlyd.exe';                 Source = (Join-Path $BuildDir 'roundlyd.exe') },
    @{ Name = 'RoundlyTAP.dll';               Source = (Join-Path $BuildDir 'RoundlyTAP.dll') },
    @{ Name = 'roundly_render.exe';           Source = (Join-Path $BuildDir 'roundly_render.exe') },
    @{ Name = 'roundly_render_core.dll';      Source = (Join-Path $BuildDir 'roundly_render_core.dll') },
    @{ Name = 'shaders\roundly_glass.hlsl';   Source = $shaderHlsl },
    @{ Name = 'profiles\win11_profiles.json'; Source = $profilesJson },
    @{ Name = 'LICENSE';                      Source = $licenseFile },
    @{ Name = 'PRIVACY.md';                   Source = $privacyFile },
    @{ Name = 'README.md';                    Source = $readmeFile }
)

Write-Host '=== Roundly Portable ZIP Packaging ==='
Write-Host "  Arch:       $Arch"
Write-Host "  Version:    $Version"
Write-Host "  BuildDir:   $BuildDir"
Write-Host "  StageDir:   $portableStageDir"
Write-Host "  Output ZIP: $zipPath"

New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null

$effectiveSettingsDir = $SettingsDir
if ([string]::IsNullOrWhiteSpace($effectiveSettingsDir)) {
    if (-not $dotnet) { throw '.NET 10 SDK not found for dotnet publish.' }
    if (-not (Test-Path $settingsProj)) { throw "Settings project not found: $settingsProj" }
    if (Test-Path $publishDir) {
        Remove-Item -Path $publishDir -Recurse -Force
    }
    Write-Host "=== Publishing WinUI 3 Settings (self-contained win-$Arch) ==="
    & $dotnet publish $settingsProj -c Release "-p:Platform=$dotnetPlatform" -r "win-$Arch" --self-contained true -p:PublishTrimmed=false -o $publishDir
    if ($LASTEXITCODE -ne 0) {
        throw "dotnet publish failed with exit code $LASTEXITCODE"
    }
    $effectiveSettingsDir = $publishDir
}

if (-not (Test-Path (Join-Path $effectiveSettingsDir 'Roundly.Settings.exe'))) {
    throw "Roundly.Settings.exe missing in $effectiveSettingsDir"
}

if (Test-Path $portableStageDir) {
    Remove-Item -Path $portableStageDir -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $portableStageDir | Out-Null

$allowedRids = @("win-$Arch", "win10-$Arch", 'win')
$srcRootNorm = (Resolve-Path $effectiveSettingsDir).Path.TrimEnd('\') + '\'
Get-ChildItem -Path $effectiveSettingsDir -Recurse -File | ForEach-Object {
    if ($_.Extension -ieq '.pdb') { return }
    $relPath = $_.FullName.Substring($srcRootNorm.Length)
    if ($relPath -match '^(?i)runtimes\\([^\\]+)\\') {
        $rid = $Matches[1].ToLowerInvariant()
        if ($allowedRids -notcontains $rid) {
            return
        }
    }
    $dstPath = Join-Path $portableStageDir $relPath
    $dstParent = Split-Path -Parent $dstPath
    if (-not (Test-Path $dstParent)) {
        New-Item -ItemType Directory -Force -Path $dstParent | Out-Null
    }
    Copy-Item -Force -Path $_.FullName -Destination $dstPath
}

# WinUI 3 dotnet publish (-o) omits *.xbf and Roundly.Settings.pri when EnableMsixTooling=false.
# Supplement only from a matching build output (supporting both IL and PublishReadyToRun R2R outputs).
$winUiBinDir = Join-Path $repoRoot "src\settings\bin\$dotnetPlatform\Release\net10.0-windows10.0.26100.0\win-$Arch"
$settingsAssembly = Join-Path $effectiveSettingsDir 'Roundly.Settings.dll'
$buildAssembly = Join-Path $winUiBinDir 'Roundly.Settings.dll'
$r2rAssembly = Join-Path $repoRoot "src\settings\obj\$dotnetPlatform\Release\net10.0-windows10.0.26100.0\win-$Arch\R2R\Roundly.Settings.dll"
$uiBuildMatches = $false
if ((Test-Path $settingsAssembly) -and (Test-Path $winUiBinDir)) {
    $pubHash = (Get-FileHash -LiteralPath $settingsAssembly -Algorithm SHA256).Hash
    if ((Test-Path $buildAssembly) -and ((Get-FileHash -LiteralPath $buildAssembly -Algorithm SHA256).Hash -eq $pubHash)) {
        $uiBuildMatches = $true
    } elseif ((Test-Path $r2rAssembly) -and ((Get-FileHash -LiteralPath $r2rAssembly -Algorithm SHA256).Hash -eq $pubHash)) {
        $uiBuildMatches = $true
    }
}
if (-not $uiBuildMatches) {
    Write-Warning 'WinUI build output does not match SettingsDir; no XAML/PRI files will be mixed into this package.'
}
if ($uiBuildMatches) {
    $winUiNorm = (Resolve-Path $winUiBinDir).Path.TrimEnd('\') + '\'
    Get-ChildItem -Path $winUiBinDir -Recurse -File | Where-Object {
        $_.Extension -ieq '.xbf' -or $_.Name -ieq 'Roundly.Settings.pri'
    } | ForEach-Object {
        $rel = $_.FullName.Substring($winUiNorm.Length)
        $dst = Join-Path $portableStageDir $rel
        $dstParent = Split-Path -Parent $dst
        if (-not (Test-Path $dstParent)) {
            New-Item -ItemType Directory -Force -Path $dstParent | Out-Null
        }
        Copy-Item -Force -Path $_.FullName -Destination $dst
    }
}

foreach ($requiredUiFile in @(
    'App.xbf',
    'MainWindow.xbf',
    'Roundly.Settings.pri',
    'Pages\AppearancePage.xbf',
    'Pages\BehaviorPage.xbf',
    'Pages\AppPage.xbf'
)) {
    if (-not (Test-Path (Join-Path $portableStageDir $requiredUiFile))) {
        throw "Required WinUI 3 compiled XAML/PRI asset missing in portable layout: $requiredUiFile"
    }
}

foreach ($p in $requiredPayloads) {
    if (-not (Test-Path $p.Source)) {
        throw "Required portable payload missing: $($p.Source)"
    }
    $dst = Join-Path $portableStageDir $p.Name
    $dstParent = Split-Path -Parent $dst
    if (-not (Test-Path $dstParent)) {
        New-Item -ItemType Directory -Force -Path $dstParent | Out-Null
    }
    Copy-Item -Force -Path $p.Source -Destination $dst
}

foreach ($lang in @('en-US', 'ru-RU')) {
    $srcResw = Join-Path $repoRoot "src\settings\Strings\$lang\Resources.resw"
    $dstResw = Join-Path $portableStageDir "Strings\$lang\Resources.resw"
    if (-not (Test-Path $srcResw)) {
        throw "Required localization file missing: $srcResw"
    }
    $dstReswDir = Split-Path -Parent $dstResw
    if (-not (Test-Path $dstReswDir)) {
        New-Item -ItemType Directory -Force -Path $dstReswDir | Out-Null
    }
    Copy-Item -Force -Path $srcResw -Destination $dstResw
}

# Remove and verify 0 PDB files in staged portable tree
Get-ChildItem -Path $portableStageDir -Recurse -Filter '*.pdb' -ErrorAction SilentlyContinue | Remove-Item -Force
$remainingPdbs = @(Get-ChildItem -Path $portableStageDir -Recurse -Filter '*.pdb' -ErrorAction SilentlyContinue)
if ($remainingPdbs.Count -gt 0) {
    throw "Unexpected PDB files found in portable staging directory: $($remainingPdbs.Count)"
}

if (Test-Path $zipPath) {
    Remove-Item -Force $zipPath
}

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory(
    $portableStageDir,
    $zipPath,
    [System.IO.Compression.CompressionLevel]::Optimal,
    $false)

if (-not (Test-Path $zipPath) -or ((Get-Item $zipPath).Length -le 0)) {
    throw "Portable ZIP missing or empty: $zipPath"
}

$zipArchive = [System.IO.Compression.ZipFile]::OpenRead($zipPath)
try {
    $pdbEntries = @($zipArchive.Entries | Where-Object { $_.FullName -match '(?i)\.pdb$' })
    if ($pdbEntries.Count -gt 0) {
        throw "Portable ZIP must contain 0 PDB entries, found $($pdbEntries.Count)"
    }
    $normalizedEntryMap = @{}
    foreach ($entry in $zipArchive.Entries) {
        $normName = ($entry.FullName -replace '\\', '/').ToLowerInvariant()
        $normalizedEntryMap[$normName] = $entry
    }
    foreach ($reqRuntime in @(
        'roundlyd.exe',
        'roundly_render.exe',
        'roundly_render_core.dll',
        'roundlytap.dll',
        'roundly.settings.exe',
        'profiles/win11_profiles.json',
        'shaders/roundly_glass.hlsl'
    )) {
        if (-not $normalizedEntryMap.ContainsKey($reqRuntime) -or $normalizedEntryMap[$reqRuntime].Length -le 0) {
            throw "Portable ZIP is missing required runtime artifact or entry is empty: $reqRuntime"
        }
    }
    foreach ($doc in @(
        @{ Name = 'LICENSE'; Source = $licenseFile },
        @{ Name = 'PRIVACY.md'; Source = $privacyFile },
        @{ Name = 'README.md'; Source = $readmeFile }
    )) {
        $entry = $zipArchive.GetEntry($doc.Name)
        if (-not $entry) { throw "Portable ZIP is missing required document: $($doc.Name)" }
        $entryStream = $entry.Open()
        $sha = [System.Security.Cryptography.SHA256]::Create()
        try {
            $entryHash = [Convert]::ToHexString($sha.ComputeHash($entryStream))
        } finally {
            $entryStream.Dispose()
            $sha.Dispose()
        }
        $sourceHash = (Get-FileHash -LiteralPath $doc.Source -Algorithm SHA256).Hash
        if ($entryHash -ne $sourceHash) { throw "Portable ZIP document differs from repository source: $($doc.Name)" }
    }
    $entryCount = $zipArchive.Entries.Count
} finally {
    $zipArchive.Dispose()
}

$zipSize = (Get-Item $zipPath).Length
Write-Host "Portable ZIP created: $zipPath ($zipSize bytes, $entryCount entries, 0 PDBs)"

if (-not $SkipChecksums) {
    $artifactFiles = @(Get-ChildItem -Path $OutputDir -File | Where-Object {
        $_.Name -match '^Roundly_.*\.(zip|msix|appxsym)$'
    } | Sort-Object -Property Name)

    if ($artifactFiles.Count -gt 0) {
        $sumLines = New-Object System.Collections.Generic.List[string]
        foreach ($af in $artifactFiles) {
            $hashHex = (Get-FileHash -Path $af.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
            $sumLines.Add("$hashHex  $($af.Name)")
        }
        $sumsPath = Join-Path $OutputDir 'SHA256SUMS.txt'
        $sumsBody = ($sumLines -join "`n") + "`n"
        $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
        [System.IO.File]::WriteAllText($sumsPath, $sumsBody, $utf8NoBom)

        # Verify written SHA256SUMS.txt matches artifacts on disk
        $writtenLines = @([System.IO.File]::ReadAllLines($sumsPath) | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
        if ($writtenLines.Count -ne $artifactFiles.Count) {
            throw "SHA256SUMS.txt entry count mismatch: expected $($artifactFiles.Count), got $($writtenLines.Count)"
        }
        foreach ($line in $writtenLines) {
            if ($line -notmatch '^([0-9a-f]{64})  (.+)$') {
                throw "Malformed SHA256SUMS.txt line: $line"
            }
            $expectedHash = $Matches[1]
            $targetFile = Join-Path $OutputDir $Matches[2]
            if (-not (Test-Path -LiteralPath $targetFile)) {
                throw "SHA256SUMS.txt references missing file: $targetFile"
            }
            $actualHash = (Get-FileHash -LiteralPath $targetFile -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($actualHash -ne $expectedHash) {
                throw "SHA256SUMS.txt verification failed for $($Matches[2]): expected $expectedHash, got $actualHash"
            }
        }
        Write-Host "SHA256SUMS updated and verified: $sumsPath ($($artifactFiles.Count) file(s))"
    }
}
param(
    [ValidateSet('x64', 'arm64')]
    [string]$Arch = 'x64',
    [string]$BuildDir = '',
    [string]$SettingsDir = '',
    [string]$OutputDir = '',
    [string]$Version = '',
    [string]$IdentityName = 'Roundly.TaskbarGlass',
    [string]$Publisher = 'CN=Roundly',
    [string]$PublisherDisplayName = 'Roundly',
    [string]$WinAppRuntimeMinVersion = '2.7.2.0',
    [string]$SignCertThumbprint = '',
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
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

$manifestTemplate = Join-Path $PSScriptRoot 'AppxManifest.xml'
$profilesJson     = Join-Path $repoRoot 'profiles\win11_profiles.json'
$licenseFile      = Join-Path $repoRoot 'LICENSE'
$privacyFile      = Join-Path $repoRoot 'PRIVACY.md'
$readmeFile       = Join-Path $repoRoot 'README.md'
$shaderHlsl       = Join-Path $repoRoot 'src\render\shaders\roundly_glass.hlsl'
$settingsProj     = Join-Path $repoRoot 'src\settings\Roundly.Settings.csproj'
$assetsSrcDir     = Join-Path $repoRoot 'assets'

if (-not (Test-Path $manifestTemplate)) {
    throw "AppxManifest.xml not found at $manifestTemplate"
}
[xml]$settingsProjectXml = Get-Content -Path $settingsProj -Raw
$sdkPackage = $settingsProjectXml.Project.ItemGroup.PackageReference | Where-Object { $_.Include -eq 'Microsoft.WindowsAppSDK' }
if (-not $sdkPackage) { throw 'Microsoft.WindowsAppSDK PackageReference is missing.' }
$sdkRuntimeVersion = ([version]$sdkPackage.Version).ToString(3) + '.0'
if ($WinAppRuntimeMinVersion -ne $sdkRuntimeVersion) {
    throw "WinAppRuntimeMinVersion must match Microsoft.WindowsAppSDK $($sdkPackage.Version): expected $sdkRuntimeVersion, got $WinAppRuntimeMinVersion"
}

# Validate AppxManifest.xml structure and required capabilities before calling makeappx
[xml]$xml = Get-Content -Path $manifestTemplate -Encoding UTF8
$ns = New-Object System.Xml.XmlNamespaceManager($xml.NameTable)
$ns.AddNamespace('m', 'http://schemas.microsoft.com/appx/manifest/foundation/windows10')
$ns.AddNamespace('uap', 'http://schemas.microsoft.com/appx/manifest/uap/windows10')
$ns.AddNamespace('uap11', 'http://schemas.microsoft.com/appx/manifest/uap/windows10/11')
$ns.AddNamespace('rescap', 'http://schemas.microsoft.com/appx/manifest/foundation/windows10/restrictedcapabilities')
$ns.AddNamespace('desktop', 'http://schemas.microsoft.com/appx/manifest/desktop/windows10')

$templateId   = $xml.SelectSingleNode('/m:Package/m:Identity', $ns)
$capNode      = $xml.SelectSingleNode('//rescap:Capability[@Name="runFullTrust"]', $ns)
$wgcCapNode   = $xml.SelectSingleNode('//uap11:Capability[@Name="graphicsCaptureWithoutBorder"]', $ns)
$visNode      = $xml.SelectSingleNode('//uap:VisualElements', $ns)
$startupNode  = $xml.SelectSingleNode('//desktop:StartupTask', $ns)
$winAppDep    = $xml.SelectSingleNode('//m:PackageDependency[@Name="Microsoft.WindowsAppRuntime.2"]', $ns)
$tdfNode      = $xml.SelectSingleNode('//m:TargetDeviceFamily[@Name="Windows.Desktop"]', $ns)
$primaryRes   = $xml.SelectSingleNode('/m:Package/m:Resources/m:Resource[1]', $ns)

if (-not $templateId -or $templateId.GetAttribute('Version') -ne $sourceVersion) {
    throw "AppxManifest.xml template Identity Version does not match VERSION '$sourceVersion'."
}
if (-not $capNode)     { throw 'AppxManifest.xml missing rescap:Capability Name="runFullTrust"' }
if (-not $wgcCapNode)  { throw 'AppxManifest.xml missing uap11:Capability Name="graphicsCaptureWithoutBorder"' }
if (-not $visNode)     { throw 'AppxManifest.xml missing uap:VisualElements' }
if (-not $startupNode) { throw 'AppxManifest.xml missing desktop:StartupTask' }
if (-not $winAppDep)   { throw 'AppxManifest.xml missing m:PackageDependency Microsoft.WindowsAppRuntime.2' }
if (-not $tdfNode -or $tdfNode.GetAttribute('MinVersion') -ne '10.0.26100.0' -or $tdfNode.GetAttribute('MaxVersionTested') -ne '10.0.26100.0') {
    throw 'AppxManifest.xml TargetDeviceFamily MinVersion and MaxVersionTested must both be 10.0.26100.0'
}
if (-not $primaryRes -or $primaryRes.GetAttribute('Language') -ne 'en-US') {
    throw 'AppxManifest.xml primary <Resource Language="en-US" /> must come first'
}

# Locate Windows 10/11 SDK tools (x64 host binaries)
function Find-WindowsSdkTool([string]$toolName) {
    $kitsRoot = 'C:\Program Files (x86)\Windows Kits\10\bin'
    if (Test-Path $kitsRoot) {
        $verDirs = Get-ChildItem -Path $kitsRoot -Directory -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -match '^\d+\.\d+\.\d+\.\d+$' } |
            Sort-Object { [version]$_.Name } -Descending
        foreach ($v in $verDirs) {
            $candidate = Join-Path $v.FullName "x64\$toolName"
            if (Test-Path $candidate) {
                return $candidate
            }
        }
    }
    $cmd = Get-Command $toolName -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    return $null
}

function Find-Dotnet10 {
    $rootDotnet = if ($env:DOTNET_ROOT) { Join-Path $env:DOTNET_ROOT 'dotnet.exe' } else { $null }
    $cmdDotnetObj = Get-Command dotnet.exe -ErrorAction SilentlyContinue
    $cmdDotnet = if ($cmdDotnetObj) { $cmdDotnetObj.Source } else { $null }
    $localDotnet = Join-Path $env:LOCALAPPDATA 'Microsoft\dotnet\dotnet.exe'
    $globalDotnet = 'C:\Program Files\dotnet\dotnet.exe'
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

$makeappx = Find-WindowsSdkTool 'makeappx.exe'
$makepri  = Find-WindowsSdkTool 'makepri.exe'
$signtool = Find-WindowsSdkTool 'signtool.exe'
$dotnet   = Find-Dotnet10

if ($dotnet) {
    $env:DOTNET_ROOT = Split-Path -Parent $dotnet
    $env:PATH = "$($env:DOTNET_ROOT);$env:PATH"
}

$dotnetPlatform = if ($Arch -eq 'arm64') { 'ARM64' } else { 'x64' }
$stageDir    = Join-Path $OutputDir ("layout_${Arch}")
if ($Arch -eq 'x64') {
    # Keep default layout path compatibility while supporting -Arch arm64 side by side
    $stageDir = Join-Path $OutputDir 'layout'
}
$publishDir  = Join-Path $OutputDir ("publish_settings_${Arch}")
if ($Arch -eq 'x64') {
    $publishDir = Join-Path $OutputDir 'publish_settings'
}
$priCfgPath  = Join-Path $OutputDir ("priconfig_${Arch}.xml")
$msixPath    = Join-Path $OutputDir ("Roundly_${Arch}.msix")
$symbolsDir  = Join-Path $OutputDir ("symbols_${Arch}")
$appxsymPath = Join-Path $OutputDir ("Roundly_${Arch}.appxsym")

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

$requiredAssets = @(
    'StoreLogo.png',
    'Square44x44Logo.png',
    'Square44x44Logo.targetsize-48_altform-unplated.png',
    'SmallTile.png',
    'Square150x150Logo.png',
    'Wide310x150Logo.png',
    'SplashScreen.png'
)

Write-Host '=== Roundly MSIX Packaging ==='
Write-Host "  Manifest:    $manifestTemplate (OK: runFullTrust, graphicsCaptureWithoutBorder, uap:VisualElements, StartupTask, WindowsAppRuntime.2 [$WinAppRuntimeMinVersion], 26100, en-US primary)"
Write-Host "  Arch:        $Arch"
Write-Host "  Version:     $Version"
Write-Host "  Identity:    $IdentityName"
Write-Host "  Publisher:   $Publisher ($PublisherDisplayName)"
Write-Host "  dotnet 10:   $(if ($dotnet) { $dotnet } else { '<NOT FOUND>' })"
Write-Host "  makepri:     $(if ($makepri) { $makepri } else { '<NOT FOUND>' })"
Write-Host "  makeappx:    $(if ($makeappx) { $makeappx } else { '<NOT FOUND>' })"
Write-Host "  BuildDir:    $BuildDir"
Write-Host "  SettingsDir: $(if ($SettingsDir) { $SettingsDir } else { "<publish self-contained -> $publishDir>" })"
Write-Host "  StageDir:    $stageDir"
Write-Host "  Output MSIX: $msixPath"
Write-Host "  Output SYM:  $appxsymPath"

if ($DryRun) {
    Write-Host '--- [DryRun] Payload check ---'
    $allOk = $true
    foreach ($p in $requiredPayloads) {
        $exists = Test-Path $p.Source
        if (-not $exists) { $allOk = $false }
        Write-Host ("  [{0}] {1} <- {2}" -f ($(if ($exists) { 'FOUND' } else { 'MISSING' }), $p.Name, $p.Source))
    }
    foreach ($asset in $requiredAssets) {
        $assetPath = Join-Path $assetsSrcDir $asset
        $exists = Test-Path $assetPath
        if (-not $exists) { $allOk = $false }
        Write-Host ("  [{0}] Assets\{1} <- {2}" -f ($(if ($exists) { 'FOUND' } else { 'MISSING' }), $asset, $assetPath))
    }
    Write-Host '--- [DryRun] Planned commands ---'
    Write-Host "  dotnet publish `"$settingsProj`" -c Release -p:Platform=$dotnetPlatform -r win-$Arch --self-contained true -p:PublishTrimmed=false -o `"$publishDir`""
    Write-Host "  `"$(if ($makepri) { $makepri } else { 'makepri.exe' })`" createconfig /cf `"$priCfgPath`" /dq en-US_scale-100 /o"
    Write-Host "  `"$(if ($makepri) { $makepri } else { 'makepri.exe' })`" new /pr `"$stageDir`" /cf `"$priCfgPath`" /mn `"$stageDir\AppxManifest.xml`" /in `"$IdentityName`" /of `"$stageDir\resources.pri`" /o"
    Write-Host "  `"$(if ($makeappx) { $makeappx } else { 'makeappx.exe' })`" pack /d `"$stageDir`" /p `"$msixPath`" /o"
    Write-Host "  archive .pdb symbols -> `"$appxsymPath`""
    if (-not [string]::IsNullOrWhiteSpace($SignCertThumbprint)) {
        $signDisplay = if ($signtool) { "`"$signtool`"" } else { 'signtool.exe' }
        Write-Host "  $signDisplay sign /fd SHA256 /sha1 $SignCertThumbprint `"$msixPath`""
    }
    if (-not $allOk -or -not $makepri -or -not $makeappx) {
        throw 'DryRun validation found missing required payloads or SDK tools.'
    }
    Write-Host '[DryRun] Validation succeeded.'
    exit 0
}

if (-not $makeappx) { throw 'makeappx.exe not found in Windows Kits 10 SDK.' }
if (-not $makepri)  { throw 'makepri.exe not found in Windows Kits 10 SDK.' }

New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null

# Publish WinUI 3 Settings self-contained for target architecture unless caller supplied -SettingsDir
$effectiveSettingsDir = $SettingsDir
if ([string]::IsNullOrWhiteSpace($effectiveSettingsDir)) {
    if (-not $dotnet) { throw '.NET 10 SDK not found for dotnet publish.' }
    if (-not (Test-Path $settingsProj)) { throw "Settings project not found: $settingsProj" }
    if (Test-Path $publishDir) {
        Remove-Item -Path $publishDir -Recurse -Force
    }
    Write-Host "=== Publishing WinUI 3 Settings (self-contained win-$Arch) ==="
    & $dotnet publish $settingsProj -c Release -p:Platform=$dotnetPlatform -r "win-$Arch" --self-contained true -p:PublishTrimmed=false -o $publishDir
    if ($LASTEXITCODE -ne 0) {
        throw "dotnet publish failed with exit code $LASTEXITCODE"
    }
    $effectiveSettingsDir = $publishDir
}

if (-not (Test-Path (Join-Path $effectiveSettingsDir 'Roundly.Settings.exe'))) {
    throw "Roundly.Settings.exe missing in $effectiveSettingsDir"
}

if (Test-Path $stageDir) {
    Remove-Item -Path $stageDir -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $stageDir | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $stageDir 'Assets') | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $stageDir 'profiles') | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $stageDir 'shaders') | Out-Null

# Copy Settings files excluding *.pdb and non-target runtime subfolders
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
    $dstPath = Join-Path $stageDir $relPath
    $dstParent = Split-Path -Parent $dstPath
    if (-not (Test-Path $dstParent)) {
        New-Item -ItemType Directory -Force -Path $dstParent | Out-Null
    }
    Copy-Item -Force -Path $_.FullName -Destination $dstPath
}

# WinUI 3 dotnet publish (-o) omits *.xbf when EnableMsixTooling=false; supplement only
# from the build output matching this publish set (supporting both IL and PublishReadyToRun R2R outputs).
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
        $dst = Join-Path $stageDir $rel
        $dstParent = Split-Path -Parent $dst
        if (-not (Test-Path $dstParent)) {
            New-Item -ItemType Directory -Force -Path $dstParent | Out-Null
        }
        Copy-Item -Force -Path $_.FullName -Destination $dst
    }
}

foreach ($requiredXbf in @(
    'App.xbf',
    'MainWindow.xbf',
    'Pages\AppearancePage.xbf',
    'Pages\BehaviorPage.xbf',
    'Pages\AppPage.xbf'
)) {
    if (-not (Test-Path (Join-Path $stageDir $requiredXbf))) {
        throw "Required WinUI 3 compiled XBF missing in MSIX layout: $requiredXbf"
    }
}

# Copy native payloads, shader, and profiles
foreach ($p in $requiredPayloads) {
    if (-not (Test-Path $p.Source)) {
        throw "Required payload missing: $($p.Source)"
    }
    $dest = Join-Path $stageDir $p.Name
    $destDir = Split-Path -Parent $dest
    New-Item -ItemType Directory -Force -Path $destDir | Out-Null
    Copy-Item -Force -Path $p.Source -Destination $dest
}

# Copy branded Store visual assets
foreach ($asset in $requiredAssets) {
    $srcPng = Join-Path $assetsSrcDir $asset
    if (-not (Test-Path $srcPng)) {
        throw "Required PNG asset missing in assets/: $srcPng"
    }
    Copy-Item -Force -Path $srcPng -Destination (Join-Path $stageDir "Assets\$asset")
}

# Double-check zero *.pdb files anywhere in layout
Get-ChildItem -Path $stageDir -Recurse -Filter '*.pdb' -ErrorAction SilentlyContinue | Remove-Item -Force

# Ensure multi-locale .resw sources are staged and remove any stale Roundly.Settings.pri to avoid PRI collision
foreach ($lang in @('en-US', 'ru-RU')) {
    $srcResw = Join-Path $repoRoot "src\settings\Strings\$lang\Resources.resw"
    $dstResw = Join-Path $stageDir "Strings\$lang\Resources.resw"
    if (-not (Test-Path $dstResw)) {
        if (-not (Test-Path $srcResw)) {
            throw "Required localization file missing: $srcResw"
        }
        $dstReswDir = Split-Path -Parent $dstResw
        if (-not (Test-Path $dstReswDir)) {
            New-Item -ItemType Directory -Force -Path $dstReswDir | Out-Null
        }
        Copy-Item -Force -Path $srcResw -Destination $dstResw
    }
}
$staleSettingsPri = Join-Path $stageDir 'Roundly.Settings.pri'
if (Test-Path $staleSettingsPri) {
    Remove-Item -LiteralPath $staleSettingsPri -Force
}

# Write parameterized AppxManifest.xml
$identityNode = $xml.SelectSingleNode('/m:Package/m:Identity', $ns)
$identityNode.SetAttribute('Name', $IdentityName)
$identityNode.SetAttribute('Version', $Version)
$identityNode.SetAttribute('Publisher', $Publisher)
$identityNode.SetAttribute('ProcessorArchitecture', $Arch)
$pubDisplayNode = $xml.SelectSingleNode('/m:Package/m:Properties/m:PublisherDisplayName', $ns)
if ($pubDisplayNode) {
    $pubDisplayNode.InnerText = $PublisherDisplayName
}
$winAppDep.SetAttribute('MinVersion', $WinAppRuntimeMinVersion)
$stageManifest = Join-Path $stageDir 'AppxManifest.xml'
$xml.Save($stageManifest)

# Generate unified multi-locale resources.pri into $stageDir
Get-ChildItem -Path $stageDir -Filter 'resources*.pri' -ErrorAction SilentlyContinue | Remove-Item -Force
$existingPri = Join-Path $stageDir 'resources.pri'
Write-Host '=== Running makepri.exe ==='
& $makepri createconfig /cf $priCfgPath /dq en-US_scale-100 /o
if ($LASTEXITCODE -ne 0) {
    throw "makepri.exe createconfig failed with exit code $LASTEXITCODE"
}
# Keep all language qualifiers (en-US + ru-RU) inside a single unified resources.pri for single-MSIX installs
[xml]$priCfgXml = Get-Content -Path $priCfgPath -Raw
$langAutoNodes = $priCfgXml.SelectNodes("//autoResourcePackage[@qualifier='Language']")
foreach ($node in @($langAutoNodes)) {
    [void]$node.ParentNode.RemoveChild($node)
}
$priCfgXml.Save($priCfgPath)

& $makepri new /pr $stageDir /cf $priCfgPath /mn $stageManifest /in $IdentityName /of $existingPri /o
if ($LASTEXITCODE -ne 0) {
    throw "makepri.exe new failed with exit code $LASTEXITCODE"
}

$priDumpTemp = Join-Path $OutputDir 'pri_dump_verify.xml'
try {
    & $makepri dump /if $existingPri /of $priDumpTemp /o
    if ($LASTEXITCODE -ne 0) {
        throw "makepri.exe dump failed with exit code $LASTEXITCODE"
    }
    $priDumpXml = Get-Content -Path $priDumpTemp -Raw
    if ($priDumpXml -notmatch '(?i)en-US' -or $priDumpXml -notmatch '(?i)ru-RU') {
        throw "Multi-locale verification failed: resources.pri must contain both en-US and ru-RU candidates."
    }
    Write-Host 'Verified multi-locale candidates (en-US + ru-RU) in resources.pri'
} finally {
    if (Test-Path $priDumpTemp) {
        Remove-Item -Force $priDumpTemp -ErrorAction SilentlyContinue
    }
}

Write-Host '=== Running makeappx.exe ==='
& $makeappx pack /d $stageDir /p $msixPath /o
if ($LASTEXITCODE -ne 0) {
    throw "makeappx.exe failed with exit code $LASTEXITCODE"
}
if (-not (Test-Path $msixPath) -or ((Get-Item $msixPath).Length -le 0)) {
    throw "MSIX output file missing or empty: $msixPath"
}

# Verify shipped legal documents byte-for-byte and the release runtime dependency.
Add-Type -AssemblyName System.IO.Compression.FileSystem
$msixCheck = [System.IO.Compression.ZipFile]::OpenRead($msixPath)
try {
    foreach ($doc in @(
        @{ Name = 'LICENSE'; Source = $licenseFile },
        @{ Name = 'PRIVACY.md'; Source = $privacyFile },
        @{ Name = 'README.md'; Source = $readmeFile }
    )) {
        $entry = $msixCheck.GetEntry($doc.Name)
        if (-not $entry) { throw "MSIX is missing required document: $($doc.Name)" }
        $entryStream = $entry.Open()
        $sha = [System.Security.Cryptography.SHA256]::Create()
        try {
            $entryHash = [Convert]::ToHexString($sha.ComputeHash($entryStream))
        } finally {
            $entryStream.Dispose()
            $sha.Dispose()
        }
        $sourceHash = (Get-FileHash -LiteralPath $doc.Source -Algorithm SHA256).Hash
        if ($entryHash -ne $sourceHash) { throw "MSIX document differs from repository source: $($doc.Name)" }
    }
    $manifestEntry = $msixCheck.GetEntry('AppxManifest.xml')
    if (-not $manifestEntry) { throw 'MSIX is missing AppxManifest.xml' }
    $manifestReader = [System.IO.StreamReader]::new($manifestEntry.Open())
    try { $packedManifestText = $manifestReader.ReadToEnd() } finally { $manifestReader.Dispose() }
    [xml]$packedManifest = $packedManifestText
    $packedNs = New-Object System.Xml.XmlNamespaceManager($packedManifest.NameTable)
    $packedNs.AddNamespace('m', 'http://schemas.microsoft.com/appx/manifest/foundation/windows10')
    $packedNs.AddNamespace('uap11', 'http://schemas.microsoft.com/appx/manifest/uap/windows10/11')
    $packedNs.AddNamespace('rescap', 'http://schemas.microsoft.com/appx/manifest/foundation/windows10/restrictedcapabilities')
    $packedIdentity = $packedManifest.SelectSingleNode('/m:Package/m:Identity', $packedNs)
    if (-not $packedIdentity -or $packedIdentity.GetAttribute('Version') -ne $Version) {
        throw "Packed MSIX Identity Version must be $Version"
    }
    if (-not $packedManifest.SelectSingleNode('//rescap:Capability[@Name="runFullTrust"]', $packedNs)) {
        throw 'Packed MSIX AppxManifest.xml missing rescap:Capability Name="runFullTrust"'
    }
    if (-not $packedManifest.SelectSingleNode('//uap11:Capability[@Name="graphicsCaptureWithoutBorder"]', $packedNs)) {
        throw 'Packed MSIX AppxManifest.xml missing uap11:Capability Name="graphicsCaptureWithoutBorder"'
    }
    $packedDependency = $packedManifest.SelectSingleNode('//m:PackageDependency[@Name="Microsoft.WindowsAppRuntime.2"]', $packedNs)
    if (-not $packedDependency -or $packedDependency.GetAttribute('MinVersion') -ne $WinAppRuntimeMinVersion) {
        throw "Packed MSIX WindowsAppRuntime.2 dependency must be $WinAppRuntimeMinVersion"
    }
} finally {
    $msixCheck.Dispose()
}
Write-Host 'Verified MSIX documents, manifest capabilities, dependency, and payload completeness'

# Package PDB symbols separately into .appxsym (for Partner Center upload) without touching MSIX layout
if (Test-Path $symbolsDir) {
    Remove-Item -Path $symbolsDir -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $symbolsDir | Out-Null

$nativePdbCandidates = @(
    (Join-Path $repoRoot ("build\${Arch}-release\src\daemon\roundlyd.pdb")),
    (Join-Path $repoRoot ("build\${Arch}-release\src\tap\RoundlyTAP.pdb")),
    (Join-Path $repoRoot ("build\${Arch}-release\src\render\roundly_render.pdb")),
    (Join-Path $repoRoot ("build\${Arch}-release\src\render\roundly_render_core.pdb")),
    (Join-Path $effectiveSettingsDir 'Roundly.Settings.pdb')
)
foreach ($pdb in $nativePdbCandidates) {
    if (Test-Path $pdb) {
        Copy-Item -Force -Path $pdb -Destination (Join-Path $symbolsDir (Split-Path -Leaf $pdb))
    }
}
$collectedPdbs = @(Get-ChildItem -Path $symbolsDir -Filter '*.pdb')
if ($collectedPdbs.Count -eq 0) {
    throw "No .pdb symbol files found to create $appxsymPath"
}
if (Test-Path $appxsymPath) {
    Remove-Item -Force $appxsymPath
}
Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory($symbolsDir, $appxsymPath, [System.IO.Compression.CompressionLevel]::Optimal, $false)
if (-not (Test-Path $appxsymPath) -or ((Get-Item $appxsymPath).Length -le 0)) {
    throw "Symbol package missing or empty: $appxsymPath"
}

if (-not [string]::IsNullOrWhiteSpace($SignCertThumbprint)) {
    if (-not $signtool) { throw 'signtool.exe not found in Windows Kits 10 SDK.' }
    Write-Host '=== Signing MSIX ==='
    & $signtool sign /fd SHA256 /sha1 $SignCertThumbprint $msixPath
    if ($LASTEXITCODE -ne 0) {
        throw "signtool.exe failed with exit code $LASTEXITCODE"
    }
    $signature = Get-AuthenticodeSignature -LiteralPath $msixPath
    if ($signature.Status -ne 'Valid') {
        throw "MSIX signature is not valid: $($signature.Status) $($signature.StatusMessage)"
    }
    Write-Host 'Verified MSIX Authenticode signature'
} else {
    Write-Warning 'MSIX is unsigned. It is a build artifact, not an installable release package.'
}

$msixSize = (Get-Item $msixPath).Length
$symSize  = (Get-Item $appxsymPath).Length
Write-Host "MSIX package created: $msixPath ($msixSize bytes)"
Write-Host "Symbol archive created: $appxsymPath ($symSize bytes, $($collectedPdbs.Count) PDB files)"

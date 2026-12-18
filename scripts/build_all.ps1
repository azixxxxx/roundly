param(
    [ValidateSet('x64', 'arm64')]
    [string]$Arch = 'x64',
    [switch]$RunTests,
    [switch]$AllowWarp,
    [switch]$SelfTest
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$dotnetPlatform = if ($Arch -eq 'arm64') { 'ARM64' } else { 'x64' }

function Get-SettingsReleaseDirectory {
    param(
        [string]$BaseDirectory,
        [string]$ExecutableName,
        [string]$Architecture
    )
    if (-not (Test-Path -LiteralPath $BaseDirectory)) { return $null }
    $candidates = @(
        (Join-Path $BaseDirectory "win-$Architecture"),
        $BaseDirectory
    )
    $ridDirectories = @(Get-ChildItem -LiteralPath $BaseDirectory -Directory -Filter 'win-*' -ErrorAction SilentlyContinue |
        Sort-Object Name)
    foreach ($dir in $ridDirectories) { $candidates += $dir.FullName }
    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath (Join-Path $candidate $ExecutableName)) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }
    return $null
}

function Test-VisualStudioToolset {
    param([string]$InstallPath, [string]$Architecture)
    $vcvars = Join-Path $InstallPath 'VC\Auxiliary\Build\vcvarsall.bat'
    if (-not (Test-Path -LiteralPath $vcvars)) { return $false }
    $target = if ($Architecture -eq 'arm64') { 'arm64' } else { 'x64' }
    $toolsRoot = Join-Path $InstallPath 'VC\Tools\MSVC'
    if (-not (Test-Path -LiteralPath $toolsRoot)) { return $false }
    foreach ($tool in @('cl.exe', 'link.exe')) {
        $found = Get-ChildItem -LiteralPath $toolsRoot -Filter $tool -Recurse -File -ErrorAction SilentlyContinue |
            Where-Object { $_.FullName -match "\\bin\\Host[^\\]+\\$target\\$([regex]::Escape($tool))$" }
        if (-not $found) { return $false }
    }
    $sdkBin = Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\bin"
    $rc = if (Test-Path -LiteralPath $sdkBin) {
        Get-ChildItem -LiteralPath $sdkBin -Recurse -Filter 'rc.exe' -File -ErrorAction SilentlyContinue |
            Where-Object { $_.FullName -match "\\$target\\rc\.exe$" } | Select-Object -First 1
    } else { $null }
    if (-not $rc) { return $false }
    return $true
}

function Find-VisualStudioInstall {
    param([string]$Architecture = 'x64')
    $vswhereCandidates = @(
        (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'),
        (Join-Path $env:ProgramFiles 'Microsoft Visual Studio\Installer\vswhere.exe')
    )
    $requiredComponents = @('Microsoft.VisualStudio.Component.VC.Tools.x86.x64')
    if ($Architecture -eq 'arm64') { $requiredComponents += 'Microsoft.VisualStudio.Component.VC.Tools.ARM64' }
    foreach ($vswhere in $vswhereCandidates) {
        if ($vswhere -and (Test-Path -LiteralPath $vswhere)) {
            $vswhereArgs = @('-products', '*', '-property', 'installationPath')
            foreach ($component in $requiredComponents) { $vswhereArgs += @('-requires', $component) }
            $paths = @(& $vswhere @vswhereArgs 2>$null | Where-Object { $_ -and (Test-Path -LiteralPath $_) })
            foreach ($path in $paths) {
                if (Test-VisualStudioToolset -InstallPath $path.Trim() -Architecture $Architecture) {
                    return $path.Trim()
                }
            }
        }
    }

    $roots = @(${env:ProgramFiles(x86)}, $env:ProgramFiles) | Where-Object { $_ }
    $years = @('2022', '18', '2025')
    $editions = @('BuildTools', 'Enterprise', 'Professional', 'Community')
    foreach ($base in $roots) {
        foreach ($yr in $years) {
            foreach ($ed in $editions) {
                $cand = Join-Path $base "Microsoft Visual Studio\$yr\$ed"
                if (Test-VisualStudioToolset -InstallPath $cand -Architecture $Architecture) {
                    return $cand
                }
            }
        }
    }
    return $null
}

function Test-ReleaseMetadata {
    $versionPath = Join-Path $root 'VERSION'
    if (-not (Test-Path -LiteralPath $versionPath)) { throw 'Release metadata check: VERSION is missing.' }
    $version = (Get-Content -LiteralPath $versionPath -Raw).Trim()
    if ($version -notmatch '^\d+\.\d+\.\d+\.\d+$') { throw 'Release metadata check: VERSION must contain four numeric components.' }
    [xml]$manifest = Get-Content -LiteralPath (Join-Path $root 'src\settings\app.manifest') -Raw
    $manifestVersion = $manifest.assembly.assemblyIdentity.version
    if ($manifestVersion -ne $version) { throw "Release metadata check: app.manifest version '$manifestVersion' does not match VERSION '$version'." }
    $projectText = Get-Content -LiteralPath (Join-Path $root 'src\settings\Roundly.Settings.csproj') -Raw
    if ($projectText -notmatch '<AssemblyVersion>\$\(_RoundlyVersion\)</AssemblyVersion>') {
        throw 'Release metadata check: Settings AssemblyVersion must derive from VERSION.'
    }
    foreach ($packagingScript in 'build_msix.ps1', 'build_portable_zip.ps1') {
        $text = Get-Content -LiteralPath (Join-Path $root "packaging\$packagingScript") -Raw
        if ($text -notmatch 'does not match VERSION' -or $text -match '\$Version\s*=\s*[''"]1\.0\.0\.0') {
            throw "Release metadata check: $packagingScript must reject a missing or mismatched VERSION."
        }
    }
    return $version
}

function Test-TrackedPrivatePaths {
    $files = @(& git -C $root ls-files) | Where-Object {
        $_ -match '\.(md|yml|yaml|ps1)$' -and $_ -notmatch '^tests/'
    }
    foreach ($relative in $files) {
        $fullPath = Join-Path $root $relative
        if (-not (Test-Path -LiteralPath $fullPath -PathType Leaf)) { continue }
        $text = [IO.File]::ReadAllText($fullPath)
        $privatePathPattern = '(?i)(?:[A-Z]:[\\/]' + 'Users' + '[\\/]|/' + 'Users' + '/)[^\\/\s""'']+'
        if ($text -match $privatePathPattern) {
            throw "Release privacy check: absolute user-profile path found in tracked file '$relative'."
        }
    }
}

function Test-ReleaseWorkflowPins {
    $workflow = Get-Content -LiteralPath (Join-Path $root '.github\workflows\ci.yml') -Raw
    $uses = [regex]::Matches($workflow, '(?m)^\s*uses:\s*([^\s]+)')
    if ($uses.Count -eq 0) { throw 'Release workflow check: no actions found.' }
    foreach ($action in $uses) {
        if ($action.Groups[1].Value -notmatch '@[0-9a-f]{40}$') {
            throw "Release workflow check: action is not pinned to a commit SHA: $($action.Groups[1].Value)"
        }
    }
}

function Test-DockTestWiring {
    $source = Test-Path -LiteralPath (Join-Path $root 'tests\tap_tests\dock_polish_tests.cpp')
    $cmake = Get-Content -LiteralPath (Join-Path $root 'tests\tap_tests\CMakeLists.txt') -Raw
    $build = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'build_all.ps1') -Raw
    $registered = $cmake -match 'add_test\(NAME roundly_dock_polish_tests COMMAND roundly_dock_polish_tests\)'
    $executed = $build -match 'roundly_dock_polish_tests\.exe'
    if ($source -and (-not $registered -or -not $executed)) {
        throw 'Dock coverage check: dock_polish_tests.cpp exists but is not registered and executed.'
    }
}

function Test-AbiCoverageWiring {
    $program = Get-Content -LiteralPath (Join-Path $root 'src\settings\Program.cs') -Raw
    $tests = Get-Content -LiteralPath (Join-Path $root 'tests\settings_tests\SettingsProductTests.cs') -Raw
    $build = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'build_all.ps1') -Raw
    if ($program -notmatch '--verify-structs' -or $tests -notmatch 'VerifyStructSizes' -or
        $tests -notmatch 'abi\.Items\.Count\s*==\s*19' -or $build -notmatch '\$settingsTestsExe') {
        throw 'ABI coverage check: CLI, Settings product tests, and build_all wiring must remain present.'
    }
}

function Invoke-BuildSelfTest {
    $version = Test-ReleaseMetadata
    Test-TrackedPrivatePaths
    Test-ReleaseWorkflowPins
    Test-DockTestWiring
    Test-AbiCoverageWiring
    foreach ($packagingScript in 'build_msix.ps1', 'build_portable_zip.ps1') {
        & (Get-Command pwsh).Source -NoProfile -File (Join-Path $root "packaging\$packagingScript") `
            -Arch x64 -Version '9.9.9.9' 2>$null
        if ($LASTEXITCODE -eq 0) { throw "Version mismatch fixture was accepted by $packagingScript." }
    }
    $tempRoot = Join-Path ([IO.Path]::GetTempPath()) ("roundly-build-selftest-" + [guid]::NewGuid().ToString('N'))
    try {
        $isolatedPackaging = Join-Path $tempRoot 'packaging'
        New-Item -ItemType Directory -Force -Path $isolatedPackaging | Out-Null
        foreach ($packagingScript in 'build_msix.ps1', 'build_portable_zip.ps1') {
            $isolatedScript = Join-Path $isolatedPackaging $packagingScript
            Copy-Item -LiteralPath (Join-Path $root "packaging\$packagingScript") -Destination $isolatedScript
            & (Get-Command pwsh).Source -NoProfile -File $isolatedScript -Arch x64 2>$null
            if ($LASTEXITCODE -eq 0) { throw "Missing VERSION fixture was accepted by $packagingScript." }
        }
        $base = Join-Path $tempRoot 'net10.0-windows'
        $rid = Join-Path $base 'win-x64'
        New-Item -ItemType Directory -Force -Path $rid | Out-Null
        Set-Content -LiteralPath (Join-Path $rid 'probe.exe') -Value 'fixture'
        if ((Get-SettingsReleaseDirectory -BaseDirectory $base -ExecutableName 'probe.exe' -Architecture 'x64') -ne $rid) {
            throw 'RID discovery self-test failed for a single RID directory.'
        }
        $fakeVs = Join-Path $tempRoot 'fake-vs'
        $fakeTools = Join-Path $fakeVs 'VC\Tools\MSVC\14.44\bin\Hostx64\x64'
        New-Item -ItemType Directory -Force -Path $fakeTools, (Join-Path $fakeVs 'VC\Auxiliary\Build') | Out-Null
        Set-Content -LiteralPath (Join-Path $fakeVs 'VC\Auxiliary\Build\vcvarsall.bat') -Value 'rem fixture'
        Set-Content -LiteralPath (Join-Path $fakeTools 'cl.exe') -Value 'fixture'
        Set-Content -LiteralPath (Join-Path $fakeTools 'link.exe') -Value 'fixture'
        if (-not (Test-VisualStudioToolset -InstallPath $fakeVs -Architecture 'x64')) {
            throw 'Complete x64 toolset fixture was rejected.'
        }
        if (Test-VisualStudioToolset -InstallPath $fakeVs -Architecture 'arm64') {
            throw 'Toolset fixture without ARM64 compiler was accepted.'
        }
        Remove-Item -LiteralPath (Join-Path $fakeTools 'link.exe') -Force
        if (Test-VisualStudioToolset -InstallPath $fakeVs -Architecture 'x64') {
            throw 'Incomplete x64 toolset fixture was accepted.'
        }
    } finally {
        if (Test-Path -LiteralPath $tempRoot) { Remove-Item -LiteralPath $tempRoot -Recurse -Force }
    }
    Write-Host "build_all self-test PASSED (VERSION=$version, metadata, privacy, action pins, RID discovery, toolset rejection, ABI/dock wiring)."
}

if ($SelfTest) {
    Invoke-BuildSelfTest
    exit 0
}

$null = Test-ReleaseMetadata
Test-TrackedPrivatePaths
Test-ReleaseWorkflowPins
Test-DockTestWiring
Test-AbiCoverageWiring

$vsInstall = Find-VisualStudioInstall -Architecture $Arch
if (-not $vsInstall) {
    throw "Visual Studio installation with complete $Arch VC tools was not found."
}
$vcvarsall = Join-Path $vsInstall 'VC\Auxiliary\Build\vcvarsall.bat'

$hostIsArm64 = ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') -or ($env:PROCESSOR_ARCHITEW6432 -eq 'ARM64')
$vcvarsArch = if ($Arch -eq 'arm64') {
    if ($hostIsArm64) { 'arm64' } else { 'amd64_arm64' }
} else {
    'x64'
}

if ($Arch -eq 'arm64') {
    $armCl = Get-ChildItem -Path (Join-Path $vsInstall 'VC\Tools\MSVC') -Filter 'cl.exe' -Recurse -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -match '\\bin\\Host[^\\]+\\arm64\\cl\.exe$' } |
        Select-Object -First 1
    if (-not $armCl) {
        throw "ARM64 MSVC compiler toolset not found under '$vsInstall\VC\Tools\MSVC'. Install Visual Studio component 'Microsoft.VisualStudio.Component.VC.Tools.ARM64' first."
    }
}

$cmakeCandidates = @(
    (Join-Path $vsInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'),
    ($(Get-Command cmake.exe -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source -First 1))
) | Where-Object { $_ -and (Test-Path $_) }
$cmake = $cmakeCandidates | Select-Object -First 1
if (-not $cmake) { throw 'cmake.exe not found in Visual Studio installation or PATH.' }

$ninjaCandidates = @(
    (Join-Path $vsInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'),
    ($(Get-Command ninja.exe -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source -First 1))
) | Where-Object { $_ -and (Test-Path $_) }
$ninja = $ninjaCandidates | Select-Object -First 1
if (-not $ninja) { throw 'ninja.exe not found in Visual Studio installation or PATH.' }

$workflowText = Get-Content -LiteralPath (Join-Path $root '.github\workflows\ci.yml') -Raw
$sdkMatch = [regex]::Match($workflowText, "dotnet-version:\s*['""](\d+\.\d+\.\d+)['""]")
if (-not $sdkMatch.Success) { throw 'A pinned .NET SDK version is required in ci.yml.' }
$requiredDotnetSdk = $sdkMatch.Groups[1].Value
$sdkPattern = '^' + [regex]::Escape($requiredDotnetSdk) + '\s'
$rootDotnet = if ($env:DOTNET_ROOT) { Join-Path $env:DOTNET_ROOT 'dotnet.exe' } else { $null }
$cmdDotnetObj = Get-Command dotnet.exe -ErrorAction SilentlyContinue
$cmdDotnet = if ($cmdDotnetObj) { $cmdDotnetObj.Source } else { $null }
$localDotnet = Join-Path $env:LOCALAPPDATA 'Microsoft\dotnet\dotnet.exe'
$globalDotnet = Join-Path $env:ProgramFiles 'dotnet\dotnet.exe'
$dotnet = $null
foreach ($candidate in @($localDotnet, $rootDotnet, $cmdDotnet, $globalDotnet)) {
    if ($candidate -and (Test-Path $candidate)) {
        $sdks = & $candidate --list-sdks 2>$null
        if ($sdks -match $sdkPattern) {
            $dotnet = $candidate
            break
        }
    }
}
if (-not $dotnet -or -not (Test-Path $dotnet)) { throw "Pinned .NET SDK $requiredDotnetSdk was not found." }

$env:DOTNET_ROOT = Split-Path -Parent $dotnet
$env:PATH = "$($env:DOTNET_ROOT);$env:PATH"

$buildDir = Join-Path $root ("build\${Arch}-release")
$cmakeExtraArgs = ''
if ($Arch -eq 'arm64') {
    $cmakeExtraArgs = '-DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=ARM64 '
}

$cmdLine = "`"$vcvarsall`" $vcvarsArch && `"$cmake`" -S `"$root`" -B `"$buildDir`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON $cmakeExtraArgs-DCMAKE_MAKE_PROGRAM=`"$ninja`" && `"$cmake`" --build `"$buildDir`" -j 1"
Write-Host "=== Building C++ targets ($Arch via $vcvarsArch) ==="
cmd.exe /c $cmdLine
if ($LASTEXITCODE -ne 0) {
    throw "C++ build failed with exit code $LASTEXITCODE"
}

$nativeOutputs = @{
    'roundlyd.exe'            = (Join-Path $buildDir 'src\daemon\roundlyd.exe')
    'RoundlyTAP.dll'          = (Join-Path $buildDir 'src\tap\RoundlyTAP.dll')
    'roundly_render.exe'      = (Join-Path $buildDir 'src\render\roundly_render.exe')
    'roundly_render_core.dll' = (Join-Path $buildDir 'src\render\roundly_render_core.dll')
}
foreach ($kv in $nativeOutputs.GetEnumerator()) {
    if (-not (Test-Path $kv.Value)) {
        throw "Expected native build output missing: $($kv.Value)"
    }
}

$shaderSrc = Join-Path $root 'src\render\shaders\roundly_glass.hlsl'
$profilesSrc = Join-Path $root 'profiles\win11_profiles.json'
if (-not (Test-Path $shaderSrc))   { throw "Shader missing: $shaderSrc" }
if (-not (Test-Path $profilesSrc)) { throw "Profiles JSON missing: $profilesSrc" }

$settingsProj = Join-Path $root 'src\settings\Roundly.Settings.csproj'
$settingsOutDir = $null
$settingsTestsExe = $null
if (Test-Path $settingsProj) {
    Write-Host "=== Building WinUI 3 Settings ($dotnetPlatform) ==="
    & $dotnet build $settingsProj -c Release "-p:Platform=$dotnetPlatform"
    if ($LASTEXITCODE -ne 0) {
        throw "dotnet build failed with exit code $LASTEXITCODE"
    }

    $settingsBaseDir = Join-Path $root "src\settings\bin\$dotnetPlatform\Release\net10.0-windows10.0.26100.0"
    $settingsOutDir = Get-SettingsReleaseDirectory -BaseDirectory $settingsBaseDir `
        -ExecutableName 'Roundly.Settings.exe' -Architecture $Arch
    if (-not $settingsOutDir) {
        throw "Roundly.Settings.exe not found under Release output directory: $settingsBaseDir"
    }

    Copy-Item -Force $nativeOutputs['roundly_render_core.dll'] (Join-Path $settingsOutDir 'roundly_render_core.dll')
    $settingsShadersDir = Join-Path $settingsOutDir 'shaders'
    New-Item -ItemType Directory -Force -Path $settingsShadersDir | Out-Null
    Copy-Item -Force $shaderSrc (Join-Path $settingsShadersDir 'roundly_glass.hlsl')
    Write-Host "Copied roundly_render_core.dll and shaders\roundly_glass.hlsl to $settingsOutDir"

    $settingsTestsProj = Join-Path $root 'tests\settings_tests\Roundly.Settings.Tests.csproj'
    if (Test-Path $settingsTestsProj) {
        Write-Host "=== Building Roundly.Settings.Tests ($dotnetPlatform) ==="
        & $dotnet build $settingsTestsProj -c Release "-p:Platform=$dotnetPlatform"
        if ($LASTEXITCODE -ne 0) {
            throw "dotnet build Roundly.Settings.Tests failed with exit code $LASTEXITCODE"
        }
        $testsBaseDir = Join-Path $root "tests\settings_tests\bin\$dotnetPlatform\Release\net10.0-windows10.0.26100.0"
        $testsOutDir = Get-SettingsReleaseDirectory -BaseDirectory $testsBaseDir `
            -ExecutableName 'Roundly.Settings.Tests.exe' -Architecture $Arch
        if ($testsOutDir) {
            $settingsTestsExe = Join-Path $testsOutDir 'Roundly.Settings.Tests.exe'
        }
    }
}

# Stage unified runtime directory under build/<arch>-release/bin
$binDir = Join-Path $buildDir 'bin'
$binShadersDir = Join-Path $binDir 'shaders'
$binProfilesDir = Join-Path $binDir 'profiles'
New-Item -ItemType Directory -Force -Path $binDir, $binShadersDir, $binProfilesDir | Out-Null

foreach ($kv in $nativeOutputs.GetEnumerator()) {
    Copy-Item -Force $kv.Value (Join-Path $binDir $kv.Key)
}
Copy-Item -Force $shaderSrc (Join-Path $binShadersDir 'roundly_glass.hlsl')
Copy-Item -Force $profilesSrc (Join-Path $binProfilesDir 'win11_profiles.json')

if ($RunTests) {
    $canRunArchTests = ($Arch -eq 'x64') -or ($Arch -eq 'arm64' -and $hostIsArm64)
    if (-not $canRunArchTests) {
        Write-Host "=== Skipping test execution: $Arch binaries cannot execute natively on $env:PROCESSOR_ARCHITECTURE host ==="
    } else {
        Write-Host "=== Running Roundly Tests ($Arch) ==="
        $renderExePath = Join-Path $buildDir 'tests\render_tests\roundly_render_tests.exe'
        $testEntries = @(
            @{ Path = (Join-Path $buildDir 'tests\contracts_tests\roundly_contracts_tests.exe'); Args = @() },
            @{ Path = $renderExePath; Args = $(if ($AllowWarp) { @('--allow-warp') } else { @() }) },
            @{ Path = (Join-Path $buildDir 'tests\tap_tests\roundly_tap_tests.exe'); Args = @() },
            @{ Path = (Join-Path $buildDir 'tests\daemon_tests\roundly_daemon_tests.exe'); Args = @() },
            @{ Path = $settingsTestsExe; Args = @() }
        )
        $dockTestsExe = Join-Path $buildDir 'tests\tap_tests\roundly_dock_polish_tests.exe'
        if (Test-Path -LiteralPath $dockTestsExe) {
            $testEntries += @{ Path = $dockTestsExe; Args = @() }
        }
        foreach ($entry in $testEntries) {
            $t = $entry.Path
            if (-not $t -or -not (Test-Path $t)) { throw "Test executable not found: $t" }
            [string[]]$argList = @($entry.Args | Where-Object { -not [string]::IsNullOrEmpty($_) })
            Write-Host ("--- Running {0}{1} ---" -f (Split-Path -Leaf $t), $(if ($argList.Count -gt 0) { " $($argList -join ' ')" } else { '' }))
            if ($argList.Count -gt 0) {
                & $t @argList
            } else {
                & $t
            }
            if ($LASTEXITCODE -ne 0) {
                throw "Test $(Split-Path -Leaf $t) failed with exit code $LASTEXITCODE"
            }
        }
    }
}

Write-Host "build_all ($Arch) completed successfully."
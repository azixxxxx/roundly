param(
    [ValidateSet('x64', 'arm64')]
    [string]$Arch = 'x64',
    [switch]$RunTests,
    [switch]$AllowWarp
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$dotnetPlatform = if ($Arch -eq 'arm64') { 'ARM64' } else { 'x64' }

function Find-VisualStudioInstall {
    $vswhereCandidates = @(
        (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'),
        (Join-Path $env:ProgramFiles 'Microsoft Visual Studio\Installer\vswhere.exe')
    )
    foreach ($vswhere in $vswhereCandidates) {
        if ($vswhere -and (Test-Path $vswhere)) {
            $path = (& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null | Select-Object -First 1)
            if ($path -and (Test-Path (Join-Path $path 'VC\Auxiliary\Build\vcvarsall.bat'))) {
                return $path.Trim()
            }
            $anyPath = (& $vswhere -latest -products * -property installationPath 2>$null | Select-Object -First 1)
            if ($anyPath -and (Test-Path (Join-Path $anyPath 'VC\Auxiliary\Build\vcvarsall.bat'))) {
                return $anyPath.Trim()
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
                if (Test-Path (Join-Path $cand 'VC\Auxiliary\Build\vcvarsall.bat')) {
                    return $cand
                }
            }
        }
    }
    return $null
}

$vsInstall = Find-VisualStudioInstall
if (-not $vsInstall) {
    throw 'Visual Studio installation with VC\Auxiliary\Build\vcvarsall.bat was not found.'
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

$rootDotnet = if ($env:DOTNET_ROOT) { Join-Path $env:DOTNET_ROOT 'dotnet.exe' } else { $null }
$cmdDotnetObj = Get-Command dotnet.exe -ErrorAction SilentlyContinue
$cmdDotnet = if ($cmdDotnetObj) { $cmdDotnetObj.Source } else { $null }
$localDotnet = Join-Path $env:LOCALAPPDATA 'Microsoft\dotnet\dotnet.exe'
$globalDotnet = Join-Path $env:ProgramFiles 'dotnet\dotnet.exe'
$dotnet = $null
foreach ($candidate in @($localDotnet, $rootDotnet, $cmdDotnet, $globalDotnet)) {
    if ($candidate -and (Test-Path $candidate)) {
        $sdks = & $candidate --list-sdks 2>$null
        if ($sdks -match '^10\.') {
            $dotnet = $candidate
            break
        }
    }
}
if (-not $dotnet) {
    foreach ($candidate in @($rootDotnet, $cmdDotnet, $localDotnet, $globalDotnet)) {
        if ($candidate -and (Test-Path $candidate)) {
            $dotnet = $candidate
            break
        }
    }
}
if (-not $dotnet -or -not (Test-Path $dotnet)) { throw '.NET 10 SDK dotnet.exe not found.' }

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

    $settingsOutCandidates = @(
        (Join-Path $root "src\settings\bin\$dotnetPlatform\Release\net10.0-windows10.0.26100.0"),
        (Join-Path $root "src\settings\bin\$dotnetPlatform\Release\net10.0-windows10.0.26100.0\win-$Arch")
    )
    foreach ($cand in $settingsOutCandidates) {
        if (Test-Path (Join-Path $cand 'Roundly.Settings.exe')) {
            $settingsOutDir = $cand
            break
        }
    }
    if (-not $settingsOutDir) {
        throw "Roundly.Settings.exe not found in explicit Release output directories: $($settingsOutCandidates -join '; ')"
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
        $testsOutCandidates = @(
            (Join-Path $root "tests\settings_tests\bin\$dotnetPlatform\Release\net10.0-windows10.0.26100.0\Roundly.Settings.Tests.exe"),
            (Join-Path $root "tests\settings_tests\bin\$dotnetPlatform\Release\net10.0-windows10.0.26100.0\win-$Arch\Roundly.Settings.Tests.exe")
        )
        foreach ($tc in $testsOutCandidates) {
            if (Test-Path $tc) {
                $settingsTestsExe = $tc
                break
            }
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
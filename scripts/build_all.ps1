param(
    [switch]$RunTests
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$vcvars = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
$cmake = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$ninja = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
$localDotnet = Join-Path $env:LOCALAPPDATA 'Microsoft\dotnet\dotnet.exe'
$globalDotnet = 'C:\Program Files\dotnet\dotnet.exe'
$dotnet = $null
foreach ($candidate in @($localDotnet, $globalDotnet)) {
    if (Test-Path $candidate) {
        $sdks = & $candidate --list-sdks 2>$null
        if ($sdks -match '^10\.') {
            $dotnet = $candidate
            break
        }
    }
}
if (-not $dotnet) {
    if (Test-Path $localDotnet) { $dotnet = $localDotnet }
    elseif (Test-Path $globalDotnet) { $dotnet = $globalDotnet }
}

if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found at $vcvars" }
if (-not (Test-Path $cmake))  { throw "cmake.exe not found at $cmake" }
if (-not (Test-Path $ninja))  { throw "ninja.exe not found at $ninja" }
if (-not $dotnet -or -not (Test-Path $dotnet)) { throw ".NET 10 SDK dotnet.exe not found" }

$env:DOTNET_ROOT = Split-Path -Parent $dotnet
$env:PATH = "$($env:DOTNET_ROOT);$env:PATH"

$buildDir = Join-Path $root 'build\x64-release'
$cmdLine = "`"$vcvars`" && `"$cmake`" -S `"$root`" -B `"$buildDir`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DCMAKE_MAKE_PROGRAM=`"$ninja`" && `"$cmake`" --build `"$buildDir`" --parallel"
Write-Host "=== Building C++ targets ==="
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
if (Test-Path $settingsProj) {
    Write-Host "=== Building WinUI 3 Settings ==="
    & $dotnet build $settingsProj -c Release -p:Platform=x64
    if ($LASTEXITCODE -ne 0) {
        throw "dotnet build failed with exit code $LASTEXITCODE"
    }

    $settingsOutCandidates = @(
        (Join-Path $root 'src\settings\bin\x64\Release\net10.0-windows10.0.26100.0'),
        (Join-Path $root 'src\settings\bin\x64\Release\net10.0-windows10.0.26100.0\win-x64')
    )
    $settingsOutDir = $null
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
}

# Stage unified runtime directory under build/x64-release/bin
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
    Write-Host "=== Running Roundly Tests ==="
    $testExes = @(
        (Join-Path $buildDir 'tests\render_tests\roundly_render_tests.exe'),
        (Join-Path $buildDir 'tests\tap_tests\roundly_tap_tests.exe'),
        (Join-Path $buildDir 'tests\daemon_tests\roundly_daemon_tests.exe')
    )
    foreach ($t in $testExes) {
        if (-not (Test-Path $t)) { throw "Test executable not found: $t" }
        Write-Host "--- Running $(Split-Path -Leaf $t) ---"
        & $t
        if ($LASTEXITCODE -ne 0) {
            throw "Test $(Split-Path -Leaf $t) failed with exit code $LASTEXITCODE"
        }
    }
}

Write-Host "build_all completed successfully."

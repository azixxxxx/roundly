$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot

function Test-ProbeToolset {
    param([string]$InstallPath)
    if (-not (Test-Path -LiteralPath (Join-Path $InstallPath 'VC\Auxiliary\Build\vcvars64.bat'))) { return $false }
    $toolsRoot = Join-Path $InstallPath 'VC\Tools\MSVC'
    foreach ($tool in @('cl.exe', 'link.exe')) {
        $found = Get-ChildItem -LiteralPath $toolsRoot -Filter $tool -Recurse -File -ErrorAction SilentlyContinue |
            Where-Object { $_.FullName -match "\\bin\\Host[^\\]+\\x64\\$([regex]::Escape($tool))$" }
        if (-not $found) { return $false }
    }
    $sdkBin = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin'
    $rc = if (Test-Path -LiteralPath $sdkBin) {
        Get-ChildItem -LiteralPath $sdkBin -Recurse -Filter 'rc.exe' -File -ErrorAction SilentlyContinue |
            Where-Object { $_.FullName -match '\\x64\\rc\.exe$' } | Select-Object -First 1
    } else { $null }
    if (-not $rc) { return $false }
    return $true
}

$vsInstall = $null
$vswhereCandidates = @(
    (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'),
    (Join-Path $env:ProgramFiles 'Microsoft Visual Studio\Installer\vswhere.exe')
)
foreach ($vswhere in $vswhereCandidates) {
    if ($vswhere -and (Test-Path -LiteralPath $vswhere)) {
        $paths = @(& $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null)
        foreach ($path in $paths) {
            if ($path -and (Test-ProbeToolset -InstallPath $path.Trim())) { $vsInstall = $path.Trim(); break }
        }
    }
    if ($vsInstall) { break }
}
if (-not $vsInstall) {
    foreach ($base in @(${env:ProgramFiles(x86)}, $env:ProgramFiles) | Where-Object { $_ }) {
        foreach ($year in @('2022', '18', '2025')) {
            foreach ($edition in @('BuildTools', 'Enterprise', 'Professional', 'Community')) {
                $candidate = Join-Path $base "Microsoft Visual Studio\$year\$edition"
                if (Test-ProbeToolset -InstallPath $candidate) { $vsInstall = $candidate; break }
            }
            if ($vsInstall) { break }
        }
        if ($vsInstall) { break }
    }
}
if (-not $vsInstall) { throw 'Visual Studio installation with complete x64 VC tools was not found.' }

$vcvars = Join-Path $vsInstall 'VC\Auxiliary\Build\vcvars64.bat'
$cmakeCandidates = @(
    (Join-Path $vsInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'),
    (Get-Command cmake.exe -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source -First 1)
) | Where-Object { $_ -and (Test-Path -LiteralPath $_) }
$cmake = $cmakeCandidates | Select-Object -First 1
$ninjaCandidates = @(
    (Join-Path $vsInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'),
    (Get-Command ninja.exe -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source -First 1)
) | Where-Object { $_ -and (Test-Path -LiteralPath $_) }
$ninja = $ninjaCandidates | Select-Object -First 1
if (-not $cmake) { throw 'cmake.exe not found in Visual Studio installation or PATH.' }
if (-not $ninja) { throw 'ninja.exe not found in Visual Studio installation or PATH.' }

$probeDir = Join-Path $root 'probes'
$buildDir = Join-Path $probeDir 'build'

$cmdLine = "`"$vcvars`" && `"$cmake`" -S `"$probeDir`" -B `"$buildDir`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_MAKE_PROGRAM=`"$ninja`" && `"$cmake`" --build `"$buildDir`" --parallel"
Write-Host "Running build: $cmdLine"
cmd.exe /c $cmdLine
if ($LASTEXITCODE -ne 0) {
    throw "Build failed with exit code $LASTEXITCODE"
}
Write-Host "Build succeeded: $buildDir"

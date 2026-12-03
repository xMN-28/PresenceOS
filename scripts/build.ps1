param([switch]$Package, [switch]$CameraTest)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$deps = Join-Path $root '.deps'
$build = Join-Path $root 'build'
$dist = Join-Path $root 'dist'
$stage = Join-Path $dist 'PresenceOS-V2'
$vswhere = "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe"

function Invoke-Checked([string]$Program, [string[]]$ArgumentList) {
    & $Program @ArgumentList
    if ($LASTEXITCODE -ne 0) { throw "$Program exited with code $LASTEXITCODE." }
}

& (Join-Path $PSScriptRoot 'setup.ps1')
$studio = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath |
    Select-Object -First 1
if (!$studio) { throw 'Visual Studio 2022 or Build Tools with Desktop development with C++ is required.' }
$cmakePath = Join-Path $studio 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin'
$cmake = Join-Path $cmakePath 'cmake.exe'
$ctest = Join-Path $cmakePath 'ctest.exe'
if (!(Test-Path -LiteralPath $cmake)) {
    $cmake = (Get-Command cmake.exe -ErrorAction Stop).Source
    $ctest = (Get-Command ctest.exe -ErrorAction Stop).Source
}

Invoke-Checked $cmake @('-S', $root, '-B', $build, '-G', 'Visual Studio 17 2022', '-A', 'x64',
    "-DOpenCV_DIR=$(Join-Path $deps 'opencv/build')")
Invoke-Checked $cmake @('--build', $build, '--config', 'Release', '--parallel')
Invoke-Checked $ctest @('--test-dir', $build, '-C', 'Release', '--output-on-failure')
if ($CameraTest) {
    Invoke-Checked (Join-Path $build 'Release/PresenceOSVisionTests.exe') @((Join-Path $root 'models'), '--camera')
}
Invoke-Checked $cmake @('--install', $build, '--config', 'Release', '--prefix', $stage)
$env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'
$env:DOTNET_GENERATE_ASPNET_CERTIFICATE = 'false'
$project = Join-Path $root 'ui/fluent/PresenceOSSettings.csproj'
$dotnet = Join-Path $deps 'dotnet/dotnet.exe'
Invoke-Checked $dotnet @('restore', $project, '-p:Platform=x64', '--locked-mode')
Invoke-Checked $dotnet @('publish', $project, '-p:Platform=x64', '-c', 'Release', '--no-restore',
    '-o', (Join-Path $stage 'fluent'))

$redist = Get-ChildItem -LiteralPath (Join-Path $studio 'VC/Redist/MSVC') -Directory |
    Where-Object { $_.Name -match '^\d+(\.\d+)+$' } |
    Sort-Object { [version]$_.Name } -Descending |
    ForEach-Object { Join-Path $_.FullName 'x64/Microsoft.VC143.CRT' } |
    Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (!$redist) { throw 'The Visual C++ x64 redistributable files are missing from Visual Studio.' }
foreach ($dll in 'msvcp140.dll', 'concrt140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll') {
    Copy-Item -LiteralPath (Join-Path $redist $dll) -Destination $stage
}
if ($Package) {
    $wix = Join-Path $deps 'wix'
    $object = Join-Path $build 'PresenceOS.wixobj'
    $uiObject = Join-Path $build 'FluentUi.wixobj'
    $uiSource = Join-Path $build 'FluentUi.wxs'
    $msi = Join-Path $dist 'PresenceOS-0.2.1-x64.msi'
    & (Join-Path $PSScriptRoot 'wix-ui.ps1') -Stage (Join-Path $stage 'fluent') -Output $uiSource
    Invoke-Checked (Join-Path $wix 'candle.exe') @('-nologo', '-arch', 'x64', "-dStage=$stage",
        '-out', $object, (Join-Path $root 'installer/PresenceOS.wxs'))
    Invoke-Checked (Join-Path $wix 'candle.exe') @('-nologo', '-arch', 'x64', '-out', $uiObject, $uiSource)
    # Link the localized WinUI payload as language neutral. Legacy MSI language fields
    # cannot represent the native DLL locale lists. The package is always per-user.
    Invoke-Checked (Join-Path $wix 'light.exe') @('-nologo', '-sh', '-sice:ICE91', '-out', $msi, '-pdbout',
        (Join-Path $build 'PresenceOS.wixpdb'), $object, $uiObject)
    Get-FileHash -LiteralPath $msi -Algorithm SHA256
}

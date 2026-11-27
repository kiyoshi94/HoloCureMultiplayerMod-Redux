param([ValidatePattern('^loader-fixture(-[a-z0-9]+)?$')][string] $Name = 'loader-fixture')
# Builds/patches only a disposable helper executable, never HoloCure.
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$root = Join-Path $repoRoot "local/isolation/$Name"
if (Test-Path -LiteralPath $root) { throw 'Fixture already exists; refusing to overwrite.' }
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vsRoot = & $vswhere -latest -products '*' -version '[17.0,18.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsRoot) { throw 'VS2022 C++ tools are missing.' }
New-Item -ItemType Directory -Path $root | Out-Null
foreach ($child in @('mods/aurie', 'profile/AppData/Local', 'profile/AppData/Roaming', 'profile/Temp')) {
    New-Item -ItemType Directory -Path (Join-Path $root $child) -Force | Out-Null
}
'HoloCureCoop-Test-v1' | Set-Content (Join-Path $root '.coop-test-instance') -Encoding ascii
$source = Join-Path $PSScriptRoot 'loader_fixture.cpp'
$devcmd = Join-Path $vsRoot 'Common7/Tools/VsDevCmd.bat'
$build = Join-Path $root 'build.cmd'
@"
@echo off
call "$devcmd" -no_logo -arch=x64 -host_arch=x64
if errorlevel 1 exit /b %errorlevel%
cl /nologo /O2 /MT /EHsc /std:c++20 /W4 /WX "$source" /Fo"$root\fixture.obj" /link /OUT:"$root\loader_fixture.exe" shell32.lib ole32.lib uuid.lib
exit /b %errorlevel%
"@ | Set-Content -LiteralPath $build -Encoding ascii
& $env:ComSpec /d /c $build
if ($LASTEXITCODE -ne 0) { throw 'Fixture build failed.' }
Copy-Item (Join-Path $repoRoot 'local/isolation/offline-steam/steam_api64.dll') (Join-Path $root 'steam_api64.dll')
Copy-Item (Join-Path $repoRoot 'local/isolation/profile-guard/00_CoopTestGuard.dll') (Join-Path $root 'mods/aurie/00_CoopTestGuard.dll')
Copy-Item (Join-Path $repoRoot 'local/dependencies/AurieCore.dll') (Join-Path $root 'mods/AurieCore.dll')
Copy-Item (Join-Path $repoRoot 'local/instances/host/Steamworks_x64.dll') (Join-Path $root 'Steamworks_x64.dll')
Copy-Item (Join-Path $root 'loader_fixture.exe') (Join-Path $root 'loader_fixture.exe.before-aurie')
& (Join-Path $repoRoot 'local/dependencies/AuriePatcher.exe') (Join-Path $root 'loader_fixture.exe') (Join-Path $root 'mods/AurieCore.dll') install
if ($LASTEXITCODE -ne 0) { throw 'Fixture patch failed.' }
Write-Output 'Loader fixture prepared only. Not launched.'

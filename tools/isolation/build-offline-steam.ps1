$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vsRoot = & $vswhere -latest -products '*' -version '[17.0,18.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsRoot) { throw 'VS2022 C++ tools are missing.' }
$outputDir = Join-Path $repoRoot 'local/isolation/offline-steam'
New-Item -ItemType Directory -Path $outputDir -Force | Out-Null
$source = Join-Path $PSScriptRoot 'offline_steam.cpp'
$devcmd = Join-Path $vsRoot 'Common7/Tools/VsDevCmd.bat'
$script = Join-Path $outputDir 'build.cmd'
@"
@echo off
call "$devcmd" -no_logo -arch=x64 -host_arch=x64
if errorlevel 1 exit /b %errorlevel%
cl /nologo /c /O2 /GS- /Zl /W4 /WX "$source" /Fo"$outputDir\offline_steam.obj"
if errorlevel 1 exit /b %errorlevel%
link /nologo /DLL /NOENTRY /NODEFAULTLIB /MACHINE:X64 /OUT:"$outputDir\steam_api64.dll" /IMPLIB:"$outputDir\steam_api64.lib" "$outputDir\offline_steam.obj"
exit /b %errorlevel%
"@ | Set-Content -LiteralPath $script -Encoding ascii
& $env:ComSpec /d /c $script
if ($LASTEXITCODE -ne 0) { throw 'Offline failure stub build failed.' }
Write-Output 'Built offline failure stub only; no game files changed.'

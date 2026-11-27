$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vsRoot = & $vswhere -latest -products '*' -version '[17.0,18.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsRoot) { throw 'VS2022 C++ tools are missing.' }
$outputDir = Join-Path $repoRoot 'local/isolation/profile-guard'
New-Item -ItemType Directory -Path $outputDir -Force | Out-Null
$source = Join-Path $PSScriptRoot 'test_profile_guard.cpp'
$include = Join-Path $repoRoot 'HolocureMultiplayerMod/HolocureMultiplayerMod/include'
$devcmd = Join-Path $vsRoot 'Common7/Tools/VsDevCmd.bat'
$script = Join-Path $outputDir 'build.cmd'
@"
@echo off
call "$devcmd" -no_logo -arch=x64 -host_arch=x64
if errorlevel 1 exit /b %errorlevel%
cl /nologo /LD /O2 /MD /EHsc /std:c++latest /DNDEBUG /W4 /I"$include" "$source" /Fo"$outputDir\guard.obj" /link /OUT:"$outputDir\00_CoopTestGuard.dll" /IMPLIB:"$outputDir\guard.lib" /PDB:"$outputDir\guard.pdb" shell32.lib ole32.lib advapi32.lib uuid.lib user32.lib
exit /b %errorlevel%
"@ | Set-Content -LiteralPath $script -Encoding ascii
& $env:ComSpec /d /c $script
if ($LASTEXITCODE -ne 0) { throw 'Test profile guard build failed.' }
Write-Output 'Built test profile guard only; native hooks not yet exercised in a loader process.'

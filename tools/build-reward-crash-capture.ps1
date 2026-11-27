$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -version '[17.0,18.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'VS2022 C++ tools are missing.' }
$output = Join-Path $repo 'local/reward-crash-capture'
New-Item -ItemType Directory -Force -Path $output | Out-Null
$include = Join-Path $repo 'HolocureMultiplayerMod/HolocureMultiplayerMod/include'
$source = Join-Path $PSScriptRoot 'reward-crash-capture.cpp'
$devcmd = Join-Path $vs 'Common7/Tools/VsDevCmd.bat'
$commands = Join-Path $output 'build.cmd'
@"
@echo off
call "$devcmd" -no_logo -arch=x64 -host_arch=x64
if errorlevel 1 exit /b %errorlevel%
cd /d "$output"
cl /nologo /LD /O2 /MD /EHsc /std:c++20 /DNDEBUG /W4 /I"$include" "$source" /link /OUT:"HoloCureCoopCrashCapture.dll"
exit /b %errorlevel%
"@ | Set-Content -LiteralPath $commands -Encoding ascii
& $env:ComSpec /d /c $commands
if ($LASTEXITCODE -ne 0) { throw 'Crash capture DLL build failed.' }

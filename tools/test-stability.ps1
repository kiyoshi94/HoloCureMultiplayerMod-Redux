param()
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path $PSScriptRoot -Parent
python (Join-Path $PSScriptRoot 'generate-stability-regression.py')
if ($LASTEXITCODE -ne 0) { throw 'Regression extraction failed.' }
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vsRoot = & $vswhere -latest -products '*' -version '[17.0,18.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsRoot) { throw 'Matching VS2022 C++ Build Tools are missing.' }
$devcmd = Join-Path $vsRoot 'Common7/Tools/VsDevCmd.bat'
$output = Join-Path $repoRoot 'local/stability-regression'
$commandFile = Join-Path $output 'run.cmd'
if (Test-Path -LiteralPath $commandFile) { Copy-Item -LiteralPath $commandFile -Destination "$commandFile.previous" -Force }
$commands = @"
@echo off
call "$devcmd" -no_logo -arch=x64 -host_arch=x64
if errorlevel 1 exit /b %errorlevel%
cd /d "$output"
cl /nologo /W4 /WX /EHsc /std:c++20 /MD regression.cpp /Fe:regression.exe /Fo:regression.obj /link ws2_32.lib
if errorlevel 1 exit /b %errorlevel%
regression.exe
exit /b %errorlevel%
"@
Set-Content -LiteralPath $commandFile -Value $commands -Encoding ascii
& $env:ComSpec /d /c $commandFile
if ($LASTEXITCODE -ne 0) { throw 'Targeted stability regression failed.' }

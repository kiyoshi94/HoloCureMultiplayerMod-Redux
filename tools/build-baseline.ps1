param(
    [ValidateSet('v143', 'v145')]
    [string] $Toolset = 'v143'
)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path $PSScriptRoot -Parent
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio tool detector is missing.' }
$vsVersion = if ($Toolset -eq 'v143') { '[17.0,18.0)' } else { '[18.0,19.0)' }
$vsRoot = & $vswhere -latest -products '*' -version $vsVersion -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsRoot) { throw "C++ Build Tools for $Toolset are missing or installation is incomplete." }
$msbuild = Join-Path $vsRoot 'MSBuild/Current/Bin/amd64/MSBuild.exe'
$devcmd = Join-Path $vsRoot 'Common7/Tools/VsDevCmd.bat'
if (-not (Test-Path -LiteralPath $msbuild)) { throw 'x64 MSBuild is missing.' }
$localDir = Join-Path $repoRoot 'local'
New-Item -ItemType Directory -Force $localDir | Out-Null
$log = Join-Path $localDir "build-$Toolset.log"
$solution = Join-Path $repoRoot 'HolocureMultiplayerMod/HolocureMultiplayerMod.sln'
$cmdFile = Join-Path $localDir "build-$Toolset.cmd"
# Initialize the matching toolchain rather than inheriting another compiler's PATH.
$commands = @"
@echo off
call "$devcmd" -no_logo -arch=x64 -host_arch=x64
if errorlevel 1 exit /b %errorlevel%
"$msbuild" "$solution" /t:Rebuild /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=$Toolset /m /nologo /v:minimal "/flp:logfile=$log;verbosity=normal"
exit /b %errorlevel%
"@
if (Test-Path -LiteralPath $cmdFile) {
    Copy-Item -LiteralPath $cmdFile -Destination "$cmdFile.previous" -Force
}
Set-Content -LiteralPath $cmdFile -Value $commands -Encoding ascii
& $env:ComSpec /d /c $cmdFile
if ($LASTEXITCODE -ne 0) { throw "Build failed; see local/build-$Toolset.log" }
Write-Output 'Build succeeded. Runtime compatibility remains untested.'

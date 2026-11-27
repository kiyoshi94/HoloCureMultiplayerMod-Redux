param(
    [switch] $TestBridge,
    [ValidatePattern('^[a-z0-9][a-z0-9-]{0,63}$')]
    [string] $OutputName = 'preview-build'
)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path $PSScriptRoot -Parent
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vsRoot = & $vswhere -latest -products '*' -version '[17.0,18.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsRoot) { throw 'VS2022 C++ tools are missing.' }
$buildRoot = Join-Path $repoRoot "local/$OutputName"
New-Item -ItemType Directory -Force -Path $buildRoot | Out-Null
$projectRoot = Join-Path $repoRoot 'HolocureMultiplayerMod/HolocureMultiplayerMod'
$sourceFiles = @(Get-ChildItem -LiteralPath (Join-Path $projectRoot 'source') -File | Where-Object { $_.Extension -in '.cpp', '.h' })
$sourceFiles += Get-Item -LiteralPath (Join-Path $projectRoot 'HolocureMultiplayerMod.vcxproj')
$before = @{}
foreach ($file in $sourceFiles) { $before[$file.FullName] = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant() }
$devcmd = Join-Path $vsRoot 'Common7/Tools/VsDevCmd.bat'
$msbuild = Join-Path $vsRoot 'MSBuild/Current/Bin/amd64/MSBuild.exe'
$solution = Join-Path $repoRoot 'HolocureMultiplayerMod/HolocureMultiplayerMod.sln'
$enabled = if ($TestBridge) { 'true' } else { 'false' }
$script = Join-Path $buildRoot 'build.cmd'
$log = Join-Path $buildRoot 'build.log'
@"
@echo off
call "$devcmd" -no_logo -arch=x64 -host_arch=x64
if errorlevel 1 exit /b %errorlevel%
"$msbuild" "$solution" /t:Build /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v143 /p:EnableCoopTestBridge=$enabled "/p:OutDir=$buildRoot\bin\\" "/p:IntDir=$buildRoot\obj\\" /m /nologo /v:minimal > "$log" 2>&1
exit /b %errorlevel%
"@ | Set-Content -LiteralPath $script -Encoding ascii
& $env:ComSpec /d /c $script
if ($LASTEXITCODE -ne 0) { Get-Content -LiteralPath $log -Tail 25; throw "Build failed: $log" }
$sources = @{}
foreach ($file in $sourceFiles) {
    $hash = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($hash -ne $before[$file.FullName]) { throw 'Source changed during build; repeat after edits finish.' }
    $sources[$file.Name] = $hash
}
$artifact = Join-Path $buildRoot 'bin/HolocureMultiplayerMod.dll'
@{
    configuration = 'Release|x64'; toolset = 'v143'; EnableCoopTestBridge = [bool]$TestBridge
    sha256 = (Get-FileHash -LiteralPath $artifact -Algorithm SHA256).Hash.ToLowerInvariant()
    source_files = $sources; runtime_tested = $false
} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $buildRoot 'build-identity.json') -Encoding utf8NoBOM
Write-Output "Built $OutputName (test bridge: $enabled). No game files changed."

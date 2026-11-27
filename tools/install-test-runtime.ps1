param(
    [ValidateSet('host', 'guest')]
    [string] $Instance = 'host',
    [switch] $Apply
)
# Review-only by default. Never starts the game or reads/writes original saves.
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path $PSScriptRoot -Parent
$localDir = Join-Path $repoRoot 'local'
$target = Join-Path $localDir "instances/$Instance"
$deps = Join-Path $localDir 'dependencies'
$identity = Get-Content (Join-Path $localDir 'game-identity.json') -Raw | ConvertFrom-Json
$lock = Get-Content (Join-Path $repoRoot 'dependencies.lock.json') -Raw | ConvertFrom-Json
# All writable paths are fixed under the private copy; reject junctions/reparse points.
foreach ($path in @($target, $deps)) {
    $current = Get-Item -LiteralPath $path
    while ($current) {
        if ($current.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Refusing redirected path.' }
        $current = $current.Parent
    }
    if (Get-ChildItem -LiteralPath $path -Recurse -Force | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint }) {
        throw 'Refusing redirected child path.'
    }
}
foreach ($asset in $lock.assets) {
    if ($asset.name -eq 'Emotes.zip') { continue }
    $file = Join-Path $deps $asset.name
    if ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant() -ne $asset.sha256) {
        throw "Dependency hash mismatch: $($asset.name)"
    }
}
$exe = Join-Path $target 'HoloCure.exe'
if ((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLowerInvariant() -ne $identity.executable_sha256) {
    throw 'Test executable no longer matches the captured original; refusing to patch.'
}
$backup = Join-Path $target 'HoloCure.exe.before-aurie'
$mods = Join-Path $target 'mods'
if ((Test-Path -LiteralPath $backup) -or (Test-Path -LiteralPath $mods)) {
    throw 'Existing runtime or backup found; refusing to overwrite.'
}
Write-Output "Target: private $Instance test copy only."
Write-Output 'Plan: back up executable, copy Aurie 2.0.2 / YYTK 5.0.0c / v1.4.1 mod dependencies, patch entrypoint.'
Write-Output 'No game launch. Save/Steam isolation remains a separate gate. Emotes omitted.'
if (-not $Apply) { Write-Output 'Review complete; no files changed.'; exit 0 }
Copy-Item -LiteralPath $exe -Destination $backup
$plugins = Join-Path $mods 'aurie'
New-Item -ItemType Directory -Path $plugins -Force | Out-Null
$core = Join-Path $mods 'AurieCore.dll'
Copy-Item -LiteralPath (Join-Path $deps 'AurieCore.dll') -Destination $core
foreach ($name in @('YYToolkit.dll', 'CallbackManagerMod.dll', 'HoloCureMenuMod.dll', 'HolocureMultiplayerMod.dll')) {
    Copy-Item -LiteralPath (Join-Path $deps $name) -Destination (Join-Path $plugins $name)
}
& (Join-Path $deps 'AuriePatcher.exe') $exe $core install
if ($LASTEXITCODE -ne 0) { throw 'Patcher failed. Original test executable retained in the backup; do not launch.' }
Write-Output 'Runtime installed in private copy. No game launched; isolation is still unverified.'

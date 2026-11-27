param([ValidateSet('host', 'guest')][string] $Instance = 'host')
# Prepare only: no process launch. Fresh profile, offline stub, opt-in test DLL.
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$root = Join-Path $repoRoot "local/instances/$Instance"
foreach ($item in @((Get-Item -LiteralPath $root)) + @(Get-ChildItem -LiteralPath $root -Recurse -Force)) {
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Redirected instance entry refused.' }
}
$current = (Get-Item -LiteralPath $root).Parent
while ($current) {
    if ($current.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Redirected instance parent refused.' }
    $current = $current.Parent
}
$identity = Get-Content (Join-Path $repoRoot 'local/game-identity.json') -Raw | ConvertFrom-Json
$verified = Get-Content (Join-Path $repoRoot 'local/runtime-install-verification.json') -Raw | ConvertFrom-Json
if (-not ($verified.instances | Where-Object { $_.name -eq $Instance -and $_.file_manifest_verified })) {
    throw 'Runtime installation has not passed verification.'
}
foreach ($name in @('.coop-test-instance', 'profile', 'guard-ready.json', 'state.json', 'command.json', 'mods/aurie/00_CoopTestGuard.dll')) {
    if (Test-Path -LiteralPath (Join-Path $root $name)) { throw 'Existing test profile or evidence found; refusing overwrite.' }
}
$steam = Join-Path $root 'steam_api64.dll'
if ((Get-FileHash -LiteralPath $steam -Algorithm SHA256).Hash.ToLowerInvariant() -ne $identity.original_files.'steam_api64.dll') {
    throw 'Current Steam DLL does not match captured baseline.'
}
$plugin = Join-Path $root 'mods/aurie/HolocureMultiplayerMod.dll'
$lock = Get-Content (Join-Path $repoRoot 'dependencies.lock.json') -Raw | ConvertFrom-Json
$originalMod = $lock.assets | Where-Object name -eq 'HolocureMultiplayerMod.dll'
if ((Get-FileHash -LiteralPath $plugin -Algorithm SHA256).Hash.ToLowerInvariant() -ne $originalMod.sha256) {
    throw 'Current mod does not match upstream baseline.'
}
$testDll = Join-Path $repoRoot 'local/test-bridge-build/bin/HolocureMultiplayerMod.dll'
$testIdentity = Get-Content (Join-Path $repoRoot 'local/test-bridge-build/build-identity.json') -Raw | ConvertFrom-Json
if ($testIdentity.EnableCoopTestBridge -ne $true -or
    (Get-FileHash -LiteralPath $testDll -Algorithm SHA256).Hash.ToLowerInvariant() -ne $testIdentity.sha256) {
    throw 'Opt-in test build identity mismatch.'
}
$stub = Join-Path $repoRoot 'local/isolation/offline-steam/steam_api64.dll'
$guard = Join-Path $repoRoot 'local/isolation/profile-guard/00_CoopTestGuard.dll'
if (-not (Test-Path -LiteralPath $stub) -or -not (Test-Path -LiteralPath $guard)) { throw 'Test protections are not built.' }
foreach ($file in @("$steam.before-offline", "$plugin.before-testbridge")) {
    if (Test-Path -LiteralPath $file) { throw 'Test backup already exists; refusing overwrite.' }
}
Copy-Item -LiteralPath $steam -Destination "$steam.before-offline"
Copy-Item -LiteralPath $plugin -Destination "$plugin.before-testbridge"
Copy-Item -LiteralPath $stub -Destination $steam -Force
Copy-Item -LiteralPath $testDll -Destination $plugin -Force
Copy-Item -LiteralPath $guard -Destination (Join-Path $root 'mods/aurie/00_CoopTestGuard.dll')
foreach ($directory in @('profile/AppData/Local/HoloCure', 'profile/AppData/Roaming', 'profile/Temp')) {
    New-Item -ItemType Directory -Path (Join-Path $root $directory) -Force | Out-Null
}
'HoloCureCoop-Test-v1' | Set-Content -LiteralPath (Join-Path $root '.coop-test-instance') -Encoding ascii
[ordered]@{
    instance=$Instance; game_launched=$false; native_guard_runtime_tested=$false;
    original_steam_backup_sha256=(Get-FileHash "$steam.before-offline").Hash.ToLowerInvariant();
    offline_stub_sha256=(Get-FileHash $steam).Hash.ToLowerInvariant();
    native_guard_sha256=(Get-FileHash $guard).Hash.ToLowerInvariant();
    test_mod_sha256=(Get-FileHash $plugin).Hash.ToLowerInvariant();
    source_files=@('TestBridge.cpp','TestBridge.h','ModuleMain.cpp','CodeEvents.cpp') | ForEach-Object {
        $source = Join-Path $repoRoot "HolocureMultiplayerMod/HolocureMultiplayerMod/source/$_"
        [ordered]@{name=$_;sha256=(Get-FileHash $source).Hash.ToLowerInvariant()}
    }
} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $root 'test-profile-manifest.json')
Write-Output "Prepared $Instance with fresh test saves, offline stub and opt-in bridge. Not launched."

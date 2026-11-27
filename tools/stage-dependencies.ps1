# Downloads only. Does not patch games, install software, or run downloaded files.
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path $PSScriptRoot -Parent
$lockPath = Join-Path $repoRoot 'dependencies.lock.json'
$lock = Get-Content -LiteralPath $lockPath -Raw | ConvertFrom-Json
$destination = Join-Path $repoRoot 'local/dependencies'
New-Item -ItemType Directory -Force $destination | Out-Null
foreach ($asset in $lock.assets) {
    # Emotes are cosmetic and the larger download is deliberately a separate step.
    if ($asset.name -eq 'Emotes.zip') { continue }
    if ($asset.name -notmatch '^[A-Za-z0-9_-]+\.(dll|exe)$') { throw 'Unexpected asset name.' }
    if ($asset.sha256 -notmatch '^[0-9a-f]{64}$') { throw 'Missing pinned SHA-256.' }
    $expectedUrl = "https://github.com/$($asset.repository)/releases/download/$($asset.tag)/$($asset.name)"
    if ($asset.url -cne $expectedUrl) { throw 'Unexpected release URL.' }
    $target = Join-Path $destination $asset.name
    if (Test-Path -LiteralPath $target) {
        if ((Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash.ToLowerInvariant() -ne $asset.sha256) {
            throw "Existing file has the wrong hash: $($asset.name). It was not overwritten."
        }
        Write-Output "Already verified: $($asset.name)"
        continue
    }
    $partial = "$target.partial"
    if (Test-Path -LiteralPath $partial) { throw "Partial download already exists: $($asset.name)" }
    Invoke-WebRequest -Uri $asset.url -OutFile $partial
    if ((Get-Item -LiteralPath $partial).Length -ne $asset.bytes -or
        (Get-FileHash -LiteralPath $partial -Algorithm SHA256).Hash.ToLowerInvariant() -ne $asset.sha256) {
        throw "Download verification failed: $($asset.name). Partial file retained for inspection."
    }
    Move-Item -LiteralPath $partial -Destination $target
    Write-Output "Verified: $($asset.name)"
}
Write-Output 'Dependencies staged only. Loader compatibility remains untested.'

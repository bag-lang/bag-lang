<#
.SYNOPSIS
  Fetches and verifies the pinned Windows toolchain against the repo-controlled manifest (CI-R1 WP5).

.DESCRIPTION
  Reads tools/ci/windows-toolchain-manifest.json from the repository (trusted anchor).
  Reuses a cached extracted tool ONLY if:
    1. No symlinks / reparse points exist anywhere under the tool directory.
    2. The recomputed extracted-tree SHA-256 matches the repo-controlled `extracted_tree_sha256`.
  An in-cache `.verified-tree` file is never trusted as an authority. Any mismatch,
  missing file, extra file, or symlink forces a fresh download verified against `archive_sha256`
  and re-verified against `extracted_tree_sha256` after extraction.

  CI-R1.2: the tree digest is canonical (ordinal relative-path order, '/' separators), so it no longer
  depends on PowerShell edition or culture collation. Windows PowerShell 5.1 is refused before any
  filesystem change. A replacement is extracted into a staging directory and swapped in only after it
  verifies; a failed fetch never deletes an existing cache directory.
#>
#Requires -Version 7.0
param(
    [Parameter(Mandatory = $true)][string]$Dest,
    [switch]$GitHubPath,
    [string]$ManifestPath = ''
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
Set-StrictMode -Version Latest

if (-not $ManifestPath) {
    $ManifestPath = Join-Path $PSScriptRoot 'windows-toolchain-manifest.json'
}
if (-not (Test-Path $ManifestPath)) {
    throw "Repo-controlled toolchain manifest missing: $ManifestPath"
}
$manifest = Get-Content -Path $ManifestPath -Raw | ConvertFrom-Json
if ($manifest.schema -ne 'bag-lang-windows-toolchain-manifest/1' -or $manifest.platform -ne 'windows') {
    throw "Invalid toolchain manifest schema or platform in $ManifestPath"
}

New-Item -ItemType Directory -Force -Path $Dest | Out-Null

function Get-TreeHash([string]$dir) {
    $rootItem = Get-Item -LiteralPath $dir -Force
    if ($rootItem.Attributes -band [System.IO.FileAttributes]::ReparsePoint) {
        throw "Refusing symlink/reparse point at toolchain root: $($rootItem.FullName)"
    }
    $root = $rootItem.FullName
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $items = Get-ChildItem -Path $root -Recurse -Force
    foreach ($it in $items) {
        if ($it.Attributes -band [System.IO.FileAttributes]::ReparsePoint) {
            throw "Refusing symlink/reparse point in toolchain directory: $($it.FullName)"
        }
    }
    $files = @($items | Where-Object { -not $_.PSIsContainer -and $_.Name -ne '.verified-tree' })
    $rel = [string[]]@($files | ForEach-Object { [System.IO.Path]::GetRelativePath($root, $_.FullName).Replace('\', '/') })
    $byRel = @{}
    for ($i = 0; $i -lt $files.Count; $i++) { $byRel[$rel[$i]] = $files[$i].FullName }
    [System.Array]::Sort($rel, [System.StringComparer]::Ordinal)
    $lines = foreach ($r in $rel) {
        $fs = [System.IO.File]::OpenRead($byRel[$r])
        try { $fh = [System.BitConverter]::ToString($sha.ComputeHash($fs)).Replace('-', '').ToLowerInvariant() }
        finally { $fs.Dispose() }
        $r + ' ' + $fh
    }
    $bytes = [System.Text.Encoding]::UTF8.GetBytes((($lines -join "`n") + "`n"))
    return [System.BitConverter]::ToString($sha.ComputeHash($bytes)).Replace('-', '').ToLowerInvariant()
}

$paths = @()
foreach ($t in $manifest.tools) {
    $dir = Join-Path $Dest $t.name
    $reuse = $false
    if (Test-Path $dir) {
        try {
            $gotTree = Get-TreeHash $dir
            $reuse = ($gotTree -eq $t.extracted_tree_sha256)
            if (-not $reuse) {
                Write-Host "cache for $($t.name) failed repo-manifest tree verification (got $gotTree, expected $($t.extracted_tree_sha256)): fetching again"
            }
        } catch {
            Write-Host "cache for $($t.name) rejected ($($_.Exception.Message)): fetching again"
            $reuse = $false
        }
    }
    if ($reuse) {
        Write-Host "ok: $($t.name) $($t.version) at $dir verified against repo manifest ($($t.extracted_tree_sha256.Substring(0,12)))"
    } else {
        $zip = Join-Path $Dest "$($t.name).zip"
        Write-Host "fetching $($t.url)"
        Invoke-WebRequest -Uri $t.url -OutFile $zip -UseBasicParsing
        $got = (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLowerInvariant()
        if ($got -ne $t.archive_sha256) {
            Remove-Item $zip -Force
            throw "SHA-256 mismatch for $($t.name): expected $($t.archive_sha256), got $got"
        }
        $stage = Join-Path $Dest "$($t.name).staging"
        if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
        Expand-Archive -Path $zip -DestinationPath $stage
        Remove-Item $zip -Force
        $gotTree = Get-TreeHash $stage
        if ($gotTree -ne $t.extracted_tree_sha256) {
            Remove-Item -Recurse -Force $stage
            throw "Extracted tree SHA-256 mismatch for $($t.name): expected $($t.extracted_tree_sha256), got $gotTree (existing cache left untouched)"
        }
        # CI-R2 review B-09: the verified tree replaces the old one without a window in which neither exists:
        # the old tree is renamed aside, the new one moved in, and the old one deleted only after that succeeded.
        $aside = "$dir.old-$PID"
        if (Test-Path $dir) { Move-Item -LiteralPath $dir -Destination $aside }
        try {
            Move-Item -LiteralPath $stage -Destination $dir
        } catch {
            if (Test-Path $aside) { Move-Item -LiteralPath $aside -Destination $dir }
            throw
        }
        if (Test-Path $aside) { Remove-Item -Recurse -Force $aside }
        Write-Host "ok: $($t.name) $($t.version) archive and extracted tree verified ($got)"
    }
    $paths += (Resolve-Path (Join-Path $dir $t.bin)).Path
}
foreach ($p in $paths) {
    Write-Host "PATH += $p"
    if ($GitHubPath) { Add-Content -Path $env:GITHUB_PATH -Value $p }
}
$env:PATH = ($paths -join ';') + ';' + $env:PATH
& zig version
& cmake --version | Select-Object -First 1
& ninja --version

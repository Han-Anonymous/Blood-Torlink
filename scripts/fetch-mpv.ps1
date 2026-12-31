#requires -Version 5.1
<#
.SYNOPSIS
    Ensures the pinned mpv.exe build is present in tools\ for bundling.
.DESCRIPTION
    Downloads the pinned shinchiro mpv Windows build archive if needed, verifies
    its SHA-256 and extracts mpv.exe into tools\mpv.exe. The binary is not stored
    in git; scripts\build.ps1 runs this automatically.
#>
param(
    [switch]$Force
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$tools = Join-Path $root "tools"
$out = Join-Path $tools "mpv.exe"

$mpvVersion = "20261210"
$mpvTag = "mpv-x86_64-$mpvVersion-git-afd386480c"
$mpvUrl = "https://github.com/shinchiro/mpv-winbuild-cmake/releases/download/$mpvVersion/$mpvTag.7z"
$wantArchive = "f91b579ecbbf620c7dcd4de100e5a79589fb5ea224e9d2e95c78c792d5eea63a"
$wantExe = "96339a3869bdbaeb4dde87bd38bada73dfdd7ac36a9b8b3139a27d947e5dc1f0"

function Get-Sha256([string]$path) {
    (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
}

if (-not (Test-Path -LiteralPath $tools)) {
    New-Item -ItemType Directory -Force -Path $tools | Out-Null
}

if (-not $Force -and (Test-Path -LiteralPath $out)) {
    if ((Get-Sha256 $out) -eq $wantExe) {
        Write-Host "mpv.exe already present ($mpvTag)"
        return
    }
    Write-Host "mpv.exe hash mismatch - re-fetching pinned build..."
}

$archive = Join-Path $env:TEMP "torlink-$mpvTag.7z"
$needDownload = $true
if (-not $Force -and (Test-Path -LiteralPath $archive)) {
    if ((Get-Sha256 $archive) -eq $wantArchive) { $needDownload = $false }
}
if ($needDownload) {
    Write-Host "Downloading mpv $mpvTag..."
    if (Test-Path -LiteralPath $archive) { Remove-Item -LiteralPath $archive -Force }
    $oldProgress = $ProgressPreference
    $ProgressPreference = "SilentlyContinue"
    try {
        Invoke-WebRequest -Uri $mpvUrl -OutFile $archive -UseBasicParsing
    }
    finally {
        $ProgressPreference = $oldProgress
    }
    $got = Get-Sha256 $archive
    if ($got -ne $wantArchive) {
        Remove-Item -LiteralPath $archive -Force -ErrorAction SilentlyContinue
        throw "mpv archive SHA-256 mismatch: expected $wantArchive, got $got"
    }
}

$extract = Join-Path $env:TEMP "torlink-mpv-extract"
if (Test-Path -LiteralPath $extract) { Remove-Item -LiteralPath $extract -Recurse -Force }
New-Item -ItemType Directory -Force -Path $extract | Out-Null
$tar = Get-Command tar.exe -ErrorAction SilentlyContinue
if (-not $tar) { throw "tar.exe is required to extract the mpv 7z archive (included with Windows 10 1803+)." }
& $tar.Source -xf $archive -C $extract
if ($LASTEXITCODE -ne 0) { throw "tar.exe failed to extract $archive (exit $LASTEXITCODE)" }
$extracted = Join-Path $extract "mpv.exe"
if (-not (Test-Path -LiteralPath $extracted)) { throw "mpv.exe not found in archive $archive" }
Copy-Item -LiteralPath $extracted -Destination $out -Force
Remove-Item -LiteralPath $extract -Recurse -Force -ErrorAction SilentlyContinue

$gotExe = Get-Sha256 $out
if ($gotExe -ne $wantExe) {
    Remove-Item -LiteralPath $out -Force -ErrorAction SilentlyContinue
    throw "extracted mpv.exe SHA-256 mismatch: expected $wantExe, got $gotExe"
}
Write-Host "Fetched $out ($mpvTag, SHA-256 $wantExe)"

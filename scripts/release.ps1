#requires -Version 5.1
<#
.SYNOPSIS
    Build Torlink Desktop, package the portable Windows build and publish a GitHub Release.
.DESCRIPTION
    Reads the version from package.blood, runs scripts\build.ps1, zips the portable dist
    contents and creates a public GitHub Release with the tag v<version> and the zip asset.
    The token comes from -Token, $env:GITHUB_TOKEN, or Git Credential Manager for github.com.
.EXAMPLE
    pwsh -File scripts\release.ps1
    pwsh -File scripts\release.ps1 -Blood C:\tools\blood\bin\blood.exe -Notes "## What's new`n- Faster search"
#>
param(
    [string]$Blood = "blood",
    [string]$Repo = "Han-Anonymous/Blood-Torlink",
    [string]$Branch = "main",
    [string]$Version = "",
    [string]$Notes = "",
    [string]$Token = $env:GITHUB_TOKEN,
    [string]$Iscc = "",
    [switch]$SkipBuild,
    [switch]$SkipInstaller
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
    if (-not $Version) {
        $manifest = Get-Content -LiteralPath "package.blood" -Raw
        if ($manifest -notmatch 'version:\s*"([^"]+)"') { throw "could not read version from package.blood" }
        $Version = $Matches[1]
    }
    $tag = "v$Version"
    $assetName = "Blood-Torlink-$Version-win64.zip"
    $exeAssetName = "Blood-Torlink-$Version-win64.exe"
    $setupAssetName = "Blood-Torlink-Setup-$Version.exe"
    if (-not $Notes) {
        $Notes = "## Torlink Desktop $tag`n`nExisting Torlink Desktop 0.2.1+ installations update automatically in the background; the standalone ``$exeAssetName`` is the asset the in-app updater downloads and verifies. Portable users can also download **$assetName**, extract it, and run ``torlink.exe``."
    }

    if (-not $Token) {
        $cred = "protocol=https`nhost=github.com`n`n" | & git credential fill 2>$null
        $Token = (($cred | Where-Object { $_ -like 'password=*' } | Select-Object -First 1) -replace '^password=', '')
    }
    if (-not $Token) { throw "GitHub token not found. Set GITHUB_TOKEN or sign in with Git Credential Manager." }

    if (-not $SkipBuild) {
        & (Join-Path $PSScriptRoot "build.ps1") -Blood $Blood
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
    foreach ($f in @(
        "dist\torlink.exe", "dist\torlink-cli.exe",
        "dist\tools\aria2c.exe", "dist\tools\aria2c-COPYING.txt", "dist\tools\aria2c-AUTHORS.txt",
        "dist\tools\mpv.exe", "dist\tools\mpv-COPYING.txt", "dist\tools\mpv-Copyright.txt", "dist\tools\mpv-README.txt",
        "dist\tools\tinyasr.exe", "dist\tools\tinyasr-LICENSE.txt"
    )) {
        if (-not (Test-Path -LiteralPath $f)) { throw "missing portable build file: $f (run scripts\build.ps1 first)" }
    }
    $setupPath = Join-Path $root "dist\$setupAssetName"
    if (-not $SkipInstaller) {
        & (Join-Path $PSScriptRoot "installer.ps1") -Iscc $Iscc -Version $Version
        if (-not (Test-Path -LiteralPath $setupPath)) { throw "missing installer output: $setupPath" }
    }

    $zip = Join-Path $env:TEMP $assetName
    if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
    Compress-Archive -LiteralPath @(
        (Join-Path $root "dist\torlink.exe"),
        (Join-Path $root "dist\torlink-cli.exe"),
        (Join-Path $root "dist\tools")
    ) -DestinationPath $zip -CompressionLevel Optimal
    Write-Host "Packaged $zip ($([math]::Round((Get-Item $zip).Length / 1MB, 2)) MB)"

    $headers = @{
        Authorization          = "Bearer $Token"
        Accept                 = "application/vnd.github+json"
        "X-GitHub-Api-Version" = "2022-11-28"
        "User-Agent"           = "torlink-release"
    }
    $body = @{
        tag_name         = $tag
        target_commitish = $Branch
        name             = "Torlink Desktop $tag"
        body             = $Notes
        draft            = $false
        prerelease       = $false
    } | ConvertTo-Json -Depth 4
    try {
        $release = Invoke-RestMethod -Method Post -Uri "https://api.github.com/repos/$Repo/releases" -Headers $headers -ContentType "application/json" -Body $body
    } catch {
        $detail = $_.ErrorDetails.Message
        throw "could not create release ${tag}: $detail"
    }
    Write-Host "Created release $($release.html_url)"

    $uploadUrl = "https://uploads.github.com/repos/$Repo/releases/$($release.id)/assets?name=$([uri]::EscapeDataString($assetName))"
    $bytes = [System.IO.File]::ReadAllBytes($zip)
    $asset = Invoke-RestMethod -Method Post -Uri $uploadUrl -Headers $headers -ContentType "application/zip" -Body $bytes
    Write-Host "Uploaded $($asset.name) ($([math]::Round($asset.size / 1MB, 2)) MB)"

    # Standalone exe asset: downloaded and verified by the in-app automatic updater.
    $exeUploadUrl = "https://uploads.github.com/repos/$Repo/releases/$($release.id)/assets?name=$([uri]::EscapeDataString($exeAssetName))"
    $exeBytes = [System.IO.File]::ReadAllBytes((Join-Path $root "dist\torlink.exe"))
    $exeAsset = Invoke-RestMethod -Method Post -Uri $exeUploadUrl -Headers $headers -ContentType "application/octet-stream" -Body $exeBytes
    Write-Host "Uploaded $($exeAsset.name) ($([math]::Round($exeAsset.size / 1MB, 2)) MB, $($exeAsset.digest))"

    # Native player asset: auto-updated installs fetch this once into %LOCALAPPDATA%\torlink\tools.
    $mpvUploadUrl = "https://uploads.github.com/repos/$Repo/releases/$($release.id)/assets?name=$([uri]::EscapeDataString('mpv.exe'))"
    $mpvBytes = [System.IO.File]::ReadAllBytes((Join-Path $root "dist\tools\mpv.exe"))
    $mpvAsset = Invoke-RestMethod -Method Post -Uri $mpvUploadUrl -Headers $headers -ContentType "application/octet-stream" -Body $mpvBytes
    Write-Host "Uploaded $($mpvAsset.name) ($([math]::Round($mpvAsset.size / 1MB, 2)) MB, $($mpvAsset.digest))"

    # TinyASR helper asset: auto-updated installs fetch this once into %LOCALAPPDATA%\torlink\tools.
    $asrUploadUrl = "https://uploads.github.com/repos/$Repo/releases/$($release.id)/assets?name=$([uri]::EscapeDataString('tinyasr.exe'))"
    $asrBytes = [System.IO.File]::ReadAllBytes((Join-Path $root "dist\tools\tinyasr.exe"))
    $asrAsset = Invoke-RestMethod -Method Post -Uri $asrUploadUrl -Headers $headers -ContentType "application/octet-stream" -Body $asrBytes
    Write-Host "Uploaded $($asrAsset.name) ($([math]::Round($asrAsset.size / 1MB, 2)) MB, $($asrAsset.digest))"

    # Windows installer asset (Inno Setup): per-user install, shortcuts, background service.
    if (Test-Path -LiteralPath $setupPath) {
        $setupUploadUrl = "https://uploads.github.com/repos/$Repo/releases/$($release.id)/assets?name=$([uri]::EscapeDataString($setupAssetName))"
        $setupBytes = [System.IO.File]::ReadAllBytes($setupPath)
        $setupAsset = Invoke-RestMethod -Method Post -Uri $setupUploadUrl -Headers $headers -ContentType "application/octet-stream" -Body $setupBytes
        Write-Host "Uploaded $($setupAsset.name) ($([math]::Round($setupAsset.size / 1MB, 2)) MB, $($setupAsset.digest))"
    }
    Write-Host "Release page: $($release.html_url)"
}
finally {
    Pop-Location
}

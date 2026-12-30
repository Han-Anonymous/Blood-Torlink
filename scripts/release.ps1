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
    [switch]$SkipBuild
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
    if (-not $Notes) {
        $Notes = "## Torlink Desktop $tag`n`nPortable Windows x64 build. Download **$assetName**, extract it, and run ``torlink.exe``.`n`nTorlink Desktop checks this release feed on launch; you can also press **Check for updates** in Settings."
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
    foreach ($f in @("dist\torlink.exe", "dist\tools\aria2c.exe", "dist\tools\aria2c-COPYING.txt", "dist\tools\aria2c-AUTHORS.txt")) {
        if (-not (Test-Path -LiteralPath $f)) { throw "missing portable build file: $f (run scripts\build.ps1 first)" }
    }

    $zip = Join-Path $env:TEMP $assetName
    if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
    Compress-Archive -LiteralPath @(
        (Join-Path $root "dist\torlink.exe"),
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
    Write-Host "Release page: $($release.html_url)"
}
finally {
    Pop-Location
}

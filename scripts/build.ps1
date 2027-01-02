#requires -Version 5.1
<#
.SYNOPSIS
    Check, test, lint and build Torlink Desktop, then refresh the portable dist folder.
.EXAMPLE
    pwsh -File scripts\build.ps1
    pwsh -File scripts\build.ps1 -Blood C:\tools\blood\bin\blood.exe
#>
param(
    [string]$Blood = "blood",
    [string]$OutputDir = "dist"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
    $bloodExe = (Get-Command $Blood -ErrorAction SilentlyContinue).Source
    if (-not $bloodExe -and (Test-Path -LiteralPath $Blood)) { $bloodExe = (Resolve-Path -LiteralPath $Blood).Path }
    if (-not $bloodExe) { throw "blood executable not found: $Blood (use -Blood C:\path\to\blood.exe)" }

    & $bloodExe check
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    & $bloodExe test
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    & $bloodExe lint
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    & $bloodExe build torlink.main -o torlink.exe
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    Push-Location (Join-Path $root "cli-launcher")
    try {
        & $bloodExe check
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        & $bloodExe build launcher.main -o ..\torlink-cli.exe
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
    finally {
        Pop-Location
    }

    & (Join-Path $PSScriptRoot "fetch-mpv.ps1")

    foreach ($f in @(
        "tools\aria2c.exe", "tools\aria2c-COPYING.txt", "tools\aria2c-AUTHORS.txt",
        "tools\mpv.exe", "tools\mpv-COPYING.txt", "tools\mpv-Copyright.txt", "tools\mpv-README.txt",
        "tools\tinyasr.exe", "tools\tinyasr-LICENSE.txt"
    )) {
        if (-not (Test-Path -LiteralPath $f)) { throw "missing bundled file: $f" }
    }
    $dist = Join-Path $root $OutputDir
    New-Item -ItemType Directory -Force -Path (Join-Path $dist "tools") | Out-Null
    Copy-Item -LiteralPath "torlink.exe" -Destination (Join-Path $dist "torlink.exe") -Force
    Copy-Item -LiteralPath "torlink-cli.exe" -Destination (Join-Path $dist "torlink-cli.exe") -Force
    foreach ($f in @(
        "aria2c.exe", "aria2c-COPYING.txt", "aria2c-AUTHORS.txt",
        "mpv.exe", "mpv-COPYING.txt", "mpv-Copyright.txt", "mpv-README.txt",
        "tinyasr.exe", "tinyasr-LICENSE.txt"
    )) {
        Copy-Item -LiteralPath (Join-Path "tools" $f) -Destination (Join-Path (Join-Path $dist "tools") $f) -Force
    }
    Write-Host "Built $(Join-Path $dist 'torlink.exe')"
}
finally {
    Pop-Location
}

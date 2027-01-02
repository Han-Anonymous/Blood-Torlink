#requires -Version 5.1
<#
.SYNOPSIS
    Builds the Torlink Desktop Windows installer with Inno Setup.
.DESCRIPTION
    Reads the version from package.blood and compiles installer\Torlink.iss into
    dist\Blood-Torlink-Setup-<version>.exe. Requires Inno Setup 6 (ISCC.exe) via -Iscc,
    $env:INNO_SETUP_ISCC, or a standard install location. Run scripts\build.ps1 first.
.EXAMPLE
    pwsh -File scripts\installer.ps1 -Iscc "C:\Program Files (x86)\Inno Setup 6\ISCC.exe"
    pwsh -File scripts\installer.ps1 -Iscc "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe"
#>
param(
    [string]$Iscc = "",
    [string]$Version = ""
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
    $candidates = @()
    if ($Iscc) { $candidates += $Iscc }
    if ($env:INNO_SETUP_ISCC) { $candidates += $env:INNO_SETUP_ISCC }
    $candidates += @(
        (Join-Path $env:LOCALAPPDATA "Programs\Inno Setup 6\ISCC.exe"),
        "C:\Program Files (x86)\Inno Setup 6\ISCC.exe",
        "C:\Program Files\Inno Setup 6\ISCC.exe"
    )
    $isccExe = ""
    foreach ($c in $candidates) {
        if ($c -and (Test-Path -LiteralPath $c)) { $isccExe = (Resolve-Path -LiteralPath $c).Path; break }
    }
    if (-not $isccExe) {
        $cmd = Get-Command ISCC.exe -ErrorAction SilentlyContinue
        if ($cmd) { $isccExe = $cmd.Source }
    }
    if (-not $isccExe) {
        throw "ISCC.exe not found. Install Inno Setup 6 (https://jrsoftware.org/isdl.php) or pass -Iscc <path> / set INNO_SETUP_ISCC."
    }
    foreach ($f in @(
        "dist\torlink.exe", "dist\torlink-cli.exe",
        "dist\tools\aria2c.exe", "dist\tools\aria2c-COPYING.txt", "dist\tools\aria2c-AUTHORS.txt",
        "dist\tools\mpv.exe", "dist\tools\mpv-COPYING.txt", "dist\tools\mpv-Copyright.txt", "dist\tools\mpv-README.txt",
        "dist\tools\tinyasr.exe", "dist\tools\tinyasr-LICENSE.txt",
        "README.md", "THIRD-PARTY.md"
    )) {
        if (-not (Test-Path -LiteralPath $f)) { throw "missing installer input: $f (run scripts\build.ps1 first)" }
    }
    $iss = Join-Path $root "installer\Torlink.iss"
    & $isccExe "/DMyAppVersion=$Version" $iss
    if ($LASTEXITCODE -ne 0) { throw "Inno Setup compiler failed with exit code $LASTEXITCODE" }
    $out = Join-Path $root "dist\Blood-Torlink-Setup-$Version.exe"
    if (-not (Test-Path -LiteralPath $out)) { throw "installer output not found: $out" }
    Write-Host "Built installer $out ($([math]::Round((Get-Item -LiteralPath $out).Length / 1MB, 2)) MB)"
}
finally {
    Pop-Location
}

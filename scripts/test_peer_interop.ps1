# End-to-end isolated-profile test for the multi-machine peer mesh.
# Uses temp LOCALAPPDATA profiles and unique localhost ports so it never touches
# the user's installed Torlink profiles or aria2 instance.
param(
    [string]$Exe = (Join-Path (Split-Path -Parent $PSScriptRoot) 'torlink.exe'),
    [switch]$KeepTemp
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Security
if (!(Test-Path $Exe)) { throw "torlink.exe not found: $Exe" }
$Exe = (Resolve-Path $Exe).Path
$tmpBase = Join-Path $env:LOCALAPPDATA 'Temp\opencode'
if (!(Test-Path $tmpBase)) { $tmpBase = $env:TEMP }
$root = Join-Path $tmpBase ('peer-interop-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))

function New-FreePort {
    $l = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback, 0)
    $l.Start(); $p = $l.LocalEndpoint.Port; $l.Stop(); return $p
}
function Set-ProfileEnv([string]$profile, [hashtable]$extra) {
    $env:LOCALAPPDATA = Join-Path $root "$profile\local"
    $env:TORLINK_MULTI_INSTANCE = '1'
    if ($extra) { foreach ($k in $extra.Keys) { Set-Item -Path "env:$k" -Value $extra[$k] } }
}
function Clear-ProfileEnv {
    $env:LOCALAPPDATA = $oldLocal
    $env:TORLINK_MULTI_INSTANCE = $oldMulti
    foreach ($k in @('TORLINK_RPC_PORT', 'TORLINK_RPC_SECRET', 'TORLINK_ARIA2_BT_PORT')) {
        if ($oldEnv.ContainsKey($k)) { Set-Item -Path "env:$k" -Value $oldEnv[$k] } else { Remove-Item "env:$k" -ErrorAction SilentlyContinue }
    }
}
function Invoke-TorlinkCli([string]$profile, [string[]]$argList, [hashtable]$extra = $null) {
    Set-ProfileEnv $profile $extra
    try {
        $p = Start-Process -FilePath $Exe -ArgumentList $argList -PassThru -Wait
        return $p.ExitCode
    } finally { Clear-ProfileEnv }
}
function Start-TorlinkProcess([string]$profile, [string[]]$argList, [hashtable]$extra = $null) {
    Set-ProfileEnv $profile $extra
    try { return Start-Process -FilePath $Exe -ArgumentList $argList -PassThru }
    finally { Clear-ProfileEnv }
}
function Wait-Server([string]$profile, [int]$port, [int]$timeoutMs = 15000) {
    $statusPath = Join-Path $root "$profile\local\torlink\data\serve-status.json"
    $deadline = [DateTime]::UtcNow.AddMilliseconds($timeoutMs)
    while ([DateTime]::UtcNow -lt $deadline) {
        if (Test-Path $statusPath) {
            try {
                $st = Get-Content $statusPath -Raw | ConvertFrom-Json
                if ($st.running -and $st.api -eq 12 -and $st.port -eq $port) { return $st }
            } catch {}
        }
        Start-Sleep -Milliseconds 150
    }
    throw "Server profile $profile did not become ready on port $port"
}
function Stop-ProcessSafe($proc) {
    if ($proc -and -not $proc.HasExited) { try { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue } catch {} }
}
function Get-ProfileFile([string]$profile, [string]$relative) {
    Join-Path $root "$profile\local\torlink\$relative"
}
function Read-DpapiHex([string]$hex) {
    if ([string]::IsNullOrEmpty($hex)) { return '' }
    $bytes = [byte[]]::new($hex.Length / 2)
    for ($i = 0; $i -lt $bytes.Length; $i++) { $bytes[$i] = [Convert]::ToByte($hex.Substring($i * 2, 2), 16) }
    $plain = [System.Security.Cryptography.ProtectedData]::Unprotect($bytes, $null, [System.Security.Cryptography.DataProtectionScope]::CurrentUser)
    return [Text.Encoding]::UTF8.GetString($plain)
}
function Assert($cond, [string]$msg) { if (-not $cond) { throw "ASSERT FAILED: $msg" } }

$oldLocal = $env:LOCALAPPDATA
$oldMulti = $env:TORLINK_MULTI_INSTANCE
$oldEnv = @{}
foreach ($k in @('TORLINK_RPC_PORT', 'TORLINK_RPC_SECRET', 'TORLINK_ARIA2_BT_PORT')) {
    $v = [Environment]::GetEnvironmentVariable($k)
    if ($null -ne $v) { $oldEnv[$k] = $v }
}
$procs = @()
$python = $null
$spawnedAria = $null
$tempRootCreated = $false
try {
    $ports = @{ a = (New-FreePort); b = (New-FreePort); c = (New-FreePort); web = (New-FreePort) }
    $rpcA = New-FreePort
    $rpcB = New-FreePort
    $rpcC = New-FreePort
    $rpcSecret = 'interop-secret'
    $btPort = "$((New-FreePort))-$((New-FreePort))"
    $tmpRoot = $root
    foreach ($n in @('a', 'b', 'c')) {
        $data = Join-Path $root "$n\local\torlink\data"
        New-Item -ItemType Directory -Force -Path $data, (Join-Path $root "$n\local\torlink\library"), (Join-Path $root "$n\local\torlink\config"), (Join-Path $root "$n\dl") | Out-Null
        $sid = ($n * 32)
        $serve = @{ enabled = $false; port = $ports[$n]; username = 'test'; server_id = $sid; server_name = "Machine $($n.ToUpper())" }
        [IO.File]::WriteAllText((Join-Path $data 'serve.json'), ($serve | ConvertTo-Json -Compress))
        $cfg = @{ downloadDir = (Join-Path $root "$n\dl"); sequentialDownload = $true; closeToTray = $false }
        [IO.File]::WriteAllText((Join-Path $root "$n\local\torlink\config\config.json"), ($cfg | ConvertTo-Json -Compress))
    }
    $tempRootCreated = $true
    # Source media on Machine A + sidecar subtitle.
    $alphaDir = Join-Path $root 'a\local\torlink\library\Movies\Alpha (2024)'
    New-Item -ItemType Directory -Force -Path $alphaDir | Out-Null
    $alphaBytes = [byte[]]::new(65536)
    (New-Object Random 1337).NextBytes($alphaBytes)
    [IO.File]::WriteAllBytes((Join-Path $alphaDir 'Alpha (2024).mkv'), $alphaBytes)
    [IO.File]::WriteAllText((Join-Path $alphaDir 'Alpha (2024).en.srt'), "1`r`n00:00:00,500 --> 00:00:02,000`r`nAlpha remote subtitle`r`n")
    # A TMDB/OpenSubtitles secrets for encrypted sync check.
    $streamA = '{"api_key":"tmdb_secret_123","os_api_key":"os_secret_456","lang":"en-US","source":"vidrift","watchlist":[],"playlist":[],"history":[],"watched":[],"recent_searches":[],"not_interested_movies":[]}'
    [IO.File]::WriteAllText((Get-ProfileFile 'a' 'data\stream.json'), $streamA)
    # A library scan before starting the daemon.
    $code = Invoke-TorlinkCli 'a' @('--library-scan', (Join-Path $root 'a\dl'))
    Assert ($code -eq 0) "library scan exit $code"
    # Local web seed for remote download test.
    $webDir = Join-Path $root 'web'
    New-Item -ItemType Directory -Force -Path $webDir | Out-Null
    [IO.File]::WriteAllBytes((Join-Path $webDir 'Omega (2027).mkv'), $alphaBytes)
    $python = Start-Process -FilePath 'python' -ArgumentList @('-m', 'http.server', "$($ports['web'])", '--bind', '127.0.0.1') -WorkingDirectory $webDir -PassThru -WindowStyle Hidden
    Start-Sleep -Milliseconds 700
    # Pairing code on A.
    $exp = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds() + 600
    [IO.File]::WriteAllText((Get-ProfileFile 'a' 'data\peer-pair.txt'), "PAIR0001`t$exp`n")
    $procA = Start-TorlinkProcess 'a' @('--serve') @{ TORLINK_RPC_PORT = "$rpcA"; TORLINK_RPC_SECRET = $rpcSecret; TORLINK_ARIA2_BT_PORT = $btPort }
    $procs += $procA
    $stA = Wait-Server 'a' $ports['a']
    Assert ($stA.peer_paired -eq 0) "expected 0 paired peers initially"
    $code = Invoke-TorlinkCli 'b' @('--peer-pair', "http://127.0.0.1:$($ports['a'])", 'PAIR0001', "http://127.0.0.1:$($ports['b'])") @{ TORLINK_RPC_PORT = "$rpcB"; TORLINK_RPC_SECRET = $rpcSecret; TORLINK_ARIA2_BT_PORT = $btPort }
    Assert ($code -eq 0) "peer pair failed: $code"
    $procB = Start-TorlinkProcess 'b' @('--serve') @{ TORLINK_RPC_PORT = "$rpcB"; TORLINK_RPC_SECRET = $rpcSecret; TORLINK_ARIA2_BT_PORT = $btPort }
    $procs += $procB
    $stB = Wait-Server 'b' $ports['b']
    # Peer auth check using B's identity + shared secret.
    $peerLineB = (Get-Content (Get-ProfileFile 'b' 'data\peers.tsv') | Select-Object -First 1) -split "`t"
    $secretAB = Read-DpapiHex $peerLineB[3]
    $hdr = @{ 'X-Torlink-Peer-Id' = 'b' * 32; 'X-Torlink-Peer-Secret' = $secretAB }
    $unauth = $false
    try { Invoke-WebRequest -Uri "http://127.0.0.1:$($ports['a'])/peer/v1/me" -UseBasicParsing | Out-Null } catch { if ($_.Exception.Response.StatusCode.value__ -eq 401) { $unauth = $true } }
    Assert $unauth "unauthenticated /peer/v1/me should be 401"
    $me = Invoke-WebRequest -Uri "http://127.0.0.1:$($ports['a'])/peer/v1/me" -Headers $hdr -UseBasicParsing
    Assert ($me.StatusCode -eq 200 -and $me.Content -match 'peer-v1') "/peer/v1/me failed"
    $ev = Invoke-WebRequest -Uri "http://127.0.0.1:$($ports['a'])/peer/v1/events" -Headers $hdr -UseBasicParsing
    Assert ($ev.StatusCode -eq 200 -and $ev.Content -match 'events') "/peer/v1/events failed"
    # Wait for library + encrypted secret sync.
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    $libB = ''
    while ([DateTime]::UtcNow -lt $deadline) {
        $p = Get-ProfileFile 'b' 'data\peer-library.tsv'
        if (Test-Path $p) { $libB = Get-Content $p -Raw; if ($libB -match 'Alpha') { break } }
        Start-Sleep -Milliseconds 300
    }
    Assert ($libB -match 'Alpha') "B did not receive remote library"
    $streamBPath = Get-ProfileFile 'b' 'data\stream.json'
    $secretsOk = $false
    $deadline = [DateTime]::UtcNow.AddSeconds(12)
    while ([DateTime]::UtcNow -lt $deadline) {
        try {
            if (!(Test-Path $streamBPath)) { Start-Sleep -Milliseconds 300; continue }
            $sb = Get-Content $streamBPath -Raw | ConvertFrom-Json
            if ($sb.api_key_protected -and $sb.os_api_key_protected) {
                if ((Read-DpapiHex $sb.api_key_protected) -eq 'tmdb_secret_123' -and (Read-DpapiHex $sb.os_api_key_protected) -eq 'os_secret_456') { $secretsOk = $true; break }
            }
        } catch {}
        Start-Sleep -Milliseconds 300
    }
    Assert $secretsOk "encrypted secrets did not arrive at B"
    foreach ($f in @('stream.json', 'peer-sync-records.tsv')) {
        $txt = Get-Content (Get-ProfileFile 'b' "data\$f") -Raw -ErrorAction SilentlyContinue
        Assert ($txt -notmatch 'tmdb_secret_123' -and $txt -notmatch 'os_secret_456') "plaintext secret leaked in $f"
    }
    $libLineB = ($libB -split "`n")[0] -split "`t"
    $alphaRemoteId = $libLineB[1]
    # Remote library + Range stream + subtitle.
    $libResp = Invoke-WebRequest -Uri "http://127.0.0.1:$($ports['a'])/peer/v1/library" -Headers $hdr -UseBasicParsing
    Assert ($libResp.StatusCode -eq 200) "peer library HTTP failed"
    $range = Invoke-WebRequest -Uri "http://127.0.0.1:$($ports['a'])/peer/v1/media/$alphaRemoteId/stream?peer_id=$('b' * 32)&peer_secret=$secretAB" -Headers @{ Range = 'bytes=0-1023' } -UseBasicParsing
    Assert ($range.StatusCode -eq 206 -and $range.RawContentLength -eq 1024) "remote stream range failed"
    $sub = Invoke-WebRequest -Uri "http://127.0.0.1:$($ports['a'])/peer/v1/media/$alphaRemoteId/subtitles/2?peer_id=$('b' * 32)&peer_secret=$secretAB" -UseBasicParsing
    Assert ($sub.StatusCode -eq 200 -and [Text.Encoding]::UTF8.GetString($sub.Content) -match 'Alpha remote subtitle') "remote subtitle failed"
    Write-Host 'ok: pairing, peer auth, library, stream, subtitles, encrypted secrets'
    # Remote download to A's default folder, queued from B.
    $mag = "http://127.0.0.1:$($ports['web'])/Omega%20(2027).mkv"
    $jobId = 'interop01'
    $row = "a" * 32 + "`tMachine A`t$jobId`t`tOmega (2027)`t$mag`tsource`t0`t0`t0`t0`t0`t0`t`t1`t0`n"
    [IO.File]::WriteAllText((Get-ProfileFile 'b' 'data\peer-downloads.tsv'), $row)
    $deadline = [DateTime]::UtcNow.AddSeconds(35)
    $done = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        Start-Sleep -Milliseconds 700
        $rd = Get-Content (Get-ProfileFile 'b' 'data\peer-downloads.tsv') -Raw -ErrorAction SilentlyContinue
        if ($rd) {
            $f = $rd.Trim() -split "`t"
            if ($f.Length -gt 7 -and $f[7] -eq '6') { $done = $true; break }
        }
    }
    Assert $done "remote download did not complete"
    Assert (Test-Path (Join-Path $root 'a\dl\Omega (2027).mkv')) "remote download missing in A export folder"
    Assert (Test-Path (Join-Path $root 'a\local\torlink\library\Movies\Omega (2027)\Omega (2027).mkv')) "remote download was not organized on A"
    $srvA = Get-NetTCPConnection -State Listen -LocalPort $rpcA -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($srvA) { $spawnedAria = $srvA.OwningProcess }
    Write-Host 'ok: remote download ran on A in its default folder and organized'
    # Download to this device (explicit transfer of media + sidecar) from A to B.
    $trRow = "trinterop`t$('a' * 32)`tMachine A`t$alphaRemoteId`tAlpha`t0`t0`t0`t`n"
    [IO.File]::WriteAllText((Get-ProfileFile 'b' 'data\peer-transfers.tsv'), $trRow)
    $destVideo = Join-Path $root 'b\local\torlink\library\Movies\Alpha (2024)\Alpha (2024).mkv'
    $destSub = Join-Path $root 'b\local\torlink\library\Movies\Alpha (2024)\Alpha (2024).eng.srt'
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    $trDone = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        $trTxt = Get-Content (Get-ProfileFile 'b' 'data\peer-transfers.tsv') -Raw -ErrorAction SilentlyContinue
        if ($trTxt -and $trTxt -match "`t2`t" -and (Test-Path $destVideo) -and (Test-Path $destSub)) { $trDone = $true; break }
        Start-Sleep -Milliseconds 400
    }
    Assert $trDone "transfer did not copy video + sidecar"
    Assert ((Get-FileHash $destVideo).Hash -eq (Get-FileHash (Join-Path $alphaDir 'Alpha (2024).mkv')).Hash) "transferred media mismatch"
    $bServeLib = Get-Content (Get-ProfileFile 'b' 'data\serve-library.tsv') -Raw -ErrorAction SilentlyContinue
    Assert ($bServeLib -match 'Alpha') "transferred item not rescanned into B library"
    Write-Host 'ok: Download to this device copied media + sidecar and rescanned'
    # Bidirectional user settings + watchlist + progress sync via running daemons.
    $cfgA = [ordered]@{ downloadDir = (Join-Path $root 'a\dl'); sequentialDownload = $false; closeToTray = $true; aiProvider = 'hermes'; aiModel = 'model-a2' }
    [IO.File]::WriteAllText((Join-Path $root 'a\local\torlink\config\config.json'), ($cfgA | ConvertTo-Json -Compress))
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    $cfgSynced = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        try {
            $cb = Get-Content (Join-Path $root 'b\local\torlink\config\config.json') -Raw | ConvertFrom-Json
            if ($cb.sequentialDownload -eq $false -and $cb.closeToTray -eq $true -and $cb.aiModel -eq 'model-a2' -and $cb.downloadDir -eq (Join-Path $root 'b\dl')) { $cfgSynced = $true; break }
        } catch {}
        Start-Sleep -Milliseconds 300
    }
    Assert $cfgSynced "A settings did not sync to B (or B downloadDir was overwritten)"
    $alphaItemA = ((Get-Content (Get-ProfileFile 'a' 'data\serve-library.tsv') | Select-Object -First 1) -split "`t")[1]
    [IO.File]::AppendAllText((Get-ProfileFile 'a' 'data\serve-state.tsv'), "$alphaItemA`t4200000`t0`t1`t1798825000`n")
    $deadline = [DateTime]::UtcNow.AddSeconds(12)
    $stateSynced = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        $statePathB = Get-ProfileFile 'b' 'data\serve-state.tsv'
        if (Test-Path $statePathB) {
            $row = Select-String -Path $statePathB -Pattern "^$alphaItemA\b" -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($row -and $row.Line -match '4200000\t0\t1') { $stateSynced = $true; break }
        }
        Start-Sleep -Milliseconds 300
    }
    Assert $stateSynced "progress/favorite state did not sync from A to B"
    # Concurrent offline watchlist edits: A adds 101+404, B adds 202; remove 101 on A.
    function Write-Watchlist([string]$prof, [int[]]$ids) {
        $wl = @(); foreach ($id in $ids) { $wl += [ordered]@{ id = $id; media_type = 'movie'; title = "Movie $id" } }
        $obj = [ordered]@{ api_key = ''; api_key_protected = ''; os_api_key = ''; os_api_key_protected = ''; lang = 'en-US'; source = 'vidrift'; watchlist = $wl; playlist = @(); history = @(); watched = @(); recent_searches = @(); not_interested_movies = @() }
        [IO.File]::WriteAllText((Get-ProfileFile $prof 'data\stream.json'), ($obj | ConvertTo-Json -Depth 6 -Compress))
    }
    Write-Watchlist 'a' @(101, 404)
    Write-Watchlist 'b' @(202)
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    $wlMerged = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        try {
            $ja = Get-Content (Get-ProfileFile 'a' 'data\stream.json') -Raw | ConvertFrom-Json
            $jb = Get-Content (Get-ProfileFile 'b' 'data\stream.json') -Raw | ConvertFrom-Json
            $ia = @($ja.watchlist | ForEach-Object { $_.id } | Sort-Object) -join ','
            $ib = @($jb.watchlist | ForEach-Object { $_.id } | Sort-Object) -join ','
            if ($ia -eq '101,202,404' -and $ib -eq '101,202,404') { $wlMerged = $true; break }
        } catch {}
        Start-Sleep -Milliseconds 300
    }
    Assert $wlMerged "watchlist additions did not converge across A and B"
    Write-Watchlist 'a' @(202, 404)
    $deadline = [DateTime]::UtcNow.AddSeconds(12)
    $wlDeleted = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        try {
            $ja = Get-Content (Get-ProfileFile 'a' 'data\stream.json') -Raw | ConvertFrom-Json
            $jb = Get-Content (Get-ProfileFile 'b' 'data\stream.json') -Raw | ConvertFrom-Json
            $ia = @($ja.watchlist | ForEach-Object { $_.id } | Sort-Object) -join ','
            $ib = @($jb.watchlist | ForEach-Object { $_.id } | Sort-Object) -join ','
            if ($ia -eq '202,404' -and $ib -eq '202,404') { $wlDeleted = $true; break }
        } catch {}
        Start-Sleep -Milliseconds 300
    }
    Assert $wlDeleted "watchlist deletion tombstone did not converge"
    Write-Host 'ok: settings, state, watchlist union and deletion tombstones converged'
    # Three-machine pairwise mesh: C pairs with A and B, syncs library/settings.
    $exp = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds() + 600
    [IO.File]::WriteAllText((Get-ProfileFile 'a' 'data\peer-pair.txt'), "PAIR0002`t$exp`n")
    $code = Invoke-TorlinkCli 'c' @('--peer-pair', "http://127.0.0.1:$($ports['a'])", 'PAIR0002', "http://127.0.0.1:$($ports['c'])") @{ TORLINK_RPC_PORT = "$rpcC"; TORLINK_RPC_SECRET = $rpcSecret; TORLINK_ARIA2_BT_PORT = $btPort }
    Assert ($code -eq 0) "C pairing with A failed"
    [IO.File]::WriteAllText((Get-ProfileFile 'b' 'data\peer-pair.txt'), "PAIR0003`t$exp`n")
    $code = Invoke-TorlinkCli 'c' @('--peer-pair', "http://127.0.0.1:$($ports['b'])", 'PAIR0003', "http://127.0.0.1:$($ports['c'])") @{ TORLINK_RPC_PORT = "$rpcC"; TORLINK_RPC_SECRET = $rpcSecret; TORLINK_ARIA2_BT_PORT = $btPort }
    Assert ($code -eq 0) "C pairing with B failed"
    $procC = Start-TorlinkProcess 'c' @('--serve') @{ TORLINK_RPC_PORT = "$rpcC"; TORLINK_RPC_SECRET = $rpcSecret; TORLINK_ARIA2_BT_PORT = $btPort }
    $procs += $procC
    $stC = Wait-Server 'c' $ports['c']
    $deadline = [DateTime]::UtcNow.AddSeconds(18)
    $meshOk = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        try {
            $stA = Get-Content (Get-ProfileFile 'a' 'data\serve-status.json') -Raw | ConvertFrom-Json
            $stB = Get-Content (Get-ProfileFile 'b' 'data\serve-status.json') -Raw | ConvertFrom-Json
            $stC = Get-Content (Get-ProfileFile 'c' 'data\serve-status.json') -Raw | ConvertFrom-Json
            $libC = Get-Content (Get-ProfileFile 'c' 'data\peer-library.tsv') -Raw -ErrorAction SilentlyContinue
            $cCfg = Get-Content (Join-Path $root 'c\local\torlink\config\config.json') -Raw | ConvertFrom-Json
            if ($stA.peer_paired -eq 2 -and $stB.peer_paired -eq 2 -and $stC.peer_paired -eq 2 -and $stC.peers_online -eq 2 -and $libC -match 'Alpha' -and $cCfg.aiModel -eq 'model-a2' -and $cCfg.downloadDir -eq (Join-Path $root 'c\dl')) { $meshOk = $true; break }
        } catch {}
        Start-Sleep -Milliseconds 400
    }
    Assert $meshOk "three-machine mesh did not converge (pair counts, library, settings, local downloadDir)"
    # C downloads a remote item through A as its download destination (offline queue + reconnect already exercised via sync-once).
    Write-Host 'ok: three-machine pairwise mesh converged (2 peers each, library + settings)'
    Write-Host 'PASS: peer interop test complete'
} finally {
    foreach ($p in $procs) { Stop-ProcessSafe $p }
    if ($python -and -not $python.HasExited) { Stop-ProcessSafe $python }
    foreach ($port in @($rpcA, $rpcB, $rpcC)) {
        if (!$port) { continue }
        $listener = Get-NetTCPConnection -State Listen -LocalPort $port -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($listener) { Stop-Process -Id $listener.OwningProcess -Force -ErrorAction SilentlyContinue }
    }
    if ($spawnedAria) { Stop-Process -Id $spawnedAria -Force -ErrorAction SilentlyContinue }
    Clear-ProfileEnv
    if ($tempRootCreated -and -not $KeepTemp) { try { Remove-Item -Recurse -Force $root -ErrorAction SilentlyContinue } catch {} }
}

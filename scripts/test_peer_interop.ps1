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
    foreach ($k in @('TORLINK_RPC_PORT', 'TORLINK_RPC_SECRET', 'TORLINK_ARIA2_BT_PORT', 'TORLINK_PEER_TRANSFER_CHUNK_DELAY_MS')) {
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
                if ($st.running -and $st.api -eq 13 -and $st.port -eq $port) { return $st }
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
function ConvertTo-Hex([byte[]]$bytes) {
    return ([BitConverter]::ToString($bytes)).Replace('-', '').ToLowerInvariant()
}
function Get-HmacHex([string]$key, [string]$message) {
    $h = [System.Security.Cryptography.HMACSHA256]::new([Text.Encoding]::UTF8.GetBytes($key))
    return ConvertTo-Hex ($h.ComputeHash([Text.Encoding]::UTF8.GetBytes($message)))
}
function New-SignedHeaders([string]$method, [string]$pathAndQuery, [string]$peerId, [string]$secret, [string]$body = '') {
    $q = $pathAndQuery.IndexOf('?')
    if ($q -ge 0) { $path = $pathAndQuery.Substring(0, $q); $query = $pathAndQuery.Substring($q + 1) }
    else { $path = $pathAndQuery; $query = '' }
    $ts = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
    $nonce = ConvertTo-Hex ([Security.Cryptography.RandomNumberGenerator]::GetBytes(16))
    $canonical = "$method`n$path`n$query`n$ts`n$nonce`n$body"
    $sig = Get-HmacHex $secret $canonical
    return @{
        'X-Torlink-Peer-Id'   = $peerId
        'X-Torlink-Timestamp' = "$ts"
        'X-Torlink-Nonce'     = $nonce
        'X-Torlink-Signature' = $sig
    }
}
function New-SignedMediaUrl([string]$base, [string]$path, [string]$peerId, [string]$secret, [int]$ttl = 300) {
    $exp = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds() + $ttl
    $nonce = ConvertTo-Hex ([Security.Cryptography.RandomNumberGenerator]::GetBytes(16))
    $sig = Get-HmacHex $secret "media`n$peerId`n$path`n$exp`n$nonce"
    return "${base}${path}?peer_id=${peerId}&exp=${exp}&nonce=${nonce}&sig=${sig}"
}
function Assert($cond, [string]$msg) { if (-not $cond) { throw "ASSERT FAILED: $msg" } }

$oldLocal = $env:LOCALAPPDATA
$oldMulti = $env:TORLINK_MULTI_INSTANCE
$oldEnv = @{}
foreach ($k in @('TORLINK_RPC_PORT', 'TORLINK_RPC_SECRET', 'TORLINK_ARIA2_BT_PORT', 'TORLINK_PEER_TRANSFER_CHUNK_DELAY_MS')) {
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
    $omegaBytes = [byte[]]::new(4 * 1024 * 1024)
    (New-Object Random 4242).NextBytes($omegaBytes)
    [IO.File]::WriteAllBytes((Join-Path $webDir 'Omega (2027).mkv'), $omegaBytes)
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
    $procB = Start-TorlinkProcess 'b' @('--serve') @{ TORLINK_RPC_PORT = "$rpcB"; TORLINK_RPC_SECRET = $rpcSecret; TORLINK_ARIA2_BT_PORT = $btPort; TORLINK_PEER_TRANSFER_CHUNK_DELAY_MS = '30' }
    $procs += $procB
    $stB = Wait-Server 'b' $ports['b']
    # Peer auth check using B's identity + shared secret.
    $peerLineB = (Get-Content (Get-ProfileFile 'b' 'data\peers.tsv') | Select-Object -First 1) -split "`t"
    $peerLineA = (Get-Content (Get-ProfileFile 'a' 'data\peers.tsv') | Select-Object -First 1) -split "`t"
    Assert ($peerLineA[1] -eq 'Machine B') "A should label paired machine as Machine B (got '$($peerLineA[1])')"
    Assert ($peerLineB[1] -eq 'Machine A') "B should label paired machine as Machine A (got '$($peerLineB[1])')"
    $secretAB = Read-DpapiHex $peerLineB[3]
    $bId = 'b' * 32
    $aBase = "http://127.0.0.1:$($ports['a'])"
    $unauth = $false
    try { Invoke-WebRequest -Uri "$aBase/peer/v1/me" -UseBasicParsing | Out-Null } catch { if ($_.Exception.Response.StatusCode.value__ -eq 401) { $unauth = $true } }
    Assert $unauth "unauthenticated /peer/v1/me should be 401"
    $oldStatic = $false
    try { Invoke-WebRequest -Uri "$aBase/peer/v1/me" -Headers @{ 'X-Torlink-Peer-Id' = $bId; 'X-Torlink-Peer-Secret' = $secretAB } -UseBasicParsing | Out-Null } catch { if ($_.Exception.Response.StatusCode.value__ -eq 401) { $oldStatic = $true } }
    Assert $oldStatic "legacy static peer secret header must be rejected"
    $meHdr = New-SignedHeaders 'GET' '/peer/v1/me' $bId $secretAB
    $me = Invoke-WebRequest -Uri "$aBase/peer/v1/me" -Headers $meHdr -UseBasicParsing
    Assert ($me.StatusCode -eq 200 -and $me.Content -match 'peer-v1') "/peer/v1/me signed failed"
    $replayed = $false
    try { Invoke-WebRequest -Uri "$aBase/peer/v1/me" -Headers $meHdr -UseBasicParsing | Out-Null } catch { if ($_.Exception.Response.StatusCode.value__ -eq 401) { $replayed = $true } }
    Assert $replayed "replayed signed peer request must be rejected"
    $ev = Invoke-WebRequest -Uri "$aBase/peer/v1/events" -Headers (New-SignedHeaders 'GET' '/peer/v1/events' $bId $secretAB) -UseBasicParsing
    Assert ($ev.StatusCode -eq 200 -and $ev.Content -match 'events') "/peer/v1/events signed failed"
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
    # Remote library + Range stream + subtitle (signed short-lived media tokens).
    $libResp = Invoke-WebRequest -Uri "$aBase/peer/v1/library" -Headers (New-SignedHeaders 'GET' '/peer/v1/library' $bId $secretAB) -UseBasicParsing
    Assert ($libResp.StatusCode -eq 200) "peer library HTTP failed"
    $streamUrl = New-SignedMediaUrl $aBase "/peer/v1/media/$alphaRemoteId/stream" $bId $secretAB
    $range = Invoke-WebRequest -Uri $streamUrl -Headers @{ Range = 'bytes=0-1023' } -UseBasicParsing
    Assert ($range.StatusCode -eq 206 -and $range.RawContentLength -eq 1024) "remote stream range failed"
    $oldQuery = $false
    try { Invoke-WebRequest -Uri "$aBase/peer/v1/media/$alphaRemoteId/stream?peer_id=$bId&peer_secret=$secretAB" -UseBasicParsing | Out-Null } catch { if ($_.Exception.Response.StatusCode.value__ -eq 401) { $oldQuery = $true } }
    Assert $oldQuery "legacy peer_secret media query must be rejected"
    $subUrl = New-SignedMediaUrl $aBase "/peer/v1/media/$alphaRemoteId/subtitles/2" $bId $secretAB
    $sub = Invoke-WebRequest -Uri $subUrl -UseBasicParsing
    Assert ($sub.StatusCode -eq 200 -and [Text.Encoding]::UTF8.GetString($sub.Content) -match 'Alpha remote subtitle') "remote subtitle failed"
    Write-Host 'ok: pairing, signed HMAC/replay-protected auth, signed media tokens, library, stream, subtitles, encrypted secrets'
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
    # Pre-seed a partial .part file to exercise Range resume on the transfer path.
    $destDir = Join-Path $root 'b\local\torlink\library\Movies\Alpha (2024)'
    New-Item -ItemType Directory -Force -Path $destDir | Out-Null
    $destVideo = Join-Path $destDir 'Alpha (2024).mkv'
    $partVideo = "$destVideo.part"
    [IO.File]::WriteAllBytes($partVideo, ($alphaBytes[0..19999]))
    $destSub = Join-Path $destDir 'Alpha (2024).eng.srt'
    $trRow = "trinterop`t$('a' * 32)`tMachine A`t$alphaRemoteId`tAlpha`t0`t0`t0`t`n"
    [IO.File]::WriteAllText((Get-ProfileFile 'b' 'data\peer-transfers.tsv'), $trRow)
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    $trDone = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        $trTxt = Get-Content (Get-ProfileFile 'b' 'data\peer-transfers.tsv') -Raw -ErrorAction SilentlyContinue
        if ($trTxt -and $trTxt -match "`t2`t" -and (Test-Path $destVideo) -and (Test-Path $destSub)) { $trDone = $true; break }
        Start-Sleep -Milliseconds 400
    }
    Assert $trDone "transfer did not copy video + sidecar"
    Assert ((Get-FileHash $destVideo).Hash -eq (Get-FileHash (Join-Path $alphaDir 'Alpha (2024).mkv')).Hash) "resumed transfer media mismatch"
    Assert (!(Test-Path $partVideo)) "partial transfer file was not promoted to final destination"
    $bServeLib = Get-Content (Get-ProfileFile 'b' 'data\serve-library.tsv') -Raw -ErrorAction SilentlyContinue
    Assert ($bServeLib -match 'Alpha') "transferred item not rescanned into B library"
    Write-Host 'ok: Download to this device resumed from partial Range file, copied media + sidecar and rescanned'
    # Enhanced-audio duplicate replace flow: A marks Alpha enhanced, B pulls via dest override.
    $alphaA = Join-Path $alphaDir 'Alpha (2024).mkv'
    $alphaEnhMarker = "$alphaA.torlink-enhanced"
    [IO.File]::WriteAllText($alphaEnhMarker, "normalized-v1`n")
    [IO.File]::AppendAllText((Get-ProfileFile 'a' 'data\serve-control.txt'), "rescan`n")
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    $enhSeen = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        $pl = Get-ProfileFile 'b' 'data\peer-library.tsv'
        if (Test-Path $pl) {
            $line = (Get-Content $pl | Where-Object { $_ -match "`tAlpha`t" } | Select-Object -First 1)
            if ($line) {
                $parts = $line -split "`t"
                if ($parts.Length -gt 22 -and $parts[22] -eq '1') { $enhSeen = $true; break }
            }
        }
        Start-Sleep -Milliseconds 300
    }
    Assert $enhSeen "B did not receive enhanced_audio flag for Alpha"
    $oldB = [byte[]]::new(4096)
    [IO.File]::WriteAllBytes($destVideo, $oldB)
    Remove-Item -LiteralPath "$destVideo.torlink-enhanced" -Force -ErrorAction SilentlyContinue
    $trRep = "trreplace01`t$('a' * 32)`tMachine A`t$alphaRemoteId`tAlpha`t0`t0`t0`t`t$destVideo`n"
    [IO.File]::WriteAllText((Get-ProfileFile 'b' 'data\peer-transfers.tsv'), $trRep)
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    $repDone = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        $trTxt = Get-Content (Get-ProfileFile 'b' 'data\peer-transfers.tsv') -Raw -ErrorAction SilentlyContinue
        if ($trTxt -and $trTxt -match "trreplace01`t.*`t2`t" -and (Test-Path "$destVideo.torlink-enhanced")) {
            if ((Get-FileHash $destVideo).Hash -eq (Get-FileHash $alphaA).Hash) { $repDone = $true; break }
        }
        Start-Sleep -Milliseconds 250
    }
    Assert $repDone "enhanced copy replace transfer did not overwrite the local duplicate"
    Write-Host 'ok: enhanced copy transfer replaced the local duplicate and kept the enhanced marker'
    # Automatic subtitle sidecar sync between matching library items (A -> B, updates, and B -> A).
    $tinyA = Join-Path $alphaDir 'Alpha (2024).en.tinyasr.srt'
    $tinyB = Join-Path $destDir 'Alpha (2024).en.tinyasr.srt'
    [IO.File]::WriteAllText($tinyA, "1`r`n00:00:00,100 --> 00:00:02,000`r`nTinyASR synced subtitle`r`n")
    $deadline = [DateTime]::UtcNow.AddSeconds(25)
    $sidecarOk = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        if (Test-Path $tinyB) {
            $txt = Get-Content $tinyB -Raw -ErrorAction SilentlyContinue
            if ($txt -match 'TinyASR synced subtitle') { $sidecarOk = $true; break }
        }
        Start-Sleep -Milliseconds 400
    }
    Assert $sidecarOk "subtitle sidecar did not sync from A to B for matching item"
    Assert (!(Test-Path (Join-Path $destDir 'Alpha (2024).en.srt'))) "equivalent sidecar content should not create a duplicate sidecar file"
    $bSubs = ''
    $deadline = [DateTime]::UtcNow.AddSeconds(12)
    while ([DateTime]::UtcNow -lt $deadline) {
        $bSubs = Get-Content (Get-ProfileFile 'b' 'data\serve-library-subs.tsv') -Raw -ErrorAction SilentlyContinue
        if ($bSubs -match 'tinyasr') { break }
        Start-Sleep -Milliseconds 400
    }
    Assert ($bSubs -match 'tinyasr') "synced sidecar was not rescanned into B serve library"
    [IO.File]::WriteAllText($tinyA, "1`r`n00:00:00,100 --> 00:00:03,000`r`nTinyASR updated subtitle`r`n")
    $deadline = [DateTime]::UtcNow.AddSeconds(25)
    $sidecarUpdated = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        if (Test-Path $tinyB) {
            $txt = Get-Content $tinyB -Raw -ErrorAction SilentlyContinue
            if ($txt -match 'TinyASR updated subtitle') { $sidecarUpdated = $true; break }
        }
        Start-Sleep -Milliseconds 400
    }
    Assert $sidecarUpdated "updated subtitle sidecar did not sync from A to B"
    $frB = Join-Path $destDir 'Alpha (2024).fr.srt'
    $frA = Join-Path $alphaDir 'Alpha (2024).fr.srt'
    [IO.File]::WriteAllText($frB, "1`r`n00:00:00,100 --> 00:00:02,000`r`nFrench subtitle from B`r`n")
    $deadline = [DateTime]::UtcNow.AddSeconds(25)
    $reverseOk = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        if (Test-Path $frA) {
            $txt = Get-Content $frA -Raw -ErrorAction SilentlyContinue
            if ($txt -match 'French subtitle from B') { $reverseOk = $true; break }
        }
        Start-Sleep -Milliseconds 400
    }
    Assert $reverseOk "subtitle sidecar did not sync from B back to A"
    Write-Host 'ok: matching subtitle sidecars synced both ways, including updates and library rescans'
    # Subtitle deletion sync: deleting a track in A's subtitle manager writes the
    # ignore marker + removes the sidecar; B must remove its copy and stop serving it.
    $aIgnore = "$alphaA.torlink-ignored-subs"
    $bIgnore = "$destVideo.torlink-ignored-subs"
    [IO.File]::WriteAllText($aIgnore, ".en.tinyasr.srt`n")
    Remove-Item -LiteralPath $tinyA -Force
    [IO.File]::AppendAllText((Get-ProfileFile 'a' 'data\serve-control.txt'), "rescan`n")
    $deadline = [DateTime]::UtcNow.AddSeconds(25)
    $delOk = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        if (!(Test-Path $tinyB) -and (Test-Path $bIgnore)) {
            $ig = Get-Content $bIgnore -Raw -ErrorAction SilentlyContinue
            $bSubsNow = Get-Content (Get-ProfileFile 'b' 'data\serve-library-subs.tsv') -Raw -ErrorAction SilentlyContinue
            if ($ig -match '\.en\.tinyasr\.srt' -and $bSubsNow -notmatch 'tinyasr') { $delOk = $true; break }
        }
        Start-Sleep -Milliseconds 300
    }
    Assert $delOk "subtitle deletion did not propagate from A to B"
    Write-Host 'ok: subtitle deletion propagated A -> B and updated B serve library'
    # Re-adding the same suffix later must clear the propagated ignore marker and sync again.
    Start-Sleep -Milliseconds 1300
    Remove-Item -LiteralPath $aIgnore -Force -ErrorAction SilentlyContinue
    [IO.File]::WriteAllText($tinyA, "1`r`n00:00:00,100 --> 00:00:04,000`r`nTinyASR restored subtitle`r`n")
    [IO.File]::AppendAllText((Get-ProfileFile 'a' 'data\serve-control.txt'), "rescan`n")
    $deadline = [DateTime]::UtcNow.AddSeconds(25)
    $restoreOk = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        if (Test-Path $tinyB) {
            $txt = Get-Content $tinyB -Raw -ErrorAction SilentlyContinue
            if ($txt -match 'TinyASR restored subtitle') { $restoreOk = $true; break }
        }
        Start-Sleep -Milliseconds 300
    }
    Assert $restoreOk "re-added subtitle did not sync from A to B"
    $bIgnoreAfter = if (Test-Path $bIgnore) { Get-Content $bIgnore -Raw -ErrorAction SilentlyContinue } else { '' }
    Assert ($bIgnoreAfter -notmatch '\.en\.tinyasr\.srt') "B kept stale ignore marker after subtitle was re-added on A"
    $bSubsRestored = ''
    $deadline = [DateTime]::UtcNow.AddSeconds(12)
    while ([DateTime]::UtcNow -lt $deadline) {
        $bSubsRestored = Get-Content (Get-ProfileFile 'b' 'data\serve-library-subs.tsv') -Raw -ErrorAction SilentlyContinue
        if ($bSubsRestored -match 'tinyasr') { break }
        Start-Sleep -Milliseconds 300
    }
    Assert ($bSubsRestored -match 'tinyasr') "restored sidecar was not rescanned into B serve library"
    Write-Host 'ok: re-added subtitle cleared the ignore marker and synced again'
    # Reverse deletion direction: deleting a B-origin track also removes it on A.
    $frIgnoreB = "$destVideo.torlink-ignored-subs"
    [IO.File]::WriteAllText($frIgnoreB, ".fr.srt`n")
    Remove-Item -LiteralPath $frB -Force
    [IO.File]::AppendAllText((Get-ProfileFile 'b' 'data\serve-control.txt'), "rescan`n")
    $deadline = [DateTime]::UtcNow.AddSeconds(25)
    $revDelOk = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        if (!(Test-Path $frA) -and (Test-Path "$alphaA.torlink-ignored-subs")) {
            $igA = Get-Content "$alphaA.torlink-ignored-subs" -Raw -ErrorAction SilentlyContinue
            if ($igA -match '\.fr\.srt') { $revDelOk = $true; break }
        }
        Start-Sleep -Milliseconds 300
    }
    Assert $revDelOk "subtitle deletion did not propagate from B to A"
    Write-Host 'ok: subtitle deletion propagated B -> A'
    # Active transfer cancel + resume: cancel mid-flight on 4 MB Omega, keep .part,
    # then retry and verify the resumed progress starts from the partial size.
    $omegaLine = (Get-Content (Get-ProfileFile 'b' 'data\peer-library.tsv') | Where-Object { $_ -match "`tOmega`t" } | Select-Object -First 1)
    if ($omegaLine) {
        $omegaId = ($omegaLine -split "`t")[1]
        $cId = 'trcancel01'
        $omegaDir = Join-Path $root 'b\local\torlink\library\Movies\Omega (2027)'
        $omegaDest = Join-Path $omegaDir 'Omega (2027).mkv'
        $omegaPart = "$omegaDest.part"
        $progressFile = Get-ProfileFile 'b' "data\peer-transfer-progress-$cId.tsv"
        $cancelFile = Get-ProfileFile 'b' "data\peer-transfer-cancel-$cId.txt"
        $baseRows = "trinterop`t$('a' * 32)`tMachine A`t$alphaRemoteId`tAlpha`t2`t65536`t65536`t`n"
        [IO.File]::WriteAllText((Get-ProfileFile 'b' 'data\peer-transfers.tsv'), "$baseRows$cId`t$('a' * 32)`tMachine A`t$omegaId`tOmega`t0`t0`t0`t`n")
        $deadline = [DateTime]::UtcNow.AddSeconds(15)
        $startedDownload = $false
        while ([DateTime]::UtcNow -lt $deadline) {
            if (Test-Path $progressFile) {
                $prog = (Get-Content $progressFile -Raw -ErrorAction SilentlyContinue) -split "`t"
                if ($prog.Length -ge 2 -and [int64]$prog[0] -gt 0 -and [int64]$prog[0] -lt $omegaBytes.Length) { $startedDownload = $true; break }
            }
            Start-Sleep -Milliseconds 15
        }
        Assert $startedDownload "active transfer did not report partial progress before cancel"
        [IO.File]::WriteAllText($cancelFile, "cancel`n")
        $deadline = [DateTime]::UtcNow.AddSeconds(10)
        $cancelled = $false
        while ([DateTime]::UtcNow -lt $deadline) {
            $trTxt = Get-Content (Get-ProfileFile 'b' 'data\peer-transfers.tsv') -Raw -ErrorAction SilentlyContinue
            if ($trTxt -and $trTxt -match "trcancel01`t.*`t4`t") { $cancelled = $true; break }
            Start-Sleep -Milliseconds 100
        }
        Assert $cancelled "active transfer cancel did not set cancelled status"
        Assert ((Test-Path $omegaPart) -and (Get-Item $omegaPart).Length -gt 0 -and (Get-Item $omegaPart).Length -lt $omegaBytes.Length) "cancelled transfer did not keep partial file"
        Assert (!(Test-Path $omegaDest)) "cancelled transfer should not create final file"
        $partSize = (Get-Item $omegaPart).Length
        # Simulate Retry: reset status to queued; the worker should resume from partSize.
        [IO.File]::WriteAllText((Get-ProfileFile 'b' 'data\peer-transfers.tsv'), "$baseRows$cId`t$('a' * 32)`tMachine A`t$omegaId`tOmega`t0`t0`t0`t`n")
        $deadline = [DateTime]::UtcNow.AddSeconds(30)
        $sawResume = $false
        $omegaDone = $false
        while ([DateTime]::UtcNow -lt $deadline) {
            if (Test-Path $progressFile) {
                $prog = (Get-Content $progressFile -Raw -ErrorAction SilentlyContinue) -split "`t"
                if ($prog.Length -ge 2 -and [int64]$prog[0] -ge $partSize -and [int64]$prog[0] -lt $omegaBytes.Length) { $sawResume = $true }
            }
            $trTxt = Get-Content (Get-ProfileFile 'b' 'data\peer-transfers.tsv') -Raw -ErrorAction SilentlyContinue
            if ($trTxt -and $trTxt -match "trcancel01`t.*`t2`t" -and (Test-Path $omegaDest)) { $omegaDone = $true; break }
            Start-Sleep -Milliseconds 15
        }
        Assert $sawResume "retry did not resume from partial transfer bytes"
        Assert $omegaDone "retried transfer did not complete"
        Assert ((Get-FileHash $omegaDest).Hash -eq (Get-FileHash (Join-Path $webDir 'Omega (2027).mkv')).Hash) "resumed Omega transfer hash mismatch"
        Assert (!(Test-Path $omegaPart)) "resumed Omega partial file was not promoted"
        Write-Host 'ok: active transfer cancel kept partial file; retry resumed via Range and completed'
    }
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
    [IO.File]::AppendAllText((Get-ProfileFile 'a' 'data\serve-state.tsv'), "$alphaItemA`t4200000`t0`t0`t1798825001`n")
    $deadline = [DateTime]::UtcNow.AddSeconds(12)
    $stateUnfav = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        $statePathB = Get-ProfileFile 'b' 'data\serve-state.tsv'
        if (Test-Path $statePathB) {
            $row = Select-String -Path $statePathB -Pattern "^$alphaItemA\b" -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($row -and $row.Line -match '4200000\t0\t0') { $stateUnfav = $true; break }
        }
        Start-Sleep -Milliseconds 300
    }
    Assert $stateUnfav "favorite removal state did not sync from A to B"
    # Concurrent offline watchlist edits: A adds 101+404, B adds 202; remove 101 on A.
    function Write-Watchlist([string]$prof, [int[]]$ids, [int[]]$favIds = @()) {
        $wl = @(); foreach ($id in $ids) { $wl += [ordered]@{ id = $id; media_type = 'movie'; title = "Movie $id" } }
        $fv = @(); foreach ($id in $favIds) { $fv += [ordered]@{ id = $id; media_type = 'movie'; title = "Favorite $id" } }
        $obj = [ordered]@{ api_key = ''; api_key_protected = ''; os_api_key = ''; os_api_key_protected = ''; lang = 'en-US'; source = 'vidrift'; watchlist = $wl; playlist = @(); favorites = $fv; history = @(); watched = @(); recent_searches = @(); not_interested_movies = @() }
        [IO.File]::WriteAllText((Get-ProfileFile $prof 'data\stream.json'), ($obj | ConvertTo-Json -Depth 6 -Compress))
    }
    Write-Watchlist 'a' @(101, 404)
    Write-Watchlist 'b' @(202)
    $deadline = [DateTime]::UtcNow.AddSeconds(25)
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
    Start-Sleep -Milliseconds 800
    Write-Watchlist 'a' @(202, 404)
    $deadline = [DateTime]::UtcNow.AddSeconds(25)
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
    # Stream favorites: concurrent additions merge, then deletion tombstone converges.
    Start-Sleep -Milliseconds 800
    Write-Watchlist 'a' @(202, 404) @(303)
    Write-Watchlist 'b' @(202, 404) @(404)
    $deadline = [DateTime]::UtcNow.AddSeconds(25)
    $favMerged = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        try {
            $ja = Get-Content (Get-ProfileFile 'a' 'data\stream.json') -Raw | ConvertFrom-Json
            $jb = Get-Content (Get-ProfileFile 'b' 'data\stream.json') -Raw | ConvertFrom-Json
            $fa = @($ja.favorites | ForEach-Object { $_.id } | Sort-Object) -join ','
            $fb = @($jb.favorites | ForEach-Object { $_.id } | Sort-Object) -join ','
            if ($fa -eq '303,404' -and $fb -eq '303,404') { $favMerged = $true; break }
        } catch {}
        Start-Sleep -Milliseconds 300
    }
    Assert $favMerged "favorites additions did not converge across A and B"
    Start-Sleep -Milliseconds 800
    Write-Watchlist 'a' @(202, 404) @(404)
    $deadline = [DateTime]::UtcNow.AddSeconds(25)
    $favDeleted = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        try {
            $ja = Get-Content (Get-ProfileFile 'a' 'data\stream.json') -Raw | ConvertFrom-Json
            $jb = Get-Content (Get-ProfileFile 'b' 'data\stream.json') -Raw | ConvertFrom-Json
            $fa = @($ja.favorites | ForEach-Object { $_.id } | Sort-Object) -join ','
            $fb = @($jb.favorites | ForEach-Object { $_.id } | Sort-Object) -join ','
            if ($fa -eq '404' -and $fb -eq '404') { $favDeleted = $true; break }
        } catch {}
        Start-Sleep -Milliseconds 300
    }
    Assert $favDeleted "favorites deletion tombstone did not converge"
    # Saved searches + aliases + search history use additive merge with tombstones.
    [IO.File]::WriteAllText((Get-ProfileFile 'a' 'data\search-saved.tsv'), "alpha query`ngamma query`n")
    [IO.File]::WriteAllText((Get-ProfileFile 'b' 'data\search-saved.tsv'), "beta query`ngamma query`n")
    $deadline = [DateTime]::UtcNow.AddSeconds(25)
    $savedMerged = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        $sa = Get-Content (Get-ProfileFile 'a' 'data\search-saved.tsv') -Raw -ErrorAction SilentlyContinue
        $sb = Get-Content (Get-ProfileFile 'b' 'data\search-saved.tsv') -Raw -ErrorAction SilentlyContinue
        if ($sa -match 'alpha query' -and $sa -match 'beta query' -and $sa -match 'gamma query' -and $sb -match 'alpha query' -and $sb -match 'beta query' -and $sb -match 'gamma query') { $savedMerged = $true; break }
        Start-Sleep -Milliseconds 300
    }
    Assert $savedMerged "saved searches additions did not converge"
    [IO.File]::WriteAllText((Get-ProfileFile 'a' 'data\search-saved.tsv'), "beta query`ngamma query`n")
    $deadline = [DateTime]::UtcNow.AddSeconds(25)
    $savedDeleted = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        $sa = Get-Content (Get-ProfileFile 'a' 'data\search-saved.tsv') -Raw -ErrorAction SilentlyContinue
        $sb = Get-Content (Get-ProfileFile 'b' 'data\search-saved.tsv') -Raw -ErrorAction SilentlyContinue
        if ($sa -notmatch 'alpha query' -and $sa -match 'gamma query' -and $sb -notmatch 'alpha query' -and $sb -match 'beta query' -and $sb -match 'gamma query') { $savedDeleted = $true; break }
        Start-Sleep -Milliseconds 300
    }
    Assert $savedDeleted "saved search deletion tombstone did not converge"
    [IO.File]::WriteAllText((Get-ProfileFile 'a' 'data\search-aliases.tsv'), "a24`tA24|New Regency`n")
    [IO.File]::WriteAllText((Get-ProfileFile 'b' 'data\search-aliases.tsv'), "kdrama`tkorean drama`n")
    [IO.File]::WriteAllText((Get-ProfileFile 'a' 'data\serve-search-history.tsv'), "1798825000\tlocal\tsavedalpha\t3`n")
    [IO.File]::WriteAllText((Get-ProfileFile 'b' 'data\serve-search-history.tsv'), "1798825001\tlocal\tsavedbeta\t4`n")
    $deadline = [DateTime]::UtcNow.AddSeconds(25)
    $aliasHistMerged = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        $aa = Get-Content (Get-ProfileFile 'a' 'data\search-aliases.tsv') -Raw -ErrorAction SilentlyContinue
        $ba = Get-Content (Get-ProfileFile 'b' 'data\search-aliases.tsv') -Raw -ErrorAction SilentlyContinue
        $ah = Get-Content (Get-ProfileFile 'a' 'data\serve-search-history.tsv') -Raw -ErrorAction SilentlyContinue
        $bh = Get-Content (Get-ProfileFile 'b' 'data\serve-search-history.tsv') -Raw -ErrorAction SilentlyContinue
        if ($aa -match 'a24' -and $aa -match 'kdrama' -and $ba -match 'a24' -and $ba -match 'kdrama' -and $ah -match 'savedalpha' -and $ah -match 'savedbeta' -and $bh -match 'savedalpha' -and $bh -match 'savedbeta') { $aliasHistMerged = $true; break }
        Start-Sleep -Milliseconds 300
    }
    Assert $aliasHistMerged "aliases/search-history additive merge did not converge"
    # Large watch-history union (> 8 KB, beyond the old fixed sync record limit).
    $waBuild = ''
    $wbBuild = ''
    for ($i = 0; $i -lt 150; $i++) {
        $waBuild += "$(1798900000 + $i)`tstart`titema$i`tmovie`t$i`tBulkA-$i`t`t0`t0`tlocal`tTorlink`tDesktop`t0`t600`t0`t0`tDrama`n"
        $wbBuild += "$(1798910000 + $i)`tstart`titemB$i`tmovie`t$i`tBulkB-$i`t`t0`t0`tlocal`tTorlink`tDesktop`t0`t600`t0`t0`tDrama`n"
    }
    [IO.File]::WriteAllText((Get-ProfileFile 'a' 'data\watch-history.tsv'), $waBuild)
    [IO.File]::WriteAllText((Get-ProfileFile 'b' 'data\watch-history.tsv'), $wbBuild)
    $deadline = [DateTime]::UtcNow.AddSeconds(35)
    $whMerged = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        $waPath = Get-ProfileFile 'a' 'data\watch-history.tsv'
        $wbPath = Get-ProfileFile 'b' 'data\watch-history.tsv'
        $wa = @(Get-Content $waPath -ErrorAction SilentlyContinue | Where-Object { $_ })
        $wb = @(Get-Content $wbPath -ErrorAction SilentlyContinue | Where-Object { $_ })
        if ($wa.Count -ge 300 -and $wb.Count -ge 300) {
            $sa = ($wa | Sort-Object) -join "`n"
            $sb = ($wb | Sort-Object) -join "`n"
            if ($sa -eq $sb -and $sa -match 'BulkA-149' -and $sa -match 'BulkB-149') { $whMerged = $true; break }
        }
        Start-Sleep -Milliseconds 300
    }
    Assert $whMerged "large watch-history union did not converge"
    Assert ((Get-Item (Get-ProfileFile 'a' 'data\watch-history.tsv')).Length -gt 8192) "watch-history test fixture is not large enough"
    $whRecA = Get-Content (Get-ProfileFile 'a' 'data\peer-sync-records.tsv') | Where-Object { $_ -match '^watch:history\t' } | Select-Object -First 1
    Assert ($whRecA -and (($whRecA -split "`t")[1].Length -gt 16384)) "watch-history sync record was not stored beyond the old 8 KB limit"
    Write-Host 'ok: settings, state, watchlist, large watch-history and saved-search/alias/history additive merges converged'
    # Three-machine pairwise mesh: C pairs with A and B, syncs library/settings.
    $exp = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds() + 600
    [IO.File]::WriteAllText((Get-ProfileFile 'a' 'data\peer-pair.txt'), "PAIR0002`t$exp`n")
    $code = Invoke-TorlinkCli 'c' @('--peer-pair', "http://127.0.0.1:$($ports['a'])", 'PAIR0002', "http://127.0.0.1:$($ports['c'])") @{ TORLINK_RPC_PORT = "$rpcC"; TORLINK_RPC_SECRET = $rpcSecret; TORLINK_ARIA2_BT_PORT = $btPort }
    Assert ($code -eq 0) "C pairing with A failed"
    [IO.File]::WriteAllText((Get-ProfileFile 'b' 'data\peer-pair.txt'), "PAIR0003`t$exp`n")
    $code = Invoke-TorlinkCli 'c' @('--peer-pair', "http://127.0.0.1:$($ports['b'])", 'PAIR0003', "http://127.0.0.1:$($ports['c'])") @{ TORLINK_RPC_PORT = "$rpcC"; TORLINK_RPC_SECRET = $rpcSecret; TORLINK_ARIA2_BT_PORT = $btPort }
    Assert ($code -eq 0) "C pairing with B failed"
    $cPeerNames = @(Get-Content (Get-ProfileFile 'c' 'data\peers.tsv') | ForEach-Object { ($_ -split "`t")[1] } | Sort-Object)
    Assert (($cPeerNames -join ',') -eq 'Machine A,Machine B') "C should label peers as Machine A / Machine B (got '$($cPeerNames -join ',')')"
    $aPeerNames = @(Get-Content (Get-ProfileFile 'a' 'data\peers.tsv') | ForEach-Object { ($_ -split "`t")[1] })
    $bPeerNames = @(Get-Content (Get-ProfileFile 'b' 'data\peers.tsv') | ForEach-Object { ($_ -split "`t")[1] })
    Assert (($aPeerNames -contains 'Machine B') -and ($aPeerNames -contains 'Machine C')) "A should label B/C correctly"
    Assert (($bPeerNames -contains 'Machine A') -and ($bPeerNames -contains 'Machine C')) "B should label A/C correctly"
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
    # Sync status file is exposed for the UI (pull-first counts, trigger, duration, online peers).
    function Read-SyncStatus([string]$prof) {
        $path = Get-ProfileFile $prof 'data\peer-sync-status.tsv'
        $map = @{}
        if (Test-Path $path) {
            foreach ($line in Get-Content $path -ErrorAction SilentlyContinue) {
                $f = $line -split "`t"
                if ($f.Length -ge 2) { $map[$f[0]] = $f[1] }
            }
        }
        return $map
    }
    $deadline = [DateTime]::UtcNow.AddSeconds(4)
    $statusOk = $false
    $stA = @{}; $stB = @{}; $stC = @{}
    while ([DateTime]::UtcNow -lt $deadline) {
        $stA = Read-SyncStatus 'a'
        $stB = Read-SyncStatus 'b'
        $stC = Read-SyncStatus 'c'
        if ($stA['running'] -eq '0' -and $stB['running'] -eq '0' -and $stC['running'] -eq '0' `
            -and $stA['peers_total'] -eq '2' -and $stB['peers_total'] -eq '2' -and $stC['peers_total'] -eq '2' `
            -and $stA['last_ok'] -eq '1' -and $stB['last_ok'] -eq '1' -and $stC['last_ok'] -eq '1') {
            $statusOk = $true; break
        }
        Start-Sleep -Milliseconds 100
    }
    Assert $statusOk "sync status missing/invalid: A=$($stA | Out-String) B=$($stB | Out-String) C=$($stC | Out-String)"
    Assert ($stA['tick_id'] -and [int]$stA['tick_id'] -gt 0 -and $stB['tick_id'] -and $stC['tick_id']) "sync status tick ids missing"
    Assert ($stA['trigger'] -match '^(auto|event|manual|full)$') "A sync status trigger invalid"
    # Event-driven wake: local save + wake marker on B reaches A and C near-instantly (incoming POST also wakes receivers).
    $marker = "realtime-wake-marker-$(Get-Random)"
    $savedB = Get-ProfileFile 'b' 'data\search-saved.tsv'
    [IO.File]::AppendAllText($savedB, "$marker`n")
    [IO.File]::WriteAllText((Get-ProfileFile 'b' 'data\peer-sync-wake-event.txt'), "1`n")
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $deadline = [DateTime]::UtcNow.AddMilliseconds(1500)
    $wakeOk = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        $sa = Get-Content (Get-ProfileFile 'a' 'data\search-saved.tsv') -Raw -ErrorAction SilentlyContinue
        $sc = Get-Content (Get-ProfileFile 'c' 'data\search-saved.tsv') -Raw -ErrorAction SilentlyContinue
        if ($sa -match $marker -and $sc -match $marker) { $wakeOk = $true; break }
        Start-Sleep -Milliseconds 40
    }
    $sw.Stop()
    Assert $wakeOk "event wake did not propagate saved-search change to A and C within 1.5s"
    Write-Host "ok: sync status exposed; event wake propagated to A and C in $($sw.ElapsedMilliseconds) ms"
    # Full resync wakes immediately, resets per-peer cursors/push counters and re-pushes merged records.
    $beforeFull = Read-SyncStatus 'a'
    [IO.File]::WriteAllText((Get-ProfileFile 'a' 'data\peer-sync-wake-full.txt'), "1`n")
    $deadline = [DateTime]::UtcNow.AddSeconds(3)
    $fullSeen = $false
    $fullStatus = @{}
    while ([DateTime]::UtcNow -lt $deadline) {
        $s = Read-SyncStatus 'a'
        if ($s['trigger'] -eq 'full' -and $s['running'] -eq '0' -and [int]$s['tick_id'] -gt [int]$beforeFull['tick_id']) {
            $fullSeen = $true; $fullStatus = $s; break
        }
        Start-Sleep -Milliseconds 40
    }
    Assert $fullSeen "full resync wake did not run"
    Assert ($fullStatus['last_ok'] -eq '1' -and [int]$fullStatus['pushed'] -gt 0) "full resync did not re-push merged records"
    Write-Host "ok: full resync ran immediately (pushed $($fullStatus['pushed']) record(s), $($fullStatus['duration_ms']) ms)"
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

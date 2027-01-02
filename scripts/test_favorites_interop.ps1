# End-to-end test for Favorites compatibility with Streamyfin / Jellyfin Android TV.
# Runs only the native Jellyfin server (--serve) in an isolated profile (no GUI),
# logs in through the Jellyfin API, toggles favorites through all supported routes,
# verifies favorite queries (including Streamyfin's Video/BoxSet shapes), checks the
# live "My Favorites" BoxSet collection and persistence across a server restart.
param(
    [string]$Exe = (Join-Path (Split-Path -Parent $PSScriptRoot) 'torlink.exe'),
    [switch]$KeepTemp
)
$ErrorActionPreference = 'Stop'
if (!(Test-Path $Exe)) { throw "torlink.exe not found: $Exe" }
$Exe = (Resolve-Path $Exe).Path
$tmpBase = Join-Path $env:LOCALAPPDATA 'Temp\opencode'
if (!(Test-Path $tmpBase)) { $tmpBase = $env:TEMP }
$root = Join-Path $tmpBase ('fav-interop-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$oldLocal = $env:LOCALAPPDATA
$oldMulti = $env:TORLINK_MULTI_INSTANCE
$oldEnv = @{}
foreach ($k in @('TORLINK_RPC_PORT', 'TORLINK_RPC_SECRET', 'TORLINK_ARIA2_BT_PORT')) {
    $v = [Environment]::GetEnvironmentVariable($k)
    if ($null -ne $v) { $oldEnv[$k] = $v }
}
$procs = @()
$tempRootCreated = $false
function Assert($cond, [string]$msg) { if (-not $cond) { throw "ASSERT FAILED: $msg" } }
function New-FreePort {
    $l = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback, 0)
    $l.Start(); $p = $l.LocalEndpoint.Port; $l.Stop(); return $p
}
function Stop-ProcessSafe($proc) {
    if ($proc -and -not $proc.HasExited) { try { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue } catch {} }
}
function Wait-Server([int]$port, [int]$minStartedAt = 0, [int]$timeoutMs = 20000) {
    $statusPath = Join-Path $root 'local\torlink\data\serve-status.json'
    $deadline = [DateTime]::UtcNow.AddMilliseconds($timeoutMs)
    while ([DateTime]::UtcNow -lt $deadline) {
        if (Test-Path $statusPath) {
            try {
                $st = Get-Content $statusPath -Raw | ConvertFrom-Json
                if ($st.running -and $st.api -eq 13 -and $st.port -eq $port -and $st.started_at -ge $minStartedAt) { return $st }
            } catch {}
        }
        Start-Sleep -Milliseconds 150
    }
    throw "Server did not become ready on port $port"
}
function ApiReq([string]$method, [string]$path, $body = $null, [hashtable]$extraHeaders = @{}) {
    $headers = @{ 'X-Emby-Token' = $script:token; 'Authorization' = "MediaBrowser Token=`"$($script:token)`"" }
    foreach ($k in $extraHeaders.Keys) { $headers[$k] = $extraHeaders[$k] }
    $args = @{ Method = $method; Uri = "$($script:base)$path"; Headers = $headers; UseBasicParsing = $true }
    if ($null -ne $body) {
        $args['ContentType'] = 'application/json'
        $args['Body'] = ($body | ConvertTo-Json -Depth 6 -Compress)
    }
    $resp = Invoke-WebRequest @args
    if ([string]::IsNullOrWhiteSpace($resp.Content)) { return $null }
    return ($resp.Content | ConvertFrom-Json)
}
function ApiGet([string]$path) { return ApiReq 'GET' $path }
function ApiPost([string]$path, $body = $null) {
    if ($null -eq $body) { return ApiReq 'POST' $path @{} }
    return ApiReq 'POST' $path $body
}
function ApiDelete([string]$path) { return ApiReq 'DELETE' $path $null }
function Get-Items([string]$query) {
    $r = ApiGet "/Users/$($script:uid)/Items?$query"
    if ($null -eq $r -or $null -eq $r.Items) { return @() }
    return @($r.Items)
}
function Test-ContainsId($items, [string]$id) { return (@($items | Where-Object { $_.Id -eq $id }).Count -gt 0) }

try {
    $port = New-FreePort
    $rpc = New-FreePort
    $bt = New-FreePort
    $local = Join-Path $root 'local'
    $data = Join-Path $local 'torlink\data'
    $lib = Join-Path $local 'torlink\library'
    $cfgDir = Join-Path $local 'torlink\config'
    $dl = Join-Path $root 'dl'
    New-Item -ItemType Directory -Force -Path $data, $lib, $cfgDir, $dl | Out-Null
    $tempRootCreated = $true

    # Fixture library: two movies + a two-episode TV show.
    $movieDir = Join-Path $lib 'Movies\Alpha (2024)'
    $movieDir2 = Join-Path $lib 'Movies\Beta (2025)'
    $tvDir = Join-Path $lib 'TV Shows\Gamma Show (2024)\Season 01'
    New-Item -ItemType Directory -Force -Path $movieDir, $movieDir2, $tvDir | Out-Null
    $bytes = [byte[]]::new(65536)
    (New-Object Random 777).NextBytes($bytes)
    [IO.File]::WriteAllBytes((Join-Path $movieDir 'Alpha (2024).mkv'), $bytes)
    [IO.File]::WriteAllBytes((Join-Path $movieDir2 'Beta (2025).mkv'), $bytes)
    [IO.File]::WriteAllBytes((Join-Path $tvDir 'Gamma Show S01E01.mkv'), $bytes)
    [IO.File]::WriteAllBytes((Join-Path $tvDir 'Gamma Show S01E02.mkv'), $bytes)

    $serve = @{
        enabled = $true; port = $port; username = 'test'; password = 'testpass'
        server_id = ('f' * 32); server_name = 'Favorites Test Server'
    }
    [IO.File]::WriteAllText((Join-Path $data 'serve.json'), ($serve | ConvertTo-Json -Compress))
    [IO.File]::WriteAllText((Join-Path $root 'local\torlink\config\config.json'), (@{ downloadDir = $dl; sequentialDownload = $true; closeToTray = $false } | ConvertTo-Json -Compress))
    $env:LOCALAPPDATA = $local
    $env:TORLINK_MULTI_INSTANCE = '1'
    $env:TORLINK_RPC_PORT = "$rpc"
    $env:TORLINK_RPC_SECRET = 'fav-interop'
    $env:TORLINK_ARIA2_BT_PORT = "$bt-$($bt+10)"

    $scan = Start-Process -FilePath $Exe -ArgumentList @('--library-scan', $dl) -PassThru -Wait -WindowStyle Hidden
    Assert ($scan.ExitCode -eq 0) "library scan failed: $($scan.ExitCode)"
    $proc = Start-Process -FilePath $Exe -ArgumentList @('--serve') -PassThru -WindowStyle Hidden
    $procs += $proc
    $st = Wait-Server $port
    $script:base = "http://127.0.0.1:$port"

    # Jellyfin login (Android TV / Streamyfin style).
    $loginHeaders = @{ 'X-Emby-Authorization' = 'MediaBrowser Client="Streamyfin", Device="Test Device", DeviceId="fav-test-1", Version="1.0.0"' }
    $loginBody = '{"Username":"test","Pw":"testpass"}'
    $loginResp = Invoke-WebRequest -Method Post -Uri "$($script:base)/Users/AuthenticateByName" -Headers $loginHeaders -ContentType 'application/json' -Body $loginBody -UseBasicParsing
    $login = $loginResp.Content | ConvertFrom-Json
    $script:token = $login.AccessToken
    $script:uid = $login.User.Id
    Assert ($script:token -and $script:uid) "Jellyfin login failed"

    $all = Get-Items 'recursive=true&includeItemTypes=Movie,Series,Season,Episode&limit=200&sortBy=SortName&sortOrder=Ascending'
    $alpha = @($all | Where-Object { $_.Type -eq 'Movie' -and $_.Name -match 'Alpha' }) | Select-Object -First 1
    $beta = @($all | Where-Object { $_.Type -eq 'Movie' -and $_.Name -match 'Beta' }) | Select-Object -First 1
    $series = @($all | Where-Object { $_.Type -eq 'Series' -and $_.Name -match 'Gamma' }) | Select-Object -First 1
    $season = @($all | Where-Object { $_.Type -eq 'Season' -and $_.SeriesName -match 'Gamma' }) | Select-Object -First 1
    $episode = @($all | Where-Object { $_.Type -eq 'Episode' -and $_.SeriesName -match 'Gamma' }) | Select-Object -First 1
    Assert ($alpha -and $beta -and $series -and $season -and $episode) "library scan did not produce expected fixture items"
    $alphaId = [string]$alpha.Id; $betaId = [string]$beta.Id
    $seriesId = [string]$series.Id; $seasonId = [string]$season.Id; $episodeId = [string]$episode.Id
    Write-Host 'ok: Jellyfin login and library fixture items discovered'

    # Add a test BoxSet collection for favorite-on-BoxSet coverage (server reloads collections every 1.5s).
    $ccId = ('c' * 32)
    [IO.File]::WriteAllText((Join-Path $data 'serve-collections.tsv'), "$ccId`tTest Collection`tTest collection for favorites`t$alphaId`n")
    $deadline = [DateTime]::UtcNow.AddSeconds(6)
    $ccLoaded = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        $boxes = Get-Items 'recursive=true&includeItemTypes=BoxSet&limit=100'
        if (@($boxes | Where-Object { $_.Id -eq $ccId -and $_.Name -eq 'Test Collection' }).Count -gt 0) { $ccLoaded = $true; break }
        Start-Sleep -Milliseconds 250
    }
    Assert $ccLoaded "test BoxSet collection was not loaded by the server"

    # 1. Flat favorite endpoint + UserData + state file.
    $r = ApiPost "/UserFavoriteItems/$alphaId"
    Assert ($r.IsFavorite -eq $true) "POST /UserFavoriteItems/{id} did not set IsFavorite=true"
    $ud = ApiGet "/UserItems/$alphaId/UserData"
    Assert ($ud.IsFavorite -eq $true -and $ud.ItemId -eq $alphaId) "GET /UserItems/{id}/UserData did not reflect favorite"
    $statePath = Join-Path $data 'serve-state.tsv'
    $stateRow = Select-String -Path $statePath -Pattern "^$alphaId`t" -ErrorAction SilentlyContinue | Select-Object -First 1
    Assert ($stateRow -and (($stateRow.Line -split "`t")[3] -eq '1')) "serve-state.tsv did not persist favorite=1"
    Write-Host 'ok: flat FavoriteItems toggle, UserData and serve-state.tsv persistence'

    # 2. Favorite queries: filters=IsFavorite, isFavorite=true, Video alias.
    $favVideo = Get-Items 'recursive=true&includeItemTypes=Video&filters=IsFavorite&limit=100'
    Assert ((Test-ContainsId $favVideo $alphaId) -and -not (Test-ContainsId $favVideo $betaId)) "Video favorites query mismatch"
    $favMovie = Get-Items 'recursive=true&includeItemTypes=Movie&filters=IsFavorite&limit=100'
    Assert ((Test-ContainsId $favMovie $alphaId) -and -not (Test-ContainsId $favMovie $betaId)) "Movie favorites query mismatch"
    $favAlt = Get-Items 'recursive=true&includeItemTypes=Movie&isFavorite=true&limit=100'
    Assert ((Test-ContainsId $favAlt $alphaId) -and -not (Test-ContainsId $favAlt $betaId)) "isFavorite=true query mismatch"
    $favLikes = Get-Items 'recursive=true&includeItemTypes=Movie&filters=IsFavoriteOrLikes&limit=100'
    Assert ((Test-ContainsId $favLikes $alphaId) -and -not (Test-ContainsId $favLikes $betaId)) "IsFavoriteOrLikes query mismatch"
    Write-Host 'ok: filters=IsFavorite, IsFavoriteOrLikes, isFavorite=true and includeItemTypes=Video queries'

    # 3. Live My Favorites BoxSet collection while only --serve is running.
    $boxes = Get-Items 'recursive=true&includeItemTypes=BoxSet&limit=100'
    $myFav = @($boxes | Where-Object { $_.Name -eq 'My Favorites' }) | Select-Object -First 1
    Assert ($myFav) "live My Favorites collection missing after favorite"
    $myFavChildren = Get-Items "parentId=$([string]$myFav.Id)&recursive=true&limit=100"
    Assert (Test-ContainsId $myFavChildren $alphaId) "My Favorites collection does not contain favorited Alpha"
    Write-Host 'ok: live My Favorites collection updates with UI closed'

    # 4. Legacy route + UserData update + episode/series/season favorites.
    $r = ApiDelete "/Users/$($script:uid)/FavoriteItems/$alphaId"
    Assert ($r.IsFavorite -eq $false) "legacy DELETE FamousItem did not clear favorite"
    $stateRow = Select-String -Path $statePath -Pattern "^$alphaId`t" | Select-Object -First 1
    Assert ((($stateRow.Line -split "`t")[3]) -eq '0') "serve-state.tsv did not persist favorite=0"
    $myFavChildren2 = Get-Items "parentId=$([string]$myFav.Id)&recursive=true&limit=100"
    Assert (-not (Test-ContainsId $myFavChildren2 $alphaId)) "My Favorites collection did not drop unfavorited Alpha"
    $r = ApiPost "/Users/$($script:uid)/FavoriteItems/$alphaId"
    Assert ($r.IsFavorite -eq $true) "legacy POST FavoriteItem did not set favorite"
    $r = ApiPost "/UserItems/$episodeId/UserData" @{ IsFavorite = $true }
    Assert ($r.IsFavorite -eq $true) "POST UserItems/{id}/UserData IsFavorite did not set favorite"
    $udLegacy = ApiGet "/Users/$($script:uid)/Items/$alphaId/UserData"
    Assert ($udLegacy.IsFavorite -eq $true -and $udLegacy.ItemId -eq $alphaId) "legacy GET /Users/{uid}/Items/{id}/UserData did not reflect favorite"
    $r = ApiPost "/Users/$($script:uid)/Items/$betaId/UserData" @{ IsFavorite = $true }
    Assert ($r.IsFavorite -eq $true) "legacy POST /Users/{uid}/Items/{id}/UserData IsFavorite=true failed"
    $r = ApiPost "/Users/$($script:uid)/Items/$betaId/UserData" @{ IsFavorite = $false }
    Assert ($r.IsFavorite -eq $false) "legacy POST /Users/{uid}/Items/{id}/UserData IsFavorite=false failed"
    $betaDashed = ([Guid]::ParseExact($betaId, 'N')).ToString('D')
    $r = ApiPost "/UserFavoriteItems/$betaDashed"
    Assert ($r.IsFavorite -eq $true) "dashed UUID favorite path did not resolve"
    $r = ApiDelete "/UserFavoriteItems/$betaDashed"
    Assert ($r.IsFavorite -eq $false) "dashed UUID unfavorite path did not resolve"
    $r = ApiPost "/UserFavoriteItems/$seriesId"
    Assert ($r.IsFavorite -eq $true) "favoriting Series failed"
    $r = ApiPost "/UserFavoriteItems/$seasonId"
    Assert ($r.IsFavorite -eq $true) "favoriting Season failed"
    $favEp = Get-Items 'recursive=true&includeItemTypes=Episode&filters=IsFavorite&limit=100'
    Assert (Test-ContainsId $favEp $episodeId) "Episode favorites query missing episode"
    $favSeries = Get-Items 'recursive=true&includeItemTypes=Series&filters=IsFavorite&limit=100'
    Assert (Test-ContainsId $favSeries $seriesId) "Series favorites query missing series"
    $favSeason = Get-Items 'recursive=true&includeItemTypes=Season&filters=IsFavorite&limit=100'
    Assert (Test-ContainsId $favSeason $seasonId) "Season favorites query missing season"
    $favVideo2 = Get-Items 'recursive=true&includeItemTypes=Video&filters=IsFavorite&limit=100'
    Assert ((Test-ContainsId $favVideo2 $alphaId) -and (Test-ContainsId $favVideo2 $episodeId)) "Video favorites missing movie or episode"
    Write-Host 'ok: legacy routes, UserData updates, Episode/Series/Season favorites'

    # 5. BoxSet favorites (query must filter by IsFavorite, not return all collections).
    $boxFavBefore = Get-Items 'recursive=true&includeItemTypes=BoxSet&filters=IsFavorite&limit=100'
    Assert (-not (Test-ContainsId $boxFavBefore $ccId)) "unfavorited BoxSet appeared in favorites query"
    $r = ApiPost "/UserFavoriteItems/$ccId"
    Assert ($r.IsFavorite -eq $true) "favoriting BoxSet failed"
    $boxFavAfter = Get-Items 'recursive=true&includeItemTypes=BoxSet&filters=IsFavorite&limit=100'
    Assert ((Test-ContainsId $boxFavAfter $ccId) -and -not (Test-ContainsId $boxFavAfter ([string]$myFav.Id))) "BoxSet favorites query did not return only favorited collection"
    $ccDetail = ApiGet "/Users/$($script:uid)/Items/$ccId"
    Assert ($ccDetail.UserData.IsFavorite -eq $true) "BoxSet detail UserData IsFavorite not true"
    $r = ApiDelete "/UserFavoriteItems/$ccId"
    Assert ($r.IsFavorite -eq $false) "unfavoriting BoxSet failed"
    $boxFavNone = Get-Items 'recursive=true&includeItemTypes=BoxSet&filters=IsFavorite&limit=100'
    Assert (-not (Test-ContainsId $boxFavNone $ccId)) "unfavorited BoxSet remained in favorites query"
    Write-Host 'ok: BoxSet favorite toggle and filtered favorites query'

    # 6. Streamyfin Favorites page query shapes.
    $sfVideo = Get-Items "userId=$($script:uid)&sortBy=SeriesSortName,SortName&sortOrder=Ascending&filters=IsFavorite&recursive=true&fields=PrimaryImageAspectRatio&collapseBoxSetItems=false&excludeLocationTypes=Virtual&enableTotalRecordCount=true&startIndex=0&limit=50&includeItemTypes=Video"
    Assert ((Test-ContainsId $sfVideo $alphaId) -and (Test-ContainsId $sfVideo $episodeId) -and -not (Test-ContainsId $sfVideo $betaId)) "Streamyfin Favorites Video query mismatch"
    $sfSeries = Get-Items "userId=$($script:uid)&sortBy=SeriesSortName,SortName&sortOrder=Ascending&filters=IsFavorite&recursive=true&fields=PrimaryImageAspectRatio&collapseBoxSetItems=false&excludeLocationTypes=Virtual&enableTotalRecordCount=true&startIndex=0&limit=50&includeItemTypes=Series"
    Assert (Test-ContainsId $sfSeries $seriesId) "Streamyfin Favorites Series query mismatch"
    $sfMovie = Get-Items "userId=$($script:uid)&sortBy=SeriesSortName,SortName&sortOrder=Ascending&filters=IsFavorite&recursive=true&fields=PrimaryImageAspectRatio&collapseBoxSetItems=false&excludeLocationTypes=Virtual&enableTotalRecordCount=true&startIndex=0&limit=50&includeItemTypes=Movie"
    Assert ((Test-ContainsId $sfMovie $alphaId) -and -not (Test-ContainsId $sfMovie $betaId)) "Streamyfin Favorites Movie query mismatch"
    $sfPlaylist = Get-Items "userId=$($script:uid)&sortBy=SeriesSortName,SortName&sortOrder=Ascending&filters=IsFavorite&recursive=true&fields=PrimaryImageAspectRatio&collapseBoxSetItems=false&excludeLocationTypes=Virtual&enableTotalRecordCount=true&startIndex=0&limit=50&includeItemTypes=Playlist"
    Assert ($sfPlaylist.Count -eq 0) "Playlist favorites should remain empty"
    Write-Host 'ok: Streamyfin Favorites query shapes (Video/Series/Movie; Playlist empty)'

    # 7. Persistence across server restart (state reload from disk, still no GUI).
    $oldStarted = [int]$st.started_at
    Stop-ProcessSafe $proc
    Start-Sleep -Milliseconds 800
    $proc2 = Start-Process -FilePath $Exe -ArgumentList @('--serve') -PassThru -WindowStyle Hidden
    $procs += $proc2
    $st2 = Wait-Server $port ($oldStarted + 1)
    $ud2 = ApiGet "/UserItems/$alphaId/UserData"
    Assert ($ud2.IsFavorite -eq $true) "favorite did not survive server restart"
    $boxes2 = Get-Items 'recursive=true&includeItemTypes=BoxSet&limit=100'
    $myFav2 = @($boxes2 | Where-Object { $_.Name -eq 'My Favorites' }) | Select-Object -First 1
    Assert ($myFav2) "My Favorites collection missing after server restart"
    Write-Host 'ok: favorites and live My Favorites collection survive server restart'

    Write-Host 'PASS: favorites interop test complete'
} finally {
    foreach ($p in $procs) { Stop-ProcessSafe $p }
    $env:LOCALAPPDATA = $oldLocal
    if ($null -eq $oldMulti) { Remove-Item Env:TORLINK_MULTI_INSTANCE -ErrorAction SilentlyContinue } else { $env:TORLINK_MULTI_INSTANCE = $oldMulti }
    foreach ($k in @('TORLINK_RPC_PORT', 'TORLINK_RPC_SECRET', 'TORLINK_ARIA2_BT_PORT')) {
        if ($oldEnv.ContainsKey($k)) { Set-Item -Path "env:$k" -Value $oldEnv[$k] } else { Remove-Item "env:$k" -ErrorAction SilentlyContinue }
    }
    if ($tempRootCreated -and -not $KeepTemp) { try { Remove-Item -Recurse -Force $root -ErrorAction SilentlyContinue } catch {} }
}

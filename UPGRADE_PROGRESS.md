# Torlink Desktop — Roadmap Upgrade Progress (v0.8.0)

Started from v0.7.0 (`fef6146`). Implementing the user's prioritized roadmap items #2–#5 (skipping #1 code signing / CI release pipeline).

## Status checklist

### #2 DPAPI/credential security + server hardening
- [x] DPAPI protect TMDB API key in `stream.json` (legacy plaintext auto-migrates; `api_key_protected`; verified no `eyJ` left on disk)
- [x] DPAPI protect Streamyfin display credential in `serve.json` (`password_protected`; legacy plaintext auto-migrates)
- [x] Salted PBKDF2-HMAC-SHA256 password hash (120k iterations) in `serve.json`; server verifies constant-time (`password_hash`, `password_salt`)
- [x] Access-token expiry (30 days) in `auth_session`; expired tokens removed + 401
- [x] Login rate limiting per remote IP (8 failures -> 429 lockout 60s, longer at 12/16; verified `401×8, 429, correct=429`)
- [x] Client revocation: Settings per-client Revoke + Sign out all (atomic-ish control file `serve-control.txt` consumed by server; clears tokens + WS sessions)
- [x] Tailscale-only access default (`allow_lan=false` -> localhost + 100.64.0.0/10 only, 403 otherwise; Settings Allow LAN / Tailscale only toggle; verified 403 vs 200)

### #3 TMDB metadata/artwork + subtitles for Streamyfin library
- [x] Server writes `serve-catalog.tsv` after scan for Blood enrichment worker
- [x] Blood enrichment worker `serve_meta.blood`: TMDB search/details, cache-aware, background via `StreamReq.EnrichServe`, max 12 new items per run
- [x] Download TMDB poster w500 / backdrop w780 JPEG into `%LOCALAPPDATA%\torlink\data\serve-art\<id>_p.jpg|_b.jpg`
- [x] C server reads `serve-metadata.tsv` every 1.5s; applies title/year/overview/runtime ticks/rating/genres/artwork to DTOs; series metadata inherited by seasons/episodes
- [x] Image endpoint serves real artwork (Primary/Backdrop, HEAD support); generated poster fallback
- [x] Sidecar subtitle discovery (`.srt/.vtt/.ass/.ssa`, language suffix) + Jellyfin external subtitle MediaStreams + DeliveryUrl + anonymous stream endpoints (verified en/es SRT)
- [x] Enrichment triggered from UI worker while server enabled + `--prefetch`; verified real TMDB metadata for Fight Club (1999) and Breaking Bad (2008) + downloaded artwork

### #4 QR pairing + one-click connection + client revoke
- [x] Native QR PNG generator integrated (Nayuki QR-Code-generator, MIT; `native/qrcodegen.c/h`, `torlink_qr_png`)
- [x] Settings card shows QR code for server URL + credentials (decoded to image in memory, temp PNG deleted immediately; no plaintext credential file left)
- [x] One-click Copy URL / Copy login / QR instructions + automatic QR refresh on URL/credential changes
- [x] Per-client Revoke + Sign out all clients UI wired to server control file (verified UI revoke removes token/status)

### #5 Tray/minimize-to-tray, notifications, single-instance handling
- [x] Single-instance mutex for UI (`torlink_claim_single_instance`) + activates/restores existing window including hidden-to-tray (verified second launch exits, first becomes visible)
- [x] Native tray icon + Open/Quit menu + close-to-tray toggle in Settings (verified close hides with process alive; config `closeToTray`)
- [x] Windows balloon notifications via tray (`torlink_notify`): download complete, update ready, Streamyfin server running
- [x] Config persistence for `closeToTray` in `config.json`

## Implementation notes
- New native files: `native/torlink_win_ext.c` (DPAPI/PBKDF2/tray/notify/single-instance), `native/qrcodegen.c/.h`.
- New Blood files: `secret.blood` (DPAPI/PBKDF2 helpers + tests), `serve_meta.blood` (metadata/art enrichment + test).
- New config fields: `serve.json` (`password_hash`, `password_salt`, `password_protected`, `allow_lan`; plaintext `password` no longer written), `config.json` (`closeToTray`), `stream.json` (`api_key_protected`).
- Verified baseline on isolated profile: DPAPI migration, PBKDF2 login, TMDB metadata + artwork, subtitle streams, QR UI, allow-LAN toggle, revoke UI, rate limit, tray/single-instance.
- Verification baseline after final changes: `blood check`, `blood test` (26/26), `blood lint` (0 findings), `scripts/build.ps1` -> v0.8.0.
- Release version: **0.8.0**.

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

---

# v0.9.0 - Personal Media Center upgrade (new 5 milestones)

### 1. Local Library + Theater Player
- [x] Native `torlink_local_library_scan` export writing `serve-library.tsv` + `serve-library-subs.tsv` (full metadata, path, container, subtitles)
- [x] Local Library view in Stream workspace with TMDB metadata, real/generated artwork, rating/year/genres, progress bar/resume, watched state, filter/search
- [x] WebView2 local HTML player (`torlink_wv_open_html`) using virtual-host mapped folder + `<video>` controls, autoplay, resume seek, sidecar subtitle tracks (SRT->VTT data URLs)
- [x] Local playback progress saved to shared `serve-state.tsv` (and server control file `state` command when server running), marks played at 90%, periodic autosave
- [x] Local library auto-refresh (streaming workspace) + Rescan button + Organize button
- [x] `--library-scan` / `--library-organize` headless CLI modes for verification

### 2. Unified search + shared metadata/progress
- [x] Stream search shows matching local library items ("In your library") alongside TMDB results; local-only search works without a TMDB key; clicking plays local file
- [x] Local library uses same TMDB metadata/artwork/subtitles/progress as Streamyfin server (enrichment now runs whenever TMDB key exists)
- [x] Settings search filter (searchable settings) + quick "Local Library" shortcut in Settings header and sidebar

### 3. Download organizer + auto-subtitles + streaming optimizations
- [x] Native hardlink organizer: scan download folder, hardlink video files + sidecars into `%LOCALAPPDATA%\torlink\library\Movies|TV Shows/...` preserving seeding; C server scans library dir first and dedupes by NTFS file ID (verified hardlinks + dedupe)
- [x] Organizer triggered on download completion and via Local Library Rescan / Organize / Settings button; parses Movie (Year) and Show SxxEyy names
- [x] Automatic skip of sample/trailer/extras/featurettes/bonus in organizer and scanner
- [x] Sequential/preferred piece download option: Settings toggle `sequentialDownload`; aria2 addUri passes `bt-prioritize-piece: "head,tail"` when enabled (default on)
- [x] Auto-subtitles: optional OpenSubtitles REST API key setting (DPAPI-protected in stream.json) + best-effort English SRT fetch on Local Library scan into organized sidecar path (worker POST /download, rescan exposes it to server + player)

### 4. Subtitles/audio tracks + optional FFmpeg remux/transcode
- [x] Local player exposes all discovered sidecar SRT/VTT subtitle tracks in `<video>` controls (ASS/SSA skipped with fallback note)
- [x] Native FFmpeg detection (tools\ffmpeg.exe / exe dir / PATH) + Settings status
- [x] Async FFmpeg remux (`-c:v copy -c:a aac -movflags +faststart` -> cache MP4) for MKV/AVI/TS/MOV/WMV/FLV local playback; progress notice; auto-play when ready; fallback message when FFmpeg missing; failure marker/timeout handling
- [x] Streamyfin MediaStreams continue to expose sidecar subtitles; remuxed path used by desktop local player

### 5. UI polish
- [x] Searchable Settings field filtering cards/rows
- [x] Shared-element-style transitions: fade/spring cards in Local Library and search (fade_enter + enter_dy on cards)
- [x] Command palette / quick actions overlay (navigation + local library quick play + rescan + settings)
- [x] Keyboard shortcuts: Ctrl+K palette, Esc closes palette/context overlays
- [x] Design consistent with existing colorful icon tiles/pills

## v0.9.0 implementation notes
- New Blood file: `local_library.blood` (TSV model, shared progress writer, SRT->VTT, local player HTML, sidecar target, filter helpers, tests).
- New native exports: `torlink_local_library_scan`, `torlink_organize_library` in `native/torlink_serve.c`; `torlink_wv_open_html` (+ virtual host mapping) in `native/torlink_webview.c`; `torlink_ffmpeg_available`, `torlink_ffmpeg_remux` in `native/torlink_win_ext.c`.
- New config fields: `stream.json` (`os_api_key_protected`), `config.json` (`sequentialDownload`), `serve.json` (`library_dir` default `%LOCALAPPDATA%\torlink\library`).
- Verified organizer/scan on isolated profile: hardlinks created with expected Movies/TV Shows paths, sample/trailer skipped, sidecar hardlinked, library TSV/subs TSV point to organized library paths, dedupe prefers library copy, original download remains hardlinked for seeding.
- Verification baseline after final changes: `blood check`, `blood test` (27/27), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.9.0**.

---

# v0.9.1 - Quick mobile watch QR

- [x] "Show QR" action in Stream movie/TV card right-click context menu.
- [x] QR modal shows the current embedded stream source URL (Copy link, source/type pills, Esc/backdrop close).
- [x] Movie/TV details hero section displays the QR live for the current stream source + season/episode, updating when the source changes.
- [x] QR encodes the same embed URL used by the desktop WebView2 player, so scanning opens the embedded player directly in the phone browser without Streamyfin.
- [x] QR PNG generated in memory via native `torlink_qr_png` (temp PNG deleted immediately); dedicated upload pipeline reuses GPU image cache.
- Verification: `blood check`, `blood test` (27/27), `blood lint` (0 findings), `scripts/build.ps1`.

---

# v0.10.0 - AI-ready CLI + MCP interface

- [x] Shared core operations in `ai.blood` (status, torrent search via existing net workers, downloads list/wait/queue actions, local library list/scan/play, mobile QR generation, redacted settings get/set).
- [x] JSON CLI dispatcher: `status`, `search`, `downloads list|add|pause|resume|remove|wait`, `library list|scan|organize|play`, `qr play`, `settings get|set`, `help`.
- [x] MCP stdio server in `ai_mcp.blood`: initialize/ping, tools/list + tools/call (11 tools with readOnlyHint annotations), resources/list + resources/read (4 resources), prompts/list, JSON-RPC errors.
- [x] Console-subsystem launcher `torlink-cli.exe` (subpackage `cli-launcher`) forwards args/stdin/stdout and propagates exit codes so PowerShell/agent hosts wait properly; MCP pipes work cleanly.
- [x] Durable GUI command queue `%LOCALAPPDATA%\torlink\data\ai-control.txt` consumed in Tick (play_local, download_add/pause/resume/remove, library_reload, set_sequential, set_source, set_lang); GUI auto-launched when a queued write needs it.
- [x] Security/AI-native controls: secrets redacted (DPAPI keys stay protected), download dir scoped to config, validation/control-character rejection, audit log `ai-audit.log`, read-only MCP hints, no new listening sockets.
- [x] Docs: `docs/AI.md` with CLI reference, OpenCode/Hermes MCP config examples, architecture and safety notes; README AI section.
- Verified isolated-profile CLI and MCP: status, library list/filter, library scan/organize, qr PNG, settings get/set queue, downloads add validation, live torrent search, MCP initialize/tools/list/tools/call/resources/read, console launcher exit codes and piped stdio.
- Verification baseline: `blood check`, `blood test` (28/28), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.10.0**.

---

# v0.11.0 - AI subscriptions + built-in AI features

- [x] AI provider settings in `config.json`: `aiProvider`, `aiModel`, `aiHermesProvider`, `aiDailySuggestions`; Settings → AI Assistant card with presets (OpenCode Go, OpenAI/ChatGPT via Hermes, OpenCode via Hermes, Hermes default), provider cycle, model/provider fields, Save, Test connection, Sign in console, daily toggle.
- [x] Subscription-native bridges: native `torlink_ai_find_bridge` detects local OpenCode CLI / Hermes Agent; `torlink_ai_exec` runs prompts with timeout + captured stdout/stderr; `torlink_ai_open_login` opens the OpenCode auth / Hermes model login console. No provider tokens/API keys stored by Torlink.
- [x] Background AI worker (`ai_worker.blood`, separate channel/thread, prepared requests so worker only uses shareable services) + events; OpenCode formats parsed from JSON stream, Hermes plain output; errors/timeouts surfaced.
- [x] Daily AI picks background job: generates `ai-suggestions.tsv` + `ai-daily.state` once per 24h (UI Tick + `--prefetch` when enabled, unmetered prefetch path), displayed on Discover and Local Library as AI picks cards with one-click torrent search.
- [x] AI metadata fill: detects Local Library items missing metadata, asks AI for canonical title/year/type/series/season/episode/genres/overview, writes `ai-metadata.tsv`; `local_library.blood` merges AI fallback metadata when TMDB metadata is absent.
- [x] AI organize plan: analyzes messy/ambiguous media filenames and saves non-destructive plan to `ai-organize-plan.tsv`.
- [x] CLI `ai status|test|ask|suggestions|fix-metadata|organize-plan`; settings keys `ai.provider`, `ai.model`, `ai.hermesProvider`, `ai.dailySuggestions`; GUI control queue commands for AI settings.
- [x] MCP tools `ai_status`, `ai_ask`, `ai_daily_suggestions`, `ai_fix_metadata`, `ai_organize_plan` + resource `torlink://ai-suggestions`.
- [x] Docs: `docs/AI.md` AI subscription configuration, features and future AI ideas; README AI section updated.
- Verified isolated profile with OpenCode subscription bridge: `ai test` -> OK, `ai ask` -> PONG, `ai suggestions --refresh` -> 5 valid picks, `ai fix-metadata` -> 2/2 items filled and merged into `library list`, `ai organize-plan`, bridge detection paths. (Hermes openai-codex bridge verified directly with matching args; isolated LOCALAPPDATA uses empty Hermes config by design.)
- Verification baseline: `blood check`, `blood test` (28/28), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.11.0**.

---

# v0.11.1 - AI provider UX + model picker + config repair

- [x] Fixed legacy `config.json` writer bug: `config_to_json` closed the root object right after `indexers`, leaving `closeToTray`/`sequentialDownload`/AI fields outside JSON. `load_config` now repairs existing malformed configs in memory; next save writes valid JSON. This caused Test connection to report "Choose an AI provider first" even after selecting OpenCode.
- [x] Test connection request now uses the live `AppState.config` directly (also saved) instead of re-reading config from disk.
- [x] Redesigned AI Assistant card: selectable provider tiles (Off / OpenCode / Hermes Agent), quick preset chips, clearer step labels (1 Choose provider, 2 Choose a model), status pills/messages, Sign in + Test connection actions, Hermes provider chips (OpenAI Codex, OpenCode Console, Hermes default).
- [x] Model picker dropdown: `AiReq.Models` worker calls `opencode models` for OpenCode; Hermes reads `provider_models_cache.json` for the selected provider (or OpenCode catalog for opencode-console / fallback). Loading/error/empty states, selectable list with checkmarks, `(Hermes default model)` entry, custom model ID field, Save.
- [x] New messages/events: `AiPickProvider`, `AiPickHermesProvider`, `AiFetchModels`, `AiPickModel`, `AiModelsClose`, `AppEvent.AiModelsDone`.
- [x] CLI `torlink-cli ai models` added; docs updated with model picker and config repair notes.
- Verified isolated profile with legacy malformed config: `settings get` repaired ai.provider=opencode, `ai test` -> OK, `ai models` -> 29 OpenCode models; Hermes `ai models` with openai-codex cache -> 18 models.
- Verification baseline: `blood check`, `blood test` (28/28), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.11.1**.

---

# v0.12.0 - All AI leverage ideas implemented

- [x] Natural-language library assistant: `ai assistant <prompt>` CLI, MCP `ai_library_assistant`, palette `ai ...`/`?...`; context includes library, progress, gaps, duplicates, downloads, history.
- [x] Subtitle intelligence: C sidecar titles detect forced/foreign/SDH/HI; native `torlink_probe_audio_langs` probes FFmpeg audio languages and local player auto-selects matching/default subtitle track; AI subtitle translation task (`ai translate-subs <id>`) writes `<name>.en.ai.srt`; worker + CLI + MCP.
- [x] Missing poster/thumbnail pipeline: AI metadata now optionally calls public `serve_tmdb_enrich_one` for real TMDB artwork when a key exists; native GDI `torlink_generate_cover` generates 300x450 BMP fallback covers for unmatched items; `ai-metadata.tsv` stores poster/backdrop; Local Library loads local poster files via `ThumbReq.LocalFile`; verified 5/5 TMDB matches with art and 5/5 AI covers without TMDB key.
- [x] Smart organizer apply queue: native `torlink_link_file` (hardlink with copy fallback); `local_apply_organize_plan` with path safety + applied log; `local_rollback_organize`; CLI/MCP/UI confirm flow; verified 5 files linked and rollback removed 5.
- [x] Duplicate & quality detection: `local_find_duplicates` scores 4K/HDR/HEVC/remux/BluRay/size, picks best copy, lists others without deleting; CLI `library duplicates`, MCP tool, Local Library "Library health" section.
- [x] Episode completion gaps: `local_series_gaps`; CLI `library gaps`, MCP tool, Local Library health section with Find torrent; verified missing S01E03.
- [x] Natural-language torrent query expansion: `ai_task_expand_query`, CLI `ai search-expand`, MCP `ai_expand_search`, worker event `AiSearchVariants`, Torrents topbar AI expand button + clickable variant chips.
- [x] Personalized home rows + mood collections: daily prompt returns suggestions + collections, saved to `ai-collections.tsv`; UI renders mood collection rows on Discover and Local Library; CLI `ai collections`, MCP resource.
- [x] AI download triage: `ai_task_triage`, plan TSV, CLI `ai triage` / `ai apply-triage --yes`, MCP tools, UI buttons + status; verified pause suggestion and queued apply.
- [x] AI daily digest notifications: `ai_task_digest`, `ai-digest.txt` + state, daily UI tick notifies via `notify_user`, CLI `ai digest`, MCP resource/tool; verified generated digest.
- [x] Voice-style command palette: natural commands `play next episode`, `find a comedy under 2 hours`, `library gaps`, `ai <question>`; local matches play, torrent search jumps to Torrents, AI questions use assistant.
- [x] Docs updated (`docs/AI.md` implemented feature list + further ideas, README AI section); CLI help and MCP schemas extended.
- Verification baseline: `blood check`, `blood test` (29/29), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.0**.

---

# v0.12.1 - HEVC / 10-bit local playback fix

- Root cause: "In the Lost Lands" MKV is HEVC Main 10 (yuv420p10le); the old FFmpeg remux copied the HEVC stream into MP4, which WebView2 cannot decode, so the theater reported stream failure.
- Native `torlink_media_needs_transcode` probes video codec/pixel format via FFmpeg (`ffmpeg -i` stderr) and flags HEVC / 10-bit / non-WebView2 codecs.
- `torlink_ffmpeg_remux` now chooses: copy video for H.264 8-bit/VP8/VP9/AV1 8-bit, otherwise transcode `-c:v libx264 -preset veryfast -crf 20 -pix_fmt yuv420p -profile:v high -c:a aac -b:a 192k -ac 2 -movflags +faststart`; strips subtitles/data (`-sn -dn`); captures FFmpeg stderr to `<output>.log` on failure.
- Cache key bumped to `<id>.v2.mp4` so old HEVC remux caches are ignored; legacy `<id>.mp4` is deleted when a new preparation starts.
- `local_play_item` now probes direct-play candidates too (HEVC MP4 is transcoded instead of played directly); UI/notice wording updated to remux or H.264 transcode.
- Added `torlink-cli library probe <file>` diagnostic (needsTranscode + audioLangs).
- Verified: probe returns needsTranscode=true for HEVC Main 10 MKV; end-to-end isolated GUI flow auto-transcoded a 3s HEVC clip to H.264 yuv420p + AAC stereo and stayed alive; manual ffmpeg transcode verified same output.
- Verification baseline: `blood check`, `blood test` (29/29), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.1**.

---

# v0.12.2 - FFmpeg progress, external player menu, GPU transcode

- [x] Live remux/transcode progress: native `torlink_ffmpeg_progress` (active/done/failed/percent/outSec/durSec/speed/fps/eta/mode) fed by FFmpeg `-progress pipe:1`; Local Library row shows progress bar, percent, mode (remux / GPU transcode / CPU transcode), speed, elapsed/total time and ETA.
- [x] GPU acceleration: transcode path auto-detects `h264_nvenc`, `h264_qsv`, `h264_amf`, `h264_mf`; tries GPU encoder first and falls back to CPU libx264 on failure; remux stream-copy path needs no GPU. Failure logs kept at `<cache>.log`.
- [x] Right-click Local Library card context menu: Play in Torlink theater, Open in external video player (`ShellExecuteW`), Open containing folder, Copy file path; Esc/backdrop close; hint in Local Library toolbar.
- [x] Prevent concurrent remux jobs; cleanup old legacy cache; failure notice includes log path.
- Verified isolated flow: HEVC 10-bit clip transcoded to H.264 yuv420p + AAC stereo with new progress-enabled remux worker and auto-played; app stayed alive; output valid.
- Verification baseline: `blood check`, `blood test` (29/29), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.2**.

---

# v0.12.3 - Auto-update replacement fix when background server is running

- Root cause: installed app 0.12.0 kept showing update because staged 0.12.2 helper could not replace `torlink.exe` (Win32 error 5). The background `torlink.exe --serve` process runs from the installed exe path and locks the image, so `MoveFileEx(..., MOVEFILE_REPLACE_EXISTING)` failed on every exit, leaving the staged update stuck and the update banner visible.
- Fix in `torlink_update_swap` (`native/torlink_win.c`): if direct replace fails, rename the running target exe to `torlink.exe.old` on the same volume (Windows permits renaming a running image), move the staged exe into place, keep the old process alive, and delete `.old` when possible (cleaned on a later update if still locked). `.old2` fallback if `.old` itself is locked.
- Verified with a live running target process: staged helper replaced target exe while old process stayed alive; target hash matched new build, no update-error.log, exit code 0.
- Verification baseline: `blood check`, `blood test` (29/29), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.3**.

---

# v0.12.4 - Instant local playback with bundled mpv, local theater fix

- [x] Root cause of local theater playback failure fixed: the WebView2 `NavigationStarting` guard canceled `NavigateToString` (which uses a `data:text/html;...` URI) with `WEB_ERROR_STATUS_OPERATION_CANCELED`, so the local player page never loaded even after a valid remux. `on_nav_start` now allows `data:text/html` while `g_use_html` is set. Added `webview-player.log` diagnostics and video `error`/`loadedmetadata` bridge messages.
- [x] Bundled native player: `tools\mpv.exe` (mpv with FFmpeg/libass/hardware decoding built in) plays Local Library files instantly with no remux/transcode pass, including MKV, HEVC Main 10, AV1 and EAC3. New `native/torlink_mpv.c` embeds mpv in an owned overlay window, drives it over JSON IPC (time/duration/pause/eof/loading/failed flags), supports play/pause/seek/reload, OSC controls, preferred audio language, resume position and OS-level fullscreen with Esc exit.
- [x] Local Library playback flow tries native mpv first; WebView2 + FFmpeg remux/transcode (with live progress, GPU encoders and external-player context menu) remains as fallback when mpv is not available.
- [x] Distribution: `scripts/fetch-mpv.ps1` downloads the pinned shinchiro build and verifies SHA-256; build/installer/portable zip include `tools\mpv.exe` and its license files. Releases upload `mpv.exe`; existing auto-updated installs download it once in the background (`UpdateReq.EnsureMpv`) into `%LOCALAPPDATA%\torlink\tools\mpv.exe`, and `--prefetch` also fetches it on unmetered networks.
- [x] Local Library toolbar shows "Native player ready (instant codecs)"; player header/status/hint reflect native mpv vs WebView2 fallback.
- Verified isolated flow: bundled `dist\tools\mpv.exe` played the real HEVC Main 10 MKV ("In the Lost Lands") instantly in the embedded mpv overlay (video frame and OSC rendered, progress saved) without remuxing; OSC play/pause click toggled mpv pause while the main Torlink window kept keyboard focus. Tiny HEVC clip auto-played and marked played. WebView2 + FFmpeg fallback verified with mpv absent (`nav_done ok=1`, `video_meta` loaded). `blood check`, `blood test` (29/29), `blood lint` (0 findings), `scripts/build.ps1` passed.
- Release version: **0.12.4**.

---

# v0.12.5 - Native player fullscreen toggle and double-click

- [x] Fixed native mpv fullscreen: mpv's OSC fullscreen button and double-clicking the video both emit mpv's `fullscreen` property; `torlink_mpv.c` now observes that property over IPC and maps it to Torlink's OS-level fullscreen/bounds, while the Blood UI header Fullscreen button echoes the state back to mpv so all controls stay in sync.
- [x] Esc exits native fullscreen: `torlink_mpv_flags` polls the async Escape key state each UI tick while fullscreen and exits through the same synchronized path (clears stale key state so earlier presses cannot trigger on entry).
- [x] Verified isolated: header Fullscreen button enters fullscreen; double-click enters and exits fullscreen; OSC fullscreen button enters fullscreen; Esc exits fullscreen; mpv pause click still works while the main window keeps keyboard focus.
- Verification baseline: `blood check`, `blood test` (29/29), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.5**.

---

# v0.12.6 - Cursor-synced player controls and keyboard shortcuts

- [x] Native player OSC now follows cursor visibility: `osc-visibility=auto` plus Torlink-side cursor tracking over mpv IPC (`script-message osc-show/osc-hide`). Controls appear when the mouse moves over the video, hide after 1s of no movement together with mpv's cursor autohide, hide when the cursor leaves the player, and reappear on re-entry. (mpv's own auto mode does not react while the host overlay is non-activating.)
- [x] Keyboard shortcuts for the native player: Space pauses/resumes, Left/Right seek backward/forward 10 seconds (`seek ±10 relative+exact`). Implemented by subclassing the main window WndProc so keys work while the Torlink window keeps focus; auto-repeat is ignored.
- [x] Fixed IPC plumbing: observe commands are sent on the reader connection (mpv only delivers property events to the requesting client) and command writes use a separate full-duplex connection with response draining; commands are no longer dropped after the first reply. This also restores live player status/progress updates.
- [x] Updated native player hint/README with the new controls.
- Verified isolated: OSC hidden at startup after idle, shown on mouse move, hidden after 1s idle, hidden when cursor leaves and shown on re-entry; Space toggled pause both ways; Right/Left seeked about +10s/-10s; app stayed alive; status shows "Playing in native player".
- Verification baseline: `blood check`, `blood test` (29/29), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.6**.

---

# v0.12.7 - Update check without GitHub API rate limits (HTTP 403 fix)

- [x] Root cause: update checks used the unauthenticated GitHub REST API (`api.github.com/.../releases/latest`), which allows only 60 requests/hour per IP and returns HTTP 403 when exhausted (shared IPs/background prefetch make this likely). The app surfaced this as `Update check failed: HTTP 403`.
- [x] Switched the primary update check to the public GitHub Releases Atom feed (`https://github.com/Han-Anonymous/Blood-Torlink/releases.atom`), which is not subject to the REST API rate limit. The parser extracts the latest tag, title, release URL, publish date and release notes; the standalone Windows executable asset URL is derived from the release tag (`releases/download/<tag>/Blood-Torlink-<version>-win64.exe`).
- [x] GitHub REST API remains only as a fallback when the Atom feed request/parse fails. Auto-update/download/self-replace works with feed metadata (asset size/digest optional: size check and digest verification are skipped when absent, PE/signature checks still apply).
- [x] Update UI omits unknown asset size instead of showing `0 B`.
- [x] Added unit test for Atom feed parsing and asset URL construction.
- Verified live check against the current release: Settings -> Updates shows "Installed: v0.12.6 - Latest release: v0.12.6 - You're up to date" (checked just now) with no API call.
- Verification baseline: `blood check`, `blood test` (30/30), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.7**.

---

# v0.12.8 - Visible AI Assistant UI

- [x] Added a visible **AI Assistant** sidebar item (always present in both workspaces, with Ready/Setup dot and busy spinner) and an **AI** button in both top bars. Previously AI features were only reachable from the lower Settings AI card, the Quick palette (`Ctrl+K`, `ai <question>`), Torrents AI expand, or CLI/MCP, so they were easy to miss.
- [x] Added a dedicated **AI Assistant overlay**: provider/model status, Connected/Setup needed state, Sign in / Test connection, natural-language Ask box (Enter to ask), quick AI tools (Daily picks, Metadata + covers, Organize plan, Translate subtitles, Triage downloads, Pause low-priority, Daily digest, Apply organize plan + confirm, Rollback), full scrollable answer area, and AI settings shortcut.
- [x] `Open AI settings` closes the overlay and jumps to Settings filtered to the AI Assistant card (using filter "AI Assistant" to avoid matching unrelated cards like Tailscale).
- [x] AI assistant answers and daily digests are stored in full (`ai_answer`, `ai_answer_prompt`, `ai_answer_ok`) and shown in the overlay; palette `ai/ask/?` questions open the panel and display the answer instead of only a truncated notice.
- [x] Added **Open AI assistant** shortcut in the Settings AI card and updated README + docs/AI.md with step-by-step usage.
- Verified UI in isolated profile: sidebar/topbar entry points visible; setup overlay opens with Open AI settings jump (filtered AI card); connected overlay renders provider/model, tools and scrollable answer; AI settings jump works.
- Verification baseline: `blood check`, `blood test` (30/30), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.8**.

---

# v0.12.9 - Fix "Restart & install now" with Atom-feed updates (empty digest)

- [x] Root cause: after switching update checks to the Atom feed, `UpdateRelease.asset_digest` is empty. `torlink_utf8_to_wide("", 0)` returned NULL, so both `torlink_update_spawn_helper` and `torlink_update_swap` skipped their entire body: the helper process was never spawned on "Restart & install now"/normal exit, and a manually spawned helper could not swap the exe. This affected all Atom-feed updates.
- [x] `torlink_utf8_to_wide` now returns an allocated empty wide string for zero-length input, so helper spawn and swap run with empty digest (digest verification is skipped when no digest is provided, as before; PE validation and safe rename/swap remain).
- [x] UI-downloaded updates now also write `stage.json` (matching `--prefetch` staging), so a staged update can be recognized/reused on the next launch.
- [x] Verified: helper swap with empty digest works; spawn+swap flow works end-to-end (tested with a fixed build against the published release).
- Verification baseline: `blood check`, `blood test` (30/30), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.9**.

---

# v0.12.10 - Rich AI pick cards with TMDB posters

- [x] AI picks and mood collection cards now use the same rich poster-card layout as Discover/search: poster art, rating and Movie/TV badges, title, year/genres, AI reason line, hover preview panel, click-for-details and Find torrent button.
- [x] Added background TMDB resolution for AI suggestions: `StreamReq.ResolveAi` searches TMDB for each suggestion (title + year, fallback without year), scores candidates by title/type/year, and returns `AiResolved` entries (id, poster, rating, genres, overview). `schedule_stream_images` downloads the resolved posters for Discover and Local Library.
- [x] Resolved cards open TMDB details on click and support the right-click menu (Watch Later, Playlist, Find torrents); unresolved cards keep the rich layout with a sparkles cover, AI pick badge and click-to-search torrents.
- [x] AI picks are re-resolved automatically when suggestions, language or TMDB key change; cleared when the TMDB key is removed.
- Verified isolated with real AI picks/collections + TMDB key: all 14 suggestions resolved with posters; rich cards render posters, ratings, genres, reasons, hover preview and Find torrent/details actions.
- Verification baseline: `blood check`, `blood test` (30/30), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.10**.

---

# v0.12.11 - Streamyfin home rows + cast & crew metadata

- [x] Fixed Streamyfin Home sections: Streamyfin SDK 1.0.2 (Jellyfin 10.9+ API) calls `GET /Items/Latest` for "Recently added in Movies/TV Shows" and `GET /UserItems/Resume` for "Continue watching". Torlink only implemented the legacy `/Users/{userId}/Items/Latest` and `/Users/{userId}/Items/Resume` paths, so those requests returned 404 and the app showed endless skeleton cards. Added `/Items/Latest`, `/Items/Resume`, `/UserItems/Resume` routes (legacy paths retained) and a basic `/Shows/NextUp` implementation (next unplayed episode after the latest started/played episode per series).
- [x] Resume items are now sorted by `last_played` descending instead of file mtime.
- [x] Added Cast & crew / credits metadata: `serve_meta.blood` now requests TMDB `credits`, builds Jellyfin-compatible `People` entries (`Id`, `Name`, `Role`, `Type` Actor/Director/Writer, `PrimaryImageTag`) for up to 12 cast and 6 key crew, and downloads TMDB profile photos into `serve-art/person_<id>.jpg`. Existing metadata rows without people are refreshed automatically in the background (and by `--prefetch`).
- [x] Native server: added `meta_people`/`MetaEntry.people` parsing from `serve-metadata.tsv` (12th column), emits `"People":[...]` in item DTOs, serves person items at `/Items/{personId}` and `/Users/{userId}/Items/{personId}`, serves person photos at `/Items/{personId}/Images/Primary` (falls back to a generated portrait PNG), and filters `GET /Items?personIds=...` / `excludeItemIds` so Streamyfin's Cast & crew person pages and "More with <actor>" rows work.
- [x] Improved `/Items/{id}/Similar`: movies return movies, series return series, and candidates sharing genres are ranked first.
- [x] After auto-update, a still-running pre-update `torlink.exe --serve` process is detected via `serve-status.json` API version (new `api: 2` field) and restarted automatically by the desktop app on startup so the new Jellyfin routes and metadata are active immediately.
- [x] Test profile with isolated `--serve` (known credentials) verified: `/Items/Latest` returns a bare array with posters, `/UserItems/Resume` returns in-progress movies, `/Items?ids=<movie>&fields=People` returns 15 people with photos/roles, `/Items/{personId}` returns a Person DTO, person images return JPEGs, `/Items?personIds=` filters correctly, and Similar ranks genre matches. Metadata refresh from old 11-column TSV to people-populated 12-column TSV verified with `--prefetch --force`.
- Verification baseline: `blood check`, `blood test` (30/30), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.11**.

---

# v0.12.12 - Streamystats-inspired stats, recommendations, AI tools and BoxSets

- [x] Added append-only watch-history log (`watch-history.tsv`, TMDB ID + season/episode + user/client/device + watched seconds + completion + genres) written by the native Streamyfin server on PlaybackStart/Progress/Stopped and played toggles, by Local Theater (mpv/WebView2) as progress deltas, seeded from existing `serve-state.tsv` progress/played items, and populated by imports.
- [x] New **Stats** sidebar screen: all/year/month/week/today range filters, watch time, sessions, completion, streaks, movies vs TV split, 14-day watch-time chart, top genres, top cast & crew, most-watched titles, viewer profiles, yearly/monthly Wrapped recap, recent history timeline, live Streamyfin session controls (Pause/Resume/Stop/Revoke), storage/cleanup preview, and watch-history import.
- [x] Streamyfin/Jellyfin server: personalized `GET /Items/Suggestions` (watch history + genre/cast/rating scoring), cast-aware `/Items/{id}/Similar`, `BoxSet` collections + virtual Collections library (`includeItemTypes=BoxSet`, `parentId`, `/Items/{boxsetId}`, `/Children`, boxset artwork), `POST /Sessions/{id}/Playing/{Pause,Unpause,Stop,Seek}` with Jellyfin `Playstate` WebSocket frames, control-file session pause/resume/stop/seek, and status API version bumped to 3 (auto-restarts old background server after update).
- [x] Generated `serve-collections.tsv` BoxSets: Torlink Picks, "Because you watched ..." rows, AI mood collections mapped to Local Library items, My Watchlist, Leaving Soon (never-watched cleanup preview, nothing deleted) and My Favorites.
- [x] Recommendations: runtime-aware "What should I watch tonight?" pick, "Because you watched" rows in Local Library, unwatched recommendations excluding watched history, and personalized `/Items/Suggestions` on Streamyfin.
- [x] Local Library: All / Unwatched / In progress / Watched / Random filter chips, Surprise me, Tonight pick banner, "Because you watched" rows and right-click Mark watched/unwatched + Add/remove favorites synced with Streamyfin user data.
- [x] AI Assistant: persisted multi-turn conversation history with New chat; local grounded answers for stats/Wrapped/recommendation/unwatched/streak/library questions (works without an AI provider); stats/Wrapped/recommendations/history injected into AI prompts and daily digest.
- [x] CLI/MCP: `torlink-cli stats ...` (`all|today|week|month|year|history|recommend|tonight|import|wrapped|collections-refresh`) and `library search`; new MCP tools `watch_stats`, `watch_history`, `watch_recommend`, `watch_tonight`, `library_search`, `watch_history_import`, `stats_wrapped`, `serve_collections_refresh` and resources `torlink://watch-stats`, `torlink://watch-history`, `torlink://serve-collections`.
- [x] Watch-history import parser for Jellyfin Playback Reporting / Jellystat / Streamystats JSON arrays/objects and CSV/TSV headers with dedupe.
- [x] Verified isolated test profile: Streamyfin playback start/progress/stopped wrote history rows with delta seconds; `/Items/Suggestions` ranked the unwatched movie; BoxSet list/detail/children/poster and Collections view worked; session Pause/Unpause and control-file Stop worked; CLI stats/recommend/tonight/wrapped/import/history/collections-refresh worked; generated collections file contained Picks and Because-you-watched rows.
- Verification baseline: `blood check`, `blood test` (32/32), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.12**.

---

# v0.12.13 - Streamystats integration for Streamyfin

- [x] Native server now exposes the Streamystats-compatible API used by Streamyfin's **More > Integrations > Streamystats** screen, so Torlink can be entered directly as the Streamystats URL (same server URL as Jellyfin).
- [x] `GET /api/recommendations`: personalized unwatched Movie/Series recommendations ranked from watch history + genres/cast/rating, supporting `format=ids` (home rows) and `format=full` (item metadata, similarity, reason), `type`, `limit`, `jellyfinServerId`, `range` echo.
- [x] `GET /api/watchlists/promoted`, `GET /api/watchlists`, `GET /api/watchlists/{id}?format=ids|full`: generated BoxSet collections (Torlink Picks, Because you watched..., AI mood collections, My Watchlist, Leaving Soon, My Favorites) are exposed as promoted/public watchlists and work as Streamyfin home rows and Public Watchlists with Jellyfin item resolution. Numeric watchlist IDs derive deterministically from collection IDs.
- [x] Full watchlist CRUD for Streamyfin's Watchlists tab: `POST /api/watchlists`, `PATCH`/`DELETE /api/watchlists/{id}`, `POST /api/watchlists/{id}/items`, `DELETE /api/watchlists/{id}/items/{itemId}`; ownership checks, duplicate-name and validation errors, persistence in `serve-watchlists.tsv` and `serve-watchlist-items.tsv`. Promoted collections are read-only.
- [x] `GET /api/search` for Streamystats search: movies, series, episodes, seasons, actors/directors/writers and watchlists, `format=ids|full`, type filters and token matching across title/series/overview/genres/cast.
- [x] Jellyfin `/Items?ids=` now resolves Person IDs to Person DTOs (and BoxSet IDs) so Streamystats actor search results open person pages and cast photos; item IDs still return regular DTOs.
- [x] Settings Streamyfin card notes Streamystats integration and adds **Copy Streamystats URL**; server API version bumped to 4 so a running pre-update background server restarts automatically after update.
- [x] Auth uses existing Jellyfin tokens (`Authorization: MediaBrowser Token="..."`, `X-Emby-Token`, etc.); Streamyfin custom headers can stay None or Jellyfin.
- [x] Verified isolated server: `/api/recommendations` ids/full, `/api/watchlists/promoted`, promoted collection detail ids/full, watchlist create/update/delete/add/remove persisted and reloaded, `/api/search` ids/full for movie and actor queries, `/Items?ids=` Person + movie resolution.
- Verification baseline: `blood check`, `blood test` (32/32), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.13**.

---

# v0.12.14 - Seerr integration for Streamyfin + Torlink requests inbox

- [x] Native server now implements a Seerr/Overseerr-compatible API under `/api/v1/*` for Streamyfin's Seerr integration: `/status` (3.4.1), `/settings/public`, `/settings/discover` sliders, `/auth/jellyfin` password login (Torlink credentials) with `connect.sid` cookie session, `/auth/me`, X-Api-Key, cookie and Jellyfin-token authentication.
- [x] Streamyfin plugin auto-configuration: `GET /Streamyfin/v1/config/resolved` and legacy `/Streamyfin/config` return locked `seerrServerUrl` and `seerrApiKey` (persistent key in `serve-seerr-api-key.txt`), so Streamyfin discovers and signs in to Torlink's Seerr backend automatically without manual URL/key entry. `GET /api/v1/user/jellyfin/{jellyfinUserId}` supports API-key sign-in.
- [x] TMDB-backed Seerr catalog via WinHTTP + DPAPI TMDB key from `stream.json`: discover trending/movies/tv, multi-search, movie/TV/season/person/combined-credits details, ratings placeholders, `/api/v1/media` Recently Added built from Torlink's local library, generic snake_case-to-camelCase JSON conversion and mediaType injection for discover rows.
- [x] Seerr `mediaInfo` injection: local library matches expose `status: 5` (Available) + `jellyfinMediaId` + available TV seasons so Streamyfin opens/plays them directly in Torlink; pending/approved requests appear in details. Jellyfin item DTOs now emit `ProviderIds.Tmdb` for Streamyfin's Seerr links and "Request more".
- [x] Requests workflow: `POST /api/v1/request` (movie/TV seasons, duplicate and season-overlap conflict checks, approved immediately for the admin user), list/filter/paging, detail, approve/decline, delete, count; TMDB title/poster cached in `serve-seerr-meta.tsv`; persistence in `serve-requests.tsv`; `/api/v1/issue` and service placeholders for Streamyfin's request/issue UI.
- [x] Torlink Stats screen: new **Seerr requests** card showing Seerr request status (Pending/Approved/Declined/Completed), media type, seasons, requester, with a **Find torrents** button that searches the request title/year in the Torrents workspace. Settings Streamyfin card updated to explain built-in Streamystats + Seerr integrations.
- [x] Server API version bumped to 5 (auto-restarts old background server after update).
- [x] Verified isolated server against live TMDB: plugin config URL/key, password + API-key auth, discover movies/TV/trending, search, movie/TV/season/person/credits details, media list, ProviderIds, request create/duplicate conflict/list/decline, mediaInfo requests, issue/service/quota responses.
- Verification baseline: `blood check`, `blood test` (32/32), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.14**.

---

# v0.12.15 - Marlin search integration for Streamyfin + ranked local search

- [x] Native server now implements the Marlin Search API used by Streamyfin's Marlin search engine: `GET /up` (`200 OK`) and `GET /search?q=...&includeItemTypes=...` returning `{"ids":[...]}` for the Jellyfin `/Items?ids=` follow-up.
- [x] Search runs over Torlink's live in-memory library metadata (reloaded by the background server) with relevance ranking across title, filename/original name, series name, overview, genres, cast & crew names/characters and year. Exact/prefix title matches rank first; multi-word queries must match across fields.
- [x] Marlin query compatibility: repeated `includeItemTypes` parameters (as Streamyfin sends) and comma-separated types, `400 {"error":"q must be a nonblank string"}` and `400 {"error":"includeItemTypes must contain Jellyfin item type names"}`, empty IDs for unsupported types (Audio/MusicArtist/MusicAlbum), default search across all supported types, and top-20 relevance results.
- [x] Beyond stock Marlin, `Person` (cast & crew) and `BoxSet` collections are searched and returned when requested; `/Items?ids=` resolves those IDs to Person/BoxSet DTOs so Streamyfin's People and Collections search tabs work with the Marlin engine selected.
- [x] Streamyfin plugin auto-configuration extended in `/Streamyfin/v1/config/resolved` and `/Streamyfin/config`: proposes `marlinServerUrl` and `streamyStatsServerUrl` (both the Torlink server URL, unlocked so manual overrides are respected) and `searchEngine: "Marlin"` (unlocked proposal), while Seerr URL/API key remain locked.
- [x] Jellyfin `/Items?searchTerm=` fallback now also matches TMDB titles, overviews, genres and cast/crew character names.
- [x] Torlink Local Library filter, Stream search local results and command palette now use Marlin-style relevance ranking over title, filename, series, cast & crew, genre, overview and year (exact/prefix titles rank first; stable tie order). Local Library placeholder/hint text and the Settings Streamyfin card updated to explain the built-in Streamystats + Seerr + Marlin integrations.
- [x] Server API version bumped to 6 (auto-restarts old background server after update).
- [x] Verified isolated server with live library metadata: `/up` GET/HEAD, blank/invalid query 400s, unsupported type empty result, title/series/genre/cast/overview/year/multi-type searches, Person and BoxSet searches resolved through Jellyfin `/Items?ids=`, exact Streamyfin plugin config fields, and `/Items?searchTerm=` cast search.
- Verification baseline: `blood check`, `blood test`, `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.15**.

---

# v0.12.16 - Marlin-inspired search upgrades

- [x] Diacritic/Unicode folding (UTF-8 Latin-1 + Latin Extended-A + combining mark stripping) and word-boundary typo tolerance (1 edit for 4-7 chars, 2 edits for 8+ chars) in both the native Marlin `/search` and Torlink's Local Library / Stream search / palette / AI library filter. Latin accents (`Skarsgård`, `Amélie`, `Æon`) now match plain ASCII queries; typos like `northamn`, `sorceres`, `skarsgrd` still find the right title.
- [x] Synonyms and search aliases: built-in aliases (scifi/sci-fi, lotr, got, sw, st, romcom, spiderman, postapocalyptic, dystopia, potter, mcu, dcu) plus user rules in `search-aliases.tsv` (`trigger<TAB>expansion1|expansion2`, user overrides built-ins). Blood loader and C server both parse and expand phrase aliases and hot-reload the file within ~1.5 s; Settings > Search has an Open aliases file button that creates a commented template.
- [x] Search filters for genre/year/studio: inline `genre:`, `studio:` (quoted or underscore spaces) and `year:` (`2022`, `2010-2025`, `>=2020`, `<=2000`) in Torlink search and Marlin `q`; URL query params `genre`, `studio`, `year`, `yearFrom`, `yearTo` in Marlin `/search`. Commas within a filter are ANDed. Filters combine with text and alias expansion.
- [x] Metadata extended with studios (TMDB production companies + TV networks) and tagline: `serve_meta.blood` extracts them from TMDB, writes columns 12-13 plus format version column 14, refreshes old extraction rows on the next prefetch pass, and the C server loads/applies them, inherits series fields to episodes, and exposes Jellyfin `Studios` and `Taglines` arrays. LocalItem carries both fields and search indexes them.
- [x] Configurable `X-Marlin-Search-Token`: token stored in `serve-marlin-search-token.txt` (Blood Search settings field with Save/Generate/Clear; Generate copies a 32-hex token); native server hot-reloads it. When set, `/search` returns `403 {"error":"Forbidden: Invalid search token"}` without the matching header while `/up` stays open; Streamyfin setup instructions explain adding the custom header.
- [x] Marlin admin index endpoints: `POST /create-index` (rescans library, reloads metadata/collections/aliases/token, returns 200), `POST /clear-index` and `DELETE /delete-index` (200 truthful no-ops - Torlink's index is live). All require `Authorization` or `X-Marlin-Search-Token` equal to the configured token; `403 {"error":"Forbidden: Invalid token"}` when unset/wrong and 405 on wrong methods.
- [x] Saved searches: `search-saved.tsv` persistence; Save buttons in Local Library and Search; saved-search chips in both screens; Settings > Search card lists saved searches with Search library / Remove actions.
- [x] Search analytics / trending local searches: native server logs Marlin/Streamyfin queries (deduplicated within 2 s) and Torlink Stream-workspace searches to `serve-search-history.tsv` (bounded in Blood); `search.blood` aggregates 30-day totals, unique queries, zero-result totals, top searches and zero-result queries. New **Stats > Search insights** card shows the data with Search again / Find torrents shortcuts plus Refresh/Clear.
- [x] New Settings **Search, aliases & Marlin API** card (aliases file, saved searches, Marlin token, search history stats/controls); Settings Streamyfin card updated to describe the expanded Marlin features; server API version bumped to 7.
- [x] Blood tests added for search folding/typos/aliases/filters/analytics and local search filters/aliases/taglines; server verified in isolated profile: API 7, accent/typo/alias/filter/inline+URL queries, metadata `Studios`/`Taglines` DTOs, token 403/200 + hot reload, admin endpoints auth/methods, history logging + dedupe, and Person/BoxSet filtering behavior.
- Verification baseline: `blood check`, `blood test` (37/37), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.16**.

---

# v0.12.17 - Organized Settings with sidebar navigation

- [x] Rebuilt the Settings screen into a two-pane layout: a grouped left settings rail (232 px) and a focused scrollable content panel, keeping the existing header search and Local Library shortcut.
- [x] Settings categories with icons, section titles/subtitles and live status badges: General (Updates, App & system), Integrations (Streamyfin server, Search & Marlin, Streaming & TMDB), Library & AI (Local Library, AI Assistant), Torrents (Downloads & engine, Search sources) and About.
- [x] Selecting a category shows only its panel(s) (Downloads & engine groups Download folder, Extra trackers and Download engine cards); scroll position resets per category via section-specific scroll keys.
- [x] Header search still searches across all settings sections at once, shows matched-section count/results in the content header and rail pill, marks matching categories with "match" badges, and returns to the selected category when cleared.
- [x] Added `settings_section` state, `Msg.PickSettingsSection(u64)` and section constants; `Open AI settings` now jumps directly to the AI Assistant category instead of setting a text filter. Rail badges show update available, portable/app, Streamyfin Live/Starting/Off, Marlin token, Streaming setup, local item count, AI On/Off, engine status and source count.
- [x] Extracted inline Download folder, Extra trackers, Search sources, Download engine and About cards into reusable draw functions; renamed Search settings card header key to avoid collision with Search sources under mixed search results.
- [x] Updated README Settings section and source map; version bumped to 0.12.17 (server API remains 7).
- Verification baseline: `blood check`, `blood test` (37/37), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.17**.

---

# v0.12.18 - Smooth scrolling + vertical scrollbars

- [x] Global root wheel interception (`View.on_input_masked(.Wheel)`) sends `Msg.ScrollWheel` instead of pkg/ui's instant linear `scroll_by`; `scroll.blood` applies deltas to the scroll container under the pointer with a fast critically-damped `motion.Spring` (0.22s, no bounce) and 1.65x discrete wheel / 1.05x precision-trackpad scaling.
- [x] Added a vertical scrollbar overlay for every overflowing scroll container (Search results, Downloads, Seeding, Stream pages, Stats, Settings rail and content, AI/palette overlays): 6 px lavender thumb + subtle track at the container's right edge, active/hover brightening, minimum thumb length, hides automatically when content fits.
- [x] Scrollbar thumbs are interactive: click the track to jump, drag the thumb for 1:1 pointer-locked scrolling; raw pointer capture is attached to the track hitbox and wired through `Msg.ScrollBarDown/Move/Up`.
- [x] Scrollbar geometry is derived each frame from committed scene scroll ranges/rects (`scroll_collect_bars`), skipping bars occluded by modal overlays or covered by another topmost scroll; a conditional 10 ms `scrollclock` shell timer redraws the bars only while a scroll spring is settling, so idle CPU stays idle.
- [x] Added unit tests for wheel delta scaling, scrollbar geometry/clamping, and drag-to-offset mapping; verified visually on an isolated profile with Settings rail/content scrolling, palette overlay occlusion and content scrollbar dragging.
- [x] Updated README and source map; version bumped to 0.12.18 (server API remains 7).
- Verification baseline: `blood check`, `blood test` (39/39), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.18**.

---

# v0.12.19 - Fix scrollbar flicker while hovering

- [x] Fixed the scrollbar disappearing/flickering for a frame or two when the cursor hovered over it on pages that rebuild on hover (for example Stream Discover cards using `View.hover_within`).
- [x] Root cause: pointer-hover input probes leave a partial scratch draft in `scene.draft`; a following hover-triggered full rebuild swaps that partial draft into `scene.slab.v` during Draw, so `Scene.rect_of` (which resolves ids through `slab.v.decl`) returned `.None` for scroll containers and `scroll_collect_bars` dropped every bar for that frame.
- [x] Fix: scrollbar geometry now reads the presented rectangle directly from the last committed `ui.engine.Shown` pose (`scroll_shown_rect`, scanning `shown.id`/`presented`) instead of `Scene.rect_of`, and app-side scroll mutations/bar collection are skipped during scratch input-probe draws (`draft.is_probe`).
- [x] Verified with synthetic pointer hover events on an isolated Settings profile with forced hover-dependent rebuilds: previously reproduced repeated 0-bar frames, after fix bars stayed present and hover highlight worked; wheel scrolling, drag/click thumb scrubbing, and overlay occlusion retested.
- Verification baseline: `blood check`, `blood test` (39/39), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.19**.

---

# v0.12.20 - Scrollbars in a dedicated gutter outside content

- [x] Scrollbars no longer cover page content: introduced a shared 12 px `SCROLLBAR_GUTTER` and added matching right padding to scroll containers that previously had no right inset (torrent results list, seeding cards, Settings rail, AI chat/answer/model-list scrolls and Quick palette results).
- [x] Scroll containers that already reserved 20 px horizontal padding (Stream views, Stats, Settings content panel, Downloads) already keep the 6 px track outside their content bounds; the 12 px pointer/drag hitbox stays within the reserved gutter/padding and never blocks rows or buttons.
- [x] Visual check on an isolated Settings profile: rail row highlight and status badges now stop before the scrollbar gutter, and palette rows end before the scrollbar; the track/thumb remains draggable/hoverable in the empty gutter.
- Verification baseline: `blood check`, `blood test` (39/39), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.20**.

---

# v0.12.21 - AI pick cards load from persistent caches

- [x] Added a persistent resolved-match cache for AI pick / mood-collection cards (`cache/meta` family `ai-media`, keyed by language + suggestion key, 12 h TTL). `AiResolved` is JSON-serializable and stores found flag + full `StreamMedia` (TMDB id, title, poster path, rating, genres, overview, dates).
- [x] `resolve_ai_media` is now cache-first: fresh cached matches skip TMDB search entirely; stale cached matches are kept as offline fallback when refresh fails or finds no match; successful resolutions hydrate the cache. The stream worker `ResolveAi` and `--prefetch` share this function.
- [x] Runtime startup hydrates `ai_media` from the cache right after loading `ai-suggestions.tsv` / `ai-collections.tsv`; when all current suggestions have fresh cached matches the resolution signature is set so no TMDB requests run. Cache hydration also runs after daily AI picks generation, TMDB key save, metadata language changes and Stream Refresh (which clears it for a fresh resolve).
- [x] Background `--prefetch` now runs due daily AI pick generation before warming other caches, resolves AI suggestions into the metadata cache, adds their poster paths to the prefetch set, and pre-decodes AI pick posters into `cache/images` alongside Discover/Library art.
- [x] Added test for `AiResolved` JSON roundtrip and AI suggestion dedupe. Verified on an isolated profile with dummy TMDB key + handcrafted cached match and cached poster image: Local Library displayed the Fight Club AI pick card with cached poster art, rating 8.4, year 1999 and Drama/Thriller genres even while TMDB rejected the key.
- Verification baseline: `blood check`, `blood test` (40/40), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.21**.

---

# v0.12.22 - Not interested for movies

- [x] Added persisted `NotInterestedMovie` entries to `StreamData` (`not_interested_movies` in `stream.json`, old files default to empty). Matching prefers TMDB id when both sides are resolved and falls back to normalized title + compatible year for unresolved AI picks/local movies; TV entries are never matched.
- [x] Added pure helpers for add/dedupe, restore-by-index, clear, filtering stream media/AI suggestions, matching AI suggestions against both resolved media and raw title/year, and filtering Local Library movie recommendations. Unit test covers id vs title fallback, remake/year mismatches, TV passthrough, local filtering, restore/clear, old JSON default and roundtrip.
- [x] Added **Not interested / Interested again** to the movie card right-click menu, details page toggle, and a dedicated unresolved AI pick right-click menu (**Not interested** + **Find torrent**). Marking closes menus and shows a notice; details stays open with the restore toggle.
- [x] Passive discovery now filters movies at render/tick time without deleting caches: Discover hero/list counts, auto-advance and prev/next/go, Discover rows, Browse, details collection/recommendations/similar, AI picks/mood collections, Local Library "Because you watched" rows and Tonight/Stats Tonight picks, and poster scheduling/prefetch. Explicit TMDB search keeps blocked movies visible with a **Not interested** poster badge and restore action; owned Local Library grid, downloads, history, Watch Later and Playlist stay intact.
- [x] Added My Library **Not interested** section (title/year, per-title **Interested again**, **Restore all**) and Settings > Streaming count + **Restore all** row. AI daily prompt context now includes the Not interested movie list and instructs the model to avoid those titles.
- [x] Verified on an isolated profile: right-click resolved AI pick menu -> mark -> pick disappears; unresolved AI pick menu -> mark -> pick disappears; entries persisted in `stream.json` as `{id,title,year,media_type,added_at}`; restart filtered cached Fight Club again; My Library listed both entries and restored The Northman while retaining Fight Club.
- Verification baseline: `blood check`, `blood test` (41/41), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.22**.

---

# v0.12.23 - Jellyfin Android TV server compatibility

- [x] Upgraded the built-in Jellyfin-compatible server for current `jellyfin-androidtv` / `jellyfin-sdk-kotlin` 1.8.x strict JSON: reported server version 10.11.11, added missing required DTO fields in `UserDto`/`UserPolicy`/`SessionInfoDto`/`UserItemDataDto`/`MediaSourceInfo`/`MediaStream`/`DisplayPreferencesDto`/`PlayState`, true JSON booleans everywhere, `Studios` as `NameGuidPair` objects, valid `GeneralCommandType` values, and valid `DateCreated` timestamps for virtual series/seasons.
- [x] Added Android TV endpoints and behavior: `/DisplayPreferences/{id}` GET/POST with persistence in `serve-display-prefs.tsv`, library `DisplayPreferencesId` (fixes Android TV library launcher), `/UserPlayedItems/{id}`, `/UserFavoriteItems/{id}`, `/UserItems/{id}/UserData|Rating`, `/Genres` + genre detail, `/Items/Root`, `/Movies/{id}/Similar`, `/Shows/{id}/Similar`, `/Items/{id}/Similar`, `/Items/{id}/LocalTrailers`, `/Videos/{id}/AdditionalParts`, `/Items/{id}/Intros`, `/Shows/Upcoming`, `/ClientLog/Document`, `/Videos/ActiveEncodings`, `/Artists`, `/Playlists/{id}/Items`, `/MediaSegments/{id}`, and empty Live TV placeholders.
- [x] Added repeated query-parameter parsing for SDK collections (`includeItemTypes`, `excludeItemTypes`, `filters`, `genres`, `mediaTypes`, `years`, `ids`, `sortBy`, `sortOrder`), `isPlayed`/`isFavorite`/genre/year/name filters, resume `mediaTypes` filtering, `ShowSeasons`/`Episodes` `season`/`startItemId`/`adjacentTo`, and series Next Up falls back to the first episode so Series Play works before any episode is watched.
- [x] Hardened Android TV playback/socket flow: `POST /Items/{id}/PlaybackInfo` works for direct play, `/Videos/{id}/stream` and external subtitle routes accept player fetches with Range/HEAD, websocket `/socket` accepts SDK `Authorization: MediaBrowser ... Token=...`, sends initial `ForceKeepAlive` message so SDK `connect()` resolves, survives idle receive timeouts, and handles KeepAlive/Ping/Pong; playback start/progress/stopped reporting auto-marks played at 90% when runtime metadata is available.
- [x] Quick Connect remains intentionally disabled (`/QuickConnect/Enabled` false and `/QuickConnect/Initiate` 404) so Jellyfin Android TV automatically switches to username/password login using Torlink Settings credentials.
- [x] Bumped server API version to 8 (`TSERVER_API_VERSION` / `SERVE_API_VERSION`) so pre-update background servers restart automatically; updated README and version 0.12.23.
- Verification: validated every response used by Android TV against generated `jellyfin-sdk-kotlin` model required fields/booleans/enums via a recursive DTO checker; tested login, `/Users/Me`, `/UserViews` (DisplayPreferencesId), `/Users/{uid}/Items/Latest`, `/UserItems/Resume` (Video vs Audio), `/Shows/NextUp` + series fallback, `/Shows/{id}/Seasons|Episodes`, `/Genres`, `/Items/{id}/Similar`, `/Items/{id}/PlaybackInfo` POST, stream Range (206), subtitle stream, item images, played/favorite sync, DisplayPreferences persistence across server restart, `/Sessions` with active now-playing item, WebSocket `ForceKeepAlive` + 3.7 s idle keepalive/ping, and Quick Connect fallback. Old profile without display-prefs file migrated cleanly.
- Verification baseline: `blood check`, `blood test` (41/41), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.23**.

---

# v0.12.24 - Jellyfin Android TV settings

- [x] Added a dedicated **Settings > Jellyfin Android TV** section under Integrations (new `SETTINGS_SEC_ANDROIDTV`, sidebar entry with live/off badge and Android TV client count, searchable via Android TV / Jellyfin TV / TV / Quick Connect keywords).
- [x] Added Android TV connection management: server enable/stop, starts-at-sign-in toggle, fresh status + Tailscale refresh, Tailscale-only/Allow LAN toggle, TV server URL + MagicDNS, numbered Android TV setup steps, and editable username/password/port fields with Save and Generate password (shared with the Jellyfin/Streamyfin server settings).
- [x] Added **Copy setup + login**: copies the Android TV server URL, MagicDNS alternative, username, password and step-by-step TV login instructions to the clipboard in one action.
- [x] Added an **Android TV devices** list filtered from server status (`serve_client_is_android_tv` detects Jellyfin for Android TV client/device names): shows active/TV count, device/client names, user, IP, live socket, active/playing/paused/last-seen state, per-device **Revoke**, and **Sign out TV devices** (batch control-file revoke via `serve_revoke_android_tv`). Streamyfin/other clients remain in Streamyfin & integrations.
- [x] Generalized shared server status/notices from Streamyfin-only wording to Jellyfin-server wording where Android TV also uses them; added unit test for Android TV client detection/count/active counts.
- Verification baseline: `blood check`, `blood test` (42/42), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.24**.

---

# v0.12.25 - Private app-library-only server exposure

- [x] **Privacy sandbox for remote exposure:** Jellyfin/Streamyfin/Android TV server now scans only Torlink's app-owned organized library `%LOCALAPPDATA%\torlink\library`. The download folder (`downloadDir`), custom `media_dir`/`library_dir` overrides in `serve.json`, Windows media folders and all other PC paths are ignored and never walked; symlinks/reparse points are skipped; stream and subtitle reads are re-verified to resolve inside the app library.
- [x] **No auto-discovery of PC media:** organizer no longer recursively scans the download folder. aria2 `tellStatus` now reports the exact completed file list (`files`), which is persisted in `%LOCALAPPDATA%\torlink\data\managed-media.txt`; `torlink_organize_library` only hardlinks those manifest-listed video paths (under the configured Torlink download dir) plus their sidecars. Unrelated videos in the download folder or elsewhere on the PC are never organized, indexed, shown in Local Library or served.
- [x] **Local Library & metadata alignment:** native scan export (`torlink_local_library_scan`) and server scan only walk the app library; Local Library UI, metadata enrichment, Streamyfin, Jellyfin Android TV and Marlin index only Torlink-organized downloads. Existing organized library files remain available; new downloads organize automatically after the aria2 completion file list is recorded.
- [x] **Path privacy:** removed filesystem `Path` fields from item DTOs and `MediaSourceInfo`, cleared `System/Info` local path fields (`DataPath`, `LogPath`, `ConfigurationPath`, `ItemsByNamePath`, `CachePath`, `MetadataPath`), removed `mediaDir` from CLI/status output, and forced `serve.json` to drop legacy `media_dir`/custom `library_dir` values on load. Server API version bumped to 9 (`TSERVER_API_VERSION` / `SERVE_API_VERSION`) so pre-update background servers restart into the privacy sandbox automatically.
- [x] Updated Settings cards (Streamyfin server, Jellyfin Android TV, Local Library), README, `docs/AI.md` and MCP tool description with clear privacy messaging: app library only, Torlink-downloaded files only, no PC media scanning.
- [x] Added unit tests for managed-media manifest cleaning/dedupe and aria2 `files` path parsing; verified on an isolated profile with a manifest-listed managed movie plus unrelated videos in the download folder and a separate personal folder: organizer linked only the managed movie; server (with malicious `media_dir`/`library_dir` in `serve.json`) exposed only the managed movie, ignored personal/outside videos in search/latest/items, returned no `Path` or system paths in any response, and streamed only the managed file. Privacy test profile cleaned up.
- Verification baseline: `blood check`, `blood test` (43/43), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.25**.

---

# v0.12.26 - Android TV hyphenated UUID compatibility

- [x] Root cause of Android TV home/library/details/image/click failures: Jellyfin SDK on JVM/Android TV (`java.util.UUID`) serializes UUID path/query/body IDs with hyphens, while Torlink stored/compared 32-hex IDs. Images returned 404 for hyphenated `/Items/{uuid}/Images/{type}`, details returned 404 for hyphenated `/Items/{uuid}` (so clicks bounced straight back), `parentId`/`seriesId`/`seasonId`/`startItemId` queries missed library/series IDs, and `Sessions/Playing` body `ItemId` was not matched for progress/played tracking.
- [x] Added `normalize_uuids_in_place` in `native/torlink_serve.c` and applied it to decoded request paths, query values (`req_query` / `req_query_join`), and playback report body `ItemId`. Hyphenated UUIDs are converted to Torlink's 32-hex lowercase form while preserving non-UUID strings such as display-preference IDs and 32-hex IDs.
- [x] Now Android TV works end-to-end: home Latest rows, My Media library tiles (posters + navigation), branch browsing (`parentId`), details screen on click, seasons/episodes, Next Up by `seriesId`, item/playback images, `PlaybackInfo`, hyphenated `/Videos/{id}/stream` URLs, played/favorite updates, DisplayPreferences and `Sessions/Playing*` item matching.
- [x] Server API version bumped to 10 (`TSERVER_API_VERSION` / `SERVE_API_VERSION`) so pre-update background servers restart with UUID compatibility automatically; updated README/version 0.12.26.
- Verification: isolated profile with a managed movie + series + unrelated personal video: organizer linked only managed files; simulated Android TV SDK requests using hyphenated UUIDs for `/Users/{id}/Views`, `/UserViews`, `/Items/Latest?parentId=`, `/Items?parentId=`, `/Items/{id}` detail, `/Items/{id}/Images/Primary`, `/Items/{id}/PlaybackInfo`, `/Videos/{id}/stream`, `/Sessions/Playing` with hyphenated body `ItemId` -> Resume progress, `/UserPlayedItems`/`UserFavoriteItems`, `/Shows/{id}/Seasons|Episodes`, `/Shows/NextUp?seriesId=`, episode PlaybackInfo and `/DisplayPreferences/{id}` all succeeded; privacy checks still blocked personal/outside media and omitted filesystem paths.
- Verification baseline: `blood check`, `blood test` (43/43), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.26**.

---

# v0.12.27 - Automatic and manual subtitle loading (native player + Jellyfin/Android TV/Streamyfin)

- [x] Fixed organizer sidecar linking: a simple matching subtitle such as `<video>.srt` was skipped because extension detection started after the first dot. Matching sidecars (`.srt`, `.vtt`, `.ass`, `.ssa`, simple or language-suffixed) added next to a Torlink-managed download are now hardlinked (or copied) into the app library, and every play action runs organize + library rescan first so newly added subtitles are available immediately.
- [x] Fixed server sidecar language detection: a bare `<video>.srt` was misread as language `srt` instead of `und`; language suffixes such as `.en.srt` now normalize to Jellyfin 3-letter codes (`eng`, `rus`, etc.) for Streamyfin preferred-language matching and TV clients, and forced/SDH/HI flags are reflected in subtitle `MediaStream` metadata.
- [x] Made external subtitles auto-load on Jellyfin Android TV and Streamyfin: the first non-forced English sidecar (or first sidecar when no English track exists) is marked `IsDefault=true` and returned as `DefaultSubtitleStreamIndex` in `PlaybackInfo`/`MediaSources`; subtitle responses now use Jellyfin-standard MIME types (`application/x-subrip`, `text/vtt`, `text/x-ssa`).
- [x] Native mpv player auto-loads sidecars: `local_play_native` passes discovered app-library sidecar paths as `--sub-file` (ordered by audio/preferred language, then English, then rest) alongside `--sub-auto=fuzzy`; mpv handles deduping and selects the subtitle immediately. Added `Mpv.add_sub`/`torlink_mpv_add_sub` IPC (`sub-add` with select, JSON-escaped paths, queued until the IPC pipe is ready).
- [x] Manual subtitle loading: added a **Subtitles** button in the local player header opening the Windows file picker filtered to `.srt/.vtt/.ass/.ssa`, plus drag & drop anywhere on the player window (mpv host and WebView2 host accept WM_DROPFILES; mpv/WebView external drops disabled so Torlink receives them). Chosen/dropped subtitles are imported next to the library video (preserving source language suffix so TV clients label them correctly), rescanned, and selected in the active player; WebView2 fallback injects SRT/VTT tracks via `torlink_wv_add_sub`.
- [x] UI shows active/auto-loaded subtitle state in the player status row and updated hints; both native mpv and WebView2 local players share imported subtitles with the Jellyfin-compatible server for Android TV/Streamyfin.
- [x] Bumped server API version to 11 (`TSERVER_API_VERSION` / `SERVE_API_VERSION`) so pre-update background servers restart automatically; version 0.12.27; updated README and `docs/AI.md`.
- Verification: organizer linked simple `<video>.srt` and `.en.srt`/`.ru.srt` from managed downloads into the app library with correct `und`/`eng`/`rus` TSV rows; mpv CLI verified simple sidecar auto-load (`--sub-auto=fuzzy`) and explicit `--sub-file` with spaces in library paths; isolated server profile verified hyphenated-UUID `PlaybackInfo` returns `DefaultSubtitleStreamIndex` matching the `IsDefault` external stream, `Language` `und`/`eng`/`rus`, subtitle endpoint HTTP 200 with `application/x-subrip; charset=utf-8` and raw SRT body, and a newly added `.en.srt` picked up by the 8s rescan becoming the new default; added unit test for subtitle target/ordering helpers.
- Verification baseline: `blood check`, `blood test` (44/44), `blood lint` (0 findings), `scripts/build.ps1`.
- Release version: **0.12.27**.

---

# v0.12.28 - Multi-machine peer mesh (pairing, sync, remote downloads, streaming, download to device)

- [x] Added authenticated pairwise peer API (
ative/torlink_peer.inc, server API version bumped to **12**): /peer/v1/pair/init|confirm one-time 5-minute pairing codes, /peer/v1/me, /peer/v1/events, /peer/v1/library (remote-safe catalog with metadata/subtitles, no filesystem paths), /peer/v1/media/{id}/stream|subtitles|image (Range/HEAD streaming), /peer/v1/downloads (inbox + local job status + pause/resume/cancel actions), and /peer/v1/sync (incremental LWW record pull/push with cursor, secret records excluded from GET). Pair secrets are random per pair and stored DPAPI-protected in peers.tsv; failed peer auth is rate-limited (30 failures/10s -> 429).
- [x] Added peer.blood local peer store/status (peers.tsv, peer-status.tsv, peer-pairs), pairing client (--peer-pair), always-on peer daemon loop in --serve (serve_mode runs the C server task + 2-second sync tick even when the Streamyfin server toggle is off), remote library/poster cache with canonical-key merge/dedupe, and machine filtering helpers.
- [x] Sync engine: per-record LWW (updated_at, origin_device) conflict resolution with local baseline tracking (peer-local-baseline.tsv) so remote changes are applied without overwriting fresh local edits or reverting via sync loops. Synced domains: watch progress/played/favorites (serve-state.tsv via control file + direct state upsert), watch history append-only union, watchlist/playlist additive union with per-item tombstones and re-add clearing, watched/recent searches, not-interested list with tombstones, saved searches/aliases/search history, AI chats/suggestions/collections, Streamyfin/Jellyfin display prefs/watchlists/collections, remote library cache, app settings (trackers, RSS indexers, close-to-tray, sequential download, AI provider/model/hermes/daily). Machine-local paths/ports/autostart/player/Tailscale state are not synced.
- [x] Encrypted secrets: TMDB and OpenSubtitles keys are loaded from local DPAPI, encrypted with the pairwise peer key using AES-256-CBC (random IV, SHA-256 key derivation; BCrypt native FFI), pushed as secret:<device>:<name> records, decrypted only in the receiving daemon and written back through local DPAPI save (stream.json protected fields). Verified no plaintext secret in either profile's stream.json or peer-sync-records.tsv.
- [x] Settings > Machines section/card: this machine identity, Show pairing code + live QR (URL+code), manual URL/code pairing, Tailscale candidate device list with Use URL, paired machine cards with online/offline, last-seen/sync-ago status, remote item counts, Set destination/Remove (revoke cleans cached library/jobs/transfers and destination), status messages, Sync now/Refresh. Streamyfin server status also reports paired/online peer counts.
- [x] Remote downloads: Save-to selector added to search/detail and Downloads surfaces; queue stores owning machine id/name; daemon posts jobs to the peer's /peer/v1/downloads inbox; remote daemon uses its configured default Torlink download folder (config.downloadDir or default), starts/uses the isolated aria2 engine, registers completed aria2 files, organizes and rescans its app library. Remote job cards in unified Downloads show machine label + status/progress/speed/peers/ETA and Pause/Resume/Retry/Remove, with no remote filesystem paths; pending dispatches/control commands are retained and retried while a peer is offline.
- [x] Unified Local Library: remote-only items appear with SOURCE filter chips (All machines / This PC / paired machine), remote machine badges/meta, context menu **Stream from <machine>** and **Download to this device**; duplicates merge by canonical key preferring local. Remote playback uses native mpv streaming the authenticated HTTP Range URL with remote sidecars passed as --sub-file and player source label. Progress/played/favorite writes flow into shared sync state.
- [x] Explicit **Download to this device**: authenticated WinHTTP transfer into the local organized app library (Movies/Movie (Year)/..., TV Shows/.../Season NN/...), transferring matching subtitle sidecars with correct language suffix, rescanning the library, recording transfer progress/source machine/failure + Retry in Downloads. No automatic media file sync exists anywhere; remote media is never deleted.
- [x] Added unit tests for canonical keys/library merge/filter, LWW merge/tie-break/secret-skip, and watchlist additive union + tombstones/re-add; added scripts/test_peer_interop.ps1 isolated-profile E2E covering pairing/auth/library/stream/subtitles/encrypted secrets, remote download using isolated aria2 port + remote default folder + organize, download-to-device with sidecar + rescan, bidirectional settings/state sync, concurrent watchlist additions + deletion convergence, and a three-machine pairwise mesh (each machine pairs with the others, converges library/settings/secrets without overwriting local downloadDir).
- Verification baseline: blood check, blood test (47/47), blood lint (0 findings), scripts/build.ps1, scripts/test_peer_interop.ps1 PASS.
- Release version: **0.12.28**.

---

# v0.12.29 - Replay-resistant peer auth, search tombstones, resumable/cancellable transfers

- [x] Replaced long-lived static peer secrets in request headers/query with HMAC-SHA256 signed peer requests: `X-Torlink-Peer-Id`, `X-Torlink-Timestamp`, `X-Torlink-Nonce`, `X-Torlink-Signature` over `METHOD\nPATH\nQUERY\nTIMESTAMP\nNONCE\nBODY`; server enforces +-5 minute timestamp window, single-use nonce replay cache (10-minute retention, 1024 entries), constant-time hex compare, and rejects legacy `X-Torlink-Peer-Secret` / `peer_secret` query / `Authorization: Peer` credentials. Added native `torlink_secret_hmac_hex` (BCrypt HMAC-SHA256) with RFC 4231 unit test.
- [x] Peer media stream/subtitle/image URLs now carry short-lived path-bound signed tokens (`peer_id`, `exp`, `nonce`, `sig`; HMAC over `media\npeer_id\npath\nexp\nnonce`; 1-hour client TTL, server max 2 hours) instead of embedding the pair secret in URLs. Poster fetches, remote mpv playback/subtitles and download-to-device all use signed tokens; expired/tampered tokens are rejected with 401.
- [x] Saved searches, aliases and search history now follow the locked additive-merge + tombstone policy instead of whole-file LWW: each is stored as a sorted string collection record with per-item `tomb:<collection>:<hash>` tombstone records; concurrent additions union, removals propagate via tombstones, re-adds clear tombstones, alias files preserve comment headers/templates, and search history lines merge/dedupe chronologically. Added unit test for saved-search union/deletion/re-add.
- [x] Download-to-device now downloads into `<dest>.part` with HTTP Range resume (`Range: bytes=<existing>-`, 206 append, 200 restart, 416 already-complete handling), throttled live progress file (`done` + tab + `total`), and a cancellation marker checked before/between 64 KB chunks (also supports queue-time cancel). Cancel transitions the transfer to Cancelled (status 4) and keeps the partial file; Retry resets to Queued and resumes from the existing byte offset; only a size-verified complete file is atomically promoted (`MoveFileExW`/copy fallback) into the library and rescanned. UI transfer cards show live progress, Cancel for active jobs, and Retry for failed/cancelled jobs.
- [x] Bumped server API version to 13 (`TSERVER_API_VERSION` / `SERVE_API_VERSION`) so pre-update background servers restart with signed peer auth; version 0.12.29; updated README, docs/AI, MULTI_MACHINE_PLAN and source map.
- [x] Interop test (`scripts/test_peer_interop.ps1`) updated to sign PowerShell peer requests and media URLs, assert legacy static secret/query rejection and nonce replay rejection, verify saved-search/alias/search-history add/delete convergence, pre-seed `.part` resume, and actively cancel a 4 MB transfer mid-flight, assert partial file retention, retry and assert resumed progress starts at the partial offset with matching final hash.
- Verification baseline: `blood check`, `blood test` (48/48), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_peer_interop.ps1` PASS.
- Release version: **0.12.29**.
---

# v0.12.30 - Copy pairing code button

- [x] Added a **Copy code** button next to the active pairing code in **Settings > Machines**; copies only the one-time code to the clipboard, shows a confirmation notice, and handles missing-code/clipboard failures.
- Verification: `blood check`, `blood test` (48/48), `blood lint` (0 findings), `scripts/build.ps1`; confirmed built `torlink.exe` contains the Copy code string/PeerCopyCode handler.
- Release version: **0.12.30**.

---

# v0.12.31 - Fix crash opening Find torrents for The Witcher (UTF-8 release names)

- [x] Root cause: the TPB result `The.Witcher.2019.s04.1080p.WEB-DL.H.264.Dual.YG⭐` contains U+2B50 (3 UTF-8 bytes). Thumbnail title parsing (`thumb_strip_brackets`, `thumb_normalize_title` in `thumb.blood`) built strings by slicing one byte at a time (`raw[i..i + 1u64]`), trapping with `utf8_boundary` in the thumbnail worker ~2 seconds after **Find torrents** returned results and scheduled thumbnails, taking down the app.
- [x] Fixed thumbnail title/bracket normalization to copy whole UTF-8 scalar values (`std.text.decode_char`) instead of single bytes, preserving emoji and non-Latin titles; added regression tests for The Witcher's star-marked release name plus accented movie/TV titles (`thumb.blood`).
- [x] Hardened `peer_sanitize_filename` in `peer.blood` with the same scalar-aware copy so remote download paths with non-ASCII titles no longer hit the same UTF-8 boundary trap; added a unicode filename test.
- [x] Verified on isolated profile: v0.12.30 binary crashed 2s after clicking **Find torrents** on The Witcher details page; fixed build stayed alive past 15s with all 16 results, posters/thumbnails and source chips rendered (including the ⭐ release row).
- Verification baseline: `blood check`, `blood test` (50/50), `blood lint` (0 findings), `scripts/build.ps1` PASS.
- Release version: **0.12.31**.

---

# v0.12.32 - Fix paired machine labels after pairing

- [x] Root cause: the peer pair/confirm response put the joining machine's own `device_name` into the `name` field, and `peer_pair_with` stored that as the paired machine's label. When Hanzalah-Swift joined the laptop it saved the laptop under its own hostname, producing a duplicate `HANZALAH-SWIFT` peer label.
- [x] Fixed the peer API to advertise a real machine display name (custom Stream `server_name`, otherwise `COMPUTERNAME`) in pairing responses and `/peer/v1/me|library|sync|events`; pair/confirm now returns the responder's machine name, and the client rejects an echoed local name in favour of the remote device name.
- [x] `/peer/v1/sync` now exposes `machine_name` and the sync loop self-heals existing peer labels when it differs from the stored name.
- [x] Added unit coverage for remote-label selection and interop assertions that all three test machines store the other machines' labels (`Machine A`/`Machine B`/`Machine C`), never their own.
- Verification baseline: `blood check`, `blood test` (51/51), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_peer_interop.ps1` PASS.
- Release version: **0.12.32**.

---

# v0.12.33 - Large sync records, single server listener, config JSON + machine rename

- [x] **Watch-history / large sync record fix:** native peer sync storage now allocates record values dynamically instead of using the 8 KB `PEER_MAX_VAL_LEN` stack/array buffers; sync GET/POST parse and serialize multi-megabyte record objects. Large watch history (419 lines / 71 KB on Hanzalah-Swift) no longer truncates to an empty record or ping-pongs every 2 seconds. The sync snapshot/apply paths also write the merged append-only watch history back to the local file so both peers converge instead of leaving the authoring side stale.
- [x] **Single server listener:** `torlink_serve_run` now uses `SO_EXCLUSIVEADDRUSE` on Windows (replacing `SO_REUSEADDR`) and a per-profile exclusive lock file (`serve.lock`) that works across Windows sessions, so a second `--serve` process exits immediately instead of both processes listening on port 8096 and racing the 2-second peer sync loop.
- [x] **Config JSON:** fixed `config_to_json` to close each custom indexer object with `}`; `load_config` rewrites repaired legacy malformed config back to valid JSON; added config/indexer round-trip and legacy repair tests.
- [x] **Machines UX:** Settings > Machines now shows each machine's resolved display name, lets you save a custom machine name (persisted in `serve.json` as `machine_name`, advertised to peers on sync), and rename paired machines locally via a Rename inline field. Custom peer labels are stored in `peer-custom-names.tsv` and preserved against automatic machine-name refreshes; cached remote library rows and download cards pick up the new label.
- [x] Interop test now writes >15 KB disjoint watch histories on A and B and asserts full convergence plus a >16 KB encoded sync record.
- Verification baseline: `blood check`, `blood test` (54/54), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_peer_interop.ps1` PASS.
- Release version: **0.12.33**.

---

# v0.12.34 - Realtime event-driven sync, pull-first merge, manual sync + status UI

- [x] **GitHub-style two-phase sync:** each cycle snapshots local changes, pulls from **all** paired machines first, merges + persists the union, applies to local files once, then pushes merged records (including changes relayed from other peers) to every reachable machine. Star/mesh peers forward merged changes instead of only sending their own origin records.
- [x] **Near-realtime wakeups:** the peer daemon polls a wake marker every 150 ms (periodic heartbeat remains 2 s). User-data/settings/search/state/transfer/download save paths and native Streamyfin/Jellyfin state, watch-history, watchlists, display prefs and search-history writes touch the event wake marker; incoming peer sync POSTs and pairing also wake the receiver so both ends converge immediately.
- [x] **Manual sync buttons:** Settings > Machines has `Sync now` (immediate pull-all + push-merged) and `Full resync` (resets peer cursors/push cursors and re-reads/pushes every record, including encrypted secrets). Buttons show in-progress state and a completion summary with pulled/pushed counts and duration.
- [x] **Sync status:** persisted `peer-sync-status.tsv` tracks running, tick id, last attempt/success, trigger (`auto`/`event`/`manual`/`full`), pulled/pushed counts, online/total peers, duration and message. Settings > Machines shows a status bar with detail/hint, per-peer `Syncing...`/`Synced` labels, and the sidebar shows a compact `Sync: ...` indicator when paired that opens Settings > Machines.
- [x] Interop adds sync-status field assertions, an event-wake propagation test across three profiles, and a full-resync test that re-pushes merged records.
- Verification baseline: `blood check`, `blood test` (55/55), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_peer_interop.ps1` PASS.
- Release version: **0.12.34**.

---

# v0.12.35 - Download button on movie details page

- [x] **Download button:** movie details actions now include a **Download** button next to **Find torrents**. If the movie is already in the local app library it shows **Downloaded** and opens the Local Library filtered to that title.
- [x] **Best-match torrent queueing:** otherwise Torlink searches the configured torrent sources for `Title Year`, picks the most trustworthy movie release (matching title/year, skipping wrong-year, TV episode, cam/sample/low-size and dead rows, preferring healthy seeded 1080p/4K WEB/BluRay releases) and queues it automatically using the configured download destination and sequential setting. If no release matches confidently, it leaves the results view open for manual selection instead of guessing.
- [x] Details hint and Streaming settings note clarify that embedded providers are iframe players (not direct media files) and direct downloads use Torlink's torrent pipeline.
- [x] Unit coverage for best-match selection and local-library matching; total tests 57/57.
- Verification baseline: `blood check`, `blood test` (57/57), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_peer_interop.ps1` PASS.
- Release version: **0.12.35**.

---

# v0.12.36 - Netflix Top 10 (worldwide + Malaysia, zero API cost)

- [x] **New `netflix.blood` data layer:** fetches the official Netflix Tudum weekly TSV datasets with browser-like headers, strict response size/timeout limits and HTML-response rejection. Global (`all-weeks-global.tsv`, ~946 KB) comes from `top10.netflix.com` first with Tudum and the open-source `dbready/netflix_top10` GitHub mirror as fallbacks; countries (`all-weeks-countries.tsv`, 34 MB) uses the fast `dbready` mirror first (byte-identical to official, updates weekly) with official hosts as fallbacks. No paid API, subscription or scraping.
- [x] **Parsing + validation:** keeps only the latest week, validates headers and `YYYY-MM-DD` weeks/ranks 1..10/titles, requires all four global categories (10 rows each: Films/TV English + Non-English), merges English + Non-English rows into one Top 10 per media type sorted by weekly views (tie-break hours, source rank, title), and filters Malaysia (`country_iso2=MY`) Films/TV rows sorted by rank (10 + 10). Clear error messages for incomplete/blocked/HTML responses.
- [x] **Caching + auto-refresh:** parsed charts and TMDB matches serialize to `%LOCALAPPDATA%\torlink\data\netflix-top10.json`; 12 h fresh TTL, 30 min partial/error TTL, stale cache shown offline with a warning banner, manual **Refresh** forces a network refresh. Background preload/refresh runs in the Stream screen tick while the worker fetches off the UI thread; cached data is loaded instantly at startup.
- [x] **TMDB enrichment + artwork:** when a TMDB key is configured, titles are resolved via TMDB `/search/movie` and `/search/tv` using an exact normalized-title match with popularity/vote tie-breaking, cached separately in `meta_cache` (`netflix-tmdb`, 30-day matches / 6-hour negative matches + reuse of previous chart matches). Posters load through the existing `need_stream_poster` image cache; matched cards open the existing details page (playback/torrents/watchlist), unmatched cards fall back to a TMDB search or prompt for a key. Charts and Malaysia rows work even without a TMDB key.
- [x] **Stream UI:** new **Netflix Top 10** sidebar item, palette entry and `STREAM_VIEW_NETFLIX` view with header week/updated/source info, Refresh + progress indicator, loading/error/partial-warning states, four chart panels (Movies Worldwide, TV Series Worldwide, Movies Malaysia, TV Series Malaysia) and responsive ranked cards with rank/type/weeks/rating badges, season titles and view/hours metrics; click-through to details. Zero-key info strip links to Settings.
- [x] **Tests:** parser tests cover latest-week selection, English/Non-English merging and sorting/tie-break, missing global categories, Malaysia filtering/order/noise rows, malformed HTML/empty input, number formatting and cache staleness/TTL states; total tests 60/60.
- Verification: isolated-profile E2E with the built exe fetched and cached live data (`week=2026-12-27`, 10+10+10+10 rows, sources `top10.netflix.com` + `dbready` GitHub mirror, partial=false) and enriched 35/40 titles with TMDB posters; `blood check`, `blood test` (60/60), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_peer_interop.ps1` PASS.
- Release version: **0.12.36**.

---

# v0.12.37 - Incremental async loading, skeletons and smarter cache hydration

- [x] **Incremental Discover:** `LoadHome` now streams rows independently via `StreamHomeRowLoaded` (trending movies, trending TV, top rated, recommended) with `StreamHomeDone`; cached rows are emitted first and refreshed individually when stale, and failures in one row no longer block the others. Startup synchronously seeds rows from the persistent TMDB cache so the home page paints real posters immediately.
- [x] **Incremental browse/search:** Browse/search results hydrate synchronously from the persistent cache, then page 1 arrives as a partial event (`done: false`) and page 2 merges as the final event (`done: true`); UI shows partial results with a bottom loading skeleton row instead of a full-page spinner. Search query results/cached pages now preserve partial results while page 2 loads.
- [x] **Incremental details pipeline:** `LoadDetails` is split into stages: base details (+ credits/videos/recommendations/similar/IDs) emit first, then movie collection picks emit as `StreamDetailsCollection`, TV season 1 episodes emit as `StreamSeasonLoaded`, and Kinopoisk IDs are resolved lazily only when needed (cached 30 days positive / 7 days negative via `kinopoisk` meta cache) instead of blocking details. A new persisted `stream-details` snapshot cache (stale-while-revalidate, 7-day TTL ignored for stale reads) hydrates the full hero/collection/episodes immediately on open and merges cached extras so cached sections never flicker. Season switching hydrates cached episodes synchronously while refreshing.
- [x] **Skeletons & smooth loading UI:** shared pulse-shimmer skeleton blocks with tick-animated colors; poster/backdrop/profile boxes show skeletons while images load (falling back to art only on failure). New skeletons cover Discover hero + rows, browse grids, search results, four Netflix chart panels, and a full details skeleton page (hero, QR, source picker, cast, seasons, episode rows, collection, recommendations, similar). Cached detail refreshes show subtle `Cached - refreshing...` / `Updating...` pills, partial failures show warning banners with Retry, and cached content stays visible while background refresh runs (`Cached details` badge when offline/stale).
- [x] **Tests & verification:** added details summary/merge/snapshot JSON round-trip unit test; total tests 61/61. Verified live stream worker with isolated meta cache: Discover row events + done, movie base + collection events + snapshot save/load, lazy Kinopoisk resolve, and TV base + season 1 episodes events all passed against TMDB/Wikidata.
- Verification baseline: `blood check`, `blood test` (61/61), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_peer_interop.ps1` PASS.
- Release version: **0.12.37**.

---

# v0.12.38 - Top-bar details navigation, gear source picker, clickable cast pages

- [x] **Top-bar Back/Reload icons:** removed the details-page sub-header and moved Back (`arrow.left`) and Reload (`arrow.clockwise`) into the application top bar at the upper-left (beside the search field), visible for Details and Person views; both are icon-only buttons with hover/active styling and accessibility labels. Top-bar Reload calls details refresh on Details and person refresh on Person pages.
- [x] **Compact source picker:** removed the large Stream source card from details. A gear icon sits directly next to **Watch now** / **Watch SxEy** and opens a centered source picker modal (2-column grid of all 10 sources, active check, notes, Close/Esc/backdrop close). Selecting a source updates Watch, Copy link, mobile QR, persists the default and triggers lazy Kinopoisk resolution when KinoHub is chosen; the hint line shows the current source.
- [x] **Clickable cast → person filmography page:** cast cards in Top Cast are now hover-highlighted buttons opening a new `STREAM_VIEW_PERSON` page backed by TMDB `/person/{id}?append_to_response=combined_credits,external_ids`. New `TmdbPersonDetails`, `TmdbPersonCredit`, `TmdbPersonCredits` models + `StreamReq.LoadPerson`/`AppEvent.StreamPersonLoaded` and cached-first `stream_person_cache_peek` hydration. Flattened cast+crew credits are filtered to movies/TV, deduped and sorted by popularity/vote/year; person page shows profile photo (w300 cache), department/birthday/place pills, biography and Movies + TV Shows grids. Back/Reload top-bar buttons work on person pages; Back returns to the originating details page (and then its original return view), while clicking a credit opens its details and Back returns to the person page.
- [x] **TMDB JSON sanitizer hardening:** added nullable biography/birthday/deathday/place_of_birth/media_type/original_title strings, also_known_as/cast/crew arrays and combined_credits/external_ids objects.
- [x] **Tests:** added person credit flatten/dedupe/sort + sanitizer unit test; total tests 62/62. Live worker smoke test verified TMDB person load for Brad Pitt (movies + TV credits) and person cache peek.
- Verification baseline: `blood check`, `blood test` (62/62), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_peer_interop.ps1` PASS.
- Release version: **0.12.38**.

---

# v0.12.39 - Maximized launch, delayed & larger hover preview popups

- [x] **Launch maximized:** added native `torlink_maximize_main` (`ShowWindow(hwnd, SW_MAXIMIZE)`, exported through `AppSys.maximize_main`) and invoked it after window reconciliation in `run_ui_turn` with a Tick fallback until the window exists; single-instance activation also maximizes the existing window. Torlink now always starts maximized on the current monitor.
- [x] **Hover preview 1s delay:** added `Msg.StreamCardHover(str)` from card `Move`/`Leave` input events, tracked hovered card key + `stream_hover_since` tick in `AppState`, and gated popups on `stream_hover_delay_ready` (10 × 100 ms ticks = 1 second). Moving to another card resets the timer; leaving hides immediately; navigation resets hover state. Applied to both movie/TV cards (`stream_hover_preview`) and AI rich cards (`ai_hover_preview`).
- [x] **Bigger popup + content:** rich hover previews enlarged from 366×194 to **500×270** (AI **500×296**), poster from 108×162 to **148×222**, padding 14, radius 16, stronger shadow/rise, title 19pt, meta 12.5pt, genres 11.5pt, overview 12.5pt with 230/200-char excerpts, larger badges (10pt) and hints (10pt).
- [x] **Tests:** added `stream_hover_delay_ready` timing unit test; total tests 63/63.
- Verification baseline: `blood check`, `blood test` (63/63), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_peer_interop.ps1` PASS; isolated-profile launch verified maximized window (`IsZoomed=true`), 600/850 ms hover shows no popup while 1050/1200 ms shows the larger popup, switching cards resets the delay, and leaving/re-entering hides then re-delays.
- Release version: **0.12.39**.

---

# v0.12.40 - 600 ms centered hover popups, standalone player windows & in-app trailers

- [x] **Hover preview timing & placement:** shortened hover delay from 10 to **6 ticks (600 ms)**. Moved hover previews into a viewport-level overlay that reads the hovered card's layout rectangle and centers the 500x270 movie / 500x296 AI popup both horizontally and vertically on the parent card (clamped inside the viewport with an 8 pt margin). Added unit test covering center math and edge clamping.
- [x] **Standalone WebView2 player window:** extended `torlink_webview.c` with `torlink_wv_set_standalone` (centered 1280x720 resizable `WS_OVERLAPPEDWINDOW` with `WS_EX_APPWINDOW`, title bar, focus, standalone fullscreen, own close flag), plus matching `WebPlayer` FFI methods. Closing the standalone window returns cleanly to Details (or Local Library) via a new closed flag; switching standalone <-> embedded keeps the loaded video/controller alive.
- [x] **Standalone native mpv window:** extended `torlink_mpv.c` with `torlink_mpv_set_standalone` (omits `--wid`, adds `--autofit=1280x720 --title="Torlink Player - ..."`), `set_title`, `focus_window`, one-shot foreground focus when the native window appears, standalone fullscreen handling and closed-window detection. The app goes back to Local Library when the mpv window is closed.
- [x] **Ctrl+click, context menus & buttons:** Watch/episode Trailer buttons and Local Library cards/menus now support **embedded vs standalone**. Ctrl+click (Ctrl or Cmd modifier) on Watch/episodes/local cards/Trailer opens standalone directly; right-click Watch/episode/Trailer opens a Playback options menu (Embedded / Standalone window) and local card menu has a standalone row; details has a dedicated New window icon button; player header and standalone placeholder have **New window / Focus / Embed / Close** buttons and status/time sync. Standalone placeholder shows focused window controls.
- [x] **In-app trailer playback:** Trailer now opens the YouTube video directly in Torlink's WebView2 player (`STREAM_VIEW_PLAYER`, `player_trailer=true`) with in-app autoplay, Reload, Fullscreen, New window and Browser fallback; trailer URLs are kept out of watch history/progress and player title/hints/status adapt to trailer mode. Tested live: YouTube trailer played inside Torlink; standalone trailer/trailer browser fallback paths share the same mode plumbing.
- [x] **Tests & verification:** added hover center/clamp unit test; total tests 64/64. Isolated-profile E2E verified 300 ms no popup / 855 ms centered popup, standalone WebView2 window (266,680-1546,1400 on the 192 DPI profile and centered 1280x720 at 320,156-1600,876 on 1920x1080 100%, title `Torlink Player - Absolution`) + close returns to Details + Embed returns to embedded video, standalone mpv (`--autofit=1280x720 --title=...`, no `--wid`) + close returns to Local Library, Ctrl+click standalone mpv path, playback options menu (embedded/standalone), Ctrl+click Watch/Trailer/Copy link and recommended cards, details New window icon button, standalone trailer window (`Torlink Trailer - Absolution`), and live in-app YouTube trailer playback.
- Verification baseline: `blood check`, `blood test` (64/64), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_peer_interop.ps1` PASS.
- Release version: **0.12.40**.

---

# v0.12.41 - unified Favorites across Local Library, Stream/TMDB, Streamyfin & peers

- [x] **Jellyfin/Streamyfin/Android TV favorites:** native server accepts `includeItemTypes=Video` as Movie + Episode everywhere (item queries, IDs, excludes), applies `filters=IsFavorite`, `filters=IsFavoriteOrLikes` and `isFavorite=true` consistently across items/IDs/collections/collection children, supports favoriting **BoxSets** with live `IsFavorite` DTOs and favorite-filtered collection queries, accepts dashed UUID paths on favorite/UserData routes, and synthesizes the **My Favorites** BoxSet live from state rows while only `--serve` runs. Playlist favorite queries stay empty.
- [x] **State freshness & typing:** `local_state_apply` always writes `serve-state.tsv` immediately and sends a `reload_states` control command so a running server adopts Torlink changes instead of clobbering them; `local_state_stamp` polls state mtime so Streamyfin/Android TV favorites refresh Local Library counts/badges and collections within ~1-2 s; state writes also nudge peer sync. Added `local_state_is_favorite` / `local_state_set_favorite` helpers.
- [x] **Local Library UI:** star/star.fill favorite badges (Watch Later switched from star to clock), clickable quick-star toggle on every card (separate `on_click` route so it never plays the card), Favorite/Series favorite badges, Favorites filter chip (All / Unwatched / In progress / Watched / Favorites / Random), favorite count in header, right-click hint "Shared with Streamyfin & Android TV", player-header favorite toggle, and derived Series favorite badges on episodes (no episode cascade).
- [x] **Stream/TMDB favorites:** `StreamData.favorites` persisted in `stream.json` with `stream_in_favorites` / `stream_toggle_favorites`, hero/details Favorite button, card quick star, hover "Favorite" pill + updated hints, right-click Add/Remove Favorites, My Library **Favorites** section + subtitle counts/empty state/palette description, player-header toggle, and notices for synced vs Stream-only favorites. Watch Later (clock) and Playlist remain separate.
- [x] **Local <-> Stream bridge & collections:** TMDB/title+year mapping for movies and TV series matches, bidirectional mirroring on toggle from either side, series favorites stored on the series ID, and My Favorites collection combines local favorites (series canonicalized to the series ID) with mapped Stream favorites, deduplicated and capped at 50.
- [x] **Peer sync:** `stream:favorites` snapshots, additive union + tombstones, dead filtering and collection-key application (own-origin merged favorites now apply locally too), with state favorite/unfavorite convergence. Extended `scripts/test_peer_interop.ps1` to verify favorite state add/remove and Stream favorites concurrent merge/tombstone convergence.
- [x] **Tests:** added unit coverage for Stream favorites (toggle/presence/ordering/persistence/old JSON defaults), favorites mapping, collection builder dedupe/series canonicalization, peer favorites merge/tombstones/collection key, local Favorites chip (favorites + series favorites), and extended watchlist/library helpers test; total tests 68/68. Added `scripts/test_favorites_interop.ps1` covering Jellyfin login, flat/legacy/UserData favorite routes, dashed UUIDs, `Video`/Series/Episode/Season/BoxSet favorite queries, `IsFavoriteOrLikes`, Streamyfin query shapes (including empty Playlist), live My Favorites with UI closed, BoxSet favorite filtering, and restart persistence.
- [x] **E2E & docs:** isolated-profile UI E2E (1920x1080 @ 100%) verified local/Stream quick-star isolation, context menus, Favorites chip/counts, My Library Favorites/Watch Later sections, series-favorite badges, UI↔HTTP bidirectional sync (health/UserData/query/My Favorites), and restart persistence. Updated `README.md`, `docs/AI.md`, and `docs/FAVORITES_PLAN.md` (status implemented, deferred optional items documented). No physical Streamyfin/Android TV device was attached; compatibility is covered by matching Jellyfin SDK query shapes.
- Verification baseline: `blood check`, `blood test` (68/68), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_peer_interop.ps1`, `scripts/test_favorites_interop.ps1` PASS.
- Release version: **0.12.41**.

---

# v0.12.42 - reimagined poster cards with clean stacked badge docks

- [x] **Badge layout redesign:** poster cards now keep only compact rating/type pills along the top (remote machine status stays in the colored meta line instead of duplicating a top badge) and place status badges in a bottom-left vertical dock - Played / Resume time, subtitle count, Favorite / Series favorite, and Not interested stacks neatly without wrapping or squeezing. Added compact labels at narrow card widths (e.g. `Series`, `78m`) and a subtle bottom gradient scrim so pills and the star toggle remain readable over bright artwork.
- [x] **Anchored favorite action:** the circular favorite star stays anchored bottom-right, aligned to the status dock, for both Local Library and Stream cards; Stream cards now show a matching Favorite pill when active. Grid card widths were raised to a 164px minimum (roughly 164-190px across desktop sizes, 9 columns at 1920px) with matching Stream, Local, AI and skeleton grid metrics.
- [x] **Verification:** isolated-profile visual checks at 1920x1080 maximized and 1096x639 default with a remote card carrying Resume 78m + 2 subtitles + Favorite, a series-favorite card, and Stream Favorites/Watch Later cards; quick-star click isolation still works; docs/plan updated and version bumped to **0.12.42**. `blood check`, `blood test` (68/68), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_peer_interop.ps1`, `scripts/test_favorites_interop.ps1` PASS.
- Release version: **0.12.42**.

---

# v0.12.43 - smooth Local Library scrolling

- [x] **Local Library scroll performance:** removed the per-frame full watch-history sort and repeated vector clones from the recommendation path used while scrolling. "Because you watched" rows now pick the newest matching seeds in one pass, share a precomputed watched-state lookup across picks, sort candidates by index, and clone only the visible result items; duplicate detection stores item indices instead of cloning every library item, empty search/chip filters take a single-clone fast path, and AI-pick filtering skips work when no suggestions exist.
- [x] **Regression coverage:** added a Blood unit test covering newest-seed ordering, duplicate-title dedupe, start-only event skipping and per-seed recommendation output.
- [x] **Verification:** `blood check`, `blood test --offline` (69/69), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_favorites_interop.ps1`, `scripts/test_peer_interop.ps1` PASS. Isolated Local Library wheel benchmark (1,758 watch-history events, 5 library items, identical 12-notch scroll): process CPU dropped from ~1,281 ms (`v0.12.42`, saturated) to ~62 ms (`v0.12.43`), while content scrolled to the same position.
- Release version: **0.12.43**.

---

# v0.12.44 - smooth scrolling across every screen

- [x] **Stats & Insights scroll/refresh optimization:** `stats_summarize_between` now runs a single pass with top-K recent-event selection (no full-history sort or vector cloning), `Set`-backed started/completed keys, index-based bucket/item sorting and clean bucket updates; recommendation rows, Wrapped summaries, storage/cleanup lists and the local pool are cached in `AppState` keyed by a state fingerprint and refreshed only when events/library/not-interested data or the selected range changes. Stats screen idle CPU dropped from ~1,016 ms/s to ~16 ms/s and scrolling from ~1,453 ms to ~16 ms over the same benchmark window.
- [x] **Stream & UI draw-path cleanup:** stream grids now use index-based filtered views instead of cloning whole media lists; Home, Browse, Details, Person, My Library, Netflix, AI picks, search results and palette screens avoid per-frame full `StreamData`/`StreamDetails`/`StreamMedia` clones; favorites/watchlist/playlist lookups read entries in place and not-interested checks exit immediately when no titles are hidden.
- [x] **Periodic refresh gating:** watch-history reloads and collection rebuilds check file modification stamps and skip unchanged work; heavy periodic maintenance (history reload, collections refresh, local scan, state sync, search analytics, Seerr requests) defers while the scroll spring is actively animating so wheel/trackpad scrolling never collides with background UI-thread work.
- [x] **Regression coverage:** added Blood tests for `stats_summarize_between` range filtering, stable recent ordering/limit (36), Wrapped output, and cleanup/largest-item ordering; existing search/filter/recommendation tests remain green.
- [x] **Verification:** `blood check`, `blood test --offline` (71/71), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_favorites_interop.ps1`, `scripts/test_peer_interop.ps1` PASS. Isolated-profile scroll benchmarks (12 notch wheel scroll): Stats 1,453 ms -> 16 ms CPU; Discover 109 ms -> 31 ms; My Library 31 ms; Local Library 16-78 ms; Netflix 62 ms; settings/overlays/AI pages all <=47 ms over ~1.3-2 s windows.
- Release version: **0.12.44**.

---

# v0.12.45 - global Back/Refresh shell + sidebar modes

- [x] **Global shell Back/Refresh:** Back and Refresh buttons are always present in the application top bar on every screen, replacing per-page header refresh buttons (Search, Discover, Browse, Local Library, Netflix, Stats) and the conditional Stream details/person topbar controls. Refresh routes to the current screen's action (search rerun, Discover cache refresh, browse reload, details/person retry, local rescan, Netflix refresh, Stats refresh, Downloads/Seeding engine poll + peer transfer reload, Settings status reload, player reload, My Library disk reload).
- [x] **Navigation history:** added bounded `NavState` history (`NAV_HISTORY_MAX = 24`) capturing workspace/screen/category, Stream view + selected media/return view, person state, local filters, settings section/filter. Navigation transitions (sidebar picks, workspace/Stream view switches, details/person/Netflix opens, Find torrents, context-menu torrent search, AI searches/torrents, Search -> Local Library filter links, settings jumps, magnet downloads) push a snapshot, and Back restores it. Movie/TV **Details -> Find torrents -> Back** now returns to the same details page; Back also works across workspaces and Stream subviews, and closes the player back to Details/Local Library.
- [x] **Sidebar modes:** added **Expanded** (194px full sidebar), **Compact** (64px icon rail with centered icon tiles, compact workspace toggle and status icons) and **Hidden** modes, persisted per machine in `%LOCALAPPDATA%\torlink\data\ui-prefs.tsv`. Switch from the topbar sidebar button, **Settings > App & system**, the Quick palette, or **Ctrl+B**. Compact/hidden layouts adapt Stream/Local/AI/Netflix grid widths and embedded mpv/WebView2 player bounds.
- [x] **Regression coverage:** added Blood tests for sidebar mode cycling/persistence values and navigation history push/dedupe/pop/bounds including Details -> torrents -> Details restoration (74 tests total).
- [x] **Verification:** `blood check`, `blood test --offline` (74/74), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_favorites_interop.ps1`, `scripts/test_peer_interop.ps1` PASS. Isolated-profile UI automation verified the global Back/Refresh controls on every screen, Details -> Find torrents -> Back returning to Dark details with intact data, all three sidebar modes rendering and persisting, and Stats global Refresh updating watch history/collections.
- Release version: **0.12.45**.

---

# v0.12.46 - offline TinyASR subtitle generation

- [x] **Bundled TinyASR helper:** added Rust CLI (`tools/tinyasr-cli/`) statically linked against TinyASR (revision `1aeee83863b9fd795a8b994965d379735dfdab67`) and built to `tools/tinyasr.exe` (Apache-2.0 license alongside, packaged in installer/portable dist and uploaded as a release asset; existing/auto-updated installs fetch it on demand into `%LOCALAPPDATA%\torlink\tools`). Supports `version | extract | detect | transcribe` with bundled mpv FFmpeg audio extraction (16 kHz mono s16 WAV), TinyLID language detection, title context biasing, chunked full-context transcription with progress file, and sentence/clause-aware two-line SRT cues.
- [x] **Model manager + worker:** new `asr_worker.blood` background channel worker downloads and caches `models.json`, TinyASR `.tzf` models (highest compatible version <= library v11), Silero VAD and TinyLID from HuggingFace into `%LOCALAPPDATA%\torlink\models\tinyasr`, unpacks gzip in Blood, resolves base/regional language codes including `auto`, cleans temp WAV files, and emits progress/completion events.
- [x] **Local Library + player + settings UI:** right-click context menu **Generate subtitles (TinyASR)** for local items, live progress row in the Local Library header, completion notice/notification with automatic rescan and live mpv subtitle attachment, player header **Generate subtitles** button, Settings > Local Library TinyASR language card (`auto` or validated ISO code persisted as `asrLanguage`), and headless `--asr-gen <media> [lang]` mode. Output is `<video>.<lang>.tinyasr.srt` so existing sidecars are never overwritten and Jellyfin/Streamyfin/Android TV pick it up as an external subtitle.
- [x] **Regression coverage:** added Blood tests for language normalization/validation, model-list resolution/version filtering/special entries, helper JSON parsing and sidecar naming (77 tests total).
- [x] **Verification:** `blood check`, `blood test --offline` (77/77), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_favorites_interop.ps1`, `scripts/test_peer_interop.ps1` PASS; UI automation generated English subtitles for *In the Lost Lands* (722 cues) in ~42 s including extraction, verified live progress, completion notice, Settings language save, sidecar rescan/Jellyfin exposure, and `--asr-gen` auto/explicit/unsupported-language paths.
- Release version: **0.12.46**.

---

# v0.12.47 - peer subtitle sidecar sync

- [x] **Peer catalog sidecar metadata:** `SubEntry` / peer `/peer/v1/library` now report each sidecar's filename suffix (e.g. `.en.tinyasr.srt`), size, mtime and FNV-1a content hash; the server rescans sidecars on its normal cycle and accepts a `rescan` control command for immediate refresh.
- [x] **Bidirectional sidecar sync:** `peer_sync_sidecars` matches remote and local library items by canonical key and pulls missing/updated sidecar files through signed short-lived media URLs into the matching local video folder, preserving the original suffix. Per-peer state (`peer-sidecars.tsv`) plus content hashes propagate regenerated subtitles without overwrite ping-pong; automatic 2-second sync, **Sync now** and **Full resync** all perform subtitle sync, and downloaded sidecars trigger an immediate local library rescan.
- [x] **UI/status integration:** sync status records and displays `N subtitles synced`; completion notices include subtitle count; local rescans ask the running server to rescan promptly; Machines settings card and peer docs describe sidecar sync while media files still require Download to this device.
- [x] **Regression coverage:** added Blood tests for sidecar suffix validation/fallback, FNV-1a hash/stem helpers, status detail with subtitles, and extended `scripts/test_peer_interop.ps1` to verify A→B sidecar sync, content updates, B→A reverse sync and rescan into `serve-library-subs.tsv` (78 tests total).
- [x] **Verification:** `blood check`, `blood test --offline` (78/78), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_favorites_interop.ps1`, `scripts/test_peer_interop.ps1` PASS. Deployed to local and `hanzalah-swift` and verified the generated *Avengers Doomsday* `.en.tinyasr.srt` sidecar synced to Swift.
- Release version: **0.12.47**.

---

# v0.12.48 - avoid duplicate equivalent sidecar tracks during sync

- [x] **Content-equivalent sidecar matching:** before pulling a remote subtitle sidecar, sync checks the matching local item's existing sidecars; if another filename suffix already holds the same content hash (e.g. `.ass` vs `.und.ass`, `.en.srt` vs `.eng.srt`), it records the equivalent local path in `peer-sidecars.tsv` and skips creating a duplicate track. State fast-path now tracks whichever local path holds the content.
- [x] **Regression coverage:** extended `scripts/test_peer_interop.ps1` to assert transferred equivalent sidecar content does not produce a duplicate `.en.srt`; existing bidirectional add/update/rescan checks remain green (78 tests total).
- [x] **Verification:** `blood check`, `blood test --offline` (78/78), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_favorites_interop.ps1`, `scripts/test_peer_interop.ps1` PASS; deployed local + `hanzalah-swift` and verified `.en.tinyasr.srt` sync without duplicating existing equivalent subtitle tracks.
- Release version: **0.12.48**.

---

# v0.12.49 - on-device audio loudness normalization for the Local Library

- [x] **Normalize audio action:** Local Library right-click menu now offers **Normalize audio** for local MKV/MP4/M4V/MOV items (with live `%` hint while running), blocking remote items, missing files, active local playback of the same title, concurrent remux/TinyASR jobs and missing FFmpeg with clear notices; Settings > Local Library documents the feature and shows live/completed status.
- [x] **Loudness pipeline:** native `torlink_ffmpeg_normalize` + `normalize_thread_proc` run externally detected `ffmpeg.exe` with explicit stereo downmix (`aresample=48000:ochl=stereo`), `dynaudnorm` target-RMS leveling (`f=300:g=11:p=0.90:m=40:r=0.135`), a look-ahead limiter (`alimiter=limit=0.75:attack=5:release=80:level=0`) and EBU R128 `loudnorm` (`I=-16:TP=-2.0:LRA=11`). Video is copied untouched; every audio track becomes AAC stereo 48 kHz 192 kbps; metadata, chapters and compatible internal subtitles are preserved; fallback retries without subtitle mapping so incompatible MP4 subtitle codecs cannot block normalization.
- [x] **Safe atomic replace + shared progress:** the render goes to `<video>.torlink-norm.part` and is promoted atomically over the app-library video via `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)` after FFmpeg succeeds. The same filename, item ID, progress/favorites state and subtitle sidecars remain; hardlinked original Torlink downloads stay untouched for seeding. Local Library shows live progress bar/percent/elapsed/duration/speed/ETA and completion/error notices; failure logs remain inspectable.
- [x] **Native player, Streamyfin/Jellyfin & Android TV:** on success Torlink rescans the app library and requests an immediate `--serve` rescan. The native mpv player uses the replaced library file directly, and the Jellyfin-compatible server serves the normalized file to Streamyfin and Android TV with the same item ID. Tested isolated-profile E2E: 24 s test MKV with quiet/loud/quiet stereo audio normalized from 26 dB segment swings (means -49.0 / -23.0 / -47.1 dB) to ~2.7 dB swings (means -17.9 / -16.9 / -19.6 dB), two-track metadata/order preserved in direct FFmpeg checks, sidecar kept, seed hardlink preserved original bytes, library TSV updated to new size, and Jellyfin `/Videos/{id}/stream` returned bytes matching the normalized library file SHA-256. 180 s real-movie checks: In the Lost Lands LRA 21.9 -> 6.0 LU, integrated -15.9 -> -16.3 LUFS, true peak +2.2 -> -1.9 dBTP; Avengers Doomsday integrated -30.8 -> -16.4 LUFS, LRA 17.4 -> 4.4 LU, true peak -1.9 dBTP.
- [x] **Regression coverage:** added Blood test for normalization path support/temp naming (79 tests total). Also verified MP4 faststart output, multi-audio-track re-encode, hardlink replacement isolation and server stream parity in temp profiles.
- [x] **Verification:** `blood check`, `blood test --offline` (79/79), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_favorites_interop.ps1`, `scripts/test_peer_interop.ps1` PASS.
- Release version: **0.12.49**.

---

# v0.12.50 - subtitle manager, status pills & pull enhanced copy

- [x] **Enhanced-audio marker + peer flag:** normalization writes `<video>.torlink-enhanced`; local library loads `enhanced_audio` from the marker; native server scanner exposes `enhanced_audio` in `serve-library.tsv` and `/peer/v1/library`; `peer-library.tsv` persists the flag and transfers apply/clear the marker on the destination.
- [x] **Pull enhanced copy / replace local duplicate:** `peer_pick_enhanced_duplicate` matches a local card against cached remote enhanced-audio duplicates (same canonical key/container, skipping when local is already enhanced at the same size). `Msg.LocalCardMenu` preloads the match so local cards show **Pull enhanced copy from <peer>** / **Replace local**. `PeerTransfer` gained a validated optional `dest_path` override inside the app library; `peer_enqueue_transfer_replace` queues the pull and `peer_transfer_tick` writes over the existing local duplicate path, preserves its item ID/state/sidecars, sets the enhanced marker, and skips remote sidecars that already exist locally under their original suffix. Remote-only downloads still use **Download to this device** and carry the marker.
- [x] **Subtitle manager:** local context menu now opens **Manage subtitles** (track count hint). The overlay lists sidecar tracks (language/codec/file name/path), shows `Enhanced audio` status, and offers Add subtitle file (native picker + shared import helper), Generate subtitles (TinyASR) with live progress, Open folder, Rescan, Remove, and Play video. Remove records the suffix in `<video>.torlink-ignored-subs`, deletes the app-library sidecar, and `local_prune_ignored_subs` + peer sidecar sync honor the ignore list so organizer/peer sync do not restore removed tracks; Add/TinyASR clear the ignore for regenerated suffixes.
- [x] **Subtitle & enhanced audio pills:** Local Library poster cards now show `Subtitles N` (or `Subs N` on narrow cards) and `Enhanced audio` (or `Enhanced`) badges in the existing badge dock; remote catalog cards show them from synced flags. Context menu labels Re-normalize audio with an Enhanced hint when already normalized, and Downloads transfer cards show a `Replace local` pill and replacement completion text.
- [x] **Regression coverage:** added Blood tests for enhanced duplicate selection (enhanced-only, largest copy, same-size skip), suffix extraction/validation and marker path (80 tests total); extended `scripts/test_peer_interop.ps1` to propagate the enhanced flag A→B, overwrite B's simulated old local duplicate via `dest_path`, and assert the normalized file hash + enhanced marker. Isolated-profile UI checks verified Subtitles/Enhanced pills, subtitle manager overlay + remove/prune persistence, `Pull enhanced copy from Rtx-Azr` menu rendering and queued replace `dest_path`, and normalization marker creation.
- [x] **Verification:** `blood check`, `blood test --offline` (80/80), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_favorites_interop.ps1`, `scripts/test_peer_interop.ps1` PASS.
- Release version: **0.12.50**.

---

# v0.12.51 - sync subtitle deletions across paired PCs

- [x] **Deletion markers in peer catalog:** subtitle-manager removals now store `<suffix>\t<deleted_at>` entries in `<video>.torlink-ignored-subs` (legacy plain suffix lines fall back to the marker file mtime). The native `/peer/v1/library` response publishes per-item `ignored_subs` (`suffix` + `deleted_at`) from the marker, and `PeerItemDTO`/`PeerDeletedSubDTO` decode it; `peer-library.tsv` stays unchanged.
- [x] **Peer deletion apply:** `peer_sync_sidecars` processes remote `ignored_subs` even when an item has no active subs. For each ignored suffix it resolves candidates from the local destination and the recorded `peer-sidecars.tsv` mapping (handling equivalent mapped suffixes like `.und.ass` -> `.ass`), removes the sidecar, writes local ignore markers for both the local and remote suffix, removes stale sidecar state, and triggers prune + rescan. Active remote tracks that map to an ignored local suffix are skipped using timestamp comparison; newer remote files clear a stale ignore marker so re-added subtitles sync again.
- [x] **Regression coverage:** extended `scripts/test_peer_interop.ps1` with A -> B deletion propagation + B serve library update, re-add clearing the propagated ignore marker and syncing again, and B -> A deletion propagation. Also verified end-to-end in an isolated pair pre-seeded with mapped `.und.ass` on A and `.ass` on B: deleting A's `.und.ass` removed B's `.ass`, wrote both ignore entries on B, and did not resurrect `.ass` on A.
- [x] **Verification:** `blood check`, `blood test --offline` (80/80), `blood lint` (0 findings), `scripts/build.ps1`, `scripts/test_favorites_interop.ps1`, `scripts/test_peer_interop.ps1` PASS.
- Release version: **0.12.51**.

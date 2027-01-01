# Torlink Multi-Machine Interop Plan

Last updated: 2027-01-02
Status: **Implemented - shipped in v0.12.29**
Baseline: **v0.12.29**, server API **13**
Server API: **13** (peer API + HMAC/nonce/media-token auth included)

Status legend: `[ ]` not started, `[~]` in progress, `[x]` done, `[!]` blocked.

---

## Goal

Make Torlink Desktop work across multiple paired PCs as a private peer mesh:

- Pair Torlink machines directly with each other.
- Share user data and settings across all paired machines.
- Keep media files local to the machine that owns them.
- Stream media from another paired machine.
- Route a download to any paired machine.
- Explicitly copy media to the current machine with **Download to this device**.
- Never auto-sync video/audio media files.

Example: PC A (main desktop) and PC B (always-on living room PC):

- Watching a movie on B updates progress, favorites, watchlists and settings on A.
- Starting a download on A with **Save to: Living Room PC** makes B download and organize it.
- The movie appears in A's unified Library and plays by streaming from B.
- Clicking **Download to this device** copies the media and sidecars into A's local library.

---

## Locked Decisions

- [x] **Topology: pairwise mesh.** Every paired machine has a direct pairing relationship with the other machines it knows. No central cloud or mandatory hub.
- [x] **Remote downloads use the remote machine's default Torlink download folder.** No remote filesystem/folder browsing.
- [x] **Media files are never synced automatically.** Media only moves on explicit **Download to this device**.
- [x] **Transport: authenticated peer HTTP API + WebSocket over the existing Torlink server / Tailscale.** No SSH dependency for normal use; SSH can be added later as an optional bootstrap/management helper.
- [x] **Library UI: unified Local Library** with machine filter and source badges; duplicate items on multiple machines merge into one logical entry.
- [x] **Offline peers:** queue sync and remote download commands, retry when reconnected.
- [x] **Machine-local settings stay local:** download folder path, port, autostart, installed paths, GPU/player paths, Tailscale state.
- [x] **Secrets sync policy:** TMDB, OpenSubtitles and AI secrets sync encrypted with the peer key and are re-wrapped with local DPAPI on each machine; never synced plaintext or written to logs.
- [x] **Conflict policy:** per-record LWW by `updated_at` with device-ID tie-break for scalar settings/progress; explicit played/unplayed beats older progress; append-only dedupe for history; additive merge + tombstones for collections/watchlists/searches; per-key LWW for settings. Full rules in the Sync Matrix / Conflict rules section.
- [x] **Remote download path display:** show only the owning machine label and job status, never the remote filesystem path.

---

## Architecture Overview

### Components

1. **Peer store (`peers.tsv` / `peer.json`)**
   - Local machine identity reuse: server device/server ID and name.
   - Paired machines: peer device ID, display name, endpoint URL, peer public key/secret, capabilities, sync cursor, last seen, default destination flag.
   - Machine-local; never synced to other peers.

2. **Peer HTTP + WebSocket API (`/peer/v1/*`)**
   - Hosted by the always-on `torlink.exe --serve` daemon.
   - Shares the existing Tailscale/LAN access controls and HTTP server.
   - Separate authentication from Streamyfin/Jellyfin sessions.
   - Pairwise peer secrets stored DPAPI-protected.

3. **Peer library catalog**
   - Each machine publishes a remote-safe catalog of its organized app library: item metadata, canonical media key, container/size/runtime, subtitle descriptors, poster/artwork references.
   - Never publishes local filesystem paths.
   - Remote cache stored locally per peer (for example `peer-library-<peerId>.tsv` or sync store).

4. **Canonical media identity**
   - Canonical key: TMDB ID + kind + season/episode when matched; normalized title + year + season/episode fallback.
   - Keep local item IDs for file paths/playback; merge multiple machine locations under the canonical key.

5. **User-state sync store**
   - Record-based change log with CRDT-compatible merge rules.
   - Syncable domains: progress/played/favorites, watch history, watchlist, playlist, not interested, saved searches, aliases, AI chats/suggestions/collections, app settings, server/user data, catalog metadata.
   - Excludes media files and machine-local settings.

6. **Peer transfer/download worker**
   - Sends download commands/status to peers.
   - Pulls remote media + sidecars for explicit **Download to this device** with chunked/resumable transfer into the local app library.

### Security / privacy rules

- Only paired peers can call `/peer/v1/*`.
- Peer requests authenticated with peer token/HMAC; timestamp/nonce replay protection.
- Secret fields encrypted with the peer key in transit; re-wrapped with local DPAPI at rest.
- Peer endpoints expose only:
  - organized app library media/subtitles
  - configured Torlink download-folder actions
  - syncable user-state records
- Never expose arbitrary PC folders or media outside `%LOCALAPPDATA%\torlink\library`.
- Localhost + Tailscale only by default; LAN mode requires explicit opt-in.
- Revoke machine invalidates its peer secret immediately.
- Peer stream URLs use short-lived signed tokens or authenticated request headers; never log secrets.

---

## Peer API Sketch

```text
POST /peer/v1/pair/init
POST /peer/v1/pair/confirm
GET  /peer/v1/me

GET  /peer/v1/library                 # remote catalog snapshot
GET  /peer/v1/media/{item}/stream     # Range/HEAD streaming
GET  /peer/v1/media/{item}/subtitles/{index}

POST /peer/v1/downloads               # add magnet/torrent to remote queue
GET  /peer/v1/downloads               # remote queue snapshot
POST /peer/v1/downloads/{id}/pause
POST /peer/v1/downloads/{id}/resume
POST /peer/v1/downloads/{id}/cancel

GET  /peer/v1/sync?since=<cursor>     # pull remote changes
POST /peer/v1/sync                    # push local changes + ack cursor
GET  /peer/v1/events                  # or WebSocket live peer events
```

---

## Sync Matrix

| Data | Sync? | Merge policy |
|---|---|---|
| Watch progress, played, favorites | Yes | LWW by updated timestamp; explicit played/unplayed wins |
| Watch history / stats event log | Yes | Append-only, dedupe by event ID |
| Watch Later / Playlist / Not interested | Yes | Additive merge + tombstones |
| Saved searches, aliases, search history | Yes | Additive merge + tombstones/dedupe |
| AI chats, suggestions, collections, metadata | Yes | LWW / append-only as appropriate |
| App settings | Yes | Per-key LWW register |
| TMDB / OpenSubtitles / AI secrets | Yes, encrypted | Decrypt local DPAPI → encrypt with peer key → re-wrap remote DPAPI |
| Library catalog + TMDB metadata/art refs | Yes | Per-peer catalog cache + canonical merge |
| Jellyfin/Streamyfin user state/display prefs | Yes | LWW / record key merge |
| Media files (video/audio) | **No** | Only explicit **Download to this device** |
| Download folder path, port, autostart, installed/player/Tailscale state | **No** | Machine-local |
| Peer secrets/tokens | **No** | Pairwise per-machine secrets |

### Conflict rules (locked)

- Every syncable record carries: `record_id`, `updated_at`, `origin_device`, `rev`, optional tombstone.
- Scalar settings: newest `updated_at`, tie-break by device ID.
- Progress: newest timestamp wins; explicit played/unplayed beats older progress.
- Collections/watchlists: union of additions + tombstones for removals.
- History: append-only dedupe by event ID.
- Incremental sync with cursors; real-time push when connected + periodic reconciliation.
- UI/API never displays or syncs a remote machine's local filesystem path; remote downloads are identified by machine name + job metadata only.

---

## Implementation Phases

### Phase 0 — Foundations and pairing

- [x] Add peer device identity/store and config format (`peers.tsv` / `peer.json`).
- [x] Add pairing handshake (`pair/init`, `pair/confirm`, one-time code/QR data).
- [x] Add peer auth token/HMAC verification, rate limits, revoke/pair management.
- [x] Add `/peer/v1/me` and `/peer/v1/events` skeleton.
- [x] Start peer listener with the always-on server daemon; ensure enabling a peer also runs the required daemon.
- [x] Add Settings → **Machines** section: this device, Add machine, pairing UI, machine cards, status, revoke.
- [x] Add peer status to server status/UI.
- [x] Bump server API version for peer server releases (12 for the first peer API; 13 for HMAC/replay-resistant auth and signed media tokens).
- [x] Verify two isolated profiles pairing and health over localhost/Tailscale-style URLs.

**Exit criteria:** two machines can pair, show online/offline state, revoke each other, and authenticate `/peer/v1/me`.

---

### Phase 1 — Remote download destinations

- [x] Add peer download endpoints backed by the remote machine's existing aria2 engine.
- [x] Remote downloads always use the remote machine's configured default Torlink download folder.
- [x] Add **Save to** destination selector wherever downloads are started (`This PC` + paired machines).
- [x] Persist default download destination preference; allow per-download override.
- [x] Add machine/owner field to download records and UI.
- [x] Route pause/resume/retry/cancel/remove commands to the owning machine.
- [x] Poll/push remote download status; show progress/speed/eta/peers and owning machine label in unified Downloads list (never show remote filesystem paths).
- [x] Queue remote download requests while a peer is offline; start on reconnect.
- [x] On remote completion, remote organizer/library updates; local UI picks up the new remote library item.
- [x] Handle errors: machine offline, seed/magnet reject, remote engine unavailable, duplicate queue entries.
- [x] Tests: send download to remote profile, verify remote aria2 starts with remote default dir, organize completes, local list and remote library update.

**Exit criteria:** choosing a paired machine as destination downloads and organizes on that machine; local UI tracks and controls the remote job.

---

### Phase 2 — Remote library and streaming

- [x] Add `/peer/v1/library` remote-safe catalog export and local peer catalog cache.
- [x] Add canonical media key generation and migration helper.
- [x] Extend LocalItem/view model with media locations per machine (`LocalItem`/view metadata, source machine, remote item ID).
- [x] Merge duplicate media across machines into one logical entry with multiple locations.
- [x] Add Local Library machine filter chips and source badges.
- [x] Add `Play local` / `Stream from <machine>` source choice; prefer local when available.
- [x] Stream remote media in native mpv via HTTP Range URL/headers; show remote source in player UI.
- [x] Expose remote subtitle tracks and load them in mpv (direct URL or cached sidecar).
- [x] Add cache invalidation/refresh when peer library changes; offline remote items remain visible with last-seen metadata.
- [x] Report playback progress/played state through shared sync state (local write; sync arrives in Phase 3).
- [x] Tests: remote-only movie appears in local unified Library, streams/seeks in mpv, remote subtitles load, local duplicate merges correctly, privacy path checks pass.

**Exit criteria:** a media item that exists only on a paired machine is visible and streamable from another machine; no media files are copied.

---

### Phase 3 — User data and settings sync

- [x] Design and add canonical sync store/change journal (atomic writes + migration from existing JSON/TSV files).
- [x] Run sync engine in always-on server daemon; UI writes local ops/reads applied state safely.
- [x] Implement syncable records for:
  - [x] Watch progress/played/favorites
  - [x] Watch history/stats events
  - [x] Watch Later / Playlist / Not interested
  - [x] Saved searches, aliases, search history
  - [x] AI chats, suggestions, collections, metadata
  - [x] App settings (synced subset)
  - [x] Streamyfin/Jellyfin user data & display prefs
  - [x] Library catalog metadata sync (for remote/offline display)
- [x] Implement conflict resolution rules and tombstones; deterministic tie-breaks.
- [x] Implement `/peer/v1/sync` pull/push with cursors, snapshots, offline catch-up and dedupe.
- [x] Implement encrypted secret-field sync: decrypt local DPAPI → encrypt with peer key → re-wrap with remote DPAPI.
- [x] Real-time sync notifications over peer events + periodic reconciliation fallback.
- [x] Add sync status UI (Synced / Syncing / Offline / Pending changes, last sync time, Sync now).
- [x] Add tests for conflicts, offline convergence, deletes/tombstones, secret round-trip, migration from old profiles.
- [x] Possibly bump server API version for sync changes.

**Exit criteria:** paired profiles converge user data/settings after edits, deletes, offline periods, and conflicts; media files remain untouched.

---

### Phase 4 — Explicit “Download to this device”

- [x] Add peer media transfer endpoint with Range/resume (and sidecars/subtitles).
- [x] Add local transfer worker: temp file → verified size/hash/streaming → organized local app library.
- [x] Track transfer jobs in Downloads/Transfers UI with progress, cancel, retry, source machine.
- [x] Context action **Download to this device** on remote-only/remote items.
- [x] Transfer matching subtitle sidecars; preserve language/title metadata.
- [x] Merge completed local location into canonical media entry; keep remote location unless user removes it.
- [x] Never delete remote media automatically.
- [x] Tests: transfer media + sidecar, local rescan/playback after transfer, duplicate merge, privacy checks; Range resume from `.part`, active cancel keeping partial bytes, and retry resuming via Range verified.

**Exit criteria:** clicking **Download to this device** copies a remote item into the local library and it plays offline; no automatic media sync exists.

---

### Phase 5 — Polish and scale

- [x] Tailscale peer auto-discovery (list candidate devices; pair from list).
- [x] QR pairing flow on desktop/mobile-sized display.
- [x] Offline command queue refinements and retry/backoff.
- [x] Optional primary/hub convenience mode (intentionally deferred: pairwise direct mesh is the shipped topology; no hub required).
- [x] Three-or-more-machine mesh tests (sync loops/dedupe, downloads via different peers, remote playback).
- [x] Documentation updates: README, `UPGRADE_PROGRESS.md`, `docs/AI.md` where applicable.
- [x] Release checklist each phase: `blood check`, `blood test`, `blood lint`, `scripts/build.ps1`, commit/push/release, verify assets.

---

## Likely Files / Modules

| Area | Files |
|---|---|
| Peer native server API | `native/torlink_serve.c`, new `native/torlink_peer.*` if split |
| Peer config/state & FFI | `serve.blood`, new `peer.blood`, `storage.blood`, `native/torlink_win_ext.c` for DPAPI helpers |
| UI settings / Machines | `app.blood`, `ui_stream.blood`, `ui.blood` |
| Downloads routing | `engine.blood`, `main.blood`, `app.blood`, Downloads UI |
| Local/remote library model | `local_library.blood`, `main.blood`, `ui_stream.blood` |
| Playback remote | `main.blood`, `native/torlink_mpv.c`, `serve.blood`/`peer.blood` |
| User data sync | `serve.blood`, `app.blood`, `stats.blood`, `search.blood`, `ai*.blood`, `stream.blood`, new sync store module |
| Docs/versioning | `package.blood`, `update.blood`, `cli-launcher/package.blood`, `README.md`, `docs/AI.md`, `UPGRADE_PROGRESS.md` |

---

## Open Questions Before Coding

- [x] **TMDB/OpenSubtitles/AI secrets:** sync encrypted with peer key + DPAPI.
- [x] **Default conflict policy:** locked to the rules in the Sync Matrix / Conflict rules section.
- [x] **Remote download job paths:** show machine label/status only; never show remote filesystem paths.

No blocking questions remain before Phase 0.

---

## Implementation Status Log

| Date | Phase | Change / status | Verification |
|---|---|---|---|
| 2027-01-02 | Plan | Created multi-machine plan; locked pairwise mesh and remote default download folder decisions. | Planning only; no code changed. |
| 2027-01-02 | Plan | Locked encrypted sync for TMDB/OpenSubtitles/AI secrets. | Planning only; no code changed. |
| 2027-01-02 | Plan | Locked default conflict policy; locked remote download jobs to machine label only (no remote paths). | Planning only; no code changed. |
| 2027-01-02 | Phase 0 | Implemented DPAPI peer store/pairing/auth, rate limits, revoke cleanup, /peer/v1/me|events, always-on daemon, Settings > Machines UI, QR pairing, Tailscale candidate discovery, API 12. | Two/three isolated profiles pair, authenticate /me (401 unauthenticated), show online/offline/last-sync, revoke, QR generation; unit + interop script PASS. |
| 2027-01-02 | Phase 1 | Implemented remote download inbox/actions, remote default folder aria2 execution, Save-to selector, unified remote job cards (machine label only), offline queue/retry, remote organizer/rescan, retry. | Interop script sent download from B to A; A aria2 used isolated RPC port + A default folder, organized and rescanned library, B job reached Done and picked up remote item. |
| 2027-01-02 | Phase 2 | Implemented remote-safe library catalog cache, canonical keys/merge/prefer local, Local Library source filter/badges, mpv remote Range stream + subtitle URLs + source label, offline cached catalog, state sync handoff. | Interop script verified B cached Alpha from A, /peer/v1/media Range 206 + subtitle 200, canonical merge/filter unit tests; remote playback path wired to mpv. |
| 2027-01-02 | Phase 3 | Implemented LWW record store/baseline, daemon push/pull cursors, all sync domains, additive watchlist/playlist/not-interested/watched/recent union + tombstones, watch history union, encrypted TMDB/OpenSubtitles secret sync with DPAPI re-wrap, sync-ago status UI + Sync now. | Interop script verified secrets decrypt at B with no plaintext leaks, settings/state sync without overwriting local downloadDir, concurrent watchlist union + deletion convergence, 3-machine convergence. |
| 2027-01-02 | Phase 4 | Implemented authenticated Download to this device (media + subtitle sidecars) into organized library, rescan, transfer cards with source/progress/retry, context action, no auto media sync/delete. | Interop script transferred Alpha + .eng.srt hash-matching source and rescanned into B library; remote source untouched. |
| 2027-01-02 | Phase 5 | Tailscale candidate discovery, QR pairing, offline queue/retry for downloads/controls, 3-machine mesh test, docs/version/API release prep 0.12.28. Optional hub intentionally deferred. | blood check, blood test (47/47), blood lint (0 findings), scripts/build.ps1, scripts/test_peer_interop.ps1 PASS. |
| 2027-01-02 | Follow-up (v0.12.29) | Replaced static peer secrets in headers/query with HMAC-SHA256 signed API requests (method/path/query/timestamp/nonce/body) + 5-minute window + single-use nonce replay cache; media URLs now use short-lived path-bound signed tokens instead of query secrets; legacy headers/query rejected. Saved searches, aliases and search history now sync as additive unions with per-item tombstones/dedupe instead of whole-file LWW. Download-to-device writes to .part and resumes via HTTP Range; Cancel stops active/queued transfers keeping partial bytes, retry resumes from offset, live progress shown via progress file. Server API bumped to 13. | Unit tests 48/48 incl. HMAC RFC 4231 vector, saved-search tombstone merge, watchlist tombstones; interop script verifies signed auth, nonce replay rejection, legacy static secret rejection, signed media tokens, saved searches/aliases/search-history merge + deletion, active cancel + partial keep + resumed retry with Range progress, 3-machine mesh. |
| 2027-01-02 | Follow-up (v0.12.32) | Fixed paired machine labels: peer API now reports the responder's real machine name (custom server_name or COMPUTERNAME) in pairing and peer endpoints, pair/confirm no longer echoes the caller's own name back, sync records `machine_name` for self-healing existing peer labels, and the client ignores an echoed local name. | Unit test 51/51; interop asserts A/B/C peer rows carry the other machines' labels; repaired Hanzalah-Swift's stored peer label and verified convergence. |
| 2027-01-02 | Follow-up (v0.12.33) | Dynamic large sync record values (removed 8 KB limit) + watch-history merge write-back; exclusive server bind (`SO_EXCLUSIVEADDRUSE`) + cross-session per-profile lock; config indexer JSON fix and legacy config rewrite; Machines machine-name edit + paired-peer rename with custom label map. | Unit tests 54/54, interop includes large >15 KB watch-history convergence; live-pair check tests remote stream/download/transfer/offline recovery/security. |
| 2027-01-02 | Follow-up (v0.12.34) | Realtime event-driven sync: 150 ms wake poll + 2 s heartbeat; save paths and native Jellyfin/watch-history/watchlist writes wake sync; incoming sync POST/pairing wakes receiver. Two-phase sync pulls from all peers, merges/applies once, then pushes merged records (relayed) to all reachable peers. Manual `Sync now` + `Full resync` buttons, persisted `peer-sync-status.tsv`, Machines status bar and sidebar sync indicator. | Unit tests 55/55; interop verifies status fields, event wake propagated to 2 peers (~418 ms), full resync re-pushed 27 merged records (~89 ms), all prior remote/library/transfer/offline/mesh tests PASS. |
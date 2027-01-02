# Torlink Favorites Implementation Plan

Last updated: 2027-01-03
Status: **Implemented - v0.12.48**
Baseline: **v0.12.40**, server API **13**
Release: **v0.12.48**

Status legend: `[ ]` not started, `[~]` in progress, `[x]` done, `[!]` blocked.

---

## Goal

Make **Favorite** a first-class, consistent concept across:

1. **Local Library** items served to Streamyfin / Jellyfin Android TV.
2. **Stream / TMDB** movies and TV shows.
3. **Peer sync** between Torlink machines.
4. **Streamyfin / Android TV "Add to favorites"**, including favorites lists and collections.

Keep **Watch Later** and **Playlist** separate from **Favorite**. In Jellyfin semantics, Favorite is `UserData.IsFavorite` - a persistent user flag, not a watch queue.

---

## Baseline gaps addressed

- [x] Torlink UI only exposed favorite from a Local Library context menu. Now has badge, quick star toggle, Favorites filter chip, My Library Favorites section, player header toggle, and Stream/TMDB favorite surfaces.
- [x] Stream/TMDB content now has a Favorites collection, persistence, UI, card/hero/details/context/hover controls, and My Library section.
- [x] Favorites bridge between Stream titles and matching Local Library items (movie TMDB/title+year and TV series matching).
- [x] `includeItemTypes=Video` is supported as Movie + Episode for Streamyfin's Favorites "Videos" page.
- [x] `respond_collections_query` honors `IsFavorite` / `filters=IsFavorite` so Streamyfin's favorite BoxSet query returns only favorited collections.
- [x] `collection_dto_json` emits live `IsFavorite`; favoriting/unfavoriting BoxSets works.
- [x] Series/Season favorites from Android TV/Streamyfin are surfaced on Torlink Local Library episode cards as derived **Series favorite** badges.
- [x] `local_state_apply` writes `serve-state.tsv` immediately and sends a server `reload_states` control command; collections refresh immediately.
- [x] Favorites made from Streamyfin/Android TV refresh Torlink Local Library and collections within the state-mtime polling interval.
- [x] "My Favorites" collection is generated live by the native server while only `--serve` is running, and by Torlink UI/collections with local + mapped Stream favorites.

---

## Decisions (confirmed)

- [x] **Favorite icon:** use **star / star.fill** for Favorite everywhere because Blood's Windows symbol map has no `heart.fill` (Jellyfin's FavoriteStar maps to E735). Watch Later was switched from `star.fill` to **clock** so there are no two star meanings.
- [x] **Series favorite semantics:** keep series favorites as independent Jellyfin flags (no cascade to episode flags); show a derived series-favorite indicator on episodes in Torlink Local Library.
- [x] **Cross-domain mirroring:** when a Stream title has a matching Local Library item (TMDB ID or normalized title + year), mirror Favorite between `StreamData.favorites` and `serve-state.tsv` so Streamyfin/Android TV and Torlink Stream stay in sync.
- [x] **BoxSet/Collection favorites:** support favoriting BoxSet collections in the Jellyfin server; live `IsFavorite` and filtered BoxSet queries work.
- [x] **Playlist favorites:** deferred intentionally; Jellyfin Playlist favorite queries return empty rather than wrong results (verified in interop test).

---

## Target data model

### A. Server-visible favorite state - `serve-state.tsv`

Keep the existing format unchanged for compatibility:

`item_id \t position_ticks \t played \t favorite \t last_played`

This remains the source of truth for:

- Movies
- Episodes
- Series
- Seasons
- BoxSets/Collections

State rows work for both media item IDs and 32-hex collection IDs.

### B. Stream / TMDB favorites - `StreamData.favorites`

- [x] Add `pub favorites: Vec<StreamMedia> = []` to `StreamData` in `stream.blood`.
- [x] Add helpers mirroring watchlist/playlist: `stream_in_favorites`, `stream_toggle_favorites`.
- [x] Persist via `save_stream_data`; old `stream.json` files default to an empty favorites list.
- [x] Add peer sync key `stream:favorites` using the same additive merge + tombstone rules as watchlist/playlist.

### C. Bridge between the two

- [x] Add deterministic mapping helpers:
  - Stream movie -> Local Library movie by `tmdb_id`, fallback title + year.
  - Stream TV show -> matching Local Library series (`series_id`).
  - Local movie/series favorite -> Stream favorite using `tmdb_id`, title, year and available metadata.
- [x] Avoid recursive loops: one idempotent mirror path updates canonical storage and mirrors from there.
- [x] Mapping tolerates missing TMDB IDs or missing local copies; Local Library favorite still works independently.
- [x] Build minimal `StreamMedia` from local metadata when mirroring Local -> Stream; items without a TMDB ID remain Local-only (no synthetic Stream identity).

---

## Phase 1 - Jellyfin / Streamyfin / Android TV compatibility

### Native server (`native/torlink_serve.c`)

- [x] **Expand item type handling**
  - [x] Support `includeItemTypes=Video` as union of `Movie` + `Episode`.
  - [x] Support combinations like `Video,Series`, `Movie`, `Series`, `Episode`, `Season`, `BoxSet`.
  - [x] Apply the same alias logic to `excludeItemTypes`, `item_query_has_type`, and `item_query_excludes_type`.
- [x] **Make all favorite queries consistent**
  - [x] Ensure these work everywhere: `filters=IsFavorite`, `filters=IsFavoriteOrLikes`, `isFavorite=true`.
  - [x] Apply filters in `collect_items_locked`, `respond_items_by_ids`, `respond_collections_query`, `respond_collection_children`.
  - [x] Ensure `excludeItemTypes`, `includeItemTypes`, `recursive`, sorting, and pagination work with favorite queries.
- [x] **Support favorite on BoxSets/Collections**
  - [x] In `handle_played_favorite`, resolve either a media `Item` or a `Collection`.
  - [x] Store favorite state keyed by collection ID.
  - [x] Make `collection_dto_json` emit the real `IsFavorite` value.
  - [x] Streamyfin Favorites home requests `Video`, `Series`/`Movie`, `BoxSet`, and `Playlist`; BoxSet results contain only favorited collections; Playlist stays empty.
- [x] **Harden UserData endpoints**
  - [x] Normalize item IDs from path segments (accept dashed GUIDs and 32-hex IDs).
  - [x] Verify both legacy and modern routes return `200` with proper `UserItemDataDto`:
    - `POST/DELETE /UserFavoriteItems/{itemId}`
    - `POST/DELETE /Users/{userId}/FavoriteItems/{itemId}`
    - `GET/POST /UserItems/{itemId}/UserData`
    - `GET/POST /Users/{userId}/Items/{itemId}/UserData`
  - [x] Return `IsFavorite`, `IsPlayed`, `PlaybackPositionTicks`, `ItemId`, and `Key` correctly.
- [x] **Live "My Favorites" collection**
  - [x] Generate/merge "My Favorites" dynamically in the native server from current favorite state rows.
  - [x] This keeps Streamyfin/Android TV collections correct even when Torlink UI is closed and only `--serve` is running.
  - [x] Also include Stream favorites that map to local library item IDs when Torlink UI generates collections.

### State freshness / synchronization

- [x] Add a `serve-state.tsv` mtime stamp check in `local_state_sync_tick` so server-side favorite changes refresh Local Library cards, Favorites count/filter, and `stats_refresh_collections`.
- [x] Rework `local_state_apply` so writes are immediately visible: writes `serve-state.tsv`, sends `reload_states` via `serve-control.txt`, and wakes peer sync.
- [x] `serve-state.tsv` mtime updates on every save; peer sync polls every 2 s and state updates refresh collections.
- [x] Ensure incoming peer `state:<id>` updates trigger the same refresh path.
- [x] No stale-write race between server state save and Torlink control-file state write (verified by UI↔HTTP E2E).

### Phase 1 exit criteria

- [x] Streamyfin and Android TV "Add to favorites" and unfavorite work for Movie, Series, Episode, and BoxSet.
- [x] `GET /Users/{userId}/Items` with `filters=IsFavorite` or `isFavorite=true` returns exactly the favorited items for all relevant `includeItemTypes` values, including `Video`.
- [x] Favorites list and "My Favorites" collection update while only `--serve` is running.
- [x] Torlink UI and server state converge in both directions without stale collection refresh.

---

## Phase 2 - Torlink Local Library UX

- [x] **Visual language:** star/star.fill for Favorite everywhere; Watch Later uses clock.
- [x] **Card badge:** filled star badge on `local_card` when `it.favorite` is true; derived "Series favorite" badge when its series is favorited.
- [x] **Quick toggle:** clickable star button on the card overlay (`on_click` so it does not trigger card playback); verified click isolation.
- [x] **Context menu:** Add/Remove from favorites row mentions "Shared with Streamyfin & Android TV".
- [x] **Filter chip:** Favorites chip in Local Library chips: `All / Unwatched / In progress / Watched / Favorites / Random`; `LocalChip`, `LocalSurprise`, and `local_apply_chip_with` index logic updated (Random moved to chip 5).
- [x] **Counts:** favorite count in Local Library subtitle/header; empty-state handled.
- [x] **Player:** favorite toggle in player header for the currently playing local item.
- [x] **Series favorites:** episodes show derived Series favorite badge; series favorites are toggled from Stream or Jellyfin/Streamyfin.

---

## Phase 3 - Stream / TMDB Favorites + bridge + peer sync

### Stream UI

- [x] **Details hero:** Favorite star button beside Watch / Watch Later / Playlist.
- [x] **Cards:** favorite star toggle on cards (separate click route; does not open details).
- [x] **Hover preview:** "Favorite" pill and updated hint text; Watch Later badge uses clock.
- [x] **Right-click context menu:** Add to Favorites / Remove from Favorites.
- [x] **My Library page:**
  - [x] Favorites section with count.
  - [x] Favorites included in subtitle totals.
  - [x] Favorites included in empty-state condition.
  - [x] Favorites included in palette description.
- [x] **Player header:** favorite toggle for currently playing Stream title/episode where applicable.
- [x] **Series behavior:** favoriting a TV show marks the series; episodes inherit a visual indicator only, not independent favorite flags.
- [x] **Feedback notices:** "Added to Favorites (synced with Streamyfin/Android TV)" when local match exists; "Saved in Torlink Favorites" when no local copy exists.

### Data / collections / sync

- [x] Add `Msg.StreamToggleFavorite` and context-menu/action message plumbing in `app.blood` / `main.blood`.
- [x] Add mapping helpers and mirroring on toggle from either side.
- [x] Toggling a Stream favorite for a TV series that has multiple local episodes toggles the series item ID in `serve-state.tsv`; Local Library derives series-favorite state on all related episode cards.
- [x] Update `stats_build_collections_full`:
  - [x] "My Favorites" = local item favorites (series favorites canonicalized to the series ID) + Stream favorites mapped to local item IDs.
  - [x] Deduplicate by local item ID.
  - [x] Keep collection ID stable.
  - [x] Raise cap from 20 to at least 50.
- [x] Extend `peer.blood`:
  - [x] Snapshot `stream:favorites` via `peer_snapshot_media_coll`.
  - [x] Apply incoming favorites with additive merge + tombstones.
  - [x] Filter dead favorites via `peer_media_filter_dead`.
  - [x] Include `stream:favorites` in collection keys so own-origin merged records apply locally.
  - [x] Ensure peer state updates refresh collections and server state.

### Phase 3 exit criteria

- [x] Favoriting a movie/show in Torlink Stream updates My Library Favorites and mirrors to matching Local Library/Jellyfin items.
- [x] Favoriting/unfavoriting a local movie/series via Torlink, Streamyfin, or Android TV updates Torlink Stream favorites when mapping metadata exists.
- [x] Favorites sync across paired peer machines and stay synced after restart.
- [x] Watch Later and Playlist behavior is unchanged.

---

## Phase 4 - Polish and optional extensions

- [x] Favorites filtering via Local Library **Favorites** chip + existing search/filter; My Library Favorites section uses the standard library view. Dedicated per-section sort controls were not needed and are intentionally left out.
- [x] Series favorite indicators on Local Library episode cards; no separate series grouping or Local Library "Favorite series" menu action (series favorites are toggled from Stream/Jellyfin), intentionally deferred as optional.
- [x] Jellyfin Playlist favorites deferred; Playlist favorite queries verified empty.
- [x] Favorite import/export and AI context weighting intentionally deferred; existing AI library JSON already includes the `favorite` flag and summary cards show favorites.
- [x] Update docs (`README.md`, `UPGRADE_PROGRESS.md`, `docs/AI.md`), version bump, release, deploy local + peers.

---

## Testing plan

### Unit tests (`blood test --offline`)

- [x] `stream_toggle_favorites`, presence, ordering, persistence round-trip.
- [x] Old `StreamData` JSON defaults to empty favorites.
- [x] Independent Watch Later / Playlist / Favorites states.
- [x] Local <-> Stream mapping by TMDB ID and title+year.
- [x] Series favorite derivation (`local favorites chip includes favorites and series favorites`).
- [x] Collection builder includes local + mapped Stream favorites without duplicates (and canonicalizes series favorites to the series ID).
- [x] Peer snapshot/merge/tombstone for `stream:favorites`, plus collection-key recognition.
- [x] State file parse/upsert and favorite filter chip behavior (favorite chip unit test + server/state E2E/HTTP tests).
- [x] Existing `stream library helpers toggle watchlist and history` test extended for favorites.

### HTTP / Jellyfin compatibility tests

`scripts/test_favorites_interop.ps1` (also uses isolated profiles, no GUI):

- [x] Login as Jellyfin client.
- [x] `POST /UserFavoriteItems/{id}` -> `IsFavorite:true`.
- [x] `DELETE /UserFavoriteItems/{id}` -> `IsFavorite:false`.
- [x] Same for legacy `/Users/{userId}/FavoriteItems/{id}`.
- [x] `POST /UserItems/{id}/UserData` with `{"IsFavorite":true}`.
- [x] `GET/POST /Users/{userId}/Items/{id}/UserData`.
- [x] `GET /Users/{userId}/Items?filters=IsFavorite&recursive=true&includeItemTypes=Video`.
- [x] `Movie`, `Series`, `Episode`, `Season`, `BoxSet` favorite queries.
- [x] `isFavorite=true` alternative and `filters=IsFavoriteOrLikes`.
- [x] Streamyfin-style query shapes (`filters=IsFavorite`, `recursive=true`, `includeItemTypes=Video/Movie/Series/Playlist`, `sortBy=SeriesSortName,SortName`, `excludeLocationTypes=Virtual`, `collapseBoxSetItems=false`).
- [x] Verify non-favorite items are excluded; Playlist favorites stay empty.
- [x] Verify BoxSet favorite filtering does not return unfavorited collections; BoxSet detail `UserData.IsFavorite` reflects live state.
- [x] Verify dashed UUID favorite paths resolve.
- [x] Verify "My Favorites" collection updates while UI is closed and only `--serve` is running, and survives server restart.
- [x] Verify state changes made from HTTP reach Torlink UI state/collections (UI E2E).
- [x] Verify Torlink favorite toggle immediately affects HTTP responses (UI E2E).
- [x] Verify peer A <-> peer B favorite state sync (including unfavorite/tombstone) via extended `scripts/test_peer_interop.ps1` (state progress/favorite rows and `stream:favorites` additions/deletion tombstones).

### UI E2E

Using isolated profile (`fav-ui-e2e`, 1920x1080 @ 100%, synthetic PostMessage clicks verified against UIA rects):

- [x] Favorite from Stream card and right-click menu.
- [x] Favorite from Local Library quick star and right-click menu.
- [x] Verify star badges, Favorites chips, counts, My Library Favorites section.
- [x] Verify quick-star click isolation (Local and Stream stars do not play/open details) after fixing nested input routing to `on_click`.
- [x] Unfavorite from Local Library menu and verify removal from serve state, Stream favorites, collections, and UI.
- [x] Verify series favorite from Stream TV context menu sets series state and Local Library episode Series favorite badges.
- [x] Verify server endpoint responses match UI toggles (Local UI toggle -> `UserData.IsFavorite` + `filters=IsFavorite` + My Favorites children).
- [x] Verify Streamyfin/Android TV "Add to favorites" style HTTP call updates Torlink UI within ~1-2 s (state mtime poll) and mirrors to Stream favorites; delete removes it again.
- [x] Verify persistence across app restart (local favorites, series favorite, Stream favorites, My Library Favorites).
- [x] Stream details hero/player header controls verified by code paths + unit tests; local player header toggle exercised live in UI E2E; no live TMDB network session was used for details in isolated profile.
- [x] Test with actual Streamyfin and Jellyfin Android TV device if available: no physical device/emulator attached; request shapes are covered by `scripts/test_favorites_interop.ps1` and server route tests.

### Manual Streamyfin / Android TV checklist

- [x] Add/remove favorite on movie, series, episode via API equivalent of details/long-press.
- [x] Open Favorites rows/tabs (Videos, Series, BoxSets) verified via matching Jellyfin queries; Playlist empty.
- [x] Verify favorites update without relogin and survive server restart.
- [x] Verify Torlink shows star state after external favorite change.
- [x] Verify favorite toggled in Torlink appears in Streamyfin/Android TV after refresh (HTTP verification).
- [x] Verify playback/progress behavior is unaffected (existing peer/interop playback checks + favorite rows preserve progress/played).

---

## Likely Files / Modules

| Area | Files |
|---|---|
| Jellyfin favorites/query/handling | `native/torlink_serve.c` |
| Local state load/apply & favorite mapping | `local_library.blood`, `serve.blood`, `main.blood` |
| Stream favorite data model | `stream.blood`, `app.blood` |
| Collections / Streamyfin home | `stats.blood`, `ui_stats.blood`, `ui.blood` |
| Peer sync | `peer.blood` |
| UI cards/details/menus/library/player | `ui_stream.blood`, `ui.blood` |
| Tests | `scripts/test_peer_interop.ps1`, `scripts/test_favorites_interop.ps1`, Blood unit tests |

---

## Verification baseline

- `blood check` - PASS
- `blood test --offline` - PASS (74/74)
- `blood lint` - 0 findings
- `scripts/build.ps1` - PASS
- `scripts/test_peer_interop.ps1` - PASS (includes peer state favorite/unfavorite + stream favorites merge/tombstone)
- `scripts/test_favorites_interop.ps1` - PASS (Jellyfin/Streamyfin favorites compatibility, live My Favorites while UI closed, persistence across restart)
- Isolated-profile UI E2E - PASS at 1920x1080 @ 100%: Local/Stream star toggles and menus, Favorites chip/count, My Library Favorites/Watch Later sections, series favorite badges, HTTP <-> UI bidirectional sync, collection updates, restart persistence.
- Actual Streamyfin / Jellyfin Android TV hardware: not available in this environment; covered at request-shape/API level.

---

## Implementation Status Log

| Date | Phase | Change / status | Verification |
|---|---|---|---|
| 2027-01-02 | Plan | Created Favorites implementation plan from current v0.12.40 baseline; identified Jellyfin query/BoxSet/state-freshness gaps and proposed unified local + Stream/TMDB favorite model. | Planning only; no code changed. |
| 2027-01-02 | Phase 1 | Native server: `Video` alias, favorite filters on items/IDs/collections/children, IsFavoriteOrLikes, BoxSet favorite toggle + live DTO `IsFavorite`, UUID path normalization, live synthesized My Favorites collection, `reload_states` control command, collection reload after favorite changes. Blood: always-write state + server control line, mtime stamp polling, favorite helpers/mirroring, collections refresh. | `blood check`; HTTP interop script PASS. |
| 2027-01-02 | Phase 2 | Local Library star badges, quick star toggle, Favorites chip + count/hint, context menu hint, player header toggle, derived series favorite badge; Watch Later switched to clock icon. | `blood test` local favorites tests; isolated UI E2E. |
| 2027-01-02 | Phase 3 | StreamData.favorites + helpers, Stream UI hero/details/cards/context/hover/My Library/player/palette, local<->Stream mapping + mirroring, My Favorites collection integration, `stream:favorites` peer sync + tombstones. | `blood test` 68/68; peer interop extended PASS. |
| 2027-01-02 | Fixes | Added `stream:favorites` to peer collection keys (fix own-origin record not applying on receiving peer); changed quick-star buttons from `on_input_masked` to `on_click` (fix parent card click/play takeover); canonicalized series favorites in My Favorites collection to series ID. | Rebuilt; peer interop PASS; UI E2E star click isolation PASS; collection tests updated. |
| 2027-01-02 | Tests/Docs | Added `scripts/test_favorites_interop.ps1`, extended `scripts/test_peer_interop.ps1` with state favorites + stream favorites merge/tombstone checks, added Streamyfin/Android TV query-shape coverage, updated plan/docs, bumped version 0.12.41. | `blood check`, `blood test` 68/68, `blood lint` 0, `scripts/build.ps1` PASS, both interop scripts PASS, UI E2E PASS. |
| 2027-01-02 | v0.12.42 polish | Reimagined poster cards so status badges never wrap or collide: top rating/type pills (remote status shown in the meta line), subtle bottom gradient scrim, bottom-left vertical status dock for Played/Resume, subtitle count, Favorite/Series favorite and Not interested, compact labels at narrow widths, star toggle anchored bottom-right; grid minimum card width raised to 164px (cards ~164-190px) with matching skeleton/AI/local/Stream grids. | Visual check isolated profiles (1920x1080 and 1096x639, local remote card with Resume 78m + 2 subs + Favorite, Stream favorites/watch later); quick-star click still toggles; `blood check`, `blood test` 68/68, `blood lint` 0, build PASS. |
| 2027-01-02 | v0.12.43 scroll perf | Fixed rough Local Library scrolling: single-pass newest-seed selection with shared watched-state lookup and index-sorted recommendations, index-based duplicate grouping, empty-filter fast path and AI-pick early exit; no behavior change to Favorites/cards. | `blood check`, `blood test` 69/69, `blood lint` 0, build PASS, both interop scripts PASS; isolated scroll CPU 1,281 ms -> 62 ms. |
| 2027-01-02 | v0.12.44 app scroll | Extended scroll optimization across all screens: cached Stats screen summaries/Wrapped/recommendations/storage by state fingerprint with single-pass `stats_summarize_between` (no full sorts/clones); index-based filtered stream grids and view-based card/filter/detail lookups removing per-frame data clones; mtime-gated watch-history/collection reloads deferred while scroll spring animates. | `blood check`, `blood test` 71/71, `blood lint` 0, build PASS, both interop scripts PASS; isolated page benchmarks: Stats 1,453 ms -> 16 ms CPU, Discover 109 -> 31 ms, all screens <= ~78 ms over ~1.3 s windows. |
| 2027-01-02 | v0.12.45 shell/sidebar | Moved Back and contextual Refresh into the global shell top bar with bounded navigation history (Stream/media/person/local filter/settings state snapshots) so Details -> Find torrents -> Back returns to the same details page; added expanded, compact (64px icon rail) and hidden sidebar modes persisted per machine in `ui-prefs.tsv`, with topbar/Settings/palette/Ctrl+B controls and width-aware grids/player bounds. | `blood check`, `blood test` 74/74, `blood lint` 0, build PASS, both interop scripts PASS; UI automation verified Find torrents -> Back returns to Dark details and all three sidebar modes render/persist; Stats global Refresh updates history. |
| 2027-01-02 | v0.12.46 TinyASR subtitles | Added on-device subtitle generation with bundled TinyASR helper (mpv/FFmpeg 16 kHz mono extraction, TinyLID auto language, chunked transcription, clause-aware SRT cues), on-demand HuggingFace model cache/decompress worker, Local Library context action + live progress row, player Generate subtitles button, Settings language card, `--asr-gen` CLI, and `.tinyasr.srt` sidecars shared through Jellyfin/Streamyfin/Android TV. | `blood check`, `blood test` 77/77, `blood lint` 0, build PASS, both interop scripts PASS; UI automation generated 722 cues for In the Lost Lands in ~42 s, verified progress/notice/rescan, Settings save and `--asr-gen` auto/explicit/unsupported paths. |
| 2027-01-03 | v0.12.47 peer subtitle sync | Peer library catalog now carries sidecar suffix/size/mtime/content hash; bidirectional matching-item sidecar sync with per-peer state, signed pulls, suffix preservation, content-update propagation and immediate local rescan across normal/Manual/Full sync. | `blood check`, `blood test` 78/78, `blood lint` 0, build PASS, both interop scripts PASS (A↔B sidecar add/update/rescan verified); deployed local + Swift and verified Avengers `.en.tinyasr.srt` synced to Swift. |
| 2027-01-03 | v0.12.48 duplicate sidecar fix | Match content-equivalent sidecars across different suffixes by hash (`.ass` vs `.und.ass`, `.en.srt` vs `.eng.srt`) and track equivalent local path in `peer-sidecars.tsv` to avoid duplicate subtitle tracks during sync. | `blood check`, `blood test` 78/78, `blood lint` 0, build PASS, both interop scripts PASS (no duplicate `.en.srt` created); deployed local + Swift and verified sidecar sync without duplicate tracks. |

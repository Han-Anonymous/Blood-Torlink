# Torlink AI Interface (CLI + MCP)

Torlink exposes one shared core control layer through **two frontends**:

- **JSON CLI** — for OpenCode, coding agents, PowerShell/bash scripts and cron jobs.
- **MCP stdio server** — for Hermes Desktop and other MCP-native AI hosts.

Use **`torlink-cli.exe`** for shell/CLI use. It is a tiny console-subsystem launcher that forwards stdio and exit codes to `torlink.exe`, so PowerShell and agent shells wait properly and get the real exit code.

- `torlink.exe` remains the native desktop GUI.
- `torlink-cli.exe` runs the same AI CLI/MCP entry point in `torlink.exe`.
- Both live in the install folder (`%LOCALAPPDATA%\Programs\Torlink`) or the portable `dist/` folder.

## CLI quick reference

All commands print compact JSON. Errors print `{"ok":false,"error":"..."}` and exit with code `1`. Secrets (TMDB key, OpenSubtitles key, server password, DPAPI blobs) are never returned.

```powershell
torlink-cli status
torlink-cli search "dune" --category movies --limit 10
torlink-cli downloads list
torlink-cli downloads add <magnet-or-40-char-info-hash>
torlink-cli downloads pause <id>
torlink-cli downloads resume <id>
torlink-cli downloads remove <id>
torlink-cli downloads wait <id> --timeout 120   # NDJSON progress lines
torlink-cli library list --query "breaking" --type episode --limit 20
torlink-cli library scan --organize
torlink-cli library play <id>
torlink-cli library search "northman" --limit 5
torlink-cli stats all
torlink-cli stats week
torlink-cli stats history --limit 20
torlink-cli stats recommend --runtime 120 --genre Action --limit 5
torlink-cli stats tonight --runtime 120
torlink-cli stats import "C:\path\to\jellyfin-export.csv"
torlink-cli stats wrapped [--month]
torlink-cli stats collections-refresh
torlink-cli qr play movie 550 --title "Fight Club"
torlink-cli qr play tv 1396 --title "Breaking Bad" --source vidsrc
torlink-cli settings get
torlink-cli settings set sequentialDownload false
torlink-cli settings set stream.source vidrift
torlink-cli settings set stream.lang en-US
torlink-cli help
# Peer mesh automation/test modes (desktop exe; use an isolated LOCALAPPDATA for tests)
torlink.exe --peer-pair http://100.x.y.z:8096 <pairing-code> http://100.a.b.c:8096
torlink.exe --peer-sync-once
# Peer HTTP requests are HMAC-SHA256 signed with timestamp/nonce replay protection;
# media URLs use short-lived signed tokens, never a static peer secret in the URL.
```

### What each area does

| Area | Commands / behavior |
|---|---|
| Status | `status` returns app version, GUI/FFmpeg presence, library counts, download counts, redacted stream/server config and server runtime status. |
| Torrent search | `search` runs the same multi-source search workers as the GUI and returns compact results with `infoHash`, name, size, seeders/leechers and source, plus per-source status. |
| Downloads | `downloads list` returns active downloads + completed/seeding history. `add/pause/resume/remove` validate IDs/magnets and queue commands to the desktop app. `wait` polls and emits NDJSON progress/completion lines. |
| Local Library | `library list` filters the private app library TSV (TMDB metadata, progress, subtitles, path) and includes the shared `favorite` flag. Favorites are unified with Stream/TMDB favorites and Streamyfin/Jellyfin Android TV state (`serve-state.tsv`); `scan [--organize]` scans only Torlink's app library and organizes only files Torlink itself downloaded (recorded in `managed-media.txt`); other PC media is never auto-discovered. `play` asks the desktop app to open the embedded theater player. `search` ranks the Local Library by title, genre, overview and cast/crew. |
| Watch stats | `stats all|today|week|month|year` returns watch time, sessions, completion, streaks, top genres/people/titles/users and Wrapped. `stats history` lists recent events. `stats recommend`/`tonight` pick unwatched items (optional runtime/genre). `stats import <file>` imports Jellyfin Playback Reporting/Jellystat/Streamystats JSON/CSV/TSV. `stats wrapped [--month]` returns the recap, `collections-refresh` rewrites Streamyfin BoxSet collections (including My Favorites from local favorites plus mapped Stream favorites; series favorites are canonicalized to the series ID). |
| Mobile QR | `qr play <movie|tv> <tmdb-id>` builds the current stream source embed URL and generates a QR PNG (default `%LOCALAPPDATA%\torlink\data\share-qr\`). |
| Settings | `settings get` returns redacted config. `settings set` supports `sequentialDownload`, `stream.source` and `stream.lang` only. |

## MCP server

Run the stdio server with:

```powershell
torlink-cli mcp
```

It speaks newline-delimited JSON-RPC 2.0 MCP over stdin/stdout. No network port is opened. Logs/audit stay in files, so stdout remains clean for the MCP protocol.

### OpenCode example

Add to `opencode.json` (use your real install path):

```json
{
  "mcp": {
    "torlink": {
      "type": "local",
      "command": ["C:\\Users\\you\\AppData\\Local\\Programs\\Torlink\\torlink-cli.exe", "mcp"],
      "enabled": true
    }
  }
}
```

For a portable build:

```json
{
  "mcp": {
    "torlink": {
      "type": "local",
      "command": ["C:\\path\\to\\dist\\torlink-cli.exe", "mcp"],
      "enabled": true
    }
  }
}
```

### Hermes Desktop / generic MCP host

Use command `torlink-cli.exe` with argument `mcp` (stdio transport). The server advertises:

**Tools**
- `status` (read-only)
- `search_torrents` (read-only)
- `list_downloads` (read-only)
- `add_download` (write)
- `control_download` (write)
- `library_list` (read-only)
- `library_scan` (write)
- `library_play` (write)
- `movie_qr` (read-only: returns URL + QR PNG path)
- `get_settings` (read-only)
- `set_setting` (write)
- `watch_stats` (read-only: watch-time analytics, streaks, top genres/people/titles/users and Wrapped)
- `watch_history` (read-only: recent watch-history events)
- `watch_recommend` (read-only: unwatched picks with runtime/genre filters)
- `watch_tonight` (read-only: runtime-aware pick)
- `library_search` (read-only: ranked Local Library search)
- `watch_history_import` (write: import Jellyfin/Jellystat/Streamystats export)
- `stats_wrapped` (read-only: yearly/monthly Wrapped)
- `serve_collections_refresh` (write: regenerate Streamyfin BoxSet collections)
- plus the AI tools (`ai_status`, `ai_ask`, `ai_daily_suggestions`, `ai_library_assistant`, `ai_collections`, `ai_daily_digest`, etc.)

**Resources**
- `torlink://status`
- `torlink://library`
- `torlink://downloads`
- `torlink://settings`
- `torlink://watch-stats`
- `torlink://watch-history`
- `torlink://serve-collections`

The MCP server supports `initialize`, `ping`, `tools/list`, `tools/call`, `resources/list`, `resources/read`, and `prompts/list`.

## Using AI in the desktop app

- Click **AI Assistant** in the sidebar or **AI** in the top bar to open the AI Assistant panel.
- If AI is off, press **Open AI settings** in the panel to jump straight to the AI card in Settings (the settings filter is set to "AI Assistant").
- Choose OpenCode or Hermes Agent (or a quick preset), click **Sign in...** if needed, pick a model, and press **Test connection**.
- In the panel you can ask natural-language questions about your library/downloads/gaps/history or run quick tools: Daily picks, Metadata + covers, Organize plan, Translate subtitles, Triage downloads, Pause low-priority, Daily digest, Apply organize plan, Rollback. Conversation history is kept (persisted in `ai-chat.tsv`, cleared with **New chat**). Watch stats, Wrapped and recommendation questions are answered locally from the watch-history log even when no AI subscription is configured; AI-connected questions receive the stats/Wrapped/recommendations/history as context.
- The Quick palette (`Ctrl+K`) also accepts `ai <question>`, `ask <question>` or `?<question>` and opens the assistant panel with the answer.
- The Torrents workspace has an **AI expand** button next to the search box; generated daily picks and mood collections appear on Discover and Local Library.

## AI subscription providers (no API keys)

Torlink can use an existing AI **subscription login** through local bridges — Torlink never stores provider tokens or asks for API keys.

Settings → **AI Assistant (subscription)** offers:

| Preset / provider | How it works | Example model |
|---|---|---|
| **OpenCode Go** (`opencode`) | Runs prompts through the local OpenCode CLI (`opencode run --model ... --format json`), reusing the OpenCode login (OpenCode Personal / OpenCode Go). | `opencode-go/deepseek-v4.1-flash` |
| **OpenAI / ChatGPT** (`hermes` + provider `openai-codex`) | Runs prompts through Hermes Agent, which uses its OpenAI Codex / ChatGPT subscription OAuth login. | First cached `openai-codex` model (e.g. `gpt-6.3-astra`); editable |
| **OpenCode via Hermes** (`hermes` + provider `opencode-console`) | Uses Hermes's OpenCode Console provider login. | `opencode-go/deepseek-v4.1-flash` |
| **Hermes default** | Uses whatever provider/model Hermes Agent is already configured with. | blank |

- **Provider tiles** (`Off`, `OpenCode`, `Hermes Agent`) select the bridge directly; quick presets fill provider + model in one click.
- **Sign in...** opens the OpenCode (`opencode auth login`) or Hermes (`hermes model`) login console in a new terminal. Complete the browser/device sign-in there; Torlink just invokes the local bridge afterward.
- **Model picker dropdown**: selecting a provider (or clicking the model selector / **Load models**) fetches the available models from that provider — OpenCode via `opencode models`, Hermes via its provider model cache (and OpenCode's catalog for OpenCode Console). Click a model to select and save it, or type a custom model ID.
- **Test connection** sends a tiny prompt and reports the result.
- Note: Torlink 0.11.1 fixes a legacy `config.json` formatting bug where fields appended after `indexers` were outside the JSON object, which caused the AI provider to appear unset after saving. Existing config files are repaired automatically on load.
- **OpenCode/Hermes tokens remain in those apps** (OpenCode's service/auth store or `%LOCALAPPDATA%\hermes\auth.json`); Torlink stores only provider/model names in `config.json`. In multi-machine peer sync those provider/model settings sync, while the subscription login itself stays local to each PC.

### AI CLI & MCP commands

```powershell
torlink-cli ai status
torlink-cli ai models
torlink-cli ai test
torlink-cli ai ask "Which two titles in my library pair well for a movie night?"
torlink-cli ai suggestions --refresh
torlink-cli ai collections
torlink-cli ai fix-metadata
torlink-cli ai organize-plan
torlink-cli ai apply-organize --yes                    # hardlink/copy plan into library
torlink-cli ai rollback-organize
torlink-cli ai translate-subs <item-id>
torlink-cli ai assistant "what is unfinished?"
torlink-cli ai search-expand "best 1080p x265 movie"
torlink-cli ai triage
torlink-cli ai apply-triage --yes                      # pause low-priority downloads
torlink-cli ai digest
torlink-cli library duplicates
torlink-cli library gaps
torlink-cli settings set ai.provider opencode          # or hermes / off
torlink-cli settings set ai.model opencode-go/deepseek-v4.1-flash
torlink-cli settings set ai.hermesProvider openai-codex
torlink-cli settings set ai.dailySuggestions true
```

MCP also exposes `ai_status`, `ai_ask`, `ai_daily_suggestions`, `ai_collections`, `ai_fix_metadata`, `ai_organize_plan`, `ai_apply_organize_plan` (confirm=true), `ai_rollback_organize_plan`, `ai_translate_subtitles`, `ai_library_assistant`, `ai_expand_search`, `ai_triage_downloads`, `ai_apply_triage` (confirm=true), `ai_daily_digest`, `library_duplicates`, `library_gaps`, and resources `torlink://ai-suggestions`, `torlink://ai-collections`, `torlink://ai-triage`, `torlink://ai-digest`.

### AI-powered app features

- **Daily AI picks** (`ai-suggestions.tsv`): background task (when enabled + provider configured) generates up to 5 movie/TV suggestions from library + download history. Also runs in `--prefetch` when due (once per 24h); shown on Discover and Local Library as rich poster cards (TMDB metadata/posters resolved in the background when a TMDB key is configured) with hover preview, click-for-details and one-click **Find torrent**. Resolved AI matches are cached in `cache/meta` (12 h TTL, stale fallback offline) and the background prefetch warms those matches + their posters, so AI pick cards load ratings, genres and artwork straight from cache on launch. Mood collections use the same rich cards. Right-click any movie AI pick (resolved or unresolved) to mark it **Not interested**: it disappears from picks/collections, its poster is skipped by prefetch, and the daily prompt receives the user's Not interested list so regenerated picks avoid it.
- **AI metadata fill** (`ai-metadata.tsv`): finds Local Library items missing TMDB metadata (title/year/genres/overview) and asks AI to infer canonical metadata from filenames; `load_local_library` merges these rows as fallback when no TMDB metadata exists.
- **AI organize plan** (`ai-organize-plan.tsv`): asks AI for clean title/year/season/episode metadata and destination paths for messy/ambiguous filenames. Non-destructive preview plan; does not move or rename files.
- **Ask AI**: natural-language queries from CLI/MCP using the configured subscription.
- **Connection test / login flow**: one-click bridge test and sign-in console launcher.

### Implemented AI-powered features (v0.12.0)

- **Natural-language library assistant** — `ai assistant` / `ai_library_assistant` and the command palette `ai <question>` / `?<question>` use library, progress, gaps, duplicates, downloads and history context to answer questions like “what is unfinished?”.
- **Subtitle intelligence** - forced/SDH/HI sidecar titles (`en (Forced)`, `en (SDH)`, `en (HI)`); matching sidecars (`<video>.srt` or `.en.srt`) auto-load in native mpv, can be loaded manually via the Subtitles picker or drag & drop, and are imported into the app library for Jellyfin/Android TV/Streamyfin (first/English external track marked default); FFmpeg audio-language probe selects the matching default subtitle track in the local theater; `ai translate-subs <id>` translates a non-English sidecar to `<name>.en.ai.srt` with AI.
- **Missing poster/thumbnail pipeline** — `ai fix-metadata` infers missing metadata, looks up real TMDB artwork when a TMDB key is configured, and generates an AI-tagged BMP fallback cover (`data/ai-covers/<id>.bmp`) for unmatched items. Local Library posters now load from local files (TMDB art or AI cover).
- **Smart organizer apply queue** - `ai organize-plan` is a non-destructive preview over the private app library only; `ai apply-organize --yes` (or Settings confirm row) hardlinks/copies planned files into `library_dir` with path-traversal protection and an applied log (`ai-organize-applied.log`); `ai rollback-organize` removes linked files. Remote Jellyfin/Streamyfin exposure is always limited to the app-owned library folder.
- **Duplicate and quality detection** — `library duplicates` groups duplicate movies/episodes, scores 4K/HDR/HEVC/remux/BluRay and size, picks the best copy and lists others as cleanup suggestions (nothing deleted). Shown in Local Library “Library health”.
- **Episode completion gaps** — `library gaps` detects missing seasons/episodes within series; Local Library shows gaps with one-click **Find torrent**.
- **Natural-language torrent query expansion** — `ai search-expand` turns a request into 4 search variants; Torrents workspace has **AI expand** and clickable variant chips under the search bar.
- **Personalized home rows and mood collections** — daily AI task now generates picks + 2-3 mood collections (stored in `ai-collections.tsv`); Discover and Local Library render **AI picks** and mood collection rows.
- **AI download triage** — `ai triage` classifies downloads (movie/tv/anime/game/other, priority, watch order) and suggests low-priority pauses; `ai apply-triage --yes` (or Settings **Pause low-priority**) pauses those downloads.
- **AI daily digest notifications** — once per 24h the app writes `ai-digest.txt` and sends a Windows notification summarizing new picks, completed downloads, missing subtitles, gaps, duplicates and failed downloads (`ai digest` in CLI).
- **Voice-style command palette** — Ctrl+K accepts natural commands: `play next episode`, `find a comedy under 2 hours`, `library gaps`, `ai <question>`; local matches play immediately, torrent search rows jump to Torrents, and AI questions use the assistant.

### Further ideas

- Local speech-to-text microphone button for the command palette (Windows Speech / whisper.cpp).
- Apply AI metadata rows into `serve-metadata.tsv` directly for Streamyfin clients, not only the desktop Local Library.
- Semantic embeddings of library descriptions for fuzzy natural-language search without an LLM call.
- Auto-apply triage to reorder aria2 piece priority per download.
- AI-generated subtitle style presets and chapter thumbnails.

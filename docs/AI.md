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
torlink-cli qr play movie 550 --title "Fight Club"
torlink-cli qr play tv 1396 --title "Breaking Bad" --source vidsrc
torlink-cli settings get
torlink-cli settings set sequentialDownload false
torlink-cli settings set stream.source vidrift
torlink-cli settings set stream.lang en-US
torlink-cli help
```

### What each area does

| Area | Commands / behavior |
|---|---|
| Status | `status` returns app version, GUI/FFmpeg presence, library counts, download counts, redacted stream/server config and server runtime status. |
| Torrent search | `search` runs the same multi-source search workers as the GUI and returns compact results with `infoHash`, name, size, seeders/leechers and source, plus per-source status. |
| Downloads | `downloads list` returns active downloads + completed/seeding history. `add/pause/resume/remove` validate IDs/magnets and queue commands to the desktop app. `wait` polls and emits NDJSON progress/completion lines. |
| Local Library | `library list` filters the scanned TSV library (TMDB metadata, progress, subtitles, path). `scan [--organize]` runs the native scanner/organizer directly. `play` asks the desktop app to open the embedded theater player. |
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

**Resources**
- `torlink://status`
- `torlink://library`
- `torlink://downloads`
- `torlink://settings`

The MCP server supports `initialize`, `ping`, `tools/list`, `tools/call`, `resources/list`, `resources/read`, and `prompts/list`.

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
- **OpenCode/Hermes tokens remain in those apps** (OpenCode's service/auth store or `%LOCALAPPDATA%\hermes\auth.json`); Torlink stores only provider/model names in `config.json`.

### AI CLI & MCP commands

```powershell
torlink-cli ai status
torlink-cli ai models
torlink-cli ai test
torlink-cli ai ask "Which two titles in my library pair well for a movie night?"
torlink-cli ai suggestions --refresh
torlink-cli ai fix-metadata
torlink-cli ai organize-plan
torlink-cli settings set ai.provider opencode          # or hermes / off
torlink-cli settings set ai.model opencode-go/deepseek-v4.1-flash
torlink-cli settings set ai.hermesProvider openai-codex
torlink-cli settings set ai.dailySuggestions true
```

MCP also exposes `ai_status`, `ai_ask`, `ai_daily_suggestions`, `ai_fix_metadata`, `ai_organize_plan`, and resource `torlink://ai-suggestions`.

### AI-powered app features

- **Daily AI picks** (`ai-suggestions.tsv`): background task (when enabled + provider configured) generates up to 5 movie/TV suggestions from library + download history. Also runs in `--prefetch` when due (once per 24h); shown on Discover and Local Library as *AI picks for you* with one-click **Find torrent**.
- **AI metadata fill** (`ai-metadata.tsv`): finds Local Library items missing TMDB metadata (title/year/genres/overview) and asks AI to infer canonical metadata from filenames; `load_local_library` merges these rows as fallback when no TMDB metadata exists.
- **AI organize plan** (`ai-organize-plan.tsv`): asks AI for clean title/year/season/episode metadata and destination paths for messy/ambiguous filenames. Non-destructive preview plan; does not move or rename files.
- **Ask AI**: natural-language queries from CLI/MCP using the configured subscription.
- **Connection test / login flow**: one-click bridge test and sign-in console launcher.

### Future AI ideas

- Natural-language library assistant (“find that sci-fi movie from 2016 with the desert planet”, “what is unfinished?”) using local library + progress + history context.
- AI-assisted subtitle search/translation and forced-track naming; match sidecar tracks to audio languages.
- Missing poster/thumbnail pipeline: AI suggests canonical title/year/TMDB id, then a TMDB lookup downloads real artwork; generate fallback AI-tagged covers for unmatched items.
- Smart organizer apply queue: preview AI plan, then hardlink/rename safely with confirmation and rollback log.
- Duplicate and quality detection: flag duplicate movies/episodes, prefer 4K/HDR/HEVC, suggest cleanup without deleting.
- Episode completion gaps: detect missing seasons/episodes and auto-search torrents for the exact gaps.
- Natural-language search query expansion for torrent indexers: “best 1080p x265 release” → query variants and source ranking.
- Personalized home rows and mood collections generated nightly (movie night, family, short films, anime).
- AI download triage: auto-tag/track shows, pause low-priority downloads, choose sequential order for immediate watching.
- AI notifications: daily digest with new picks, completed downloads, missing subtitles and storage warnings.
- Voice/command palette: “play my next episode”, “find a comedy under 2 hours”, “show my library gaps”.

## Safety and AI-native behavior

- **Secrets stay protected**: keys remain DPAPI-protected in `stream.json` / `serve.json`; CLI/MCP outputs only `*Configured` booleans.
- **Scoped writes**: downloads always go to the configured download folder; `settings set` only accepts safe keys; paths/IDs/magnets are validated and control characters rejected.
- **Queue to the GUI**: write actions that change live app state (`add_download`, `control_download`, `library_play`, and settings changes while the GUI is open) are written atomically-ish to `%LOCALAPPDATA%\torlink\data\ai-control.txt`. The GUI consumes that queue on every tick and performs the action with its real engine/player state. If the GUI is not running, write commands launch it automatically.
- **Direct headless operations**: `library scan`, `qr play`, read queries and `settings set` when the GUI is closed work without opening the GUI.
- **Audit log**: CLI and MCP calls are appended to `%LOCALAPPDATA%\torlink\data\ai-audit.log` (timestamp, action, argument summary, rotated after ~200 KB).
- **Read-only hints**: MCP tools include `annotations.readOnlyHint` so hosts can apply permission policies.
- **No public exposure**: CLI/MCP need no listening socket; only the opt-in Streamyfin server binds a port.

## Architecture

```
OpenCode / shell agents  ->  torlink-cli.exe  ->  torlink.exe <cli>   ─┐
Hermes / MCP hosts       ->  torlink-cli.exe mcp -> torlink.exe mcp    ─┤
                                                                        ├─ shared core (ai.blood / ai_mcp.blood)
                                                                        │    ├─ search workers
                                                                        │    ├─ downloads.json / history.json
                                                                        │    ├─ local library TSV + organizer
                                                                        │    ├─ QR PNG generator
                                                                        │    ├─ config/DPAPI redaction
                                                                        │    └─ ai-control.txt queue -> GUI Tick
                                                                        └─ native helpers in torlink_win_ext.c
```

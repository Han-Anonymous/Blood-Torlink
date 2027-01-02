# Third-party notices

## aria2 1.37.0

- Project: https://github.com/aria2/aria2
- License: GNU General Public License v2 (GPLv2)
- Bundled binary: `tools/aria2c.exe` (official `aria2-1.37.0-win-64bit-build1.zip` build)
- License and authors: `tools/aria2c-COPYING.txt`, `tools/aria2c-AUTHORS.txt`

aria2 runs as a separate process and is invoked over its documented JSON-RPC interface. The source for aria2 is available from the project link above. Torlink Desktop's own source is separate from aria2 and communicates with it only through RPC.

## Torlink

- Project: https://github.com/baairon/torlink
- Author: bairon
- License: MIT

Torlink Desktop is an independent native desktop port inspired by the original terminal app; it reuses its product design, curated source list, naming, colour palette and result-ranking rules, and embeds no code from the original TypeScript project.

## StreamBERT

- Project: https://github.com/truelockmc/streambert
- Author: truelockmc
- License: GNU General Public License v3.0 (GPL-3.0)

The optional Stream workspace is a native Blood reimplementation of StreamBERT's streaming discovery features: the TMDB metadata flow, stream-source URL table (VidSrc, Vidfast, Vidlove, Aether, Vidrift, Vidnest, DeVideoSrc, Frembed, KinoHub, HiAnime), watchlist/history model and settings layout are adapted from StreamBERT. No Electron/JavaScript code is bundled or executed. Provider names and third-party services belong to their respective owners; stream URLs are built at runtime and opened in the user's browser.

## mpv

- Project: https://github.com/mpv-player/mpv
- Build: shinchiro mpv-winbuild-cmake `20261210` (`mpv v0.42.0-269-gafd386480`, `mpv-x86_64-20261210-git-afd386480c.7z`)
- Bundled binary: `tools/mpv.exe` (fetched at build time by `scripts/fetch-mpv.ps1`, pinned SHA-256)
- License: GNU General Public License v2 or later (GPLv2+)
- License and notices: `tools/mpv-COPYING.txt`, `tools/mpv-Copyright.txt`, `tools/mpv-README.txt`
- Source: https://github.com/mpv-player/mpv and https://github.com/shinchiro/mpv-winbuild-cmake

`mpv.exe` is launched as a separate process and embedded in the Torlink theater window for instant Local Library playback (FFmpeg codecs, libass subtitles and hardware decoding are built into the mpv binary). It is not linked into `torlink.exe`. WebView2 remains the embedded player for Stream workspace web providers.

## TinyASR

- Project: https://github.com/dkaraush/tinyasr
- Bundled helper: `tools/tinyasr.exe`, built by Torlink from the small Rust CLI in `tools/tinyasr-cli/` against the TinyASR crate at revision `1aeee83863b9fd795a8b994965d379735dfdab67` (static CRT, stripped release)
- License: Apache License 2.0 (`tools/tinyasr-LICENSE.txt`)
- Source: https://github.com/dkaraush/tinyasr and `tools/tinyasr-cli/`

`tinyasr.exe` runs as a separate process for optional offline subtitle generation. Torlink downloads TinyASR speech models (`.tzf`), TinyLID (`tinylid.bin`) and Silero VAD (`silero_vad.onnx`) from the TinyASR HuggingFace repository (`TelegramMessenger/TinyASR`) on first use and caches them unpacked in `%LOCALAPPDATA%\torlink\models\tinyasr`; audio is extracted and transcribed locally and never uploaded. Silero VAD is part of the TinyASR distribution (https://github.com/snakers4/silero-vad, MIT). TinyASR and its model files belong to their respective authors.

## Microsoft Edge WebView2 SDK

- Project: https://learn.microsoft.com/microsoft-edge/webview2/
- Package: Microsoft.Web.WebView2 1.0.4443.33 (NuGet)
- License: Microsoft WebView2 SDK license (see `native/webview2/LICENSE.txt` and `NOTICE.txt`)

`native/webview2/WebView2.h` and `WebView2LoaderStatic.lib` are vendored and statically linked into Torlink Desktop to host provider embeds inside the native window. The WebView2 Evergreen Runtime itself is provided by Windows/Microsoft Edge and is not redistributed with Torlink Desktop.

## TMDB, AniList, Wikidata and stream providers

The Stream workspace uses the public TMDB API with a user-supplied API key, poster/backdrop images from image.tmdb.org, and Wikidata SPARQL (for KinoHub's Kinopoisk ID lookup). Stream playback URLs point to third-party providers and open in the user's default browser. Torlink Desktop does not host or proxy any media and is not affiliated with TMDB or any provider.

## QR Code generator (Nayuki)

- Project: https://github.com/nayuki/QR-Code-generator
- Author: Project Nayuki
- License: MIT
- Vendored files: `native/qrcodegen.c`, `native/qrcodegen.h`

Used to generate the transient QR-pairing image shown in the Streamyfin server card in Settings.

## Blood

- Project: https://github.com/anomalyco/blood
- License: MIT

Built with Blood 0.0.27 (`pkg/ui`, `pkg/ui.app`, `pkg/ui.desktop`, `pkg/http`, `pkg/tls`, `pkg/image`). The 0.0.27 release notes mark Blood's crypto/TLS packages as early pre-alpha and unaudited.

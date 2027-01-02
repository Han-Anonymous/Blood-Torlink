# torlink TinyASR helper

Small Rust CLI wrapped around [TinyASR](https://github.com/dkaraush/tinyasr)
(Apache-2.0) and bundled mpv/FFmpeg for Torlink's offline subtitle generation.

The compiled executable lives at `tools/tinyasr.exe` and is bundled in dist,
the installer and as a GitHub release asset. It is built as a standalone
static-CRT release executable with no runtime DLL requirements.

## Commands

- `version` - reports the TinyASR library/model compatibility version (JSON).
- `extract --mpv <mpv.exe> --input <media> --out <wav> [--progress-file <path>]`
  extracts 16 kHz mono signed 16-bit WAV audio through mpv's PCM output.
- `detect --lid <tinylid.bin> --vad <silero_vad.onnx> --wav <wav> --candidates <csv> [--progress-file <path>]`
  estimates the spoken language with TinyLID/Silero VAD.
- `transcribe --model <model.tzf> --vad <silero_vad.onnx> --wav <wav> --lang <code> --out <srt> [--title <text>] [--threads <n>] [--progress-file <path>] [--cancel-file <path>]`
  runs TinyASR's full-context pass and writes sentence/clause-aware `.srt` cues.

All commands print a single JSON object to stdout (`{"ok":true,...}` or
`{"ok":false,"error":"..."}`) and exit non-zero on failure.

## Build

Requires a Rust toolchain and a Windows linker (MSVC Build Tools or
`lld-link`). The crate pins the TinyASR revision in `Cargo.toml`; keep
`Cargo.lock` with the source.

```powershell
cargo build --release --manifest-path tools\tinyasr-cli\Cargo.toml
Copy-Item tools\tinyasr-cli\target\release\torlink-tinyasr.exe tools\tinyasr.exe -Force
```

Set `CARGO_ENCODED_RUSTFLAGS` with `-C target-feature=+crt-static` when building
with a toolchain that otherwise links the dynamic MSVC runtime.

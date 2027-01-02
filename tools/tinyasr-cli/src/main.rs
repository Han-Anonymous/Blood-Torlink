//! Torlink TinyASR helper: extracts 16 kHz mono audio via bundled mpv,
//! optionally detects the spoken language with tinylid, transcribes with
//! tinyasr's chunked full-context pass and writes a clean SRT sidecar.

use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::Instant;

const SAMPLE_RATE: u32 = 16_000;

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let cmd = args.get(1).map(|s| s.as_str()).unwrap_or("");
    let result = match cmd {
        "version" | "--version" => Ok(format!("{{\"ok\":true,\"version\":{}}}", tinyasr::version())),
        "extract" => cmd_extract(&args),
        "detect" => cmd_detect(&args),
        "transcribe" => cmd_transcribe(&args),
        "help" | "--help" | "-h" | "" => {
            println!("torlink-tinyasr helper: version | extract | detect | transcribe");
            return;
        }
        _ => Err(format!("unknown command: {cmd}")),
    };
    match result {
        Ok(json) => println!("{json}"),
        Err(msg) => {
            println!("{{\"ok\":false,\"error\":\"{}\"}}", esc(&msg));
            std::process::exit(1);
        }
    }
}

fn esc(s: &str) -> String {
    let mut out = String::with_capacity(s.len() + 8);
    for ch in s.chars() {
        match ch {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if (c as u32) < 0x20 => out.push_str(&format!("\\u{:04x}", c as u32)),
            c => out.push(c),
        }
    }
    out
}

fn arg_val(args: &[String], flag: &str) -> Option<String> {
    let mut i = 1usize;
    while i + 1 < args.len() {
        if args[i] == flag {
            return Some(args[i + 1].clone());
        }
        i += 1;
    }
    None
}

fn arg_u64(args: &[String], flag: &str, fallback: u64) -> u64 {
    arg_val(args, flag)
        .and_then(|v| v.trim().parse::<u64>().ok())
        .unwrap_or(fallback)
}

fn write_progress(path: &Path, stage: &str, percent: u64, detail: &str) {
    let text = format!("{stage}\t{}\t{}\n", percent.min(100), detail.replace(['\t', '\r', '\n'], " "));
    let _ = fs::write(path, text);
}

// ---------------- WAV input ----------------

#[derive(Clone, Copy)]
struct WavInfo {
    format: u16,
    channels: u16,
    sample_rate: u32,
    bits: u16,
    block_align: u16,
    data_offset: u64,
    data_len: u64,
}

impl WavInfo {
    fn total_frames(&self) -> u64 {
        if self.block_align == 0 {
            0
        } else {
            self.data_len / self.block_align as u64
        }
    }
}

fn le16(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}

fn le32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

fn read_wav_info(file: &mut File) -> Result<WavInfo, String> {
    file.seek(SeekFrom::Start(0)).map_err(|e| e.to_string())?;
    let mut hdr = [0u8; 12];
    file.read_exact(&mut hdr).map_err(|_| "invalid WAV file (short header)".to_string())?;
    if &hdr[0..4] != b"RIFF" || &hdr[8..12] != b"WAVE" {
        return Err("invalid WAV file (missing RIFF/WAVE header)".to_string());
    }
    let mut format = 0u16;
    let mut channels = 0u16;
    let mut sample_rate = 0u32;
    let mut bits = 0u16;
    let mut block_align = 0u16;
    let mut data_offset = 0u64;
    let mut data_len = 0u64;
    let file_len = file.metadata().map(|m| m.len()).unwrap_or(0);
    loop {
        let mut ch = [0u8; 8];
        if file.read_exact(&mut ch).is_err() {
            break;
        }
        let id = &ch[0..4];
        let size = le32(&ch, 4) as u64;
        let pos = file.stream_position().map_err(|e| e.to_string())?;
        if id == b"fmt " {
            let want = size.min(64) as usize;
            let mut buf = vec![0u8; want];
            file.read_exact(&mut buf).map_err(|_| "invalid fmt chunk".to_string())?;
            if buf.len() < 16 {
                return Err("invalid WAV fmt chunk".to_string());
            }
            format = le16(&buf, 0);
            channels = le16(&buf, 2);
            sample_rate = le32(&buf, 4);
            block_align = le16(&buf, 12);
            bits = le16(&buf, 14);
            if format == 0xFFFE && buf.len() >= 40 {
                format = le16(&buf, 24);
            }
            let skip = size - want as u64;
            if skip > 0 {
                file.seek(SeekFrom::Current(skip as i64)).map_err(|e| e.to_string())?;
            }
        } else if id == b"data" {
            data_offset = pos;
            let available = file_len.saturating_sub(pos);
            data_len = if size == 0 || size > available { available } else { size };
            break;
        } else {
            let next = pos.saturating_add(size).saturating_add(size & 1);
            if next > file_len {
                break;
            }
            file.seek(SeekFrom::Start(next)).map_err(|e| e.to_string())?;
        }
        let next = pos.saturating_add(size).saturating_add(size & 1);
        if id == b"fmt " {
            let after_fmt = file.stream_position().unwrap_or(next);
            let target = pos.saturating_add(size).saturating_add(size & 1);
            if target > after_fmt {
                let _ = file.seek(SeekFrom::Start(target));
            }
        }
    }
    if channels == 0 || sample_rate == 0 || bits == 0 || block_align == 0 || data_len == 0 {
        return Err("WAV file has no usable audio data".to_string());
    }
    if format != 1 && format != 3 {
        return Err(format!("unsupported WAV format code {format}"));
    }
    Ok(WavInfo { format, channels, sample_rate, bits, block_align, data_offset, data_len })
}

struct WavReader {
    file: File,
    info: WavInfo,
    frames_left: u64,
}

impl WavReader {
    fn open(path: &Path) -> Result<Self, String> {
        let mut file = File::open(path).map_err(|_| format!("could not open audio file: {}", path.display()))?;
        let info = read_wav_info(&mut file)?;
        if info.sample_rate != SAMPLE_RATE {
            return Err(format!("expected 16 kHz audio, got {} Hz", info.sample_rate));
        }
        file.seek(SeekFrom::Start(info.data_offset)).map_err(|e| e.to_string())?;
        let frames = info.total_frames();
        Ok(Self { file, info, frames_left: frames })
    }

    fn total_frames(&self) -> u64 {
        self.info.total_frames()
    }

    fn seek_frame(&mut self, frame: u64) -> Result<(), String> {
        let total = self.info.total_frames();
        let f = frame.min(total);
        let off = self.info.data_offset + f * self.info.block_align as u64;
        self.file.seek(SeekFrom::Start(off)).map_err(|e| e.to_string())?;
        self.frames_left = total - f;
        Ok(())
    }

    fn next_frames(&mut self, max_frames: u64) -> Result<Option<Vec<f32>>, String> {
        if self.frames_left == 0 {
            return Ok(None);
        }
        let n = self.frames_left.min(max_frames);
        let bytes_len = (n * self.info.block_align as u64) as usize;
        let mut raw = vec![0u8; bytes_len];
        let mut got = 0usize;
        while got < bytes_len {
            match self.file.read(&mut raw[got..]) {
                Ok(0) => break,
                Ok(k) => got += k,
                Err(e) => return Err(format!("audio read failed: {e}")),
            }
        }
        let frame_bytes = self.info.block_align as usize;
        let frames = got / frame_bytes;
        if frames == 0 {
            self.frames_left = 0;
            return Ok(None);
        }
        self.frames_left -= frames as u64;
        let mut out = Vec::with_capacity(frames);
        let bytes_per_sample = (self.info.bits / 8).max(1) as usize;
        let channels = self.info.channels as usize;
        for f in 0..frames {
            let base = f * frame_bytes;
            let mut sum = 0.0f32;
            for c in 0..channels {
                let at = base + c * bytes_per_sample;
                if at + bytes_per_sample > got {
                    continue;
                }
                let v = if self.info.format == 3 {
                    if self.info.bits == 32 {
                        f32::from_le_bytes([raw[at], raw[at + 1], raw[at + 2], raw[at + 3]])
                    } else if self.info.bits == 64 {
                        let mut b = [0u8; 8];
                        b.copy_from_slice(&raw[at..at + 8]);
                        f64::from_le_bytes(b) as f32
                    } else {
                        0.0
                    }
                } else {
                    match self.info.bits {
                        8 => (raw[at] as f32 - 128.0) / 128.0,
                        16 => i16::from_le_bytes([raw[at], raw[at + 1]]) as f32 / 32768.0,
                        24 => {
                            let v = (raw[at] as i32)
                                | ((raw[at + 1] as i32) << 8)
                                | ((raw[at + 2] as i8 as i32) << 16);
                            v as f32 / 8_388_608.0
                        }
                        32 => i32::from_le_bytes([raw[at], raw[at + 1], raw[at + 2], raw[at + 3]]) as f32
                            / 2_147_483_648.0,
                        _ => 0.0,
                    }
                };
                sum += v;
            }
            let sample = (sum / channels as f32).clamp(-1.0, 1.0);
            out.push(if sample.is_finite() { sample } else { 0.0 });
        }
        Ok(Some(out))
    }
}

// ---------------- extract ----------------

fn cmd_extract(args: &[String]) -> Result<String, String> {
    let mpv = arg_val(args, "--mpv").ok_or("missing --mpv path")?;
    let input = arg_val(args, "--input").ok_or("missing --input media path")?;
    let out_s = arg_val(args, "--out").ok_or("missing --out wav path")?;
    let out_path = PathBuf::from(&out_s);
    let progress = arg_val(args, "--progress-file").map(PathBuf::from);
    if !Path::new(&input).is_file() {
        return Err("media file not found".to_string());
    }
    if !Path::new(&mpv).is_file() {
        return Err("bundled mpv.exe not found".to_string());
    }
    if let Some(p) = progress.as_ref() {
        write_progress(p, "extract", 2, "Extracting audio with bundled FFmpeg (mpv)...");
    }
    if let Some(parent) = out_path.parent() {
        let _ = fs::create_dir_all(parent);
    }
    let _ = fs::remove_file(&out_path);
    let file_arg = format!("--ao-pcm-file={}", out_path.display());
    let status = Command::new(&mpv)
        .arg("--no-config")
        .arg("--no-video")
        .arg("--no-terminal")
        .arg("--really-quiet")
        .arg("--ao=pcm")
        .arg(file_arg)
        .arg("--ao-pcm-waveheader=yes")
        .arg("--audio-format=s16")
        .arg("--audio-samplerate=16000")
        .arg("--audio-channels=mono")
        .arg(&input)
        .status()
        .map_err(|e| format!("could not start mpv audio extraction: {e}"))?;
    if !status.success() {
        return Err(format!("mpv audio extraction failed (exit {:?})", status.code()));
    }
    let reader = WavReader::open(&out_path)?;
    let frames = reader.total_frames();
    if frames < SAMPLE_RATE as u64 / 4 {
        return Err("media has no usable audio track".to_string());
    }
    if let Some(p) = progress.as_ref() {
        write_progress(p, "extract", 100, "Audio ready");
    }
    Ok(format!(
        "{{\"ok\":true,\"frames\":{frames},\"seconds\":{:.2}}}",
        frames as f64 / SAMPLE_RATE as f64
    ))
}

// ---------------- detect ----------------

fn cmd_detect(args: &[String]) -> Result<String, String> {
    let lid_path = arg_val(args, "--lid").ok_or("missing --lid model")?;
    let vad_path = arg_val(args, "--vad").ok_or("missing --vad model")?;
    let wav_s = arg_val(args, "--wav").ok_or("missing --wav file")?;
    let candidates_s = arg_val(args, "--candidates").unwrap_or_default();
    let progress = arg_val(args, "--progress-file").map(PathBuf::from);
    let threads = arg_u64(args, "--threads", 4) as usize;
    if let Some(p) = progress.as_ref() {
        write_progress(p, "detect", 5, "Detecting spoken language...");
    }
    let lid_bytes = fs::read(&lid_path).map_err(|_| "tinylid model not found".to_string())?;
    let vad_bytes = fs::read(&vad_path).map_err(|_| "Silero VAD model not found".to_string())?;
    let mut lid = tinyasr::lid::Model::from_bytes(&lid_bytes).map_err(|e| e.to_string())?;
    lid.set_vad(&vad_bytes).map_err(|e| e.to_string())?;
    lid.set_threads(threads.max(1));

    let candidates: Vec<&str> = candidates_s
        .split(',')
        .map(|s| s.trim())
        .filter(|s| !s.is_empty())
        .collect();
    if candidates.is_empty() {
        return Ok("{\"ok\":true,\"speech\":false,\"language\":\"\",\"p\":0}".to_string());
    }

    let mut reader = WavReader::open(Path::new(&wav_s))?;
    let total = reader.total_frames();
    let win_frames = (SAMPLE_RATE as u64 * 90).min(total.max(1));
    let starts: Vec<u64> = if total > win_frames * 2 + SAMPLE_RATE as u64 * 60 {
        vec![0, total / 3, (total * 2) / 3]
    } else {
        vec![0]
    };
    let mut best_lang = String::new();
    let mut best_p = 0.0f32;
    let mut any_speech = false;
    for (wi, start) in starts.iter().enumerate() {
        reader.seek_frame(*start)?;
        let mut audio: Vec<f32> = Vec::new();
        while audio.len() < win_frames as usize {
            let want = (win_frames as usize - audio.len()).min(160_000) as u64;
            match reader.next_frames(want)? {
                Some(chunk) => audio.extend_from_slice(&chunk),
                None => break,
            }
        }
        if audio.is_empty() {
            continue;
        }
        if let Some((lang, p)) = lid.detect(&audio, &candidates) {
            if p > best_p || best_lang.is_empty() {
                best_p = p;
                best_lang = lang;
            }
            if p >= 0.6 {
                any_speech = true;
            }
        }
        if let Some(prog) = progress.as_ref() {
            let pct = 10 + ((wi + 1) as u64 * 80 / starts.len() as u64);
            write_progress(prog, "detect", pct, "Detecting spoken language...");
        }
    }
    if best_lang.is_empty() {
        return Ok("{\"ok\":true,\"speech\":false,\"language\":\"\",\"p\":0}".to_string());
    }
    if let Some(p) = progress.as_ref() {
        write_progress(p, "detect", 100, "Language detection complete");
    }
    Ok(format!(
        "{{\"ok\":true,\"speech\":{},\"language\":\"{}\",\"p\":{:.3}}}",
        if any_speech || best_p >= 0.05 { "true" } else { "false" },
        esc(&best_lang),
        best_p
    ))
}

// ---------------- transcribe + SRT ----------------

#[derive(Clone)]
struct Cue {
    start: f32,
    end: f32,
    text: String,
}

fn char_count(s: &str) -> usize {
    s.chars().count()
}

fn join_word_line(cur: &mut String, text: &str, join: bool) {
    let t = text.trim();
    if t.is_empty() {
        return;
    }
    if cur.is_empty() {
        cur.push_str(t);
    } else if join {
        cur.push_str(t);
    } else {
        if !cur.ends_with(' ') {
            cur.push(' ');
        }
        cur.push_str(t);
    }
}

fn wrap_two_lines(text: &str, max_chars: usize) -> String {
    let t = text.trim();
    if char_count(t) <= max_chars {
        return t.to_string();
    }
    // Prefer a space break for spaced scripts, then fall back to a char boundary (CJK).
    let mut split_byte = None;
    let mut count = 0usize;
    for (idx, ch) in t.char_indices() {
        if count >= max_chars {
            split_byte = Some(idx);
            break;
        }
        if ch == ' ' && count >= max_chars / 2 {
            split_byte = Some(idx);
        }
        count += 1;
    }
    let mut at = split_byte.unwrap_or(t.len());
    // If we stopped at whitespace or mid-word, back up to a nearby space when helpful.
    if at < t.len() && at > 0 {
        if let Some(space_rel) = t[..at].rfind(' ') {
            if char_count(&t[..space_rel]) >= max_chars / 2 {
                at = space_rel;
            }
        }
    }
    let mut left = t[..at].trim_end().to_string();
    let mut right = t[at..].trim_start().to_string();
    if left.is_empty() {
        left = t.to_string();
        right.clear();
    }
    if right.is_empty() {
        left
    } else {
        format!("{left}\n{right}")
    }
}

fn push_cue(cues: &mut Vec<Cue>, text: String, start: f32, end: f32) {
    let t = text.trim().to_string();
    if t.is_empty() {
        return;
    }
    let s = if start.is_finite() { start.max(0.0) } else { 0.0 };
    let mut e = if end.is_finite() { end.max(s) } else { s + 0.5 };
    if e < s + 0.5 {
        e = s + 0.5;
    }
    cues.push(Cue { start: s, end: e, text: t });
}

fn last_significant_char(text: &str) -> Option<char> {
    let t = text
        .trim()
        .trim_end_matches(|c| matches!(c, '"' | '\'' | ')' | ']' | '}' | '”' | '’' | '»'));
    t.chars().last()
}

fn ends_hard(text: &str) -> bool {
    matches!(
        last_significant_char(text),
        Some('.' | '!' | '?' | '…' | '。' | '！' | '？' | '؟' | '۔')
    )
}

fn ends_soft(text: &str) -> bool {
    matches!(last_significant_char(text), Some(',' | ';' | ':' | '،' | '؛'))
}

fn words_text(words: &[tinyasr::Word]) -> String {
    let mut s = String::new();
    for w in words {
        join_word_line(&mut s, w.text.trim(), w.join);
    }
    s
}

fn word_bounds(w: &tinyasr::Word, fallback: f32) -> (f32, f32) {
    let ws = if w.start.is_finite() { w.start.max(0.0) } else { fallback };
    let mut we = if w.end.is_finite() { w.end.max(ws) } else { ws + 0.2 };
    if we <= ws {
        we = ws + 0.2;
    }
    (ws, we)
}

fn build_cues(pieces: &[Vec<tinyasr::Word>]) -> Vec<Cue> {
    let mut cues: Vec<Cue> = Vec::new();
    for piece in pieces {
        // Split the recognised piece into sentences at sentence-ending punctuation.
        let mut sentences: Vec<Vec<tinyasr::Word>> = Vec::new();
        let mut cur_sent: Vec<tinyasr::Word> = Vec::new();
        for w in piece {
            let text = w.text.trim();
            if text.is_empty() {
                continue;
            }
            cur_sent.push(w.clone());
            if ends_hard(text) {
                sentences.push(std::mem::take(&mut cur_sent));
            }
        }
        if !cur_sent.is_empty() {
            sentences.push(cur_sent);
        }

        for sentence in sentences {
            let max_chars = if sentence.iter().any(|w| w.join) { 48usize } else { 84usize };
            // Soft clauses split after commas/semicolons so long sentences break at punctuation.
            let mut clauses: Vec<Vec<tinyasr::Word>> = Vec::new();
            let mut cur_clause: Vec<tinyasr::Word> = Vec::new();
            for w in sentence {
                let soft = ends_soft(w.text.trim());
                cur_clause.push(w);
                if soft {
                    clauses.push(std::mem::take(&mut cur_clause));
                }
            }
            if !cur_clause.is_empty() {
                clauses.push(cur_clause);
            }

            let mut cur_text = String::new();
            let mut cur_chars = 0usize;
            let mut start = 0.0f32;
            let mut end = 0.0f32;
            let mut count = 0usize;

            for clause in clauses {
                let ctext = words_text(&clause);
                let cchars = char_count(&ctext);
                let mut cstart = end;
                let mut cend = end;
                for (wi, w) in clause.iter().enumerate() {
                    let (ws, we) = word_bounds(w, end);
                    if wi == 0 {
                        cstart = ws;
                        cend = we;
                    } else if we > cend {
                        cend = we;
                    }
                }
                let too_big = cchars > max_chars || (cend - cstart) > 7.0;
                if !too_big {
                    let next_chars = if count == 0 { cchars } else { cur_chars + 1 + cchars };
                    if count > 0 && (next_chars > max_chars || cend - start > 7.0) {
                        push_cue(&mut cues, std::mem::take(&mut cur_text), start, end);
                        count = 0;
                    }
                    if count == 0 {
                        start = cstart;
                        end = cend;
                    } else if cend > end {
                        end = cend;
                    }
                    for w in &clause {
                        join_word_line(&mut cur_text, w.text.trim(), w.join);
                    }
                    cur_chars = char_count(&cur_text);
                    count += clause.len();
                } else {
                    if count > 0 {
                        push_cue(&mut cues, std::mem::take(&mut cur_text), start, end);
                        count = 0;
                    }
                    let mut chunk_text = String::new();
                    let mut chunk_start = 0.0f32;
                    let mut chunk_end = 0.0f32;
                    let mut chunk_count = 0usize;
                    for w in clause {
                        let text = w.text.trim();
                        let (ws, we) = word_bounds(&w, chunk_end);
                        let add = if w.join { char_count(text) } else { char_count(text) + 1 };
                        if chunk_count > 0 {
                            let next_chars = char_count(&chunk_text) + add;
                            if next_chars > max_chars || (we - chunk_start) > 7.0 {
                                push_cue(&mut cues, std::mem::take(&mut chunk_text), chunk_start, chunk_end);
                                chunk_count = 0;
                            }
                        }
                        if chunk_count == 0 {
                            chunk_start = ws;
                            chunk_end = we;
                        } else if we > chunk_end {
                            chunk_end = we;
                        }
                        join_word_line(&mut chunk_text, text, w.join);
                        chunk_count += 1;
                    }
                    if chunk_count > 0 {
                        push_cue(&mut cues, std::mem::take(&mut chunk_text), chunk_start, chunk_end);
                    }
                }
            }
            if count > 0 {
                push_cue(&mut cues, std::mem::take(&mut cur_text), start, end);
            }
        }
    }
    // Keep cues monotonic and non-overlapping.
    for i in 1..cues.len() {
        let prev_end = cues[i - 1].end;
        if cues[i].start < prev_end + 0.02 {
            let shift = prev_end + 0.02 - cues[i].start;
            cues[i].start += shift;
            cues[i].end += shift;
        }
    }
    cues
}

fn srt_time(sec: f32) -> String {
    let total_ms = if sec.is_finite() && sec > 0.0 {
        (sec as f64 * 1000.0).round() as u64
    } else {
        0
    };
    let ms = total_ms % 1000;
    let total_s = total_ms / 1000;
    let s = total_s % 60;
    let m = (total_s / 60) % 60;
    let h = total_s / 3600;
    format!("{h:02}:{m:02}:{s:02},{ms:03}")
}

fn fmt_srt(cues: &[Cue]) -> String {
    let mut out = String::new();
    for (i, cue) in cues.iter().enumerate() {
        let text = wrap_two_lines(&cue.text, 42);
        out.push_str(&format!("{}\n{} --> {}\n{}\n\n", i + 1, srt_time(cue.start), srt_time(cue.end), text));
    }
    out
}

fn cmd_transcribe(args: &[String]) -> Result<String, String> {
    let model_path = arg_val(args, "--model").ok_or("missing --model path")?;
    let vad_path = arg_val(args, "--vad").ok_or("missing --vad path")?;
    let wav_s = arg_val(args, "--wav").ok_or("missing --wav path")?;
    let lang = arg_val(args, "--lang").ok_or("missing --lang code")?;
    let out_s = arg_val(args, "--out").ok_or("missing --out srt path")?;
    let title = arg_val(args, "--title").unwrap_or_default();
    let para = arg_val(args, "--para");
    let beam = arg_u64(args, "--beam", 4) as usize;
    let threads = arg_u64(args, "--threads", 4) as usize;
    let progress = arg_val(args, "--progress-file").map(PathBuf::from);
    let cancel_path = arg_val(args, "--cancel-file").map(PathBuf::from);
    if let Some(cp) = cancel_path.as_ref() {
        if cp.exists() {
            return Err("TinyASR generation cancelled".to_string());
        }
    }

    if let Some(p) = progress.as_ref() {
        write_progress(p, "transcribe", 1, "Loading TinyASR model...");
    }
    let mut models = tinyasr::Models::load_file(&model_path, &vad_path).map_err(|e| format!("TinyASR model load failed: {e}"))?;
    models.set_threads(threads.max(1));
    if let Some(pp) = para.as_ref() {
        let _ = models.set_para_file(Some(Path::new(pp)));
    }
    let mut tr = tinyasr::Transcription::new(&models, &lang, beam).map_err(|e| e.to_string())?;
    let chosen_lang = tr.lang().to_string();
    let title_trim = title.trim();
    if !title_trim.is_empty() {
        tr.set_context(&[(title_trim, 2.0)], 0.0);
    }

    let mut reader = WavReader::open(Path::new(&wav_s))?;
    let total_frames = reader.total_frames();
    let total_secs = total_frames as f32 / SAMPLE_RATE as f32;
    let mut pieces: Vec<Vec<tinyasr::Word>> = Vec::new();
    let mut word_count = 0usize;
    let mut frames_done: u64 = 0;
    let mut last_pct = 0u64;
    let mut last_prog = Instant::now();
    let chunk_frames = SAMPLE_RATE as u64 * 8;

    while let Some(chunk) = reader.next_frames(chunk_frames)? {
        if let Some(cp) = cancel_path.as_ref() {
            if cp.exists() {
                return Err("TinyASR generation cancelled".to_string());
            }
        }
        frames_done += chunk.len() as u64;
        tr.push(&chunk);
        while let Some(piece) = tr.next() {
            word_count += piece.len();
            pieces.push(piece);
        }
        let audio_pct = if total_frames > 0 {
            ((frames_done.min(total_frames) * 100) / total_frames).min(99)
        } else {
            0
        };
        let decoded_secs = tr.position().max(0.0);
        let decoded_pct = if total_secs > 0.1 {
            ((decoded_secs / total_secs) * 100.0).clamp(0.0, 99.0) as u64
        } else {
            0
        };
        let pct = audio_pct.min(decoded_pct.max(audio_pct.saturating_sub(15)));
        if pct > last_pct || last_prog.elapsed().as_millis() >= 800 {
            last_pct = pct;
            last_prog = Instant::now();
            if let Some(p) = progress.as_ref() {
                write_progress(p, "transcribe", pct, "Transcribing speech locally with TinyASR...");
            }
        }
    }
    tr.finish();
    while let Some(piece) = tr.next() {
        word_count += piece.len();
        pieces.push(piece);
    }
    if let Some(p) = progress.as_ref() {
        write_progress(p, "transcribe", 96, "Building subtitle cues...");
    }
    if word_count == 0 {
        return Err("TinyASR heard no speech in this media".to_string());
    }
    let cues = build_cues(&pieces);
    if cues.is_empty() {
        return Err("TinyASR produced no subtitle cues".to_string());
    }
    let srt = fmt_srt(&cues);
    let out_path = PathBuf::from(&out_s);
    if let Some(parent) = out_path.parent() {
        fs::create_dir_all(parent).map_err(|e| format!("could not create subtitle folder: {e}"))?;
    }
    let tmp = out_path.with_extension(format!("srt.tmp{}", std::process::id()));
    {
        let mut f = File::create(&tmp).map_err(|e| format!("could not write subtitle file: {e}"))?;
        f.write_all(srt.as_bytes()).map_err(|e| format!("could not write subtitle file: {e}"))?;
        f.flush().ok();
    }
    if out_path.exists() {
        let _ = fs::remove_file(&out_path);
    }
    fs::rename(&tmp, &out_path).map_err(|e| format!("could not finalize subtitle file: {e}"))?;
    if let Some(p) = progress.as_ref() {
        write_progress(p, "transcribe", 100, "Subtitles saved");
    }
    Ok(format!(
        "{{\"ok\":true,\"language\":\"{}\",\"cues\":{},\"words\":{},\"duration\":{:.2},\"outPath\":\"{}\"}}",
        esc(&chosen_lang),
        cues.len(),
        word_count,
        total_secs,
        esc(&out_s)
    ))
}


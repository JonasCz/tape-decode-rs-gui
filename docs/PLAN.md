# tape-decode-rs-gui — Design & Implementation Plan

Status: **approved for implementation** (decisions recorded in §10). Revision 2.

A cross-platform Qt 6 desktop application that opens an analog-tape **RF
capture** directly, previews it decoded (seekable, frame-accurate), plays a
same-clock **sidecar audio** file in sync, lets the user set in/out points on
an RF-domain timeline, and **exports the selected region straight to a video
file in one streaming, in-process pipeline** — no intermediate `.tbc` on disk.

Building blocks:

- [namazso/tape-decode-rs](https://github.com/namazso/tape-decode-rs) — RF → TBC
  fields + per-field metadata (Rust, GPL-3).
- [harrypm/tbc-tools](https://github.com/harrypm/tbc-tools) — chroma decoders,
  dropout correction, scopes, metadata model, export profiles (C++/Qt 6 +
  Python, GPL-3; vendored AutoAudioAlign is BSD-3).

The result is GPL-3.0-or-later.

---

## 1. Requirements (as agreed)

| # | Requirement | Notes |
|---|---|---|
| R1 | Cross-platform Qt 6 (Windows, macOS, Linux; x86-64 + arm64) | Same toolkit as tbc-analyse |
| R2 | Open every RF input tape-decode accepts: `u8`, `s8`, `s16le`, `u16le`, `f32le`, `flac` | Plus the MISRC FLAC header convention (§2.3) |
| R3 | Sidecar audio (same clock as RF) played in sync, aligned on the fly | AutoAudioAlign semantics, live |
| R4 | Left panel: all tape-decode settings + all export settings that matter, with linked settings | e.g. luma-only ↔ luma-only |
| R5 | Centre: video preview with display modes (luma only, chroma, split fields, …) | |
| R6 | Right: video waveform monitor (first), line scope, vectorscope | Simple audio waveform too (R14) |
| R7 | Bottom: timeline over the **RF file** with seek and in/out points | Seeking must be fast |
| R8 | Export the in/out region to video, in-process, streaming, with dropout correction | Dropout corrector pluggable |
| R9 | Playback may be slower than real time; audio mutes when behind; "preview N seconds" | Adaptive pre-roll |
| R10 | Handle "no valid fields here" gracefully | e.g. no sync at start of capture |
| R11 | Easy to keep up with upstream tape-decode-rs | Minimal or no fork. **No upstreaming for now**: every divergence is documented (§9). |
| R12 | Export range trims **audio and video identically** | No "short video with the whole input audio" |
| R13 | GitHub Actions build + packaging for all three platforms | Windows NSIS `.exe`, macOS `.pkg`, Ubuntu `.deb`; dependencies bundled (§11) |
| L1 | Later: on-the-fly HiFi decode from HiFi RF | Keep the architecture open for it |
| R14 | Simple audio waveform panel in v1 | Richer audio views later |

Explicitly **not** required: real-time full-quality playback; bit-exact match
between preview and export.

---

## 2. Findings that shape the design

### 2.1 tape-decode is a push decoder that can start anywhere

`Decoder::new(spec, start_sample)` plus
`decode(window: &[f32], window_start, final_chunk) -> (consumed_until, Vec<WriteableField>)`
(`crates/tape-decode/src/decode/mod.rs:1216-1260`).

- It is resumable mid-field, and the caller owns all I/O.
- A decoder started mid-file locks on within one field. The CLI's
  multithreaded mode relies on this: it starts workers `distance_size` fields
  apart and stitches them once outputs converge
  (`crates/tape-decode-cli/src/decode.rs:110-130`).
- Each field carries `fileLoc` (its start sample in the RF), `isFirstField`,
  `syncConf`, dropouts, VITS metrics and `decodeFaults`.
- That is exactly what is needed for seeking, the timeline mapping and audio
  alignment.

**Not in the library crate (CLI-only today):**

- input readers (raw formats + FLAC with seeking), in `reader.rs` and `flac.rs`
- profile JSON resolution (52 embedded profiles), in `profiles/`
- `DecodeRequest` construction from options, in `cli.rs:383-590`
- `.tbc.json` metadata types, in `metadata.rs`
- the multithreaded stitcher, in `decode.rs`

There is **no C ABI**. The README mentions a cdylib, but no `extern "C"` code
exists.

### 2.2 Measured on the sample capture

Sample: MISRC, PAL VHS SP, 75 s, 40 MSps 12-bit FLAC. The host was a
4-vCPU cloud container, so a desktop will be faster.

| Measurement | Result |
|---|---|
| Serial decode, luma + chroma | **7.9 fields/s** (~0.16× real time) |
| Multithreaded decode (`--mt-threads 4`, distance 30) | **20–26 fields/s** (~0.4–0.5× real time) |
| Cold start at an arbitrary offset → first field out | **≈0.2 s**, spec construction included |
| First field after a cold start | Valid (syncConf 45, normal bPSNR) |

Conclusions:

- Seeking is fast enough for interactive scrubbing if each seek starts a fresh
  decoder.
- Real-time playback on a typical 8–16-core desktop is borderline. Design for
  "slower than real time" with adaptive pre-roll (R9).

### 2.3 MISRC FLAC headers (convention, not a bug)

MISRC uses FLAC as a general-purpose waveform compressor. FLAC cannot store
RF-rate sample rates, so MISRC writes `STREAMINFO` with the sample rate **and**
the total sample count both divided by 1000: rate 40000, total 3,009,413.
The header is self-consistent: its duration, 3,009,413 / 40000 = 75.2 s, is
the true duration. The SEEKTABLE carries real sample numbers.

tape-decode itself takes `STREAMINFO.total_samples` literally as the RF
sample count, so `--offset` past sample 3,009,413 yields 0 fields on such
files (measured).

**Handling (exact, by decision; revised 2026-12 after the ratio rule silently
turned a 0.4 s tbc-tools clip into 6.5 min):**

- Accept exactly two shapes: an ordinary FLAC (header rate = RF rate, real
  total) or what MISRC-GUI writes (header rate = RF rate / 1000; finalized
  files carry `RF_TOTAL_SAMPLES`/`RF_SAMPLE_RATE` tags and a header total of
  round(N / 1000); untagged files keep the real count). Details:
  docs/usage.md "FLAC captures".
- The RF length is the real sample count read from the last frame header;
  every stated count and rate is checked against it and the chosen RF rate.
- Anything else is an error naming the mismatch. No guessing.
- It does not stop at the header frame count when reading.

This lives in our copy of the reader (§9, D1).

### 2.4 tbc-tools pieces we can reuse

| Piece | Location | Reuse plan |
|---|---|---|
| Chroma decoders (PAL 2D/3D Transform, NTSC 1D/2D/3D comb, NN 3D, SECAM, mono) | `src/tbc-chroma-decoder` (~8.7 k LOC) | **Link as a library.** `DecoderThread::decodeFrames(const QVector<SourceField>&, start, end, QVector<ComponentFrame>&)` takes in-memory fields. Build `SourceField`s ourselves and skip `SourceField::loadFields(SourceVideo&…)`. |
| Metadata model `TbcMetaData` (VideoParameters, Field, dropouts) | `src/library/tbc` | Reuse as the in-memory metadata type. Add an append-field API. |
| Dropout correction | `src/tbc-dropout-correct` (~1.5 k LOC) | `DropOutCorrect::correctField(...)` holds the algorithm. It is wrapped in a QThread and a file-reading `CorrectorPool`. **Extract it** behind our own `DropoutCorrector` interface. |
| Scopes: line oscilloscope, waveform monitor, vectorscope | `src/tbc-analyse/*dialog*`, `src/library/analysis` | Re-host the widgets (not the dialogs) in dock panels. Feed them from our frame model instead of `TbcSource`. |
| Timeline slider with markers | `tbc-analyse/timelinemarkerslider.*` | Small. Re-write on the same idea, in the RF sample domain. |
| Export profiles (codecs, containers, pixel formats, ffmpeg args) | `src/tbc-video-export` (Python) | Run `tbc-video-export --dump-default-config` to get JSON. Ship that JSON and **re-implement the ffmpeg-argument builder in C++**. |
| AutoAudioAlign algorithm | `src/audio-align/vendor/.../ProjectionMisc.cs`, `LinearStreamProjection.cs` | ~200 lines of logic. **Re-implement** (§4.6). |

**Not reused:**

- `MainWindow` (8.9 k lines), `TbcSource` (2.9 k), `ExportDialog` (6.3 k):
  they assume a finished file and a closed, fixed-length timeline.
- `SourceVideo` (QFile-backed; `qFatal` on an out-of-range read).

### 2.5 AutoAudioAlign is simple and works live

AAA uses no correlation. Given that audio and RF share a clock and audio
sample 0 = RF sample 0, it:

1. Splits the field list into gap-free sections. A section breaks where a
   field-to-field `fileLoc` delta is outside ±⅓ of the nominal field length.
2. Fits a linear map *output audio sample ↔ input audio sample* per section.
3. Resamples nearest-neighbour, skipping the audio of dropped fields.

Live, each decoded field's `fileLoc` directly gives its audio span:
`[fileLoc_n, fileLoc_{n+1}) × audio_rate / rf_rate`. On the sample capture
that ratio is 78125 / 40 000 000 = 1/512, an exact integer ratio.

### 2.6 tbc-video-export cannot stream as-is

- It needs an on-disk `.tbc` and the **complete** JSON (total field count)
  before starting.
- tbc-dropout-correct only reads by path.
- tbc-chroma-decoder accepts stdin, but still needs the full JSON.

So we replace the orchestration and keep the algorithms (§4.8).

---

## 3. Architecture

```
┌──────────────────────────── Qt 6 application (C++17) ─────────────────────────────┐
│                                                                                     │
│  Settings panel ── SettingsModel (schema-driven, links) ──┐                         │
│                                                                ▼                    │
│  Timeline (RF samples) ◄── FieldIndex (sparse, grows) ◄── PreviewEngine ──► FrameCache│
│        ▲    in/out, coverage, "no fields" ranges            │  (seek, play,         │   │
│        │                                                    │   pre-roll)           ▼   │
│  Transport/playback clock ─────► AudioEngine (QAudioSink) ◄─┘            ChromaStage (tbc-chroma)
│                                     ▲  sidecar reader + live AAA map          │      │
│                                     │                                         ▼      │
│                              (later: HiFiStage)                Preview view + Scopes docks│
│                                                                                     │
│  ExportJob (QThread): RF reader → td decode (MT) → dropout corrector → chroma →      │
│                       y4m ─► ffmpeg (subprocess) ◄─ aligned audio (pipe)            │
└─────────────────────────────────────────┬───────────────────────────────────────────┘
                                          │ C ABI (cbindgen header), Corrosion/CMake
┌─────────────────────────────────────────▼───────────────────────────────────────────┐
│ Rust: `tdgui-core` staticlib                                                          │
│   • rf_source   – raw + FLAC readers, seek, MISRC header fix                            │
│   • profiles    – resolve profile + options → DecodeRequest → DecoderSpec               │
│   • session     – seekable decode sessions, warm-up, multithread stitch for export     │
│   • ffi         – opaque handles, field buffers, metadata structs, progress/cancel     │
│   depends on: tape-decode (git dependency, pinned rev, unmodified)                     │
└──────────────────────────────────────────────────────────────────────────────────────┘
```

### 3.1 Repository layout

```
tape-decode-rs-gui/
  CMakeLists.txt                 # top level; Corrosion imports the Rust crate
  rust/tdgui-core/               # our Rust crate (staticlib + rlib), cbindgen header
  third_party/
    tape-decode-rs/              # git submodule, pinned, unmodified (or Cargo git dep)
    tbc-tools/                   # git submodule, pinned; we build selected libs only
  src/
    app/        main window, docking, actions, project file
    engine/     PreviewEngine, FieldIndex, FrameCache, ExportJob
    stages/     ChromaStage, DropoutCorrector (+ impls), Y4mWriter, FfmpegSink
    audio/      SidecarReader, AlignMap, AudioEngine, (later) HiFiStage
    settings/   schema (JSON), SettingsModel, panel widgets, link rules
    widgets/    VideoView, Timeline, scope adapters
  resources/export-profiles.json # from tbc-video-export --dump-default-config
  docs/
```

### 3.2 Keeping up with upstream (R11)

**Decision:** we do not upstream changes for now. Instead, divergences are
minimised, isolated and documented, so that bumping either upstream is a
mechanical task.

- **Pinned submodules, never edited in place.**
  - `third_party/tape-decode-rs` is consumed as the unmodified `tape-decode`
    library crate (path dependency into the submodule).
  - `third_party/tbc-tools` is compiled from our own CMake source lists.
  - A bump is `git -C third_party/<x> checkout <rev>`, then the update
    procedure in `docs/UPSTREAM.md`.
- **Copied code is quarantined.** CLI-only pieces of tape-decode-rs we need
  (`reader.rs`, `flac.rs`, `profiles/` + its JSON, the request-building part
  of `cli.rs`, `metadata.rs`, the MT stitcher in `decode.rs`) are copied into
  `rust/tdgui-core/src/upstream/`.
  - Each file starts with a provenance header: upstream path, upstream
    commit, list of local changes.
  - Local changes are kept to the minimum and marked `// LOCAL:`.
  - `scripts/upstream-diff.sh` diffs every copied file against the pinned
    submodule, so a bump shows exactly what changed upstream and what we
    changed.
  - The profile JSON files are read straight from the submodule at build
    time (`include_str!`), not copied.
- **tbc-tools: adapt, don't patch.** Where possible we subclass or wrap:
  - build `SourceField`s ourselves
  - keep our own metadata store that fills `TbcMetaData::Field`/
    `VideoParameters` values

  Where a source change is unavoidable (e.g. making
  `DropOutCorrect::correctField` callable without its QThread/`CorrectorPool`),
  the changed file is copied to `src/thirdparty_patched/tbc-tools/` with the
  same provenance header and `// LOCAL:` markers. It is listed in
  `docs/UPSTREAM.md`, and `scripts/upstream-diff.sh` covers it too.
- **`docs/UPSTREAM.md`** is the divergence log. It is kept current with every
  change and holds:
  - pinned revisions
  - every copied or patched file and why
  - API surfaces we depend on (`Decoder::new/decode`, `WriteableField`,
    `DecodeRequest`, `DecoderSpec`, chroma `Decoder`/`DecoderThread`,
    `SourceField`, `ComponentFrame`, `TbcMetaData`)
  - a step-by-step bump procedure, with the golden tests (§7) as the
    acceptance gate
- `DecodeRequest` and profile changes upstream surface as compile errors in
  the request builder. The settings panel is generated from a schema (§4.7),
  so a new upstream option is one schema entry.

### 3.3 Rust ↔ C++ boundary

Plain C ABI generated with **cbindgen**, wrapped in a thin C++ RAII layer.
This is chosen over `cxx` because it keeps the Rust side toolkit-agnostic and
works with any compiler. It is built by **Corrosion** inside CMake.

```c
td_source*  td_source_open(const char* path, td_input_format fmt, double rf_hz, td_error*);
uint64_t    td_source_len_samples(const td_source*);      // 0 = unknown

td_spec*    td_spec_new(const char* profile_name_or_path, const td_options_json*, td_error*);
td_meta     td_spec_video_params(const td_spec*);         // field w/h, IRE levels, system, fsc…

td_session* td_session_open(td_source*, td_spec*, uint64_t start_sample);
// decode until `max_fields` produced or `until_sample` passed; cancellable
int         td_session_next(td_session*, td_field** out, int max_fields, const td_cancel*);
uint64_t    td_session_position(const td_session*);       // current RF sample

// field accessors: luma u16[], chroma u16[] (or null), info (fileLoc, isFirst, syncConf,
// dropouts…), all owned by td_field; td_field_free()

td_export*  td_export_open(td_source*, td_spec*, uint64_t in_sample, uint64_t out_sample,
                           int threads, int distance);    // MT stitched, deterministic
int         td_export_next(td_export*, td_field** out, int max, const td_cancel*);
```

Options cross as a JSON string, deserialised into a serde struct mirroring the
CLI flags. That keeps the ABI stable when upstream adds options.

---

## 4. Components

### 4.1 RF input (`rf_source`)

- **Formats:** `u8`, `s8`, `s16le`, `u16le`, `f32le` (raw: format + rate come
  from the dialog), and `flac`.
- **Auto-detect from the file name:** MISRC/cxadc conventions
  (`_40msps`, `12-bit`, `.u8`, `.s16`…). The user can override.
- **FLAC:**
  - The RF rate comes from the user/profile.
  - The RF sample count is `header_total × rf_rate / header_rate` (§2.3).
    That is identity for ordinary FLACs and ×1000 for MISRC.
  - Files are assumed correct; no further heuristics (D1).
- **Length:**
  - Raw formats: file size / sample width.
  - FLAC: scaled header total.
  - Used to size the timeline (R7).
- **Seeking:** sample-accurate. FLAC seeks via the seek table, then decodes
  forward up to one block (≤ 4096 samples).
- **Thread safety:** one reader per session, because sessions run
  concurrently.

### 4.2 Preview engine (seek, play, pre-roll)

**Seek** to RF sample *s*:

1. Cancel in-flight work for the old position.
2. Open a session at `s - warmup`, where `warmup` ≈ 2 fields of samples.
3. Decode until the first field whose `fileLoc ≥ s`, discard earlier fields,
   and display it. Expected cost: ~0.2–0.4 s on the sample.
4. While idle, keep decoding forward into the `FrameCache` (a ring of N
   decoded + chroma-decoded frames) so stepping forward is instant.
5. **Step back:** if the previous frame is not cached, seek to
   `fileLoc(prev) - warmup`. Backward scrubbing shows the latest request and
   coalesces intermediate ones.

**Snapping:** the timeline is in RF samples; the displayed frame is the one
whose span contains the playhead. The UI shows both RF time (`hh:mm:ss.ms`,
sample count) and decoded frame number relative to the in-point.

**Playback (R9).** A producer pool decodes ahead.

- *Preview*: up to `T` worker sessions, each started at a staggered offset as
  in the CLI's multithreaded mode, or one serial session if that keeps up.
  Exact stitching is not required here.
- Measured throughput *r* (frames/s) and target rate *R* (25 or 29.97) give
  the pre-roll. For a "Preview *N* seconds" request, start playback once
  `buffered ≥ N·R·(1 − r/R)` frames. The buffer then never underruns before
  the *N* seconds finish.
  - The estimate *r* is an exponential moving average, updated live.
  - The progress ring on the play button shows "starting in ~x s".
- **Plain Play** (open-ended):
  - If `r ≥ R`, play in real time with audio.
  - Otherwise choose a mode in the transport:
    - **slow-motion** (no audio, or pitch-preserved time-stretch later)
    - **drop frames** (real-time audio, video shows the latest decoded frame)
    - **buffer then play** (as above)
- **Quality knobs** for faster preview, shown as a "Preview quality" setting,
  never applied to export:
  - luma-only
  - chroma decoder 2D instead of 3D
  - every other field (field view)

**No valid fields (R10).** A session can run a long way without emitting a
field: no sync at the start of a capture, blank tape. Upstream then free-runs
after it has seen fields once.

- If the session consumes more than *K* fields' worth of samples with no
  output, the view shows an overlay: *"No valid fields found at 00:01:23.456
  in capture.flac — searching…"*, then *"…until 00:02:10.000"* once fields
  resume.
- `FieldIndex` records such spans as **no-signal ranges**. They are drawn
  hatched on the timeline, and the export can skip them or fill them with
  black.
- Free-running output (fields present but `syncConf` low or `decodeFaults`
  set) is shown with a warning badge and a coloured band on the timeline
  coverage strip.

### 4.3 FieldIndex and timeline

- `FieldIndex` is a sparse, growing map *RF sample → field*:
  `{fileLoc, isFirstField, syncConf, faults, dropoutCount, bPSNR}`. It is
  filled by every session (preview and background).
- **Background indexer (optional, low priority):** a session that sweeps the
  whole file at reduced cost to complete the index and coverage strip.
  - It uses only free cores and pauses during export.
  - It feeds the SNR/dropout graph on the timeline, in the same spirit as
    tbc-analyse's graphs.
  - It is opt-in, because a full pass costs as much as a full decode.
- **The timeline widget shows:**
  - RF-domain ruler
  - playhead
  - in/out handles
  - user markers / chapters
  - coverage strip: decoded / not yet / no-signal / faulty
  - optional quality graph
- **In/out points** are stored as RF samples. At export time:
  - The in-point snaps to the first **first-field** at or after `in`.
  - The out-point snaps to the last complete frame before `out`.

### 4.4 Preview rendering and display modes (R5)

`ChromaStage` builds `SourceField`s from `td_field` buffers plus a
`TbcMetaData::Field` synthesised from the field info. It runs the selected
tbc-chroma decoder, honouring its `getLookBehind()`/`getLookAhead()` by
holding a few extra frames in the `FrameCache`. Output: `ComponentFrame`
(Y/U/V), then RGB for display.

**Modes** (as in tbc-analyse):

- **Picture:** frame (woven), split fields, single field, stretched field
- **Source:** composite/luma only, chroma only, luma + chroma
- **Range:** active area only, full 4fsc frame including blanking/VBI
- **Overlays:**
  - dropouts (from RF dropout detection)
  - active-area guides
  - aspect-ratio correction
  - zoom/pan
- **Chroma decoder config:** decoder choice, chroma gain/phase, NR,
  transform thresholds. These are shared with export (§4.7).

Rendering is a `QWidget` painting a `QImage`; `QOpenGLWidget` is not needed
at these sizes.

### 4.5 Scopes (R6)

Right-hand dock area with tabs:

1. **Waveform monitor** (first)
2. **Line scope:** a single line, composite/Y/C, burst and active markers,
   dropout flags
3. **Vectorscope**

Each consumes `(ComponentFrame, raw 4fsc fields, VideoParameters)` from the
current frame. Port the drawing widgets from tbc-analyse, replacing the
`TbcSource::getScanLineData` dependency with an adapter.

**Audio waveform (R14, v1, simple):** a strip under the scopes or above the
timeline.

- It shows the aligned sidecar audio (min/max envelope per pixel column) for a
  window around the playhead, with peak level meters.
- It reads from `AudioEngine`'s aligned stream, so it shows exactly what will
  play and export.
- Richer views later: full-file overview, spectrogram, per-track lanes.

### 4.6 Sidecar audio (R3)

- **Reading:** decode the sidecar with libsndfile (WAV/FLAC/AIFF/W64, up to
  32-bit, any rate). For other formats, use an optional ffmpeg pre-decode to a
  cached temp WAV. The sample WAV is 78125 Hz, 24-bit.
- **Alignment map:** for each decoded field *i*, the source audio span is
  `[fileLoc_i, fileLoc_{i+1}) × (audio_rate / rf_rate) + offset`.
  - *offset* defaults to 0, since the capture started on the same clock.
  - A **manual nudge** (± samples/ms) covers devices whose audio starts late.
  - Headswitch-based auto-calibration (MISRC ch3) is a possible later addition.
- **Output timeline:** each output field gets exactly `audio_out_rate / field_rate` samples
  (e.g. 48000 / 50 = 960). The span is resampled to that length; this is the
  AAA linear projection done per field, with a short cross-fade at section
  boundaries.
  - Use a proper band-limited resampler (libsamplerate or r8brain), not AAA's
    nearest-neighbour.
  - Fields marked dropped or duplicated by tape-decode's field-order handling
    produce, respectively, no audio or repeated audio, so A/V stays locked.
- **Playback:** `QAudioSink` (QtMultimedia; adds a dependency) or miniaudio.
  The video frame clock drives it:
  - In real time, audio is the master clock and video follows it.
  - When video is behind (R9), audio **mutes** and resumes in sync at the
    next play-ahead point.
  - Optional later: time-stretched audio in slow motion.
- **Export:** the same mapping produces the aligned audio stream (§4.8). Live
  and export alignment share one implementation, so a preview that sounds
  right exports right.
- **Export range trimming (R12):**
  - Audio is generated per exported field from that field's `fileLoc` span.
    The exported audio therefore covers exactly the exported frames: same
    start, same length (`frames × samples_per_frame`).
  - It never runs on with the rest of the input file.
  - ffmpeg gets the already-trimmed PCM stream, with no `-ss`/`-t`/`-itsoffset`
    on audio inputs, and `-shortest` as a safety net.
  - An export test asserts |audio duration − video duration| ≤ 1 audio frame
    for in/out ranges in the middle of the capture.
- **Multiple sidecars:** linear L/R, HiFi, mono. There is a track list with
  per-track enable, offset, title and language, mapped to output audio tracks.

### 4.7 Settings panel (R4)

- **Schema-driven.** `settings/schema.json` lists every option:
  - key, label, group, type, range, default
  - which side consumes it (decoder / preview / dropout / chroma / ffmpeg /
    audio)
  - whether changing it invalidates decoded fields, or only the chroma stage
  - link rules

  The panel, the project file, the export-preset save/load and the FFI
  options JSON are all generated from it.
- **Profile first:** picking a tape profile (e.g. `PAL_VHS`) loads its defaults
  and constrains other settings: system → chroma decoder choices, NTSC-only
  options, SECAM options. A **custom profile file** is also accepted.
- **Groups:**
  - **Input:** format, RF rate
  - **Profile**
  - **RF / demod:**
    - notch and notch Q
    - high-boost, sharpness, chroma trap
    - nonlinear deemphasis, sub-deemphasis
    - FM audio notch
    - differential demod off
  - **Sync / TBC:**
    - right-hsync, burst-hsync, relaxed line-0
    - fallback vsync
    - field-order action and confidence
    - saved levels, skip hsync refine
    - ire0 adjust, level adjust, NTSC-J
    - wow smoothing and interpolation
  - **Chroma (decode):**
    - track phase, detect phase, cAFC
    - colour killer
    - phase correction, comb off
    - CTI mix and width
    - SECAM servo and LO trim
    - Y-comb
  - **Dropouts:** detect on/off, thresholds, hysteresis
  - **Chroma decoder (preview + export):**
    - decoder, luma decoder
    - gain, phase, NR
    - transform thresholds
    - simple-PAL, NTSC phase comp
    - SECAM first-line-red
  - **Framing:**
    - padding, VBI, full-vertical, letterbox, full-frame
    - D1/standard
    - first/last active lines
    - reverse field order
  - **Dropout correction:** corrector choice and its options (§4.8)
  - **Export:**
    - profile/container
    - 8/10-bit, pixel format
    - hwaccel
    - field order, anamorphic, black level
    - metadata
    - checksum
    - extra filters
    - threads
  - **Audio:** tracks, offset, output rate/format, audio profile
- **Link rules** (initial set):

| Trigger | Effect |
|---|---|
| Decode **luma only** (tape-decode: no `chroma_out` / `skip_chroma`) | Export forced to luma-only: MONO decoder, gray pixel formats. Chroma groups disabled. Preview "chroma" modes disabled. |
| Profile system PAL / NTSC / SECAM / mono | Chroma-decoder list filtered. NTSC-J and NTSC phase comp shown only for NTSC. SECAM options only for SECAM. Export `--video-system` set. |
| Profile has no colour (`Monochrome`) | Same as luma only |
| Dropout detection off (`no_dod`) | Dropout correction disabled (nothing to correct). Dropout overlay hidden. |
| Export "raw 4fsc luma" | Chroma decoder and dropout correction bypassed |
| `export_raw_tbc` (f32 luma) | Not exposed: preview and export need encoded u16 |

- **Live update cost:** changing a decoder option rebuilds `DecoderSpec` and
  re-seeks (~0.2 s). Changing a chroma-decoder option only re-runs the chroma
  stage on cached fields, which is instant.

### 4.8 Export pipeline (R8)

All stages run in process in an `ExportJob` thread pool. Bounded queues
between stages give back-pressure.

```
RF reader ─► tape-decode MT (td_export; deterministic stitch, same as CLI)
         ─► FieldBuffer (holds look-behind/ahead for the corrector and 3D chroma)
         ─► DropoutCorrector  (interface; default = tbc-dropout-correct algorithm)
         ─► ChromaStage (tbc-chroma decoder pool, N threads)
         ─► Y4mWriter ─► pipe ─► ffmpeg (subprocess) ─► output file
AlignMap + SidecarReader(s) ─► resampled PCM ─► pipe(s) ─► ffmpeg
```

- **Decode:** use the same deterministic multithreaded stitching as the CLI
  (`MtParams`). Export output then equals `tape-decode decode` on the same
  range, which the golden tests check.
- **Range:**
  - Start the decoder `warmup` samples before `in`, and drop fields until the
    first first-field at or after `in`.
  - Stop after the frame containing `out`.
  - The total field count is not needed up front; the progress bar uses the
    RF sample position.
- **DropoutCorrector interface:**
  `correct(Frame& target, const FieldWindow& neighbours, const Options&)`.
  - Implementations:
    1. `None`
    2. `TbcDropoutCorrect`, extracted from `DropOutCorrect::correctField`:
       intra/inter-field, overcorrect, luma/chroma/combined interfield
    3. Others later. v1 ships `None` and `TbcDropoutCorrect`.
  - Each declares the window it needs (look-behind/ahead in fields), so
    `FieldBuffer` holds exactly enough.
- **Chroma:** the same decoder classes as tbc-chroma-decoder, so output
  matches `tbc-chroma-decoder` given identical fields and metadata.
- **Output to ffmpeg:**
  - Video: `yuv4mpegpipe` on stdin (one input).
  - Audio:
    - **Linux/macOS:** a second input through an anonymous pipe passed as
      `pipe:3`.
    - **Windows:** a named pipe (`\\.\pipe\…`), as tbc-video-export already
      does.
  - Format is s24le or s32le at the output rate.
  - **ffmpeg arguments** are built from `export-profiles.json`, a port of
    tbc-video-export's `wrapper_ffmpeg.py` logic:
    - profile → codec/pix_fmt/container
    - filters: field order, anamorphic SAR, black level, letterbox/crop
    - metadata, chapters from user markers
    - attach the JSON (a `.tbc.json` for the range, generated from collected
      metadata at the end)
- **Kept from tbc-video-export in v1:**
  - profiles and containers, 8/10-bit, pixel formats, hwaccel device
  - field order, anamorphic, black level
  - start/length (from in/out), reverse
  - framing options, all chroma-decoder options
  - dropout-correct options
  - luma-only, luma-4fsc
  - audio tracks with title, language and offset
  - metadata k/v, metadata file, checksum
  - append video/other filters, threads
- **Dropped or deferred** (excessively complex or not applicable):
  - `--two-step`
  - the `--tbc-tools-appimage` handling
  - separate Y/C-TBC input merging. Not needed: we always have both
    components in memory.
  - `--process-vbi` and `--export-metadata` (VBI, VITC, closed captions):
    not needed for now.
  - `--oftest`
  - `--dump-default-config` / `--config-file`, replaced by GUI presets
- **Side outputs (optional):** the `.tbc` + `.tbc.json` for the range, for
  users who still want them for other tools. Off by default.
- **Batch queue:** several in/out ranges or files exported in sequence.

### 4.9 HiFi decode (L1, later)

hifi-decode is **not in tbc-tools**. It lives in vhs-decode (Python with
numba/scipy) and has no Rust port. The sample capture includes the HiFi RF
(5 MSps, 8-bit FLAC) on the same clock, so on-the-fly decode is
architecturally just another audio source:

- `HiFiStage : AudioSource`. It reads the HiFi RF at
  `fileLoc × hifi_rate / video_rf_rate` and produces audio for the same
  field-aligned spans as §4.6.
- **Implementation options:**
  1. Port hifi-decode's FM demod, deemphasis, noise reduction and
     head-switch spike removal to Rust inside `tdgui-core`. This fits the
     design best and is real-time capable. It is the biggest piece.
  2. Run `hifi-decode` as a subprocess on the needed range. Quick, but needs
     Python/numba installed and is not seek-friendly.

**Decision:** this comes after v1. In v1, `AudioEngine` already consumes an
`AudioSource` interface (`SidecarFileSource` is the v1 implementation)
keyed by RF-sample spans, so `HiFiStage` plugs in later without touching the
alignment, playback, waveform or export code.

**Implemented (option 1).** The crate `rust/tdgui-hifi` ports hifi-decode
(FM demodulation of both carriers, PAL/NTSC and 8mm carriers, de-emphasis,
expander noise reduction, dropout compensation, head-switch interpolation,
stereo modes, gain) and makes it seekable: a fixed 0.5 s block grid from RF
sample 0, independent front-end blocks, post-processing restarted one block
earlier (warm-up), caches, parallel decoding and prefetch. tdgui-core exposes
it as `td_hifi_*`; `HiFiSource : AudioSource` wraps it in the app. Output
frame n is HiFi RF time n / 48 kHz, so the AlignMap treats it like a sidecar
that starts at RF sample 0 (the HiFi capture's own rate replaces
`fileLoc × hifi_rate / video_rf_rate`). Divergences D9–D12 and the measured
quality are in docs/UPSTREAM.md §7; implementation notes in §12.

### 4.10 Project file

A `.tdproj` JSON holds:

- RF path, format and rate
- profile and option overrides
- sidecar tracks and offsets
- in/out and markers
- export settings
- a cached `FieldIndex` summary, so the timeline coverage is instant on
  reopen

It is auto-saved.

---

## 5. Threading model

- **UI thread:** widgets only.
- **PreviewEngine:**
  - one controller thread
  - a decode worker pool (size = cores − 1, user-adjustable)
  - a chroma worker pool, shared with the preview cache
- **Cancellation:** a shared atomic flag passed through FFI (`td_cancel`)
  and checked between fields. A seek cancels all older work. Field buffers
  are freed by RAII wrappers.
- **Export** runs in its own pools. When it starts, preview is paused or
  given low priority (user choice).

---

## 6. Milestones

Estimates assume one developer working full time. They are rough.

| # | Milestone | Contents | Est. |
|---|---|---|---|
| M0 | Skeleton, build & CI | CMake + Corrosion + Qt 6 + tbc-tools libs + tape-decode submodules. cbindgen header. Empty main window with docks. Build scripts, `build.yml` + packaging (NSIS/pkg/deb) per §11. `docs/UPSTREAM.md`. | 1.5–2 wk |
| M1 | Rust core & FFI | `tdgui-core`: readers (with the MISRC FLAC fix), profiles, options JSON → `DecodeRequest`, sessions, field buffers, cancel. Rust unit tests + golden test against the CLI. | 1.5–2 wk |
| M2 | Seekable luma preview | Open RF, timeline over samples, seek/step, FrameCache, luma display, no-signal overlay and coverage strip | 1.5–2 wk |
| M3 | Chroma + display modes + settings panel | ChromaStage with tbc-chroma decoders, all view modes, schema-driven settings, links, live re-decode | 2–3 wk |
| M4 | Scopes | Waveform monitor, line scope, vectorscope docks | 1–1.5 wk |
| M5 | Audio | Sidecar reader (`AudioSource`), AlignMap, QAudioSink playback, mute when behind, "Preview N s" adaptive pre-roll, offset nudge, simple audio waveform + meters | 2–2.5 wk |
| M6 | Export | MT decode → dropout corrector (extracted) → chroma → y4m + audio → ffmpeg. Profile JSON port, export panel, progress, cancel, side outputs. | 3–4 wk |
| M7 | Polish | Project files, batch queue, presets, installer polish, docs | 1–1.5 wk |
| — | **v1 total** | | **≈ 13–18 weeks** |
| L1 | HiFi on the fly (Rust port) | | +3–5 wk |
| L2 | Richer audio views (overview, spectrogram) | | +0.5–1 wk |

Divergences (§9) are logged in `docs/UPSTREAM.md` as they are made.

---

## 7. Testing strategy

- **Golden equivalence (export):**
  - Pipeline A: `tape-decode decode` (CLI, same range and options) →
    `tbc-video-export` (same profile) → video.
  - Pipeline B: our in-process export.
  - The TBC stage must be bit-identical. That is a requirement given the
    deterministic multithreaded stitching.
  - The final video is compared by PSNR/SSIM and should be near-identical.
    Small differences are acceptable where ffmpeg options are re-derived.
  - Runs in CI on short slices of the sample capture.
- **Seek correctness:** seek to random offsets; each returned field's
  `fileLoc` must be ≥ the target and within one field of it. Luma MSRE vs the
  serial decode must fall below the CLI's `mt-threshold` after warm-up.
- **Audio alignment:**
  - Unit tests of AlignMap on synthetic `fileLoc` lists with gaps, drops and
    duplicates.
  - Cross-check against AAA's `stream-align` output on the sample.
  - Check against the headswitch pulses (MISRC ch3).
- **FLAC:** a MISRC (scaled header) file and a normal FLAC; seeks near
  the end.
- **No-signal handling:** a synthetic RF of noise + silence, then real
  signal. The UI must report the no-signal range and then lock on.
- **Performance tracking:** fields/s for preview and export, and seek latency,
  recorded per CI run on a fixed slice.

---

## 8. Risks

| Risk | Impact | Mitigation |
|---|---|---|
| Decode throughput (≈0.4× real time on 4 cores) | Playback slower than real time | Accepted (R9). Adaptive pre-roll, preview-quality knobs, cache. |
| Preview ≠ export after a fresh-start seek (wow smoothing, saved levels, SECAM servo, NTSC colour framing) | Minor visual differences in the first fields after a seek | Accepted. Warm-up of a few fields. Export always uses the deterministic MT stitch. |
| tbc-tools internals change (chroma/dropout APIs) | Breakage on bump | Pin a submodule rev. Adapt rather than patch; a few copied files with `// LOCAL:` markers; `upstream-diff.sh`; `docs/UPSTREAM.md`. |
| tape-decode `DecodeRequest`/profile changes | Breakage on bump | Compiler catches field changes. Schema update. Golden tests. Copied CLI code diffed by `upstream-diff.sh`. |
| MISRC FLAC scaled header | Seek/length broken if taken literally | Real count from the stream; only ordinary and MISRC-GUI shapes accepted (§2.3). Tests. |
| Rust nightly SIMD vs stable; x86-64-v3 baseline; macOS untested upstream | Perf/portability | Build stable by default with a nightly-optimised CI flavour. Runtime CPU-feature dispatch is not available upstream, so x86_64 installers target x86-64-v3 (as decided); arm64 builds are separate. Add macOS CI early (M0). |
| QtMultimedia availability/quality on all platforms | Audio playback | Fall back to miniaudio (single header, permissive licence). |
| ffmpeg runtime dependency | Export needs ffmpeg | Bundled in every installer, with a system ffmpeg used if configured or found on PATH. A configurable path. |
| 3D chroma look-ahead and dropout windows in streaming | Latency/memory | `FieldBuffer` sized from the stages' declared windows. |

---

## 9. Divergences from upstream (tracked, not upstreamed)

These are maintained in `docs/UPSTREAM.md`. They are initial entries,
expected to grow.

- **D1 (tape-decode-rs, copy):** `flac.rs` — RF sample count derived from the
  scaled MISRC header (§2.3); reading does not stop at the header frame count.
- **D2 (tape-decode-rs, copy):** readers, profiles, request building, metadata
  types and MT stitcher, copied out of the CLI crate into
  `tdgui-core/src/upstream/`. Changes are limited to visibility, error
  plumbing and cancel hooks.
- **D3 (tbc-tools, copy):** `tbc-dropout-correct/dropoutcorrect.{h,cpp}` —
  `correctField` usable on in-memory field windows without `CorrectorPool`.
- **D4 (tbc-tools, build):** our own CMake lists for `library`,
  `tbc-chroma-decoder` (decoder classes only) and the dropout code, instead of
  tbc-tools' top-level CMake.
- **D9–D12 (vhs-decode, derived):** the hifi-decode port (band-pass as a
  complex FIR, image-free demodulator, sinc resamplers; dropout/head-switch
  details; random-access structure and time alignment; options not ported).

## 10. Decisions

| Topic | Decision |
|---|---|
| App structure | New Qt 6 app, reusing tbc-tools libraries and widgets |
| tape-decode source | namazso/tape-decode-rs |
| Upstreaming | Not for now. Documented divergences (§3.2, §9). |
| Preview speed | Non-real-time is fine. Fast seeking is the priority. "Preview N seconds" with adaptive pre-roll. Mute audio when behind. |
| Preview vs export | Small differences after a seek are acceptable |
| Export | Full in-process streaming pipeline from the start. Complex tbc-video-export options may be dropped. |
| Dropout correction | Pluggable. v1 = `None` + tbc-dropout-correct algorithm. |
| Audio sync | Sidecar on the same clock. Assume audio sample 0 = RF sample 0, with a manual nudge. |
| Export audio | Trimmed to exactly the exported frames (R12) |
| ffmpeg | Bundled binary or system ffmpeg, run as a subprocess |
| VBI / VITC / CC | Not needed for now |
| HiFi on the fly | Later. `AudioSource` interface prepared in v1. Implemented after v0.1 as a Rust port of hifi-decode (§4.9, §12). |
| Audio waveform | Simple version in v1 |
| MISRC capture log | Not read |
| MISRC FLAC header | Expected convention (MISRC-GUI's, exactly). Checked against the stream; inconsistent files are refused. |
| Platforms | As MarvinCapture: Windows x64 + arm64, macOS arm64 + x86_64, Linux x64 + arm64 (.deb). x86_64 builds use tape-decode's x86-64-v3 baseline. |
| CI / packaging | GitHub Actions in the MarvinCapture style (§11) |

---

## 11. CI and packaging

These mirror the conventions of `JonasCz/MarvinCapture` (`.github/workflows/build.yml`,
`scripts/`, `packaging/`, `docs/ci.md`).

- **One workflow,** `.github/workflows/build.yml`, run **on demand only**
  (`workflow_dispatch`).
  - Inputs:
    - one checkbox per platform: `windows_x64`, `windows_arm64`,
      `macos_arm64`, `macos_x64`, `linux_x64`, `linux_arm64`
    - `run_tests`
    - `publish`: "artifacts only" / "draft release"
    - `version`: empty means use `VERSION`
  - A `setup` job builds the matrix with `jq`, using these runners:
    `windows-2025`, `windows-11-arm`, `macos-15`, `macos-15-intel`,
    `ubuntu-22.04`, `ubuntu-22.04-arm`.
  - The YAML only picks runners, restores and saves caches, and hands the
    installers on. **All logic lives in scripts** that also work locally.
  - No push/PR workflow: a `ci.yml` (Linux build + tests on push/PR) was
    tried and removed; tests run in `build.yml` with `run_tests`.
- **Scripts:**
  - `scripts/install-deps.sh [--tests]` (macOS: Homebrew; Linux: apt) and
    `scripts/install-deps.ps1 -Arch <x64|arm64> -Msys2 <root>` (MSYS2
    UCRT64 / CLANGARM64 packages: Qt 6, FFTW, libsndfile, NSIS…).
  - Rust comes from rustup in all three.
  - `scripts/build.sh` / `scripts/build.ps1`: CMake + Ninja, Release, plus
    ctest unless `--skip-tests`.
  - `scripts/package-linux.sh`: stage `/usr/lib/tape-decode-gui/` (binary,
    bundled ffmpeg), `/usr/bin` symlink, `.desktop` file, icons, copyright,
    then `dpkg-deb --build --root-owner-group`.
    - Depends: Qt 6 and other runtime libraries from the distro, with the
      minimum glibc computed from the binaries.
    - Output: `build/linux-<arch>/installer/tape-decode-gui_<version>_<debarch>.deb`.
  - `scripts/package-macos.sh`: `macdeployqt` the `.app` and bundle ffmpeg
    inside it, ad-hoc `codesign`, `pkgbuild` + `productbuild` with
    `packaging/macos/distribution.xml` (welcome, license and conclusion
    pages).
    - Output: `build/macos-<arch>/installer/*.pkg`.
  - `scripts/package-windows.ps1`: `windeployqt` plus the MSYS2 runtime DLLs
    (dependency walk) and bundled `ffmpeg.exe`, then `makensis` on
    `packaging/windows/TapeDecodeGui.nsi` (Start-menu entry, uninstaller,
    optional file association).
    - Output: `build/windows-<arch>/installer/*.exe`.
  - `scripts/build-ffmpeg.sh`: a static ffmpeg per platform (LGPL/GPL
    configuration matching our needs), cached in Actions keyed on the script
    hash, as in MarvinCapture.
  - `scripts/set-version.sh` and `scripts/publish-release.sh` (draft release
    with `SHA256SUMS.txt`). The version and release notes live in a
    top-level `VERSION` JSON file.
- **Caches:** ffmpeg build/source, MSYS2 pacman packages, Cargo
  registry/target, Homebrew downloads.
- **Artifacts:** exactly one installer per platform, uploaded with
  `actions/upload-artifact` and `archive: false`. It is the file itself, not a
  zip; retention is 30 days.
- **Docs:** `docs/ci.md` (how to run it, options, caches) and `docs/building.md`
  (local builds on each OS).
- **GUI checks in CI and development:** on Linux the app and its tests run
  under `xvfb-run` (virtual X11 display). A `--selftest` / scripted mode
  opens a sample slice, seeks, renders and screenshots, so CI and developers
  can verify the GUI headlessly.

---

## 12. Implementation notes (v0.1)

Recorded during implementation; upstream divergences themselves are in
`docs/UPSTREAM.md` (D1–D8). Notable differences from the text above:

- **Divergence numbering.** D5 (TBC video parameters derived from the request
  before decoding), D6 (tbc-chroma-decoder's `comb.cpp` without ONNX
  Runtime/CUDA: the NN 3D decoders are listed but unavailable), D7 (tbc-tools
  logic re-expressed in `src/stages/`) and D8 (tbc-video-export's ffmpeg
  command building re-implemented) were added.
- **Seek.** Two-stage: a fast session starts 2 fields before the target and
  shows the frame containing it (first frame after it inside no-signal
  stretches) as soon as its two fields exist; a converge session started
  *Converge fields* + 8 fields earlier replaces frames whose output differs
  and pre-fills frames for stepping back. Measured on the PAL VHS sample: a
  cold decoder matches a long-running one bit for bit from its first field
  with default options, `--use-saved-levels`, `--cafc`,
  `--detect-chroma-track-phase` and wow smoothing; `--ire0-adjust backporch`
  differed in one field. The upstream `Decoder` cannot be repositioned or
  cloned, so warm decoders are not reused across seeks; the seek cost is the
  ~2 fields decoded (≈0.5 s on the 4-vCPU container, ~0.85 s before). `td_session_open_seek` exists in the C ABI for callers that want
  the "first field at/after the target" semantics of §4.2 directly.
- **Preview playback.** "Up to T worker sessions" is implemented as N−1
  helper sessions decoding 40-field segments ahead of the playhead (setting
  *Decode threads*, default cores − 1), stitched by `fileLoc` contiguity. The
  progress ring on the play button is a status text ("starting in ~x s").
  "Preview N seconds" always buffers and plays in real time; the mode box
  applies to plain Play.
- **Audio.** Playback monitors the first enabled track; export writes every
  enabled track. Headswitch-based auto-calibration was not attempted: the
  sample capture's ch3 has no usable 25 Hz head-switch component. Alignment is
  verified by the export golden test (cross-correlation against the resampled
  source span) and AlignMap unit tests; AAA's `stream-align` was not run.
- **Export.** Spans without fields (before the first lock, or gaps of
  ≥ 1.5 frames) become black frames with the sidecar audio of that time
  (setting; default on), or are skipped. Mid-tape signal loss normally yields
  free-running (noise) fields, not gaps. Raw PCM inputs to ffmpeg need `-probesize 32 -analyzeduration 0`
  (otherwise ffmpeg waits for seconds of audio while the video pipe is full).
  The d10 profile's VBI line preset is not applied to the chroma decoder.
- **Settings.** The ffmpeg path is an export setting; the preview-quality
  knobs are luma only, 2D chroma and read-ahead/threads (no "every other
  field" knob).
- **Tests.** Golden equivalence, seek, FLAC (MISRC and normal), AlignMap,
  no-signal (manual check on a synthetic capture) and ffmpeg-argument tests
  exist; golden tests run only with `TDGUI_SAMPLE_DIR` (not in CI, which has
  no sample data). Per-run performance tracking in CI is not implemented.
- **Platforms.** Linux packaging was verified end to end (the `.deb` installs
  and passes `--selftest`); the tree builds against Qt 6.2.4 (the 22.04
  baseline). macOS and Windows scripts and the workflow are lint-checked but
  have not run.

### HiFi decode (L1, after v0.1)

- **Crate split.** The DSP is its own crate (`rust/tdgui-hifi`, no FFI, no
  tape-decode dependency) so its tests run standalone (ctest `hifi_rust`);
  tdgui-core adapts its RF readers to it (`hifi.rs`) and owns the C ABI.
- **Reference.** vhs-decode is pinned as a reference-only submodule
  (`update = none`); hifi-decode itself was run in a scratch venv for the
  comparisons (docs/UPSTREAM.md §7.5).
- **Finding.** On the sample, hifi-decode's quadrature demodulator corrupts
  the R channel (the 2·fc image at 5 MSps) and its dropout compensation then
  copies L into R. The port computes the analytic signal instead, which keeps
  the tape's stereo; the linear audio track confirms ours (D9).
- **A/V offset.** Ours is aligned to RF time by construction (synthetic
  tests); hifi-decode's output lags by 132 frames at 48 kHz. The sample's
  linear audio WAV starts ~160 ms before the RF, so it cannot serve as an
  absolute sync reference.
- **Export check.** A 10 s export (scripted, full capture + HiFi FLAC, AAC)
  starts within 0 frames of the direct decode at the first field's RF time and
  then follows the field clock exactly like a sidecar: −15 frames over 10 s on
  the sample, which is the tape's field length (799,976 RF samples against
  800,000 nominal) mapped to 960 output samples per field (§4.6, R12).
- **Non-blocking UI.** Playback and the waveform strip never wait for HiFi
  decoding (`try_read`; undecoded audio plays as silence, as when video is
  behind); seeks prefetch ~2 s; export reads blocking. The waveform strip
  draws zoomed-out spans from a per-block min/max overview that is never
  evicted, so a window wider than the caches converges; overview decoding
  runs at low priority behind playback.
- **Warm-up.** One block (0.5 s) of post-processing warm-up keeps a seeked
  block within −66 dB (typically −90 dB) of a continuous decode; cold seek
  ≈ 0.1 s to the first field on 4 cores.
- **Standard.** A HiFi track follows the video system (525 lines → NTSC)
  unless its options set one; changing the profile reopens such tracks.

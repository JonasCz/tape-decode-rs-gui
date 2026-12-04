# tape-decode-rs-gui — Design & Implementation Plan

Status: draft for review. No code yet.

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
| R2 | Open every RF input tape-decode accepts: `u8`, `s8`, `s16le`, `u16le`, `f32le`, `flac` | Plus MISRC FLAC quirks (§3.1) |
| R3 | Sidecar audio (same clock as RF) played in sync, aligned on the fly | AutoAudioAlign semantics, live |
| R4 | Left panel: all tape-decode settings + all export settings that matter, with linked settings | e.g. luma-only ↔ luma-only |
| R5 | Centre: video preview with display modes (luma only, chroma, split fields, …) | |
| R6 | Right: video waveform monitor (start); audio waveform later | Plus line scope / vectorscope |
| R7 | Bottom: timeline over the **RF file** with seek and in/out points | Seeking must be fast |
| R8 | Export the in/out region to video, in-process, streaming, with dropout correction | Dropout corrector pluggable |
| R9 | Playback may be slower than real time; audio mutes when behind; "preview N seconds" | Adaptive pre-roll |
| R10 | Handle "no valid fields here" gracefully | e.g. no sync at start of capture |
| R11 | Easy to keep up with upstream tape-decode-rs | Minimal or no fork |
| L1 | Later: on-the-fly HiFi decode from HiFi RF | Keep the architecture open for it |
| L2 | Later: audio waveform panel | |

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

### 2.3 Interop bug: MISRC FLAC headers

MISRC writes the FLAC `STREAMINFO` with the sample rate **and the total
sample count both divided by 1000**: sample rate 40000 ("kHz"), total
3,009,413 instead of ≈3.009 × 10⁹. The SEEKTABLE uses real sample numbers.

tape-decode trusts the STREAMINFO total, so **any seek past sample
3,009,413 reports end-of-input**:

- `flac.rs:178` returns EOF early.
- symphonia also stops at the stated frame count.

`--offset` on this file produces 0 fields. This must be fixed for R2 and R7,
ideally upstream (§9, U1).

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

- **tape-decode-rs:** depend on the unmodified `tape-decode` **library** crate
  by pinned git revision. Everything CLI-only that we need lives in
  `tdgui-core`. This is only a few hundred lines: reader, flac, profiles,
  request building.
  - To avoid drift, upstream a small refactor (U2): move `reader.rs`,
    `flac.rs`, `profiles/` and request building into a `tape-decode-io`
    library crate inside upstream's workspace. Until that lands, keep a
    clearly marked copy, plus a CI job that diffs it against upstream on each
    bump.
  - Upgrading then means bumping the rev, running the golden tests (§7) and
    fixing any `DecodeRequest` field changes. That struct is
    `deny_unknown_fields`/plain, so the compiler flags every change.
  - The settings panel is generated from a schema (§4.7), so a new upstream
    option is one schema entry.
- **tbc-tools:** use it as a submodule and compile only `src/library`,
  `src/tbc-chroma-decoder` (as a library) and the extracted dropout code.
  - Its top-level CMake adds every tool unconditionally
    (`CMakeLists.txt:369-383`). Either upstream a `TBC_TOOLS_LIBS_ONLY` option
    (U3), or list the needed sources in our own CMake.
  - The few changes we need are kept as small patches:
    - `TbcMetaData::appendField`
    - de-QThread the dropout corrector
    - allow `SourceField` construction without `SourceVideo`

  These are all upstreamable.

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
  - If `STREAMINFO.sample_rate × 1000` matches a plausible RF rate, or the
    SEEKTABLE points exceed `total_samples`, treat the header as kHz-scaled.
    The real length then comes from the last seek point plus scanning the
    final frames, and the real rate from the user/profile.
  - Never trust `total_samples` for EOF; read until the decoder reports the
    end. This fix belongs upstream (U1).
- **Length:**
  - Raw formats: file size / sample width.
  - FLAC: corrected header, or the last seek point.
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

**Later (L2): audio waveform and level meters.** These read from
`AudioEngine`'s aligned stream around the playhead.

### 4.6 Sidecar audio (R3)

- **Reading:** decode the sidecar with libsndfile (WAV/FLAC/AIFF/W64, up to
  32-bit, any rate). For other formats, use an optional ffmpeg pre-decode to a
  cached temp WAV. The sample WAV is 78125 Hz, 24-bit.
- **Alignment map:** for each decoded field *i*, the source audio span is
  `[fileLoc_i, fileLoc_{i+1}) × (audio_rate / rf_rate) + offset`.
  - *offset* defaults to 0, since the capture started on the same clock.
  - A **manual nudge** (± samples/ms) covers devices whose audio starts late.
  - The headswitch channel (MISRC ch3) is a possible automatic check (§10, Q4).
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
    3. Later: others, e.g. a temporal-median corrector or plugins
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
  - `--process-vbi` (tbc-process-vbi is a separate file-based tool). Deferred:
    could be linked in-process later for VITC/CC.
  - `--export-metadata` (tbc-export-metadata, ffmetadata/subtitles). Deferred.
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

This is planned for after v1. Q1 covers it.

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
| M0 | Skeleton & build | CMake + Corrosion + Qt 6 + tbc-tools libs + tape-decode on Win/macOS/Linux CI. cbindgen header. Empty main window with docks. | 1–1.5 wk |
| M1 | Rust core & FFI | `tdgui-core`: readers (with the MISRC FLAC fix), profiles, options JSON → `DecodeRequest`, sessions, field buffers, cancel. Rust unit tests + golden test against the CLI. | 1.5–2 wk |
| M2 | Seekable luma preview | Open RF, timeline over samples, seek/step, FrameCache, luma display, no-signal overlay and coverage strip | 1.5–2 wk |
| M3 | Chroma + display modes + settings panel | ChromaStage with tbc-chroma decoders, all view modes, schema-driven settings, links, live re-decode | 2–3 wk |
| M4 | Scopes | Waveform monitor, line scope, vectorscope docks | 1–1.5 wk |
| M5 | Audio | Sidecar reader, AlignMap, QAudioSink playback, mute when behind, "Preview N s" adaptive pre-roll, offset nudge | 1.5–2 wk |
| M6 | Export | MT decode → dropout corrector (extracted) → chroma → y4m + audio → ffmpeg. Profile JSON port, export panel, progress, cancel, side outputs. | 3–4 wk |
| M7 | Polish | Project files, batch queue, presets, packaging (AppImage, macOS bundle, Windows installer), docs | 1.5–2 wk |
| — | **v1 total** | | **≈ 13–18 weeks** |
| L1 | HiFi on the fly (Rust port) | | +3–5 wk |
| L2 | Audio waveform panel | | +0.5–1 wk |

Upstream contributions (U1–U3, §9) run alongside M0–M1.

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
- **FLAC quirks:** the MISRC header (scaled STREAMINFO) and a normal FLAC;
  seeks near the end; truncated files.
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
| tbc-tools internals change (chroma/dropout APIs) | Breakage on bump | Pin a submodule rev. Small patch set. Upstream the seams (U3). |
| tape-decode `DecodeRequest`/profile changes | Breakage on bump | Compiler catches field changes. Schema update. Golden tests. Upstream `tape-decode-io` (U2). |
| MISRC FLAC header quirk (and other capture tools' quirks) | Seek/length broken | Robust FLAC length/rate detection, upstream fix (U1), tests. |
| Rust nightly SIMD vs stable; x86-64-v3 baseline; macOS untested upstream | Perf/portability | Build stable by default with a nightly-optimised CI flavour. Runtime CPU-feature dispatch is not available upstream, so ship v3 and v1/arm64 builds. Add macOS CI early (M0). |
| QtMultimedia availability/quality on all platforms | Audio playback | Fall back to miniaudio (single header, permissive licence). |
| ffmpeg runtime dependency | Export needs ffmpeg | Bundle ffmpeg in packages, as tbc-tools releases do. A configurable path. |
| 3D chroma look-ahead and dropout windows in streaming | Latency/memory | `FieldBuffer` sized from the stages' declared windows. |

---

## 9. Proposed upstream contributions

- **U1 (tape-decode-rs):** FLAC — don't treat `STREAMINFO.total_samples` as
  authoritative; tolerate kHz-scaled MISRC headers. Today, `--offset` on MISRC
  FLACs yields 0 fields.
- **U2 (tape-decode-rs):** split the CLI's reusable parts (readers, profiles,
  request building, metadata types, MT stitcher) into a library crate.
- **U3 (tbc-tools):**
  - a libs-only CMake option
  - `SourceField` constructible without `SourceVideo`
  - `TbcMetaData::appendField`
  - `DropOutCorrect::correctField` usable without the file-backed
    `CorrectorPool`

---

## 10. Open questions

**Q1. HiFi on the fly: Rust port of hifi-decode, or subprocess?**
A Rust port fits the design best: seekable and real-time capable. It is
3–5 weeks. A subprocess needs a Python environment and is awkward with
seeking.

**Q2. Upstreaming: are U1–U3 acceptable, and do you want to drive them?**
The alternative is vendoring. That means more drift work on every bump.

**Q3. Other dropout correctors: which ones?**
Is there a specific algorithm or tool (e.g. one from vhs-decode or
decode-orc) you want as the second implementation? Or is "pluggable with None
+ tbc-dropout-correct" enough for v1?

**Q4. Audio start alignment: does MISRC start audio and RF on the same sample?**
In the sample the WAV runs 0.2 s longer than the RF. Is that slack at the end
(fine) or at the start (needs an offset)?
- If unknown, we default to offset 0 with a manual nudge.
- Optionally, auto-calibrate from the headswitch channel.

**Q5. ffmpeg: bundled binary/subprocess, or link libav*?**
The plan assumes a subprocess, matching tbc-video-export's profiles and
licensing.

**Q6. Minimum platforms: is Windows on ARM needed? Is x86-64-v1 needed?**
tape-decode targets x86-64-v3 by default.

**Q7. VBI/VITC/closed captions in export: needed in v1, or deferred?**
These come from `--process-vbi` and `--export-metadata`. The plan defers
them.

**Q8. The capture log says "VHS NTSC", but the file and the decode say PAL.**
The decode settles it here: 50 fields/s, PAL sync. Should the app read MISRC
`.log` files to pre-select the profile? Given this mismatch, it would only
suggest one.

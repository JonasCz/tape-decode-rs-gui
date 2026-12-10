<p align="center"><img src="resources/icons/tape-decode-gui.svg" width="128" height="128" alt="Icon"></p>

# Jonas's Tape-decode GUI

Jonas's Tape-decode GUI (repository `tape-decode-rs-gui`, program `tape-decode-gui`) is a Qt 6 desktop application for analog-tape **RF captures** (VHS, Betamax, Video8, U-matic and the other
formats supported by [tape-decode-rs](https://github.com/namazso/tape-decode-rs)). It opens a capture directly,
shows it decoded and seekable, plays a same-clock sidecar audio file or HiFi RF capture in sync, and exports an in/out range to a
video file through ffmpeg in a single in-process streaming pipeline. No intermediate `.tbc` file is written.

![Main window](docs/images/main-window.jpg)

## Features

- **Direct RF input**: `u8`, `s8`, `s16le`, `u16le`, `f32le` and `flac` captures. A chosen file opens at once:
  format and sample rate are guessed from the file name (a FLAC's own stated rate first) and shown in the
  *Source* panel, where changing them reopens the capture. FLAC files written by MISRC (header rate and sample
  count divided by 1000) are handled automatically.
- **Seekable preview**: seeking starts a fresh decoder at the target, so a seek takes a fraction of a second
  to a few seconds depending on the CPU. Frame stepping, read-ahead cache, a timeline over the whole RF file.
- **Tape profiles**: every tape-decode profile (PAL/NTSC/SECAM, VHS, S-VHS, Betamax, Video8, Hi8, U-matic, ...)
  or a custom profile file.
- **Settings panel** generated from a schema: all tape-decode options, chroma decoder options, framing,
  dropout correction, export and audio settings, with linked settings (luma only, NTSC/SECAM-only options,
  dropout detection off, ...). Presets (`.tdpreset`).
- **Chroma decoders from tbc-tools**: PAL 2D, PAL Transform 2D/3D, NTSC 1D/2D/3D (adaptive and non-adaptive),
  SECAM, monochrome.
- **Display modes**: woven frame, split fields, single field, stretched field; decoded, luma only or chroma
  only; active area or full 4fsc frame; dropout overlay, active-area guides, aspect-ratio correction, zoom.
- **Scopes**: waveform monitor (Y, composite, RGB parade), line scope (click the picture to pick a line),
  vectorscope.
- **Timeline** in RF samples: scrub, in/out handles, markers, a coverage strip (decoded, faulty,
  no-signal) and a bPSNR graph.
- **Playback buffer**: Play first makes sure N seconds (default 15) can play without running dry, with an
  adaptive pre-roll from the measured decode speed, then plays in real time with audio; when decoding cannot
  keep up it continues in slow motion (audio muted while behind) instead of dropping frames.
- **Sidecar audio**: one or more same-clock audio files (WAV/FLAC/W64/AIFF/RF64) aligned per field, guessed
  from MISRC-GUI names next to the capture, an A/V offset nudge, a waveform strip and level meters. Exported audio is trimmed to exactly the exported frames.
- **HiFi audio decoded on the fly** from a same-clock HiFi RF capture (VHS PAL/NTSC, Video8): a Rust port of
  vhs-decode's hifi-decode with random access (FM demodulation, de-emphasis, noise-reduction expander, dropout
  and head-switch handling). A HiFi RF file is an audio track like a sidecar file: playback, waveform, export,
  projects and jobs.
- **Export** of the in/out range using the tbc-video-export profiles (FFV1, ProRes, v210/v410, JPEG 2000,
  D10, H.264, H.265, AV1 and their variants), with dropout correction, hardware-encoder variants, chapters from
  markers, metadata, optional checksum and optional side outputs (TBC + metadata).
- **Job queue**: a `.tdjobs` file that several headless runners (`--run-queue`, also on other machines) and
  the Jobs window share; dead workers' jobs are reset automatically.
- **Projects**: `.tdproj` files saved automatically next to the capture.
- **Scripted mode** for headless checks and automation (`--open`, `--seek`, `--export`, `--screenshot`, ...).

| | |
|---|---|
| ![No signal](docs/images/no-signal.jpg) | ![Vectorscope](docs/images/vectorscope.jpg) |
| ![Export dialog](docs/images/export-dialog.jpg) | |

## Quick start

**Installers.** Installers are built by GitHub Actions on demand ([docs/ci.md](docs/ci.md)): in the repository
go to *Actions > Build > Run workflow*, then download the installer for your platform from the run page, or
from the Releases page when a release has been published.

| Platform | Installer |
|---|---|
| Windows x86_64 / arm64 | `tape-decode-gui-<version>-windows-<arch>-setup.exe` |
| macOS arm64 / x86_64 | `tape-decode-gui-<version>-macos-<arch>.pkg` |
| Linux x86_64 / arm64 (Ubuntu 22.04 or newer) | `tape-decode-gui_<version>_<arch>.deb` |

The installers bundle ffmpeg. The macOS packages are not notarised, so macOS asks for confirmation.

**From source.** See [docs/building.md](docs/building.md). On Debian/Ubuntu:

```sh
git clone --recurse-submodules --depth 1 --shallow-submodules https://github.com/JonasCz/tape-decode-rs-gui
cd tape-decode-rs-gui
scripts/install-deps.sh --tests
scripts/build.sh
build/linux-x86_64/cmake/src/tape-decode-gui path/to/capture.flac
```

**First steps.** *File > Open RF capture* (or the folder button in the *Source* panel, or drop the file on the
window): it opens at once. Check the format, rate and tape profile the *Source* panel guessed; changing them
reopens the capture.
Scrub the timeline, set in/out with `I`/`O`, then *File > Export* (`Ctrl+E`). The full guide is
[docs/usage.md](docs/usage.md).

## How it works

```
 RF capture (flac / raw)                 sidecar audio (same clock)
        |                                         |
  Rust core (tdgui-core)                          |
  reader + tape-decode  --> fields (luma, chroma, metadata, fileLoc)
        |                                         |
        +--> FieldIndex (timeline, coverage)      |
        |                                         |
  [dropout corrector] --> [chroma decoder] --> preview image + scopes
        |                                         |
   export only:                                   v
   dropout correction --> chroma decoder --> y4m --+--> ffmpeg --> video file
                                                   |
   fileLoc-aligned audio, trimmed per exported field (pipe) --+
```

- The decoder is [namazso/tape-decode-rs](https://github.com/namazso/tape-decode-rs), used unmodified as a
  library through a small Rust crate (`rust/tdgui-core`) and a C ABI. Code that exists only in its command-line
  crate (input readers, profile resolution, request building, multithreaded stitching) is copied and tracked.
- Chroma decoders and dropout correction come from [harrypm/tbc-tools](https://github.com/harrypm/tbc-tools).
  The export profiles and the ffmpeg argument logic are ported from its `tbc-video-export`. The scopes are
  modelled on `tbc-analyse`.
- Audio alignment follows AutoAudioAlign (vendored in tbc-tools): audio sample 0 and RF sample 0 are the same
  instant, so each decoded field's `fileLoc` gives its audio span directly.
- HiFi audio is decoded by `rust/tdgui-hifi`, a port of hifi-decode from
  [oyvindln/vhs-decode](https://github.com/oyvindln/vhs-decode) restructured for seeking; it is compared with
  hifi-decode on the sample capture (docs/UPSTREAM.md §7).
- Every divergence from the upstream projects, the pinned revisions and the bump procedure are in
  [docs/UPSTREAM.md](docs/UPSTREAM.md). The design is in [docs/PLAN.md](docs/PLAN.md).

## Testing

```sh
ctest --test-dir build/linux-x86_64/cmake --output-on-failure   # scripts/build.sh runs this
```

On Linux the GUI tests need a display; `scripts/build.sh` uses `xvfb-run` when none is set, and the tests set
`QT_QPA_PLATFORM=offscreen`. Tests that need a real capture are skipped (exit code 77) unless
`TDGUI_SAMPLE_DIR` points at a directory holding the sample slice (`slice_10s_3s.s16`, plus
`baseband_stereo_ch1_ch2.wav` for the export test; `hifi_rf_8-bit_5msps.flac` for the HiFi export test and,
with a hifi-decode output `hifi_ref_default.wav`, the HiFi quality test). The golden tests compare the in-process pipeline with the
upstream tools run as separate programs: the stage tests (chroma decoding, dropout correction) and the export
test (needs the tape-decode CLI, `TDGUI_TAPE_DECODE`, plus python3 and ffmpeg). Sample captures are never
committed.

`tape-decode-gui --selftest` opens the sample slice from `$TDGUI_SAMPLE_DIR`, seeks, steps and checks that the
rendered picture is not flat. It exits 0 on success, 77 when the sample is missing:

```sh
TDGUI_SAMPLE_DIR=/data/samples xvfb-run -a tape-decode-gui --selftest
```

See [docs/building.md](docs/building.md#headless-gui-checks) and [docs/usage.md](docs/usage.md#scripted-and-headless-mode).

## Project status

Version 0.1 is a development build. Known limitations:

- The preview can be slower than real time (roughly 0.4x on a 4-core machine for PAL VHS); see the playback
  modes in the user guide.
- The NTSC NN Transform 3D chroma decoder runs on the CPU only (the bundled ONNX Runtime has no GPU
  provider) and is much slower than the comb filters.
- NTSC chroma decoding is not covered by the golden tests, because no NTSC sample capture is available.
- The Windows and macOS builds are produced by CI and have not been tested locally.
- VBI, VITC and closed-caption export are not implemented.

## License

GPL-3.0-or-later, see [LICENSE](LICENSE). It builds on tape-decode-rs (GPL-3) and tbc-tools (GPL-3; its
vendored AutoAudioAlign is BSD-3). The installers bundle Microsoft's ONNX Runtime (MIT; its licence and third-party
notices are installed with it) for tbc-tools' NN Transform 3D chroma decoder.

## Documentation

- [docs/usage.md](docs/usage.md): user guide
- [docs/building.md](docs/building.md): building and packaging
- [docs/ci.md](docs/ci.md): GitHub Actions builds
- [docs/PLAN.md](docs/PLAN.md): design
- [docs/UPSTREAM.md](docs/UPSTREAM.md): upstream revisions and divergences

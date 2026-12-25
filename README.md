<p align="center"><img src="resources/icons/tape-decode-gui.svg" width="128" height="128" alt="Icon"></p>

<h1 align="center">Jonas's Tape-decode GUI</h1>

A more useful GUI for videotape decoding, based on [a my own performance optimized fork](https://github.com/JonasCz/tape-decode-rs-faster) of [Namazso's tape-decode-rs](https://github.com/namazso/tape-decode-rs) + some bits taken from tbc-analyze, HiFi decode, [VhsDecodeAutoAudioAlign](https://gitlab.com/wolfre/vhs-decode-auto-audio-align) (partly LLM-ported to rust); with direct opening of RF captures, live settings preview, and playback. Note: a bit of an experiment (you could also say "vibe-coded", moreso than other things I share. Some things may not work, more below.)

![Main window](docs/images/main-window.avif)

## Features:

* Opens RF capture files directly (`u8`, `s8`, `s16le`, `u16le`, `f32le` `flac`, primarly tested against the files produced by [MISRC-GUI](https://github.com/harrypm/MISRC-GUI/)
* (Currently) the fastest tape decoder (output of the "core" decoding is byte-identical to upstream tape-decode-rs)
* Seekable preview through the input file, with audio, scopes, different display modes (fields/frame/full/active), realtime preview playback (if your computer is fast enough, otherwise playback with configurable pre-buffer)
* Synced audio during preview, with waveform display, baseband, or hifi (hifi decoding **not tested**).
* Live preview of settings changes, exposes all settings from tape-decode-rs / some settings for export.
* Profiles/presets, including bundled ones from tape-decode-rs and saving custom settings as presets.
* Chroma decoders from tbc-tools
* Timeline, with scrub, click, setting in and out points.
* Export (FFV1, ProRes, ... most of what tbc-video-export had, this has too.). This tool isn't intended to produce or consume .tbc files, it's direct RF -> video file.
* Job queue for multiple exports

## RF Spectrum

Open a capture, then choose **View → RF Spectrum…**. The main preview pauses
on its current frame. The RF window starts at that position with a copy of
your settings. Press **Left** or **Right** to pause RF playback and step one
frame backward or forward. While editing a number, the arrows move the text
cursor. Click the preview to resume frame navigation. Hover over the graph
to read frequency, raw amplitude and luma gain.

Hover over the **RF peak** point or the nearby luma response curve, or drag
the peak, and scroll up to increase Q (narrower) or down to decrease Q
(wider). **Ctrl+wheel** adjusts gain. Hold **Shift** for one-tenth steps.
The readout shows the decoder’s Q and bandwidth in MHz. Wheel changes during
a drag belong to the same undo step.

Hover over a **cutoff point** and scroll up or down to change the filter
order by one per notch. Both edges of a luma or chroma bandpass share an
order. The extra RF high-pass and low-pass have independent orders.
Elsewhere the wheel zooms around the pointer. Double-click empty space to
restore the full band.

Drag a point horizontally to tune its frequency. Hover to identify the filter.
Hold **Shift** for one-tenth speed or **Ctrl** when grabbing an edge to move
both edges together. Drag the peaking point vertically to change gain. Press
**Esc** during a drag to restore the previous settings. Points appear for
active filters whose response curves are visible.

Use **Ctrl+Z** or **Undo** to reverse up to 100 edits in the current RF
window. Each drag, numeric change or reset counts as one edit, even when
it changes both edges of a band. Use **Ctrl+Y** or **Redo** to reapply an
undone edit. Both actions refresh the RF preview. Making a new edit clears
the redo history.

You can also edit the bandpass, extra cutoffs, peaking or chroma burst filters in MHz.
The RF picture refreshes after a short pause. Use the arrow beside a control
to restore its profile value. **Save preset as…** writes a separate preset
file without changing the main settings.

**Apply & Close** validates the filters and updates the main preview at its
original position. RF settings apply to exports of this capture. A fresh
launch or a different capture uses the selected preset’s RF values or the
tape profile defaults. Saved and auto-restored projects keep their own RF
settings. **Cancel**,
**Esc** outside a drag, or closing the window discards the edits. Any preset
files you explicitly saved are kept.

The raw trace shows one-sided amplitudes in dBFS, averaged in power across
up to eight 32,768-sample Hann windows starting at the displayed frame.
Filter curves show gain in dB. Luma RF and Burst RF estimate the filtered
spectrum by applying the decoder's static gains to the raw bins. Adaptive
high boost is excluded. Burst traces are available for colour-under profiles.

## Install:

Download the installer for your platform from the **[releases page](https://github.com/JonasCz/tape-decode-rs-gui/releases)**. Everything required is included. Note the installers are not code-signed, Windows or MacOS might prompt you to trash, not install, etc. Search the web, or see [here](https://github.com/JonasCz/MarvinCapture#installation--usage) (the process is similar).

## Testing:

> [!IMPORTANT]  
> This is still under development, and features may not work, especially those I do not test myself. Basic features (opening, preview, some settings, export, audio sync correctness, PAL/NTSC), are somewhat tested, other areas, formats, and options less. Note that this is somewhat of a personal "for me" project, I do not endeavour to fix everything and make everything work right. If you're someone who pixel peeps at your video, or your care a lot about things being 100% correct, this may not be the thing for you, just in case it does have "correctness" bugs.
> Contributions accepted, including LLM generated code (please test it yourself, and share your prompt/session transcript for your PR to be merged).


## License

GPL-3.0-or-later, see [LICENSE](LICENSE). It builds on tape-decode-rs (GPL-3) and tbc-tools (GPL-3; its
vendored AutoAudioAlign is BSD-3). The installers bundle Microsoft's ONNX Runtime (MIT; its licence and third-party
notices are installed with it) for tbc-tools' NN Transform 3D chroma decoder.

## Documentation (LLM-written)

- [docs/usage.md](docs/usage.md): user guide
- [docs/building.md](docs/building.md): building and packaging
- [docs/ci.md](docs/ci.md): GitHub Actions builds
- [docs/PLAN.md](docs/PLAN.md): design
- [docs/UPSTREAM.md](docs/UPSTREAM.md): upstream revisions and divergences

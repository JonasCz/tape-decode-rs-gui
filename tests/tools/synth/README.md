# Synthetic PAL VHS test capture

No real RF capture is committed (CLAUDE.md). For headless GUI checks, screenshots and performance tests,
`gen_synth_pal_vhs.py` generates a synthetic PAL VHS RF capture that tape-decode-rs decodes to a stable,
coloured, moving picture. Generated files are never committed.

```sh
pip install numpy scipy
python3 tests/tools/synth/gen_synth_pal_vhs.py /path/to/samples/synth_pal_vhs_20msps.u8 --seconds 5
```

Writes raw unsigned 8-bit RF at 20 MS/s (the `_20msps.u8` name lets the app guess format and rate; profile
`PAL_VHS`, default decoder options) and a 48 kHz stereo sidecar WAV next to it (`*_audio.wav`; L 1 kHz,
R 1.5 kHz tones). Options: `--seconds`, `--rate`, `--mono` (no colour-under), `--chroma-gain`, `--fm-amp`,
`--noise`, `--preemph {none,shelf,inv}`.

Signal: PAL 625/50 interlaced, proper equalising/broad sync, 4.7 µs hsync. FM luma per the PAL_VHS profile
(0 IRE = 4.1 MHz, 7 kHz/IRE, sync tip 3.8 MHz, white 4.8 MHz) with the profile's shelf as pre-emphasis.
Colour-under at 626 953 Hz (40.125 fH) with PAL V-switch and burst on every line (no VHS per-line phase
rotation). Picture: colour bars (top half), grey ramp, scrolling stripes, a red box sweeping left to right,
a green box moving right to left and an 8-cell binary frame counter (yellow = 1, MSB left, frame mod 256).
No head switch, no dropouts; the decoder drops ~2 fields at the start.

`tbc_to_png.py` weaves two fields of a tape-decode luma `.tbc` into a grey PNG (needs ffmpeg), for checking
CLI output.

Headless GUI example (see docs/building.md, "Headless GUI checks"):

```sh
xvfb-run -a -s '-screen 0 1920x1080x24' build/linux-x86_64/cmake/src/tape-decode-gui \
  --open synth_pal_vhs_20msps.u8 --sidecar synth_pal_vhs_audio.wav --seek-time 3.0 --step 10 \
  --settle 1500 --wait 2000 --frame-png frame.png --screenshot shot.png --quit
```

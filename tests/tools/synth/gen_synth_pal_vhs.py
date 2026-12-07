#!/usr/bin/env python3
"""Synthetic PAL VHS RF capture (FM luma + colour-under chroma) for tape-decode-rs.

Usage: gen_synth_pal_vhs.py OUT.u8 [--seconds 5] [--rate 20e6] [--mono] [--preemph {none,shelf,inv}]
Writes unsigned 8-bit RF at --rate and a 48 kHz stereo audio WAV next to it.
Levels follow the PAL_VHS profile: 0 IRE = 4.1 MHz, 7 kHz/IRE (sync tip 3.8 MHz,
white 4.8 MHz), colour-under carrier 626953 Hz (40.125 fH).
"""
import argparse, wave, sys
import numpy as np
from scipy import signal

FH = 15625.0
FSC = 4433618.75
FU = 626953.0
IRE0, HZ_IRE = 4.1e6, 7000.0


def shelf_ba(f0, dbgain, fs, q, high=True):
    # same RBJ shelf as spec.rs gen_shelf (High)
    a = 10 ** (dbgain / 40.0)
    w0 = 2 * np.pi * f0 / fs
    alpha = np.sin(w0) / (2 * q)
    c = np.cos(w0)
    s = np.sqrt(a)
    b = [a * ((a + 1) + (a - 1) * c + 2 * s * alpha), -2 * a * ((a - 1) + (a + 1) * c),
         a * ((a + 1) + (a - 1) * c - 2 * s * alpha)]
    aa = [(a + 1) - (a - 1) * c + 2 * s * alpha, 2 * ((a - 1) - (a + 1) * c),
          (a + 1) - (a - 1) * c - 2 * s * alpha]
    return np.array(b) / aa[0], np.array(aa) / aa[0]


def build_picture(frame, W=1040, H=576):
    """RGB float picture (H, W, 3) in 0..1 for frame number `frame`."""
    x = (np.arange(W) + 0.5) / W
    y = (np.arange(H) + 0.5) / H
    X, Y = np.meshgrid(x, y)
    img = np.zeros((H, W, 3))
    # top half: 100/0/75 colour bars (white, yellow, cyan, green, magenta, red, blue, black)
    bars = np.array([[1, 1, 1], [.75, .75, 0], [0, .75, .75], [0, .75, 0],
                     [.75, 0, .75], [.75, 0, 0], [0, 0, .75], [0, 0, 0]])
    top = Y < 0.5
    idx = np.minimum((X * 8).astype(int), 7)
    img[top] = bars[idx][top]
    # bottom: dark-blue-grey background, grey ramp strip, scrolling stripes, moving box, frame counter
    bot = ~top
    img[bot] = [0.12, 0.12, 0.2]
    ramp = bot & (Y >= 0.5) & (Y < 0.62)
    img[ramp] = np.repeat(X[ramp][:, None], 3, axis=1)
    st = bot & (Y >= 0.62) & (Y < 0.72)
    ph = ((X * 26 - frame * 0.5) % 1.0) < 0.5
    img[st] = np.where(ph[st][:, None], 0.9, 0.05)
    # moving box (red with white border): sweeps left to right, 2 s per pass
    bx = 0.1 + 0.8 * ((frame / 50.0) % 1.0)
    by = 0.78
    box = bot & (np.abs(X - bx) < 0.07) & (np.abs(Y - by) < 0.08)
    inner = bot & (np.abs(X - bx) < 0.055) & (np.abs(Y - by) < 0.062)
    img[box] = [1, 1, 1]
    img[inner] = [0.9, 0.1, 0.1]
    # second box moves right to left, green
    bx2 = 0.9 - 0.8 * ((frame / 75.0) % 1.0)
    b2 = bot & (np.abs(X - bx2) < 0.04) & (np.abs(Y - 0.78) < 0.05)
    img[b2 & ~box] = [0.1, 0.8, 0.2]
    # binary frame counter in the bottom strip, MSB left, 8 cells
    cnt = bot & (Y >= 0.9)
    cell = np.minimum((X * 8).astype(int), 7)
    bit = (frame >> (7 - cell)) & 1
    cc = np.where(bit[..., None] == 1, np.array([1.0, 1.0, 0.2]), np.array([0.15, 0.15, 0.15]))
    # leave 6% gaps between cells
    gap = ((X * 8) % 1.0 < 0.06) | ((X * 8) % 1.0 > 0.94)
    cc[gap] = [0, 0, 0]
    img[cnt] = cc[cnt]
    return img


def sync_slots(nslots=1250):
    """Per-half-line-slot pulse width (samples at 20 MHz-equivalent in us) type map."""
    kind = np.zeros(nslots, dtype=np.int8)  # 0 none, 1 hsync, 2 eq, 3 broad
    for F in (0, 625):
        for k in range(-5, 0):
            kind[(F + k) % nslots] = 2
        for k in range(0, 5):
            kind[(F + k) % nslots] = 3
        for k in range(5, 10):
            kind[(F + k) % nslots] = 2
        for j in range(5, 310):
            kind[(F + 2 * j) % nslots] = 1
    return kind


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('--seconds', type=float, default=5.0)
    ap.add_argument('--rate', type=float, default=20e6)
    ap.add_argument('--mono', action='store_true', help='no colour-under chroma')
    ap.add_argument('--preemph', default='shelf', choices=['none', 'shelf', 'inv'])
    ap.add_argument('--chroma-gain', type=float, default=0.0025, help='RF amplitude per IRE of chroma')
    ap.add_argument('--fm-amp', type=float, default=70.0)
    ap.add_argument('--noise', type=float, default=1.2)
    ap.add_argument('--seed', type=int, default=1)
    a = ap.parse_args()
    fs = a.rate
    spl = fs * 64e-6
    assert abs(spl - round(spl)) < 1e-9
    spl = int(round(spl))
    slot = spl // 2
    fpf = 625 * spl  # samples per frame
    nframes = int(round(a.seconds * 25))
    us = lambda v: int(round(v * 1e-6 * fs))
    kind = sync_slots()
    rng = np.random.default_rng(a.seed)

    # static sync template for a frame (IRE), edges smoothed
    sync = np.zeros(1250 * slot)
    for s, k in enumerate(kind):
        w = {1: 4.7, 2: 2.35, 3: 27.3}.get(int(k))
        if w:
            sync[s * slot: s * slot + us(w)] = -300.0 / 7.0
    edge = us(0.25)
    sync = np.convolve(np.r_[sync[-edge:], sync, sync[:edge]], np.ones(edge) / edge, 'same')[edge:-edge]

    # line start sample (in frame) for each picture row; row r -> (field, line j)
    # field 1: j = 22+r//2 ; field 2: j = 23+r//2
    row_start = np.zeros(576, dtype=int)
    for r in range(576):
        if r % 2 == 0:
            row_start[r] = (2 * (22 + r // 2)) * slot
        else:
            row_start[r] = (625 + 2 * (23 + r // 2)) * slot
    x0, W = us(10.5), us(62.5) - us(10.5)
    # all lines with a hsync (for burst)
    line_starts = [(F + 2 * j) * slot for F in (0, 625) for j in range(5, 310)]
    # PAL V-switch sign per line: derived from absolute line count so it alternates every line
    # line index in frame -> slot//2 parity trick: use start/(slot) -> use per-frame line number
    # Field1 slot 2m -> line m+1 ; Field2 slot 625+2j' -> line 313 + (2*j'+1 - ... ) use floor
    def line_no(start):
        return int(round(start / spl * 2 - 0.0)) // 2  # half-line resolution index

    # preemphasis filter
    if a.preemph != 'none':
        b, aa = shelf_ba(273755.82, 13.9794, fs, 0.462088186)
        if a.preemph == 'inv':
            b, aa = aa, b

    wu = 2 * np.pi * FU / fs
    # chroma baseband LPF (U/V), ~ 500 kHz
    lp = signal.butter(2, 450e3, fs=fs, output='sos')
    lp_zi = None
    pre_zi = None
    ph_acc = 0.0
    out = open(a.out, 'wb')
    aud = []
    t_frame = np.arange(fpf)
    for fr in range(nframes):
        img = build_picture(fr)
        R, G, B = img[..., 0], img[..., 1], img[..., 2]
        Yl = 0.299 * R + 0.587 * G + 0.114 * B
        U = 0.493 * (B - Yl)
        V = 0.877 * (R - Yl)
        # upsample picture cols (1040 samples == W) already; W here equals us(62.5)-us(10.5)
        assert img.shape[1] == W, (img.shape, W)
        y = sync.copy()
        u = np.zeros(fpf)
        v = np.zeros(fpf)
        for r in range(576):
            s = row_start[r] + x0
            y[s:s + W] = 100.0 * Yl[r]
            u[s:s + W] = 100.0 * U[r]
            v[s:s + W] = 100.0 * V[r]
        # PAL V-switch: sign per line; line number via half-line-index
        vsign = np.ones(fpf)
        bu = np.zeros(fpf)
        bv = np.zeros(fpf)
        for st in line_starts:
            ln = st // spl if st < 625 * slot else None
        # build line numbers: field1 starts slots even -> line = slot/2 (+1); field2 odd -> line 313+(slot-625)//2... just alternate with slot parity of line count
        order = sorted(line_starts)
        for n, st in enumerate(order):
            # alternate every line in time order, including across fields (an odd number of
            # lines between corresponding lines is what PAL has: 625 is odd)
            sgn = 1.0 if ((st // slot - (0 if st // slot < 625 else 625)) // 2 + (0 if st < 625 * slot else 313) + fr * 625) % 2 == 0 else -1.0
            vsign[st:st + spl] = sgn
            b0, b1 = st + us(5.6), st + us(5.6) + int(round(10 / FSC * fs))  # 10 cycles
            # burst: amplitude 300 mV p-p = 21.43 IRE peak, phase +-135 deg:
            # sin(wt + 135) = U-part cos135, V-part sin135 with sign following V switch
            amp = 300.0 / 7.0 / 2.0
            bu[b0:b1] = amp * np.cos(np.deg2rad(135.0))
            bv[b0:b1] = amp * np.sin(np.deg2rad(135.0)) * sgn
        # --- chroma under -----------------------------------------------------
        t = (fr * fpf + t_frame) / fs
        if not a.mono:
            uv = np.stack([u, v])
            if lp_zi is None:
                lp_zi = np.zeros((lp.shape[0], 2, 2))
                lp_zi[:] = 0
            uvf, lp_zi = signal.sosfilt(lp, uv, axis=1, zi=lp_zi)
            uu = uvf[0] + bu
            vv = uvf[1] * vsign + bv
            # downconverted product with cos(2pi(fsc+fu)t): 0.5*(-U sin(wu t) + Vs V cos(wu t))
            # (all phase measured in absolute time; fsc phase is line-locked via t)
            sc_ph = 2 * np.pi * FSC * t
            # we need the true chroma signal then mix: do it analytically with absolute phases
            # chroma = U sin(wsc t) + V cos(wsc t); mixed with cos((wsc+wu) t) -> lower sideband
            under = 0.5 * (-uu * np.sin(wu * (fr * fpf + t_frame)) + vv * np.cos(wu * (fr * fpf + t_frame)))
            under *= a.chroma_gain * 2.0
        else:
            under = np.zeros(fpf)
        # --- luma FM -----------------------------------------------------------
        if a.preemph != 'none':
            if pre_zi is None:
                pre_zi = signal.lfilter_zi(b, aa) * y[0]
            yp, pre_zi = signal.lfilter(b, aa, y, zi=pre_zi)
        else:
            yp = y
        f = np.clip(IRE0 + HZ_IRE * yp, 2.8e6, 6.2e6)
        ph = ph_acc + np.cumsum(2 * np.pi * f / fs)
        ph_acc = ph[-1] % (2 * np.pi)
        rf = a.fm_amp * np.cos(ph) + 255.0 * under
        rf += rng.normal(0, a.noise, fpf)
        code = np.clip(np.round(128 + rf), 0, 255).astype(np.uint8)
        out.write(code.tobytes())
        if fr % 25 == 0:
            print('frame', fr, 'rf rms', rf.std(), file=sys.stderr)
    out.close()
    # audio sidecar: 48 kHz stereo, 1 kHz left / 1.5 kHz right
    dur = nframes / 25.0
    n = int(round(dur * 48000))
    tt = np.arange(n) / 48000.0
    left = 0.4 * np.sin(2 * np.pi * 1000 * tt)
    right = 0.4 * np.sin(2 * np.pi * 1500 * tt)
    pcm = (np.stack([left, right], 1) * 32767).astype('<i2')
    wavp = a.out.rsplit('.', 1)[0].rsplit('_', 1)[0] + '_audio.wav'
    with wave.open(wavp, 'wb') as w:
        w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000)
        w.writeframes(pcm.tobytes())
    print('wrote', a.out, wavp)


if __name__ == '__main__':
    main()

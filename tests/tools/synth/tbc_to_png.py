#!/usr/bin/env python3
"""Weave two fields of a tape-decode luma .tbc (u16, 1135x313 per field, PAL) into a PNG.
Usage: tbc_to_png.py luma.tbc [chroma.tbc] out.png [frame_index]   (needs numpy + ffmpeg)"""
import sys, subprocess, numpy as np
W, FL = 1135, 313
args = sys.argv[1:]
luma = args[0]; out = args[-1]
chroma = args[1] if len(args) >= 3 and not args[1].endswith('.png') and not args[1].isdigit() else None
idx = int(args[-1]) if args[-1].isdigit() else 0
if args[-1].isdigit(): out = args[-2]
Y = np.fromfile(luma, dtype='<u2').reshape(-1, FL, W)
f0, f1 = 2 * idx, 2 * idx + 1
img = np.zeros((2 * FL, W), np.uint16)
img[0::2] = Y[f0]; img[1::2] = Y[f1]
ire = (img.astype(float) - 256) / ((0xD300 - 0x0100) / (100 + 42.857)) - 42.857
g = np.clip(ire * 2.55, 0, 255).astype(np.uint8)
open('/tmp/_g.pgm', 'wb').write(b'P5 %d %d 255\n' % (W, 2 * FL) + g.tobytes())
subprocess.run(['ffmpeg', '-y', '-loglevel', 'error', '-i', '/tmp/_g.pgm', '-vf', 'scale=1135:626', out], check=True)

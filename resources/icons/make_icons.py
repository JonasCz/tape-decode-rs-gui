#!/usr/bin/env python3
"""Generates the tape-decode-gui application icon and every file made from it.

Design: a VHS-style cassette (door edge up, two reel windows, label between them). The tape leaves the door showing its brown back with the amber RF wave, folds over
at 45 degrees and runs right as five colour lines (the decoded picture) that break up into pixels
in line with the cassette's right edge. tape-decode-gui-small.svg is a simplified, pixel-aligned
32x32 redraw of the same picture for 16-32 px (window title bars, taskbars, file lists).

Windows, Linux and the README get the drawing alone on a transparent background, filling the
canvas; only the macOS icon puts it on a cream rounded tile (inset to Apple's 824/1024 grid),
as macOS icons are drawn.

Outputs, next to this script:
  tape-decode-gui.svg         full icon, 1024x1024, transparent
  tape-decode-gui-small.svg   32x32 variant, transparent
  tape-decode-gui-macos.svg   macOS icon: cream tile, inset
  png/<n>.png                 16, 24, 32 (small design), 48 .. 512 (full design), transparent
  png/macos-<n>.png           64 .. 512: the macOS icon, for the window/Dock icon set at run time
  tape-decode-gui.ico         Windows: 16-256 (BMP entries, PNG at 256)
  tape-decode-gui.icns        macOS

Run: python3 resources/icons/make_icons.py
The SVGs are plain Python; the PNG/ICO/ICNS step needs macOS (swift renders the SVGs through
AppKit, iconutil builds the .icns). Commit the regenerated files.
"""
import math, os, shutil, struct, subprocess, sys, tempfile, zlib

OUT = os.path.dirname(os.path.abspath(__file__))
NAME = "tape-decode-gui"
TITLE = "Jonas's Tape-decode GUI"
SMALL_SIZES = (16, 24, 32)                         # drawn from the small design
PNG_SIZES = SMALL_SIZES + (48, 64, 128, 256, 512)
ICO_SIZES = (16, 24, 32, 48, 64, 128, 256)
MACOS_PNG_SIZES = (64, 128, 256, 512)

CREAM, SHELL, DOOR, WIN = "#f3e7cc", "#25242b", "#45434f", "#0d0c11"
BROWN, BROWN_EDGE, AMBER = "#5b3a29", "#7a5038", "#ffb000"
RED, ORANGE, YELLOW, TEAL, BLUE = "#e2452f", "#f0932b", "#f2c230", "#1f8f8c", "#2f58d6"
LINES = [RED, ORANGE, YELLOW, TEAL, BLUE]

# --- drawing -----------------------------------------------------------------------------

def svg(body, size, inset=False):
    """inset: shrink the drawing to the macOS icon grid (824 of 1024, centred)."""
    if inset:
        body = f'<g transform="translate({size * 100 / 1024:g} {size * 100 / 1024:g}) scale(0.8046875)">\n{body}\n</g>'
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {size} {size}" width="{size}" height="{size}">\n'
            f'  <title>{TITLE}</title>\n{body.strip(chr(10))}\n</svg>\n')

def cassette(x, y, wd, label):
    """Cassette face, door edge at the top. Height = 0.56 * width."""
    r = round
    h, rx = r(wd * 0.56), r(wd * 0.03)
    dh = r(h * 0.13)
    wy, wh, ww = y + dh + r(h * 0.11), r(h * 0.60), r(wd * 0.29)
    o = [f'<rect x="{x}" y="{y}" width="{wd}" height="{h}" rx="{rx}" fill="{SHELL}"/>',
         f'<rect x="{x+rx}" y="{y}" width="{wd-2*rx}" height="{dh}" fill="{DOOR}"/>']
    for i, wx in enumerate((x + r(wd * 0.055), x + wd - r(wd * 0.055) - ww)):
        cx, cy, R = wx + ww // 2, wy + wh // 2, min(ww, wh) // 2 - r(wd * 0.012)
        o += [f'<rect x="{wx}" y="{wy}" width="{ww}" height="{wh}" rx="{rx}" fill="{WIN}"/>',
              f'<circle cx="{cx}" cy="{cy}" r="{R if i == 0 else r(R*0.74)}" fill="{BROWN}"/>',   # tape pack
              f'<circle cx="{cx}" cy="{cy}" r="{r(R*0.56)}" fill="{CREAM}"/>',                    # hub
              f'<circle cx="{cx}" cy="{cy}" r="{r(R*0.2)}" fill="{WIN}"/>']
    # label: slightly wider than tall, centred between the reels
    lw, lh = r(wd * 0.225), r(wd * 0.19)
    lx, ly = x + (wd - lw) // 2, wy + (wh - lh) // 2
    sh, m = r(lh * 0.12), r(lw * 0.1)
    o.append(f'<rect x="{lx}" y="{ly}" width="{lw}" height="{lh}" rx="{r(wd*0.012)}" fill="{CREAM}"/>')
    for k, c in enumerate(label):
        o.append(f'<rect x="{lx+m}" y="{ly + (lh - 3*sh)//2 + k*sh}" width="{lw-2*m}" height="{sh}" fill="{c}"/>')
    return "\n".join("  " + e for e in o)

def stub(x0, wd, yfold, ybot, hb, lam=46):
    """Vertical run of tape (its back) with the RF wave on it. It runs on under the folded-over part
    (drawn on top of it afterwards), so the wave disappears behind the fold instead of stopping short."""
    xc, amp, e, ytop = x0 + wd * 0.46, wd * 0.2, round(wd * 0.08), yfold - hb
    d = "M" + " L".join(f"{xc + amp*math.sin(2*math.pi*(ybot-yy)/lam):.1f} {yy}" for yy in range(ybot, ytop - 1, -3))
    # clipped to below the slanted fold edge, so nothing of it shows left of the folded-over part
    clip = f"{x0},{yfold} {x0+wd},{ytop} {x0+wd},{ybot+12} {x0},{ybot+12}"
    return "\n".join([
        f'  <clipPath id="tape-back"><polygon points="{clip}"/></clipPath>',
        f'  <g clip-path="url(#tape-back)">',
        f'  <rect x="{x0}" y="{ytop}" width="{wd}" height="{ybot-ytop+12}" fill="{BROWN}"/>',
        f'  <rect x="{x0+wd-e}" y="{ytop}" width="{e}" height="{ybot-ytop+12}" fill="{BROWN_EDGE}"/>',
        f'  <path d="{d}" fill="none" stroke="{AMBER}" stroke-width="14" stroke-linecap="butt" stroke-linejoin="round"/>',
        f'  </g>',
        f'  <polygon fill="#000000" opacity="0.3" points="{x0},{yfold} {x0+wd},{yfold} {x0+wd},{yfold+8} {x0},{yfold+16}"/>'])

def ribbon(x0, wd, ya, hb, xr, lines):
    """Picture side after the fold: horizontal colour lines, band height hb (narrower than the tape is
    wide: the folded part tilts away), from the slanted fold edge (x0+wd, ya) -> (x0, ya+hb) to xr."""
    sh, o = hb / len(lines), []
    fx = lambda y: x0 + wd - (y - ya) * wd / hb
    for k, c in enumerate(lines):
        a, b = ya + k * sh, ya + (k + 1) * sh
        o.append(f'  <polygon fill="{c}" points="{fx(a):.1f},{a:.1f} {xr},{a:.1f} {xr},{b:.1f} {fx(b):.1f},{b:.1f}"/>')
    # highlight along the fold
    o.append(f'  <polygon fill="#ffffff" opacity="0.28" points="{x0+wd},{ya} {x0},{ya+hb} {x0+26},{ya+hb} {x0+wd+26},{ya}"/>')
    return "\n".join(o)

# geometry: tape 200 wide at x 232..432; colour band 165 high from y 330; fold edge at y 495
YA, HB = 330, 165
XEND = 792   # pixels end 40px in from the cassette's right edge, like the tape is 40px in from its left
# the drawing spans y YA..948 and x 192..832: on the tile, shift it up so it sits centred;
# without the tile, scale it up to fill the canvas (32 px margin left and right)
DY = -(YA + 948) // 2 + 512
FILL = f"translate(512 512) scale({960 / 640:g}) translate(-512 {-(YA + 948) / 2:g})"

def pixel_grid(rows):
    """Break-up into pixels: one square per 'X', rows in line with the band, ending at XEND.
    Returns where the solid band ends (one gap before the first column) and the squares."""
    px = HB / len(rows)
    gap = px * 0.15
    pitch = px + gap
    x0 = XEND - px - (len(rows[0]) - 1) * pitch
    sq = [(x0 + pitch * j, YA + px * i, LINES[i]) for i, row in enumerate(rows) for j, ch in enumerate(row) if ch == "X"]
    return x0 - gap, "\n".join(f'  <rect x="{x:.1f}" y="{y:.1f}" width="{px:.1f}" height="{px:.1f}" fill="{c}"/>' for x, y, c in sq)

def full_body(tile):
    xend, squares = pixel_grid(["XX.X", "XXX.", "X.XX", "XX..", "XXX."])
    head = f'  <rect width="1024" height="1024" rx="224" fill="{CREAM}"/>\n  <g transform="translate(0 {DY})">' if tile \
        else f'  <g transform="{FILL}">'
    return f"""
{head}
  <!-- tape leaving the door: back of the tape with the RF wave -->
{stub(232, 200, YA + HB, 590, HB)}
  <!-- folded over: picture side, then quantised into pixels -->
{ribbon(232, 200, YA, HB, f"{xend:.1f}", LINES)}
{squares}
  <!-- cassette -->
{cassette(192, 590, 640, (ORANGE, RED, TEAL))}
  </g>"""

def small_body(tile):
    """32px redraw on whole pixels: four lines (top to bottom) and four pixel squares. Without the
    tile it is drawn larger, filling the canvas (30 px wide)."""
    lines = [RED, YELLOW, TEAL, BLUE]
    if not tile:
        rows = "\n".join(f'  <path d="M{12-2*k} {3+2*k} h{11+2*k} v2 h-{13+2*k} z" fill="{c}"/>' for k, c in enumerate(lines))
        sq = "\n".join(f'  <rect x="{x}" y="{y}" width="2" height="2" fill="{c}"/>'
                       for x, y, c in [(24, 3, RED), (24, 7, TEAL), (27, 5, YELLOW), (27, 9, BLUE)])
        return f"""
  <rect x="3" y="11" width="9" height="6" fill="{BROWN}"/>
  <rect x="5" y="13" width="5" height="1" fill="{AMBER}"/>
{rows}
{sq}
  <rect x="1" y="16" width="30" height="13" rx="1" fill="{SHELL}"/>
  <rect x="2" y="16" width="28" height="2" fill="{DOOR}"/>
  <circle cx="7" cy="23" r="4" fill="{CREAM}"/>
  <circle cx="25" cy="23" r="4" fill="{CREAM}"/>
  <circle cx="7" cy="23" r="1.2" fill="{WIN}"/>
  <circle cx="25" cy="23" r="1.2" fill="{WIN}"/>
  <rect x="13" y="21" width="6" height="4" fill="{CREAM}"/>
  <rect x="14" y="22" width="4" height="1" fill="{ORANGE}"/>
  <rect x="14" y="23" width="4" height="1" fill="{TEAL}"/>"""
    px = [(22, 7, RED), (22, 11, TEAL), (25, 9, YELLOW), (25, 13, BLUE)]
    rows = "\n".join(f'  <path d="M{13-2*k} {7+2*k} h{8+2*k} v2 h-{10+2*k} z" fill="{c}"/>' for k, c in enumerate(lines))
    sq = "\n".join(f'  <rect x="{x}" y="{y}" width="2" height="2" fill="{c}"/>' for x, y, c in px)
    return f"""
  <rect width="32" height="32" rx="7" fill="{CREAM}"/>
  <g transform="translate(0 -2)">
  <rect x="5" y="15" width="8" height="4" fill="{BROWN}"/>
  <rect x="7" y="16" width="4" height="1" fill="{AMBER}"/>
{rows}
{sq}
  <rect x="4" y="19" width="24" height="10" rx="1" fill="{SHELL}"/>
  <circle cx="9" cy="24" r="3" fill="{CREAM}"/>
  <circle cx="23" cy="24" r="3" fill="{CREAM}"/>
  <rect x="14" y="22" width="4" height="4" fill="{CREAM}"/>
  <rect x="14" y="24" width="4" height="1" fill="{ORANGE}"/>
  </g>"""

# --- rasterising (macOS) -------------------------------------------------------------------

# args: (svg size out.png)...; draws each SVG with AppKit into an sRGB RGBA bitmap
RENDER_SWIFT = r"""
import AppKit
let a = Array(CommandLine.arguments.dropFirst())
for i in stride(from: 0, to: a.count, by: 3) {
    let n = Int(a[i + 1])!
    guard let img = NSImage(contentsOfFile: a[i]),
          let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: n, pixelsHigh: n, bitsPerSample: 8,
              samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB,
              bytesPerRow: 0, bitsPerPixel: 0)?.retagging(with: .sRGB) else { fatalError("cannot render \(a[i])") }
    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
    img.draw(in: NSRect(x: 0, y: 0, width: n, height: n))
    NSGraphicsContext.restoreGraphicsState()
    try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: a[i + 2]))
}
"""

def render(jobs):
    """jobs: [(svg_path, size, png_path)]"""
    args = [str(v) for job in jobs for v in job]
    subprocess.run(["swift", "-", *args], input=RENDER_SWIFT.encode(), check=True)

def png_rgba(path):
    """Pixels of an 8-bit RGBA, non-interlaced PNG (what the renderer writes): rows of bytes."""
    data = open(path, "rb").read()
    pos, idat, w = 8, b"", 0
    while pos < len(data):
        n, kind = struct.unpack(">I4s", data[pos:pos + 8])
        chunk = data[pos + 8:pos + 8 + n]
        if kind == b"IHDR":
            w, h, depth, ctype, _, _, interlace = struct.unpack(">IIBBBBB", chunk)
            assert (depth, ctype, interlace) == (8, 6, 0), f"{path}: not 8-bit RGBA"
        elif kind == b"IDAT":
            idat += chunk
        pos += 12 + n
    raw, stride, rows, prev = zlib.decompress(idat), w * 4, [], bytearray(w * 4)
    for y in range(h):
        f, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - 4] if i >= 4 else 0
            b, c = prev[i], prev[i - 4] if i >= 4 else 0
            if f == 1: line[i] = (line[i] + a) & 255
            elif f == 2: line[i] = (line[i] + b) & 255
            elif f == 3: line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(bytes(line))
        prev = line
    return rows

def write_ico(path, pngs):
    """pngs: {size: png_path}. 32-bit BMP entries below 256 (any reader takes them), PNG at 256."""
    entries = []
    for s in sorted(pngs):
        if s >= 256:
            entries.append((s, open(pngs[s], "rb").read()))
            continue
        rows = png_rgba(pngs[s])
        xor = b"".join(bytes(px for i in range(0, len(r), 4) for px in (r[i+2], r[i+1], r[i], r[i+3]))
                       for r in reversed(rows))                         # BGRA, bottom-up
        and_mask = bytes(((s + 31) // 32 * 4) * s)                      # unused with 32-bit alpha
        hdr = struct.pack("<IiiHHIIiiII", 40, s, 2 * s, 1, 32, 0, len(xor) + len(and_mask), 0, 0, 0, 0)
        entries.append((s, hdr + xor + and_mask))
    out, offset = struct.pack("<HHH", 0, 1, len(entries)), 6 + 16 * len(entries)
    for s, blob in entries:
        out += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(blob), offset)
        offset += len(blob)
    open(path, "wb").write(out + b"".join(blob for _, blob in entries))

def main():
    full, small = full_body(tile=False), small_body(tile=False)
    macos = os.path.join(OUT, f"{NAME}-macos.svg")
    open(os.path.join(OUT, f"{NAME}.svg"), "w").write(svg(full, 1024))
    open(os.path.join(OUT, f"{NAME}-small.svg"), "w").write(svg(small, 32))
    open(macos, "w").write(svg(full_body(tile=True), 1024, inset=True))
    if sys.platform != "darwin":
        sys.exit("SVGs written; the PNG/ICO/ICNS step needs macOS (swift, iconutil)")

    tmp = tempfile.mkdtemp()
    try:
        inset_small = os.path.join(tmp, "inset-small.svg")
        open(inset_small, "w").write(svg(small_body(tile=True), 32, inset=True))
        os.makedirs(os.path.join(OUT, "png"), exist_ok=True)
        pngs = {s: os.path.join(OUT, "png", f"{s}.png") for s in PNG_SIZES}
        iconset = os.path.join(tmp, "AppIcon.iconset")
        os.mkdir(iconset)
        jobs = [(os.path.join(OUT, f"{NAME}{'-small' if s in SMALL_SIZES else ''}.svg"), s, p) for s, p in pngs.items()]
        jobs += [(macos, s, os.path.join(OUT, "png", f"macos-{s}.png")) for s in MACOS_PNG_SIZES]
        for pt in (16, 32, 128, 256, 512):
            for scale, suffix in ((1, ""), (2, "@2x")):
                n = pt * scale
                jobs.append((inset_small if n <= 32 else macos, n, os.path.join(iconset, f"icon_{pt}x{pt}{suffix}.png")))
        render(jobs)
        write_ico(os.path.join(OUT, f"{NAME}.ico"), {s: pngs[s] for s in ICO_SIZES})
        subprocess.run(["iconutil", "-c", "icns", iconset, "-o", os.path.join(OUT, f"{NAME}.icns")], check=True)
    finally:
        shutil.rmtree(tmp)

if __name__ == "__main__":
    main()

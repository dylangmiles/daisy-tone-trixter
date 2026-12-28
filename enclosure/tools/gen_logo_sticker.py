#!/usr/bin/env python3
"""gen_logo_sticker.py -- Tone Trixie logo: transparent PNGs + a DOMED-STICKER print file.

Source: enclosure/paint/tone-trixie-stencil.jpeg (black ink on white, 2240x1850 @ 300 dpi).

Outputs (enclosure/paint/):
  tone-trixie-logo.png            black ink, transparent background (anti-aliased)
  tone-trixie-logo-colour.png     two-colour, transparent: T stroke RED, ONE + RIXIE DARK
  tone-trixie-sticker.svg / .pdf  print file for the doming shop, 1:1 in mm:
                                    layer "background" = white vinyl inside the cut line
                                    layers "red" / "dark" = the ink, as vector paths
                                    layer "CutContour"  = magenta 0.25 pt hairline = the cut (NOT printed)
  tone-trixie-sticker-preview.png  quick look

Colour split (by connected ink piece, see DARK_IDS): the one big stroke -- crossbar, S-swoop, note-head
loop, its drips and splash dots -- is the T (RED). The letters O N E and R I X I E, the dash over the last
E and the two dots beside the E's are DARK.

Needs numpy + Pillow (Homebrew python3.10 has both) and ImageMagick `magick` (labels + morphology), and
rsvg-convert for the PDF/preview. No scipy: contours are traced here with marching squares.
  python3.10 enclosure/tools/gen_logo_sticker.py [--width-mm 55]
"""
import argparse, os, subprocess, sys, tempfile
import numpy as np
from PIL import Image

HERE  = os.path.dirname(os.path.abspath(__file__))
PAINT = os.path.join(HERE, "..", "paint")
SRC   = os.path.join(PAINT, "tone-trixie-stencil.jpeg")
sys.path.insert(0, HERE)

# Matched to the builder's actual nail polish (photo IMG_3760, white-balanced on the paint, 2026-12-28):
#   red measured #7D1714..#8B2522 (photo reads darker than life) -> deep crimson / oxblood
#   letters measured #230A06 -> warm brown-black (NOT green)
RED  = "#93272C"     # ~ Pantone 7622 C
DARK = "#3F2021"     # ~ Pantone 4975 C (warm brown-black; Black 4 C is the alternative)
CUT  = "#FF00FF"     # CutContour hairline (spot colour by convention, never printed)

# ImageMagick connected-component ids (8-connected, threshold 50%) that are the LETTERS.
#   ONE  : O quarters 7 8 9 10 · N 6 · E 5 · dot right of E 12
#   RIXIE: R 18+19 · I 17 · X 20 · I 21 · E 14 · dash over E 16 · dot after E 24
DARK_IDS = {5, 6, 7, 8, 9, 10, 12, 14, 16, 17, 18, 19, 20, 21, 24}

# STENCIL CUTS FILLED (builder, 2026-12-28): the source was drawn as a stencil, so the T stroke and the O are
# broken by thin bridges (~0.3 mm). A printed/domed/UV-DTF logo doesn't need them. Each group is re-joined by
# filling ONLY where two of its pieces come within BRIDGE_PX of each other, so no other outline changes.
#   T stroke: 2 crossbar+upper stem · 13 S-swoop + top of the oval · 28 30 31 the oval pieces
#   (29, just outside the oval's right edge, is a SEPARATE splash blob -- not part of the group)
#   O (of ONE): the four quarters 7 8 9 10 (its centre hole stays open)
#   (builder: 5 cuts in the T -- 1 in the stem, 4 in the note-head oval -- and 4 in the O; the separate dots,
#    blobs and streaks stay separate.) Radius = smallest that joins each group into ONE piece (measured).
BRIDGE_GROUPS = [({2, 13, 28, 30, 31}, 24), ({7, 8, 9, 10}, 26)]   # joins at 22 / 26 px (measured)

CLOSE_MM  = 6.0      # merge splash dots + round the inner corners of the cut outline
OFFSET_MM = 2.0      # white border from the ink out to the cut line


def magick(*args):
    subprocess.run(["magick", *args], check=True, capture_output=True)


def labels_of(mask_png, tmp):
    out = os.path.join(tmp, "labels.png")
    magick(mask_png, "-define", "connected-components:area-threshold=0",
           "-define", "connected-components:verbose=true",
           "-connected-components", "8", "-depth", "16", out)
    return np.array(Image.open(out)).astype(np.int32)


def morph(mask, op, radius, tmp, name):
    """Binary morphology through ImageMagick (fast disk kernels). mask: bool array."""
    a = os.path.join(tmp, name + "_in.png"); b = os.path.join(tmp, name + "_out.png")
    Image.fromarray((mask * 255).astype(np.uint8)).save(a)
    magick(a, "-morphology", op, f"Disk:{radius:.1f}", b)
    return np.array(Image.open(b).convert("L")) > 127


def fill_holes(mask, tmp):
    """Fill enclosed background: flood the outside from a padded corner."""
    a = os.path.join(tmp, "fh_in.png"); b = os.path.join(tmp, "fh_out.png")
    pad = np.pad(mask, 2)
    Image.fromarray((pad * 255).astype(np.uint8)).save(a)
    magick(a, "-fill", "red", "-draw", "color 0,0 floodfill", b)
    rgb = np.array(Image.open(b).convert("RGB"))
    outside = (rgb[..., 0] > 200) & (rgb[..., 1] < 60)
    return (~outside)[2:-2, 2:-2]


# ---------------------------------------------------------------- marching squares -> closed loops
def trace(field, level=0.5):
    """Iso-contours of a 2-D float field as closed polylines (pixel coords, x right / y down)."""
    f = np.pad(field.astype(np.float64), 1)          # pad with 0 so every contour closes
    tl, tr, br, bl = f[:-1, :-1], f[:-1, 1:], f[1:, 1:], f[1:, :-1]
    case = ((tl > level) << 3) | ((tr > level) << 2) | ((br > level) << 1) | (bl > level)
    ys, xs = np.nonzero((case != 0) & (case != 15))

    def interp(a, b):
        d = b - a
        return np.where(np.abs(d) < 1e-12, 0.5, (level - a) / np.where(d == 0, 1, d))

    # edge points: T(op), R(ight), B(ottom), L(eft) -- in padded coords, then shift back by -1
    pts = {}
    def edge(e, y, x):
        if e == 'T': t = interp(tl[y, x], tr[y, x]); return (x + t, y)
        if e == 'R': t = interp(tr[y, x], br[y, x]); return (x + 1, y + t)
        if e == 'B': t = interp(bl[y, x], br[y, x]); return (x + t, y + 1)
        t = interp(tl[y, x], bl[y, x]); return (x, y + t)
    # segment table: oriented so that "inside" (> level) is on the LEFT going along
    table = {1: [('L', 'B')], 2: [('B', 'R')], 3: [('L', 'R')], 4: [('R', 'T')],
             6: [('B', 'T')], 7: [('L', 'T')], 8: [('T', 'L')], 9: [('T', 'B')],
             11: [('T', 'R')], 12: [('R', 'L')], 13: [('R', 'B')], 14: [('B', 'L')]}
    nxt = {}
    for y, x in zip(ys.tolist(), xs.tolist()):
        c = int(case[y, x])
        if c in (5, 10):                               # saddle: decide by the centre value
            centre = (tl[y, x] + tr[y, x] + br[y, x] + bl[y, x]) / 4 > level
            if c == 5:
                segs = [('L', 'T'), ('R', 'B')] if centre else [('L', 'B'), ('R', 'T')]
            else:
                segs = [('T', 'R'), ('B', 'L')] if centre else [('T', 'L'), ('B', 'R')]
        else:
            segs = table[c]
        for a, b in segs:
            ka = (a, y, x); kb = (b, y, x)
            # canonical edge keys shared between neighbouring cells
            def key(k):
                e, yy, xx = k
                if e == 'B': return ('h', yy + 1, xx)
                if e == 'T': return ('h', yy, xx)
                if e == 'R': return ('v', yy, xx + 1)
                return ('v', yy, xx)
            pa, pb = key(ka), key(kb)
            pts.setdefault(pa, edge(a, y, x)); pts.setdefault(pb, edge(b, y, x))
            nxt[pa] = pb
    loops, seen = [], set()
    for start in list(nxt):
        if start in seen: continue
        loop, k = [], start
        while k not in seen and k in nxt:
            seen.add(k); px, py = pts[k]; loop.append((px - 1, py - 1)); k = nxt[k]
        if len(loop) >= 3: loops.append(loop)
    return loops


def rdp(points, eps):
    """Ramer-Douglas-Peucker on a closed loop (keeps shape, drops collinear-ish points)."""
    p = np.asarray(points)
    if len(p) < 8: return p
    def _r(a):
        if len(a) < 3: return a
        s, e = a[0], a[-1]; d = e - s; n = np.hypot(*d)
        dist = (np.abs(d[0] * (a - s)[:, 1] - d[1] * (a - s)[:, 0]) / n) if n > 0 else np.hypot(*(a - s).T)
        i = int(np.argmax(dist))
        if dist[i] > eps:
            return np.vstack([_r(a[:i + 1])[:-1], _r(a[i:])])
        return np.vstack([s, e])
    half = len(p) // 2
    return np.vstack([_r(p[:half + 1])[:-1], _r(np.vstack([p[half:], p[:1]]))[:-1]])


def path_d(loops, scale, ox, oy, eps):
    out = []
    for lp in loops:
        q = rdp(lp, eps)
        if len(q) < 3: continue
        out.append("M" + " L".join(f"{(x - ox) * scale:.3f} {(y - oy) * scale:.3f}" for x, y in q) + " Z")
    return " ".join(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--width-mm", type=float, default=55.0, help="finished sticker width (cut line), mm")
    args = ap.parse_args()

    grey = np.array(Image.open(SRC).convert("L")).astype(np.float64) / 255.0
    ink = np.clip((0.85 - grey) / 0.7, 0, 1)            # anti-aliased coverage, 0..1
    H, W = ink.shape

    with tempfile.TemporaryDirectory() as tmp:
        mpng = os.path.join(tmp, "mask.png")
        Image.fromarray(((ink > 0.5) * 255).astype(np.uint8)).save(mpng)
        lab = labels_of(mpng, tmp)
        ids = set(np.unique(lab[ink > 0.5]).tolist())
        assert DARK_IDS <= ids, f"component ids changed: {sorted(DARK_IDS - ids)} missing -- re-check DARK_IDS"
        # ---- fill the stencil bridges (see BRIDGE_GROUPS) ----
        filled = np.zeros_like(ink, bool)
        for gi, (grp, r) in enumerate(BRIDGE_GROUPS):
            gmask_full = np.isin(lab, list(grp)) & (ink > 0.5)
            yy, xx = np.nonzero(gmask_full)                  # work in the group's own box (+ margin): faster
            y0, y1 = max(yy.min() - 2*r, 0), min(yy.max() + 2*r, ink.shape[0])
            x0, x1 = max(xx.min() - 2*r, 0), min(xx.max() + 2*r, ink.shape[1])
            L, G = lab[y0:y1, x0:x1], gmask_full[y0:y1, x0:x1]
            near = sum(morph(L == cid, "Dilate", r, tmp, f"b{gi}_{cid}").astype(np.int16) for cid in grp)
            new = morph(G, "Close", r, tmp, f"bc{gi}") & (near >= 2) & ~G
            # check: the group alone is now ONE connected piece
            chk = os.path.join(tmp, f"chk{gi}.png")
            Image.fromarray(((G | new) * 255).astype(np.uint8)).save(chk)
            n = len(set(np.unique(labels_of(chk, tmp)[G]).tolist()))
            assert n == 1, f"stencil bridges not all closed for {sorted(grp)}: {n} pieces -- raise its radius"
            filled[y0:y1, x0:x1] |= new
            lab[y0:y1, x0:x1][new] = min(grp)               # bridge takes its group's colour
        ink = np.maximum(ink, filled.astype(np.float64))
        dark_core = np.isin(lab, list(DARK_IDS)) & (ink > 0.5)
        red_core = (ink > 0.5) & ~dark_core
        # grow each colour a few px so the anti-aliased edge pixels get the right colour
        dark_zone = morph(dark_core, "Dilate", 4, tmp, "dz")
        red_zone = morph(red_core, "Dilate", 4, tmp, "rz") & ~dark_zone | (red_core & ~dark_core)

        # ---- PNGs (transparent) ----
        a8 = (ink * 255).astype(np.uint8)
        blk = np.zeros((H, W, 4), np.uint8); blk[..., 3] = a8
        Image.fromarray(blk).save(os.path.join(PAINT, "tone-trixie-logo.png"), dpi=(300, 300))
        col = np.zeros((H, W, 4), np.uint8)
        for zone, hexc in ((red_zone, RED), (dark_zone, DARK)):
            rgb = [int(hexc[i:i + 2], 16) for i in (1, 3, 5)]
            col[zone, :3] = rgb
        col[..., 3] = a8
        Image.fromarray(col).save(os.path.join(PAINT, "tone-trixie-logo-colour.png"), dpi=(300, 300))

        # ---- cut outline: close (merge dots), offset, fill holes ----
        ys, xs = np.nonzero(ink > 0.5)
        ink_w_px = xs.max() - xs.min()
        # first guess of scale from the ink width; refined after the outline exists
        # morphology at 1/DS resolution (disk kernels of ~150 px are too slow full-size); 1/4 = ~0.1 mm/px
        DS = 4
        px_per_mm = ink_w_px / (args.width_mm - 2 * OFFSET_MM) / DS
        pad = int((CLOSE_MM + OFFSET_MM + 2) * px_per_mm)
        small = np.array(Image.fromarray((ink * 255).astype(np.uint8)).resize(
            (W // DS, H // DS), Image.BOX)) > 100
        big = np.pad(small, pad)
        shape = morph(big, "Close", CLOSE_MM * px_per_mm, tmp, "cl")
        shape = morph(shape, "Dilate", OFFSET_MM * px_per_mm, tmp, "of")
        shape = fill_holes(shape, tmp)
        # soften the stair-steps, then trace; map back to full-res ink coords
        sm = np.array(Image.fromarray((shape * 255).astype(np.uint8)).resize(
            (shape.shape[1] * 2, shape.shape[0] * 2), Image.BICUBIC)).astype(np.float64) / 255.0
        cut_loops = [[(x / 2 * DS - pad * DS, y / 2 * DS - pad * DS) for x, y in lp] for lp in trace(sm)]
        cut = np.asarray(max(cut_loops, key=len))            # one outer cut only
        # smooth the cut: circular moving average over ~0.8 mm of outline (kills stair-steps)
        k = max(3, int(0.8 / (1 / (px_per_mm * DS)) / 1))   # window in full-res px of arc
        step = np.hypot(*np.diff(cut, axis=0).T).mean()
        win = max(3, int(k / max(step, 1e-6)) | 1)
        kern = np.ones(win) / win
        cut = np.stack([np.convolve(np.r_[c[-win:], c, c[:win]], kern, 'same')[win:-win] for c in cut.T], 1)
        mm_per_px = args.width_mm / (cut[:, 0].max() - cut[:, 0].min())   # cut line = requested width
        ox, oy = cut[:, 0].min(), cut[:, 1].min()            # cut-shape origin in ink coords
        Wmm = args.width_mm; Hmm = (cut[:, 1].max() - oy) * mm_per_px
        cut_loops = [cut.tolist()]

        red_d = path_d(trace(ink * red_zone), mm_per_px, ox, oy, 0.35)
        dark_d = path_d(trace(ink * dark_zone), mm_per_px, ox, oy, 0.35)
        cut_d = path_d(cut_loops, mm_per_px, ox, oy, 0.6)

    m = 3.0                                                   # page margin around the sticker, mm
    svg = f'''<?xml version="1.0" encoding="UTF-8"?>
<svg xmlns="http://www.w3.org/2000/svg" width="{Wmm + 2*m:.2f}mm" height="{Hmm + 2*m:.2f}mm"
     viewBox="{-m:.2f} {-m:.2f} {Wmm + 2*m:.2f} {Hmm + 2*m:.2f}">
  <title>Tone Trixie domed sticker - {Wmm:.1f} x {Hmm:.1f} mm, 1:1</title>
  <g id="background"><path d="{cut_d}" fill="#FFFFFF"/></g>
  <g id="red" fill="{RED}"><path d="{red_d}" fill-rule="evenodd"/></g>
  <g id="dark" fill="{DARK}"><path d="{dark_d}" fill-rule="evenodd"/></g>
  <g id="CutContour"><path d="{cut_d}" fill="none" stroke="{CUT}" stroke-width="0.0882"/></g>
</svg>
'''
    svg_path = os.path.join(PAINT, "tone-trixie-sticker.svg")
    with open(svg_path, "w") as fh:
        fh.write(svg)
    subprocess.run(["rsvg-convert", "-f", "pdf", svg_path, "-o", svg_path[:-4] + ".pdf"], check=True)
    subprocess.run(["rsvg-convert", "-f", "png", "-w", "1400", "-b", "#d9d9d9", svg_path,
                    "-o", os.path.join(PAINT, "tone-trixie-sticker-preview.png")], check=True)
    print(f"sticker {Wmm:.1f} x {Hmm:.1f} mm  ({1/mm_per_px:.1f} px/mm source)  -> {os.path.relpath(PAINT)}")

    # ================================================================ UV DTF (raised UV transfer) =========
    # FACE SIZE (builder, 2026-12-28): the logo spans the top face -- size + centre from gen_logo_layout.placement()
    # (drilling-template outline inset by LOGO_MARGIN). NO background, NO cut line: UV DTF transfers only the ink.
    # Ink is KNOCKED OUT over every top-face hole + clearance (gen_logo_layout.keepouts()), so it goes on in one
    # piece and nothing is trimmed on the box. Separate solid-black VARNISH layer = where to build the raised gloss.
    import gen_logo_layout as lay
    ix0, iy0 = (xs.min() - ox) * mm_per_px, (ys.min() - oy) * mm_per_px
    iw, ih = (xs.max() - xs.min()) * mm_per_px, (ys.max() - ys.min()) * mm_per_px
    assert abs(iw / ih - lay.LOGO_ASPECT) < 0.01, f"artwork aspect {iw/ih:.4f} != gen_logo_layout.LOGO_ASPECT"
    cx, cy, W, H = lay.placement()
    k = W / iw                                              # sticker-scale mm -> face mm
    mg = 1.0
    LW, LH = W + 2 * mg, H + 2 * mg
    A = lambda x: mg + (x - (cx - W / 2))                   # enclosure frame -> artboard (y down)
    B = lambda y: mg + ((cy + H / 2) - y)

    def circ(x, y, r):
        return (f"M{x - r:.3f} {y:.3f} A{r:.3f} {r:.3f} 0 1 0 {x + r:.3f} {y:.3f} "
                f"A{r:.3f} {r:.3f} 0 1 0 {x - r:.3f} {y:.3f} Z")
    holes = []
    for sh in lay.keepouts():
        if sh[0] == "circle":
            _, x, y, d = sh; holes.append(circ(A(x), B(y), d / 2))
        elif sh[0] == "rect":
            _, x, y, w, h = sh
            holes.append(f"M{A(x):.3f} {B(y + h):.3f} h{w:.3f} v{h:.3f} h{-w:.3f} Z")
        else:                                               # stadium: shaft travel slot widened to the washer
            _, x, y0, y1, d = sh; r = d / 2; ya, yb = B(y1), B(y0)
            holes.append(f"M{A(x) - r:.3f} {ya:.3f} A{r:.3f} {r:.3f} 0 0 1 {A(x) + r:.3f} {ya:.3f} "
                         f"L{A(x) + r:.3f} {yb:.3f} A{r:.3f} {r:.3f} 0 0 1 {A(x) - r:.3f} {yb:.3f} Z")
    clip = (f'<clipPath id="knockout" clipPathUnits="userSpaceOnUse"><path clip-rule="evenodd" '
            f'd="M-1 -1 H{LW + 1:.3f} V{LH + 1:.3f} H-1 Z {" ".join(holes)}"/></clipPath>')
    place = f'translate({mg:.3f} {mg:.3f}) scale({k:.6f}) translate({-ix0:.4f} {-iy0:.4f})'
    ink_g = (f'<g clip-path="url(#knockout)"><g transform="{place}">'
             f'<g id="red" fill="{RED}"><path d="{red_d}" fill-rule="evenodd"/></g>'
             f'<g id="dark" fill="{DARK}"><path d="{dark_d}" fill-rule="evenodd"/></g></g></g>')
    var_g = (f'<g clip-path="url(#knockout)"><g transform="{place}"><g id="varnish" fill="#000000">'
             f'<path d="{red_d}" fill-rule="evenodd"/><path d="{dark_d}" fill-rule="evenodd"/></g></g></g>')
    tag = "face"

    def write(name, body, w, h, viewbox, dpi=600, png=True):
        p = os.path.join(PAINT, name + ".svg")
        with open(p, "w") as fh:
            fh.write(f'<?xml version="1.0" encoding="UTF-8"?>\n<svg xmlns="http://www.w3.org/2000/svg" '
                     f'xmlns:xlink="http://www.w3.org/1999/xlink" width="{w:.3f}mm" height="{h:.3f}mm" '
                     f'viewBox="{viewbox}">\n  <defs>{clip}</defs>\n  {body}\n</svg>\n')
        subprocess.run(["rsvg-convert", "-f", "pdf", p, "-o", p[:-4] + ".pdf"], check=True)
        if png:   # transparent PNG at true size + DPI tag (rsvg sizes mm -> px at --dpi)
            q = p[:-4] + ".png"
            subprocess.run(["rsvg-convert", "-f", "png", "-d", str(dpi), "-p", str(dpi), p, "-o", q], check=True)
            magick(q, "-units", "PixelsPerInch", "-density", str(dpi), q)

    vb = f"0 0 {LW:.3f} {LH:.3f}"
    write(f"tone-trixie-uvdtf-{tag}", ink_g, LW, LH, vb)
    write(f"tone-trixie-uvdtf-{tag}-varnish", var_g, LW, LH, vb)

    # A3 gang sheet (a face-size logo is too big for more than one per A4): as many as fit, 6 mm apart.
    PW, PH, gap = 297.0, 420.0, 6.0
    nx, ny = int((PW - 10 + gap) // (LW + gap)), int((PH - 10 + gap) // (LH + gap))
    x0 = (PW - (nx * LW + (nx - 1) * gap)) / 2; y0 = (PH - (ny * LH + (ny - 1) * gap)) / 2
    uses = "\n  ".join(f'<use xlink:href="#logo" transform="translate({x0 + i*(LW+gap):.3f} {y0 + j*(LH+gap):.3f})"/>'
                        for j in range(ny) for i in range(nx))
    write(f"tone-trixie-uvdtf-{tag}-A3-x{nx*ny}", f'<defs><g id="logo">{ink_g}</g></defs>\n  {uses}',
          PW, PH, f"0 0 {PW} {PH}", dpi=300)
    print(f"uv dtf  face: ink {W:.1f} x {H:.1f} mm (x{k:.3f} of the sticker), {len(holes)} knock-outs; "
          f"A3 gang sheet {nx} x {ny} = {nx*ny}")
    subprocess.run([sys.executable, os.path.join(HERE, "gen_logo_layout.py")], check=True)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""gen_logo_layout.py -- where the Tone Trixie logo sits on the TOP FACE, and what it has to clear.

Placement (builder, 2026-12-28): the logo spans the whole top face -- its box is the top-face outline from the
drilling template (enclosure.EXT_W x EXT_D, centred on the box centre) inset by LOGO_MARGIN, scaled to fit and
centred. It may run over the OLED window and the other panel parts; the transfer is KNOCKED OUT (ink removed)
over every hole plus a clearance, so nothing has to be trimmed on the box.

  placement()  -> (cx, cy, W, H)   logo INK box in the enclosure frame (mm, X right, Y from the FRONT)
  keepouts()   -> list of shapes   ("circle", x, y, d) / ("rect", x, y, w, h) / ("slot", x, y0, y1, d)
  python3.10 enclosure/tools/gen_logo_layout.py   -> enclosure/out/logo_layout.svg (+ _preview.png)

Imported by gen_logo_sticker.py, which builds the face-size UV DTF files from the same numbers.
"""
import os, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import enclosure as e

LOGO_ASPECT = 51.0 / 44.4      # ink width / height (fixed by the artwork; checked in gen_logo_sticker)
LOGO_MARGIN = 6.0              # mm in from the top-face outline (1590XX top edges are rounded)

# Clearance rings for what sits ON the top face (ink is removed inside these):
FS_KEEPOUT_D  = 18.0           # footswitch Ø12 hole -> nut + washer (~Ø16) + 1 mm
LED_KEEPOUT_D = 5.0            # Ø3 LED -> lens + 1 mm
OLED_CLEAR    = 1.0            # window 33x17 + 1 mm all round
ENC_WASHER_D  = 14.0           # encoder nut/washer around the shaft (the Ø24.5 knob hides the rest)


def placement():
    W_max, H_max = e.EXT_W - 2 * LOGO_MARGIN, e.EXT_D - 2 * LOGO_MARGIN
    H = min(H_max, W_max / LOGO_ASPECT); W = H * LOGO_ASPECT
    return e.BOX_W / 2, e.BOX_D / 2, W, H


def keepouts():
    k = [("circle", x, y, FS_KEEPOUT_D) for x, y in e.FOOTSW]
    k += [("circle", x, y, LED_KEEPOUT_D) for x, y in e.LEDS]
    ox, oy = e.OLED_CTR
    k.append(("rect", ox - e.OLED_W / 2 - OLED_CLEAR, oy - e.OLED_H / 2 - OLED_CLEAR,
              e.OLED_W + 2 * OLED_CLEAR, e.OLED_H + 2 * OLED_CLEAR))
    ex, ey = e.ENCODER
    k.append(("slot", ex, ey - e.ENC_SLOT_FWD, ey, ENC_WASHER_D))   # shaft travels forward in its slot
    return k


def main():
    import base64
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "..", "out", "logo_layout.svg")
    logo = os.path.join(here, "..", "paint", "tone-trixie-uvdtf-face.png")
    cx, cy, W, H = placement()
    m = 8.0
    PW, PH = e.EXT_W + 2 * m, e.EXT_D + 2 * m
    X = lambda x: m + (x - (e.BOX_W - e.EXT_W) / 2)          # enclosure x -> page (ext outline at m)
    Y = lambda y: m + (e.BOX_D + (e.EXT_D - e.BOX_D) / 2 - y)  # enclosure y (front=0) -> page (front at bottom)
    s = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{PW:.1f}mm" height="{PH:.1f}mm" viewBox="0 0 {PW:.1f} {PH:.1f}">',
         '<style>text{font-family:sans-serif;font-size:2.6px;fill:#444}</style>',
         f'<rect width="{PW:.1f}" height="{PH:.1f}" fill="#fff"/>',
         f'<rect x="{m}" y="{m}" width="{e.EXT_W}" height="{e.EXT_D}" rx="4" fill="#f4f1ea" stroke="#999" stroke-width="0.3"/>',
         f'<rect x="{X(cx - W/2):.2f}" y="{Y(cy + H/2):.2f}" width="{W:.2f}" height="{H:.2f}" fill="none" '
         f'stroke="#06c" stroke-width="0.25" stroke-dasharray="2 1"/>']
    if os.path.exists(logo):
        b64 = base64.b64encode(open(logo, "rb").read()).decode()
        s.append(f'<image x="{X(cx - W/2):.2f}" y="{Y(cy + H/2):.2f}" width="{W:.2f}" height="{H:.2f}" '
                 f'href="data:image/png;base64,{b64}"/>')
    for sh in keepouts():                                       # holes + clearance, dashed
        if sh[0] == "circle":
            _, x, y, d = sh
            s.append(f'<circle cx="{X(x):.2f}" cy="{Y(y):.2f}" r="{d/2:.2f}" fill="none" stroke="#111" stroke-width="0.25" stroke-dasharray="1 0.6"/>')
        elif sh[0] == "rect":
            _, x, y, w, h = sh
            s.append(f'<rect x="{X(x):.2f}" y="{Y(y + h):.2f}" width="{w:.2f}" height="{h:.2f}" fill="none" stroke="#111" stroke-width="0.25" stroke-dasharray="1 0.6"/>')
        else:
            _, x, y0, y1, d = sh
            s.append(f'<line x1="{X(x):.2f}" y1="{Y(y0):.2f}" x2="{X(x):.2f}" y2="{Y(y1):.2f}" stroke="#111" '
                     f'stroke-width="{d:.2f}" stroke-linecap="round" stroke-opacity="0.12"/>')
    ex, ey = e.ENCODER                                          # knob ghost, dotted
    s.append(f'<circle cx="{X(ex):.2f}" cy="{Y(ey):.2f}" r="{e.KNOB_DIA/2:.2f}" fill="none" stroke="#777" stroke-width="0.25" stroke-dasharray="0.4 0.8"/>')
    s.append(f'<text x="{m}" y="{m - 2.5}">Top face {e.EXT_W:g} x {e.EXT_D:g} mm · logo ink {W:.1f} x {H:.1f} mm, '
             f'{LOGO_MARGIN:g} mm inside the edge · dashed = knock-outs (ink removed) · dotted = knob</text>')
    s.append('</svg>')
    with open(out, "w") as fh:
        fh.write("\n".join(s))
    subprocess.run(["rsvg-convert", "-f", "png", "-w", "1400", out, "-o", out[:-4] + "_preview.png"], check=True)
    print(f"logo ink {W:.1f} x {H:.1f} mm centred at ({cx:g}, {cy:g}) -> {os.path.relpath(out)}")


if __name__ == "__main__":
    main()

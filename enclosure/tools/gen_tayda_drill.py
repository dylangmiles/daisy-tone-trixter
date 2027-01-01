#!/usr/bin/env python3
"""gen_tayda_drill.py -- Tayda Manufacturing Center (drill.taydakits.com) coordinates for the
Tayda 1590XX-style box (A-5161), from enclosure.py (single source of truth).

Tayda conventions (from their drill tool, 2026-12-30):
  * every position is mm from the CENTRE of that side, +X right, +Y up, as drawn in their unfolded net
    (Side A = face, B above it, C left, D below, E right), viewed from OUTSIDE;
  * add 0.4 mm to every diameter for the powder coat (they drill first, then coat); min hole 3 mm;
  * rectangles via the Shapes tab (Rectangle: centre X/Y, width, height; no corner radius) or LINES.
⚠ Tayda draws the 1590XX PORTRAIT (builder, 2026-12-31): their X runs along the SHORT (121) side and Y along
the LONG (145) side. So our layout is ROTATED 90°: Tayda X = our y - BOX_D/2 (rear = +X, right), Tayda Y =
-(our x - BOX_W/2) (player-left = up). Sides: E (right) = REAR wall (jacks), B (top) = LEFT wall (HP),
D (bottom) = RIGHT wall (GND), C (left) = front wall (nothing). Face print is rotated 90° CW to match.
Side heights: a hole's depth below the FACE OUTER surface is kept the same as on the Hammond board stack
(the board hangs from the face): d = (CAVITY_H - z) + TAYDA_FACE_T. Tayda side (body) height 35.4
(33.2 inside + 2.2 face) -> centre 17.7 from the face. On B, +Y is AWAY from the face (toward the lid);
on C, +X is toward the face; on E, +X is away from the face.
The IN B combo (O24 across the lid seam) gets only a centre PILOT; open it to O24 by hand with the lid on.
Its UPPER M3 screw (body wall) is drilled; the LOWER one falls in the lid edge and is marked from the real part.
"""
import os, sys
sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import enclosure as e

COAT = 0.4
OLED_R = 3.0             # OLED window corner radius, finished (builder, 2026-12-31)
PILOT_D = 3.6            # combo centre pilot (enters as 4.0 with the coat); wholly in the body wall
TAYDA_FACE_T = 2.2
TAYDA_SIDE_H = 33.2 + TAYDA_FACE_T          # 35.4
CX, CY = e.BOX_W / 2, e.BOX_D / 2

def fx(x): return x - CX          # our frame, centred
def fy(y): return y - CY
def TX(x, y): return fy(y)        # Tayda face X  (our rear = +X)
def TY(x, y): return -fx(x)       # Tayda face Y  (our player-left = +Y)
def depth(z): return (e.CAVITY_H - z) + TAYDA_FACE_T     # below the face outer surface
def f(v): return f"{v + 0.0:.2f}".replace("-0.00", "0.00")

holes, lines, notes = [], [], []
# ---- Side A: face
for i, (x, y) in enumerate(e.FOOTSW):
    holes.append(("A", f"footswitch {'L' if i == 0 else 'R'}", e.FS_DIA, TX(x, y), TY(x, y)))
for i, (x, y) in enumerate(e.LEDS):
    holes.append(("A", f"LED {i+1}", e.LED_DIA, TX(x, y), TY(x, y)))
ex, ey = e.ENCODER
holes.append(("A", "encoder shaft (slot rear end)", e.ENC_DIA, TX(ex, ey), TY(ex, ey)))
holes.append(("A", "encoder slot front end", e.ENC_DIA, TX(ex, ey - e.ENC_SLOT_FWD), TY(ex, ey - e.ENC_SLOT_FWD)))
shapes = []   # (side, name, centre X, centre Y, width (Tayda X), height (Tayda Y)) -- Tayda "Rectangle" shape
r = (e.ENC_DIA + COAT) / 2
for sy, nm in ((r, "left"), (-r, "right")):
    lines.append(("A", f"encoder slot edge ({nm})", TX(ex, ey - e.ENC_SLOT_FWD), TY(ex, ey) + sy, TX(ex, ey), TY(ex, ey) + sy))
ox, oy = e.OLED_CTR
# rotated: the 33 side runs along Tayda Y, the 17 side along Tayda X. Rounded corners = 4 corner holes + 4
# tangent lines (Tayda shapes have no radius). Finished radius OLED_R; cut radius OLED_R + COAT/2.
# A 3 mm radius does not clip the active area (29.42 x 14.7): its corner stays ~0.8 mm inside the arc.
cx_, cy_ = TX(ox, oy), TY(ox, oy)
hw, hh = (e.OLED_H + COAT) / 2, (e.OLED_W + COAT) / 2
rc = OLED_R + COAT / 2
ix, iy = hw - rc, hh - rc                     # corner-hole centres, from the window centre
for sx, sy, nm in ((-1, 1, "front-left"), (1, 1, "rear-left"), (1, -1, "rear-right"), (-1, -1, "front-right")):
    holes.append(("A", f"OLED corner R{OLED_R:g} ({nm})", 2 * OLED_R, cx_ + sx * ix, cy_ + sy * iy))
lines.append(("A", "OLED edge (front)", cx_ - hw, cy_ - iy, cx_ - hw, cy_ + iy))
lines.append(("A", "OLED edge (rear)",  cx_ + hw, cy_ - iy, cx_ + hw, cy_ + iy))
lines.append(("A", "OLED edge (right)", cx_ - ix, cy_ - hh, cx_ + ix, cy_ - hh))
lines.append(("A", "OLED edge (left)",  cx_ - ix, cy_ + hh, cx_ + ix, cy_ + hh))
# ---- Side B: rear wall (jacks)
for ref, label, x, dia, kind, z in e.REAR:
    if kind == "combo":
        notes.append(f"{label} combo O{dia:.0f} at face-x {fx(x):+.1f}, {depth(z):.2f} below the face: only a PILOT is drilled "
                     f"by Tayda; open it to O{dia:.0f} by hand with the LID ON (step drill centres in the pilot)")
        holes.append(("E", f"{label} combo PILOT (centre only)", PILOT_D, depth(z) - TAYDA_SIDE_H / 2, -fx(x), depth(z)))
        # Diagonal M3 pair, same sense as gen_template: +DX goes UP (toward the face), -DX goes DOWN (into the
        # lid edge). Only the upper one is in the body wall -> Tayda drills it; the lower one is marked by hand.
        sz = z + e.COMBO_SCREW_DY
        holes.append(("E", f"{label} combo M3 screw (upper, body wall)", e.COMBO_SCREW_D,
                      depth(sz) - TAYDA_SIDE_H / 2, -fx(x + e.COMBO_SCREW_DX), depth(sz)))
        continue
    holes.append(("E", label, dia, depth(z) - TAYDA_SIDE_H / 2, -fx(x), depth(z)))   # E: +X away from face
# ---- Side B (top of the net): our LEFT wall (HP). Face edge at B's BOTTOM; +Y away from the face.
for ref, label, y, dia, kind, z in e.LEFT:
    holes.append(("B", label, dia, fy(y), depth(z) - TAYDA_SIDE_H / 2, depth(z)))
# ---- Side D (bottom of the net): our RIGHT wall (GND). Face edge at D's TOP; -Y away from the face.
for ref, label, y, dia, kind, z in e.RIGHT:
    holes.append(("D", label, dia, fy(y), TAYDA_SIDE_H / 2 - depth(z), depth(z)))

out = []
out.append("# Tayda drill coordinates — Tone Trixie on the Tayda 1590XX-style box (A-5161)\n")
out.append("Generated by `enclosure/tools/gen_tayda_drill.py` from `enclosure.py`. **Type these into the Tayda drill tool.**\n")
out.append("- mm from the **centre of each side**, +X right, +Y up, in Tayda's unfolded net viewed from outside.")
out.append(f"- Diameters already include **+{COAT} mm** for the powder coat (enter them as shown).")
out.append("- ⚠ Tayda draws the 1590XX **portrait** (long side vertical), so the layout is **rotated 90°**: the jack wall is on the RIGHT.")
out.append("- Sides: **A** = face · **E** (right) = rear wall (jacks) · **B** (top) = left wall (HP) · **D** (bottom) = right wall (GND) · C = front (nothing).")
out.append("- Check in the preview: footswitches on the LEFT of the face (front), OLED + encoder on the RIGHT (rear); jacks on E in the half AWAY from the face; nothing turns red.\n")
out.append("## Holes\n")
out.append("| Side | Part | Ø enter | X | Y | check: depth below face |")
out.append("|---|---|---|---|---|---|")
for h in holes:
    side, name, dia, X, Y = h[:5]
    d = f"{h[5]:.2f}" if len(h) > 5 else "—"
    out.append(f"| {side} | {name} | **{dia + COAT:.2f}** | {f(X)} | {f(Y)} | {d} |")
out.append("\n## Lines (Side A) — Lines tab\n")
out.append("| Part | X1 | Y1 | X2 | Y2 |")
out.append("|---|---|---|---|---|")
for side, name, x1, y1, x2, y2 in lines:
    out.append(f"| {name} | {f(x1)} | {f(y1)} | {f(x2)} | {f(y2)} |")
if shapes:
    out.append("\n## Shapes (Side A) — Shapes tab, Type = Rectangle\n")
    out.append("| Part | Center X | Center Y | Width | Height |")
    out.append("|---|---|---|---|---|")
    for side, name, cx, cy, w, h in shapes:
        out.append(f"| {name} | {f(cx)} | {f(cy)} | {f(w)} | {f(h)} |")
out.append(f"\nEncoder slot = the two Ø{e.ENC_DIA + COAT:.1f} holes + the two tangent lines ({e.ENC_DIA:.0f} × {e.ENC_DIA + e.ENC_SLOT_FWD:.1f} overall).")
out.append("The slot runs FORWARD of the shaft, so in the preview the encoder pair looks offset from the OLED centre — the SHAFT is level with it.")
out.append(f"OLED window = 4 corner holes Ø{2*OLED_R + COAT:.1f} + 4 tangent lines → {e.OLED_W:.0f} × {e.OLED_H:.0f} finished with R{OLED_R:g} corners")
out.append(f"({e.OLED_H + COAT:.1f} wide × {e.OLED_W + COAT:.1f} tall in Tayda's view, incl. coat). Same trick as the encoder slot.\n")
out.append("## Not drilled by Tayda\n")
for n in notes: out.append(f"- {n}")
out.append("- IN B combo LOWER M3 screw (Ø3.2): lands in the lid edge — mark from the real connector after opening the O24, lid on.")
out.append("- H1/H2 snap-standoff bases are stuck inside — not drilled.\n")
out.append("## Face print\n")
out.append("Tayda's UV tool takes **PDF only**, artboard exactly **117 × 141 mm** (side A, portrait), CMYK + optional RDG_GLOSS spot layer.")
out.append("Upload **`paint/tone-trixie-tayda-uv-face.pdf`** (CMYK only) or **`paint/tone-trixie-tayda-uv-face-gloss.pdf`** (+ RDG_GLOSS over the ink),")
out.append("both made by `tools/gen_tayda_uv.py`: the face artwork **rotated 90° clockwise** (jacks = side E on the right), centred,")
out.append("knock-outs for every face hole. No white underbase on a white box. (`paint/tone-trixie-uvdtf-face-tayda.png` = the same, raster, for previews.)")
import subprocess
here = os.path.dirname(__file__)
src = os.path.join(here, "..", "paint", "tone-trixie-uvdtf-face.png")
dst = os.path.join(here, "..", "paint", "tone-trixie-uvdtf-face-tayda.png")
subprocess.run(["magick", src, "-rotate", "90", "-units", "PixelsPerInch", "-density", "600", dst], check=True)
p = os.path.join(here, "..", "out", "tayda_drill.md")
open(p, "w").write("\n".join(out) + "\n")
print("\n".join(out))

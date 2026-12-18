#!/usr/bin/env python3
"""gen_template.py -- 1:1 OUTSIDE drilling template for the Tone Trixter in a Hammond 1590XX.

Positions come from enclosure.py (SHARED with gen_place.py), so the template and the board cannot
drift. TAPE TO THE OUTSIDE of the box, ink up, drill from the outside (clean entry on the show face).

LAYOUT = a box NET. The TOP FACE is drawn player-natural (FRONT/footswitches at the bottom, encoder
on your right). The REAR WALL is a FOLD-UP FLAP hinged at the back-rear edge, drawn ABOVE the top
view: fold it down over the back of the box and the jack columns line up straight down into the top
view. Because the flap folds (print ends up facing outward), X is NOT mirrored -- it reads the same
left/right as the top view, so the jacks project vertically across both.

REGISTER BY THE CENTRE: mark the box's two diagonals -- where they cross is the centre -- and line it
up with the template's centre crosshair (one continuous blue line runs through the flap and the top
view). That is immune to the wall-thickness / 145-vs-138 guesswork.

Convention (locked 2026-10-12): INPUT on the RIGHT, OUTPUT on the LEFT; encoder right of the screen.

Print at 100% / "actual size", confirm the 100 mm ruler reads 100.0, cut out, tape, mark, drill.
  python3 enclosure/tools/gen_template.py      -> enclosure/out/drilling_template.svg
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))   # ../ -> enclosure/ (enclosure.py)
import enclosure as e

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "out", "drilling_template.svg")

BOX_W, BOX_D = e.BOX_W, e.BOX_D
EXT_W, EXT_D = e.EXT_W, e.EXT_D
CAVITY_H     = e.CAVITY_H
NOTCH        = e.NOTCH
BRD_X0, BRD_X1 = e.BRD_INSET_X, BOX_W - e.BRD_INSET_X
BRD_Y0, BRD_Y1 = e.BRD_Y0, e.BRD_Y1

# ---- SVG helpers -----------------------------------------------------------------------------
def _hdr(w, h):
    return (f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}mm" height="{h}mm" '
            f'viewBox="0 0 {w} {h}">\n'
            '<style>text{font-family:sans-serif;fill:#111}'
            '.lbl{font-size:3.2px}.dim{font-size:2.6px;fill:#555}.ttl{font-size:4px;font-weight:bold}'
            '.note{font-size:2.6px;fill:#a00}.ctr{font-size:2.6px;fill:#09c}.fold{font-size:2.8px;fill:#06c;font-weight:bold}</style>\n'
            f'<rect x="0" y="0" width="{w}" height="{h}" fill="#fff"/>\n')
def _dash(d): return f' stroke-dasharray="{d}"' if d else ''
def _circ(cx, cy, d, stroke='#111', dash=''):
    return (f'<circle cx="{cx:.2f}" cy="{cy:.2f}" r="{d/2:.2f}" fill="none" '
            f'stroke="{stroke}" stroke-width="0.3"{_dash(dash)}/>\n')
def _cross(cx, cy, s=2.0, stroke='#111'):
    return (f'<line x1="{cx-s:.2f}" y1="{cy:.2f}" x2="{cx+s:.2f}" y2="{cy:.2f}" stroke="{stroke}" stroke-width="0.2"/>\n'
            f'<line x1="{cx:.2f}" y1="{cy-s:.2f}" x2="{cx:.2f}" y2="{cy+s:.2f}" stroke="{stroke}" stroke-width="0.2"/>\n')
def _rect(x, y, w, h, stroke='#111', dash='', sw=0.4):
    return (f'<rect x="{x:.2f}" y="{y:.2f}" width="{w:.2f}" height="{h:.2f}" fill="none" '
            f'stroke="{stroke}" stroke-width="{sw}"{_dash(dash)}/>\n')
def _line(x1, y1, x2, y2, stroke='#111', dash='', sw=0.3):
    return f'<line x1="{x1:.2f}" y1="{y1:.2f}" x2="{x2:.2f}" y2="{y2:.2f}" stroke="{stroke}" stroke-width="{sw}"{_dash(dash)}/>\n'
def _poly(pts, stroke='#06c', dash='3 2', sw=0.4):
    p = ' '.join(f'{x:.2f},{y:.2f}' for x, y in pts)
    return f'<polygon points="{p}" fill="none" stroke="{stroke}" stroke-width="{sw}"{_dash(dash)}/>\n'
def _txt(x, y, s, cls='lbl', anchor='middle'):
    return f'<text x="{x:.2f}" y="{y:.2f}" class="{cls}" text-anchor="{anchor}">{s}</text>\n'
def _vtxt(x, y, s, cls='lbl', anchor='middle'):
    # 180deg-rotated text: drawn rotated on the flat sheet so it reads UPRIGHT AND FORWARD once the rear
    # flap is folded down over the back wall AND viewed from behind the pedal. That round trip is TWO
    # flips -- the fold flips it vertically, viewing the ink from behind flips it horizontally -- i.e. a
    # 180deg rotation, so the flat sheet must pre-rotate 180deg to cancel it (a vertical-only flip left
    # the text mirrored L-R after folding). The anchor stays at the hole's X, so the label travels WITH
    # its hole (holes themselves stay at true X -> they still drill correctly by wrapping the flap).
    return (f'<text x="{x:.2f}" y="{y:.2f}" class="{cls}" text-anchor="{anchor}" '
            f'transform="matrix(-1,0,0,-1,{2*x:.2f},{2*y:.2f})">{s}</text>\n')

# ---- vertical layout (mm, top of page downward) ----------------------------------------------
# Box NET. Each WALL is a fold-DOWN panel built the same way, from the top face outward:
#   inside edge -> WALL (dotted outer edge = FOLD) -> TOP-FACE-THICKNESS band -> PANEL (= CAVITY_H)
#   -> panel bottom = LID SEAM.  The fold is the OUTER top edge; the band is the edge of the top
#   plate (WALL_TOP); the panel is the wall itself; the LID (bottom plate) is a SEPARATE part on the
#   bottom and is NOT drawn.  Panel z is measured UP from the lid seam, so jack heights match the
#   side elevation and the PCB.
MARGIN   = 12.0
WALL_FR  = e.WALL_FR                    # front/rear wall = external outline overhang each side (Y)
WALL_SIDE = e.WALL_SIDE                 # left/right wall = external outline overhang each side (X)
WALL_TOP = e.WALL_TOP                   # top-face plate thickness -> band between the fold and panel
# REAR WALL panel ABOVE the top view. Far (top) edge = lid seam (z=0); then panel up to z=CAVITY_H;
# then the top-face band; then the FOLD (outer top-rear edge).
FY_BASE    = 24.0                       # panel FAR edge = LID SEAM (cavity floor, z=0) -- tightened for A4 landscape
FY_PANEL_T = FY_BASE + CAVITY_H         # panel TOP edge (z=CAVITY_H) -- meets the top-face band
FY_HINGE   = FY_PANEL_T + WALL_TOP      # FOLD = outer top-rear edge (one top-face thickness above)
ox       = MARGIN + WALL_TOP + CAVITY_H + 6   # shift right to make room for the LEFT WALL panel drawn to the left
oy       = FY_HINGE + WALL_FR            # inner-plane BACK edge: WALL_FR (rear wall) inside the fold
def TX(x): return ox + x                                 # SAME X as the flap -> columns align
def TY(y): return oy + (BOX_D - y)                       # flip so FRONT (Y=0) is at the bottom

# FRONT WALL dropped to a small registration TAB BELOW the top view (no holes on the front wall).
FRONT_TAB  = 10.0                        # just enough to fold over the front edge for positioning
FF_FOLD    = TY(0) + WALL_FR             # outer top-FRONT edge = front fold
FF_PANEL_T = FF_FOLD + WALL_TOP          # tab TOP edge (after the top-face band)
FF_PANEL_B = FF_PANEL_T + FRONT_TAB      # tab bottom

PAGE_W = 297.0                           # A4 LANDSCAPE
PAGE_H = 210.0

s = _hdr(PAGE_W, PAGE_H)
s += _txt(MARGIN, 7,  "REV B · 1590XX drilling template -- tape OUTSIDE, ink up, drill from outside -- PRINT AT 100%", 'ttl', 'start')
s += _txt(MARGIN, 11.5,"Fold each wall panel over its wall (jack columns project straight down). Register by the CENTRE crosshair (box diagonals). IN on the RIGHT, OUT on the LEFT. Confirm the 100 mm ruler before drilling.", 'note', 'start')

# ============================================================ TOP FACE (player-natural) =========
# external outline (dashed) = internal plane + the REAL walls, CENTRED on the box centre so it lines
# up when you register by the crosshair: X overhang = WALL_SIDE each side, Y overhang = WALL_FR each.
ext_off   = (EXT_W - BOX_W) / 2.0      # = WALL_SIDE (X, left/right)
ext_off_y = (EXT_D - BOX_D) / 2.0      # = WALL_FR  (Y, front/rear)
s += _rect(ox - ext_off, oy - ext_off_y, EXT_W, EXT_D, stroke='#999', dash='2 2', sw=0.3)
s += _rect(ox, oy, BOX_W, BOX_D, stroke='#bbb', sw=0.3)

# ONE continuous centre line: through BOTH panels AND the top view (registration datum)
cx, cy = BOX_W/2, BOX_D/2
s += _line(TX(cx), FY_BASE, TX(cx), FF_PANEL_B, stroke='#09c', dash='5 2', sw=0.35)
s += _line(ox - ext_off - 3, TY(cy), ox + BOX_W + ext_off + 3, TY(cy), stroke='#09c', dash='5 2', sw=0.35)
s += _txt(ox + BOX_W + ext_off + 2, TY(cy)+3.2, "BOX CENTRE (align to the diagonals)", 'ctr', 'end')

# corner bosses (internal -- shown so you keep the board notches clear)
for bx in (e.BOSS_IN, BOX_W - e.BOSS_IN):
    for by in (e.BOSS_IN, BOX_D - e.BOSS_IN):
        s += _circ(TX(bx), TY(by), e.BOSS_D, stroke='#999')

# full-width board, rear corners SQUARE-notched (right-angle, matches gen_board.py)
brd = [
    (BRD_X0, BRD_Y0), (BRD_X1, BRD_Y0),
    (BRD_X1, BRD_Y1 - NOTCH), (BRD_X1 - NOTCH, BRD_Y1 - NOTCH), (BRD_X1 - NOTCH, BRD_Y1),
    (BRD_X0 + NOTCH, BRD_Y1), (BRD_X0 + NOTCH, BRD_Y1 - NOTCH), (BRD_X0, BRD_Y1 - NOTCH),
]
s += _poly([(TX(x), TY(y)) for x, y in brd])
s += _txt(TX(BOX_W/2), TY(BRD_Y0 + 5), "full-width board (dashed) -- rear corners square-notched for the bosses", 'dim')

# footswitches (panel-mounted, up front)
for fx, fy in e.FOOTSW:
    s += _circ(TX(fx), TY(fy), e.FS_DIA) + _cross(TX(fx), TY(fy))
s += _txt(TX(BOX_W/2), TY(e.FOOTSW[0][1])+7, f"footswitches O{e.FS_DIA:g} @ {e.FS_CTR:g} ctrs", 'dim')

# LEDs
for lx, ly in e.LEDS:
    s += _circ(TX(lx), TY(ly), e.LED_DIA) + _cross(TX(lx), TY(ly))
s += _txt(TX(BOX_W/2), TY(e.LEDS[0][1] - 3.6), "LED O3 x2 -- Rev B: solder direct, test-fit leads", 'dim')

# OLED window (centred)
oc_x, oc_y = e.OLED_CTR
s += _rect(TX(oc_x - e.OLED_W/2), TY(oc_y + e.OLED_H/2), e.OLED_W, e.OLED_H, sw=0.4)
s += _txt(TX(oc_x), TY(oc_y + e.OLED_H/2 + 3), f"OLED {e.OLED_W:g}x{e.OLED_H:g}", 'dim')
# OLED window RELIEF guides. The window is CUT, not drilled, so the template gives two aids INSIDE the
# solid finished rectangle: a DASHED inner rough-cut line (offset in by the filing margin) and a ~O3
# relief hole at each of its corners. Drill the 4 corner holes, Dremel along the dashed inner line,
# then FILE the margin out to the solid window line (the finished edge). Dashed-vs-solid, not colour,
# tells the two lines apart ([[user_colour_blind]]).
_relief_d, _relief_inset = 3.0, 1.5
s += _rect(TX(oc_x - e.OLED_W / 2 + _relief_inset), TY(oc_y + e.OLED_H / 2 - _relief_inset),
           e.OLED_W - 2 * _relief_inset, e.OLED_H - 2 * _relief_inset, dash='2 1', sw=0.3)  # inner rough-cut
for _sx in (-1, 1):
    for _sy in (-1, 1):
        _rx = oc_x + _sx * (e.OLED_W / 2 - _relief_inset)
        _ry = oc_y + _sy * (e.OLED_H / 2 - _relief_inset)
        s += _circ(TX(_rx), TY(_ry), _relief_d, dash='1 1')   # relief-hole Ø
        s += _cross(TX(_rx), TY(_ry), 1.2)                    # punch point
s += _txt(TX(oc_x), TY(oc_y) + 0.9, "rough-cut (file out)", 'dim')
# OLED header ghost (module's 7-pin header, behind the window toward the back wall)
hx, hy = e.OLED_HEADER
s += _rect(TX(hx - e.OLED_HDR_W/2), TY(hy + e.OLED_HDR_H/2), e.OLED_HDR_W, e.OLED_HDR_H, stroke='#06c', dash='2 1', sw=0.3)
s += _line(TX(hx), TY(hy), TX(oc_x), TY(oc_y), stroke='#06c', dash='1 1', sw=0.2)
s += _txt(TX(hx), TY(hy) + 2.8, "OLED header (ghost)", 'ctr')
# encoder (RIGHT of the OLED) -- Rev B: SLOT elongated toward the FRONT (jacks-first insertion).
# Solid O7 = shaft's FINAL position; dashed O7 = front end of the slot; solid stadium = slot outline.
# Shape + dash style (not colour) separate final hole from slot end ([[user_colour_blind]]).
ex, ey = e.ENCODER
r, L = e.ENC_DIA / 2, e.ENC_SLOT_FWD
sx, sy0, sy1 = TX(ex), TY(ey), TY(ey - L)            # sy1 is lower on the page (front)
s += (f'<path d="M {sx-r:.2f} {sy0:.2f} A {r:.2f} {r:.2f} 0 0 1 {sx+r:.2f} {sy0:.2f} '
      f'L {sx+r:.2f} {sy1:.2f} A {r:.2f} {r:.2f} 0 0 1 {sx-r:.2f} {sy1:.2f} Z" '
      f'fill="none" stroke="#111" stroke-width="0.4"/>\n')
s += _cross(sx, sy0) + _circ(sx, sy0, e.ENC_DIA, dash='')
s += _cross(sx, sy1, 1.2) + _circ(sx, sy1, e.ENC_DIA, dash='1 1')
s += _txt(sx, sy0 - 5, f"enc O{e.ENC_DIA:g} = shaft (final)", 'dim')
# knob ghost (dotted): the slot's front edge must stay hidden under the knob
assert L + r <= e.KNOB_DIA / 2, f"slot front edge {L+r:g} mm pokes past the O{e.KNOB_DIA:g} knob"
s += _circ(sx, sy0, e.KNOB_DIA, stroke='#777', dash='0.6 1.2')
s += _txt(sx, sy0 + e.KNOB_DIA/2 + 3, f"knob O{e.KNOB_DIA:g} (hides slot)", 'dim')
s += _txt(sx + r + 1.2, (sy0 + sy1) / 2 + 1, f"SLOT {e.ENC_DIA:g}x{e.ENC_DIA + L:g}", 'dim', 'start')
s += _txt(sx + r + 1.2, (sy0 + sy1) / 2 + 4, "toward FRONT -- file to fit", 'note', 'start')

# Rev B CSS-8 standoff bases (H1/H2): NOT drilled -- 14 mm adhesive base on the top-face INNER surface.
# Dash-dot square + label; transfer inside the box and keep the patch clean and flat for the tape.
for ref, hx_, hy_ in e.STANDOFFS:
    b = e.STANDOFF_BASE
    s += _rect(TX(hx_ - b/2), TY(hy_ + b/2), b, b, stroke='#555', dash='3 1 0.6 1', sw=0.3)
    s += _cross(TX(hx_), TY(hy_), 1.2, stroke='#555')
    inward = 1 if hx_ < BOX_W/2 else -1               # label on the side facing the box centre
    lx = TX(hx_ + inward * (b/2 + 1.0))
    anc = 'start' if inward > 0 else 'end'
    s += _txt(lx, TY(hy_) - 0.6, f"{ref} standoff base {b:g} sq", 'dim', anc)
    s += _txt(lx, TY(hy_) + 2.6, "inside face, NO drill", 'dim', anc)

# rear jacks: ticks where they exit the BACK WALL edge (top of the top view) -- align with the flap
for ref, label, xc, size, kind, z in e.REAR:
    s += _line(TX(xc), oy - 1.5, TX(xc), oy + 1.5, stroke='#111', sw=0.4)

# ============================================================ REAR WALL panel (fold-down, above) =
# Net, top of page downward: LID SEAM (far edge, z=0) -> panel (CAVITY_H) -> top-face band -> FOLD.
def RY(z): return FY_BASE + z          # z measured UP from the lid seam (far/top edge of the panel)
s += _rect(ox, FY_BASE, BOX_W, CAVITY_H, sw=0.6)                 # the rear wall panel itself
s += _rect(ox, FY_PANEL_T, BOX_W, WALL_TOP, stroke='#999', sw=0.3)   # top-face-thickness band
s += _txt(ox + BOX_W - 1, FY_PANEL_T + WALL_TOP - 0.6, f"top-face edge {WALL_TOP:g}", 'dim', 'end')
# fold emphasis (bottom edge of the band = outer top-rear edge)
s += _txt(TX(BOX_W/2), FY_HINGE - 0.8, "FOLD DOWN (outer top-rear edge)", 'fold')
# lid seam (far edge); the lid is a separate bottom plate, NOT drawn
s += _txt(TX(BOX_W/2), FY_BASE - 1.0, "LID SEAM (z=0, cavity floor) -- lid is below, not drawn", 'dim')
# datum + end-wall labels (above the panel, UN-mirrored: player's left on the left, right on the right)
s += _txt(ox + 1, FY_BASE - 7, "← box LEFT wall (player's L)", 'dim', 'start')
s += _txt(ox + BOX_W - 1, FY_BASE - 7, "box RIGHT wall (player's R) →", 'dim', 'end')
s += _txt(ox + BOX_W/2, FY_BASE - 4.5, "jack axes: TRS %g / USB %g mm up from the lid seam" % (e.JACK_Z, e.USB_Z), 'dim')
# holes at TRUE X (TX, same as top view) and true height z; projection line DOWN into the top view
for ref, label, xc, size, kind, z in e.REAR:
    hy = RY(z)
    s += _line(TX(xc), hy, TX(xc), oy, stroke='#bbb', dash='2 2', sw=0.2)   # vertical projection
    # label on the FOLD side of the hole (hy + ...), vertically flipped so that once the panel is
    # folded over the back the label sits ABOVE its jack and reads upright (box normal, lid down).
    if kind == "usb":            # legacy rectangular direct-port slot (unused since 2026-10-29)
        w, h = size
        s += _rect(TX(xc) - w/2, hy - h/2, w, h, sw=0.4)
        s += _vtxt(TX(xc), hy - h/2 - 2.0, f"{label} {w:g}x{h:g}", 'dim')
    else:
        s += _circ(TX(xc), hy, size) + _cross(TX(xc), hy)
        if kind == "usbc":       # panel USB-C: dashed ghost = finished bezel OD (keep-clear vs neighbours)
            s += _circ(TX(xc), hy, e.USB_BEZEL_OD, stroke='#111', dash='1 1')
            s += _vtxt(TX(xc), hy - size/2 - 2.0, f"{label} O{size:g} (bezel O{e.USB_BEZEL_OD:g})", 'dim')
        elif kind == "combo":    # Neutrik D / Combo-A cut-out: O24 main hole + 2x M3 screws (mark from the part)
            # Bottom-mounted combo -> rotated 180 vs the datasheet -> LL+UR diagonal (player-natural):
            # LEFT screw is the LOW one (below the lid seam), RIGHT screw the HIGH one. ⚠ On this fold-up
            # flap the lid seam is at the TOP edge, so the left/low screw draws near the top and folds
            # down to the bottom; the low screw lands BELOW the lid seam (undrillable -- board-mount combo
            # is held by its PCB pins, panel screws optional).
            for _dx in (-e.COMBO_SCREW_DX, e.COMBO_SCREW_DX):
                _dy = -e.COMBO_SCREW_DY if _dx < 0 else e.COMBO_SCREW_DY
                s += _circ(TX(xc + _dx), RY(z + _dy), e.COMBO_SCREW_D) + _cross(TX(xc + _dx), RY(z + _dy), 1.2)
            s += _vtxt(TX(xc), hy - size/2 - 2.0, f"{label} combo O{size:g} + 2x M3 ({2*e.COMBO_SCREW_DX:g}x{2*e.COMBO_SCREW_DY:g} diag, mark from part)", 'dim')
        else:
            s += _vtxt(TX(xc), hy - size/2 - 2.0, f"{label} O{size:g}", 'dim')

# ============================================================ LEFT WALL panel (fold-out, to the LEFT) =
# From the top face's internal left edge (ox) OUTWARD to the left (matches the rear-wall fold):
#   [inside wall @ ox] -> WALL_SIDE wall thickness -> [outside wall = FOLD @ ox-WALL_SIDE]
#   -> WALL_TOP top-face band (= top edge of the left wall) -> left wall PANEL (CAVITY_H) -> LID SEAM.
LW_FOLD = ox - WALL_SIDE                    # outside wall face = the fold line (external left edge)
LW_BAND = LW_FOLD - WALL_TOP                # inner edge of the top-face band (= top edge of the left wall)
LXS     = LW_BAND - CAVITY_H                # left-wall panel lid seam (leftmost)
def LX(z): return LXS + z                   # z up from the lid seam toward the fold
s += _rect(LW_FOLD, oy, WALL_SIDE, BOX_D, stroke='#999', sw=0.3)      # left wall thickness (inside..outside)
s += _rect(LW_BAND, oy, WALL_TOP, BOX_D, stroke='#999', sw=0.3)       # top-face band = top edge of the left wall
s += _rect(LXS, oy, CAVITY_H, BOX_D, sw=0.6)                          # the left wall PANEL (outside face, drilled)
s += _line(LW_FOLD, oy, LW_FOLD, oy + BOX_D, stroke='#06c', dash='5 2', sw=0.6)   # FOLD = outside wall edge
s += _txt(LXS + CAVITY_H/2, oy - 5.5, "LEFT WALL panel (outside face, drilled)", 'fold', 'middle')
s += _txt(LXS + CAVITY_H/2, oy - 2.2, "R->L: inside wall | outside wall=FOLD | top edge | panel", 'dim', 'middle')
s += _txt(LXS + 1, oy + BOX_D + 3, "LID SEAM (z=0)", 'dim', 'start')
s += _txt(LW_FOLD + 0.6, oy + BOX_D + 3, "FOLD (outside wall)", 'fold', 'start')
for ref, label, yc, dia, kind, z in e.LEFT:
    hx2, hy2 = LX(z), TY(yc)
    s += _line(LW_FOLD, hy2, hx2, hy2, stroke='#bbb', dash='2 2', sw=0.2)  # projection from the fold edge
    s += _circ(hx2, hy2, dia) + _cross(hx2, hy2)
    s += _txt(hx2, hy2 - dia/2 - 1.6, f"{label} O{dia:g} (z={z:g})", 'dim')

# ============================================================ FRONT WALL -> registration TAB (below) ==
s += _txt(TX(BOX_W/2), FF_FOLD - 1.0, "FOLD -- outer top-front edge -- small registration tab (front wall dropped, no holes)", 'fold')
s += _rect(ox, FF_FOLD, BOX_W, WALL_TOP, stroke='#999', sw=0.3)        # top-face-thickness band
s += _rect(ox, FF_PANEL_T, BOX_W, FRONT_TAB, sw=0.6)                   # the front registration TAB
s += _txt(TX(BOX_W/2), FF_PANEL_T + FRONT_TAB/2, "FRONT registration tab (fold for positioning only)", 'dim')

# ---- 100 mm scale ruler (print check) ----
ruy = FF_PANEL_B + 12
s += _line(ox, ruy, ox+100, ruy, sw=0.4)
for i in range(0, 101, 10):
    s += _line(ox+i, ruy-2, ox+i, ruy+2, sw=0.3)
s += _txt(ox+50, ruy+6, "this bar MUST measure 100.0 mm -- if not, fix the print scale", 'note')

s += '</svg>\n'
os.makedirs(os.path.dirname(OUT), exist_ok=True)
with open(OUT, 'w') as f:
    f.write(s)
print(f"wrote {os.path.relpath(OUT)}  ({PAGE_W:.0f}x{PAGE_H:.0f} mm page)")

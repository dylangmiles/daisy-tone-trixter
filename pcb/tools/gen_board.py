#!/usr/bin/env python3
"""gen_board.py -- create tone_trixter.kicad_pcb with the board OUTLINE from the enclosure mock-up.

Run with KiCad's bundled python (has pcbnew):
  /Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/Current/bin/python3 \
      tools/gen_board.py

Writes the Edge.Cuts outline + M3 mounting holes only. Footprints are pulled in from the schematic
inside KiCad (Tools -> Update PCB from Schematic / F8) -- the schematic is the source of truth and
already has all 102 footprints assigned.

Geometry (board-local mm, from gen_mockup_svg.py, landscape 1590XX):
  full-width board 132 (X, left-right) x 57 (Y, front->rear) deep, hugging the back wall;
  rear corners notched 12 x 12 to clear the O7 corner lid bosses;
  Y=0 = front edge (toward player), Y=57 = rear edge (back wall, bottom-mounted jacks).
⚠ Dimensions still DEFAULT pending the paper test-fit; re-run after any change.
"""
import os, sys
import pcbnew

HERE = os.path.dirname(os.path.abspath(__file__))
OUT  = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "..", "tone_trixter.kicad_pcb")

# ---- board outline (board-local mm) ----------------------------------------------------------
W, D   = 132.0, 57.0      # width (X), depth (Y)
NW, ND = 10.0, 10.0       # rear-corner notch: O7 screw post -> 3 mm play; smaller notch = more rear-wall edge
THICK  = 1.6              # PCB thickness (mm) -- standard/JLCPCB default (the 1.5 earlier was the prototype)
ORIGIN = (30.0, 30.0)     # offset on the sheet so the board sits in the positive quadrant

# notched rectangle, Y=0 front .. Y=D rear; two rear corners bitten out
OUTLINE = [
    (0, 0), (W, 0),
    (W, D-ND), (W-NW, D-ND), (W-NW, D),
    (NW, D), (NW, D-ND), (0, D-ND),
]

# ---- mounting holes (board-local mm) ---------------------------------------------------------
# Rev B backlog #1: TWO COPPER-FREE M3 holes in the FRONT corners (Y=0 edge, toward the player) for
# self-adhesive snap-lock standoffs. Rear is carried by the bottom-mounted jacks and the encoder
# secures the middle, so just these two brace/mount the front edge (builder decision 2026-11-29).
# ⚠ COPPER-FREE on purpose: MountingHole_3.2mm_M3 is an NPTH with NO copper annulus, and the standoff
#   post is nylon/PLA — so there is no metal path through the hole that could tie GNDA<->GNDD and
#   defeat the single-point star ([[project_ground_plane_scheme_2026-10-31]], backlog #1).
# ✅ Ø3.0 is from the Mantech CSS-8 DATASHEET (css-8_ky.pdf): the spec dwg calls the mating "P.C.B Ø" out
#   directly as Ø3.0, for a board 1.2–1.6 mm thick (ours is 1.6 = top of range, in spec). The Ø5 on the
#   drawing is the COLLAR/head, not the hole. Was 3.2 (a guess) — 3.2 seats the snap barbs loose.
#   ⚠ bench measurement pending only to LOCK the part as CSS-8 (14 mm base) vs ASS-6 — see
#   standoff_ASS6_CSS8_MEASURED_reference.md. (A ~3.8 mm post would be a 4 mm-hole type → MountingHole_4mm.)
# ⚠ Positions are DEFAULTS and MOVABLE — drag them in KiCad against the real zones/traces/jacks, or
#   edit HOLES here. add_mounting_holes() only adds them if the board has NONE yet, so re-running this
#   script to refresh the outline will NOT clobber holes you have moved/resized in KiCad.
HOLE_DIA = 3.0                 # NPTH drill Ø (mm) — Mantech CSS-8 datasheet "P.C.B Ø3.0"
HOLES = [
    (6.0, 6.0),                # front-LEFT  corner (X from left edge, Y from front edge)
    (W - 6.0, 6.0),            # front-RIGHT corner
]

def mm(x): return pcbnew.FromMM(x)
def V(x, y): return pcbnew.VECTOR2I(mm(ORIGIN[0]+x), mm(ORIGIN[1]+y))

def add_outline(board):
    """Draw the Edge.Cuts outline. Caller has already cleared any existing Edge.Cuts shapes."""
    pts = OUTLINE + [OUTLINE[0]]
    for (x1, y1), (x2, y2) in zip(pts, pts[1:]):
        seg = pcbnew.PCB_SHAPE(board)
        seg.SetShape(pcbnew.SHAPE_T_SEGMENT)
        seg.SetLayer(pcbnew.Edge_Cuts)
        seg.SetStart(V(x1, y1))
        seg.SetEnd(V(x2, y2))
        seg.SetWidth(mm(0.1))
        board.Add(seg)

def add_mounting_holes(board):
    """Add the front-corner copper-free M3 holes ONLY IF the board has none yet, so a re-run to refresh
       the outline never clobbers holes you've since moved/resized in KiCad. To reset to the defaults:
       delete the MountingHole footprints in KiCad, then re-run."""
    refs = [f"H{i}" for i in range(1, len(HOLES) + 1)]
    present = [r for r in refs if board.FindFootprintByReference(r) is not None]
    if present:
        print(f"  mounting holes: {present} already on the board -- left untouched "
              f"(move/resize in KiCad; delete + re-run to reset to defaults)")
        return 0
    d = mm(HOLE_DIA)
    for i, (x, y) in enumerate(HOLES, 1):
        # Build the NPTH footprint directly (pcbnew.FootprintLoad is broken in this SWIG build).
        fp = pcbnew.FOOTPRINT(board)
        fp.SetReference(f"H{i}")
        fp.SetValue(f"MountingHole_{HOLE_DIA:g}mm_NPTH")
        fp.SetAttributes(pcbnew.FP_EXCLUDE_FROM_POS_FILES | pcbnew.FP_EXCLUDE_FROM_BOM)
        pad = pcbnew.PAD(fp)
        pad.SetAttribute(pcbnew.PAD_ATTRIB_NPTH)          # non-plated: no copper annulus
        pad.SetShape(pcbnew.PAD_SHAPE_CIRCLE)
        pad.SetSize(pcbnew.VECTOR2I(d, d))
        pad.SetDrillShape(pcbnew.PAD_DRILL_SHAPE_CIRCLE)
        pad.SetDrillSize(pcbnew.VECTOR2I(d, d))
        pad.SetLayerSet(pad.UnplatedHoleMask())           # drill-only, copper-free
        fp.Add(pad)
        fp.SetPosition(V(x, y))
        board.Add(fp)
    print(f"  mounting holes: added {len(HOLES)} copper-free NPTH Ø{HOLE_DIA:g} at {HOLES} "
          f"(front corners, MOVABLE)")
    return len(HOLES)

def main():
    if os.path.exists(OUT):
        # UPDATE IN PLACE: keep footprints/tracks/zones/text.
        board = pcbnew.LoadBoard(OUT)
        board.GetDesignSettings().SetBoardThickness(mm(THICK))
        existing_edge = [d for d in board.GetDrawings() if d.GetLayer() == pcbnew.Edge_Cuts]
        # ⚠ The generator's W/D/ORIGIN are the Rev-A DEFAULTS and have drifted from the hand-edited
        #   board. Blindly re-stamping the outline once CLOBBERED a taller hand-drawn outline and cut
        #   the front off the board (2026-11-30). So: NEVER overwrite an existing Edge.Cuts unless the
        #   caller explicitly asks with --rewrite-outline. Default = leave the outline exactly as drawn.
        if existing_edge and "--rewrite-outline" not in sys.argv:
            print(f"  outline: {len(existing_edge)} Edge.Cuts shapes already on the board -- LEFT UNTOUCHED "
                  f"(hand-edited outline preserved; pass --rewrite-outline to force the {W:g}x{D:g} default)")
        else:
            removed = 0
            for d in list(existing_edge):
                board.Remove(d); removed += 1
            add_outline(board)
            print(f"updated outline in {os.path.relpath(OUT)}  ({W:g} x {D:g}, notch {NW:g}x{ND:g}); "
                  f"removed {removed} old Edge.Cuts shapes, footprints preserved")
        add_mounting_holes(board)
        pcbnew.SaveBoard(OUT, board)
    else:
        board = pcbnew.CreateEmptyBoard()
        board.GetDesignSettings().SetBoardThickness(mm(THICK))
        add_outline(board)
        for (x, y, txt) in [(W/2, -4, "FRONT (footswitches, toward player)"),
                            (W/2, D+5, "REAR WALL -- bottom-mounted jacks (XLR/IN/DC/OUT)")]:
            t = pcbnew.PCB_TEXT(board)
            t.SetLayer(pcbnew.Cmts_User)
            t.SetText(txt)
            t.SetPosition(V(x, y))
            t.SetTextSize(pcbnew.VECTOR2I(mm(2.0), mm(2.0)))
            board.Add(t)
        add_mounting_holes(board)
        pcbnew.SaveBoard(OUT, board)
        print(f"wrote fresh {os.path.relpath(OUT)}  ({W:g} x {D:g} outline, notch {NW:g}x{ND:g})")

if __name__ == "__main__":
    try:
        main()
    except Exception as e:
        print("ERROR:", e, file=sys.stderr); raise

#!/usr/bin/env python3
"""enclosure.py -- SINGLE SOURCE OF TRUTH for the 1590XX enclosure + panel-part positions.

The paper template (gen_mockup_svg.py) imports this. Everything is in the ENCLOSURE FRAME, viewed
from ABOVE / OUTSIDE (the player looking down at the top face):

    X: 0 = LEFT wall .. 138 = RIGHT wall        (X+  = player's RIGHT)
    Y: 0 = FRONT wall .. 114 = BACK wall         (Y+  = toward the jacks)

All mm. Box measured off the real part 2026-10-10 (recalibrated caliper).

CONVENTION (locked 2026-10-12): INPUT on the RIGHT, OUTPUT on the LEFT (signal flows R->L, BOSS
convention). Encoder to the RIGHT of the centred screen.

⚠ PANEL POSITIONS SYNCED TO THE HAND-TUNED BOARD 2026-10-27.
The KiCad board (tone_trixter.kicad_pcb) is X-MIRRORED relative to this enclosure frame, and its
panel parts were hand-tuned after auto-placement. The mapping between the committed board (KiCad mm)
and this enclosure frame is:
        enclosure_x = 165 - kicad_x         kicad_x = 165 - enclosure_x
        enclosure_y = kicad_y + 25          kicad_y = enclosure_y - 25
The panel values below were derived from the board through that mapping, so the template matches what
is actually fabricated.
⚠ gen_place.py / to_board() / panel_anchors_board() are SUPERSEDED: they reproduce the ORIGINAL
auto-placement (pre-mirror, pre-hand-tuning), NOT the current board. Do NOT re-run gen_place on the
committed board -- the board is now the source of truth for part positions.
"""

# ---- box: internal top-face plane + cavity ---------------------------------------------------
BOX_W, BOX_D = 138.0, 114.0        # internal top-face plane (measured)
WALL_TOP  = 2.33                   # TOP-FACE thickness (the show face carrying the holes)
WALL      = WALL_TOP               # back-compat alias (side elevation T_TOP uses e.WALL)
WALL_FR   = 2.5                    # FRONT & REAR wall thickness (measured 2026-10-27)
WALL_SIDE = 2.3                    # LEFT & RIGHT wall thickness (measured 2026-10-27)
CAVITY_H  = 33.0                   # internal cavity height (35.30 box - 2.3 top)
BOTTOM_LID = 4.23                  # base-plate / bottom-lid thickness at the RIM (measured 2026-10-27)
LID_CENTRE_T = 2.4                 # lid is THINNER in the centre (measured 2026-11-04): recessed floor inboard of the rim
LID_RIM_W    = 4.43                # width of the raised rim around the lid edge (measured 2026-11-04)
Z_RECESS     = -(BOTTOM_LID - LID_CENTRE_T)   # -1.83: recessed-centre floor below the nominal base (z=0); the IN B
                                   #   combo barrel reaches into this over the centre (not the rim) -- see COMBO_Z
# External top-face outline = internal plane + the REAL walls (NOT catalog nominal), and the mock-up
# draws it CENTRED on the box centre so it matches the box when registered by the centre crosshair.
EXT_W = BOX_W + 2*WALL_SIDE        # 142.6  (was catalog 145)
EXT_D = BOX_D + 2*WALL_FR          # 119.0  (was catalog 121)
EXT_H = BOTTOM_LID + CAVITY_H + WALL_TOP   # ~39.6 (lid + cavity + top face); reference only
BOSS_D, BOSS_IN = 7.0, 6.0         # O7 corner lid bosses, centre inset from each wall

# ---- board within the enclosure --------------------------------------------------------------
BRD_INSET_X = 3.0                  # board edge in from each side wall (clearance + fab tol)
BRD_Y0, BRD_Y1 = 45.0, 112.0       # front edge .. rear edge (enclosure Y). Front extended to 45 for
                                   #   the Daisy (was 55); rear edge 2 mm off the back wall.
BRD_W, BRD_D = BOX_W - 2*BRD_INSET_X, BRD_Y1 - BRD_Y0   # 132 x 67
NOTCH = 10.0                       # rear-corner SQUARE notch for the O7 bosses (right-angle)

def to_board(x, y):
    """⚠ SUPERSEDED (see header). Enclosure (x, y) -> ORIGINAL board-local (pre-mirror)."""
    return (x - BRD_INSET_X, y - BRD_Y0)

# ---- panel parts (ENCLOSURE frame, synced to the board 2026-10-27) ---------------------------
# ⚠ OLED is now TOP-FACE MOUNTED on a Dupont cable (decided 2026-10-28), NOT board-registered:
#   the screen sticks to the top-face inner surface (foam tape) with its glass flush to the window,
#   and J6 is a 1x4 I2C header on the board linked by a short flat cable. So the window is placed on
#   the top face in its own right; the old header->window offset no longer applies.
OLED_CTR    = (69.0, 85.5)                    # OLED window centre; y = centre of the top/rear half (0.75*BOX_D=85.5), level with the ENCODER (moved back from 78 on 2026-10-31 for visual balance)
OLED_W, OLED_H = 33.0, 17.0                   # window CUT -- sits BETWEEN the active area (shows through) and the
                                              #   flat black "nice" glass (lip all round):
                                              #   active 29.42 x 14.7  <  WINDOW 33 x 17  <  nice glass 35.58 x 18.66
                                              #   -> ~1.8/1.2 mm black border over active; ~1.3/0.8 mm lip onto glass.
# ⚠ OLED mechanicals MEASURED off the CURRENT 7-PIN SPI module 2026-10-29 (re-verify on the 4-pin I2C build part;
#   glass + active transfer, but perf size / header offsets / thickness will differ):
#   module(perf) 35.58w x 33.61h (datasheet rounds to 36x34); whole glass 35.58 x 22.93; flat black "nice" viewable
#   glass 35.58 x 18.66; active area 29.42 x 14.7 (STD 1.3in SH1106 -- NOT on the Joy-IT/SH1106 sheets, confirm later).
#   perf-top->glass-top 5.2; perf-top->hdr-row-ctr 2.0; side->nearest hdr-pin-ctr 10.16 (7-pin hdr; 4-pin differs).
#   DEPTH: glass 1.83 proud of perf-top; module 3.10 thick (4.12 incl. lowest discrete) -> clears the 8.24 mm
#   board->top-face gap (STANDOFF) with room. PCB ghost keep-clear 36x34 still covers the measured module.
OLED_HEADER = (69.0, 48.0)                    # header STRIP CENTRE (the ghost rect is drawn CENTRED on this), x-aligned to
                                              #   the window (OLED_CTR x=69.0); FWD of the window (cable folds flat rearward).
                                              #   ⚠ NOT the footprint anchor: J6's anchor is PIN 1 at board (99.54,23); its 4
                                              #   pins run -x to (91.92,23), so the real strip centre is board 95.73 = enc 69.27
                                              #   -- already under the window (0.27 mm). Was 65.5 (= pin 1) which mis-drew the
                                              #   ghost 3.8 mm left of the strip. No board move needed; nudge J6 x->99.81 only
                                              #   if an exact 96.0 strip centre is ever wanted.
OLED_HDR_W, OLED_HDR_H = 10.0, 2.6            # 1x4 right-angle header strip (4 x 2.54), for the ghost
ENCODER    = (111.1, 85.5)                    # encoder SHAFT centre (moved back to y85.5 level with OLED + right ~3mm to clear J8, 2026-10-31). SW1 ORIGIN is a
                                              #   corner pin (61.41,63.0); the real shaft/bushing is the
                                              #   F.Fab circle at board (53.91,60.5) -> enc(111.1,85.5).
ENC_DIA    = 7.0
KNOB_DIA   = 24.5                             # encoder knob OD (measured 2026-12-18) -- must hide the slot
# ⚠ REV B (2026-12-17): the encoder hole is a SLOT elongated toward the FRONT. The board goes in JACKS-FIRST
#   into the rear-wall holes, so it starts forward by the barrel projection and slides back -- the shaft
#   must travel forward in its hole meanwhile (Rev A's O7 was hand-filed into a front slot to fit).
#   MEASURED 2026-12-18 on the Rev A unit: hand-filed slot 15 mm overall (= 8 mm travel) fits but is a bit
#   sticky; the 24.5 mm knob just hides it (covers 12.25 from the shaft centre). Rev B: 15.5 overall
#   (8.5 travel) -> front edge 12.0 from centre, still 0.25 under the knob. (Geometric nominal was the
#   K3599 barrel projection 8.92 -> 16.4 overall, which would peek out past the knob.)
ENC_SLOT_FWD = 8.5                            # slot centre-to-centre run FORWARD (-Y) of the shaft centre
FS_CTR     = 90.0
FOOTSW     = [(BOX_W/2 - FS_CTR/2, 22.0), (BOX_W/2 + FS_CTR/2, 22.0)]   # 90 mm centres, up front (PANEL)
FS_DIA     = 12.0
LEDS       = [(55.0, 56.5), (83.0, 56.5)]     # status LED lens centres (board D4/D5), fwd of the screen
LED_DIA    = 3.0                              # ⚠ REV B: 3 mm LEDs soldered DIRECT to the board (no block -- stock blocks
                                              #   are too tall for the ~7 mm board->top-face gap); set the lead length
                                              #   by test-fit against these holes once drilled.
# REV B front-corner board mounts (H1/H2): Mantech CSS-8 snap standoffs, 14 mm square adhesive base stuck to
# the TOP-FACE INNER surface, post snaps into the board's O3.0 NPTH. Synced from the Rev B board 2026-12-17:
#   H1 kicad (39.5,37) -> enc (125.5,62) · H2 kicad (145,46) -> enc (20,71). Not drilled -- the template
#   marks the base footprint so you can mark it inside (keep it clean and flat for the tape).
STANDOFFS     = [("H1", 125.5, 62.0), ("H2", 20.0, 71.0)]
STANDOFF_BASE = 14.0

# Rear-wall holes, LEFT -> RIGHT: OUT, USB, DC, IN B, IN A  -- INPUT on the RIGHT.
JACK_Y   = 102.9        # enclosure depth where the board-mounted jack bodies sit (barrel reaches wall)
JACK_Z   = 10.55        # barrel axis above the base (bottom-mount). K3599 centre = 13.85 below the board
                        #   bottom (measured 2026-10-29). ⚠ BOARD RAISED to the 7.0 gap 2026-11-04 (encoder
                        #   body = 7.0, re-measured) -> Z_BRD_BOT 24.4 - 13.85 = 10.55 (was 9.31 at the 8.24 gap).
                        #   Shared OUT / DC / IN A row; gen_side_elevation asserts this vs the gap-derived stack.
# USB is now a PANEL-MOUNT extension (Micro Robotics PAN-USBCC), NOT the Seed's own port (decided 2026-10-29):
#   the Seed sits crosswise on the board UNDERSIDE with its USB-C facing player-LEFT; a 150 mm flexible lead
#   loops from that port to this nut-mount USB-C socket on the rear wall. So this hole is a free choice on the
#   panel; it stays at the old x=46 (builder's call -- "exit where the existing USB exits"). Mechanicals
#   (PAN-USBCC datasheet): drilled hole O12.0, front bezel O13.9 x 1.8 proud, barrel O11.6 x 16.9 deep behind
#   the wall + locking nut (A/F ~14). Lead: 6x AWG22, USB 2.0 + CC -> DFU + PD both work.
USB_BEZEL_OD = 13.9     # finished outer bezel (keep-clear vs neighbours); the DRILLED hole is 12.0
USB_Z    = JACK_Z       # panel-hole centre above base -- LEVELLED with the DC/OUT/IN A row (JACK_Z=10.55),
                        #   2026-11-21 (builder's call: USB bezel aligned with DC out for a clean rear row).
                        #   Was 16.0 (tucked just under the board). At 10.55 the O11.6 barrel tops out ~13.45 --
                        #   MORE board clearance than before -- and its 16.9 mm depth runs forward in the x~46 gap
                        #   BETWEEN the OUT (x24.2) and DC (x64) barrels, so the parallel tubes don't foul.
                        #   ⚠ COMBO (IN B) sits 1.15 mm LOWER at COMBO_Z 9.40; USB x46 is clear of the combo x88.
# IN B is now the Neutrik NCJ9FI-H COMBO (XLR + switching 1/4in) -- a big Neutrik D / Combo-A cut-out,
# NOT a small TRS hole (2026-10-30).
COMBO_D = 24.0          # main connector hole O24 (standard Neutrik D / Combo-A cut-out).
COMBO_Z = 9.40          # barrel axis above the base. NCJ9FI-H axis = 15.0 above its PCB mount surface
                        #   (datasheet); board bottom (7.0 gap) = 24.4 -> 24.4 - 15.0 = 9.40. ⚠ LOWER than
                        #   the TRS row (10.55): the combo hangs 1.15 mm deeper. ⚠ FIT IS MARGINAL -- O23.4
                        #   barrel bottom = -2.30 vs the recessed-lid floor Z_RECESS -1.83 -> ~0.5 mm over;
                        #   closes with the recessed lid centre + ~2 mm grind of the rear rim + a touch off the
                        #   30 mm ring. Confirm on the real part + lid. See datasheets/NCJ9FI-H_MEASURED_reference.md.
# 2x M3 XLR mounting holes (NCJ9FI-H panel cut-out): Ø3.2 on a 20 (H) x 23 (V) mm diagonal about the barrel
# (top-left + bottom-right). ⚠ Mark from the real connector; this is the datasheet nominal.
COMBO_SCREW_D  = 3.2
COMBO_SCREW_DX = 10.0   # +/- from the barrel centre -> 20 mm apart horizontally
COMBO_SCREW_DY = 11.5   # +/- from the barrel centre -> 23 mm apart vertically (diagonal pair)
REAR = [  # (board_ref, label, x_enclosure, dia_or_wh, kind, z_axis)
    ("J2",  "OUT",  24.2,  12.0,        "trs",  JACK_Z),  # ⚠ Ø12 (was 10, 2026-11-22): K3599 barrel is M11×1.25/Ø11 — a Ø10 hole is UNDER the barrel. Ø12 = nearest step up that clears; the nut covers it.
    (None,  "USB",  46.0,  12.0,        "usbc", USB_Z),  # PAN-USBCC panel socket, O12 nut-mount; Seed USB via lead
    ("J3",  "DC",   64.0,  8.0,         "dc",   JACK_Z),  # panel jack + flying lead; x is a design choice. ⚠ Ø8 (was 12, 2026-11-22): switched to a smaller Ø8 nut-mount DC jack. Confirm the actual part's thread/bushing Ø before drilling.
    ("J8",  "IN B", 88.0,  COMBO_D,     "combo",COMBO_Z), # IN B = NCJ9FI-H combo (O24 + 2x M3, mark from part); x reverse-synced from the board (combo centre kicad 77.0, hard against IN A) 2026-10-30
    ("J1",  "IN A", 113.8, 12.0,        "trs",  JACK_Z),   # IN A outermost-right (primary guitar input). ⚠ Ø12 (was 10, 2026-11-22): K3599 M11 barrel needs ≥Ø11.
]

# LEFT wall holes (X=0 wall), viewed from outside. HP jack on a 3.5 mm panel socket + flying lead to J11.
# Toward the REAR but FWD of the OUT jack body so it is clear in front of it.
HP_Z = 16.5             # under-board; the barrel runs in +X from the left wall through the under-board space
# ⚠ HP PART LOCKED 2026-10-30: RS PRO 907-5680 (Distrelec 304-05-122) -- 3.5 mm stereo switched jack,
#   vertical-PCB + NUT, panel-mount. LOCAL: in stock at RS ZA (~R27/unit, the enclosure's own channel).
#   M8x0.75 thread -> panel hole O8; 4.5 mm bushing; 13.0 mm body behind the panel (17.4 overall); O10 nut,
#   ~2 mm front projection; 3-pole stereo + switch; flying leads solder to the PCB pins. Datasheet:
#   electronics-inventory-private/datasheets/RS_PRO_907-5680_3.5mm_stereo_panel_jack.pdf (p3). IDENTICAL
#   drawing to the Cliff FC681375VH (imported equivalent, same M8/O8/13mm). Lumberg KLB 4 (RS 505-1429,
#   solder-lug type) is DISCONTINUED at RS ZA; Micro Robotics has no panel 3.5 mm socket.
LEFT = [  # (board_ref, label, y_enclosure, dia, kind, z_axis)
    # ⚠ MOVED FWD 96 -> 84 (2026-10-30): clear the OUT TRS (J2) body in DEPTH, not vertically. J2 footprint
    #   front is enc_y 88.3; at y=84 the 13.0 mm RS PRO body (y 80.75-87.25 barrel) sits in the Seed<->TRS gap,
    #   fwd of the TRS body (~5-11 mm margin). The Seed (U4) is at enc_X 44-97, so the x0-13 barrel path
    #   never reaches it. Hole O8 for the M8x0.75 thread (was O6.5 for a generic 3.5 mm).
    ("J11", "HP", 84.0, 8.0, "hp", HP_Z),
]

# RIGHT wall holes (X=BOX_W wall), viewed from outside. (board_ref, label, y_enclosure, dia, kind, z_axis)
# CHASSIS GROUND screw (added 2026-12-18): O3.2 clearance for M3 x 8 + star washer + ring lug + nut; wire
#   to the input-jack sleeve / board GND. On the BODY (not the bottom lid) so the lid opens without
#   unplugging anything; the lid bonds through its BARE mating rim + screws (paint the outside only).
#   Beside IN A (x113.8) but UNDER the board (board bottom z24.4): at y95 the IN A body ends ~x121 and the
#   screw tail only reaches ~x132, so the inside is clear. ⚠ Check the base-plate battery box by eye.
#   Scrape bare metal inside under the lug.
GND_SCREW_D = 3.2
RIGHT = [
    (None, "GND", 95.0, GND_SCREW_D, "gnd", 12.0),
]

def panel_anchors_board():
    """⚠ SUPERSEDED (see header). Returns the ORIGINAL auto-placement, NOT the hand-tuned board.
    Kept only so gen_place.py still imports; do not use it to reposition the committed board."""
    a = {
        "J6":  (*to_board(*OLED_HEADER), 90, "F"),   # OLED header ⚠ OLED_HEADER is now the STRIP CENTRE, not pin 1 — this
                                                     #   dead entry would place pin 1 at the centre; recompute if ever revived.
        "SW1": (*to_board(*ENCODER),      0, "F"),   # encoder
        "D4":  (*to_board(*LEDS[0]),      0, "F"),   # LED
        "D5":  (*to_board(*LEDS[1]),      0, "F"),   # LED
    }
    for ref, label, x, size, kind, z in REAR:
        if ref and kind in ("trs", "dc"):
            a[ref] = (*to_board(x, JACK_Y), 180, "B")
    return a

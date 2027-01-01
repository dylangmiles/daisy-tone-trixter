# Tone Trixie — enclosure

1590XX landscape box. **`enclosure.py` is the single source of truth** for the box + panel-part
positions, shared with the PCB (the board placement in `../pcb/` is made to match it, so the template
and the board cannot drift). Change a position once and re-render.

Convention locked here: **INPUT on the RIGHT, OUTPUT on the LEFT** (signal R→L), encoder right of the
centred screen.

## Rev B changes (2026-12-17)
- **Encoder hole → slot toward the FRONT** (`ENC_SLOT_FWD = 8.5`, slot **7×15.5** overall). The board goes in
  jacks-first, so the shaft starts forward and slides back. Rev A's hand-filed 15 mm slot fit but was a bit sticky;
  15.5 keeps the front edge 12.0 mm from the shaft centre, under the 24.5 mm knob (12.25). Solid Ø7 = final shaft,
  dashed Ø7 = slot end, dotted circle = knob. Generation fails if the slot ever outgrows the knob.
- **H1/H2 CSS-8 standoff bases** (14 mm square, dash-dot) marked on the top face at enc (125.5, 62) / (20, 71) —
  **not drilled**; the adhesive base sticks to the top-face inner surface, so keep those patches clean and flat.
- **LEDs:** same Ø3 holes; the 3 mm LEDs are soldered direct to the board (stock blocks too tall), leads set by test-fit.
- All other panel positions re-checked against the Rev B board (SW1, D4/D5, J1/J2/J8) — unchanged.

## Chassis ground screw (2026-12-18)
- **Right side wall**, beside IN A, under the board: O3.2 at y=95, z=12 (`enclosure.RIGHT`), drawn on a new
  fold-out right-wall panel. M3x8 + star washer + ring lug + nut; wire to the input-jack sleeve / board GND.
- On the **body**, not the bottom lid, so the lid opens without unplugging. Paint the outside only; keep the lid's
  mating rim and screw bosses bare so the lid bonds. Scrape bare metal under the lug; check the battery box by eye.

## Tools (`tools/`)
- `gen_template.py` — 1:1 **OUTSIDE drilling template** (box net: top face + rear/left/right wall flaps). → `out/drilling_template.svg`
- `gen_side_elevation.py` — 1:1 **side elevation** (Z-stack of OLED/encoder/Seed/jack/cavity). → `out/side_elevation.svg`
- `gen_rear_wall_template.py` — 1:1 **rear-wall fit template** seen from behind (jack row + IN B combo vs the lid floors). → `out/rear_wall_xlr_template.svg`
- `gen_tayda_drill.py` — **Tayda drill-tool coordinates** for the Tayda 1590XX-style box (face-centre mm, +0.4 mm coat on Ø, OLED/slot as lines, combo omitted). → `out/tayda_drill.md`
- `gen_tayda_uv.py` — **Tayda UV print PDFs** for side A (117 × 141 mm portrait, true CMYK, optional RDG_GLOSS spot layer), from the UV DTF face art. → `paint/tone-trixie-tayda-uv-face{,-gloss}.pdf`
- `gen_logo_sticker.py` — logo: transparent PNGs + **face-size UV DTF transfer** (knock-outs, varnish layer, A3/A4 gang sheets), placed by `gen_logo_layout.py`. → `paint/` (see `paint/README.md`)
- `gen_place.py` — ⚠ **dead** (old auto-placer; board placement is hand-tuned in pcbnew). Needs KiCad's `pcbnew`.

## Regenerate
```sh
python3 tools/gen_template.py
python3 tools/gen_side_elevation.py
python3 tools/gen_rear_wall_template.py
# SVG -> PDF (1:1, print this) + PNG preview:
for n in drilling_template side_elevation rear_wall_xlr_template; do
  rsvg-convert -f pdf out/$n.svg -o out/$n.pdf
  rsvg-convert -f png -w 2000 -b white out/$n.svg -o out/${n}_preview.png
done
```
⚠ Print the template at **100% / actual size** and confirm the 100 mm ruler reads 100.0 before drilling.

## Outputs (`out/`)
Each drawing is `<name>.svg` (source) + `<name>.pdf` (print at 100%) + `<name>_preview.png` (quick look).
- `drilling_template` — the panel drilling template (tape outside, ink up, drill from outside; register by the box centre — mark the diagonals).
- `side_elevation` — the Z-stack side view.
- `rear_wall_xlr_template` — the rear wall seen from behind, with the combo barrel vs the lid floors.

# Tone Trixter — enclosure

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

## Tools (`tools/`)
- `gen_template.py` — 1:1 **OUTSIDE drilling template** (box net: top face + rear-wall fold-up flap). → `out/drilling_template.svg`
- `gen_side_elevation.py` — 1:1 **side elevation** (Z-stack of OLED/encoder/Seed/jack/cavity). → `out/side_elevation.svg`
- `gen_place.py` — ⚠ **dead** (old auto-placer; board placement is hand-tuned in pcbnew). Needs KiCad's `pcbnew`.

## Regenerate
```sh
python3 tools/gen_template.py
python3 tools/gen_side_elevation.py
# SVG -> PDF (1:1) + PNG preview:
rsvg-convert -f pdf out/drilling_template.svg -o out/drilling_template.pdf
rsvg-convert -f png -w 2000 -b white out/drilling_template.svg -o out/drilling_template_preview.png
rsvg-convert -f pdf out/side_elevation.svg -o out/side_elevation.pdf
rsvg-convert -f png -w 1800 -b white out/side_elevation.svg -o out/side_elevation_preview.png
```
⚠ Print the template at **100% / actual size** and confirm the 100 mm ruler reads 100.0 before drilling.

## Outputs (`out/`)
- `drilling_template.{svg,pdf,png}` — the panel drilling template (tape outside, ink up, drill from outside; register by the box centre — mark the diagonals).
- `side_elevation.{svg,pdf,png}` — the Z-stack side view.

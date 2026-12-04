#!/usr/bin/env python3
"""
Tone Trixter PCB rev A — schematic generator.

Drawn from private/docs/daisy_pcb_brief_2026-09-16.md §3 (front end = Seed3 datasheet Fig 3.3 with
rev D's Vref; output = Fig 3.6 at unity; parallel diode-OR power; one plane with a NetTie star; I²C
series R + pull-ups; SD socket on the SDMMC pins). Pin numbers come from daisy/board.h.

Output: ../tone_trixter.kicad_sch  (KiCad 8 format; opens in KiCad 10). Re-run after any change —
the .kicad_sch is generated, never hand-edited. Check: kicad-cli sch erc / export netlist.
"""
import pathlib, csv, re, sys
sys.path.insert(0, str(pathlib.Path(__file__).parent))
from kisch import Sch, Sym, U
import kisym

HERE = pathlib.Path(__file__).resolve().parent
OUT  = HERE.parent / "tone_trixter.kicad_sch"
CSV  = HERE / "../../../private/docs/reference/Seed3_pinout.csv"

# ---------------------------------------------------------------- footprints (JLC-assemblable)
FP = {
    "R":     "Resistor_SMD:R_0805_2012Metric",
    "C":     "Capacitor_SMD:C_0805_2012Metric",
    "C1210": "Capacitor_SMD:C_1210_3225Metric",   # 1u C0G (low-permittivity dielectric needs the bigger case)
    "Cfilm": "Capacitor_THT:C_Rect_L7.2mm_W7.2mm_P5.00mm_FKS2_FKP2_MKS2_MKP2",   # Wima MKS2 10u/50V
    "Cel":   "Capacitor_THT:CP_Radial_D6.3mm_P2.50mm",
    "OPA":   "Package_SO:SOIC-8_3.9x4.9mm_P1.27mm",
    "SMA":   "Diode_SMD:D_SMA",
    "PF":    "Fuse:Fuse_1812_4532Metric",
    "LED":   "LED_THT:LED_D3.0mm",
    "JST2":  "Connector_JST:JST_XH_B2B-XH-A_1x02_P2.50mm_Vertical",
    "JST3":  "Connector_JST:JST_XH_B3B-XH-A_1x03_P2.50mm_Vertical",
    "K3599": "TT:K3599_TRS_6leg",   # ✅ board-mount TRS jack, measured off the part 2026-10-10 (IN A, IN B, OUT)
    "HDR4":  "Connector_PinHeader_2.54mm:PinHeader_1x04_P2.54mm_Horizontal",
    "HDR20": "Connector_PinSocket_2.54mm:PinSocket_1x20_P2.54mm_Vertical",
    "DAISY": "Module:Electrosmith_Daisy_Seed",   # 2×20, 40 pads -- the real Seed footprint (not 1×20!)
    "ENC":   "Rotary_Encoder:RotaryEncoder_Alps_EC11E-Switch_Vertical_H20mm_CircularMountingHoles",
    "SD":    "Connector_Card:microSD_HC_Hirose_DM3AT-SF-PEJM5",
    "TP":    "TestPoint:TestPoint_Pad_D1.5mm",
    "NT":    "NetTie:NetTie-2_SMD_Pad0.5mm",
    "JP":    "Jumper:SolderJumper-2_P1.3mm_Open_RoundedPad1.0x1.5mm",
}

# ---------------------------------------------------------------- Seed3 symbol from the pinout CSV
def seed3_symbol():
    rows = list(csv.DictReader(open(CSV)))
    names = {}
    for r in rows:
        n = int(r["PINOUT"]); dn = r["DAISY PIN NAME*"].replace('"', '').replace(", ", "/")
        fn = r["PRIMARY FUNCTION"]
        if dn == "NC": nm = fn.replace("AUDIO IN L", "AUDIO_IN_1").replace("AUDIO IN R", "AUDIO_IN_2") \
                              .replace("AUDIO OUT L", "AUDIO_OUT_1").replace("AUDIO OUT R", "AUDIO_OUT_2")
        else: nm = dn
        names[n] = nm.replace(" ", "")
    names[40] = "DGND"
    # extra hints from board.h
    hint = {2: "D1/SD_DAT3", 3: "D2/SD_DAT2", 4: "D3/SD_DAT1", 5: "D4/SD_DAT0", 6: "D5/SD_CMD", 7: "D6/SD_CLK",
            12: "D11/SCL", 13: "D12/SDA", 36: "D29/USB_D-", 37: "D30/USB_D+"}
    names.update(hint)
    pins = []
    W, H = 25.4, 27.94   # half width, half height (fits 20 pins per side at 2.54)
    for n in range(1, 41):
        side_a = n <= 20
        i = (n - 1) if side_a else (40 - n)          # top→bottom on A; bottom→top on B (matches the header)
        y = round(H - 2.54 - i * 2.54, 2)
        x = round(-W - 2.54 if side_a else W + 2.54, 2)
        rot = 0 if side_a else 180
        kind = "power_in" if names[n] in ("VIN", "AGND", "DGND") else ("power_out" if names[n].startswith("+3V3") else
               ("input" if "AUDIO_IN" in names[n] else ("output" if "AUDIO_OUT" in names[n] else "bidirectional")))
        pins.append(f'''      (pin {kind} line (at {x} {y} {rot}) (length 2.54)
        (name "{names[n]}" (effects (font (size 1.016 1.016))))
        (number "{n}" (effects (font (size 1.016 1.016)))))''')
    body = f'''(symbol "TT:Daisy_Seed3"
    (pin_names (offset 0.762)) (exclude_from_sim no) (in_bom yes) (on_board yes)
    (property "Reference" "U" (at 0 {H+1.27} 0) (effects (font (size 1.27 1.27))))
    (property "Value" "Daisy_Seed3" (at 0 {-H-1.27} 0) (effects (font (size 1.27 1.27))))
    (property "Footprint" "" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))
    (property "Datasheet" "" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))
    (symbol "Daisy_Seed3_0_1"
      (rectangle (start {-W} {H}) (end {W} {-H}) (stroke (width 0.254) (type default)) (fill (type background))))
    (symbol "Daisy_Seed3_1_1"
{chr(10).join(pins)}
    )
  )'''
    return body

# ---- custom TT symbols: a registry so multiple ICs (Daisy, TPA6130A2, mic preamp, ...) coexist ----
TT_SYMS = {"Daisy_Seed3": seed3_symbol()}
def custom_ic(name, value, pins):
    """Register a rectangular IC symbol under lib 'TT' and return ('TT', name) for Sym().
    pins = [(number, pin_name, side, etype)], side 'L'/'R', etype a KiCad pin type
    (power_in / input / output / bidirectional / passive / ...). Pins stack top→bottom per side."""
    L = [p for p in pins if p[2] == 'L']; R = [p for p in pins if p[2] == 'R']
    rows = max(len(L), len(R)); H = round((rows + 1) * 2.54 / 2, 2)
    W = round((max(len(value) + 2, 10) * 0.9 + 3) / 2.54) * 2.54   # snap to 2.54 mm so pins land on the connection grid (ERC)
    def row(ps, side):
        o = []
        for i, (num, pn, _, et) in enumerate(ps):
            y = round(H - 2.54 - i * 2.54, 2); x = (-W if side == 'L' else W); rot = (0 if side == 'L' else 180)
            o.append(f'''      (pin {et} line (at {x} {y} {rot}) (length 2.54)
        (name "{pn}" (effects (font (size 1.016 1.016))))
        (number "{num}" (effects (font (size 1.016 1.016)))))''')
        return o
    pinsx = row(L, 'L') + row(R, 'R')
    TT_SYMS[name] = f'''(symbol "TT:{name}"
    (pin_names (offset 0.762)) (exclude_from_sim no) (in_bom yes) (on_board yes)
    (property "Reference" "U" (at 0 {H+1.27} 0) (effects (font (size 1.27 1.27))))
    (property "Value" "{value}" (at 0 {-H-1.27} 0) (effects (font (size 1.27 1.27))))
    (property "Footprint" "" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))
    (property "Datasheet" "" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))
    (symbol "{name}_0_1"
      (rectangle (start {-W} {H}) (end {W} {-H}) (stroke (width 0.254) (type default)) (fill (type background))))
    (symbol "{name}_1_1"
{chr(10).join(pinsx)}
    )
  )'''
    return ("TT", name)
# monkey-patch the library lookup so Sym() can see the custom symbols
_orig_sym, _orig_pins = kisym.lib_symbol, kisym.lib_pins
def _lib_symbol(lib, name):
    return TT_SYMS[name] if lib == "TT" else _orig_sym(lib, name)
def _lib_pins(lib, name):
    if lib != "TT": return _orig_pins(lib, name)
    return [(m.group(5), m.group(4), float(m.group(1)), float(m.group(2)), int(m.group(3)))
            for m in re.finditer(r'\(pin \w+ line \(at ([-\d.]+) ([-\d.]+) (\d+)\).*?\(name "([^"]+)".*?\(number "([^"]+)"', TT_SYMS[name], re.S)]
kisym.lib_symbol, kisym.lib_pins = _lib_symbol, _lib_pins
import kisch; kisch.lib_symbol, kisch.lib_pins = _lib_symbol, _lib_pins

# ---------------------------------------------------------------- helpers
S = Sch("tone_trixter", paper="A2")
G = 2.54
def g(x, y): return (round(x * G, 4), round(y * G, 4))       # grid units → mm

def note(text, at, size=1.8, width=58):
    """Word-wrap `text` to ~`width` chars/line and emit stacked text lines that grow UPWARD
       from `at` — the bottom (last) line sits exactly at `at`, so a long note never intrudes
       on the circuit below it; extra lines stack into the gap above. 1-line notes == S.text."""
    words, lines, cur = text.split(), [], ""
    for w in words:
        if cur and len(cur) + 1 + len(w) > width: lines.append(cur); cur = w
        else: cur = (cur + " " + w) if cur else w
    if cur: lines.append(cur)
    x, y = at; n = len(lines)
    for i, ln in enumerate(lines):
        S.text(ln, (x, round(y - (n - 1 - i) * G, 4)), size)

refs = {"D": 3}     # D1–D3 are the power diodes, named explicitly; LEDs continue from D4
def ref(prefix):
    refs[prefix] = refs.get(prefix, 0) + 1
    return f"{prefix}{refs[prefix]}"

def R(value, at, rot=0, fp="R", dnp=False, **f):
    s = S.add(Sym("Device", "R", ref("R"), value, at, rot, footprint=FP[fp], fields=f)); s.dnp = dnp; return s
def C(value, at, rot=0, fp="C", polar=False, **f):
    return S.add(Sym("Device", "C_Polarized" if polar else "C", ref("C"), value, at, rot, footprint=FP[fp], fields=f))
def gnd(at, net="GNDA"):
    return S.power(net, at, 0)
def rail(net, at):     # +9VA / +3V3D / VIN as power symbols pointing up; VREF as a global label
    if net == "VREF":      # driven by an op-amp OUTPUT, so a power symbol (power_in) would trip ERC
        S.glabel("VREF", at, 90); return None
    lib_name = {"+3V3D": "+3V3", "VIN": "VDC", "+9VA": "+9V", "+3V3A": "+3V3"}[net]
    s = Sym("power", lib_name, "#PWR", net, at, 0); s.value = net
    S.add(s); return s
def tp(name, at):
    s = S.add(Sym("Connector", "TestPoint", ref("TP"), name, at, 0, footprint=FP["TP"])); return s

def opamp_half(refname, unit, at, rot=0):
    return S.add(Sym("Amplifier_Operational", "OPA2134", refname, "OPA1642AIDR", at, rot, unit=unit, footprint=FP["OPA"],
                     fields={"LCSC": "C67640", "Note": "TI OPA1642 SoundPlus JFET dual; Fig 3.3/3.6 topology. C67640 = JLC-assembly stock (C126004 was LCSC-catalog-only, not placeable)"}))
def opamp_power(refname, at):
    # LCSC on EVERY unit (incl. this power unit) so the BOM doesn't split the dual
    # op-amp into with-LCSC / without-LCSC rows (JLC then flags "repeated designator").
    return S.add(Sym("Amplifier_Operational", "OPA2134", refname, "OPA1642AIDR", at, 0, unit=3, footprint=FP["OPA"],
                     fields={"LCSC": "C67640"}))

# ================================================================ 1. POWER (top-left)
note("POWER — parallel diode-OR (pinmap §4n), no regulator. VIN abs max 17 V: 12 V adapters yes, 18 V no.", g(4, 3), 1.8)
# DC jack lead (panel jack → JST 2-pin): pin1 = centre (−, Boss convention: sleeve +), pin2 = sleeve
j_dc = S.add(Sym("Connector", "Conn_01x02_Pin", "J3", "DC 2.1mm lead", g(6, 8), 0, footprint=FP["JST2"], fields={"Note": "panel DC jack, centre-negative: pin1 +(sleeve) pin2 −(centre)"}))
f1   = S.add(Sym("Device", "Polyfuse", "F1", "500mA", g(14, 7), 90, footprint=FP["PF"], fields={"LCSC": "C883141", "Note": "1812 PTC 0.5 A hold, 30 V (BNstar BSMD1812-050-30V). NB: C883116 was a SUB-1812 pkg that did not match this 1812 land — JLC held order W2026110604070777 on it (manufacture log 2026-11-05); the LCSC package MUST match the footprint."}))
d1   = S.add(Sym("Device", "D_Schottky", "D1", "SS34", g(22, 7), 180, footprint=FP["SMA"], fields={"LCSC": "C8678", "Note": "= 1N5822 role: adapter OR"}))
j_bt = S.add(Sym("Connector", "Conn_01x02_Pin", "J4", "Battery lead", g(6, 14), 0, footprint=FP["JST2"], fields={"Note": "Beston 9 V pack: pin1 +, pin2 − (goes to OUT ring, not to GND)"}))
d2   = S.add(Sym("Device", "D_Schottky", "D2", "SS34", g(22, 13), 180, footprint=FP["SMA"], fields={"LCSC": "C8678", "Note": "battery OR"}))
d3   = S.add(Sym("Device", "D_TVS", "D3", "SMAJ15A", g(30, 10), 270, footprint=FP["SMA"], fields={"LCSC": "C86819"}))  # C86819 = SMAJ15A/TR13, 59k stock (C129213 was out of stock). ⚠ rot 270 (was 90) so pin1=cathode faces the VIN bus — see the D3 wiring note below (Rev B backlog #4)
c_b1 = C("100u/25V", g(34, 10), 0, fp="Cel", polar=True)
c_b2 = C("10u", g(38, 10), 0)
c_b3 = C("100n", g(42, 10), 0)
# wires: DC + → fuse → D1 → VIN ; DC − → GNDD
S.wire(j_dc.pin(1), f1.pin(1), via='h'); S.wire(f1.pin(2), d1.pin(2), via='h')
S.wire(j_dc.pin(2), (j_dc.pin(2)[0] + G, j_dc.pin(2)[1])); gnd((j_dc.pin(2)[0] + G, j_dc.pin(2)[1]), "GNDD")
S.wire(j_bt.pin(1), d2.pin(2), via='h')
S.glabel("BATT-", j_bt.pin(2), 0)
vin_bus_y = d1.pin(1)[1]
S.wire(d1.pin(1), (c_b3.pin(1)[0], vin_bus_y))
S.wire(d2.pin(1), (d2.pin(1)[0] + G, d2.pin(1)[1])); S.wire((d2.pin(1)[0] + G, d2.pin(1)[1]), (d2.pin(1)[0] + G, vin_bus_y)); S.junction((d2.pin(1)[0] + G, vin_bus_y))
# ⚠ Rev B FIX (backlog #4 — root cause of the board #1 power bring-up saga, 2026-11-18): D3 was
#   REVERSED on Rev A — anode on VIN, cathode on GND — so it acted as a plain forward diode VIN→GND
#   and clamped VIN to ~0.7 V. The error was HERE: the loop special-cased d3 to pin(2)→VIN.
#   D3 is Device:D_TVS, a BIDIRECTIONAL symbol (pins A1/A2, NON-polarised) — the symbol gives no
#   polarity. SMAJ15A is UNIDIRECTIONAL, so polarity is set by the D_SMA FOOTPRINT: pad 1 = cathode
#   (verified 2026-11-29 against the KiCad lib — F.Fab cathode bar + triangle apex at pad 1, same as
#   D_Schottky pin1=K). KiCad maps symbol pin1→pad1, so pin(1)→VIN puts the CATHODE on VIN (correct:
#   reverse-biased, blocks to 15 V). D3 now wires exactly like the caps (pin1=top→VIN, pin2=bot→GND).
#   ⚠ The symmetric symbol can't constrain the placed part's orientation — the CPL rotation review
#   MUST confirm the band (cathode) faces VIN at placement (backlog #4; audit all polarised parts).
for c in (d3, c_b1, c_b2, c_b3):
    top = c.pin(1)
    bot = c.pin(2)
    S.wire((top[0], vin_bus_y), top); S.junction((top[0], vin_bus_y))
    gnd(bot, "GNDD")
rail("VIN", (c_b3.pin(1)[0], vin_bus_y))
S.add(Sym("power", "PWR_FLAG", "#FLG1", "PWR_FLAG", (c_b3.pin(1)[0] + G, vin_bus_y), 0)); S.wire((c_b3.pin(1)[0], vin_bus_y), (c_b3.pin(1)[0] + G, vin_bus_y))
S.add(Sym("power", "PWR_FLAG", "#FLG2", "PWR_FLAG", (j_dc.pin(2)[0] + G, j_dc.pin(2)[1]), 0))
note("Rail = VIN (≈8.6 V battery / ≈11.6 V adapter). Battery − returns via the OUT ring (the power switch).", g(4, 20), 1.4)

# +9VA filtered analog rail: VIN → 100R → 100u → +9VA
r_f  = R("100R", g(50, 8), 90)
c_f  = C("100u/25V", g(56, 10), 0, fp="Cel", polar=True)
rail("VIN", r_f.pin(1)); S.wire(r_f.pin(2), (c_f.pin(1)[0], r_f.pin(2)[1])); S.wire((c_f.pin(1)[0], r_f.pin(2)[1]), c_f.pin(1)); gnd(c_f.pin(2), "GNDA")
rail("+9VA", (c_f.pin(1)[0], r_f.pin(2)[1])); S.junction((c_f.pin(1)[0], r_f.pin(2)[1]))
note("+9VA: RC-filtered op-amp rail (brief §3.4).", g(48, 14), 1.4)
S.add(Sym("power", "PWR_FLAG", "#FLG3", "PWR_FLAG", (c_f.pin(1)[0] + 2*G, r_f.pin(2)[1]), 0)); S.wire((c_f.pin(1)[0], r_f.pin(2)[1]), (c_f.pin(1)[0] + 2*G, r_f.pin(2)[1]))

# Ground star: NetTie AGND ↔ DGND, ONE point (Seed3 datasheet Fig 1.5). Enclosure bond on AGND.
nt = S.add(Sym("Device", "NetTie_2", "NT1", "STAR", g(72, 10), 0, footprint=FP["NT"], fields={"Note": "the ONE AGND↔DGND join; place at power entry next to Seed DGND"}))
gnd(nt.pin(1), "GNDA"); gnd(nt.pin(2), "GNDD")
S.add(Sym("power", "PWR_FLAG", "#FLG4", "PWR_FLAG", (nt.pin(1)[0], nt.pin(1)[1] - 2*G), 0)); S.wire(nt.pin(1), (nt.pin(1)[0], nt.pin(1)[1] - 2*G))
note("GROUND STAR — NT1 is the single AGND↔DGND join (pinmap §4l). Place at the power-entry corner.", g(48, 17), 1.4)
j_bond = S.add(Sym("Connector", "Conn_01x02_Pin", "J5", "Enclosure bond", g(84, 8), 0, footprint=FP["JST2"], fields={"Note": "both pins AGND (pinmap §4j2) → one lug on the casting"}))
gnd(j_bond.pin(1), "GNDA"); gnd(j_bond.pin(2), "GNDA")

# ================================================================ 2. SEED3 (centre-left)
seed = S.add(Sym("TT", "Daisy_Seed3", "U4", "Daisy Seed3", g(30, 50), 0, footprint=FP["DAISY"],
                 fields={"Note": "2 × 20-way 0.1\" sockets (Sullins PPTC201LFBN-RC); Seed plugs in component-side up"}))
note("DAISY SEED3 — pin numbers per daisy/board.h. Unused GPIO marked NC.", g(4, 24), 1.8)
def seed_net(num, net, stub=2, rot=None, glabel=True):
    p = seed.pin(num)
    left = p[0] < seed.at[0]
    q = (p[0] - stub * G, p[1]) if left else (p[0] + stub * G, p[1])
    S.wire(p, q)
    if glabel: S.glabel(net, q, 180 if left else 0)
    return q
# side A
seed_net(2, "SD_DAT3"); seed_net(3, "SD_DAT2"); seed_net(4, "SD_DAT1"); seed_net(5, "SD_DAT0"); seed_net(6, "SD_CMD"); seed_net(7, "SD_CLK")
seed_net(8, "SD_CD")
seed_net(12, "SCL_U"); seed_net(13, "SDA_U"); seed_net(14, "OLED_RES"); seed_net(15, "ENC_SW")
seed_net(16, "AIN1"); seed_net(17, "AIN2"); seed_net(18, "AOUT1")
for n in (1, 9, 10, 11, 19): S.noconnect(seed.pin(n))
q = seed.pin(20); S.wire(q, (q[0], q[1] + G)); gnd((q[0], q[1] + G), "GNDA")
# side B
q = seed.pin(21); S.wire(q, (q[0] + G, q[1])); rail("+3V3A", (q[0] + G, q[1]))
seed_net(22, "ENC_A"); seed_net(23, "ENC_B")
seed_net(26, "LED1"); seed_net(27, "LED2")
seed_net(28, "FSW_R"); seed_net(32, "FSW_L")
for n in (24, 25, 29, 30, 31, 34, 36, 37): S.noconnect(seed.pin(n))   # 33/D26→PH_EN; 35/D28→SD_PWR_EN (below)
seed_net(35, "SD_PWR_EN")   # D28 (pin 35) — microSD VDD load-switch enable, ACTIVE LOW (LOW = card on). Rev B #6 = the shipped Rev A D28 bodge formalised onto the PCB (private/docs/sd_coldboot_bodge_revA.md).
q = seed.pin(38); S.wire(q, (q[0] + G, q[1])); rail("+3V3D", (q[0] + G, q[1]))
q = seed.pin(39); S.wire(q, (q[0] + G, q[1])); rail("VIN", (q[0] + G, q[1]))
q = seed.pin(40); S.wire(q, (q[0] + G, q[1])); S.wire((q[0] + G, q[1]), (q[0] + G, q[1] - 2*G)); gnd((q[0] + G, q[1] - 2*G), "GNDD")
note("USB: the Seed's own USB-C port via the panel extender — no board connection (D29/D30 NC).", g(4, 76), 1.4)

# ================================================================ 3. FRONT END — Fig 3.3 with rev D Vref
VREF_BIAS_TAPS = []   # 1 M VREF bias tap per channel → local VREF bypass cap, placed at the END (2026-10-21)
def front_end(chan, y0, uref, jack_ref, jack_note, in_net, ain_net, jack_fp=None, make_jack=True):
    """One channel of the Seed3 Fig 3.3 instrument input. y0 in grid units. Returns nothing; draws.
       make_jack=False: no jack drawn here — the chain input is fed externally through the `in_net`
       label (CH B: the combo jack in the XLR/mic block drives IN2_TIP; its 1/4in switch selects
       stomp-box piezo vs mic-preamp, 2026-10-29)."""
    x = 4
    jack_fp = jack_fp or FP["JST3"]
    note(f"FRONT END CH {chan} — Seed3 Fig 3.3 (RF stopper · unity follower · pole+pad · inverting unity · 100R+33n), Vref = rev D 2.7 V. Rin 1 M (K&K 24.5 nF → 6.5 Hz).", g(x, y0 - 3), 1.8)
    if make_jack:
        j = S.add(Sym("Connector", "Conn_01x03_Pin", jack_ref, f"IN{chan} jack lead", g(x + 2, y0 + 2), 0, footprint=jack_fp, fields={"Note": jack_note}))
        # pins: 1 tip, 2 ring, 3 sleeve
        tip = j.pin(1); ring = j.pin(2); slv = j.pin(3)
        S.wire(slv, (slv[0] + G, slv[1])); gnd((slv[0] + G, slv[1]), "GNDA")
        S.wire(ring, (ring[0] + G, ring[1])); S.noconnect((ring[0] + G, ring[1]))    # ring link is AT THE JACK (pinmap §4e)
    else:
        tip = g(x + 4, y0 + 2)   # synthetic chain-input node; fed by the combo jack elsewhere via the in_net label
    S.glabel(in_net, tip, 0)
    tp(in_net, (tip[0] + 2*G, tip[1] - 2*G)); S.wire(tip, (tip[0] + 2*G, tip[1])); S.wire((tip[0] + 2*G, tip[1]), (tip[0] + 2*G, tip[1] - 2*G)); S.junction((tip[0] + 2*G, tip[1]))   # T: tip→cap passes through here, so the TP stub needs a junction
    # chain along y = yc
    yc = tip[1]
    cin = C("330n", (tip[0] + 5*G, yc), 90, fp="C", Note="C0G/NP0 0805 (was 10u film); LF corner is set by the piezo 24.5n into 1M, so this value is ~irrelevant down to ~100n; small/low-profile fits under the TRS jack")          # rot 90 → horizontal, pin1 left
    S.wire(tip, cin.pin(1)) if cin.pin(1)[0] < cin.pin(2)[0] else S.wire(tip, cin.pin(2))
    node_a = cin.pin(2) if cin.pin(1)[0] < cin.pin(2)[0] else cin.pin(1)
    rin = R("1M", (node_a[0] + 2*G, yc + 4*G), 0)                     # vertical, to VREF
    S.wire(node_a, (rin.pin(1)[0], yc)); S.wire((rin.pin(1)[0], yc), rin.pin(1)); S.junction((rin.pin(1)[0], yc))
    vbias = (rin.pin(2)[0], rin.pin(2)[1] + G); VREF_BIAS_TAPS.append(vbias)   # for the local VREF bypass, below
    S.wire(rin.pin(2), vbias); rail("VREF", vbias)
    rstop = R("100R", (rin.pin(1)[0] + 4*G, yc), 90)
    S.wire((rin.pin(1)[0], yc), min(rstop.pin(1), rstop.pin(2)))
    node_b = max(rstop.pin(1), rstop.pin(2))
    cstop = C("100p", (node_b[0] + 2*G, yc + 4*G), 0)
    S.wire(node_b, (cstop.pin(1)[0], yc)); S.wire((cstop.pin(1)[0], yc), cstop.pin(1)); S.junction((cstop.pin(1)[0], yc)); gnd(cstop.pin(2), "GNDA")
    # follower
    a = opamp_half(uref, 1, (cstop.pin(1)[0] + 6*G, yc + G))          # pin 3 '+' sits at at.y - 2.54 = yc
    S.wire((cstop.pin(1)[0], yc), a.pin(3))
    out_a = a.pin(1)
    # feedback: out → − (unity)
    m = a.pin(2)
    S.wire(out_a, (out_a[0] + G, out_a[1])); S.wire((out_a[0] + G, out_a[1]), (out_a[0] + G, m[1] + 2*G)); S.wire((out_a[0] + G, m[1] + 2*G), (m[0] - G, m[1] + 2*G)); S.wire((m[0] - G, m[1] + 2*G), (m[0] - G, m[1])); S.wire((m[0] - G, m[1]), m)
    S.junction((out_a[0] + G, out_a[1]))
    tp(f"A{chan}_OUT", (out_a[0] + G, out_a[1] - 3*G)); S.wire((out_a[0] + G, out_a[1]), (out_a[0] + G, out_a[1] - 3*G))
    # 3k3 → node_c ; 1n to GND ; 4k7 to VREF (pad, DNP)
    r33 = R("3k3", (out_a[0] + 4*G, out_a[1]), 90)
    S.wire((out_a[0] + G, out_a[1]), min(r33.pin(1), r33.pin(2)))
    node_c = max(r33.pin(1), r33.pin(2)); yc2 = node_c[1]
    c1n = C("1n", (node_c[0] + 2*G, yc2 + 4*G), 0)
    S.wire(node_c, (c1n.pin(1)[0], yc2)); S.wire((c1n.pin(1)[0], yc2), c1n.pin(1)); S.junction((c1n.pin(1)[0], yc2)); gnd(c1n.pin(2), "GNDA")
    rpad = R("4k7 (DNP=no pad)", (c1n.pin(1)[0] + 3*G, yc2 + 4*G), 0, dnp=True, Note="fit for −4.6 dB pad (brief §3.1); DNP = as measured")
    S.wire((c1n.pin(1)[0], yc2), (rpad.pin(1)[0], yc2)); S.wire((rpad.pin(1)[0], yc2), rpad.pin(1)); S.junction((rpad.pin(1)[0], yc2))
    S.wire(rpad.pin(2), (rpad.pin(2)[0], rpad.pin(2)[1] + G)); rail("VREF", (rpad.pin(2)[0], rpad.pin(2)[1] + G))
    # 10u film → 10k → inverting stage
    c2 = C("1u", (rpad.pin(1)[0] + 4*G, yc2), 90, fp="C1210", Note="C0G/NP0 1210 (was 10u film); inter-stage coupling into the 10k inverting input, corner 1/(2pi*10k*1u)=16Hz -- keep >=1u")
    S.wire((rpad.pin(1)[0], yc2), min(c2.pin(1), c2.pin(2)))
    r10 = R("10k", (max(c2.pin(1), c2.pin(2))[0] + 4*G, yc2), 90)
    S.wire(max(c2.pin(1), c2.pin(2)), min(r10.pin(1), r10.pin(2)))
    node_d = max(r10.pin(1), r10.pin(2))
    b = opamp_half(uref, 2, (node_d[0] + 5*G, yc2 + G), 0)            # − pin (6) at at.y+2.54... wants node_d at pin 6
    # pin 6 '-' is at (-7.62, -2.54) lib → sch y = at.y + 2.54 ; put at.y = yc2 - G so pin6.y = yc2
    b.at = (round(node_d[0] + 5*G, 3), round(yc2 - G, 3))
    S.wire(node_d, b.pin(6))
    S.wire(b.pin(5), (b.pin(5)[0] - G, b.pin(5)[1])); S.wire((b.pin(5)[0] - G, b.pin(5)[1]), (b.pin(5)[0] - G, b.pin(5)[1] - 2*G)); rail("VREF", (b.pin(5)[0] - G, b.pin(5)[1] - 2*G))
    # feedback 10k ∥ 330p from out (pin 7) to − (pin 6)
    o = b.pin(7)
    rf = R("10k", (node_d[0] + 5*G, yc2 - 5*G), 90)
    cf = C("330p", (node_d[0] + 5*G, yc2 - 8*G), 90)
    S.wire(node_d, (node_d[0], yc2 - 8*G)); S.junction(node_d)
    S.wire((node_d[0], yc2 - 5*G), min(rf.pin(1), rf.pin(2))); S.junction((node_d[0], yc2 - 5*G))
    S.wire((node_d[0], yc2 - 8*G), min(cf.pin(1), cf.pin(2)))
    S.wire(max(rf.pin(1), rf.pin(2)), (o[0] + G, yc2 - 5*G)); S.wire(max(cf.pin(1), cf.pin(2)), (o[0] + G, yc2 - 8*G))
    S.wire((o[0] + G, yc2 - 8*G), (o[0] + G, o[1])); S.wire(o, (o[0] + G, o[1])); S.junction((o[0] + G, yc2 - 5*G)); S.junction((o[0] + G, o[1]))
    # 100R + 33n → AIN
    r100 = R("100R", (o[0] + 4*G, o[1]), 90)
    S.wire((o[0] + G, o[1]), min(r100.pin(1), r100.pin(2)))
    node_e = max(r100.pin(1), r100.pin(2))
    c33 = C("33n", (node_e[0] + 2*G, node_e[1] + 4*G), 0)
    S.wire(node_e, (c33.pin(1)[0], node_e[1])); S.wire((c33.pin(1)[0], node_e[1]), c33.pin(1)); S.junction((c33.pin(1)[0], node_e[1])); gnd(c33.pin(2), "GNDA")
    S.wire((c33.pin(1)[0], node_e[1]), (c33.pin(1)[0] + 3*G, node_e[1]))
    S.glabel(ain_net, (c33.pin(1)[0] + 3*G, node_e[1]), 0)
    tp(ain_net, (c33.pin(1)[0] + 2*G, node_e[1] - 2*G)); S.wire((c33.pin(1)[0] + 2*G, node_e[1]), (c33.pin(1)[0] + 2*G, node_e[1] - 2*G)); S.junction((c33.pin(1)[0] + 2*G, node_e[1]))
    note("Second stage inverts → firmware flips the sign (brief §3.1).", g(x + 62, y0 + 2), 1.2)

front_end("A", 86, "U1", "J1", "IN jack, K3599 board-mount TRS switched, bottom-mounted. pin1 tip · pin2 ring (sleeve–ring link AT THE JACK) · pin3 sleeve", "IN1_TIP", "AIN1", jack_fp=FP["K3599"])
# CH B input jack is the COMBO jack (XLR mic + 1/4in), created in the XLR/mic block below — it drives IN2_TIP.
front_end("B", 112, "U2", "J8", "IN B — fed by the combo jack (XLR mic OR 1/4in stomp-box/instrument) via IN2_TIP; see XLR block", "IN2_TIP", "AIN2", make_jack=False)

# ================================================================ 4. VREF + OUTPUT (Fig 3.6)
y0 = 138; x = 4
note("VREF — rev D bias: 1 M / 470 k from +9VA → 2.7 V. Buffered by U3B.", g(x, y0 - 3), 1.8)
rb1 = R("1M", g(x + 4, y0 + 2), 0); rb2 = R("470k", g(x + 4, y0 + 8), 0)
rail("+9VA", rb1.pin(1)); S.wire(rb1.pin(2), rb2.pin(1)); gnd(rb2.pin(2), "GNDA")
mid = rb1.pin(2); cb = C("100n", (mid[0] + 3*G, rb2.at[1]), 0)
S.wire(mid, (cb.pin(1)[0], mid[1])); S.wire((cb.pin(1)[0], mid[1]), cb.pin(1)); S.junction(mid); gnd(cb.pin(2), "GNDA")
ub = opamp_half("U3", 2, (cb.pin(1)[0] + 6*G, mid[1] + G))
S.wire((cb.pin(1)[0], mid[1]), ub.pin(5)); S.junction((cb.pin(1)[0], mid[1]))
o = ub.pin(7); m = ub.pin(6)
S.wire(o, (o[0] + G, o[1])); S.wire((o[0] + G, o[1]), (o[0] + G, m[1] + 2*G)); S.wire((o[0] + G, m[1] + 2*G), (m[0] - G, m[1] + 2*G)); S.wire((m[0] - G, m[1] + 2*G), (m[0] - G, m[1])); S.wire((m[0] - G, m[1]), m)
cv = C("10u", (o[0] + 3*G, o[1] + 3*G), 0)
S.wire((o[0] + G, o[1]), (cv.pin(1)[0], o[1])); S.wire((cv.pin(1)[0], o[1]), cv.pin(1)); S.junction((o[0] + G, o[1])); gnd(cv.pin(2), "GNDA")
S.wire((cv.pin(1)[0], o[1]), (cv.pin(1)[0] + 2*G, o[1])); rail("VREF", (cv.pin(1)[0] + 2*G, o[1])); S.junction((cv.pin(1)[0], o[1]))
tp("VREF", (cv.pin(1)[0] + 2*G, o[1] - 2*G)); S.wire((cv.pin(1)[0] + 2*G, o[1]), (cv.pin(1)[0] + 2*G, o[1] - 2*G))

x = 44
note("OUTPUT — Seed3 Fig 3.6 instrument-level stage, UNITY (Rin = Rf1 15k, Rf2 0R link; fit 18k for +7 dB). 100R source, 10u/10k out. OUT ring = battery −.", g(x, y0 - 6), 1.8)
yo = g(0, y0 + 2)[1]
S.glabel("AOUT1", g(x + 2, y0 + 2), 180)
co = C("1u", g(x + 5, y0 + 2), 90, fp="C1210", Note="C0G/NP0 1210 (was 10u film); output-stage input coupling, AOUT1 into 15k -> corner 1/(2pi*15k*1u)=10.6Hz; small/low-profile fits under the OUT jack")
S.wire(g(x + 2, y0 + 2), min(co.pin(1), co.pin(2)))
ri = R("15k", (max(co.pin(1), co.pin(2))[0] + 4*G, yo), 90)
S.wire(max(co.pin(1), co.pin(2)), min(ri.pin(1), ri.pin(2)))
nd = max(ri.pin(1), ri.pin(2))
ua = opamp_half("U3", 1, (nd[0] + 5*G, yo + G)); ua.at = (nd[0] + 5*G, yo + G)   # pin 2 '-' at at.y+2.54? pin2 lib y=-2.54 → sch y = at.y+2.54
ua.at = (round(nd[0] + 5*G, 3), round(yo - G, 3))
S.wire(nd, ua.pin(2))
S.wire(ua.pin(3), (ua.pin(3)[0] - G, ua.pin(3)[1])); S.wire((ua.pin(3)[0] - G, ua.pin(3)[1]), (ua.pin(3)[0] - G, ua.pin(3)[1] - 2*G)); rail("VREF", (ua.pin(3)[0] - G, ua.pin(3)[1] - 2*G))
o = ua.pin(1)
rf1 = R("15k", (nd[0] + 3*G, yo - 5*G), 90); rf2 = R("0R (18k = +7 dB)", (nd[0] + 8*G, yo - 5*G), 90, Note="link for unity; 18k adds +7 dB as Fig 3.6")
cfo = C("100p", (nd[0] + 5*G, yo - 8*G), 90)
S.wire(nd, (nd[0], yo - 8*G)); S.junction(nd)
S.wire((nd[0], yo - 5*G), min(rf1.pin(1), rf1.pin(2))); S.junction((nd[0], yo - 5*G))
S.wire(max(rf1.pin(1), rf1.pin(2)), min(rf2.pin(1), rf2.pin(2)))
S.wire((nd[0], yo - 8*G), min(cfo.pin(1), cfo.pin(2)))
S.wire(max(rf2.pin(1), rf2.pin(2)), (o[0] + G, yo - 5*G)); S.wire(max(cfo.pin(1), cfo.pin(2)), (o[0] + G, yo - 8*G))
S.wire((o[0] + G, yo - 8*G), (o[0] + G, o[1])); S.wire(o, (o[0] + G, o[1])); S.junction((o[0] + G, yo - 5*G)); S.junction((o[0] + G, o[1]))
ro = R("100R", (o[0] + 4*G, o[1]), 90)
S.wire((o[0] + G, o[1]), min(ro.pin(1), ro.pin(2)))
co2 = C("1u", (max(ro.pin(1), ro.pin(2))[0] + 4*G, o[1]), 90, fp="C1210", Note="C0G/NP0 1210 (was 10u film); output coupling to the OUT jack, drives amp input (>=470k) -> corner <1Hz; small/low-profile fits under J2")
S.wire(max(ro.pin(1), ro.pin(2)), min(co2.pin(1), co2.pin(2)))
ne = max(co2.pin(1), co2.pin(2))
r10k = R("10k", (ne[0] + 2*G, ne[1] + 4*G), 0)
S.wire(ne, (r10k.pin(1)[0], ne[1])); S.wire((r10k.pin(1)[0], ne[1]), r10k.pin(1)); S.junction((r10k.pin(1)[0], ne[1])); gnd(r10k.pin(2), "GNDA")
tp("OUT_TIP", (r10k.pin(1)[0] + 2*G, ne[1] - 2*G)); S.wire((r10k.pin(1)[0], ne[1]), (r10k.pin(1)[0] + 2*G, ne[1])); S.wire((r10k.pin(1)[0] + 2*G, ne[1]), (r10k.pin(1)[0] + 2*G, ne[1] - 2*G)); S.junction((r10k.pin(1)[0] + 2*G, ne[1]))
jo = S.add(Sym("Connector", "Conn_01x03_Pin", "J2", "OUT jack lead", (r10k.pin(1)[0] + 9*G, ne[1] - G), 180, footprint=FP["K3599"],
               fields={"Note": "OUT jack, K3599 board-mount TRS switched, bottom-mounted: pin1 tip · pin2 ring = BATTERY − (switches the pedal on) · pin3 sleeve"}))
# rot 180: pins on the left side; pin1 at at.y+2.54? compute
S.wire((r10k.pin(1)[0] + 2*G, ne[1]), jo.pin(1))
S.wire(jo.pin(2), (jo.pin(2)[0] - 2*G, jo.pin(2)[1])); S.glabel("BATT-", (jo.pin(2)[0] - 2*G, jo.pin(2)[1]), 180)
S.wire(jo.pin(3), (jo.pin(3)[0] - 2*G, jo.pin(3)[1])); gnd((jo.pin(3)[0] - 2*G, jo.pin(3)[1]), "GNDA")

# op-amp power units (3 chips), decoupling
x = 4; y = 154
note("OP-AMP POWER — +9VA / AGND, 100n at each chip.", g(x, y - 3), 1.8)
for i, u in enumerate(("U1", "U2", "U3")):
    p = opamp_power(u, g(x + 4 + i * 10, y + 4))
    top = p.pin(8); bot = p.pin(4)
    S.wire(top, (top[0], top[1] - G)); rail("+9VA", (top[0], top[1] - G))
    S.wire(bot, (bot[0], bot[1] + G)); gnd((bot[0], bot[1] + G), "GNDA")
    c = C("100n", (top[0] + 3*G, g(0, y + 4)[1]), 0)
    S.wire((top[0], top[1] - G), (c.pin(1)[0], top[1] - G)); S.wire((c.pin(1)[0], top[1] - G), c.pin(1)); S.junction((top[0], top[1] - G)); gnd(c.pin(2), "GNDA")

# ================================================================ 5. DIGITAL I/O (right column)
X = 100
# --- I2C OLED
y = 24
note("OLED 1.3\" SH1106 I²C module, 4-pin (GND/VCC/SCL/SDA) → 0x3C (board.h). 33R series at the Seed, 4k7 pull-ups at the header (brief §3.6). RES onboard self-reset, D13 a no-op.", g(X, y - 3), 1.8)
r_scl = R("33R", g(X + 4, y + 2), 90); r_sda = R("33R", g(X + 4, y + 5), 90)
S.glabel("SCL_U", min(r_scl.pin(1), r_scl.pin(2)), 180); S.glabel("SDA_U", min(r_sda.pin(1), r_sda.pin(2)), 180)
scl = max(r_scl.pin(1), r_scl.pin(2)); sda = max(r_sda.pin(1), r_sda.pin(2))
S.glabel("SCL_OLED", scl, 0); S.glabel("SDA_OLED", sda, 0)   # explicit header-side names → stop the Net-(J6-Pin_N) auto-name cross across syncs
pu1 = R("4k7", (scl[0] + 2*G, scl[1] - 4*G), 0); pu2 = R("4k7", (scl[0] + 4*G, scl[1] - 4*G), 0)
S.wire(scl, (pu1.pin(2)[0], scl[1])); S.wire((pu1.pin(2)[0], scl[1]), pu1.pin(2)); S.junction((pu1.pin(2)[0], scl[1]))
S.wire(sda, (pu2.pin(2)[0], sda[1])); S.wire((pu2.pin(2)[0], sda[1]), pu2.pin(2)); S.junction((pu2.pin(2)[0], sda[1]))
S.wire(pu1.pin(1), (pu1.pin(1)[0], pu1.pin(1)[1] - G)); S.wire(pu2.pin(1), (pu2.pin(1)[0], pu2.pin(1)[1] - G)); S.wire((pu1.pin(1)[0], pu1.pin(1)[1] - G), (pu2.pin(1)[0], pu2.pin(1)[1] - G)); rail("+3V3D", (pu1.pin(1)[0], pu1.pin(1)[1] - G))
j_oled = S.add(Sym("Connector", "Conn_01x04_Pin", "J6", "OLED 1.3\" 4-pin I2C", (scl[0] + 18*G, scl[1] + 4*G), 180, footprint=FP["HDR4"],
                   fields={"Note": "4-pin I2C module: 1 GND · 2 VCC · 3 SCL · 4 SDA (right-angle header, cable to top-face screen)"}))
# rot 180: pins to the left; pin1 top? lib pin1 at y=+7.62 (top) → rot180 → sch y = at.y + 7.62 (bottom). fine, just wire by pin()
S.wire(j_oled.pin(1), (j_oled.pin(1)[0] - G, j_oled.pin(1)[1])); gnd((j_oled.pin(1)[0] - G, j_oled.pin(1)[1]), "GNDD")
S.wire(j_oled.pin(2), (j_oled.pin(2)[0] - G, j_oled.pin(2)[1])); rail("+3V3D", (j_oled.pin(2)[0] - G, j_oled.pin(2)[1]))
# ⚠ pins 3/4 (SCL/SDA) connect by NET LABEL at each pin stub — NOT by wires routed across each other.
#   The old crossing routing left pin4 ambiguous: the KiCad GUI ERC flags "J6 pin4 not connected" while
#   the netlister reads it connected. That inconsistency is also the likely root of the recurring board
#   pad-net scramble on Update-PCB. A label on a short stub is unambiguous and never crosses another wire.
S.wire(j_oled.pin(3), (j_oled.pin(3)[0] - G, j_oled.pin(3)[1])); S.glabel("SCL_OLED", (j_oled.pin(3)[0] - G, j_oled.pin(3)[1]), 180)
S.wire(j_oled.pin(4), (j_oled.pin(4)[0] - G, j_oled.pin(4)[1])); S.glabel("SDA_OLED", (j_oled.pin(4)[0] - G, j_oled.pin(4)[1]), 180)
# 4-pin module has no RES/DC/CS pins — onboard self-reset; OLED_RES stays on U4.D13 only (a no-op).
c_ol = C("100n", (j_oled.pin(2)[0] - 3*G, j_oled.pin(2)[1] + 3*G), 0)
S.wire((j_oled.pin(2)[0] - G, j_oled.pin(2)[1]), (c_ol.pin(1)[0], j_oled.pin(2)[1])); S.wire((c_ol.pin(1)[0], j_oled.pin(2)[1]), c_ol.pin(1)); S.junction((j_oled.pin(2)[0] - G, j_oled.pin(2)[1])); gnd(c_ol.pin(2), "GNDD")

# --- Encoder
y = 46
note("ENCODER — PEC11R, board-mounted. A/B/SW pulled up 10k, 10n debounce. ⚠ bushing must not bond to the casting (brief §2).", g(X, y - 3), 1.8)
enc = S.add(Sym("Device", "RotaryEncoder_Switch", "SW1", "PEC11R-4220F-S0024", g(X + 8, y + 4), 0, footprint=FP["ENC"], fields={"Note": "20 mm D-shaft, detent + switch"}))
for pin, net in (("A", "ENC_A"), ("B", "ENC_B"), ("S1", "ENC_SW")):
    p = enc.pin(pin); left = pin in ("A", "B")
    q = (p[0] - 6*G, p[1]) if left else (p[0] + 6*G, p[1])
    S.wire(p, q); S.glabel(net, q, 180 if left else 0)
    # pull-up + cap on the way
    px = (p[0] - (3*G if pin == "A" else 5*G)) if left else p[0] + 3*G
    r = R("10k", (px, p[1] - 4*G), 0); S.wire((px, p[1]), r.pin(2)); S.junction((px, p[1]))
    S.wire(r.pin(1), (r.pin(1)[0], r.pin(1)[1] - G)); rail("+3V3A", (r.pin(1)[0], r.pin(1)[1] - G))   # ⚠ pull-ups on +3V3A to MATCH the GNDA ground (2026-11-01): keeps the encoder's current loop local in the analog domain, no split crossing, no +3V3D copper over AGND. Encoder is slow/low-current so it won't load +3V3A.
    c = C("10n", (px, p[1] + 4*G), 0); S.wire((px, p[1]), c.pin(1)); gnd(c.pin(2), "GNDA")   # ⚠ encoder gnd on GNDA: slow/low-current + sits in the analog zone, so AGND avoids a GNDD finger (2026-10-31)
for pin in ("C", "S2"):
    p = enc.pin(pin); q = (p[0] - G, p[1]) if pin == "C" else (p[0] + G, p[1])
    S.wire(p, q); gnd(q, "GNDA")   # encoder common -> GNDA (see above)

# --- Footswitches
y = 66
note("FOOTSWITCHES — panel-mounted momentary SPST on JST 2-pin leads. 10k pull-up + 100n. LEFT = bypass (D25), RIGHT = tuner (D21).", g(X, y - 3), 1.8, 40)   # narrower: this column abuts the HP AOUT1-tap column (HP_ACR/C37)
for i, (jr, net, lab) in enumerate((("J7", "FSW_L", "SW-L bypass"), ("J9", "FSW_R", "SW-R tuner"))):
    j = S.add(Sym("Connector", "Conn_01x02_Pin", jr, lab, g(X + 24 + i * 22, y + 4), 180, footprint=FP["JST2"]))
    p = j.pin(1); q = (p[0] - 6*G, p[1]); S.wire(p, q); S.glabel(net, q, 180)
    px = p[0] - 3*G
    r = R("10k", (px, p[1] - 4*G), 0); S.wire((px, p[1]), r.pin(2)); S.junction((px, p[1]))
    S.wire(r.pin(1), (r.pin(1)[0], r.pin(1)[1] - G)); rail("+3V3D", (r.pin(1)[0], r.pin(1)[1] - G))
    c = C("100n", (px, p[1] + 4*G), 0); S.wire((px, p[1]), c.pin(1)); gnd(c.pin(2), "GNDD")
    p2 = j.pin(2); S.wire(p2, (p2[0] - G, p2[1])); gnd((p2[0] - G, p2[1]), "GNDD")

# --- LEDs
y = 84
note("STATUS LEDs — D19 = bypass/engaged, D20 = looper/record. 3 mm through the face; shape/position distinguish them, not colour.", g(X, y - 3), 1.8)
for i, (net, lab) in enumerate((("LED1", "engaged"), ("LED2", "record"))):
    r = R("1k", g(X + 6 + i * 16, y + 3), 90)
    S.glabel(net, min(r.pin(1), r.pin(2)), 180)
    d = S.add(Sym("Device", "LED", ref("D"), f"3mm {lab}", (max(r.pin(1), r.pin(2))[0] + 3*G, max(r.pin(1), r.pin(2))[1]), 180, footprint=FP["LED"]))
    S.wire(max(r.pin(1), r.pin(2)), d.pin(2))
    S.wire(d.pin(1), (d.pin(1)[0] + G, d.pin(1)[1])); gnd((d.pin(1)[0] + G, d.pin(1)[1]), "GNDD")

# --- microSD
y = 100
note("microSD — DM3AT on the SDMMC1 PINS (D1–D6): native 4-bit hardware SD is the default driver (sd_sdmmc.c, 2026-11-27 → 31 GB Mac auto-mount). ⚠ KEEP D1–D6 — moving off SDMMC1 forces slow bit-bang SPI (sd_spi.h fallback CS=D1 MOSI=D5 SCK=D6 MISO=D4). VDD is SWITCHED (Rev B #6, below).", g(X, y - 3), 1.8)
sd = S.add(Sym("Connector", "Micro_SD_Card_Det_Hirose_DM3AT", "J10", "microSD DM3AT", g(X + 16, y + 8), 0, footprint=FP["SD"], fields={"LCSC": "C114218"}))
for pin, net in (("1", "SD_DAT2"), ("2", "SD_DAT3"), ("3", "SD_CMD"), ("5", "SD_CLK"), ("7", "SD_DAT0"), ("8", "SD_DAT1")):
    p = sd.pin(pin); q = (p[0] - 4*G, p[1]); S.wire(p, q); S.glabel(net, q, 180)
# ⚠ Rev B #6 — pad 4 (SD VDD) is SWITCHED, NOT tied to +3V3D. The Q_sd high-side P-FET load switch
#   (added at the END of this file, where FP["SOT23"]/rc() exist) drives net SD_VDD, gated by SD_PWR_EN
#   (D28). This formalises the working+shipped Rev A D28 bodge (private/docs/sd_coldboot_bodge_revA.md):
#   the card is held OFF through the cold-boot inrush so its POR can't latch, then firmware powers it up
#   clean (and can VDD-power-cycle a hung card). c_sd + C_out now decouple SD_VDD behind the switch.
p = sd.pin("4"); q = (p[0] - 2*G, p[1]); S.wire(p, q); S.glabel("SD_VDD", q, 180)
c_sd = C("100n", (p[0] - 6*G, p[1] + 2*G), 0)
S.wire(q, (c_sd.pin(1)[0], p[1])); S.wire((c_sd.pin(1)[0], p[1]), c_sd.pin(1)); S.junction(q); gnd(c_sd.pin(2), "GNDD")
p = sd.pin("6"); S.wire(p, (p[0] - 2*G, p[1])); gnd((p[0] - 2*G, p[1]), "GNDD")
p = sd.pin("9"); S.wire(p, (p[0] - 2*G, p[1])); gnd((p[0] - 2*G, p[1]), "GNDD")
p = sd.pin("10"); q = (p[0] - 4*G, p[1]); S.wire(p, q); S.glabel("SD_CD", q, 180)
r_cd = R("10k", (p[0] - 2*G, p[1] - 4*G), 0); S.wire((p[0] - 2*G, p[1]), r_cd.pin(2)); S.junction((p[0] - 2*G, p[1]))
S.wire(r_cd.pin(1), (r_cd.pin(1)[0], r_cd.pin(1)[1] - G)); rail("+3V3D", (r_cd.pin(1)[0], r_cd.pin(1)[1] - G))
p = sd.pin("SH"); S.wire(p, (p[0] + G, p[1])); gnd((p[0] + G, p[1]), "GNDD")

# --- Test points on rails
y = 124
note("TEST POINTS — every pad has an adjacent GND pad on the layout (feedback_design_for_probeability).", g(X, y - 3), 1.8)
for i, net in enumerate(("VIN", "+9VA", "+3V3D", "+3V3A")):
    t = tp(net, g(X + 4 + i * 8, y + 4)); rail(net, t.pin(1))
for i, net in enumerate(("GNDA", "GNDD")):
    t = tp(net, g(X + 40 + i * 8, y + 4)); gnd(t.pin(1), net)

# ---------------------------------------------------------------- local VREF bypass (2026-10-21)
# One 100 n per input channel, right at its 1 M VREF bias tap. The VREF buffer U3B and reservoir C18
# sit ~80–110 mm away at the output, so this shunts I²C-edge pickup LOCALLY at the high-Z node
# (brief §3.6; the radiated-tick mechanism is project_home_gr_meter_crosstalk). Created LAST so the
# existing cap refs (C17/C18/C20…, already placed on the PCB) do NOT renumber — these become C32/C33.
for ch, tap in zip("AB", VREF_BIAS_TAPS):
    cby = C("100n", (tap[0] + 3 * G, tap[1] + 3 * G), 0,
            Note=f"ch {ch} local VREF bypass — place beside the 1M VREF tap at the input (added 2026-10-21)")
    top = cby.pin(1) if cby.pin(1)[1] < cby.pin(2)[1] else cby.pin(2)
    bot = cby.pin(1) if cby.pin(1)[1] > cby.pin(2)[1] else cby.pin(2)
    S.wire(top, (top[0], top[1] - G)); rail("VREF", (top[0], top[1] - G))
    gnd(bot, "GNDA")

# ---------------------------------------------------------------- HEADPHONE MONITOR (added 2026-10-29)
# TPA6130A2 I2C-volume DirectPath HP amp (0x60, no output caps). Taps the Daisy mono DAC out (AOUT1) to
# BOTH channels (dual-mono) -> 3.5mm panel jack (left wall, flying leads). VDD=+3V3D keeps its charge-pump
# off the analog rail. Created LAST so existing refs/UUIDs do not shift. datasheets/TPA6130A2_datasheet.pdf.
FP["TPA_QFN"] = "Package_DFN_QFN:QFN-20-1EP_4x4mm_P0.5mm_EP2.5x2.5mm"   # WQFN-20; EP = pad 21. ⚠ confirm EP size vs TI RTJ mech
custom_ic("TPA6130A2", "TPA6130A2", [
    ("1", "LEFTINM", "L", "passive"), ("2", "LEFTINP", "L", "passive"),
    ("5", "RIGHTINM", "L", "passive"), ("4", "RIGHTINP", "L", "passive"),
    ("6", "SD", "L", "passive"), ("7", "SDA", "L", "passive"), ("8", "SCL", "L", "passive"),
    ("14", "HPLEFT", "R", "passive"), ("11", "HPRIGHT", "R", "passive"),
    ("12", "VDD", "R", "power_in"), ("20", "VDD", "R", "power_in"),
    ("3", "GND", "R", "power_in"), ("9", "GND", "R", "power_in"), ("10", "GND", "R", "power_in"),
    ("13", "GND", "R", "power_in"), ("19", "GND", "R", "power_in"), ("21", "GND", "R", "power_in"),
    ("15", "CPVSS", "R", "passive"), ("16", "CPVSS", "R", "passive"),
    ("17", "CPN", "R", "passive"), ("18", "CPP", "R", "passive"),
])
note("HEADPHONE MONITOR — TPA6130A2 I2C DirectPath (0x60, no output caps). Taps AOUT1 dual-mono to a 3.5mm panel jack. VDD=+3V3D (charge-pump off +3V3A). Volume/mute over I2C = firmware menu.", g(130, 28), 1.8)
u_hp = S.add(Sym("TT", "TPA6130A2", "U5", "TPA6130A2", g(150, 48), 0, footprint=FP["TPA_QFN"],
             fields={"LCSC": "C130046", "Note": "138mW DirectPath HP amp; I2C 0x60 on the OLED bus; SD->+3V3D=enabled, mute/vol via I2C"}))
def _hp(num, net, d='L', k='g'):
    p = u_hp.pin(num); dd = {'L': (-G, 0), 'R': (G, 0)}[d]
    q = (round(p[0] + dd[0], 3), round(p[1] + dd[1], 3)); S.wire(p, q)
    if k == 'g': S.glabel(net, q, 180 if d == 'L' else 0)
    elif k == 'rail': rail(net, q)
    elif k == 'gnd': gnd(q, net)
for n in ("12", "20"): _hp(n, "+3V3D", 'R', 'rail')
for n in ("3", "9", "10", "13", "19", "21"): _hp(n, "GNDD", 'R', 'gnd')
_hp("6", "+3V3D", 'L', 'rail')          # SD: tie high = enabled; mute/shutdown over I2C
_hp("7", "SDA_U", 'L'); _hp("8", "SCL_U", 'L')
_hp("14", "HP_L", 'R'); _hp("11", "HP_R", 'R')
for num, lbl, yy in (("1", "HP_INL", 44), ("5", "HP_INR", 50)):     # dual-mono inputs from AOUT1 via 0.47u
    _hp(num, lbl, 'L')
    c = C("470n", g(132, yy), 0, Note="HP input AC-coupling 0.47u (~34 Hz into the TPA input)")
    S.wire(c.pin(1), (c.pin(1)[0] - G, c.pin(1)[1])); S.glabel(lbl, (c.pin(1)[0] - G, c.pin(1)[1]), 180)
    S.wire(c.pin(2), (c.pin(2)[0] + G, c.pin(2)[1])); S.glabel("AOUT1", (c.pin(2)[0] + G, c.pin(2)[1]), 0)
for num, lbl, yy in (("2", "HP_ACL", 56), ("4", "HP_ACR", 62)):     # INP AC-grounded, matched cap
    _hp(num, lbl, 'L')
    c = C("470n", g(132, yy), 0, Note="HP INP AC-ground, matches the input cap")
    S.wire(c.pin(1), (c.pin(1)[0] - G, c.pin(1)[1])); S.glabel(lbl, (c.pin(1)[0] - G, c.pin(1)[1]), 180)
    gnd(c.pin(2), "GNDD")
for n, yy in (("12", 44), ("20", 48)):                              # VDD decoupling 1u x2
    c = C("1u", g(170, yy), 0, Note="TPA VDD decoupling")
    S.wire(c.pin(1), (c.pin(1)[0] - G, c.pin(1)[1])); rail("+3V3D", (c.pin(1)[0] - G, c.pin(1)[1])); gnd(c.pin(2), "GNDD")
_hp("15", "CPVSS", 'R'); _hp("16", "CPVSS", 'R')
c = C("1u", g(170, 52), 0, Note="TPA CPVSS charge-pump reservoir 1u")
S.wire(c.pin(1), (c.pin(1)[0] - G, c.pin(1)[1])); S.glabel("CPVSS", (c.pin(1)[0] - G, c.pin(1)[1]), 180); gnd(c.pin(2), "GNDD")
_hp("18", "HP_CPP", 'R'); _hp("17", "HP_CPN", 'R')
c = C("1u", g(170, 56), 0, Note="TPA charge-pump flying cap 1u (CPP-CPN)")
S.wire(c.pin(1), (c.pin(1)[0] - G, c.pin(1)[1])); S.glabel("HP_CPP", (c.pin(1)[0] - G, c.pin(1)[1]), 180)
S.wire(c.pin(2), (c.pin(2)[0] + G, c.pin(2)[1])); S.glabel("HP_CPN", (c.pin(2)[0] + G, c.pin(2)[1]), 0)
j_hp = S.add(Sym("Connector", "Conn_01x03_Pin", "J11", "HP 3.5mm jack lead", g(178, 48), 0, footprint=FP["JST3"],
             fields={"Note": "3.5mm TRS panel jack, LEFT wall, flying leads: pin1 Tip=HP-L, pin2 Ring=HP-R, pin3 Sleeve=GND"}))
S.wire(j_hp.pin(1), (j_hp.pin(1)[0] - G, j_hp.pin(1)[1])); S.glabel("HP_L", (j_hp.pin(1)[0] - G, j_hp.pin(1)[1]), 180)
S.wire(j_hp.pin(2), (j_hp.pin(2)[0] - G, j_hp.pin(2)[1])); S.glabel("HP_R", (j_hp.pin(2)[0] - G, j_hp.pin(2)[1]), 180)
S.wire(j_hp.pin(3), (j_hp.pin(3)[0] - G, j_hp.pin(3)[1])); gnd((j_hp.pin(3)[0] - G, j_hp.pin(3)[1]), "GNDD")

# ================================================================ XLR MIC FRONT-END + 48 V PHANTOM (2026-10-29)
# CH2 combo input: XLR mic (dynamic/condenser) OR 1/4in stomp-box/instrument, one at a time via the combo's
# 1/4in normalling switch. INA163 low-noise mic in-amp (single-supply off VIN, mid-rail bias) → IN2_TIP (the
# CH B chain input, make_jack=False). LM2577 boost makes 48 V phantom, gated by a GPIO P-FET (firmware enable).
# Fixed gain + DSP. Full spec: private/docs/daisy_xlr_mic_frontend_2026-10-29.md. Created LAST (refs/UUIDs after).
FP["INA163"] = "Package_SO:SOIC-14_3.9x8.7mm_P1.27mm"
FP["LM2577"] = "Package_TO_SOT_SMD:TO-263-5_TabPin3"                        # ⚠ TO-263; place in a corner, 48 V node clearance
FP["COMBO"]  = "Connector_Audio:Jack_XLR-6.35mm_Neutrik_NCJ9FI-H_Horizontal"  # NCJ9FI-H switching combo (LCSC C368504); TN=tip-normal switch; RN/SN pads unused
FP["SOT23"]  = "Package_TO_SOT_SMD:SOT-23"
FP["SOD123"] = "Diode_SMD:D_SOD-123"
FP["IND"]    = "Inductor_SMD:L_12x12mm_H8mm"                                # ⚠ size to ~100 uH at the boost's light load
custom_ic("INA163", "INA163UA", [
    ("5", "VIN+", "L", "input"), ("4", "VIN-", "L", "input"), ("3", "GS1", "L", "passive"), ("6", "V-", "L", "power_in"),
    ("9", "VO", "R", "output"), ("8", "Sense", "R", "passive"), ("10", "Ref", "R", "input"), ("12", "GS2", "R", "passive"), ("11", "V+", "R", "power_in"),
])
custom_ic("LM2577", "LM2577S-ADJ", [
    ("5", "VIN", "L", "passive"), ("3", "GND", "L", "power_in"), ("1", "COMP", "L", "passive"),
    ("4", "VSW", "R", "output"), ("2", "FB", "R", "input"),
])
custom_ic("ComboJack", "NCJ9FI-H", [
    ("1", "XLR1", "L", "passive"), ("2", "XLR2", "L", "passive"), ("3", "XLR3", "L", "passive"), ("G", "CHAS", "L", "passive"),
    ("T", "TIP", "R", "passive"), ("TN", "TIPN", "R", "passive"), ("S", "SLV", "R", "passive"), ("R", "RING", "R", "passive"),
])
note("XLR MIC FRONT-END + 48 V PHANTOM — CH2 combo: XLR mic (INA163, G=1+6k/RG, RG=120R≈+34 dB fixed + DSP) OR 1/4\" stomp-box/instrument via the combo's normalling switch. LM2577 boost → 48 V phantom, GPIO P-FET enable (default OFF). Single-supply off VIN (best at 12 V).", g(6, 133), 1.6)
def xg(sym, num, net, d='L', k='g'):
    p = sym.pin(num); dd = {'L': (-G, 0), 'R': (G, 0), 'U': (0, -G), 'D': (0, G)}[d]
    q = (round(p[0] + dd[0], 3), round(p[1] + dd[1], 3)); S.wire(p, q)
    if k == 'g': S.glabel(net, q, 180 if d in ('L', 'U') else 0)
    elif k == 'rail': rail(net, q)
    elif k == 'gnd': gnd(q, net)
def rc(kind, val, gx, gy, a, b, **f):
    """passive at g(gx,gy) rot90 (pin1 left, pin2 right); a/b are (net) or ('gnd',net)/('rail',net)."""
    s = (R if kind == 'R' else C)(val, g(gx, gy), 90, **f)
    for pin, side, spec in (("1", 'L', a), ("2", 'R', b)):
        if isinstance(spec, tuple): xg(s, pin, spec[1], side, spec[0])
        else: xg(s, pin, spec, side)
    return s
# --- combo jack J8 (replaces the old K3599 CH2 jack; drives IN2_TIP) ---
j_combo = S.add(Sym("TT", "ComboJack", "J8", "NCJ9FI-H combo (CH2)", g(158, 98), 0, footprint=FP["COMBO"],
    fields={"LCSC": "C368504", "Note": "Neutrik NCJ9FI-H switching combo, CH2. XLR: 1 shield/GND · 2 hot · 3 cold. 1/4in: T tip · TN tip-normal · S sleeve/GND · R ring · G chassis. A 1/4in plug breaks T<->TN, so the tip (stomp-box piezo) drives IN2_TIP and the mic preamp (on TN) is disconnected; no plug normals TN->T so the mic preamp drives IN2_TIP. RN/SN unused. PCB-mount, horizontal."}))
xg(j_combo, "1", "GNDA", 'L', 'gnd'); xg(j_combo, "2", "XLR_HOT", 'L'); xg(j_combo, "3", "XLR_COLD", 'L'); xg(j_combo, "G", "GNDA", 'L', 'gnd')
xg(j_combo, "T", "IN2_TIP", 'R'); xg(j_combo, "TN", "MIC_OUT", 'R'); xg(j_combo, "S", "GNDA", 'R', 'gnd'); xg(j_combo, "R", "GNDA", 'R', 'gnd')
# --- phantom feed (6k8 x2 matched, +48V → XLR 2/3) + DC-blocks (>=63 V) into the INA163 ---
rc('R', "6k8", 186, 92, "P48V", "XLR_HOT", Note="phantom feed, matched 1% to its pair")
rc('R', "6k8", 186, 98, "P48V", "XLR_COLD", Note="phantom feed, matched 1% to its pair")
rc('C', "2u2", 172, 92, "XLR_HOT", "MIC_INP", fp="C1210", Note=">=63 V DC-block (blocks 48 V phantom off the INA163)")
rc('C', "2u2", 172, 98, "XLR_COLD", "MIC_INN", fp="C1210", Note=">=63 V DC-block")
rc('R', "2k2", 172, 106, "MIC_INP", "MIC_MID", Note="INA163 input bias/return to mid-rail (~2k2 = input Z/leg)")
rc('R', "2k2", 186, 106, "MIC_INN", "MIC_MID", Note="INA163 input bias/return to mid-rail")
# --- INA163 mic in-amp (U6) ---
u_ina = S.add(Sym("TT", "INA163", "U6", "INA163UA", g(202, 100), 0, footprint=FP["INA163"],
    fields={"LCSC": "C962542", "Note": "low-noise mic in-amp, 1 nV/sqrtHz, G=1+6k/RG; single-supply off VIN, Ref at mid-rail; Sense tied to VO; pins 1,2,7,13,14 NC"}))
xg(u_ina, "5", "MIC_INP", 'L'); xg(u_ina, "4", "MIC_INN", 'L'); xg(u_ina, "3", "MIC_RG_A", 'L'); xg(u_ina, "6", "GNDA", 'L', 'gnd')
xg(u_ina, "9", "MIC_VO", 'R'); xg(u_ina, "8", "MIC_VO", 'R'); xg(u_ina, "10", "MIC_MID", 'R'); xg(u_ina, "12", "MIC_RG_B", 'R'); xg(u_ina, "11", "VIN", 'R', 'rail')
rc('R', "120R", 172, 114, "MIC_RG_A", "MIC_RG_B", Note="gain set: G=1+6k/120=51 (+34 dB); tune for mic headroom, DSP does fine gain")
rc('C', "4u7", 172, 122, "MIC_VO", "MIC_OUT", fp="C1210", Note="INA163 output AC-couple to the combo switch → IN2_TIP (piezo-level)")
rc('C', "100n", 186, 122, "VIN", ('gnd', "GNDA"), Note="INA163 V+ bypass, at the pins")
rc('R', "1M", 202, 120, "IN2_TIP", ('gnd', "GNDA"), Note="IN2_TIP DC reference (combo/piezo float); bleeds plug pops")
# mid-rail = VIN/2, bypassed (low-Z at audio for the INA163 Ref/CMRR)
rc('R', "10k", 158, 112, ('rail', "VIN"), "MIC_MID", Note="mid-rail divider top")
rc('R', "10k", 158, 118, "MIC_MID", ('gnd', "GNDA"), Note="mid-rail divider bottom")
rc('C', "10u", 158, 124, "MIC_MID", ('gnd', "GNDA"), fp="C1210", polar=True, Note="mid-rail bypass (low-Z for Ref/CMRR); buffered op-amp is the quality upgrade")
# --- 48 V phantom boost (LM2577, U7) ---
u_bst = S.add(Sym("TT", "LM2577", "U7", "LM2577S-ADJ", g(190, 146), 0, footprint=FP["LM2577"],
    fields={"LCSC": "C5122561", "Note": "boost 9-12 V→48 V phantom; Vout=1.23*(1+Rfb1/Rfb2); input gated by Q_ph (phantom enable). 52 kHz — keep the loop small, filter the 48 V, away from the mic."}))
xg(u_bst, "5", "BST_IN", 'L'); xg(u_bst, "3", "GNDD", 'L', 'gnd'); xg(u_bst, "1", "BST_COMP", 'L')
xg(u_bst, "4", "BST_SW", 'R'); xg(u_bst, "2", "BST_FB", 'R')
L1 = S.add(Sym("Device", "L", ref("L"), "100u", g(188, 136), 90, footprint=FP["IND"], fields={"LCSC": "C169378", "Note": "Sunlord SWRB1207S-101MT 100uH 1.7A shielded; land pattern I2.9/J7.0/H5.4 == L_12x12mm_H8mm (exact); boost inductor, ~10 mA load"}))
xg(L1, "1", "BST_IN", 'L'); xg(L1, "2", "BST_SW", 'R')
Db = S.add(Sym("Device", "D_Schottky", ref("D"), "SS36", g(204, 140), 90, footprint=FP["SMA"], fields={"LCSC": "C16015", "Note": "SS36 SMA 60 V 3 A = 48 V boost catch (~10 mA load). Was SS26/SOD-123, but SS26 only exists in SMA; SMA matches SS34 (D1/D2). pin1 K pin2 A"}))
xg(Db, "2", "BST_SW", 'L'); xg(Db, "1", "P48V", 'R')          # A(2)←SW, K(1)→+48V
rc('C', "4u7", 216, 140, "P48V", ('gnd', "GNDD"), fp="C1210", Note=">=63 V boost output cap (48 V)")
rc('R', "39k", 216, 148, "P48V", "BST_FB", Note="FB divider top (sets 48 V with the 1k)")
rc('R', "1k", 216, 156, "BST_FB", ('gnd', "GNDD"), Note="FB divider bottom; Vout=1.23*(1+39k/1k)=49 V")
rc('R', "2k2", 204, 152, "BST_COMP", "BST_COMPC", Note="LM2577 loop comp (verify per datasheet)")
rc('C', "470n", 204, 158, "BST_COMPC", ('gnd', "GNDD"), Note="LM2577 loop comp cap")
# phantom enable: P-FET high-side switch on the boost input, level-shifted from the PH_EN GPIO
q_ph = S.add(Sym("Transistor_FET", "Q_PMOS_GSD", ref("Q"), "AO3401", g(160, 140), 0, footprint=FP["SOT23"], fields={"LCSC": "C15127", "Note": "AO3401A, JLC Basic; phantom enable P-FET; S=VIN D=boost-in; off (pulled up) by default"}))
xg(q_ph, "2", "VIN", 'D', 'rail'); xg(q_ph, "3", "BST_IN", 'U'); xg(q_ph, "1", "BST_GATE", 'L')
rc('R', "100k", 172, 138, "BST_GATE", ('rail', "VIN"), Note="P-FET gate pull-up = default OFF")
rc('C', "100n", 172, 144, "BST_GATE", ('rail', "VIN"), Note="soft-start (slows 48 V turn-on)")
q_en = S.add(Sym("Transistor_FET", "Q_NMOS_GSD", ref("Q"), "2N7002", g(160, 154), 0, footprint=FP["SOT23"], fields={"LCSC": "C8545", "Note": "2N7002, JLC Basic; level-shift: PH_EN high → pulls the P-FET gate low → boost ON"}))
xg(q_en, "3", "BST_GATE", 'U'); xg(q_en, "2", "GNDD", 'D', 'gnd'); xg(q_en, "1", "PH_EN_G", 'L')
rc('R', "1k", 172, 154, "PH_EN", "PH_EN_G", Note="GPIO gate series")
rc('R', "100k", 172, 160, "PH_EN_G", ('gnd', "GNDD"), Note="gate pulldown = OFF at boot/float")
seed_net(33, "PH_EN")   # D26 / PD11 — phantom enable GPIO (firmware; default drive LOW = phantom off)

# ⚠ ADDED LAST (keep at the END — do NOT move up): boost INPUT decoupling on BST_IN at U7 pin5. The main
#   VIN bulk (C1) sits over by the Daisy and the P-FET is in series, so BST_IN had no local cap. Kept here
#   so adding it does NOT shift existing refs/UUIDs (same reason the TPA block was created last).
#   PLACE both tight to U7 pin5 on the board.
rc('C', "10u",  196, 128, "BST_IN", ('gnd', "GNDD"), fp="C1210", Note="boost input reservoir at U7 pin5 (BST_IN) — place tight to VIN")
rc('C', "100n", 202, 128, "BST_IN", ('gnd', "GNDD"), Note="boost input HF bypass at U7 pin5")

# ---------------------------------------------------------------- microSD VDD LOAD SWITCH (Rev B #6, 2026-11-29)
# Formalises the shipped+bench-verified Rev A D28 bodge (private/docs/sd_coldboot_bodge_revA.md): a
# logic-level P-FET high-side switch in the card's VDD line fixes the cold-boot POR-latch hang. S=+3V3D,
# D=SD_VDD (→ DM3AT pad 4), G pulled to S by R_gs (100k) so the FET is OFF while D28 is hi-Z at reset =
# card UNPOWERED through the cold-boot inrush (the whole fix). Firmware drives D28 LOW to power it up
# clean once the rails settle, and can full-VDD-power-cycle a hung card at runtime. ⚠ This is orthogonal
# to the SDMMC1 data pins (D1–D6) — those stay put; the backlog #6 "re-pin to mirror DM3AT order"
# refinement is WITHDRAWN (it was bit-bang-era; re-pinning would lose native SDMMC + the 31 GB auto-mount).
# Created LAST so refs/UUIDs don't shift (same reason as the TPA/XLR blocks).
q_sd = S.add(Sym("Transistor_FET", "Q_PMOS_GSD", ref("Q"), "AO3401", g(118, 150), 0, footprint=FP["SOT23"],
    fields={"LCSC": "C15127", "Note": "AO3401A logic-level P-FET (|Vgs(th)|<=1.5 V, Rds~0.06R), JLC Basic; microSD VDD high-side load switch. S=+3V3D D=SD_VDD G=gate; OFF (R_gs) while D28 hi-Z at reset => card off through cold-boot inrush. = the Rev A D28 bodge."}))
xg(q_sd, "2", "+3V3D", 'D', 'rail'); xg(q_sd, "3", "SD_VDD", 'U'); xg(q_sd, "1", "SD_PWR_G", 'L')
rc('R', "100k", 128, 148, "SD_PWR_G", ('rail', "+3V3D"), Note="R_gs: gate→source pull-up => P-FET OFF while D28 is hi-Z at reset (holds the card unpowered through the cold-boot inrush — the POR-latch fix)")
rc('R', "1k",   128, 154, "SD_PWR_EN", "SD_PWR_G", Note="R_g: D28 gate series (no level-shift needed — whole rail is 3.3 V)")
rc('C', "10u",  118, 158, "SD_VDD", ('gnd', "GNDD"), fp="C1210", Note="C_out: SD VDD local decouple behind the switch (now effective — card is isolated). PLACE at the DM3AT.")
rc('R', "4k7",  128, 160, "SD_VDD", ('gnd', "GNDD"), Note="VDD bleed: guarantees VDD actually collapses for a runtime power-cycle recovery (~47 ms tau, ~0.7 mA on). Cold-boot fix doesn't need it; power-cycle recovery does.")

# ---------------------------------------------------------------- write
# --- project files: TT symbol library, sym-lib-table, .kicad_pro (created once, never overwritten)
LIB = HERE.parent / "TT.kicad_sym"
LIB.write_text('(kicad_symbol_lib (version 20231120) (generator "tt_gen")\n'
    + "\n".join(b.replace(f'(symbol "TT:{nm}"', f'(symbol "{nm}"', 1) for nm, b in TT_SYMS.items())
    + '\n)\n')
(HERE.parent / "sym-lib-table").write_text('(sym_lib_table (version 7)\n  (lib (name "TT") (type "KiCad") (uri "${KIPRJMOD}/TT.kicad_sym") (options "") (descr "Tone Trixter custom symbols"))\n)\n')
pro = HERE.parent / "tone_trixter.kicad_pro"
if not pro.exists():
    pro.write_text('{\n  "meta": {"filename": "tone_trixter.kicad_pro", "version": 1},\n  "board": {"design_settings": {}},\n  "sheets": [["' + S.uuid + '", "Root"]],\n  "text_variables": {}\n}\n')
# Mark hand-soldered / non-placed parts Do-Not-Place (dnp => in_bom no + dnp yes) so the
# --exclude-dnp exports drop them from BOTH the JLC BOM and CPL. JLC then only ever sees the SMD
# it actually places: no "unmatched" list, no "do not place" dialog. Covers THT jacks (K3599,
# NCJ9FI combo), JST wire-lead connectors, the OLED pin-header, THT electrolytics, panel LEDs, the
# rotary encoder, TestPoints, the NetTie, and the Daisy Seed module. (microSD DM3AT = SMD, stays.)
_DNP_FP = ("Capacitor_THT:", "Connector_Audio:", "Connector_JST:", "Connector_PinHeader",
           "LED_THT:", "Module:", "NetTie:", "Rotary_Encoder:", "K3599", "TestPoint:")
_dnp = [s for s in S.syms if any(p in str(s.fp) for p in _DNP_FP)]
for s in _dnp: s.dnp = True
print(f"DNP (hand-solder/non-placed, out of JLC BOM+CPL): {len(_dnp)} — {sorted(s.ref for s in _dnp)}")
for b in S.check(): print("CHECK:", b)
S.write(OUT)
print("wrote", OUT, "symbols", len(S.syms), "wires", len(S.wires))

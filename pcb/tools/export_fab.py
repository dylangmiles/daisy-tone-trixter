#!/usr/bin/env python3
"""export_fab.py -- versioned JLCPCB fab export for the Tone Trixie board.

Produces a dated / revisioned / sequenced trio in pcb/out/jlc/releases/:

    tone-trixie-gerbers.<REV>.<YYYYMMDD>.<SEQ>.zip   <- upload to JLC (PCB)
    tone-trixie-bom.<REV>.<YYYYMMDD>.<SEQ>.csv       <- upload to JLC (assembly)
    tone-trixie-cpl.<REV>.<YYYYMMDD>.<SEQ>.csv       <- upload to JLC (assembly)

  REV  = board title-block revision (read from the .kicad_pcb, so it stays in sync)
  DATE = today, YYYYMMDD, zero-padded so the files sort chronologically
  SEQ  = next number for that REV+DATE, so re-exporting the same day never clashes

Each run also appends a line to out/jlc/releases/EXPORTS.log tying the export to the
exact git commit of the board (+dirty if the tree had uncommitted changes), so every
upload is traceable to a revision, a date, and a board state.

Gerber zips are gitignored (binary, regenerable from the committed board); the BOM/CPL
csvs and the log are tracked as the per-release record.

  python3 pcb/tools/export_fab.py          # run from the daisy repo or from pcb/
"""
import subprocess, sys, os, re, glob, datetime, pathlib, shutil, tempfile, csv

PROD  = "tone-trixie"
HERE  = pathlib.Path(__file__).resolve().parent
PCB   = HERE.parent
BOARD = PCB / "tone_trixter.kicad_pcb"
SCH   = PCB / "tone_trixter.kicad_sch"
REL   = PCB / "out" / "jlc" / "releases"
CLI   = "/Applications/KiCad/KiCad.app/Contents/MacOS/kicad-cli"

# ---- JLC CPL rotation corrections, keyed by LCSC part ----------------------------------------
# JLC's library orientation for some LCSC parts differs from our KiCad footprint, so a part placed
# at the exported rotation lands rotated in JLC's assembler. These DELTAS (degrees, added to the
# kicad-cli CCW-positive Rot, taken mod 360) pre-rotate the CPL so JLC seats the part directly.
# Measured empirically in JLC's Confirm-Parts-Placement editor on order B.20261204 (right-click =
# clockwise = -90 each, so right*N -> delta (-N*90) mod 360):
#   right*2 -> 180 (direction-safe: +180 == -180), right*1 -> 270 (-90), right*3 -> 90 (-270).
# ⚠ The 180 entries are unambiguous. The 90/270 entries were VERIFIED by re-uploading B.20261204.4:
#   the first sign guess was 180 off on ALL three (every +/-90 part needed another right*2), so they
#   were flipped and re-confirmed seated on B.20261204.5. right-click therefore adds +90 to the delta.
# ⚠ NOT rotation: U7 (LM2577 TO-263, C5122561) and J10 (DM3AT, C114218) also sit POSITION-offset in
#   JLC (footprint origin != where JLC centres the part). That is a footprint-anchor issue, not a CPL
#   rotation, and is left as a manual nudge / future footprint fix — see the order README.
ROT_FIX = {
    "C15127":   180,   # AO3401  SOT-23   (Q1,Q3)
    "C8545":    180,   # 2N7002  SOT-23   (Q2)
    "C130046":  180,   # TPA6130 QFN-20   (U5)
    "C114218":  180,   # DM3AT   microSD  (J10)  — rotation only; position still nudged
    "C67640":    90,   # OPA1642 SOIC-8   (U1,U2,U3)   verified B.20261204.4 re-upload
    "C962542":   90,   # INA163  SOIC-14  (U6)         verified
    "C5122561": 270,   # LM2577  TO-263-5 (U7)         verified; + position below
}

# ---- JLC CPL position corrections, keyed by LCSC (CPL-coord mm: +X board-right, +Y = -board-Y) ---
# ⚠ BEST-GUESS offsets to VERIFY at the next re-upload (part shows seated or not). The footprint
# origin isn't where JLC centres these parts, so the exported Mid X/Y lands the part off its pads.
#   U7 (TO-263): 5 leads on one side, big heatsink tab on the other -> JLC centres on the BODY/tab, so
#     shift toward the tab-pad centre (board +1.5Y, = the "down" nudge made by hand). Magnitude is the
#     tab centre; if still short at re-upload, nudge the rest and update here. Direction is the sure part.
#   J10 (DM3AT): origin ~0.4mm off; shift to the pad bounding-box centre (tiny).
# The proper long-term fix is to re-anchor these two footprints to their pad centre in KiCad; until then
# this keeps the CPL close. (dx, dy) are added to the exported CPL Mid X / Mid Y.
POS_FIX = {
    "C5122561": (0.0, -3.34),     # U7  LM2577  -> toward tab; converged: −1.5→+29 down, −3.79→−7 up => −3.34
    "C114218":  (-0.075, -0.175), # J10 DM3AT   -> pad bbox centre (verified seated B.20261204.4)
}


def board_rev():
    m = re.search(r'\(rev "([^"]*)"', BOARD.read_text())
    rev = (m.group(1).strip() if m else "")
    if not rev:
        print("WARN: board title-block revision is empty -> using 'X'")
        rev = "X"
    return rev


def next_seq(rev, date):
    REL.mkdir(parents=True, exist_ok=True)
    seqs = []
    for p in glob.glob(str(REL / f"{PROD}-gerbers.{rev}.{date}.*.zip")):
        m = re.search(rf"\.{re.escape(date)}\.(\d+)\.zip$", p)
        if m:
            seqs.append(int(m.group(1)))
    return (max(seqs) + 1) if seqs else 1


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    out = "\n".join(l for l in (r.stdout + r.stderr).splitlines() if "traits" not in l)
    if r.returncode != 0:
        print(out)
        sys.exit(f"FAILED: {' '.join(str(c) for c in cmd)}")


def git(*args):
    try:
        return subprocess.run(["git", "-C", str(PCB), *args],
                              capture_output=True, text=True).stdout.strip()
    except Exception:
        return ""


def main():
    rev  = board_rev()
    date = datetime.date.today().strftime("%Y%m%d")
    seq  = next_seq(rev, date)
    tag  = f"{rev}.{date}.{seq}"
    REL.mkdir(parents=True, exist_ok=True)

    gerber_zip = REL / f"{PROD}-gerbers.{tag}.zip"
    bom_csv    = REL / f"{PROD}-bom.{tag}.csv"
    cpl_csv    = REL / f"{PROD}-cpl.{tag}.csv"

    # Gerbers + drill -> temp dir -> single zip (files at zip root, as JLC expects).
    with tempfile.TemporaryDirectory() as td:
        run([CLI, "pcb", "export", "gerbers", "-o", td + "/", str(BOARD)])
        run([CLI, "pcb", "export", "drill", "--format", "excellon",
             "--drill-origin", "absolute", "--excellon-units", "mm", "-o", td + "/", str(BOARD)])
        shutil.make_archive(str(gerber_zip)[:-4], "zip", td)

    run([CLI, "sch", "export", "bom",
         "--fields", "Value,Reference,Footprint,LCSC,${QUANTITY}",
         "--labels", "Comment,Designator,Footprint,LCSC,Quantity",
         "--group-by", "Value,Footprint,LCSC", "--ref-range-delimiter", "",
         "--exclude-dnp", "-o", str(bom_csv), str(SCH)])  # ref-range-delimiter "" => explicit refs (JLC needs them, not C1-C4 ranges)
    # CPL in JLCPCB Pick&Place format (Designator/Mid X/Mid Y/Layer/Rotation),
    # absolute origin so it aligns with the gerbers (which default to absolute).
    fd, raw_pos = tempfile.mkstemp(suffix="-pos.csv"); os.close(fd)
    run([CLI, "pcb", "export", "pos", "--format", "csv", "--units", "mm",
         "--side", "both", "--exclude-dnp", "-o", raw_pos, str(BOARD)])
    # Ref -> LCSC from the BOM we just wrote (explicit, comma-separated refs), to apply ROT_FIX.
    ref2lcsc = {}
    with open(bom_csv) as bf:
        for r in csv.DictReader(bf):
            for ref in r["Designator"].split(","):
                if ref.strip():
                    ref2lcsc[ref.strip()] = r["LCSC"].strip()
    fixed, posfixed = [], []
    with open(raw_pos) as rf, open(cpl_csv, "w", newline="") as of:
        w = csv.writer(of)
        w.writerow(["Designator", "Mid X", "Mid Y", "Layer", "Rotation"])
        for row in csv.DictReader(rf):
            lcsc = ref2lcsc.get(row["Ref"], "")
            if lcsc in ROT_FIX:
                rot = f'{(float(row["Rot"]) + ROT_FIX[lcsc]) % 360:.4f}'
                fixed.append(f'{row["Ref"]}({lcsc} {row["Rot"]}->{rot})')
            else:
                rot = row["Rot"]
            px, py = float(row["PosX"]), float(row["PosY"])
            if lcsc in POS_FIX:
                dx, dy = POS_FIX[lcsc]; px += dx; py += dy
                posfixed.append(f'{row["Ref"]}({lcsc} {dx:+g},{dy:+g})')
            w.writerow([row["Ref"], f'{px:.4f}mm', f'{py:.4f}mm',
                        row["Side"].strip().capitalize(), rot])
    os.remove(raw_pos)
    if fixed:
        print(f"  CPL rotation fixes applied ({len(fixed)}): " + ", ".join(fixed))
    if posfixed:
        print(f"  CPL position fixes applied ({len(posfixed)}): " + ", ".join(posfixed))

    commit = git("rev-parse", "--short", "HEAD") or "nogit"
    dirty  = "+dirty" if git("status", "--porcelain", str(BOARD)) else ""
    stamp  = datetime.datetime.now().strftime("%Y-%m-%d %H:%M")
    with open(REL / "EXPORTS.log", "a") as f:
        f.write(f"{stamp}  rev {rev}  #{seq}  board={commit}{dirty}  {gerber_zip.name}\n")

    print(f"Rev {rev} - {date} - export #{seq}  (board {commit}{dirty})")
    for p in (gerber_zip, bom_csv, cpl_csv):
        print(f"  {p.relative_to(PCB.parent)}  ({p.stat().st_size // 1024} KB)")
    print("Upload the .zip to the JLC PCB quote; the bom/cpl to PCB Assembly.")


if __name__ == "__main__":
    main()

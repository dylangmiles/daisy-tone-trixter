#!/usr/bin/env python3
"""gen_tayda_uv.py -- Tayda UV print file for the 1590XX top face (side A), from the UV DTF face artwork.

Tayda's UV guide (V2, 2026-04-22) wants, per side:
  * a PDF whose page (artboard) is EXACTLY the side size -- side A of a 1590XX = 117 x 141 mm, PORTRAIT
    ("THIS WAY UP" = the long side vertical, same orientation as the drill tool's side A);
  * CMYK colours only, all text outlined (ours is traced paths already -- no fonts, no images);
  * a layer named CMYK; optional spot layers RDG_WHITE (white underbase) and RDG_GLOSS (varnish), painted with
    spot swatches of exactly those names (RDG_WHITE 25/25/25/25, RDG_GLOSS 50/25/25/0 as display values).

This reads paint/tone-trixie-uvdtf-face.svg (the same shapes, knock-outs and placement as the UV DTF transfer,
centred on the face) and writes the PDF by hand, so the colours really are DeviceCMYK and the spot is a real
/Separation -- an SVG->PDF converter would emit RGB. The artwork is rotated 90 deg CLOCKWISE onto the portrait
artboard: the rear wall (jacks, Tayda side E) is on the RIGHT, the player/footswitches on the LEFT -- the same
rotation as gen_tayda_drill.py, so the knock-outs land on Tayda's holes.

  python3 enclosure/tools/gen_tayda_uv.py
    -> paint/tone-trixie-tayda-uv-face.pdf        CMYK layer only            (white box: no underbase needed)
    -> paint/tone-trixie-tayda-uv-face-gloss.pdf  CMYK + RDG_GLOSS over the ink (Tayda gloss add-on)
    -> out/tayda_uv_face_preview.png              render of the gloss file, for checking
"""
import math, os, re, subprocess, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
PAINT = os.path.join(HERE, "..", "paint")
SRC = os.path.join(PAINT, "tone-trixie-uvdtf-face.svg")

ART_W, ART_H = 117.0, 141.0          # Tayda 1590XX side A artboard, mm, portrait
PT = 72.0 / 25.4

# Logo colours (paint/README.md: crimson #93272C ~Pantone 7622 C, brown-black #3F2021 ~Pantone 4975 C),
# converted RGB -> CMYK by the plain K = 1 - max(R,G,B) formula. Tayda prints CMYK as given; judge on the sample.
def rgb_to_cmyk(hexs):
    r, g, b = (int(hexs[i:i + 2], 16) / 255 for i in (1, 3, 5))
    k = 1 - max(r, g, b)
    if k >= 1:
        return (0, 0, 0, 1)
    return tuple(round(v, 3) for v in ((1 - r - k) / (1 - k), (1 - g - k) / (1 - k), (1 - b - k) / (1 - k), k))

GLOSS_ALT = (0.50, 0.25, 0.25, 0.0)  # RDG_GLOSS display colour from Tayda's guide


# ---- SVG path -> PDF path operators (M L H V Z, lower/upper, and elliptical arcs) ---------------------------
def _arc_to_beziers(x1, y1, rx, ry, phi, fa, fs, x2, y2):
    """SVG endpoint arc -> list of cubic Bezier (c1, c2, end) tuples. Standard F.6.5 parametrisation."""
    if rx == 0 or ry == 0:
        return [((x1, y1), (x2, y2), (x2, y2))]
    cp, sp = math.cos(phi), math.sin(phi)
    dx, dy = (x1 - x2) / 2, (y1 - y2) / 2
    x1p, y1p = cp * dx + sp * dy, -sp * dx + cp * dy
    rx, ry = abs(rx), abs(ry)
    lam = (x1p / rx) ** 2 + (y1p / ry) ** 2
    if lam > 1:
        rx, ry = rx * math.sqrt(lam), ry * math.sqrt(lam)
    num = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p
    den = rx * rx * y1p * y1p + ry * ry * x1p * x1p
    co = math.sqrt(max(0.0, num / den)) * (-1 if fa == fs else 1)
    cxp, cyp = co * rx * y1p / ry, -co * ry * x1p / rx
    cx, cy = cp * cxp - sp * cyp + (x1 + x2) / 2, sp * cxp + cp * cyp + (y1 + y2) / 2
    ang = lambda ux, uy, vx, vy: math.atan2(ux * vy - uy * vx, ux * vx + uy * vy)
    t1 = ang(1, 0, (x1p - cxp) / rx, (y1p - cyp) / ry)
    dt = ang((x1p - cxp) / rx, (y1p - cyp) / ry, (-x1p - cxp) / rx, (-y1p - cyp) / ry)
    if not fs and dt > 0:
        dt -= 2 * math.pi
    elif fs and dt < 0:
        dt += 2 * math.pi
    n = max(1, math.ceil(abs(dt) / (math.pi / 2)))
    d = dt / n
    al = 4 / 3 * math.tan(d / 4)
    pt = lambda t: (cx + rx * math.cos(t) * cp - ry * math.sin(t) * sp, cy + rx * math.cos(t) * sp + ry * math.sin(t) * cp)
    dpt = lambda t: (-rx * math.sin(t) * cp - ry * math.cos(t) * sp, -rx * math.sin(t) * sp + ry * math.cos(t) * cp)
    out, t = [], t1
    for _ in range(n):
        p0, p3 = pt(t), pt(t + d)
        d0, d3 = dpt(t), dpt(t + d)
        out.append(((p0[0] + al * d0[0], p0[1] + al * d0[1]), (p3[0] - al * d3[0], p3[1] - al * d3[1]), p3))
        t += d
    return out


def svg_path_to_pdf(d):
    toks = re.findall(r"[A-Za-z]|[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?", d)
    i, cmd, x, y, sx, sy, ops = 0, None, 0.0, 0.0, 0.0, 0.0, []
    f = lambda v: f"{v:.4f}".rstrip("0").rstrip(".")
    num = lambda: float(toks[i])
    while i < len(toks):
        if toks[i].isalpha():
            cmd = toks[i]; i += 1
            if cmd in "Zz":
                ops.append("h"); x, y = sx, sy
                continue
        rel, C = cmd.islower(), cmd.upper()
        if C in "ML":
            nx, ny = float(toks[i]), float(toks[i + 1]); i += 2
            if rel: nx, ny = x + nx, y + ny
            x, y = nx, ny
            if C == "M":
                ops.append(f"{f(x)} {f(y)} m"); sx, sy = x, y
                cmd = "l" if rel else "L"           # implicit lineto after moveto
            else:
                ops.append(f"{f(x)} {f(y)} l")
        elif C == "H":
            v = num(); i += 1; x = x + v if rel else v; ops.append(f"{f(x)} {f(y)} l")
        elif C == "V":
            v = num(); i += 1; y = y + v if rel else v; ops.append(f"{f(x)} {f(y)} l")
        elif C == "A":
            rx, ry, rot, fa, fs, nx, ny = (float(t) for t in toks[i:i + 7]); i += 7
            if rel: nx, ny = x + nx, y + ny
            for c1, c2, e in _arc_to_beziers(x, y, rx, ry, math.radians(rot), int(fa), int(fs), nx, ny):
                ops.append(f"{f(c1[0])} {f(c1[1])} {f(c2[0])} {f(c2[1])} {f(e[0])} {f(e[1])} c")
            x, y = nx, ny
        else:
            raise ValueError(f"unsupported SVG path command {cmd!r}")
    return "\n".join(ops)


def parse_transform(t):
    """translate/scale list -> PDF matrix (a b c d e f), applied right-to-left like SVG."""
    m = (1, 0, 0, 1, 0, 0)
    mul = lambda A, B: (A[0] * B[0] + A[2] * B[1], A[1] * B[0] + A[3] * B[1], A[0] * B[2] + A[2] * B[3],
                        A[1] * B[2] + A[3] * B[3], A[0] * B[4] + A[2] * B[5] + A[4], A[1] * B[4] + A[3] * B[5] + A[5])
    for name, args in re.findall(r"(translate|scale)\(([^)]*)\)", t):
        v = [float(a) for a in re.split(r"[ ,]+", args.strip())]
        if name == "translate":
            m = mul(m, (1, 0, 0, 1, v[0], v[1] if len(v) > 1 else 0))
        else:
            m = mul(m, (v[0], 0, 0, v[1] if len(v) > 1 else v[0], 0, 0))
    return m


def read_art():
    s = open(SRC).read()
    vb = [float(v) for v in re.search(r'viewBox="([^"]+)"', s).group(1).split()]
    clip = re.search(r'<clipPath[^>]*>\s*<path[^>]*\bd="([^"]+)"', s).group(1)
    inner = re.search(r'<g transform="([^"]+)">', s).group(1)
    layers = re.findall(r'<g id="([^"]+)" fill="(#[0-9A-Fa-f]{6})">\s*<path d="([^"]+)"', s)
    assert len(layers) == 2 and 'clip-rule="evenodd"' in s and s.count('fill-rule="evenodd"') == 2, "SVG layout changed"
    return vb[2], vb[3], clip, parse_transform(inner), layers


def build_pdf(path, gloss):
    W, H, clip, inner, layers = read_art()
    assert W <= ART_H and H <= ART_W, "rotated artwork does not fit the artboard"
    # art (u right, v down, mm) -> page (mm, y up), rotated 90 deg CW about the centres:
    #   page_x = ART_W/2 + (H/2 - v)   (art 'up' = rear -> page right = Tayda side E)
    #   page_y = ART_H/2 + (W/2 - u)   (art 'left' -> page up)
    outer = (0, -PT, -PT, 0, (ART_W / 2 + H / 2) * PT, (ART_H / 2 + W / 2) * PT)
    cm = lambda m: " ".join(f"{v:.6f}".rstrip("0").rstrip(".") for v in m) + " cm"
    clip_ops = svg_path_to_pdf(clip) + "\nW* n"

    def art(paint_for):
        out = ["q", cm(outer), clip_ops, cm(inner)]
        for name, hexs, d in layers:
            out += [paint_for(hexs), svg_path_to_pdf(d), "f*"]
        out.append("Q")
        return out

    body = ["/OC /L0 BDC"] + art(lambda h: "%g %g %g %g k" % rgb_to_cmyk(h)) + ["EMC"]
    if gloss:
        body += ["/OC /L1 BDC", "/GS0 gs"] + art(lambda h: "/CS0 cs 1 scn") + ["EMC"]
    content = zlib.compress("\n".join(body).encode())

    pw, ph = ART_W * PT, ART_H * PT
    objs = []                                           # 1-based object list
    add = lambda o: objs.append(o) or len(objs)
    ocg_cmyk = add(b"<< /Type /OCG /Name (CMYK) >>")
    ocg_gloss = add(b"<< /Type /OCG /Name (RDG_GLOSS) >>") if gloss else None
    tint = add(b"<< /FunctionType 2 /Domain [0 1] /C0 [0 0 0 0] /C1 [%s] /N 1 >>"
               % " ".join("%g" % v for v in GLOSS_ALT).encode()) if gloss else None
    stream = add(b"<< /Length %d /Filter /FlateDecode >>\nstream\n" % len(content) + content + b"\nendstream")
    props = b"/L0 %d 0 R" % ocg_cmyk + (b" /L1 %d 0 R" % ocg_gloss if gloss else b"")
    res = b"<< /Properties << " + props + b" >>"
    if gloss:
        res += (b" /ColorSpace << /CS0 [/Separation /RDG_GLOSS /DeviceCMYK %d 0 R] >>" % tint +
                b" /ExtGState << /GS0 << /Type /ExtGState /OP true /op true /OPM 1 >> >>")
    res += b" >>"
    box = b"[0 0 %.3f %.3f]" % (pw, ph)
    page = add(None); pages = add(None); catalog = add(None)
    objs[page - 1] = (b"<< /Type /Page /Parent %d 0 R /MediaBox " % pages + box + b" /TrimBox " + box +
                      b" /Resources " + res + b" /Contents %d 0 R >>" % stream)
    objs[pages - 1] = b"<< /Type /Pages /Kids [%d 0 R] /Count 1 >>" % page
    ocgs = b"%d 0 R" % ocg_cmyk + (b" %d 0 R" % ocg_gloss if gloss else b"")
    objs[catalog - 1] = (b"<< /Type /Catalog /Pages %d 0 R /OCProperties << /OCGs [" % pages + ocgs +
                         b"] /D << /Order [" + ocgs + b"] /ON [" + ocgs + b"] >> >> >>")
    info = add(b"<< /Title (Tone Trixie - Tayda UV - 1590XX side A 117x141) /Creator (gen_tayda_uv.py) >>")

    out = bytearray(b"%PDF-1.6\n%\xe2\xe3\xcf\xd3\n")
    offs = []
    for n, o in enumerate(objs, 1):
        offs.append(len(out)); out += b"%d 0 obj\n" % n + o + b"\nendobj\n"
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1) + b"".join(b"%010d 00000 n \n" % o for o in offs)
    out += b"trailer\n<< /Size %d /Root %d 0 R /Info %d 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, catalog, info, xref)
    open(path, "wb").write(out)
    print(f"wrote {os.path.relpath(path)}  ({ART_W:g} x {ART_H:g} mm, layers: CMYK{' + RDG_GLOSS' if gloss else ''})")


def main():
    plain = os.path.join(PAINT, "tone-trixie-tayda-uv-face.pdf")
    glossy = os.path.join(PAINT, "tone-trixie-tayda-uv-face-gloss.pdf")
    build_pdf(plain, gloss=False)
    build_pdf(glossy, gloss=True)
    for name, hexs, _ in read_art()[4]:
        print(f"  {name:6s} {hexs} -> CMYK {'/'.join(str(round(v * 100)) for v in rgb_to_cmyk(hexs))}")
    prev = os.path.join(HERE, "..", "out", "tayda_uv_face_preview.png")
    subprocess.run(["gs", "-q", "-dSAFER", "-dBATCH", "-dNOPAUSE", "-sDEVICE=png16m", "-r150",
                    "-dOverprint=/simulate", f"-sOutputFile={prev}", plain], check=True)
    print(f"wrote {os.path.relpath(prev)}")


if __name__ == "__main__":
    main()

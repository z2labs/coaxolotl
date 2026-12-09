"""Route the Coaxolotl board with srouter (srouter docs/USAGE.md: DSN -> srouter -> SES, layer roles per pass).

    "C:\\Program Files\\KiCad\\10.0\\bin\\python.exe" hardware/kicad/tools/route.py

Input : hardware/kicad/coaxolotl_placed.kicad_pcb (written by pcb_build.py)
Output: hardware/kicad/coaxolotl.kicad_pcb (routed), hardware/kicad/route/<pass>.{dsn,ses,log,json}

GND is not routed on the RF board (pass 5 wires it on the 2-layer control board): In1 is the solid GND plane, F/In2/B carry GND fills, every GND pad has its own via.
  pass 1 rf     the RF nets alone, F.Cu only (CPWG over the In1 plane), vias almost forbidden
  pass 2 power  coax DC, hold-up, LNA supply, +3V3: In2 + B.Cu open, F.Cu at a cost
  pass 3 rest   control and lamp nets: In2 + B.Cu open, F.Cu at a higher cost
Style: oct + smoothing (USAGE.md known limits). After the passes: via drill repair and zone refill.
"""
import os, sys, re, json, shutil, subprocess, time, fnmatch
import pcbnew

HERE = os.path.dirname(os.path.abspath(__file__))
CTRL = os.environ.get("COAX_VARIANT", "") == "ctrl"       # the 2-layer control board in hardware/kicad_ctrl
PRJ = os.path.normpath(os.path.join(HERE, "..", "..", "kicad_ctrl") if CTRL else os.path.join(HERE, ".."))
OUT = os.path.join(PRJ, "route")
# srouter lines (srouter-twin-jlc guide 2026-11-07): B = feat/jlc-fab (-style oct, the line for boards that go to the
# fab), A = feat/cuda-wavefront (-stall, H/V congestion; tuning and big boards). The control board goes to JLC: B.
LINE = os.environ.get("SROUTER_LINE", "B" if CTRL else "A")
SR = os.environ.get("SROUTER", r"C:\Users\RF\Documents\GitHub\_claude_tmp\srouter-b\srouter.exe" if LINE == "B" else
                    r"C:\Users\RF\Documents\GitHub\_claude_tmp\srouter-coax\target\release\srouter.exe")
VIA_2L = 5000          # B line, 2 layers: via cost is the main lever (guide 1.6: 1500 -> 5000 cuts vias by ~30 %)


def line_args(args, gnd=False):
    """translate a pass's options for the B line: no -stall (early stop is A-only), -style oct always, and on the
    2-layer board vias priced at VIA_2L except in the GND pass (there a via is a stitch to the other pour)"""
    if LINE != "B":
        return args
    out, i = [], 0
    while i < len(args):
        if args[i] == "-stall":
            i += 2; continue
        if args[i] == "-via" and CTRL and not gnd:
            out += ["-via", str(VIA_2L)]; i += 2; continue
        out.append(args[i]); i += 1
    return out + ["-style", "oct"]
BOARD = os.path.join(PRJ, "coaxolotl.kicad_pcb")
PLACED = os.path.join(PRJ, "coaxolotl_placed.kicad_pcb")
os.makedirs(OUT, exist_ok=True)

pro = json.load(open(os.path.join(PRJ, "coaxolotl.kicad_pro"), encoding="utf-8"))
PATS = pro["net_settings"]["netclass_patterns"]
RF = [p["pattern"] for p in PATS if p["netclass"] == "RF"]
POWER = [p["pattern"] for p in PATS if p["netclass"] == "POWER"]
assert (RF or CTRL) and POWER, "net classes missing in coaxolotl.kicad_pro: run pcb_build.py first"
RF_W, RF_CLR = 0.25, 0.2       # routed at the QFN pin width, widened to RF_FAT afterwards
RF_FAT = 0.35                  # 50 ohm CPWG on JLC04161H-7628 (0.21 mm to In1) with the 0.25 mm pour gap
PWR_W = 0.4
VIA_PAD_INSET = -0.10          # keep-out = pad grown by 0.10 mm: router vias end >= 0.12 mm off a pad (JLC DFM fails < 0.10; via_dfm cannot move vias in a TSSOP pin row)


def pad_min():
    b = pcbnew.LoadBoard(PLACED)
    small = {}
    for fp in b.GetFootprints():
        for p in fp.Pads():
            n = p.GetNetname()
            if n and p.GetAttribute() == pcbnew.PAD_ATTRIB_SMD:
                s = p.GetSize(pcbnew.F_Cu)
                small[n] = min(small.get(n, 99), pcbnew.ToMM(min(s.x, s.y)))
    return small


def net_rules():
    small = pad_min()
    out = [{"match": n, "width_mm": RF_W, "clearance_mm": RF_CLR} for n in RF]
    for g in POWER:
        ds = [d for n, d in small.items() if fnmatch.fnmatchcase(n, g)]
        w = max(0.2, min([PWR_W] + [round(d * 0.95, 2) for d in ds]))
        if ds and min(ds) < 0.3:
            w = 0.25
        out.append({"match": g, "width_mm": w, "clearance_mm": 0.2})
    return out


PASSES = [
] + ([] if CTRL else [("pass1_rf", RF, ["In2.Cu", "B.Cu"], ["-via", "50000", "-it", "80"])]) + [
    ("pass2_power", POWER, [], ["-top", "F.Cu:3", "-via", "3000", "-it", "60"]),
    ("pass3_strip", ["Net-(D*-K)", "Net-(RN*", "/Panel/LED_CH*", "/MCU/LED_*", "Net-(J1-*"], [], ["-top", "F.Cu:2", "-via", "1200"] + (["-it", "200", "-stall", "50"] if CTRL else ["-it", "70", "-stall", "15"])),
] + ([("pass5_gnd", ["GND"], [], ["-via", "800", "-it", "30", "-stall", "10"])] if CTRL else []) + [
    ("pass4_rest", ["*"], [], ["-top", "F.Cu:4", "-via", "1500", "-it", "40", "-stall", "10"]),
]
# 2 layers: no GND plane, and the F/B fills break into islands between the tracks; the GND pass wires every GND pad
# into one tree so no island hangs on a pour that is cut off. It runs before the rest, so the rest cannot box a GND
# pad in; pockets the strip pass leaves are opened by gnd_rip()


def keepouts(board):
    """vias off SMD pads (JLC DFM): a via keep-out on the closed In1 GND plane over every SMD pad, inset so a
    0.6 mm via ring ends clear of the pad - srouter blocks vias through every keep-out layer. On the 2-layer
    board In1.Cu does not exist: srouter maps the keep-out to no routing layer, so it blocks vias only"""
    out = []
    for fp in board.GetFootprints():
        for p in fp.Pads():
            if p.GetAttribute() != pcbnew.PAD_ATTRIB_SMD:
                continue
            bb = p.GetBoundingBox()
            x0, y0, x1, y1 = (pcbnew.ToMM(v) for v in (bb.GetX(), bb.GetY(), bb.GetRight(), bb.GetBottom()))
            cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
            hx, hy = max(0.01, (x1 - x0) / 2 - VIA_PAD_INSET), max(0.01, (y1 - y0) / 2 - VIA_PAD_INSET)   # negative inset grows it
            pts = [(cx - hx, cy - hy), (cx + hx, cy - hy), (cx + hx, cy + hy), (cx - hx, cy + hy)]
            out.append('    (keepout "" (polygon In1.Cu 0 ' + " ".join(f"{x * 1000:.0f} {-y * 1000:.0f}" for x, y in pts) + "))")
    # Kelvin: the INA180 sense pins and their stubs into the shunt pads are fenced off on F.Cu, so the router can
    # reach that net only at the shunt pad itself and the load current never runs in a sense lead (twin_analog checks)
    fps = {fp.GetReference(): fp for fp in board.GetFootprints()}
    for ina, shunt in (("U3", "R7"), ("U20", "R35")):
        if ina not in fps or shunt not in fps:
            continue
        sp = [fps[ina].FindPadByNumber(n) for n in ("3", "4")]
        rp = fps[shunt].FindPadByNumber("1")
        sy = pcbnew.ToMM(sp[0].GetPosition().y); ry = pcbnew.ToMM(rp.GetPosition().y)
        xs = [pcbnew.ToMM(p.GetPosition().x) for p in sp]
        half = pcbnew.ToMM(rp.GetBoundingBox().GetHeight()) / 2
        d = 1 if ry > sy else -1
        y_a, y_b = sy - d * 0.45, ry - d * (half + 0.05)          # from between pin 2/3 rows to the shunt pad edge
        x_a, x_b = min(xs) - 1.1, max(xs) + 1.1
        pts = [(x_a, y_a), (x_b, y_a), (x_b, y_b), (x_a, y_b)]
        out.append('    (keepout "" (polygon F.Cu 0 ' + " ".join(f"{x * 1000:.0f} {-y * 1000:.0f}" for x, y in pts) + "))")
    # RF passthrough J3 -> C51 -> J7: no other net in the CPWG gaps on F.Cu, nothing cutting the GND under the line
    # on B.Cu. Bands around the drawn (locked) line segments >= 1.0 mm wide on the two RF nets; the line itself and
    # the GND pour are not affected.
    if "J7" in fps and "J3" in fps:
        rfn = {fps["J3"].FindPadByNumber("1").GetNetname(), fps["J7"].FindPadByNumber("1").GetNetname()}
        for t in board.GetTracks():
            if t.GetClass() == "PCB_VIA" or t.GetNetname() not in rfn or pcbnew.ToMM(t.GetWidth()) < 1.0:
                continue
            ax, ay = pcbnew.ToMM(t.GetStart().x), pcbnew.ToMM(t.GetStart().y)
            bx, by = pcbnew.ToMM(t.GetEnd().x), pcbnew.ToMM(t.GetEnd().y)
            for layer, m in (("F.Cu", 1.0), ("B.Cu", 2.0)):
                pts = [(min(ax, bx) - m, min(ay, by) - m), (max(ax, bx) + m, min(ay, by) - m),
                       (max(ax, bx) + m, max(ay, by) + m), (min(ax, bx) - m, max(ay, by) + m)]
                out.append(f'    (keepout "" (polygon {layer} 0 ' + " ".join(f"{x * 1000:.0f} {-y * 1000:.0f}" for x, y in pts) + "))")
    return "\n".join(out)


def export_dsn(board, path, closed):
    assert pcbnew.ExportSpecctraDSN(board, path), "DSN export failed"
    t = open(path, encoding="utf-8").read()
    t = t.replace("    (boundary", keepouts(board) + "\n    (boundary", 1)
    # KiCad writes no-via rule areas as (via_keepout ... (polygon F.Cu ...)); srouter treats every keep-out kind as
    # a full keep-out on its layers, so those would block tracks too. On a layer srouter does not route they block
    # vias only (the RF board: In1 is closed anyway)
    t = re.sub(r'\(via_keepout ("[^"]*") \(polygon [FB]\.Cu ', r'(keepout \1 (polygon In1.Cu ', t)
    for l in closed:
        t = re.sub(r"\(layer " + re.escape(l) + r"\s*\(type \w+\)", f"(layer {l} (type power)", t)
    open(path, "w", encoding="utf-8").write(t)


def import_ses(board, ses):
    assert pcbnew.ImportSpecctraSES(board, ses), "SES import failed: " + ses
    for t in board.GetTracks():   # the import resets every via drill to the default
        if t.GetClass() == "PCB_VIA":
            w = pcbnew.ToMM(t.GetWidth(pcbnew.F_Cu))
            t.SetDrill(pcbnew.FromMM(0.2 if w < 0.5 else 0.3))


def main(repair_only=False):
    if not repair_only:
        shutil.copy(PLACED, BOARD)
    rules_nets = net_rules()
    summary = []
    b = pcbnew.LoadBoard(BOARD)
    if repair_only:
        b = cleanup(b)
    else:
        for name, only, closed, args in PASSES:
            b = run_pass(b, name, only, closed, args, rules_nets, summary)
    # repair: connections srouter reports done but KiCad sees open (a terminal dropped by smoothing or by the tidy)
    for rnd in range(2):
        open_nets = unconnected_nets()
        print(f"repair {rnd + 1}: open nets {open_nets}", flush=True)
        if not open_nets:
            break
        if bridge_gaps(b, open_nets):
            pcbnew.SaveBoard(BOARD, b)
            b = pcbnew.LoadBoard(BOARD)
            open_nets = unconnected_nets()
            print(f"repair {rnd + 1}: after gap bridging {open_nets}", flush=True)
            if not open_nets:
                break
        rf = [n for n in open_nets if n in RF]
        other = [n for n in open_nets if n not in RF and not (CTRL and n == "GND")]   # ctrl: GND goes to gnd_rip
        if rf:
            b = run_pass(b, f"repair{rnd + 1}_rf", rf, ["In2.Cu", "B.Cu"], ["-via", "50000", "-it", "40"],
                         rules_nets, summary, ign_rf=False)
        if other:
            b = run_pass(b, f"repair{rnd + 1}", other, [], ["-top", "F.Cu:3", "-via", "1500", "-it", "40"],
                         rules_nets, summary)
        b = cleanup(b)
    if CTRL and unconnected_nets():
        b = gnd_rip(b, rules_nets, summary)
    print("RF widened:", fatten_rf(b))
    pcbnew.ZONE_FILLER(b).Fill(b.Zones())
    pcbnew.SaveBoard(BOARD, b)
    print("routed ->", BOARD, summary)


def drc_json():
    cli = r"C:\Program Files\KiCad\10.0\bin\kicad-cli.exe"
    out = os.path.join(OUT, "drc_unconnected.json")
    subprocess.run([cli, "pcb", "drc", "--format", "json", "-o", out, BOARD], capture_output=True)
    return json.load(open(out, encoding="utf-8"))


def _delete_uuids(path, uuids):
    """delete via / segment blocks by uuid in the board text (pcbnew Remove()+Save() is not safe on KiCad 10)"""
    t = open(path, encoding="utf-8").read()
    n = 0
    for u in uuids:
        k = t.find(f'(uuid "{u}")')
        if k < 0:
            continue
        a = max(t.rfind("(via", 0, k), t.rfind("(segment", 0, k), t.rfind("(arc", 0, k))
        depth, e = 0, a
        while True:
            ch = t[e]
            if ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
                if depth == 0:
                    break
            e += 1
        ls = t.rfind("\n", 0, a) + 1
        le = t.find("\n", e)
        t = t[:ls] + t[le + 1:] if t[ls:a].strip() == "" and t[e + 1:le].strip() == "" else t[:a] + t[e + 1:]
        n += 1
    open(path, "w", encoding="utf-8").write(t)
    return n


def cleanup(b):
    """co-located same-net vias collapse to one; dangling vias and track stubs that DRC reports go (the router's
    spare fan-out vias, the tidy's leftovers)"""
    T = lambda v: (pcbnew.ToMM(v.x), pcbnew.ToMM(v.y))
    pcbnew.SaveBoard(BOARD, b)
    vias = [t for t in b.GetTracks() if t.GetClass() == "PCB_VIA"]
    dup, seen = [], {}
    for v in sorted(vias, key=lambda v: not v.IsLocked()):          # the locked (drawn) copy stays
        k = (v.GetNetCode(), round(T(v.GetPosition())[0], 3), round(T(v.GetPosition())[1], 3))
        if k in seen:
            dup.append(v.m_Uuid.AsString())
        else:
            seen[k] = v
    # the SES import brings the protected (drawn) wiring back as new copies: identical segments collapse to one
    segs = [t for t in b.GetTracks() if t.GetClass() != "PCB_VIA"]
    seen = {}
    for t in sorted(segs, key=lambda t: not t.IsLocked()):
        a, c = T(t.GetStart()), T(t.GetEnd())
        e = tuple(sorted(((round(a[0], 3), round(a[1], 3)), (round(c[0], 3), round(c[1], 3)))))
        k = (t.GetNetCode(), t.GetLayer(), round(pcbnew.ToMM(t.GetWidth()), 3), e)
        if k in seen:
            dup.append(t.m_Uuid.AsString())
        else:
            seen[k] = t
    merged = _delete_uuids(BOARD, dup)
    removed, keep = 0, set()

    def open_nets(d):
        return {m for u in d.get("unconnected_items", []) for it in u.get("items", [])
                for m in re.findall(r"\[([^\]]+)\]", it.get("description", ""))}
    for _ in range(6):
        d = drc_json()
        before = open_nets(d)
        spots = [(x["type"], x["items"][0]["pos"]["x"], x["items"][0]["pos"]["y"])
                 for x in d["violations"] if x["type"] in ("via_dangling", "track_dangling")]
        if not spots:
            break
        b = pcbnew.LoadBoard(BOARD)
        kill, knet = [], {}
        for t in b.GetTracks():
            if t.GetNetname() == "GND" or t.GetNetname() in keep or t.IsLocked():
                continue
            for typ, x, y in spots:
                if typ == "via_dangling" and t.GetClass() == "PCB_VIA":
                    q = T(t.GetPosition())
                    if abs(q[0] - x) < 0.01 and abs(q[1] - y) < 0.01:
                        kill.append(t.m_Uuid.AsString()); knet[kill[-1]] = t.GetNetname(); break
                if typ == "track_dangling" and t.GetClass() != "PCB_VIA":
                    a_, c_ = T(t.GetStart()), T(t.GetEnd())
                    if any(abs(p[0] - x) < 0.01 and abs(p[1] - y) < 0.01
                           for p in (a_, c_, ((a_[0] + c_[0]) / 2, (a_[1] + c_[1]) / 2))):
                        kill.append(t.m_Uuid.AsString()); knet[kill[-1]] = t.GetNetname(); break
        if not kill:
            break
        # a "dangling" segment can still be the only copper reaching a pad (an octilinear end that stops short of
        # the pad anchor): delete, and put back the nets that the deletion opened
        backup = open(BOARD, encoding="utf-8").read()
        n = _delete_uuids(BOARD, kill)
        opened = open_nets(drc_json()) - before
        if opened:
            open(BOARD, "w", encoding="utf-8").write(backup)
            keep |= opened
            print(f"cleanup: kept dangling copper on {sorted(opened)} (removing it opened the net)", flush=True)
            continue
        removed += n
    print(f"cleanup: {merged} duplicate vias/segments, {removed} dangling items removed", flush=True)
    return pcbnew.LoadBoard(BOARD)


def bridge_gaps(b, nets, gap=0.6):
    """a track end that touches nothing gets a short segment to the nearest same-net copper on its layer within
    `gap` mm (smoothing and the tidy leave sub-millimetre breaks srouter counts as connected, so repair never sees
    them)"""
    T = lambda v: (pcbnew.ToMM(v.x), pcbnew.ToMM(v.y))
    added = 0
    for net in nets:
        code = b.GetNetcodeFromNetname(net)
        if code <= 0 or net == "GND":       # GND tracks end in the fills
            continue
        segs = [t for t in b.GetTracks() if t.GetNetCode() == code and t.GetClass() != "PCB_VIA"]
        vias = [T(t.GetPosition()) for t in b.GetTracks() if t.GetNetCode() == code and t.GetClass() == "PCB_VIA"]
        pads = [p for p in b.GetPads() if p.GetNetCode() == code]
        for s in segs:
            for e in (T(s.GetStart()), T(s.GetEnd())):
                pe = pcbnew.VECTOR2I(pcbnew.FromMM(e[0]), pcbnew.FromMM(e[1]))
                touch = any(o is not s and o.GetLayer() == s.GetLayer() and
                            _d_pt_seg(e, T(o.GetStart()), T(o.GetEnd())) < 0.005 for o in segs)
                touch = touch or any(abs(v[0] - e[0]) < 0.005 and abs(v[1] - e[1]) < 0.005 for v in vias)
                touch = touch or any(p.IsOnLayer(s.GetLayer()) and p.HitTest(pe) for p in pads)
                if touch:
                    continue
                best = None
                for o in segs:
                    if o is s or o.GetLayer() != s.GetLayer():
                        continue
                    a_, c_ = T(o.GetStart()), T(o.GetEnd())
                    vx, vy = c_[0] - a_[0], c_[1] - a_[1]
                    L = vx * vx + vy * vy
                    k = 0 if L == 0 else max(0, min(1, ((e[0] - a_[0]) * vx + (e[1] - a_[1]) * vy) / L))
                    q = (a_[0] + k * vx, a_[1] + k * vy)
                    d = ((q[0] - e[0]) ** 2 + (q[1] - e[1]) ** 2) ** 0.5
                    if d < gap and (best is None or d < best[0]):
                        best = (d, q)
                if best:
                    n = pcbnew.PCB_TRACK(b)
                    n.SetStart(pe); n.SetEnd(pcbnew.VECTOR2I(pcbnew.FromMM(best[1][0]), pcbnew.FromMM(best[1][1])))
                    n.SetLayer(s.GetLayer()); n.SetWidth(s.GetWidth()); n.SetNetCode(code)
                    b.Add(n); segs.append(n); added += 1
                    print(f"   bridge {net} {s.GetLayer()} ({e[0]:.2f},{e[1]:.2f}) -> ({best[1][0]:.2f},{best[1][1]:.2f}) {best[0]:.2f} mm")
    return added


def gnd_islands(b):
    """GND pads whose fill pieces (with the vias, tracks and THT pads between them) do not reach the largest GND group:
    on 2 layers a pocket between signal tracks can hold a GND pad that no route reaches"""
    pcbnew.ZONE_FILLER(b).Fill(b.Zones())
    polys = []
    for z in b.Zones():
        if z.GetIsRuleArea() or z.GetNetname() != "GND":
            continue
        for l in (pcbnew.F_Cu, pcbnew.B_Cu):
            if z.IsOnLayer(l):
                fp = z.GetFilledPolysList(l)
                for i in range(fp.OutlineCount()):
                    polys.append((l, fp.Outline(i)))
    par = list(range(len(polys)))

    def f(a):
        while par[a] != a:
            par[a] = par[par[a]]; a = par[a]
        return a

    def hit(pt, layer):
        return [k for k, (l, o) in enumerate(polys) if l == layer and o.PointInside(pt)]
    pads = [p for p in b.GetPads() if p.GetNetname() == "GND"]
    pad_hits = []
    for t in b.GetTracks():
        if t.GetNetname() != "GND":
            continue
        h = (hit(t.GetPosition(), pcbnew.F_Cu) + hit(t.GetPosition(), pcbnew.B_Cu) if t.GetClass() == "PCB_VIA"
             else hit(t.GetStart(), t.GetLayer()) + hit(t.GetEnd(), t.GetLayer()))
        for k in h[1:]:
            par[f(k)] = f(h[0])
    for p in pads:
        h = [k for l in (pcbnew.F_Cu, pcbnew.B_Cu) if p.IsOnLayer(l) for k in hit(p.GetPosition(), l)]
        pad_hits.append((p, h))
        for k in h[1:]:
            par[f(k)] = f(h[0])
    size = {}
    for k in range(len(polys)):
        size[f(k)] = size.get(f(k), 0) + 1
    main = max(size, key=size.get) if size else None
    return [p for p, h in pad_hits if not h or all(f(k) != main for k in h)]


def _is_power(n):
    return any(fnmatch.fnmatchcase(n, pat) for pat in POWER)


def gnd_rip(b, rules_nets, summary, radius=3.0, rounds=3):
    """local rip-up and reroute for what the passes leave open on 2 layers: GND pads in a fill pocket and signal nets
    with no path. The signal nets with copper within `radius` mm of such a pad lose all their tracks and vias and are
    routed again together with the open nets, so srouter can negotiate room for all of them. A net that ends up open
    after that is the next round's target. Power nets are never ripped (their repair is the normal repair pass)."""
    T = lambda v: (pcbnew.ToMM(v.x), pcbnew.ToMM(v.y))
    for rnd in range(rounds):
        open_nets = [n for n in unconnected_nets() if n == "GND" or not _is_power(n)]
        if not open_nets:
            break
        targets = gnd_islands(b) if "GND" in open_nets else []
        targets += [p for p in b.GetPads() if p.GetNetname() in open_nets and p.GetNetname() != "GND"]
        rip = {n for n in open_nets if n != "GND"}
        for p in targets:
            q = T(p.GetPosition())
            for t in b.GetTracks():
                n = t.GetNetname()
                if n in ("GND", "") or n in rip or _is_power(n):
                    continue
                if t.GetClass() == "PCB_VIA":
                    c = T(t.GetPosition())
                    d = ((c[0] - q[0]) ** 2 + (c[1] - q[1]) ** 2) ** 0.5
                else:
                    d = _d_pt_seg(q, T(t.GetStart()), T(t.GetEnd()))
                if d < radius:
                    rip.add(n)
        print(f"rip-up {rnd + 1}: open {open_nets}, pads {len(targets)}, ripped {len(rip)} nets {sorted(rip)}",
              flush=True)
        kill = [t.m_Uuid.AsString() for t in b.GetTracks() if t.GetNetname() in rip and not t.IsLocked()]   # pre-routes stay
        pcbnew.SaveBoard(BOARD, b)
        _delete_uuids(BOARD, kill)
        b = pcbnew.LoadBoard(BOARD)
        only = sorted(rip) + (["GND"] if "GND" in open_nets else [])
        b = run_pass(b, f"rip{rnd + 1}", only, [], ["-top", "F.Cu:3", "-via", "800", "-it", "250", "-stall", "80"],
                     rules_nets, summary)
        b = cleanup(b)
        radius += 1.0
    return b


def unconnected_nets():
    cli = r"C:\Program Files\KiCad\10.0\bin\kicad-cli.exe"
    out = os.path.join(OUT, "drc_unconnected.json")
    subprocess.run([cli, "pcb", "drc", "--format", "json", "-o", out, BOARD], capture_output=True)
    d = json.load(open(out, encoding="utf-8"))
    nets = set()
    for u in d.get("unconnected_items", []):
        for it in u["items"]:
            m = re.search(r"\[([^\]]+)\]", it["description"])
            if m and (CTRL or m.group(1) != "GND"):
                n = m.group(1)
                if n.startswith("Net-("):          # DRC prints the unescaped name; the netlist keeps {slash}
                    n = n.replace("/", "{slash}")
                nets.add(n)
    return sorted(nets)


def run_pass(b, name, only, closed, args, rules_nets, summary, ign_rf=None):
    if True:
        dsn, ses, rep, rj = (os.path.join(OUT, name + e) for e in (".dsn", ".ses", "_report.json", "_rules.json"))
        export_dsn(b, dsn, closed)
        ign = ([] if "GND" in only else ["GND"]) + (RF if (name != "pass1_rf" if ign_rf is None else ign_rf) else [])
        json.dump({"ignore_nets": ign, "nets": rules_nets, "only": "|".join(only), "smooth": True,
                   "style": "oct", "pad_entry": True}, open(rj, "w"), indent=1)
        cmd = [SR, "-de", dsn, "-do", ses, "-rules", rj, "-report", rep] + line_args(args, gnd=only == ["GND"])
        print(">>", " ".join(cmd), flush=True)
        t0 = time.time()
        logf = os.path.join(OUT, name + ".log")
        with open(logf, "w", encoding="utf-8") as fh:
            p = subprocess.run(cmd, stdout=fh, stderr=subprocess.STDOUT, text=True)
        log = open(logf, encoding="utf-8", errors="replace").read()
        bad = [l.strip() for l in log.splitlines() if l.strip().startswith("!")]
        print(f"   {name}: exit {p.returncode}, {time.time() - t0:.0f} s, unrouted: {len(bad)}", flush=True)
        for l in bad[:40]:
            print("   ", l)
        if p.returncode != 0 or not os.path.exists(ses):
            print(log[-3000:]); sys.exit(1)
        import_ses(b, ses)
        summary.append((name, len(bad)))
        pcbnew.SaveBoard(BOARD, b)
        return pcbnew.LoadBoard(BOARD)


# ------------------------------------------------------------ RF tracks to 50 ohm width where the clearance allows
def _d_pt_seg(p, a, b):
    vx, vy = b[0] - a[0], b[1] - a[1]
    L = vx * vx + vy * vy
    k = 0 if L == 0 else max(0, min(1, ((p[0] - a[0]) * vx + (p[1] - a[1]) * vy) / L))
    return ((a[0] + k * vx - p[0]) ** 2 + (a[1] + k * vy - p[1]) ** 2) ** 0.5


def _d_seg_seg(a, b, c, d):
    def cross(o, p, q):
        return (p[0] - o[0]) * (q[1] - o[1]) - (p[1] - o[1]) * (q[0] - o[0])
    if (cross(a, b, c) * cross(a, b, d) < 0) and (cross(c, d, a) * cross(c, d, b) < 0):
        return 0.0
    return min(_d_pt_seg(a, c, d), _d_pt_seg(b, c, d), _d_pt_seg(c, a, b), _d_pt_seg(d, a, b))


def _d_seg_rect(a, b, r):
    x0, y0, x1, y1 = r
    if (x0 <= a[0] <= x1 and y0 <= a[1] <= y1) or (x0 <= b[0] <= x1 and y0 <= b[1] <= y1):
        return 0.0
    cs = [(x0, y0), (x1, y0), (x1, y1), (x0, y1)]
    return min(_d_seg_seg(a, b, cs[i], cs[(i + 1) % 4]) for i in range(4))


def fatten_rf(b, clr=RF_CLR + 0.01, end=0.7):
    T = lambda v: (pcbnew.ToMM(v.x), pcbnew.ToMM(v.y))
    rf = set(RF)
    obst = []          # (net, kind, geom, half width)
    for fp in b.GetFootprints():
        for p in fp.Pads():
            if not p.IsOnLayer(pcbnew.F_Cu):
                continue
            bb = p.GetBoundingBox()
            obst.append((p.GetNetname(), "r", (pcbnew.ToMM(bb.GetX()), pcbnew.ToMM(bb.GetY()),
                                               pcbnew.ToMM(bb.GetRight()), pcbnew.ToMM(bb.GetBottom())), 0))
    tr = []
    for t in b.GetTracks():
        if t.GetClass() == "PCB_VIA":
            obst.append((t.GetNetname(), "c", T(t.GetPosition()), pcbnew.ToMM(t.GetWidth(pcbnew.F_Cu)) / 2))
        elif t.GetLayer() == pcbnew.F_Cu:
            obst.append((t.GetNetname(), "s", (T(t.GetStart()), T(t.GetEnd())), pcbnew.ToMM(t.GetWidth()) / 2))
            if t.GetNetname() in rf:
                tr.append(t)

    def ok(net, a, c, hw):
        for (n, k, g, h) in obst:
            if n == net:
                continue
            if k == "r":
                d = _d_seg_rect(a, c, g)
            elif k == "c":
                d = _d_pt_seg(g, a, c) - h
            else:
                d = _d_seg_seg(a, c, g[0], g[1]) - h
            if d < hw + clr:
                return False
        return True

    n_full = n_part = 0
    for t in tr:
        net = t.GetNetname(); a, c = T(t.GetStart()), T(t.GetEnd())
        if pcbnew.ToMM(t.GetWidth()) >= RF_FAT - 1e-3:
            continue
        L = ((c[0] - a[0]) ** 2 + (c[1] - a[1]) ** 2) ** 0.5
        if L < 2 * end + 0.3:
            pieces = [(a, c)]
        else:          # pin escapes stay thin where they must, the middle goes wide
            u = ((c[0] - a[0]) / L, (c[1] - a[1]) / L)
            p1 = (a[0] + u[0] * end, a[1] + u[1] * end); p2 = (c[0] - u[0] * end, c[1] - u[1] * end)
            pieces = [(a, p1), (p1, p2), (p2, c)]
        fat = [ok(net, x, y, RF_FAT / 2) for x, y in pieces]
        if not any(fat):
            continue
        for (x, y), f in zip(pieces, fat):
            if f:
                obst.append((net, "s", (x, y), RF_FAT / 2))     # other RF nets see the new copper
        if all(fat) or len(pieces) == 1:
            t.SetWidth(pcbnew.FromMM(RF_FAT)); n_full += 1
            continue
        lay = t.GetLayer(); w0 = t.GetWidth(); ni = t.GetNet()
        b.Remove(t)
        for (x, y), f in zip(pieces, fat):
            s = pcbnew.PCB_TRACK(b)
            s.SetStart(pcbnew.VECTOR2I(pcbnew.FromMM(x[0]), pcbnew.FromMM(x[1])))
            s.SetEnd(pcbnew.VECTOR2I(pcbnew.FromMM(y[0]), pcbnew.FromMM(y[1])))
            s.SetWidth(pcbnew.FromMM(RF_FAT) if f else w0); s.SetLayer(lay); s.SetNet(ni); b.Add(s)
        n_part += 1
    return f"{n_full} segments full width, {n_part} with thin ends"


if __name__ == "__main__":
    main(repair_only="--repair" in sys.argv)

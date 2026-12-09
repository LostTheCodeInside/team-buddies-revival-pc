"""region_pal.py - the recompiler's and the runtime's addresses carried over from the USA build of the game
(SLUS-00869) to a European one (SCES-02986, SCES-01923).

    python tools/region_pal.py <USA .cue> <USA generated/> <European .cue> <European generated/>

Both generated folders come from the recompiler (functions.txt: the functions it found on each disc; the European
one with --no-patches). The two builds share their source: the same functions in the same order per overlay, most
of them instruction for instruction. The tool pairs them, walks the pairs and maps every address of one build to
the other: code by the paired function and the same offset, data by the lui + immediate pairs the code forms.
Then it writes the European build's tables (BUILDS: the European disc's boot executable names them; recomp/ and
runtime/region_pal.inc for SCES-02986) from recomp/region_usa.inc (every address, label and immediate carried
over) and from the runtime's address literals (see runtime/region.h), and lists what it could not confirm. The
discs are read as data; nothing from them is written out but addresses.
Where the maps fall short (a function whose size changed), each build's overrides in BUILDS hold what was checked
by hand with `recomp --dis` on both discs.
"""
import os
import re
import struct
import sys
from collections import Counter, defaultdict

SECTOR, USER = 2352, 24


class Disc:
    def __init__(self, path):
        self.f = open(path, "rb")
        pvd = self.sector(16)
        root = pvd[156:190]
        lba, size = struct.unpack_from("<I", root, 2)[0], struct.unpack_from("<I", root, 10)[0]
        self.files = {}
        data = self.extent(lba, size)
        pos = 0
        while pos < len(data):
            ln = data[pos]
            if ln == 0:
                pos = (pos // 2048 + 1) * 2048
                continue
            rec = data[pos:pos + ln]
            e, s = struct.unpack_from("<I", rec, 2)[0], struct.unpack_from("<I", rec, 10)[0]
            name = rec[33:33 + rec[32]].decode("ascii", "replace").split(";")[0]
            self.files[name] = (e, s)
            pos += ln

    def sector(self, lba):
        self.f.seek(lba * SECTOR)
        return self.f.read(SECTOR)[USER:USER + 2048]

    def extent(self, lba, size):
        out = bytearray()
        for i in range((size + 2047) // 2048):
            out += self.sector(lba + i)
        return bytes(out[:size])

    def read(self, name):
        lba, size = self.files[name]
        return self.extent(lba, size)


def boot_exe(disc):
    """the boot executable SYSTEM.CNF names ("SCES_029.86")"""
    cnf = disc.read("SYSTEM.CNF").decode("ascii", "replace")
    return cnf.split("cdrom:\\")[1].split(";")[0]


def images(disc):
    """{IMG: (base, bytes)} for the exe and the overlays, as the recompiler lays them out."""
    exe = disc.read(boot_exe(disc))
    base = struct.unpack_from("<I", exe, 0x18)[0]
    imgs = {"EXE": (base, exe[0x800:])}
    ovl = disc.read("OVERLAY.DAT")
    for p in range(0, 0x180, 0x30):
        nm = ovl[p:p + 16].split(b"\0")[0].decode("ascii").strip("\\")
        if not nm:
            break
        nm = nm.split(";")[0]
        load, size = struct.unpack_from("<II", ovl, p + 0x20)
        if nm in disc.files:
            d = disc.read(nm)
            imgs[nm.split(".")[0]] = (load, d[:size])
    return imgs


def funcs(path):
    out = defaultdict(list)
    for line in open(path):
        m = re.match(r"(\w+) ([0-9A-F]+) ([0-9A-F]+) insns=(\d+)", line)
        if m:
            out[m.group(1)].append((int(m.group(2), 16), int(m.group(3), 16), int(m.group(4))))
    for v in out.values():
        v.sort()
    return out


def word(img, a):
    base, data = img
    o = a - base
    if o < 0 or o + 4 > len(data):
        return None
    return struct.unpack_from("<I", data, o)[0]


def sext16(v):
    return v - 0x10000 if v & 0x8000 else v


def pair_lists(u, p):
    """index pairing when the counts match, else a greedy walk keeping the order and the instruction counts"""
    if len(u) == len(p):
        return list(zip(u, p))
    out, j = [], 0
    for a in u:
        for k in range(max(0, j - 3), min(len(p), j + 4)):
            if p[k][2] == a[2]:
                out.append((a, p[k]))
                j = k + 1
                break
    return out



def match(U, P, FU, FP):
    """-> code_map {(img, usa entry): pal entry}, data_map {usa: Counter{pal: n}}, mismatch [(img, usa, pal, diffs, n)]"""
    code_map = {}
    data_map = defaultdict(Counter)
    mismatch = []
    ok_pairs = 0
    for img in FU:
        if img not in FP or img not in U or img not in P:
            continue
        for (ue, uend, un), (pe, pend, pn) in pair_lists(FU[img], FP[img]):
            if un != pn:
                continue
            diffs = 0
            hi_u, hi_p = {}, {}
            for i in range(un):
                wu, wp = word(U[img], ue + 4 * i), word(P[img], pe + 4 * i)
                if wu is None or wp is None:
                    diffs += 1
                    continue
                op = wu >> 26
                if op != wp >> 26:
                    diffs += 1
                    continue
                if op in (2, 3):   # j / jal: the targets must be paired functions, checked after the walk
                    tu = ((ue + 4 * i) & 0xF0000000) | ((wu & 0x3FFFFFF) << 2)
                    tp = ((pe + 4 * i) & 0xF0000000) | ((wp & 0x3FFFFFF) << 2)
                    code_map.setdefault((img, tu), tp)
                    continue
                rs, rt = (wu >> 21) & 31, (wu >> 16) & 31
                prs, prt = (wp >> 21) & 31, (wp >> 16) & 31
                if op == 15 and rt == prt:   # lui
                    hi_u[rt], hi_p[rt] = (wu & 0xFFFF) << 16, (wp & 0xFFFF) << 16
                    if (wu & 0xFFFF0000) != (wp & 0xFFFF0000):
                        diffs += 1
                    continue
                imm_ops = {8, 9, 12, 13, 14, 32, 33, 34, 35, 36, 37, 38, 40, 41, 42, 43, 46, 49, 50, 57, 58}
                if op in imm_ops and (wu & 0xFFFF0000) == (wp & 0xFFFF0000) and rs in hi_u and rs in hi_p:
                    iu, ip = wu & 0xFFFF, wp & 0xFFFF
                    if op in (13, 14):   # ori / xori: zero-extended
                        au, ap = hi_u[rs] | iu, hi_p[rs] | ip
                    else:
                        au, ap = (hi_u[rs] + sext16(iu)) & 0xFFFFFFFF, (hi_p[rs] + sext16(ip)) & 0xFFFFFFFF
                    if 0x80000000 <= au < 0x80200000 and 0x80000000 <= ap < 0x80200000:
                        data_map[au][ap] += 1
                        if op in (8, 9, 13):   # addiu/addi/ori into rt: the register now holds the address
                            if rt == prt:
                                hi_u[rt], hi_p[rt] = au & 0xFFFF0000, ap & 0xFFFF0000
                        continue
                    if iu == ip:
                        continue
                    diffs += 1
                    continue
                if wu != wp:
                    diffs += 1
                # a register written by anything else: forget its hi half
                if op == 0:
                    rd = (wu >> 11) & 31
                    hi_u.pop(rd, None); hi_p.pop(rd, None)
                elif op not in (4, 5, 6, 7, 1, 40, 41, 42, 43, 46):
                    hi_u.pop(rt, None); hi_p.pop(rt, None)
            code_map[(img, ue)] = pe
            if diffs:
                mismatch.append((img, ue, pe, diffs, un))
            else:
                ok_pairs += 1
    return code_map, data_map, mismatch, ok_pairs


# checked by hand (recomp --dis on both discs) where the maps fall short
# The European builds, by the boot executable: the game's code, the tables' name and what was checked by hand.
# SCES-01923 (En,Fr,De) is SCES-02986 (En,Es,It) with 480 bytes less in SYS.BIN's data (80044604 on, a table of
# the text's characters): the same code at the same places in the exe and SYS.BIN, and ENG, the overlays and the
# heap after them 0x1E0 lower; its overrides are SCES-02986's at that place.
BUILDS = {
    "SCES_029.86": {
        "code": "SCES-02986", "name": "region_pal",
        "code_overrides": {
            # the exe's code after the first few functions is the USA's shifted by 0x58
            ("EXE", 0x8001A1DC): 0x8001A234,
            # a view builder: the function is 7 instructions shorter in the European build
            ("ENG", 0x800A3480): 0x800A59B8,
            # the return address after the call at 800A5A88 (k_call_hooks: 800A7F7C)
            ("ENG", 0x800A5A90): 0x800A7F84,
            # addiu s0, v0, players: its function is 17 instructions shorter in the European build
            ("ENG", 0x800A2CBC): 0x800A5250,
            # the units-to-load list's frame (GAME 800E06F4 -> 800E2BB8): the delay slot of its jr ra
            ("GAME", 0x800E09F4): 0x800E2EB8,
        },
        "data_overrides": {
            0x801FFFFC: 0x801FFFFC,            # the top of RAM (the stack)
            # the HUD's digit sprites (online_view.cpp), in a file the battle loads: found in a European battle's RAM
            # (TB_RAM_DUMP) by the USA bytes; the heap after GAME.BIN sits 0x2494 higher, as GAME.BIN ends there
            0x801630D0: 0x80165564, 0x80163238: 0x801656CC,
            0x80046B2E: 0x80049062,            # the screen's height, the u16 after its width (80046B2C -> 80049060)
            0x800198D8: 0x800198D8, 0x800198DC: 0x800198DC, 0x800198E0: 0x800198E0,   # diagnostics only
            0x800198E4: 0x800198E4, 0x800198E8: 0x800198E8,
        },
        # players + 170: the players table (USA 800BA764 -> 800BCC58) + 0xAA
        "move_imm_overrides": {(0, -22514): -13054},
        # entry hooks of this build alone (its LNG overlay, the language screen, has no USA counterpart): written at
        # the end of k_entry_hooks as they are, European addresses
        "entry_hooks": [
            "    // the language screen (LNG's main, called by the boot): with a language set (rt_language) it is not shown; the",
            "    // choice goes where that screen keeps it (the word its last store writes), and is its answer too",
            '    {"LNG", 0x800C4250u, "if (rt_language() >= 0) { c->r[2] = (u32)rt_language(); mem_write32(0x8004CEF8u, c->r[2]); return; }"},',
        ],
    },
    "SCES_019.23": {
        "code": "SCES-01923", "name": "region_sces01923",
        "code_overrides": {
            ("EXE", 0x8001A1DC): 0x8001A234,   # as on SCES-02986: the exe's code is at the same places
            ("ENG", 0x800A3480): 0x800A57D8,   # SCES-02986's 800A59B8 - 0x1E0
            ("ENG", 0x800A5A90): 0x800A7DA4,   # SCES-02986's 800A7F84 - 0x1E0
            ("ENG", 0x800A2CBC): 0x800A5070,   # SCES-02986's 800A5250 - 0x1E0
        },
        "data_overrides": {
            0x801FFFFC: 0x801FFFFC,            # the top of RAM (the stack)
            # the HUD's digit sprites: SCES-02986's - 0x1E0, found in this build's battle RAM (TB_RAM_DUMP) too
            0x801630D0: 0x80165384, 0x80163238: 0x801654EC,
            0x80046B2E: 0x80048E82,            # the screen's height: SCES-02986's 80049062 - 0x1E0 (SYS.BIN's data)
            0x800198D8: 0x800198D8, 0x800198DC: 0x800198DC, 0x800198E0: 0x800198E0,   # diagnostics only
            0x800198E4: 0x800198E4, 0x800198E8: 0x800198E8,
        },
        "move_imm_overrides": {(0, -22514): -13534},   # players + 170: the players table (800BCA78 here) + 0xAA
        # its language screen (En/Fr/De) is not checked yet: it shows, whatever the launcher's language setting
        "entry_hooks": [],
    },
}
CODE_OVERRIDES, DATA_OVERRIDES, MOVE_IMM_OVERRIDES, ENTRY_HOOKS = {}, {}, {}, []   # the build at hand's (main)
IMG_RANGES = {"EXE": (0x80014DEC, 0x80038F28), "SYS": (0x80038F28, 0x8004F420), "ENG": (0x8004F420, 0x800C1D4C),
              "MNU": (0x800C1D4C, 0x800CF3C4), "ROT": (0x800C1D4C, 0x800CDA8C), "MPLR": (0x800C1D4C, 0x800C2C00),
              "GAME": (0x800C1D4C, 0x80118350), "TUTO": (0x80118350, 0x8011BFD4)}
notes = []


def func_of(img, a):
    for e, end, n in FU.get(img, []):
        if e <= a < end:
            return e
    return None


def same_insn(img, ua, pa):
    """the instruction at ua (USA) and pa (PAL): same opcode and registers?"""
    wu, wp = word(U[img], ua), (word(P[img], pa) if img in P else None)
    if wu is None or wp is None:
        return False
    return (wu & 0xFC000000) == (wp & 0xFC000000) and ((wu >> 16) & 0x3FF) == ((wp >> 16) & 0x3FF)


def tr_code(img, a, what):
    if (img, a) in CODE_OVERRIDES:
        return CODE_OVERRIDES[(img, a)], True
    e = func_of(img, a)
    if e is None or (img, e) not in code:
        notes.append(f"{what}: {img} {a:08X} is in no paired function")
        return a, False
    pa = code[(img, e)] + (a - e)
    ok = same_insn(img, a, pa)
    if (img, e) in mism and not ok:
        d, n = mism[(img, e)]
        notes.append(f"{what}: {img} {a:08X} -> {pa:08X}: function differs ({d} of {n} insns) and the instruction differs")
    elif not ok:
        notes.append(f"{what}: {img} {a:08X} -> {pa:08X}: the instruction differs")
    return pa, ok


def tr_data(a, what):
    if a in DATA_OVERRIDES:
        return DATA_OVERRIDES[a], True
    if a in data:
        pa, n, amb = data[a]
        if amb:
            notes.append(f"{what}: data {a:08X} -> {pa:08X} is ambiguous in the map")
        return pa, not amb
    for d in (2, 4, 6, 8, 12, 16):   # a field right after a mapped one
        if a - d in data:
            pa = data[a - d][0] + d
            notes.append(f"{what}: data {a:08X} -> {pa:08X} by the entry {d} bytes before it")
            return pa, False
    notes.append(f"{what}: data {a:08X} not in the map")
    return a, False


def tr_any(img_hint, a, what):
    if img_hint is None and a in data:   # a RAM address the code forms: data (a function's address too, the same place)
        return tr_data(a, what)
    imgs = [img_hint] if img_hint else [i for i, (b, e) in IMG_RANGES.items() if b <= a < e]
    for img in imgs:
        if func_of(img, a) is not None:
            return tr_code(img, a, what)
    if 0x80014DEC <= a < 0x80200000:
        return tr_data(a, what)
    return a, True   # the port's own RAM


def imm16(imgs, img, a):
    w = word(imgs[img], a)
    return None if w is None else w & 0xFFFF


def sext(v):
    return v - 0x10000 if v & 0x8000 else v


def carry_immediates(img, ua, pa, frm, to, what):
    """the immediate a patch's `from` names, read again from the European instruction"""
    iu, ip = imm16(U, img, ua), imm16(P, img, pa)
    if iu is None or ip is None or iu == ip or not re.search(r"(\b\d+u\b|0x[0-9A-F]+u)", frm):
        return frm, to, True   # the same immediate, or a `from` that names none (a data offset the patch leaves alone)
    # the forms the emitter uses: "- 20504u" / "+ 88u" (signed), "0x2Du" (hex), "14912u" (decimal)
    def signed(v):   # as the emitter prints a signed immediate
        return f"- {-v}u" if v < 0 else f"+ {v}u"
    forms = [(signed(sext(iu)), signed(sext(ip))), (f"0x{iu:X}u", f"0x{ip:X}u"), (f"{iu}u", f"{ip}u")]
    for old, new in forms:
        if frm and old in frm:
            frm2 = frm.replace(old, new)
            parts = to.split(old)
            # numbers in `to` off the same base: shifted by the same amount (the six-player variants). Only around
            # the immediate `from` names: shifted again, the European one would be wrong where its sign is not
            # the USA one's (MNU: USA - 3182u, SCES-02986 + 6278u)
            if sext(iu) >= 256 or sext(iu) <= -256:
                delta = sext(ip) - sext(iu)
                def shift(m):   # the immediate itself too, where `to` names it in another form than `from`
                    v = int(m.group(1))
                    if abs(v - abs(sext(iu))) <= 8192:
                        return f"{v + (delta if sext(iu) > 0 else -delta)}u"
                    return m.group(0)
                parts = [re.sub(r"\b(\d+)u\b", shift, x) for x in parts]
            return frm2, new.join(parts), True
    notes.append(f"{what}: {img} {ua:08X} -> {pa:08X}: immediate {iu:04X} -> {ip:04X} but `from` ({frm}) names no form of it")
    return frm, to, False


def tr_strings(img, s, what):
    """labels and address literals inside a patch's code"""
    def lab(m):
        a = int(m.group(1), 16)
        pa, ok = tr_code(img, a, what + " label")
        return f"L_{pa:08X}"
    s = re.sub(r"L_(80[0-9A-F]{6})", lab, s)
    def lit(m):
        a = int(m.group(1), 16)
        pa, ok = tr_any(None, a, what + " literal")
        return f"0x{pa:08X}u"
    return re.sub(r"0x(80[0-9A-F]{6})u", lit, s)




def tables():
    global notes
    notes = []
    src = open(f"{root}/recomp/region_usa.inc").read().split("\n")
    out = [f"// {NAME}.inc - the recompiler's patch tables for the European build of the game ({CODE}): the USA tables",
           "// (region_usa.inc) with every address and immediate carried over to that build by tools/region_pal.py, from the",
           "// matcher's maps of the two builds. Lines marked CHECK were not confirmed instruction by instruction.", ""]
    entry = re.compile(r'^(\s*)\{"(EXE|SYS|ENG|MNU|ROT|MPLR|GAME|TUTO)", 0x(80[0-9A-F]{6})u(.*)$')
    in_moves = in_keep = in_imm = in_entry = False
    moves_img = None
    for line in src[4:]:   # after the USA header
        s = line
        if s.startswith("static Hook k_entry_hooks[]"):
            in_entry = True
        if s.strip().startswith("};"):   # the end of a table
            if in_entry:
                out.extend(ENTRY_HOOKS)
            in_moves = in_keep = in_imm = in_entry = False
            out.append(s)
            continue
        if s.startswith("static Move k_moves[]"):
            in_moves = True
        elif s.startswith("static const u32 k_move_keep[]"):
            in_keep = True
        elif s.startswith("static const MoveImm k_move_imm[]"):
            in_imm = True
        m = entry.match(s)
        if in_imm and s.strip().startswith("{") and not m:
            def imm_entry(mm):
                st, imm, to = int(mm.group(1)), int(mm.group(2)), mm.group(3)
                if (st, imm) in MOVE_IMM_OVERRIDES:
                    return f"{{{st}, {MOVE_IMM_OVERRIDES[(st, imm)]}, {to}}}"
                cands = [a for a in data if (a - imm) % 0x10000 == 0]
                if not cands:
                    notes.append(f"move_imm set {st} imm {imm}: no data address ends like it")
                    return mm.group(0) + " /* CHECK */"
                a = max(cands, key=lambda x: data[x][1])
                pa = data[a][0]
                hi = (pa + 0x8000) & 0xFFFF0000
                return f"{{{st}, {pa - hi}, {to}}}"
            s = re.sub(r"\{(\d+), (-?\d+), (0x[0-9A-F]+u)\}", imm_entry, s)
            if s.strip().startswith("};"):
                in_imm = False
            out.append(s)
            continue
        if in_moves and not s.startswith("static"):
            im = re.match(r'\s*\{"(EXE|SYS|ENG|MNU|ROT|MPLR|GAME|TUTO)", (\d+), \{', s)
            if im:
                moves_img = im.group(1)
            def mv(mm):
                pa, ok = tr_code(moves_img, int(mm.group(1), 16), "k_moves")
                return f"0x{pa:08X}u" + ("" if ok else " /* CHECK */")
            s = re.sub(r"0x(80[0-9A-F]{6})u", mv, s)
            if s.strip().startswith("};"):
                in_moves = False
            out.append(s)
            continue
        if in_keep:
            def kp(mm):
                pa, ok = tr_code("ENG", int(mm.group(1), 16), "k_move_keep")
                return f"0x{pa:08X}u" + ("" if ok else " /* CHECK */")
            out.append(re.sub(r"0x(80[0-9A-F]{6})u", kp, s))
            in_keep = False
            continue
        if m:
            ind, img, a, rest = m.group(1), m.group(2), int(m.group(3), 16), m.group(4)
            what = f"{img} {a:08X}"
            pa, ok = tr_code(img, a, what)
            checks = [] if ok else ["CHECK"]
            # a Patch: , "from" or nullptr, "to"}, ...   a Hook: , "code"}, ...   a RetHook: , "name"},
            pm = re.match(r', (nullptr|"((?:[^"\\]|\\.)*)"), "((?:[^"\\]|\\.)*)"\}(.*)$', rest)
            hm = re.match(r', "((?:[^"\\]|\\.)*)"\}(.*)$', rest)
            if pm:
                frm = None if pm.group(1) == "nullptr" else pm.group(2)
                to = pm.group(3)
                if frm is not None:
                    frm, to, iok = carry_immediates(img, a, pa, frm, to, what)
                    if not iok:
                        checks.append("CHECK immediate")
                to = tr_strings(img, to, what)
                frm_s = "nullptr" if frm is None else f'"{frm}"'
                tail = pm.group(4)
                s = f'{ind}{{"{img}", 0x{pa:08X}u, {frm_s}, "{to}"}}{tail}'
            elif hm:
                codestr = tr_strings(img, hm.group(1), what)
                s = f'{ind}{{"{img}", 0x{pa:08X}u, "{codestr}"}}{hm.group(2)}'
            else:
                notes.append(f"{what}: line not understood: {line.strip()}")
                s = line + " // CHECK"
            if checks:
                s += "   // " + ", ".join(checks)
            out.append(s)
            continue
        out.append(s)
    open(f"{root}/recomp/{NAME}.inc", "w").write("\n".join(out))

    # the runtime's literals
    rows = []
    pat = re.compile(r"0x(80[0-9A-Fa-f]{6})u?")
    for rel in ["six.cpp", "online_menu.cpp", "online_view.cpp", "netplay.cpp", "cdrom.cpp", "cpu.cpp", "build_hud.cpp"]:
        for ln, line in enumerate(open(f"{root}/runtime/{rel}"), 1):
            codepart = line.split("//")[0]
            for mm in pat.finditer(codepart):
                a = int(mm.group(1), 16)
                if a < 0x80014DEC or a >= 0x80200000:
                    continue
                pa, ok = tr_any(None, a, f"runtime {rel}:{ln}")
                rows.append((a, pa, ok, f"{rel}:{ln}"))
    seen = {}
    for a, pa, ok, where in rows:
        if a not in seen:
            seen[a] = (pa, ok, where)
    with open(f"{root}/runtime/{NAME}.inc", "w") as f:
        f.write(f"// {NAME}.inc - the runtime's addresses on the European build ({CODE}), from the USA build's:\n"
                "// {USA, Europe}, made by tools/region_pal.py from the matcher's maps of the two builds. See region.h.\n")
        for a in sorted(seen):
            pa, ok, where = seen[a]
            f.write(f"    {{0x{a:08X}u, 0x{pa:08X}u}},{'' if ok else '   // CHECK: ' + where}\n")
    print(f"{NAME}.inc written; runtime literals: {len(seen)} unique, "
          f"{sum(1 for v in seen.values() if not v[1])} to check")
    print(f"notes: {len(notes)}")
    for n in notes:
        print("  " + n)


def main():
    if len(sys.argv) != 5:
        print(__doc__)
        sys.exit(2)
    usa_cue, usa_gen, pal_cue, pal_gen = sys.argv[1:5]
    global root, U, P, FU, FP, code, data, mism, NAME, CODE
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    pal_disc = Disc(bin_of(pal_cue))
    boot = boot_exe(pal_disc)
    if boot not in BUILDS:
        sys.exit(f"{pal_cue}: boots {boot}, not a European build this tool knows ({', '.join(BUILDS)})")
    b = BUILDS[boot]
    NAME, CODE = b["name"], b["code"]
    CODE_OVERRIDES.update(b["code_overrides"])
    DATA_OVERRIDES.update(b["data_overrides"])
    MOVE_IMM_OVERRIDES.update(b["move_imm_overrides"])
    ENTRY_HOOKS.extend(b["entry_hooks"])
    U, P = images(Disc(bin_of(usa_cue))), images(pal_disc)
    FU, FP = funcs(f"{usa_gen}/functions.txt"), funcs(f"{pal_gen}/functions.txt")
    code, data_counts, mismatch, ok_pairs = match(U, P, FU, FP)
    mism = {(img, a): (d, n) for img, a, b, d, n in mismatch}
    data = {}
    for a, c in data_counts.items():
        b, n = c.most_common(1)[0]
        data[a] = (b, n, len(c) != 1)
    print(f"paired functions: {ok_pairs} identical, {len(mismatch)} with differences; data addresses: {len(data)}")
    tables()


def bin_of(cue):
    for line in open(cue):
        if line.strip().startswith("FILE"):
            name = line.split('"')[1]
            return os.path.join(os.path.dirname(cue), name)
    return cue


if __name__ == "__main__":
    main()

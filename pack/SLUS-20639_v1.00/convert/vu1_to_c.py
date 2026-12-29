"""Translates the game's five VU1 microprograms (from the player's own ELF) to C with 4-lane vectors (src/vu_simd.h).
   python3 vu1_to_c.py ELF OUT.c
Registers (by lane) that nothing reads any more are found first (class Live), so the compiler neither keeps nor saves them.
Blocks are specialised by the pipeline state at their entry (registers in flight, the running division, clip flags
in flight), so stalls and the moment Q and the clip flags change are known at translation time. The interpreter in
src/ps2_vu1.c is the reference (DJV_VUCHK=1 compares both after every program)."""
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vu1dis as D

LANES = [8, 4, 2, 1]
# vf12, vf19 and vf26 keep what the original loops leave in them: later programs may copy it (DJV_VUCHK=1 compares it)
# loops written by hand (src/vu_fast.h): (pairs, hash of the pairs) -> (what replaces the loop); it goes on after the last pair
K, C = "(const v4[]){vf1, vf2, vf3}", "(const v4[]){vf4, vf5, vf6, vf7}"
FAST = {(33, 0x720b91bd): "vf26 = v_load(MQ(vi2 + 3 * vi3 - 3)); vi2 = vu_skin1(vi2, vi3, vi15, %s, %s); "
                           "vf12 = v_load(MQ(vi2 + 2)); vf19 = v_load(MQ(((int16_t *)MQ(vi2))[6] + 6));" % (K, C),
        (51, 0x1c5994a7): "vi2 = vu_skin2(vi2, vi4, vi15, %s, %s); "
                           "vf12 = v_load(MQ(vi2 + 2)); vf19 = v_load(MQ(((int16_t *)MQ(vi2 - 1))[4] + 5));" % (K, C)}
BR = {"b", "bal", "jr", "jalr", "ibeq", "ibne", "ibltz", "ibgtz", "iblez", "ibgez"}


class Img:
    def __init__(self, idx, code):
        self.idx, self.code = idx, code
        e = min(a for a in code if code[a][1] >> 30 & 1)
        self.entries = [0, e + 2]
        self.jt = sorted({f["imm15"] for a in code for n, f in [D.lower(code[a][0])]
                          if not code[a][1] >> 31 and n == "iaddiu" and f["is_"] == 0 and f["it"] == 14})
        self.regs_r, self.out = set(), []


class Live:
    """which register lanes each pair still needs after it, over the branches of one program image.
    vf / acc: 4 bits a register (acc is number 32), vi: one bit each, as (vf tuple, vi mask)"""

    def __init__(self, img):
        self.code, self.jt = img.code, img.jt
        self.use, self.defs, self.succ = {}, {}, {}
        work = [(e, None) for e in img.entries]
        while work:
            k = work.pop()
            if k in self.succ:
                continue
            self.succ[k] = self.next(*k)
            work += [x for x in self.succ[k] if x != "out"]
        for k in self.succ:
            if k[0] not in self.use:
                self.use[k[0]], self.defs[k[0]] = self.effects(k[0])
        self.after = {}

    def next(self, pc, pend):
        lo, up = self.code[pc]
        if pend == "end":
            return ["out"]
        if up >> 30 & 1:
            return [(pc + 1, "end")]
        if pend == "jr":
            return [(x, None) for x in self.jt]
        if pend is not None:
            return [(pend[1], None)] + ([(pc + 1, None)] if pend[0] else [])
        if not up >> 31:
            n, f = D.lower(lo)
            if n in ("jr", "jalr"):
                return [(pc + 1, "jr")]
            if n in BR:
                return [(pc + 1, (n not in ("b", "bal"), pc + 1 + f["imm11"]))]
        return [(pc + 1, None)]

    def effects(self, pc):
        lo, up = self.code[pc]
        uf, df, ui, di = {}, {}, set(), set()

        def r(reg, lanes):
            if reg:
                uf[reg] = uf.get(reg, 0) | lanes

        def w(reg, lanes):
            if reg:
                df[reg] = df.get(reg, 0) | lanes
        n, dst, fd, fs, ft, k, acc = D.upper(up)
        if n == "clip":
            r(fs, 14); r(ft, 1)
        elif n != "nop":
            if n[:3] == "opm":
                dst = 14
            if not (n == "sub" and k == "v" and fs == ft):
                r(fs, dst)
                if k == "v":
                    r(ft, dst)
                elif k and k in "xyzw":
                    r(ft, 8 >> "xyzw".index(k))
            if n in ("madd", "msub", "opmsub"):
                r(32, dst)
            w(32 if acc else fd, dst)
        if not up >> 31:
            n, f = D.lower(lo)
            it, is_, d = f["it"], f["is_"], f["dst"]
            if n in ("lq", "lqi", "lqd"):
                ui.add(is_); w(it, d)
            elif n in ("sq", "sqi", "sqd"):
                ui.add(it); r(is_, d)
            elif n in ("ilw", "ilwr"):
                ui.add(is_); di.add(it)
            elif n in ("isw", "iswr"):
                ui |= {is_, it}
            elif n in ("iaddiu", "isubiu", "iaddi"):
                ui.add(is_); di.add(it)
            elif n in ("iadd", "isub", "iand", "ior"):
                ui |= {is_, it}; di.add(f["id"])
            elif n == "move":
                r(is_, d); w(it, d)
            elif n == "mr32":
                r(is_, ((d << 3) & 8 if d & 1 else 0) | (d >> 1)); w(it, d)
            elif n == "mfir":
                ui.add(is_); w(it, d)
            elif n == "mtir":
                r(is_, 8 >> f["fsf"]); di.add(it)
            elif n in ("div", "rsqrt", "sqrt"):
                if n != "sqrt":
                    r(is_, 8 >> f["fsf"])
                r(it, 8 >> f["ftf"])
            elif n in ("fcand", "fcor", "fceq"):
                di.add(1)
            elif n in ("fcget", "xtop", "xitop", "bal", "jalr"):
                di.add(it)
            elif n == "xgkick":
                ui.add(is_)
            if n in BR and n not in ("b", "bal"):
                ui |= {is_} | ({it} if n in ("ibeq", "ibne") else set())
        return (uf, sum(1 << x for x in ui if x)), (df, sum(1 << x for x in di if x))

    def branch_reads(self, k):
        """a branch may still see the integer register's value from before the pair in front of it"""
        if k == "out" or self.code[k[0]][1] >> 31:
            return 0
        n, f = D.lower(self.code[k[0]][0])
        return 0 if n not in BR or n in ("b", "bal") else (1 << f["is_"]) | (1 << f["it"])

    def solve(self, out):
        """out: what other programs read; returns what the entries read"""
        zero = ((0,) * 33, 0)
        live = {k: zero for k in self.succ}
        order = sorted(self.succ, key=lambda k: -k[0])
        self.after = {}
        change = True
        while change:
            change = False
            for k in order:
                a, b, old = [0] * 33, 0, 0
                for x in self.succ[k]:
                    t = out if x == "out" else live[x]
                    a = [p | q for p, q in zip(a, t[0])]; b |= t[1]
                    old |= self.branch_reads(x)
                if k[0] in self.after:
                    o = self.after[k[0]]
                    self.after[k[0]] = ([p | q for p, q in zip(a, o[0])], b | o[1])
                else:
                    self.after[k[0]] = (list(a), b)
                (uf, ui), (df, di) = self.use[k[0]], self.defs[k[0]]
                for x, m in df.items():
                    a[x] &= ~m
                for x, m in uf.items():
                    a[x] |= m
                v = (tuple(a), (b & ~(di & ~old)) | ui)
                if v != live[k]:
                    live[k] = v; change = True
        return live


def translate(img, entry, out):
    code, LV = img.code, img.live.after
    labels, work, body = {}, [], []

    def label(pc, st):
        k = (pc, st)
        if k not in labels:
            if len(labels) > 3000:
                raise SystemExit("too many block copies")
            labels[k] = len(labels)
            work.append(k)
        return labels[k]

    init = ((), None, (), 0)
    label(entry, init)
    leaders = {entry} | set(img.jt)
    for a in code:
        lo, up = code[a]
        if up >> 31:
            continue
        n, f = D.lower(lo)
        if n in BR:
            leaders |= {a + 2, a + 1 + f["imm11"]}
    done = 0
    while work:
        pc, st = work.pop()
        L = labels[(pc, st)]
        o = ["L%d: /* %03x */;" % (L, pc)]
        ptr = {}                                    # vi register -> (pointer variable, quadwords from it)
        rd = {}                                     # (reg, lane) -> ready time
        now = 0
        for r, l, t in st[0]:
            rd[(r, l)] = t
        q_at = st[1]                                # None: nothing pending
        clips = [list(x) for x in st[2]]            # [time visible, slot]
        prev_vi = st[3]
        nslot = len(clips)

        def stall(r, lanes):
            nonlocal now
            if r:
                for i in range(4):
                    if lanes & (8 >> i):
                        now = max(now, rd.get((r, i), 0))

        def retire():
            nonlocal q_at, clips
            if q_at is not None and now >= q_at:
                o.append("q = qn;")
                q_at = None
            while clips and clips[0][0] <= now:
                o.append("cv = cq%d;" % clips.pop(0)[1])

        def finish_state():
            """moves the clip queue to the canonical slots, returns the state key"""
            nonlocal clips
            retire()
            if any(s != i for i, (t, s) in enumerate(clips)):
                o.append(" ".join("int ct%d_ = cq%d;" % (i, s) for i, (t, s) in enumerate(clips)).join(("{ ", " ")) +
                         " ".join("cq%d = ct%d_;" % (i, i) for i in range(len(clips))) + " }")
            return (tuple(sorted((r, l, t - now) for (r, l), t in rd.items() if t > now)),
                    None if q_at is None else q_at - now, tuple((t - now, i) for i, (t, s) in enumerate(clips)), prev_vi)

        branch = None                               # (condition or None, target list)
        ending = 0
        first = True
        fast = [(n, c) for (n, h), c in FAST.items() if all(pc + k in code for k in range(n)) and
                fnv([w for k in range(n) for w in code[pc + k]]) == h]
        if fast:
            img.w |= {12, 19, 26}
            o += [fast[0][1], "goto L%d;" % label(pc + fast[0][0], init)]
            body.append((L, o))
            continue
        while True:
            if not first and pc in leaders and branch is None and not ending:
                k = finish_state()
                o.append("goto L%d;" % label(pc, k))
                break
            first = False
            lo, up = code[pc]
            retire()
            alu_vi = 0
            # ---- upper
            n, dst, fd, fs, ft, k, acc = D.upper(up)
            res = None
            V = lambda r: "vf0" if r == 0 else "vf%d" % r
            if n == "clip":
                stall(fs, 14); stall(ft, 1)
                used = {s for t, s in clips}
                slot = min(set(range(8)) - used)
                o.append("cc = ((cc << 6) | v_clip(%s, %s)) & 0xFFFFFF; cq%d = cc;" % (V(fs), V(ft), slot))
                clips.append([now + 4, slot])
            elif n != "nop":
                stall(fs, 14 if n[:3] == "opm" else dst)
                a, m = V(fs), n
                if n[:4] in ("itof", "ftoi"):
                    e = "v_%s_%s(%s)" % (n[:4], n[4:], a)
                elif n == "abs":
                    e = "v_abs(%s)" % a
                else:
                    if k in "xyzw" and k:
                        stall(ft, 8 >> "xyzw".index(k))
                        b, suf = "%s, %d" % (V(ft), "xyzw".index(k)), "_l"
                        if ft == 0 and k in "xyz":
                            b, suf = "v_zero()", ""
                    elif k == "v":
                        stall(ft, 14 if n[:3] == "opm" else dst)
                        b, suf = V(ft), ""
                    else:
                        if k == "q" and q_at is not None and now >= q_at:
                            retire()
                        b, suf = ("q" if k == "q" else "ival"), "_s"
                    if n in ("madd", "msub", "opmsub"):
                        e = "v_%s%s(acc, %s, %s)" % (n, suf, a, b)
                    else:
                        e = "v_%s%s(%s, %s)" % (n, suf, a, b)
                    if n == "sub" and k == "v" and fs == ft:
                        e = "v_zero()"
                if n[:3] == "opm":
                    dst = 14
                o.append("{ v4 u_ = %s;" % e)
                res = ("acc" if acc else V(fd), dst, fd if not acc else 0, now, acc)
                if not acc and fd == 0:
                    res = None
                    o.append("(void)u_; ")
            # ---- lower
            if up >> 31:
                o.append("ival = v_bits(0x%08xu);" % lo)
            else:
                ln, f = D.lower(lo)
                it, is_, id_, i11, d = f["it"], f["is_"], f["id"], f["imm11"], f["dst"]
                vi = lambda r: "0" if r == 0 else "vi%d" % r

                def wvi(r, e, alu, frm=None, by=0):
                    nonlocal alu_vi
                    if r == 0:
                        return
                    t = ptr.get(frm)
                    if t:
                        ptr[r] = (t[0], t[1] + by)
                    else:
                        ptr.pop(r, None)
                    if alu:
                        o.append("vo = vi%d;" % r)
                        alu_vi = r
                    o.append("vi%d = %s;" % (r, e))
                bvi = lambda r: "(int16_t)" + ("vo" if r and r == prev_vi else "(%s)" % vi(r))

                def M(r, off):
                    if r == 0 or img.nptr is None:
                        return "MQ(%d)" % off if r == 0 else "MQ(%s%+d)" % (vi(r), off)
                    if r not in ptr:
                        img.nptr += 1
                        o.append("p%d = MQ(vi%d);" % (img.nptr, r))
                        ptr[r] = ("p%d" % img.nptr, 0)
                    return "MP(%s, %d)" % (ptr[r][0], ptr[r][1] + off)

                def wvf(r, e, d):
                    if r == 0:
                        return
                    if res and res[2] == r:
                        d &= ~res[1]
                    if d:
                        if not LV[pc][0][r] & ~d:
                            d = 15
                        o.append("vf%d = %s;" % (r, e if d == 15 else "v_sel(vf%d, %s, %d)" % (r, e, d)))
                    for i in range(4):
                        if f["dst"] & (8 >> i) or ln == "mfp":
                            rd[(r, i)] = now + 4
                    img.w.add(r)
                lane = next((i for i in range(4) if d & (8 >> i)), 0)
                if ln == "nop":
                    pass
                elif ln == "lq":
                    wvf(it, "v_load(%s)" % M(is_, i11), d)
                elif ln == "sq":
                    stall(is_, d)
                    o.append("v_store%s(%s, %s);" % ("" if d == 15 else "_m", M(it, i11), V(is_) + ("" if d == 15 else ", %d" % d)))
                elif ln == "ilw":
                    wvi(it, "((int16_t *)%s)[%d]" % (M(is_, i11), lane * 2), 0)
                elif ln == "ilwr":
                    wvi(it, "((int16_t *)%s)[%d]" % (M(is_, 0), lane * 2), 0)
                elif ln in ("isw", "iswr"):
                    for i in range(4):
                        if d & (8 >> i):
                            o.append("((uint32_t *)%s)[%d] = (uint16_t)%s;" % (M(is_, i11 if ln == "isw" else 0), i, vi(it)))
                elif ln == "iaddiu":
                    wvi(it, "%s + %d" % (vi(is_), f["imm15"]), 1, is_, f["imm15"])
                elif ln == "isubiu":
                    wvi(it, "%s - %d" % (vi(is_), f["imm15"]), 1, is_, -f["imm15"])
                elif ln == "iaddi":
                    wvi(it, "%s + %d" % (vi(is_), f["imm5"]), 1, is_, f["imm5"])
                elif ln in ("iadd", "isub", "iand", "ior"):
                    wvi(id_, "%s %s %s" % (vi(is_), {"iadd": "+", "isub": "-", "iand": "&", "ior": "|"}[ln], vi(it)), 1)
                elif ln == "lqi":
                    wvf(it, "v_load(%s)" % M(is_, 0), d); wvi(is_, "%s + 1" % vi(is_), 1, is_, 1)
                elif ln == "lqd":
                    wvi(is_, "%s - 1" % vi(is_), 1, is_, -1); wvf(it, "v_load(%s)" % M(is_, 0), d)
                elif ln in ("sqi", "sqd"):
                    stall(is_, d)
                    if ln == "sqd":
                        wvi(it, "%s - 1" % vi(it), 1, it, -1)
                    o.append("v_store%s(%s, %s);" % ("" if d == 15 else "_m", M(it, 0), V(is_) + ("" if d == 15 else ", %d" % d)))
                    if ln == "sqi":
                        wvi(it, "%s + 1" % vi(it), 1, it, 1)
                elif ln == "move":
                    stall(is_, d); wvf(it, V(is_), d)
                elif ln == "mr32":
                    stall(is_, 15); wvf(it, "v_mr32(%s)" % V(is_), d)
                elif ln == "mfir":
                    wvf(it, "v_ints((int16_t)(%s))" % vi(is_), d)
                elif ln == "mtir":
                    stall(is_, 8 >> f["fsf"]); wvi(it, "(int16_t)v_lane_u(%s, %d)" % (V(is_), f["fsf"]), 0)
                elif ln in ("div", "sqrt", "rsqrt"):
                    if ln != "sqrt":
                        stall(is_, 8 >> f["fsf"])
                    stall(it, 8 >> f["ftf"])
                    if q_at is not None:
                        now = max(now, q_at); retire()
                    o.append("qn = v_%s(%s, %d, %s, %d);" % (ln, V(is_), f["fsf"], V(it), f["ftf"]))
                    q_at = now + (13 if ln == "rsqrt" else 7)
                elif ln == "waitq":
                    if q_at is not None:
                        now = max(now, q_at); retire()
                elif ln == "fcand":
                    retire(); wvi(1, "(cv & 0x%x) != 0" % f["imm24"], 0)
                elif ln == "fcor":
                    retire(); wvi(1, "(cv | 0x%x) == 0xFFFFFF" % f["imm24"], 0)
                elif ln == "fceq":
                    retire(); wvi(1, "cv == 0x%x" % f["imm24"], 0)
                elif ln == "fcget":
                    retire(); wvi(it, "cv & 0xFFF", 0)
                elif ln == "fcset":
                    slot = min(set(range(8)) - {s for t, s in clips})
                    o.append("cc = cq%d = 0x%x;" % (slot, f["imm24"]))
                    clips.append([now + 4, slot])
                elif ln == "xtop":
                    wvi(it, "vu1.top", 0)
                elif ln == "xitop":
                    wvi(it, "vu1.itop", 0)
                elif ln == "xgkick":
                    o.append("gfx_xgkick((%s) & 0x3FF);" % vi(is_))
                elif ln in BR:
                    t = pc + 1 + i11
                    a, b = bvi(is_), bvi(it)
                    cond = {"b": None, "bal": None, "jr": "jr", "jalr": "jr", "ibeq": "%s == %s" % (b, a), "ibne": "%s != %s" % (b, a),
                            "ibltz": a + " < 0", "ibgtz": a + " > 0", "iblez": a + " <= 0", "ibgez": a + " >= 0"}[ln]
                    nb = (cond, t)
                    if cond == "jr":
                        o.append("jt = %s;" % a)
                    elif cond:
                        o.append("bt = %s;" % cond)
                    if ln in ("bal", "jalr"):
                        wvi(it, str(pc + 2), 0)
                    if branch:
                        raise SystemExit("branch in a delay slot at %03x" % pc)
                    branch = [nb, 1]
                else:
                    raise SystemExit("image %d %03x: %s not handled" % (img.idx, pc, ln))
            if n not in ("nop", "clip"):
                if res:
                    tgt, dst, r, t0, acc_ = res
                    real, dst = dst, 15 if not LV[pc][0][32 if acc_ else r] & ~dst else dst
                    o.append("%s = %s; }" % (tgt, "u_" if dst == 15 else "v_sel(%s, u_, %d)" % (tgt, dst)))
                    if r:
                        img.w.add(r)
                        for i in range(4):
                            if real & (8 >> i):
                                rd[(r, i)] = t0 + 4
                else:
                    o.append("}")
            prev_vi = alu_vi
            now += 1
            if ending:
                o.append("goto out;")
                break
            if up >> 30 & 1:
                ending = 1
            if branch:
                if branch[1] == 0:
                    k = finish_state()
                    cond, t = branch[0]
                    if cond == "jr":
                        o.append("switch (jt) { " + " ".join("case %d: goto L%d;" % (x, label(x, k)) for x in img.jt) +
                                 " default: vu1_bad_jump(jt); goto out; }")
                    elif cond is None:
                        o.append("goto L%d;" % label(t, k))
                    else:
                        o.append("if (bt) goto L%d; else goto L%d;" % (label(t, k), label(pc + 1, k)))
                    break
                branch[1] = 0
            pc += 1
        body.append((L, o))
    body.sort()
    text = "\n".join("    " + s for L, o in body for s in o)
    return text, len(labels)


def fnv(words):
    h = 2166136261
    for w in words:
        h = ((h ^ w) * 16777619) & 0xFFFFFFFF
    return h


def main():
    import re
    out = ["/* made by convert/vu1_to_c.py from the player's own disc - contains the game's code: never published */",
           '#include "hle.h"', '#include "ps2gfx.h"', '#include "vu_fast.h"']
    tab = []
    imgs = [Img(i, code) for i, code in enumerate(D.load(sys.argv[1]))]
    # what a program may find left by the one before it: any program of its own image, or, at an image's first entry
    # (which sets its constants and always runs first after an upload), any program at all
    join = lambda a, b: (tuple(x | y for x, y in zip(a[0][:32], b[0][:32])) + (0,), a[1] | b[1])
    for img in imgs:
        img.live, img.ext = Live(img), ((0,) * 33, 0)
    change = True
    while change:
        change = False
        at = [img.live.solve(img.ext) for img in imgs]
        first = ((0,) * 33, 0)
        for img, a in zip(imgs, at):
            first = join(first, a[(img.entries[0], None)])
        for img, a in zip(imgs, at):
            new = join(img.ext, join(first, join(a[(img.entries[0], None)], a[(img.entries[1], None)])))
            if new != img.ext:
                img.ext = new; change = True
    for i, img in enumerate(imgs):
        code = img.code
        img.nptr, ext = 0, img.ext
        print("image %d keeps vf %s, vi %s" % (i, " ".join("%d.%x" % (k, m) for k, m in enumerate(ext[0]) if m),
                                                " ".join(str(k) for k in range(16) if ext[1] >> k & 1)))
        fns = []
        for e in img.entries:
            img.w = set()
            text, n = translate(img, e, out)
            rg = sorted({int(x) for x in re.findall(r"\bvf(\d+)\b", text)} - {0})
            vis = sorted({int(x) for x in re.findall(r"\bvi(\d+)\b", text)})
            fns.append((e, text, rg, vis, set(img.w), n))
        # registers one program leaves for another: read by an entry before it writes them (conservative: read at all in
        # it and written by the other)
        for e, text, rg, vis, w, n in fns:
            out.append("static void img%d_%03x(void)\n{" % (i, e))
            out.append("    int cv = vu1.clip, cc = cv, vo = 0, bt = 0, jt = 0; int %s;" % ", ".join("cq%d = 0" % k for k in range(8)))
            out.append("    float q = 0, qn = 0, ival = 0; (void)q; (void)qn; (void)ival; (void)vo; (void)bt; (void)jt; (void)cv; (void)cc;")
            out.append("    " + " ".join("(void)cq%d;" % k for k in range(8)))
            out.append("    const v4 vf0 = v_unit(); v4 acc = v_zero(); (void)vf0; (void)acc;")
            for k in vis:
                out.append("    int vi%d = %s;" % (k, "vu1.vi[%d]" % k if ext[1] >> k & 1 else "0"))
            for k in rg:
                out.append("    v4 vf%d = %s;" % (k, "v_load(&vu1.vf[%d])" % k if ext[0][k] else "v_zero()"))
            ps = sorted({int(x) for x in re.findall(r"\bp(\d+) = MQ", text)})
            if ps:
                out.append("    uint8_t %s;" % ", ".join("*p%d" % x for x in ps))
            out.append("    goto L0;\n" + text)
            out.append("out:;")
            for k in sorted(x for x in w if ext[0][x]):
                out.append("    v_store(&vu1.vf[%d], vf%d);" % (k, k))
            for k in sorted(x for x in {int(x) for x in re.findall(r"\bvi(\d+) = ", text)} if ext[1] >> x & 1):
                out.append("    vu1.vi[%d] = (int16_t)vi%d;" % (k, k))
            out.append("    vu1.clip = cc;\n}")
            tab.append((i, e))
            print("image %d entry %03x: %d blocks, vf read/written %d/%d" % (i, e, n, len(rg), len(w)))
        first = [w for a in range(256) for w in code[a]]
        img.sig = fnv(first)
        tab[-2:] = [(img.sig, img.entries[0], "img%d_%03x" % (i, img.entries[0])), (img.sig, img.entries[1], "img%d_%03x" % (i, img.entries[1]))]
    out.append("const Vu1Prog vu1_progs[] = {")
    out += ["    {0x%08xu, 0x%x, %s}," % t for t in tab]
    out.append("    {0, 0, 0}\n};")
    open(sys.argv[2], "w").write("\n".join(out) + "\n")


main()

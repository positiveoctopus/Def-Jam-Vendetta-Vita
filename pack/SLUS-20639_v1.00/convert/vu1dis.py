"""VU1 microcode images of the game (read from the player's own ELF) and a decoder of one instruction pair."""
import struct

IMAGES = [0x21F734, 0x222AB4, 0x223954, 0x2269B4, 0x229D24]      # each a list of VIF MPG codes


def load(elf_path):
    d = open(elf_path, "rb").read()
    ph, n = struct.unpack_from("<I", d, 28)[0], struct.unpack_from("<H", d, 44)[0]
    segs = [struct.unpack_from("<8I", d, ph + 32 * i) for i in range(n)]

    def at(va):
        for s in segs:
            if s[0] == 1 and s[2] <= va < s[2] + s[4]:
                return va - s[2] + s[1]
        raise ValueError(hex(va))
    out = []
    for va in IMAGES:
        o, code = at(va), {}
        while True:
            w = struct.unpack_from("<I", d, o)[0]
            o += 4
            if w >> 24 == 0:
                continue
            if w >> 24 != 0x4A:
                break
            n, a = (w >> 16) & 255 or 256, w & 0xFFFF
            if a == 0 and code:
                break
            for k in range(n):
                code[a + k] = struct.unpack_from("<II", d, o + 8 * k)
            o += 8 * n
        out.append(code)
    return out


UP = {}
for i, n in enumerate(("add", "sub", "madd", "msub", "max", "mini", "mul")):
    for k in range(4):
        UP[i * 4 + k] = (n, "xyzw"[k])
UP.update({28: ("mul", "q"), 29: ("max", "i"), 30: ("mul", "i"), 31: ("mini", "i"), 32: ("add", "q"), 33: ("madd", "q"),
           34: ("add", "i"), 35: ("madd", "i"), 36: ("sub", "q"), 37: ("msub", "q"), 38: ("sub", "i"), 39: ("msub", "i"),
           40: ("add", "v"), 41: ("madd", "v"), 42: ("mul", "v"), 43: ("max", "v"), 44: ("sub", "v"), 45: ("msub", "v"),
           46: ("opmsub", "v"), 47: ("mini", "v")})
UPA = {}
for i, n in enumerate(("add", "sub", "madd", "msub")):
    for k in range(4):
        UPA[i * 4 + k] = (n, "xyzw"[k])
for k in range(4):
    UPA[24 + k] = ("mul", "xyzw"[k])
UPA.update({28: ("mul", "q"), 30: ("mul", "i"), 32: ("add", "q"), 33: ("madd", "q"), 34: ("add", "i"), 35: ("madd", "i"),
            36: ("sub", "q"), 37: ("msub", "q"), 38: ("sub", "i"), 39: ("msub", "i"), 40: ("add", "v"), 41: ("madd", "v"),
            42: ("mul", "v"), 44: ("sub", "v"), 45: ("msub", "v"), 46: ("opmula", "v")})
LO = {0: "lq", 1: "sq", 4: "ilw", 5: "isw", 8: "iaddiu", 9: "isubiu", 0x10: "fceq", 0x11: "fcset", 0x12: "fcand", 0x13: "fcor",
      0x14: "fseq", 0x15: "fsset", 0x16: "fsand", 0x17: "fsor", 0x18: "fmeq", 0x1A: "fmand", 0x1B: "fmor", 0x1C: "fcget",
      0x20: "b", 0x21: "bal", 0x24: "jr", 0x25: "jalr", 0x28: "ibeq", 0x29: "ibne", 0x2C: "ibltz", 0x2D: "ibgtz", 0x2E: "iblez",
      0x2F: "ibgez"}
LOX = {48: "move", 49: "mr32", 52: "lqi", 53: "sqi", 54: "lqd", 55: "sqd", 56: "div", 57: "sqrt", 58: "rsqrt", 59: "waitq",
       60: "mtir", 61: "mfir", 62: "ilwr", 63: "iswr", 64: "rnext", 65: "rget", 66: "rinit", 67: "rxor", 100: "mfp", 104: "xtop",
       105: "xitop", 108: "xgkick", 123: "waitp", 112: "esadd", 113: "ersadd", 114: "eleng", 115: "erleng", 116: "eatanxy",
       117: "eatanxz", 118: "esum", 120: "esqrt", 121: "ersqrt", 122: "ercpr", 124: "esin", 125: "eatan", 126: "eexp"}


def upper(w):
    """(name, dest mask, fd, fs, ft, second operand kind, writes acc)"""
    op, dst = w & 63, (w >> 21) & 15
    fd, fs, ft = (w >> 6) & 31, (w >> 11) & 31, (w >> 16) & 31
    if op < 60:
        n, k = UP[op]
        return n, dst, fd, fs, ft, k, 0
    x = ((w >> 6) & 31) << 2 | (op & 3)
    if x == 47 or x == 0x2FF:
        return "nop", 0, 0, 0, 0, "", 0
    if 16 <= x < 24:
        return ("itof" if x < 20 else "ftoi") + ("0", "4", "12", "15")[x & 3], dst, ft, fs, 0, "", 0
    if x == 29:
        return "abs", dst, ft, fs, 0, "", 0
    if x == 31:
        return "clip", 0, 0, fs, ft, "", 0
    n, k = UPA[x]
    return n, dst, 0, fs, ft, k, 1


def lower(w):
    """(name, dict of fields)"""
    f = dict(dst=(w >> 21) & 15, it=(w >> 16) & 31, is_=(w >> 11) & 31, id=(w >> 6) & 15, fsf=(w >> 21) & 3, ftf=(w >> 23) & 3,
             imm11=((w & 0x7FF) ^ 0x400) - 0x400, imm15=((w >> 10) & 0x7800) | (w & 0x7FF), imm12=((w >> 10) & 0x800) | (w & 0x7FF),
             imm24=w & 0xFFFFFF, imm5=(((w >> 6) & 31) ^ 16) - 16)
    if not w >> 31:
        return LO.get(w >> 25, "?"), f
    op = w & 63
    if op < 60:
        return {48: "iadd", 49: "isub", 50: "iaddi", 52: "iand", 53: "ior"}.get(op, "?"), f
    x = ((w >> 6) & 31) << 2 | (op & 3)
    n = LOX.get(x, "?")
    if n == "move" and f["it"] == 0:
        n = "nop"
    return n, f


if __name__ == "__main__":
    import sys
    M = lambda d: "".join(c for i, c in enumerate("xyzw") if d & (8 >> i))
    for i, code in enumerate(load(sys.argv[1])):
        print("== image %d: %d pairs" % (i, len(code)))
        for a in sorted(code):
            lo, up = code[a]
            n, d, fd, fs, ft, k, acc = upper(up)
            fl = "".join(c for b, c in ((31, "I"), (30, "E"), (29, "M"), (28, "D"), (27, "T")) if up >> b & 1)
            us = "" if n == "nop" else "%s%s%s.%s f%d,f%d,f%d%s" % (n, k, "A" if acc else "", M(d), fd, fs, ft, "" if k in "v" else k)
            if up >> 31:
                ls = "loi %g" % struct.unpack("<f", struct.pack("<I", lo))[0]
            else:
                ln, f = lower(lo)
                ls = "" if ln == "nop" else "%s .%s it%d is%d id%d imm11 %d imm15 %d imm12 %x fsf%d ftf%d imm5 %d ->%03x" % (
                    ln, M(f["dst"]), f["it"], f["is_"], f["id"], f["imm11"], f["imm15"], f["imm12"], f["fsf"], f["ftf"], f["imm5"], a + 1 + f["imm11"])
            print("%03x %-3s %-32s %s" % (a, fl, us, ls))

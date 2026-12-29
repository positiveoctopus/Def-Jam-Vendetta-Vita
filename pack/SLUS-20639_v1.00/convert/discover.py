"""Function discovery of the boot program, with every address of hooks.def as an extra seed: library functions the
game never calls would otherwise be missing from the translation, and prepare_gen refuses a hook without a function."""
import json
import os
import pickle
import struct
import sys
import time

ROOT = os.environ["PS2RC_SRC"]
sys.path.insert(0, ROOT)
from ps2rc import bind, pack as packmod  # noqa: E402
from ps2rc.analysis.functions import discover_functions  # noqa: E402
from ps2rc.image import load_elf  # noqa: E402

pk = packmod.load(os.environ.get("PS2RC_PACK", "SLUS-20639_v1.00"))
img = load_elf(os.path.join(pk.disc(), pk.get("id.boot_elf"))).stripped()
hooks = [a for _k, _ov, a, _n in bind.read_hooks(pk.path("build.hooks"))]
t = time.time()
lo, hi = pk.get("memory.code")
funcs = discover_functions(img, [(lo, hi)], extra_seeds=hooks).functions
# A function that ends in a system call that does not return (crt0: ExitThread) swallows the one after it, and an
# address only found in data is not a start when another function owns it: take the ones that begin with a stack frame.
swallowed = set()
for seg in img.segments:
    for (w,) in struct.iter_unpack("<I", seg.data[:seg.filesz & ~3]):
        if lo <= w < hi and not w & 3 and w not in funcs:
            op = struct.unpack_from("<I", seg.data, w - seg.vaddr)[0] if seg.vaddr <= w < seg.vaddr + seg.filesz else 0
            if op >> 16 == 0x27BD and op & 0x8000:                 # addiu sp, sp, -n
                swallowed.add(w)
if swallowed:
    print("discover: %d more starts from data: %s" % (len(swallowed), " ".join("%08x" % a for a in sorted(swallowed)[:12])))
    funcs = discover_functions(img, [(lo, hi)], extra_seeds=hooks + sorted(swallowed)).functions
out = pk.path("translate.functions")
os.makedirs(os.path.dirname(out), exist_ok=True)
with open(out, "wb") as f:
    pickle.dump(funcs, f)
# Trap set: the functions whose accesses may reach hardware registers (the others mask the address into RAM, which is
# right for RAM, its mirrors and the scratchpad): those that build such an address with lui and use it as a base, plus
# the ones a checked PC run reported ("ALIAS: plain accessor in fn_..."): registers reached through a pointer.
SEEN = """"""
HW = {b + k for b in (0x1000, 0x1100, 0x1200, 0xB000, 0xB100, 0xB200) for k in (0, 1)}
MEM = set(range(0x20, 0x2F)) | {0x1A, 0x1B, 0x1E, 0x1F, 0x31, 0x36, 0x37, 0x39, 0x3E, 0x3F}
trap = {int(x, 16) for x in SEEN.split()}
for a, fn in funcs.items():
    hw = set()
    for pc in sorted(fn.addrs):
        w = img.word(pc)
        op, rs, rt, rd = w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
        if op == 0x0F and (w & 0xFFFF) in HW and rt:
            hw.add(rt)
        elif op in (9, 13, 25) and rs in hw and rt:
            hw.add(rt)
        elif op == 0 and (w & 63) in (0x21, 0x25, 0x2D) and (rs in hw or rt in hw) and rd:
            hw.add(rd)
        elif op in MEM and rs in hw:
            trap.add(a)
with open(pk.path("build.trapset"), "w", newline="\n") as f:
    f.writelines("fn_%08x\n" % a for a in sorted(trap))
print("trap set: %d functions" % len(trap))
# functions that break the calling convention keep the exact translation (ABI mode of the back-end)
from ps2rc.analysis.abi import Unit, analyse  # noqa: E402
res = analyse([Unit("main", img, funcs)], window=None, progress=lambda *a: None)
exact = sorted(s for (_u, s), v in res.items() if v.exact)
with open(pk.path("translate.non_abi"), "w") as f:
    json.dump({"counts": {"functions": len(res), "exact_functions": len(exact)}, "exact_starts": {"main": ["%08x" % a for a in exact]}}, f)
print("abi: %d of %d functions stay exact" % (len(exact), len(res)))
missing = [a for a in hooks if a not in funcs]
print("discover: %d functions, %d not well formed, %.0f s" %
      (len(funcs), sum(not f.well_formed for f in funcs.values()), time.time() - t))
if missing:
    sys.exit("hooked addresses without a function: " + " ".join("%08x" % a for a in missing))

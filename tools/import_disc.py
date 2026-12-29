#!/usr/bin/env python3
"""Reads YOUR disc image (.iso, not a folder: the game reads raw sectors), checks it is the supported version, extracts it to work/djv/disc and
writes the values the pack needs (pack.private.toml, local.toml, the disc map). Nothing leaves this machine.

    python tools/import_disc.py game.iso [--any-elf]      --any-elf: skip the SHA-1 check (tests, other dumps)
"""
import argparse
import hashlib
import os
import re
import struct
import sys

TOP = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(TOP, "ps2rc", "tree", "src")
sys.path.insert(0, SRC)
from ps2rc import bind  # noqa: E402
from ps2rc.convert import disc as discmod, iso9660  # noqa: E402

PACK = "SLUS-20639_v1.00"
BOOT = "SLUS_206.39"
VER = "1.00"
ELF_SHA1 = "c02b744d865e36199f644787f0e22ad885ac0e18"     # published by the Def Jam Vendetta Remix project
CODE = (0x00100000, 0x0021F728)
NEEDED = ["DATA/DATA.BIN"] + ["AUDIO/%s.VIV" % n for n in ("MAIN", "FLEX", "MUSIC", "SPEECH")] + ["AUDIO/DEFJAM.AAD", "AUDIO/VOLUMES.TXT"]   # no VOLUMES.TXT = no sound
JR_RA = 0x03E00008


def segments(elf):
    if elf[:4] != b"\x7fELF":
        sys.exit("%s is not an ELF program" % BOOT)
    off, size, n = struct.unpack_from("<I", elf, 28)[0], *struct.unpack_from("<HH", elf, 42)
    out = []
    for i in range(n):
        t, o, va, _pa, fs, ms = struct.unpack_from("<6I", elf, off + i * size)
        if t == 1 and fs:
            out.append((va, o, fs, ms))
    return sorted(out)


def check_hooks(elf, segs, hooks):
    """A function start follows the end of another: before its padding there is a 'jr ra', 'j' or 'b' + delay slot."""
    def word(a):
        for va, o, fs, _ in segs:
            if va <= a < va + fs - 3:
                return struct.unpack_from("<I", elf, o + a - va)[0]
        return None
    bad = []
    for _k, _ov, a, name in hooks:
        w = word(a)
        if a & 3 or w in (None, 0):
            bad.append((a, name, "not aligned or no code there"))
            continue
        p = a - 4
        while word(p) == 0 and p > a - 32:
            p -= 4
        near = [word(x) or 0 for x in (p, p - 4, a - 8)]           # a - 8: the delay slot itself may be a nop
        if not any(w == JR_RA or w >> 26 == 2 or w >> 16 == 0x1000 for w in near):
            bad.append((a, name, "no return or jump right before it (last word %08x)" % near[0]))
    return bad


def check_syscalls(elf, segs, hooks):
    """System calls in the code ('addiu v1, zero, n' + 'syscall') that PS2RC lacks, where some code calls the stub."""
    text = open(os.path.join(SRC, "hle", "core", "hle_syscall.c"), encoding="utf-8").read()
    have = {int(n) for n in re.findall(r"\bcase (-?\d+):", text)}
    hooked = {a for _k, _ov, a, _n in hooks}
    va, o = next((va, o) for va, o, fs, _m in segs if va <= CODE[0] and va + fs >= CODE[1])
    words = struct.unpack_from("<%dI" % ((CODE[1] - CODE[0]) // 4), elf, o + CODE[0] - va)
    called = {(w & 0x03FFFFFF) << 2 for w in words if w >> 26 in (2, 3)}
    out = []
    for i in range(len(words) - 1):
        if words[i] >> 16 == 0x2403 and words[i + 1] == 0x0000000C:
            n = (words[i] & 0xFFFF) - ((words[i] & 0x8000) << 1)
            if n not in have and CODE[0] + 4 * i not in hooked and CODE[0] + 4 * i in called:
                out.append((CODE[0] + 4 * i, n))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("source")
    ap.add_argument("--any-elf", action="store_true")
    ap.add_argument("--work", default=os.environ.get("PS2RC_WORK") or os.path.join(TOP, "work"))
    a = ap.parse_args()
    try:
        d = discmod.open_disc(a.source)
        cnf = d.system_cnf()
    except discmod.DiscError as e:
        sys.exit(str(e))
    boot = iso9660.boot_file(cnf.get("BOOT2", ""))
    if boot.upper() != BOOT:
        sys.exit("this disc starts %s; only the USA disc %s is supported" % (boot or "?", BOOT))
    if cnf.get("VER") != VER:
        sys.exit("this disc is version %s; the pack describes %s" % (cnf.get("VER"), VER))
    f = d.find(BOOT)
    if f is None:
        sys.exit("SYSTEM.CNF names %s but the disc has no such file" % BOOT)
    elf = d.read(f)
    sha1 = hashlib.sha1(elf).hexdigest()
    if sha1 != ELF_SHA1 and not a.any_elf:
        sys.exit("%s has SHA-1 %s, expected %s: another revision, a modified or a damaged dump" % (BOOT, sha1, ELF_SHA1))
    segs = segments(elf)
    if not any(va <= CODE[0] and va + fs >= CODE[1] for va, _o, fs, _m in segs):
        sys.exit("no program segment holds the code range %08x-%08x" % CODE)
    if len(segs) != 1:
        print("NOTE: %d loadable segments; PS2RC expects one, check [memory]:" % len(segs))
        for s in segs:
            print("   %08x offset %x file %x memory %x" % s)
    data_end = max(va + fs for va, _o, fs, _m in segs)
    bss_end = max(va + ms for va, _o, _f, ms in segs)
    root = os.path.join(SRC, "games", PACK)
    hooks = bind.read_hooks(os.path.join(root, "hooks.def"))
    bad = check_hooks(elf, segs, hooks)
    calls = check_syscalls(elf, segs, hooks)
    work = os.path.abspath(a.work)
    out = os.path.join(work, "djv", "disc")
    os.makedirs(out, exist_ok=True)
    for i, x in enumerate(d.files):
        dst = os.path.join(out, *x.rel.split("/"))
        if os.path.commonpath([out, os.path.abspath(dst)]) != out:
            sys.exit("unsafe file name on the disc: %r" % x.rel)
        if os.path.isfile(dst) and os.path.getsize(dst) == x.size and x is not f:
            continue
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        d.copy_to(x, dst)
    with open(os.path.join(work, "djv", "discmap.txt"), "w", newline="\n") as fh:
        fh.write(d.discmap_text())
    with open(os.path.join(work, "djv", "iso_meta.bin"), "wb") as fh:      # the game reads raw sectors from 16 on
        fh.write(discmod.iso_meta(d, "real"))
    with open(os.path.join(root, "pack.private.toml"), "w", newline="\n") as fh:
        fh.write("# written by tools/import_disc.py from your disc; never publish\n[verify]\nelf_size = %d\n"
                 'elf_sha256 = "%s"\n\n[memory]\ndata_end = 0x%08X\nbss_end = 0x%08X\n'
                 % (len(elf), hashlib.sha256(elf).hexdigest(), data_end, bss_end))
    q = lambda p: "'%s'" % p.replace("\\", "/")
    with open(os.path.join(SRC, "local.toml"), "w", newline="\n") as fh:
        fh.write("[paths]\nwork = %s\n\n[defaults]\npack = \"%s\"\n\n[games.\"%s\"]\ndisc = %s\n"
                 % (q(work), PACK, PACK, q(out)))
    print("disc ok: %d files; code %08x-%08x, data end %08x, bss end %08x" % (len(d.files), *CODE, data_end, bss_end))
    missing = [n for n in NEEDED if d.find(n) is None]
    if missing:
        print("NOTE: not on this disc image, the game will not get far without: " + ", ".join(missing))
    if bss_end > 0x02000000:
        sys.exit("the program needs more than 32 MB: wrong segments")
    for addr, n in calls:
        print("NOTE: system call %d at %08x is not implemented by PS2RC (matters only if the game reaches it)" % (n, addr))
    if bad:
        print("hooks to check by hand (%d):" % len(bad))
        for addr, name, why in bad:
            print("   %08x %s: %s" % (addr, name, why))
        sys.exit(3)
    print("hooks: every address looks like a function start")


if __name__ == "__main__":
    main()

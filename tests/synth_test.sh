#!/bin/bash
# Tests the pack without a disc: a made-up program with a stub at every hooked address goes through the whole chain
# (import checks, discovery, translation, PC build, run). It proves the pack is wired correctly, NOT that the game runs.
# Needs: apt install binutils-mipsel-linux-gnu genisoimage
set -eo pipefail
TOP=$(cd "$(dirname "$0")/.." && pwd)
W=$(mktemp -d); K="$TOP/pack/SLUS-20639_v1.00"
SAVE=""; for f in "$K/pack.private.toml" "$TOP/ps2rc/tree/src/local.toml"; do [ -f "$f" ] && { cp "$f" "$W/$(basename "$f").keep"; SAVE=1; }; done
cleanup() {
  [ -f "$K/hooks.def.orig" ] && mv "$K/hooks.def.orig" "$K/hooks.def"
  rm -f "$K/pack.private.toml" "$TOP/ps2rc/tree/src/local.toml"
  [ -f "$W/pack.private.toml.keep" ] && cp "$W/pack.private.toml.keep" "$K/pack.private.toml"
  [ -f "$W/local.toml.keep" ] && cp "$W/local.toml.keep" "$TOP/ps2rc/tree/src/local.toml"
  rm -rf "$W"
}
trap cleanup EXIT
PY="$TOP/venv/bin/python"
"$PY" - "$K/hooks.def" "$W" <<'PYEOF'
import re, sys
text = re.sub(r"/\*.*?\*/", "", open(sys.argv[1]).read(), flags=re.S)
hooks = sorted((int(a, 16), n) for a, n in re.findall(r"HOOK\((\w{8}), (\w+)\)", text))
at = {n: a for a, n in hooks}
main = 0x00100100
o = [".set noreorder", ".set noat", ".text", ".org 0", "nop", "nop",
     # crt0 at 0x00100008: SetupThread, SetupHeap, main, Exit system call
     "lui $4,0x22", "addiu $5,$0,-1", "lui $6,0x10", "lui $7,0x23", "move $8,$0", "addiu $3,$0,60", "syscall",
     "move $29,$2", "lui $4,0x1D0", "addiu $5,$0,-1", "addiu $3,$0,61", "syscall",
     "jal 0x%x" % main, "nop", "jal 0x%x" % at["Exit"], "move $4,$2", "1: b 1b", "nop", "jal 0x100058", "nop", "addiu $3,$0,5", "syscall",
     ".org 0x%x" % (main - 0x100000), "addiu $29,$29,-16", "sd $31,0($29)"]
def call(name, *args):
    for i, v in enumerate(args):
        o.extend(["lui $%d,0x%x" % (4 + i, v >> 16), "ori $%d,$%d,0x%x" % (4 + i, 4 + i, v & 0xffff)])
    o.extend(["jal 0x%x" % at[name], "nop"])
MSG = 0x00220000
call("write", 1, MSG, 17)
call("sceSifInitRpc", 0)
call("sceCdInit", 0)
call("sceMcInit")
call("scePadInit", 0)
call("sceGsResetPath")
call("write", 1, MSG + 32, 17)
o += ["move $2,$0", "ld $31,0($29)", "jr $31", "addiu $29,$29,16"]
for a, n in hooks:
    if n == "Exit":
        o += [".org 0x%x" % (a - 0x100000 - 8), "jr $31", "nop", "addiu $3,$0,4", "syscall", "jr $31", "nop"]
        continue
    o += [".org 0x%x" % (a - 0x100000 - 8), "jr $31", "nop", "addiu $2,$0,0x7ead", "jr $31", "nop"]
o += [".org 0x%x" % (0x21F728 - 0x100000 - 8), "jr $31", "nop", ".org 0x120000",
      '.ascii "synth: main runs\\n"', ".org 0x120020", '.ascii "synth: main done\\n"', ".org 0x120100",
      ".bss", ".space 0x1AD0000"]
open(sys.argv[2] + "/s.S", "w").write("\n".join(o) + "\n")
open(sys.argv[2] + "/s.ld", "w").write("ENTRY(e)\ne = 0x100008;\nPHDRS { a PT_LOAD; }\nSECTIONS { . = 0x100000; "
    ".text : { *(.text) } :a .bss : { *(.bss) } :a /DISCARD/ : { *(.reginfo) *(.MIPS*) *(.pdr) *(.gnu*) *(.mdebug*) } }\n")
PYEOF
mkdir -p "$W/disc"
mipsel-linux-gnu-as -march=r5900 -EL -mabi=eabi -mgp64 -o "$W/s.o" "$W/s.S"
mipsel-linux-gnu-ld -nostdlib -T "$W/s.ld" -o "$W/disc/SLUS_206.39" "$W/s.o"
printf 'BOOT2 = cdrom0:\\SLUS_206.39;1\r\nVER = 1.00\r\nVMODE = NTSC\r\n' > "$W/disc/SYSTEM.CNF"
export PS2RC_WORK="$W/work" BDIR="$W/build"
iso() { genisoimage -quiet -o "$W/$1.iso" "$W/$1"; }
fail() { echo "FAIL: $1"; exit 1; }
iso disc
# the gates must refuse what they should
"$PY" "$TOP/tools/import_disc.py" "$W/disc.iso" >"$W/o" 2>&1 && fail "a wrong ELF was accepted"; grep -q SHA-1 "$W/o" || fail "no SHA-1 message: $(cat "$W/o")"
mkdir "$W/pal"; cp "$W/disc/SLUS_206.39" "$W/pal/SLES_000.00"; printf 'BOOT2 = cdrom0:\\SLES_000.00;1\r\nVER = 1.00\r\n' > "$W/pal/SYSTEM.CNF"; iso pal
"$PY" "$TOP/tools/import_disc.py" "$W/pal.iso" --any-elf >"$W/o" 2>&1 && fail "another region was accepted"; grep -q "only the USA disc" "$W/o" || fail "no region message: $(cat "$W/o")"
echo "gates: wrong program and wrong region refused"
"$PY" "$TOP/tools/import_disc.py" "$W/disc.iso" --any-elf | tee "$W/o"
[ "$(grep -c "^NOTE: system call" "$W/o")" = 1 ] && grep -q "system call 5 at" "$W/o" || fail "system call audit"
sed -i.orig 's/^HOOK(002155e8, read)/HOOK(002155f0, read)/' "$K/hooks.def"; rc=0
"$PY" "$TOP/tools/import_disc.py" "$W/disc.iso" --any-elf >"$W/o" || rc=$?; mv "$K/hooks.def.orig" "$K/hooks.def"
[ $rc = 3 ] && grep -q "002155f0 read" "$W/o" || fail "a displaced hook was not reported"
echo "hook check: a displaced address is reported"
bash "$TOP/tools/build_host.sh" 20 | tee "$W/run.txt"
grep -q "TTY: synth: main runs" "$W/run.txt" && grep -q "TTY: synth: main done" "$W/run.txt" || fail "the program did not finish"
grep -q "ISO9660 metadata sectors 0-" "$W/work/djv/runs/host_djv.log" || fail "no file-system sectors"
[ "$(dd if="$W/work/djv/iso_meta.bin" bs=1 skip=32769 count=5 2>/dev/null)" = CD001 ] || fail "sector 16 is not the volume descriptor"
grep -q "exit code 0" "$W/run.txt" || fail "exit code"
echo "PASS: $(grep -c '^HOOK' "$K/hooks.def") hooks bound, translated, built and run on this PC"

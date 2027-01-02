#!/usr/bin/env python3
"""build_vita.py [--root ux0:data/PDJV20639] [--jobs N] [--args FILE] - the PS Vita build of the pack: work/djv/build_vita/djv.vpk.
Needs VitaSDK (VITASDK), an imported disc (tools/import_disc.py) and the translation (tools/build_host.sh does it).
The VPK holds the translated game program: it is for the owner of the disc only, never to be shared."""
import argparse, glob, hashlib, json, os, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
P = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
R = os.path.join(P, "ps2rc")
SRC, VITA = os.path.join(R, "tree", "src"), os.path.join(R, "tree", "vita")
PACK = "SLUS-20639_v1.00"
K = os.path.join(P, "pack", PACK, "src")
W = os.path.join(P, "work", "djv")
B = os.path.join(W, "build_vita")
SDK = os.environ.get("VITASDK", os.path.expanduser("~/vitasdk"))
sys.path.insert(0, R); sys.path.insert(0, SRC)
ap = argparse.ArgumentParser()
ap.add_argument("--root", default="ux0:data/PDJV20639"); ap.add_argument("--title-id", default="PDJV20639")
ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4); ap.add_argument("--def", dest="defs", action="append", default=[])
A = ap.parse_args()
ARCH = ["-mcpu=cortex-a9", "-mfpu=neon", "-mfloat-abi=hard", "-mthumb"]
CF = ["-O2", "-std=gnu11"] + ARCH + ["-frounding-math", "-ffp-contract=off", "-fno-fast-math", "-fno-math-errno", "-fno-strict-aliasing",
      "-Wall", "-Wno-unused-function", "-Wno-unused-variable", "-Wno-unused-label", "-Wno-unused-but-set-variable", "-Wno-format-truncation"]
# the platform layer: only what is not made for another game
LAYER = """hle_vita.c svc_pad.c svc_pad.h pad_core.c pad_core.h svc_life.c svc_life.h life_core.c life_core.h svc_mcfs.c svc_io.h svc_io_vita.c
svc_audio_out.c svc_audio_out.h vita_cpuload.c vita_cpuload.h vita_sampler.c vita_sampler.h vita_ucontext.S vita_ucontext.c""".split()
LIBS = """-lz -lm -lpthread -lSceKernelModulemgr_stub -lSceIofilemgr_stub -lSceLibKernel_stub -lSceKernelThreadMgr_stub -lSceProcessmgr_stub
-lSceSysmem_stub -lSceRtc_stub -lSceFiber_stub -lSceSysmodule_stub -lSceDisplay_stub -lSceGxm_stub -lSceCtrl_stub -lSceTouch_stub
-lSceAudio_stub -lSceAppMgr_stub -lScePower_stub""".split()
FF = os.path.join(P, "work", "ffmpeg", "vita")             # tools/build_ffmpeg.sh; without it the movies are skipped
FFLIBS = [FF + "/lib/lib%s.a" % x for x in ("avformat", "avcodec", "avutil")]
if not all(map(os.path.isfile, FFLIBS)): FFLIBS = []; print("NOTE: no FFmpeg (tools/build_ffmpeg.sh vita): the movies will be skipped")
def run(*a, cwd=None):
    r = subprocess.run([str(x) for x in a], cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode: sys.exit("%s\n%s" % (" ".join(map(str, a))[:400], r.stdout[-6000:]))
    return r.stdout
def py(*a): return run(sys.executable, *a, cwd=SRC)
def fresh(d): shutil.rmtree(d, ignore_errors=True); os.makedirs(d)
def cp(d, dst, ext=(".c", ".h", ".S")):
    for f in sorted(os.listdir(d)):
        if f.endswith(ext) and os.path.isfile(os.path.join(d, f)): shutil.copyfile(os.path.join(d, f), os.path.join(dst, f))
for d in ("gen_prep", "gen", "hle", "rt", "inc"): fresh(os.path.join(B, d))
os.makedirs(B + "/hle/rt")
PL = os.path.join(SRC, "ps2rc", "pipeline")
hooks = os.path.join(P, "pack", PACK, "hooks.def")
print(py(PL + "/prepare_gen.py", W + "/trans", hooks, B + "/gen_prep", "--trapset", W + "/trapset.txt", "--fix-mfc0", "--zones", "").strip()[-300:])
py(PL + "/layout_apply.py", B + "/gen_prep", B + "/gen")
def rt(out, y): py(PL + "/patch_rt_header.py", SRC + "/runtime/r5900_rt.h", out, "--mode", "psp", "--alias", "call", "--maskbase", "--y", y)
rt(B + "/rt/r5900_rt.h", "mb,be,cv,mbn"); rt(B + "/hle/rt/r5900_rt.h", "mb,be")
H = B + "/hle"
cp(SRC + "/hle/core", H); cp(K, H); cp(K + "/vita", H); cp(W + "/gen_vu1", H)
shutil.copyfile(SRC + "/runtime/r5900_rt.c", H + "/r5900_rt.c"); shutil.copyfile(hooks, H + "/hooks.def")
for f in LAYER: shutil.copyfile(os.path.join(VITA, "hle", f), os.path.join(H, f))
cp(VITA + "/inc", B + "/inc")
s = open(H + "/hle_vita.c").read(); s = s.replace('sceIoMkdir("ux0:data/PS2RCC001", 0777);', "")
s = __import__("re").sub(r"#define MAX_PAD_EV \d+", "#define MAX_PAD_EV 4096", s).replace("char line[1024];", "static char line[1 << 16];")   # long test scripts
# what an installed game runs with; <root>args.txt replaces it (one option per line)
a = s.index('        "--log", VITA_ROOT "session.log", "--vcallms"'); b = s.index("    };", a)
s = s[:a] + """        "--log", VITA_ROOT "session.log", "--verbose", "0", "--max-seconds", "1000000", "--stuck-seconds", "60", "--ctx", "fiber",
        "--stack", "memalign", "--selftest-ctx", "0", "--paced", "--memcard", VITA_ROOT "saves", "--pad-live",
""" + s[b:]
s = s.replace("    sceIoMkdir(VITA_ROOT, 0777);", "    sceIoMkdir(VITA_ROOT, 0777);\n    { void djv_check_files(void); djv_check_files(); }", 1)
s = s.replace('"--elf", VITA_ROOT HLE_PACK_BOOT_ELF, "--disc", VITA_ROOT "disc", "--discmap", VITA_ROOT "discmap.txt",',
              '"--elf", VITA_ROOT "disc/" HLE_PACK_BOOT_ELF, "--disc", VITA_ROOT "disc", "--discmap", "app0:disc/discmap.txt",')
assert "djv_check_files" in s and "app0:disc" in s
for f in ("debugScreen.h", "debugScreen_custom.h", "debugScreenFont.c", "debugScreen.c"):
    d = SDK + "/share/gcc-arm-vita-eabi/samples/common/" + f
    if os.path.exists(d): shutil.copyfile(d, H + "/" + (f if f.endswith(".h") or "Font" not in f else "debugScreenFont.inc"))
if os.path.exists(H + "/debugScreen.c"): t = open(H + "/debugScreen.c").read().replace("debugScreenFont.c", "debugScreenFont.inc"); open(H + "/debugScreen.c", "w").write(t)
open(H + "/hle_vita.c", "w").write(s)
py(SRC + "/ps2rc/bind.py", hooks, H + "/hle_bind.h", H); py(SRC + "/ps2rc/pack.py", "cheader", PACK, H + "/hle_pack.h")
D = ["HLE_VITA", "HLE_BUILD_NUM=1", 'HLE_TRANSLATION="v5s4y3rxm,vita"', 'VITA_ROOT="%s/"' % A.root] + A.defs
gcc = SDK + "/bin/arm-vita-eabi-gcc"
def dh(ds):
    h = hashlib.sha256()
    for d in ds:
        for f in sorted(os.listdir(d)):
            if f.endswith((".h", ".inc")): h.update(open(os.path.join(d, f), "rb").read())
    return h.hexdigest()
hg, hh = dh([B + "/rt", B + "/gen"]), dh([H, H + "/rt", B + "/inc"])
jobs, objs = [], []
for k, d, fl, hs in (("gen", B + "/gen", ["-ffunction-sections", "-I" + B + "/rt", "-I" + B + "/gen"], hg),
                     ("hle", H, ["-g", "-I" + H + "/rt", "-I" + H, "-I" + B + "/gen", "-include", B + "/inc/vita_compat.h", "-I" + B + "/inc"] + ["-D" + x for x in D], hh)):
    os.makedirs(B + "/obj/" + k, exist_ok=True)
    for c in sorted(glob.glob(d + "/*.c") + glob.glob(d + "/*.S")):
        o = B + "/obj/" + k + "/" + os.path.basename(c).replace(".S", "_asm").replace(".c", "") + ".o"
        xf = ["-fno-short-enums", "-DDJV_FFMPEG", "-I" + FF + "/include"] if FFLIBS and os.path.basename(c) == "mpc.c" else []
        cmd = [gcc] + (ARCH if c.endswith(".S") else CF + fl + xf) + ["-c", c, "-o", o]
        key = hashlib.sha256((json.dumps(cmd) + hs).encode() + open(c, "rb").read()).hexdigest()
        objs.append(o)
        if os.path.exists(o) and os.path.exists(o + ".key") and open(o + ".key").read() == key: continue
        jobs.append((cmd, o, key, os.path.getsize(c)))
def one(j):
    r = subprocess.run(j[0], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if not r.returncode: open(j[1] + ".key", "w").write(j[2])
    return r.returncode, r.stdout
jobs.sort(key=lambda j: -j[3])
print("compile: %d of %d units" % (len(jobs), len(objs)))
with ThreadPoolExecutor(A.jobs) as ex: res = list(ex.map(one, jobs))
bad = 0
for rc, out in res:
    if out.strip(): print(out[-3000:])
    bad += rc != 0
if bad: sys.exit("%d units failed" % bad)
L = B + "/link"; os.makedirs(L, exist_ok=True)
from ps2rc_vita import velfpad
def link(extra=[]): run(gcc, *ARCH, "-Wl,-q", "-Wl,-Map,djv.map", "-o", "djv.elf", *objs, *extra, *FFLIBS, *LIBS, cwd=L)
link(); st = velfpad.check(L + "/djv.elf"); print("velf_pad:", st.text)
if st.pad:
    velfpad.write_pad(L + "/pad.c", st.pad); run(gcc, "-O2", *ARCH, "-c", "pad.c", "-o", "pad.o", cwd=L); link(["pad.o"])
    st = velfpad.check(L + "/djv.elf"); print("velf_pad:", st.text)
    if st.pad: sys.exit("segment gap")
shutil.copyfile(VITA + "/module_config.yml", L + "/m.yml")
run(SDK + "/bin/vita-elf-create", "-e", "m.yml", "djv.elf", "djv.velf", cwd=L)
run(SDK + "/bin/vita-make-fself", "-c", "-s", "djv.velf", "eboot.bin", cwd=L)
run(SDK + "/bin/vita-mksfoex", "-s", "TITLE_ID=" + A.title_id, "-s", "APP_VER=01.01", "-d", "ATTRIBUTE2=12", "Def Jam Vendetta", "param.sfo", cwd=L)
LA = os.path.join(P, "livearea"); add = []
for f in ("discmap.txt", "iso_meta.bin"): add += ["-a", "%s/%s=disc/%s" % (W, f, f)]
OWN = os.path.join(P, "work", "livearea")                   # the user's own pictures, same names: never part of the pack
for r, _, fs in os.walk(LA):
    for f in fs:
        n = os.path.relpath(os.path.join(r, f), LA); p = os.path.join(OWN, n)
        add += ["-a", "%s=sce_sys/%s" % (p if os.path.exists(p) else os.path.join(LA, n), n)]
run(SDK + "/bin/vita-pack-vpk", "-s", "param.sfo", "-b", "eboot.bin", *add, "../djv.vpk", cwd=L)
print("VPK", os.path.getsize(B + "/djv.vpk"))

/* djv_movie.c - the full-screen movie player (name, buttons that skip it): the .MPC files of the disc, played as they are.
 *
 * The game waits while a movie runs. Console: a thread reads and decodes (mpc.c), the sound goes to an output of its own
 * whose clock says when a picture is due, the pictures go to the graphics thread, which shows them through a YCbCr
 * texture. START skips, and so do the four action buttons where the game allows it. Options (ps2rc.cfg): movies = 0 skips every movie, movie_seconds = N ends each after N s.
 * PC: skipped (tests/mpc_test.c decodes the files there). */
#include "hle.h"
#include "hle_cfg.h"
#include "mpc.h"
#include <stdlib.h>

#ifndef HLE_VITA
static int open_movie(const char *name, uint32_t *size) { return hle_disc_open(name, size); }
static void close_movie(int fd) { hle_disc_close(fd); }
static void play(const char *name, int fd, uint32_t size, int buttons)
{
    (void)fd; (void)size; (void)buttons;
    LOG("movie \"%s\" skipped\n", name);
}
#else
#include "gs_gxm.h"
#include <psp2/audioout.h>
#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
void djv_vita_movie(int buf);
int djv_vita_movie_behind(void);
enum { GRAIN = 512, PCM = 1 << 16, WAITING = GXM_MOVIE_BUFS - 3 };
static struct {
    const char *name; int fd; uint32_t size; int buttons, limit;
    volatile int done, stop, sound_end, sound_gone;
    volatile uint32_t in, out;                              /* running sample counters: written / sent to the output */
    int rate;
    int pictures, late, starved, skipped;
    uint64_t decode_us, copy_us;
} mv;
static int16_t pcm[PCM][2];
static int read_disc(void *who, int64_t at, void *to, int n)
{
    return sceIoPread((SceUID)(intptr_t)who, to, (SceSize)n, (SceOff)at);
}
/* straight from the disc folder: a movie added there later needs no new disc map */
static int open_movie(const char *name, uint32_t *size)
{
    char p[160];
    int n = snprintf(p, sizeof p, "%sdisc/%s", VITA_ROOT, name);
    if (n >= (int)sizeof p) return -1;
    for (char *c = p + strlen(VITA_ROOT) + 5; *c; c++) { if (*c >= 'a' && *c <= 'z') *c -= 32; if (*c == '\\') *c = '/'; if (*c == ';') { *c = 0; break; } }
    SceUID fd = sceIoOpen(p, SCE_O_RDONLY, 0);
    if (fd < 0) return -1;
    *size = (uint32_t)sceIoLseek(fd, 0, SCE_SEEK_END);
    return fd;
}
static void close_movie(int fd) { sceIoClose(fd); }
static uint64_t now_us(void) { return sceKernelGetProcessTimeWide(); }

static int sound(SceSize n, void *p)
{
    static int16_t out[2][GRAIN][2] __attribute__((aligned(64)));
    (void)n; (void)p;
    int port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, GRAIN, mv.rate, SCE_AUDIO_OUT_MODE_STEREO), k = 0, begun = 0;
    if (port < 0) { LOG("movie: no sound output %08x\n", port); mv.sound_gone = 1; return 0; }
    int vol[2] = {SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB};
    sceAudioOutSetVolume(port, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, vol);
    while (!mv.stop) {
        uint32_t have = mv.in - mv.out;
        if (have < GRAIN && mv.sound_end) break;
        if (have < GRAIN || (!begun && have < 4 * GRAIN && !mv.sound_end)) { if (begun) mv.starved++; sceKernelDelayThread(1000); continue; }
        begun = 1;
        __sync_synchronize();
        for (int i = 0; i < GRAIN; i++) memcpy(out[k][i], pcm[(mv.out + i) % PCM], 4);
        if (sceAudioOutOutput(port, out[k]) < 0) sceKernelDelayThread(10000);        /* never a busy loop (after a suspend) */
        k ^= 1;
        mv.out += GRAIN;
    }
    if (!mv.stop) sceAudioOutOutput(port, NULL);
    sceAudioOutReleasePort(port);
    mv.sound_gone = 1;
    return 0;
}

static int skip_pressed(void)                              /* a button that was up since the movie began */
{
    static int up; static const char *of;
    SceCtrlData c;
    if (of != mv.name) { of = mv.name; up = 0; }
    if (sceCtrlPeekBufferPositive(0, &c, 1) < 1) return 0;
    unsigned int k = SCE_CTRL_START;
    if (mv.buttons & 0xF000) k |= SCE_CTRL_CROSS | SCE_CTRL_CIRCLE | SCE_CTRL_SQUARE | SCE_CTRL_TRIANGLE;
    int down = (c.buttons & k) != 0;
    if (!down) up = 1;
    return down && up;
}

static int player(SceSize n, void *p)
{
    MpcOut o;
    double due[GXM_MOVIE_BUFS];
    uint32_t qi = 0, qo = 0;                                /* pictures decoded / shown */
    int end = 0;
    SceUID st = -1;
    (void)n; (void)p;
    uint64_t t0 = now_us();
    Mpc *m = mpc_open(read_disc, (void *)(intptr_t)mv.fd, mv.size, &o);
    if (!m || gxm_movie_open() < 0) { LOG("movie \"%s\": %s\n", mv.name, m ? "no memory for pictures" : "cannot be read"); goto out; }
    mv.rate = o.rate;
    if (o.rate) st = sceKernelCreateThread("djv_movie_snd", sound, 0x10000100 - 30, 32 << 10, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (st < 0 || sceKernelStartThread(st, 0, NULL) < 0) mv.sound_gone = 1;
    LOG("movie \"%s\": %d Hz\n", mv.name, mv.rate);
    uint64_t base = now_us(); double at = 0;               /* the clock: the sound's position, the timer without sound */
    while (!mv.stop) {
        if (!mv.sound_gone) { double s = (double)mv.out / mv.rate; if (s > at) { at = s; base = now_us(); } }
        double t = at + (double)(now_us() - base) / 1e6;
        if (!mv.sound_gone && t > at + 2.0 * GRAIN / mv.rate) t = at + 2.0 * GRAIN / mv.rate;
        if (skip_pressed() || (mv.limit && t > mv.limit)) { mv.skipped = 1; break; }
        if (qi != qo && due[qo % GXM_MOVIE_BUFS] <= t) {
            while (qi - qo > 1 && due[(qo + 1) % GXM_MOVIE_BUFS] <= t) { qo++; mv.late++; }
            if (djv_vita_movie_behind() < 2) { djv_vita_movie((int)(qo % GXM_MOVIE_BUFS)); qo++; }
        }
        if (end) { if (qi == qo && mv.sound_gone) break; sceKernelDelayThread(2000); continue; }
        if (qi - qo >= WAITING || mv.in - mv.out > PCM - 8192) { sceKernelDelayThread(1000); continue; }
        uint64_t a = now_us();
        int r = mpc_next(m, &o);
        uint64_t b = now_us();
        mv.decode_us += b - a;
        if (r <= 0) { end = 1; mv.sound_end = 1; if (r < 0) LOG("movie \"%s\": broken after %d pictures\n", mv.name, mv.pictures); }
        else if (r == MPC_SOUND) {
            if (mv.sound_gone) continue;
            for (int i = 0; i < o.samples; i++) { int16_t *q = pcm[(mv.in + i) % PCM]; q[0] = o.pcm[0][i]; q[1] = o.pcm[1][i]; }
            __sync_synchronize();
            mv.in += o.samples;
        } else {
            uint8_t *d = gxm_movie_buf((int)(qi % GXM_MOVIE_BUFS));
            if (o.width != 640 || o.height != 448) { LOG("movie \"%s\": %dx%d\n", mv.name, o.width, o.height); break; }
            for (int k = 0; k < 3; k++) {
                int w = k ? 320 : 640, h = k ? 224 : 448;
                for (int y = 0; y < h; y++, d += w) memcpy(d, o.plane[k] + y * o.stride[k], w);
            }
            due[qi % GXM_MOVIE_BUFS] = o.number / o.fps;
            __sync_synchronize();
            qi++; mv.pictures++;
            mv.copy_us += now_us() - b;
        }
    }
out:
    mv.stop = 1;
    if (st >= 0) { sceKernelWaitThreadEnd(st, NULL, NULL); sceKernelDeleteThread(st); }
    djv_vita_movie(-1);                                     /* black until the game draws again */
    while (djv_vita_movie_behind() > 0) sceKernelDelayThread(1000);
    mpc_close(m);
    double s = (double)(now_us() - t0) / 1e6;
    LOG("movie \"%s\": %d pictures in %.1f s, %d too late, sound waited %d times; decoding %.1f ms, copying %.1f ms a picture%s\n",
        mv.name, mv.pictures, s, mv.late, mv.starved, mv.pictures ? mv.decode_us / 1e3 / mv.pictures : 0.,
        mv.pictures ? mv.copy_us / 1e3 / mv.pictures : 0., mv.skipped ? "; skipped" : "");
    mv.done = 1;
    return 0;
}
static void play(const char *name, int fd, uint32_t size, int buttons)
{
    const char *v = hle_cfg_get("movies"), *l = hle_cfg_get("movie_seconds");
    if (v && !atoi(v)) { LOG("movie \"%s\" skipped (movies = 0)\n", name); return; }
    memset((void *)&mv, 0, sizeof mv);
    mv.name = name; mv.fd = fd; mv.size = size; mv.limit = l ? atoi(l) : 0;
    mv.buttons = buttons;
    SceUID t = sceKernelCreateThread("djv_movie", player, 0x10000100, 256 << 10, 0, SCE_KERNEL_CPU_MASK_USER_0, NULL);
    if (t < 0 || sceKernelStartThread(t, 0, NULL) < 0) { LOG("movie: no thread %08x\n", t); return; }
    while (!mv.done) { sceKernelDelayThread(5000); hle_progress++; }
    sceKernelWaitThreadEnd(t, NULL, NULL);
    sceKernelDeleteThread(t);
}
#endif

HLE_SCE(djv_PlayMovie)                                     /* (name, buttons) */
{
    static char name[64];
    uint32_t size = 0;
    snprintf(name, sizeof name, "%s", gstr(ARG(0)));
    LOG("movie \"%s\", skip buttons %x\n", name, ARG(1));
    int fd = open_movie(name, &size);
    if (fd < 0) LOG("movie \"%s\": not on the disc, skipped\n", name);
    else { play(name, fd, size, (int)ARG(1)); close_movie(fd); }
    RET(1);
}

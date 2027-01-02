/* djv_vita.c - the game's graphics lists on two threads of their own. The EE side (core 0) queues every DMA list; core 1
 * runs VIF1 and VU1 and queues what they send to the GS; core 2 is the GIF and the GS and draws with GXM. So the next
 * picture's geometry is made while the last one's is drawn. Also what hle_vita.c expects from a pack's screen. */
#include "hle.h"
#include "hle_plat.h"
#include "hle_cfg.h"
#include "ps2gfx.h"
#include "gfx_ref.h"
#include "geo.h"
#include "gs_gxm.h"
#include <malloc.h>
#include <stdlib.h>
#include <psp2/kernel/threadmgr.h>

int vita_screen_gxv, vita_shot_every, vita_shot_max, vita_show_fps, vita_gx_arena_mb;
extern int djv_wide;
int vita_gxdbg, vita_msaa, vita_gxq, vita_w3d_mirror, vita_w3d_audit;

#define PIECE (1u << 20)                                     /* the longest DMA transfer: an upload is never cut */
enum { REC_GEO = 15, REC_REF, REC_WRAP = 100, REC_SYNC, REC_SHOW, REC_MOVIE };     /* + REC_REF: a = the data's place, b = its number */
typedef struct { uint32_t kind, bytes, a, b; } Rec;          /* 16 bytes, then the data, in 16-byte units */

/* ---- a queue from one thread to one other; sizes are powers of two: head and tail run past 4 GB in a long match.
 * It starts again at its beginning when it can, so that it goes on in the same lines of the L2 cache */
typedef struct {
    uint8_t *d; uint32_t size, again;
    volatile uint32_t head, tail;                            /* running byte counters: written / taken */
    volatile int empty, full;                                /* the taker / the writer sleeps */
    SceUID data, room; uint64_t wait_us;                     /* what the writer waited */
} Ring;
static Ring in_ = {.size = 8u << 20, .again = 512u << 10};   /* EE -> VIF1 and VU1 (core 1) */
static Ring gs_ = {.size = 4u << 20, .again = 256u << 10};   /* -> GIF, GS and GXM (core 2) */
static int ring_init(Ring *r, const char *a, const char *b)
{
    r->d = memalign(64, r->size);
    r->data = sceKernelCreateSema(a, 0, 0, 1, NULL); r->room = sceKernelCreateSema(b, 0, 0, 1, NULL);
    return r->d && r->data >= 0 && r->room >= 0;
}
static void wake(volatile int *flag, SceUID s) { if (__atomic_load_n(flag, __ATOMIC_SEQ_CST) && sceKernelGetThreadId() >= 0) sceKernelSignalSema(s, 1); }
static void nap(volatile int *flag, SceUID s, uint32_t us) { SceUInt to = us; (void)flag; sceKernelWaitSema(s, 1, &to); }
static void ring_pushed(Ring *r, uint32_t n) { __atomic_store_n(&r->head, r->head + n, __ATOMIC_SEQ_CST); wake(&r->empty, r->data); }
static void ring_taken(Ring *r, uint32_t n) { __atomic_store_n(&r->tail, r->tail + n, __ATOMIC_SEQ_CST); wake(&r->full, r->room); }
#define WAIT_ROOM(r, busy) do { double t0_ = hle_host_seconds(); \
        while (busy) { __atomic_store_n(&(r)->full, 1, __ATOMIC_SEQ_CST); if (busy) nap(&(r)->full, (r)->room, 2000); (r)->full = 0; } \
        (r)->wait_us += (uint64_t)((hle_host_seconds() - t0_) * 1e6); } while (0)
static uint8_t *ring_room(Ring *r, uint32_t need)
{
    uint32_t at = r->head % r->size, pad = at + need > r->size ? r->size - at : 0, left = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
    if (!pad && at >= r->again && r->head - left + need + 4096 <= at) pad = r->size - at;      /* the beginning is free */
    if (r->head + pad + need - left > r->size) WAIT_ROOM(r, r->head + pad + need - __atomic_load_n(&r->tail, __ATOMIC_SEQ_CST) > r->size);
    if (pad) {
        Rec w = {REC_WRAP, pad, 0, 0};
        memcpy(r->d + at, &w, 16);
        ring_pushed(r, pad);
    }
    return r->d + r->head % r->size;
}
static void put2(Ring *r, uint32_t kind, uint32_t a, uint32_t b, const uint8_t *p, uint32_t n, const uint8_t *p2, uint32_t n2)
{
    uint32_t need = 16 + ((n + n2 + 15) & ~15u);
    uint8_t *o = ring_room(r, need);
    Rec w = {kind, n + n2, a, b};
    memcpy(o, &w, 16);
    if (n) memcpy(o + 16, p, n);
    if (n2) memcpy(o + 16 + n, p2, n2);
    ring_pushed(r, need);
}
static void put(Ring *r, uint32_t kind, uint32_t a, uint32_t b, const uint8_t *p, uint32_t n) { put2(r, kind, a, b, p, n, NULL, 0); }
static void put_ref(Ring *r, uint32_t kind, const uint8_t *p, uint32_t n, uint32_t tok)
{
    Rec w = {kind + REC_REF, n, (uint32_t)(uintptr_t)p, tok};
    memcpy(ring_room(r, 16), &w, 16);
    ring_pushed(r, 16);
}
/* the next record; it stays until ring_taken */
static const Rec *ring_next(Ring *r, uint32_t *used)
{
    for (;;) {
        uint32_t t = r->tail;
        for (int i = 0; i < 400 && t == __atomic_load_n(&r->head, __ATOMIC_ACQUIRE); i++) __asm__ volatile("yield");
        if (t == __atomic_load_n(&r->head, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&r->empty, 1, __ATOMIC_SEQ_CST);
            if (t == __atomic_load_n(&r->head, __ATOMIC_SEQ_CST)) nap(&r->empty, r->data, 50000);
            r->empty = 0;
            continue;
        }
        const Rec *q = (const Rec *)(r->d + t % r->size);
        if (q->kind == REC_WRAP) { ring_taken(r, q->bytes); continue; }
        *used = q->kind > REC_REF && q->kind < REC_WRAP ? 16 : 16 + ((q->bytes + 15) & ~15u);
        return q;
    }
}

static volatile uint32_t shows_in, shows_out;                /* pictures given by the EE / finished */
static uint64_t vu_us, vu_ch[3], gs_us, show_us, copied, kicked;
static uint32_t skipped, by_clock;                           /* pictures not drawn; those only because the EE was late */
static uint64_t lost_us;                                     /* time the game did not catch up */
static SceUID ee_id;
/* the time a thread really ran: what its waits, also those inside the system's calls, are not part of */
static uint64_t ran(SceUID t)
{
    SceKernelThreadInfo i;
    memset(&i, 0, sizeof i); i.size = sizeof i;
    return t > 0 && sceKernelGetThreadInfo(t, &i) >= 0 ? (uint64_t)i.runClocks : 0;
}
static void sink_copy(int ch, const uint8_t *p, uint32_t n)
{
    while (n) { uint32_t k = n > PIECE ? PIECE : n; put(&in_, (uint32_t)ch, 0, 0, p, k); copied += k; p += k; n -= k; }
}
static void sink_ref(int ch, const uint8_t *p, uint32_t n, uint32_t tok) { put_ref(&in_, (uint32_t)ch, p, n, tok); }
static void sink(int ch, const uint8_t *p, uint32_t n) { gfx_ref_send(ch, p, n, sink_copy, sink_ref); }

/* ---- core 1: VIF1 and VU1. What they send to the GS goes on through the second queue */
static struct GfxSrc src1;                                   /* the list that runs now, when it is read in place */
static void to_gs(int path, const uint8_t *d, uint32_t qwc)
{
    uint32_t n = qwc * 16;
    if (n >= 512 && d >= src1.p && d + n <= src1.p + src1.n) { put_ref(&gs_, (uint32_t)path, d, n, src1.tok); return; }
    while (n) { uint32_t k = n > PIECE ? PIECE : n; put(&gs_, (uint32_t)path, 0, 0, d, k); d += k; n -= k; }
}
static void kick_to_gs(const uint8_t *a, uint32_t na, const uint8_t *b, uint32_t nb)
{
    put2(&gs_, 1, 0, 0, a, na * 16, b, nb * 16);
    kicked += (na + nb) * 16;
}
/* a batch of geo.c is transformed right into the queue */
static uint8_t *geo_at;
static uint8_t *geo_in(uint32_t bytes) { return (geo_at = ring_room(&gs_, 16 + bytes)) + 16; }
static void geo_out(const GeoB *b, int flagged, uint32_t bytes)
{
    Rec w = {REC_GEO, bytes, (uint32_t)(uintptr_t)b, (uint32_t)flagged};
    memcpy(geo_at, &w, 16);
    ring_pushed(&gs_, 16 + bytes);
    kicked += bytes;
}
static void geo_wait(void) { while (gs_.head != __atomic_load_n(&gs_.tail, __ATOMIC_SEQ_CST)) sceKernelDelayThread(200); }
static int vu_thread(SceSize an, void *ap)
{
    (void)an; (void)ap;
    for (;;) {
        uint32_t used;
        const Rec *q = ring_next(&in_, &used);
        double t0 = hle_host_seconds();
        uint64_t w0 = gs_.wait_us;
        uint32_t kind = q->kind;                             /* the record is the EE's again once it is taken */
        if (kind == REC_SHOW) { vu1_skip = q->a >> 31; put(&gs_, REC_SHOW, q->a, q->b, NULL, 0); }
        else if (kind == REC_SYNC) put(&gs_, REC_SYNC, 0, 0, NULL, 0);
        else if (kind == REC_MOVIE) { vu1_skip = 0; put(&gs_, REC_MOVIE, q->a, 0, NULL, 0); }
        else if (kind > REC_REF) {
            kind -= REC_REF;
            src1 = (struct GfxSrc){(const uint8_t *)(uintptr_t)q->a, q->bytes, q->b};
            geo_src = src1;
            gfx_run_list((int)kind, src1.p, src1.n);
            src1.p = NULL; src1.n = 0; geo_src = src1;
        } else gfx_run_list((int)kind, (const uint8_t *)(q + 1), q->bytes);
        ring_taken(&in_, used);
        uint64_t us = (uint64_t)((hle_host_seconds() - t0) * 1e6) - (gs_.wait_us - w0);
        vu_us += us;
        if (kind < 3) vu_ch[kind] += us;
    }
}

/* ---- core 2: GIF, GS registers, video memory, and GXM */
static volatile int gx_up;
static int gs_thread(SceSize an, void *ap)
{
    (void)an; (void)ap;
    int r = gxm_init();
    gx_up = r < 0 ? -1 : 1;
    if (r < 0) return r;
    for (;;) {
        uint32_t used;
        const Rec *q = ring_next(&gs_, &used);
        double t0 = hle_host_seconds();
        uint64_t w0 = gxm_stat.wait_us;
        uint32_t kind = q->kind;
        if (kind == REC_SHOW) {
            gfx_flip();
            gxm_present(q->a & 0xFFFF, q->b & 0xFFFF, q->b >> 16);
            gxm_skip = q->a >> 31;
            skipped += (uint32_t)gxm_skip;
            __atomic_add_fetch(&shows_out, 1, __ATOMIC_SEQ_CST);
        } else if (kind == REC_MOVIE) { gxm_movie_show((int)q->a - 1); gxm_skip = 0; __atomic_add_fetch(&shows_out, 1, __ATOMIC_SEQ_CST); }
        else if (kind == REC_SYNC) gs_lazy_flush();
        else if (kind > REC_REF) {
            gfx_src = (struct GfxSrc){(const uint8_t *)(uintptr_t)q->a, q->bytes, q->b};
            gfx_gif((int)(kind - REC_REF), gfx_src.p, gfx_src.n / 16);
            gfx_src.p = NULL; gfx_src.n = 0;
        } else if (kind == REC_GEO) geo_draw((const GeoB *)(uintptr_t)q->a, (int)q->b, (const uint8_t *)(q + 1));
        else if (kind == 1) gfx_kick_run((const uint8_t *)(q + 1), q->bytes / 16);
        else gfx_gif((int)kind, (const uint8_t *)(q + 1), q->bytes / 16);
        ring_taken(&gs_, used);
        if (kind >= REC_SHOW) wake(&in_.full, in_.room);     /* the EE may wait for pictures */
        uint64_t us = (uint64_t)((hle_host_seconds() - t0) * 1e6) - (gxm_stat.wait_us - w0);
        gs_us += us;
        if (kind == REC_SHOW) show_us += us;
    }
}
static void drain(void)                                      /* until both have read everything queued */
{
    put(&in_, REC_SYNC, 0, 0, NULL, 0);
    WAIT_ROOM(&in_, in_.head != __atomic_load_n(&in_.tail, __ATOMIC_SEQ_CST));
    while (gs_.head != __atomic_load_n(&gs_.tail, __ATOMIC_SEQ_CST)) sceKernelDelayThread(200);
}
void djv_vita_init(void)
{
    LOG("Def Jam Vendetta for PS Vita, pack 1.0.1\n");
    int ok = ring_init(&in_, "djv_in", "djv_in_room") && ring_init(&gs_, "djv_gs", "djv_gs_room");
    SceUID t = sceKernelCreateThread("djv_gs", gs_thread, 0x10000100 - 10, 256 << 10, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    SceUID u = sceKernelCreateThread("djv_vu1", vu_thread, 0x10000100 - 10, 256 << 10, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
    if (!ok || t < 0 || u < 0) { LOG("GFX threads: not created (%08x %08x)\n", (unsigned)t, (unsigned)u); hle_exit(4); }
    ee_id = sceKernelGetThreadId();
    sceKernelStartThread(t, 0, NULL);
    while (!gx_up) sceKernelDelayThread(1000);
    if (gx_up < 0) { LOG("FATAL: no GXM\n"); hle_exit(4); }
    gif_out = to_gs; gif_kick = kick_to_gs; geo_room = geo_in; geo_send = geo_out; geo_sync = geo_wait;
    sceKernelStartThread(u, 0, NULL);
    gfx_sink = sink; gfx_drain = drain;
    const char *v = hle_cfg_get("widescreen");               /* 0: 4:3; 1: 4:3 stretched; 2: a wider view */
    int w = v ? atoi(v) : 2;
    djv_stretch = w > 0; djv_wide = w > 1;
}

/* ---- what the game shows: at every write of DISPFB, or at the vertical blank when it writes none */
extern uint64_t hle_gs_priv(uint32_t off);
static uint64_t last_write;
static void show(uint64_t fb, uint64_t di)
{
    uint32_t w = (GS_F(di, 32, 12) + 1) / (GS_F(di, 23, 4) + 1), h = GS_F(di, 44, 11) + 1;
    if ((hle_gs_priv(0x20) & 3) == 3) h /= 2;                /* interlaced, one field per picture */
#define BEHIND ((int32_t)(shows_in - __atomic_load_n(&shows_out, __ATOMIC_SEQ_CST)))
    WAIT_ROOM(&in_, BEHIND > 3);                             /* never far ahead */
    /* behind (two pictures unfinished, or the game late against the clock): the next picture is not drawn, nor even
     * prepared; at most two in a row, so that the game keeps its speed. What is lost beyond 50 ms, as by a loading, is
     * forgiven: the game would run too fast after it */
    static int row;
    int64_t late = (int64_t)hle_plat_pace_now_us() - (int64_t)((double)hle_vtime * 1e6 / EE_HZ);
    if (late > 50000) { hle_plat_pace_adjust(late - 50000); lost_us += (uint64_t)(late - 50000); late = 50000; }
    int skip = (BEHIND >= 2 || late > 9000) && row < 2;
    if (skip && BEHIND < 2) by_clock++;
    row = skip ? row + 1 : 0;
    put(&in_, REC_SHOW, GS_F(fb, 0, 9) * 32 | (uint32_t)skip << 31, w | h << 16, NULL, 0);
    shows_in++;
    gfx_ref_flip();
    djv_draw_skip = skip;
}
/* the movie player's pictures go the same way, so that they never mix with the game's */
void djv_vita_movie(int buf)
{
    if (!gfx_sink) return;
    djv_draw_skip = 0;
    put(&in_, REC_MOVIE, (uint32_t)(buf + 1), 0, NULL, 0);
    shows_in++;
}
int djv_vita_movie_behind(void) { return (int32_t)(shows_in - __atomic_load_n(&shows_out, __ATOMIC_ACQUIRE)); }
void hle_pack_gs_priv(uint32_t off, uint64_t v)
{
    if (off != 0x70 && off != 0x90) return;
    if (!(hle_gs_priv(0) & (off == 0x90 ? 2 : 1)) || !gfx_sink || !in_.d) return;
    last_write = hle_frame;
    show(v, hle_gs_priv(off + 0x10));
}
void djv_vita_vblank(uint64_t frame)
{
    uint64_t pm = hle_gs_priv(0);
    int o = (pm & 2) ? 0x90 : 0x70;
    if ((pm & 3) && frame - last_write > 2) show(hle_gs_priv((uint32_t)o), hle_gs_priv((uint32_t)o + 0x10));
    /* time lost is not caught up */
    int64_t lag = (int64_t)hle_plat_pace_now_us() - (int64_t)(hle_vtime / (EE_HZ / 1000000));
    if (lag > 50000) hle_plat_pace_adjust(lag - 10000);
    static double t0; static uint64_t f0; static struct GxmStat s0; static uint64_t vu0, gs0, st0, wg0;
    double t = hle_host_seconds();
    if (t - t0 >= 5.0) {
        struct GxmStat s = gxm_stat; struct GfxStat g = gfx_stat; uint64_t vu = vu_us, gs = gs_us;
        static uint64_t r0, sh0, l0[3], c0, k0; static struct GfxRefStat rf0; static struct GfxStat g0; static struct GeoStat ge0;
        uint32_t n = s.frames - s0.frames, d = n ? n : 1; uint64_t r = ran(ee_id);
        double k = 1e3 * d, f = 1e3 * (frame - f0 ? (double)(frame - f0) : 1), T = (t - t0) * 1e4;
        LOG("vita: f%llu %.1f game frames/s, %.1f pictures/s; EE %u%% VU1 %u%% GS %u%%, EE waited %u ms, VU1 %u ms; per picture: %u draws %u scenes "
            "%u new textures (%u KB); %u lost %u empty %u skipped (%u by the clock), %u screens as textures; %u ms lost; GFX bad %llu, %u torn, %u cut; %u times recovered; %u uploads saved, %u written late\n", (unsigned long long)frame, (double)(frame - f0) / (t - t0),
            n / (t - t0), (unsigned)((double)(r - r0) / T), (unsigned)((double)(vu - vu0) / T), (unsigned)((double)(gs - gs0) / T),
            (unsigned)((in_.wait_us - st0) / 1000), (unsigned)((gs_.wait_us - wg0) / 1000), (s.draws - s0.draws) / d,
            (s.scenes - s0.scenes) / d, (s.tex_new - s0.tex_new) / d, (unsigned)((s.tex_bytes - s0.tex_bytes) / 1024 / d), s.lost, s.empty,
            skipped, by_clock, s.old_scr, (unsigned)(lost_us / 1000), (unsigned long long)g.bad, g.torn, g.cut, s.rescued, gs_lazy_stat.dropped, gs_lazy_stat.written);
        LOG("vita: ms per game frame: EE %.1f VU1 %.1f GS %.1f; ms per picture: VU1 %.1f (VIF1 %.1f GIF %.1f) GS %.1f (show %.1f) GPU wait %.1f textures %.1f finish %.1f "
            "scenes %.1f; %u flushes, uploads %u (%u same, %u joined, %u slow), %u local copies; lists per game frame: %u KB copied, %u KB in place, %u watched again, "
            "%u KB from VU1; geometry: %u batches made (%u KB, %u refused, %u times anew), per picture %u drawn, %u out of sight, %u to clip\n", (r - r0) / f, (vu - vu0) / f, (gs - gs0) / f, (vu - vu0) / k, (vu_ch[1] - l0[1]) / k, (vu_ch[2] - l0[2]) / k, (gs - gs0) / k,
            (show_us - sh0) / k, (s.wait_us - s0.wait_us) / k, (s.tex_us - s0.tex_us) / k, (s.fin_us - s0.fin_us) / k, (s.scene_us - s0.scene_us) / k,
            s.tex_flush - s0.tex_flush, (unsigned)(g.uploads - g0.uploads), (unsigned)(g.up_same - g0.up_same), (unsigned)(g.up_joined - g0.up_joined),
            (unsigned)(g.up_part - g0.up_part), (unsigned)(g.l2l - g0.l2l), (unsigned)((copied - c0) * 1000 / 1024 / f),
            (unsigned)((gfx_ref_stat.bytes - rf0.bytes) * 1000 / 1024 / f), gfx_ref_stat.relearn - rf0.relearn, (unsigned)((kicked - k0) * 1000 / 1024 / f),
            geo_stat.made, geo_stat.bytes >> 10, geo_stat.refused, geo_stat.resets, (geo_stat.drawn - ge0.drawn) / d, (geo_stat.culled - ge0.culled) / d, (geo_stat.clipped - ge0.clipped) / d);
        ge0 = geo_stat;
        c0 = copied; k0 = kicked; rf0 = gfx_ref_stat; r0 = r; sh0 = show_us; memcpy(l0, vu_ch, sizeof l0); g0 = g;
        hle_plat_log_flush();
        t0 = t; f0 = frame; s0 = s; vu0 = vu; gs0 = gs; st0 = in_.wait_us; wg0 = gs_.wait_us;
    }
}

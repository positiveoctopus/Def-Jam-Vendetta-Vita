/* ps2_gif.c - VIF1 codes, GIF packets, GS registers and transfers (see ps2gfx.h). */
#include "hle.h"
#include "geo.h"
#include "ps2gfx.h"
#include "gfx_ref.h"
#include <stdlib.h>

struct GfxStat gfx_stat;
struct GfxSrc gfx_src;

/* ------------------------------------------------------------------ video memory layout */
uint8_t gs_vram[0x400000] __attribute__((aligned(64)));
static const uint8_t blk32[4][8] = {{0,1,4,5,16,17,20,21},{2,3,6,7,18,19,22,23},{8,9,12,13,24,25,28,29},{10,11,14,15,26,27,30,31}};
static const uint8_t blk16[8][4] = {{0,2,8,10},{1,3,9,11},{4,6,12,14},{5,7,13,15},{16,18,24,26},{17,19,25,27},{20,22,28,30},{21,23,29,31}};
static const uint8_t blk16s[8][4] = {{0,2,16,18},{1,3,17,19},{8,10,24,26},{9,11,25,27},{4,6,20,22},{5,7,21,23},{12,14,28,30},{13,15,29,31}};
static const uint8_t col32[2][8] = {{0,1,4,5,8,9,12,13},{2,3,6,7,10,11,14,15}};
static const uint8_t col16[2][16] = {{0,2,8,10,16,18,24,26,1,3,9,11,17,19,25,27},{4,6,12,14,20,22,28,30,5,7,13,15,21,23,29,31}};
static const uint8_t col8[4][16] = {{0,4,16,20,32,36,48,52,2,6,18,22,34,38,50,54},{8,12,24,28,40,44,56,60,10,14,26,30,42,46,58,62},
    {33,37,49,53,1,5,17,21,35,39,51,55,3,7,19,23},{41,45,57,61,9,13,25,29,43,47,59,63,11,15,27,31}};
/* an odd column of an 8-bit / 4-bit block has its x halves of 4 (8) pixels exchanged */
static inline uint32_t a32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t zx)
{
    uint32_t b = bp + ((y >> 5) * bw + (x >> 6)) * 32 + (blk32[(y >> 3) & 3][(x >> 3) & 7] ^ zx);
    return ((b & 0x3FFF) << 8) + (((y & 6) * 8 + col32[y & 1][x & 7]) << 2);
}
static inline uint32_t a16(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, const uint8_t (*t)[4], uint32_t zx)
{
    uint32_t b = bp + ((y >> 6) * bw + (x >> 6)) * 32 + (t[(y >> 3) & 7][(x >> 4) & 3] ^ zx);
    return ((b & 0x3FFF) << 8) + (((y & 6) * 16 + col16[y & 1][x & 15]) << 1);
}
static inline uint32_t a8(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    uint32_t b = bp + ((y >> 6) * (bw >> 1) + (x >> 7)) * 32 + blk32[(y >> 4) & 3][(x >> 4) & 7];
    return ((b & 0x3FFF) << 8) + (y & 12) * 16 + col8[y & 3][(x & 15) ^ (y & 4)];
}
static inline uint32_t a4(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)       /* nibble address */
{
    uint32_t b = bp + ((y >> 7) * (bw >> 1) + (x >> 7)) * 32 + blk16[(y >> 4) & 7][(x >> 5) & 3];
    /* the 4-bit column: 32 x 4 pixels, nibble = 2 * (the 8-bit pattern over 8 x 4 groups) */
    static uint8_t t[4][32]; static int init;
    if (!init) {
        static const uint8_t r0[8] = {0,8,32,40,64,72,96,104}, r2[8] = {65,73,97,105,1,9,33,41};
        for (int x_ = 0; x_ < 32; x_++) {
            int g = x_ >> 3, k = x_ & 7;
            t[0][x_] = r0[k] + 2 * g; t[1][x_] = r0[k] + 16 + 2 * g;
            t[2][x_] = r2[k] + 2 * g; t[3][x_] = r2[k] + 16 + 2 * g;
        }
        init = 1;
    }
    return ((b & 0x3FFF) << 9) + (y & 12) * 32 + t[y & 3][(x & 31) ^ (y & 4)];
}
#ifdef __arm__
#include <arm_neon.h>
#endif
#define V32(a) (*(uint32_t *)(gs_vram + (a)))
#define V16(a) (*(uint16_t *)(gs_vram + (a)))
uint32_t gs_rd(uint32_t bp, uint32_t bw, int psm, uint32_t x, uint32_t y)
{
    uint32_t a;
    switch (psm) {
    case PSM_CT32: return V32(a32(bp, bw, x, y, 0));
    case PSM_CT24: return V32(a32(bp, bw, x, y, 0)) & 0xFFFFFF;
    case PSM_CT16: return V16(a16(bp, bw, x, y, blk16, 0));
    case PSM_CT16S: return V16(a16(bp, bw, x, y, blk16s, 0));
    case PSM_T8: return gs_vram[a8(bp, bw, x, y)];
    case PSM_T4: a = a4(bp, bw, x, y); return (gs_vram[a >> 1] >> ((a & 1) * 4)) & 15;
    case PSM_T8H: return V32(a32(bp, bw, x, y, 0)) >> 24;
    case PSM_T4HL: return (V32(a32(bp, bw, x, y, 0)) >> 24) & 15;
    case PSM_T4HH: return V32(a32(bp, bw, x, y, 0)) >> 28;
    case PSM_Z32: return V32(a32(bp, bw, x, y, 0x18));
    case PSM_Z24: return V32(a32(bp, bw, x, y, 0x18)) & 0xFFFFFF;
    case PSM_Z16: return V16(a16(bp, bw, x, y, blk16, 0x18));
    case PSM_Z16S: return V16(a16(bp, bw, x, y, blk16s, 0x18));
    }
    return 0;
}
void gs_wr(uint32_t bp, uint32_t bw, int psm, uint32_t x, uint32_t y, uint32_t v)
{
    uint32_t a;
#define M32(z, m, s) a = a32(bp, bw, x, y, z); V32(a) = (V32(a) & ~(uint32_t)(m)) | (((v) << (s)) & (uint32_t)(m)); break
    switch (psm) {
    case PSM_CT32: V32(a32(bp, bw, x, y, 0)) = v; break;
    case PSM_CT24: M32(0, 0xFFFFFF, 0);
    case PSM_CT16: V16(a16(bp, bw, x, y, blk16, 0)) = (uint16_t)v; break;
    case PSM_CT16S: V16(a16(bp, bw, x, y, blk16s, 0)) = (uint16_t)v; break;
    case PSM_T8: gs_vram[a8(bp, bw, x, y)] = (uint8_t)v; break;
    case PSM_T4: a = a4(bp, bw, x, y);
        gs_vram[a >> 1] = (uint8_t)((gs_vram[a >> 1] & (0xF0 >> ((a & 1) * 4))) | ((v & 15) << ((a & 1) * 4))); break;
    case PSM_T8H: M32(0, 0xFF000000, 24);
    case PSM_T4HL: M32(0, 0x0F000000, 24);
    case PSM_T4HH: M32(0, 0xF0000000, 28);
    case PSM_Z32: V32(a32(bp, bw, x, y, 0x18)) = v; break;
    case PSM_Z24: M32(0x18, 0xFFFFFF, 0);
    case PSM_Z16: V16(a16(bp, bw, x, y, blk16, 0x18)) = (uint16_t)v; break;
    case PSM_Z16S: V16(a16(bp, bw, x, y, blk16s, 0x18)) = (uint16_t)v; break;
    }
}
uint32_t gs_expand16(uint32_t c, uint64_t texa)
{
    uint32_t rgb = ((c & 0x1F) << 3) | ((c & 0x3E0) << 6) | ((c & 0x7C00) << 9);
    uint32_t a = (c & 0x8000) ? GS_F(texa, 32, 8) : (((texa >> 15) & 1) && !(c & 0x7FFF)) ? 0 : GS_F(texa, 0, 8);
    return rgb | a << 24;
}

/* ------------------------------------------------------------------ GS registers */
uint64_t gs_reg[0x80];
uint32_t gs_prim;
uint32_t gs_clut[256], gs_clut_gen;
static uint32_t clut_cbp[2];
static void lazy_range(uint32_t a, uint32_t b);
static GsVtx vq[3];
static int nvq;
static struct { int on; uint32_t x, y, w, h, bp, bw, sx, sy; int psm; uint8_t carry[16]; int nc; } up;

static void clut_load(uint64_t t)
{
    int psm = GS_F(t, 20, 6), cpsm = GS_F(t, 51, 4), csm = (t >> 55) & 1, csa = GS_F(t, 56, 5), cld = (int)(t >> 61);
    uint32_t cbp = GS_F(t, 37, 14);
    if (psm != PSM_T8 && psm != PSM_T4 && psm != PSM_T8H && psm != PSM_T4HL && psm != PSM_T4HH) return;
    switch (cld) {
    case 0: return;
    case 1: break;
    case 2: clut_cbp[0] = cbp; break;
    case 3: clut_cbp[1] = cbp; break;
    case 4: if (clut_cbp[0] == cbp) return; clut_cbp[0] = cbp; break;
    case 5: if (clut_cbp[1] == cbp) return; clut_cbp[1] = cbp; break;
    default: return;
    }
    int n = psm == PSM_T8 || psm == PSM_T8H ? 256 : 16;
    if (gs_lazy_n) { if (csm) gs_lazy_flush(); else lazy_range(cbp, cbp + 4); }   /* 16 x 16 */
    gsb_vram_needed(cbp, 1, cpsm, 0, 0, 16, 16);
    int ch = 0;
    if (!csm && cpsm == PSM_CT32 && !csa) {                  /* the usual case: 16 x 16 colours = 4 blocks in a row */
        static uint8_t ix[256]; static int ok;
        if (!ok) { for (int i = 0; i < 256; i++) ix[i] = (uint8_t)(a32(0, 1, (i & 7) | ((i & 16) >> 1), ((i >> 5) << 1) | ((i >> 3) & 1), 0) >> 2); ok = 1; }
        if (cbp + 3 < 0x4000) {
            const uint32_t *b = &V32(cbp << 8);
            if (n == 16) { for (int i = 0; i < 16; i++) { uint32_t v = b[ix[i]]; ch |= gs_clut[i] != v; gs_clut[i] = v; } }
            else {
                /* 8 colours at a time: 0 1 4 5 8 9 12 13 of a column */
                for (int i = 0; i < 256; i += 8) {
                    const uint32_t *q = b + ix[i]; uint32_t *o = gs_clut + i, d = 0;
                    uint32_t t[8] = {q[0], q[1], q[4], q[5], q[8], q[9], q[12], q[13]};
                    for (int k = 0; k < 8; k++) { d |= o[k] ^ t[k]; o[k] = t[k]; }
                    ch |= d != 0;
                }
            }
            if (ch) gs_clut_gen++;
            return;
        }
    }
    for (int i = 0; i < n; i++) {
        uint32_t v;
        if (csm) {
            uint64_t tc = gs_reg[GS_TEXCLUT];
            v = gs_rd(cbp, GS_F(tc, 0, 6), cpsm, GS_F(tc, 6, 6) * 16 + i, GS_F(tc, 12, 10));
        } else if (n == 256) {
            v = gs_rd(cbp, 1, cpsm, (i & 7) | ((i & 16) >> 1), ((i >> 5) << 1) | ((i >> 3) & 1));
        } else {
            v = gs_rd(cbp, 1, cpsm, i & 7, i >> 3);
        }
        uint32_t k = (i + csa * 16) & (cpsm == PSM_CT32 || cpsm == PSM_CT24 ? 255 : 511);
        if (cpsm == PSM_CT32 || cpsm == PSM_CT24) { ch |= gs_clut[k] != v; gs_clut[k] = v; }
        else {                                   /* 512 halfwords: 0-255 the low, 256-511 the high halves */
            uint32_t sh = k >> 8 ? 16 : 0, o = gs_clut[k & 255], w = (o & ~(0xFFFFu << sh)) | (v << sh);
            ch |= o != w; gs_clut[k & 255] = w;
        }
    }
    if (ch) gs_clut_gen++;
}
static void update_prim(void)
{
    uint32_t p = (uint32_t)(gs_reg[GS_PRIM] & 7) |
              (uint32_t)(((gs_reg[GS_PRMODECONT] & 1) ? gs_reg[GS_PRIM] : gs_reg[GS_PRMODE]) & 0x7F8);
    if ((p ^ gs_prim) & 0x7F8) gsb_state_change(GS_PRIM);
    gs_prim = p;
}
static void upload_done(void)
{
    up.on = 0;
    gfx_stat.uploads++;
    gfx_stat.upload_px += up.w * up.h;
    gsb_vram_changed(up.bp, up.bw, up.psm, up.sx, up.sy, up.w, up.h);
}
static inline void up_px(uint32_t v)
{
    gs_wr(up.bp, up.bw, up.psm, (up.sx + up.x) & 2047, (up.sy + up.y) & 2047, v);
    if (++up.x >= up.w) { up.x = 0; if (++up.y >= up.h) upload_done(); }
}
/* fast paths for whole transfers, and a table of what every place of video memory was last given: a game sends the same
   textures every frame. page_gen changes with every write to an 8 KB page. */
uint32_t gs_page_gen[512]; static uint32_t gen_now;
static uint32_t bytes_of(int psm, uint32_t w, uint32_t h)
{
    switch (psm) {
    case PSM_CT32: case PSM_Z32: return w * h * 4;
    case PSM_CT24: case PSM_Z24: return w * h * 3;
    case PSM_CT16: case PSM_CT16S: case PSM_Z16: case PSM_Z16S: return w * h * 2;
    case PSM_T8: case PSM_T8H: return w * h;
    }
    return w * h / 2;
}
static uint32_t block_span(uint32_t bw, int psm, uint32_t w, uint32_t h)   /* blocks from the base to the end, at most */
{
    uint32_t pw = 64, ph = 32, k = bw ? bw : 1;
    if (psm == PSM_T8) { pw = 128; ph = 64; k = (k + 1) / 2; }
    else if (psm == PSM_T4) { pw = 128; ph = 128; k = (k + 1) / 2; }
    else if ((psm & 15) == 2 || (psm & 15) == 10) ph = 64;
    if (h <= ph && w <= pw && psm != PSM_CT32) {                /* inside one page: small textures share pages */
        uint32_t bh = (psm == PSM_T8 || psm == PSM_T4) ? 16 : 8, bw_ = psm == PSM_T8 ? 16 : psm == PSM_T4 ? 32 : 16;
        uint32_t s = 1, nx = (w + bw_ - 1) / bw_, ny = (h + bh - 1) / bh, m = nx > ny ? nx : ny;
        while (s < m) s *= 2;
        return s * s > 32 ? 32 : s * s;
    }
    uint32_t px = (w + pw - 1) / pw, py = (h + ph - 1) / ph;
    return py ? ((py - 1) * k + px) * 32 : 32;
}
uint32_t gs_range_gen(uint32_t bp, uint32_t bw, int psm, uint32_t w, uint32_t h)
{
    uint32_t a = bp >> 5, b = (bp + block_span(bw, psm, w, h) - 1) >> 5, g = 0;
    for (; a <= b; a++) if (gs_page_gen[a & 511] > g) g = gs_page_gen[a & 511];
    return g;
}
static void touch(uint32_t bp, uint32_t bw, int psm, uint32_t w, uint32_t h)
{
    uint32_t a = bp >> 5, b = (bp + block_span(bw, psm, w, h) - 1) >> 5;
    gen_now++;
    for (; a <= b; a++) gs_page_gen[a & 511] = gen_now;
}
#ifdef __arm__
static uint64_t hash64(const uint8_t *p, uint32_t n)
{
    uint32x4_t h = {0x9E3779B1u, 0x85EBCA77u, 0xC2B2AE3Du, 0x27D4EB2Fu}, k = {0xFF51AFD7u, 0xED558CCDu, 0xC4CEB9FFu, 0x1A85EC53u};
    const uint32_t m = 0x01000193u;
    for (; n >= 32; n -= 32, p += 32) {
        __builtin_prefetch(p + 128);
        h = vmulq_n_u32(veorq_u32(h, vld1q_u32((const uint32_t *)p)), m);
        k = vmulq_n_u32(veorq_u32(k, vld1q_u32((const uint32_t *)(p + 16))), m);
        h = vsraq_n_u32(h, k, 15); k = vsraq_n_u32(k, h, 13);
    }
    if (n) { uint32_t t[8] = {0}; memcpy(t, p, n); h = vmulq_n_u32(veorq_u32(h, vld1q_u32(t)), m); k = vmulq_n_u32(veorq_u32(k, vld1q_u32(t + 4)), m); }
    h = veorq_u32(h, vextq_u32(k, k, 1));
    uint32_t o[4]; vst1q_u32(o, h);
    return (uint64_t)((o[0] ^ o[0] >> 15) * 31u + o[1]) << 32 | ((o[2] ^ o[2] >> 15) * 17u + o[3]);
}
#else
static uint64_t hash64(const uint8_t *p, uint32_t n)
{
    uint32_t a = 0x9E3779B1u, b = 0x85EBCA77u, c = 0xC2B2AE3Du, d = 0x27D4EB2Fu;
    for (; n >= 16; n -= 16, p += 16) {
        const uint32_t *w = (const uint32_t *)p;
        a = (a ^ w[0]) * 0x01000193u + (a >> 15); b = (b ^ w[1]) * 0x01000193u + (b >> 15);
        c = (c ^ w[2]) * 0x01000193u + (c >> 15); d = (d ^ w[3]) * 0x01000193u + (d >> 15);
    }
    for (; n; n--) a = (a ^ *p++) * 0x01000193u;
    return (uint64_t)(a ^ (c * 31u)) << 32 | (b + d * 17u);
}
#endif
/* Large textures that are read in place are not written to video memory at once: every wrestler's (257 KB) goes to the same
 * place, one after the other, in every picture, and the GPU's copies are found by the blocks' numbers alone. Only who
 * really reads the place (or writes a part of it) has the last one written. The data may be relied on for some pictures
 * only, so what was not replaced by then is written */
#define NLAZY 8
#define LAZY_AGE 5
static struct Lazy { const uint8_t *p; uint32_t n, a, b, flip; uint64_t h; __typeof__(up) up; } lazy[NLAZY];
int gs_lazy_n, gs_lazy_check;
struct LazyStat gs_lazy_stat;
static void write_whole(const uint8_t *p);
static uint64_t hash64(const uint8_t *p, uint32_t n);
static void lazy_write(int i)
{
    struct Lazy l = lazy[i];
    __typeof__(up) keep = up;
    lazy[i] = lazy[--gs_lazy_n];
    if (gs_lazy_check && hash64(l.p, l.n) != l.h) gs_lazy_stat.stale++;
    up = l.up;
    write_whole(l.p);
    up = keep;
    gs_lazy_stat.written++;
}
static void lazy_range(uint32_t a, uint32_t b)               /* blocks a to b - 1 will be read or partly written */
{
    for (int i = gs_lazy_n; i--;) if ((a < lazy[i].b && b > lazy[i].a) || b > 0x4000 + lazy[i].a) lazy_write(i);   /* past the end: again from 0 */
}
void gs_lazy_flush(void) { while (gs_lazy_n) lazy_write(0); }     /* before the memory they are in is given other data */
void gs_sync(uint32_t bp, uint32_t bw, int psm, uint32_t w, uint32_t h)
{
    if (gs_lazy_n) lazy_range(bp, bp + ((psm & 0x30) == 0x30 ? 0x4000 : block_span(bw, psm, w, h)));
}
/* whole rectangles from (0,0) or block-aligned: the address of every texel is the block's plus a fixed pattern */
static uint16_t pat8[16][16], pat4[16][32]; static uint8_t pat32[8][8]; static int pat_ok;
static void pats(void)
{
    for (uint32_t y = 0; y < 16; y++) for (uint32_t x = 0; x < 32; x++) {
        if (x < 16) pat8[y][x] = (uint16_t)a8(0, 1, x, y);
        pat4[y][x] = (uint16_t)a4(0, 1, x, y);
        if (x < 8 && y < 8) pat32[y][x] = (uint8_t)(a32(0, 1, x, y, 0) >> 2);
    }
    pat_ok = 1;
}
/* out may be video memory (not cached): never byte by byte */
static inline void row_out(uint8_t *o, const uint8_t *r, uint32_t n)
{
    if (n == 16) memcpy(o, r, 16); else if (n == 32) memcpy(o, r, 32); else memcpy(o, r, n);
}
/* 8-bit indices or 32-bit colours of a texture; 0 = this format goes texel by texel */
int gs_read_tex(uint32_t bp, uint32_t bw, int psm, uint32_t w, uint32_t h, void *out, uint32_t st)
{
    if (!pat_ok) pats();
    uint32_t bx = psm == PSM_T8 ? 16 : psm == PSM_T4 ? 32 : 8, by = psm == PSM_CT32 ? 8 : 16;
    if (psm != PSM_T8 && psm != PSM_T4 && psm != PSM_CT32) return 0;
    gs_sync(bp, bw, psm, w, h);
    for (uint32_t y = 0; y < h; y += by) for (uint32_t x = 0; x < w; x += bx) {
        uint32_t nx = w - x < bx ? w - x : bx, ny = h - y < by ? h - y : by;
        if (psm == PSM_T8) {
            const uint8_t *b = gs_vram + a8(bp, bw, x, y);
            for (uint32_t j = 0; j < ny; j++) { uint8_t r[16]; const uint16_t *q = pat8[j]; for (uint32_t i = 0; i < nx; i++) r[i] = b[q[i]]; row_out((uint8_t *)out + (y + j) * st + x, r, nx); }
        } else if (psm == PSM_T4) {
            const uint8_t *b = gs_vram + (a4(bp, bw, x, y) >> 1);
            for (uint32_t j = 0; j < ny; j++) { uint8_t r[32]; const uint16_t *q = pat4[j]; for (uint32_t i = 0; i < nx; i++) r[i] = (b[q[i] >> 1] >> ((q[i] & 1) * 4)) & 15; row_out((uint8_t *)out + (y + j) * st + x, r, nx); }
        } else {
            const uint32_t *b = &V32(a32(bp, bw, x, y, 0));
            for (uint32_t j = 0; j < ny; j++) { uint32_t *o = (uint32_t *)out + (y + j) * st + x; const uint8_t *q = pat32[j]; for (uint32_t i = 0; i < nx; i++) o[i] = b[q[i]]; }
        }
    }
    return 1;
}
/* what every 256-byte block of video memory holds, as a number made from the uploads that wrote it: the same data at the
   same place gives the same number again */
static uint32_t blk_id[0x4000];
static inline uint32_t mix(uint32_t h, uint32_t v) { h = (h ^ v) * 0x9E3779B1u; return h ^ h >> 15; }
static inline uint32_t blk_at(uint32_t bp, uint32_t bw, int psm, uint32_t x, uint32_t y)
{
    switch (psm) {
    case PSM_T8: return a8(bp, bw, x, y) >> 8;
    case PSM_T4: return a4(bp, bw, x, y) >> 9;
    case PSM_CT16: return a16(bp, bw, x, y, blk16, 0) >> 8;
    case PSM_CT16S: return a16(bp, bw, x, y, blk16s, 0) >> 8;
    case PSM_Z16: return a16(bp, bw, x, y, blk16, 0x18) >> 8;
    case PSM_Z16S: return a16(bp, bw, x, y, blk16s, 0x18) >> 8;
    case PSM_Z32: case PSM_Z24: return a32(bp, bw, x, y, 0x18) >> 8;
    }
    return a32(bp, bw, x, y, 0) >> 8;
}
static inline void blk_size(int psm, uint32_t *w, uint32_t *h)
{
    *w = psm == PSM_T8 || (psm & 15) == 2 || (psm & 15) == 10 ? 16 : psm == PSM_T4 ? 32 : 8;
    *h = psm == PSM_T8 || psm == PSM_T4 ? 16 : 8;
}
static uint16_t part[256]; static int n_part;
/* marks the blocks of a write; id 0 = unknown data. Returns 1 when every block already held just that */
static int blk_mark(uint32_t bp, uint32_t bw, int psm, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t id)
{
    static uint32_t serial;
    uint32_t bx, by, same = 1;
    int whole = psm != PSM_CT24 && psm != PSM_Z24 && psm != PSM_T8H && psm != PSM_T4HL && psm != PSM_T4HH;
    if (!id) { id = ++serial * 0x85EBCA77u; whole = 0; }
    blk_size(psm, &bx, &by);
    for (uint32_t j = y / by * by; j < y + h; j += by)
        for (uint32_t i = x / bx * bx, k = 0; i < x + w; i += bx, k++) {
            uint32_t b = blk_at(bp, bw, psm, i, j), n = mix(id, (j - y) << 12 ^ (i - x));
            if (!(whole && i >= x && j >= y && i + bx <= x + w && j + by <= y + h)) {
                if (n_part < 256) part[n_part++] = (uint16_t)b;  /* partly written: numbered by its bytes afterwards */
                n = mix(blk_id[b], n); same = 0;
            }
            same &= blk_id[b] == n;
            blk_id[b] = n;
        }
    return (int)same;
}
uint32_t gs_content(uint32_t bp, uint32_t bw, int psm, uint32_t w, uint32_t h)
{
    uint32_t bx, by, s = 1;
    blk_size(psm, &bx, &by);
    for (uint32_t j = 0; j < h; j += by) for (uint32_t i = 0; i < w; i += bx) s = mix(s, blk_id[blk_at(bp, bw, psm, i, j)]);
    return s;
}
#ifdef __arm__
/* one 32 x 16 block of 4-bit texels: 4 columns of 4 rows. A column's 64 bytes hold rows 0 and 1 in the low halves and
 * rows 2 and 3 (moved by 4 texels) in the high halves; every second column is moved by 4 texels */
static inline uint32x4_t t4_row(const uint8_t *p, uint32_t turn)          /* bytes 0 4 8 12, 1 5 9 13, 2 6 10 14, 3 7 11 15 */
{
    uint8x16_t r = vld1q_u8(p);
    uint8x8x2_t a = vuzp_u8(vget_low_u8(r), vget_high_u8(r)), b = vuzp_u8(a.val[0], a.val[1]);
    uint32x2x2_t c = {{vreinterpret_u32_u8(b.val[0]), vreinterpret_u32_u8(b.val[1])}};         /* 0 4 8 12 1 5 9 13 | 2 6 .. 3 7 .. */
    return turn ? vcombine_u32(c.val[1], c.val[0]) : vcombine_u32(c.val[0], c.val[1]);
}
static inline uint8x16_t t4_part(uint32x2_t lo01, uint32x2_t hi23)
{
    const uint8x8_t f = vdup_n_u8(15);
    uint8x8_t a = vreinterpret_u8_u32(lo01), b = vreinterpret_u8_u32(hi23);
    uint32x2x2_t z = vtrn_u32(vreinterpret_u32_u8(vsli_n_u8(vand_u8(a, f), b, 4)), vreinterpret_u32_u8(vbsl_u8(f, vshr_n_u8(a, 4), b)));
    return vreinterpretq_u8_u32(vcombine_u32(z.val[0], z.val[1]));
}
static void t4_block(uint8_t *b, const uint8_t *p, uint32_t st)
{
    for (uint32_t c = 0; c < 4; c++, p += 4 * st, b += 64) {
        uint32x4_t r0 = t4_row(p, c & 1), r1 = t4_row(p + st, c & 1), r2 = t4_row(p + 2 * st, !(c & 1)), r3 = t4_row(p + 3 * st, !(c & 1));
        uint32x2x2_t l = vtrn_u32(vget_low_u32(r0), vget_low_u32(r1)), h = vtrn_u32(vget_low_u32(r2), vget_low_u32(r3));
        vst1q_u8(b, t4_part(l.val[0], h.val[0])); vst1q_u8(b + 16, t4_part(l.val[1], h.val[1]));
        l = vtrn_u32(vget_high_u32(r0), vget_high_u32(r1)); h = vtrn_u32(vget_high_u32(r2), vget_high_u32(r3));
        vst1q_u8(b + 32, t4_part(l.val[0], h.val[0])); vst1q_u8(b + 48, t4_part(l.val[1], h.val[1]));
    }
}
#endif
static void write_whole(const uint8_t *p)
{
    if (up.psm == PSM_CT32 && !(up.sx & 7) && !(up.w & 7)) {
#ifdef __arm__
        if (!((up.sy | up.h) & 7)) {                          /* 8 x 8 blocks */
            uint32_t st = up.w * 4;
            for (uint32_t y = 0; y < up.h; y += 8) for (uint32_t x = 0; x < up.w; x += 8) {
                uint32_t *o = &V32(a32(up.bp, up.bw, up.sx + x, up.sy + y, 0));
                const uint8_t *q = p + y * st + x * 4;
                for (int k = 0; k < 4; k++, o += 16, q += 2 * st) {
                    uint64x2_t a = vreinterpretq_u64_u8(vld1q_u8(q)), b = vreinterpretq_u64_u8(vld1q_u8(q + 16));
                    uint64x2_t c = vreinterpretq_u64_u8(vld1q_u8(q + st)), d = vreinterpretq_u64_u8(vld1q_u8(q + st + 16));
                    vst1q_u64((uint64_t *)o, vcombine_u64(vget_low_u64(a), vget_low_u64(c)));
                    vst1q_u64((uint64_t *)(o + 4), vcombine_u64(vget_high_u64(a), vget_high_u64(c)));
                    vst1q_u64((uint64_t *)(o + 8), vcombine_u64(vget_low_u64(b), vget_low_u64(d)));
                    vst1q_u64((uint64_t *)(o + 12), vcombine_u64(vget_high_u64(b), vget_high_u64(d)));
                }
            }
            return;
        }
#endif
        for (uint32_t y = 0; y < up.h; y++)
            for (uint32_t x = 0; x < up.w; x += 8, p += 32) {
                uint32_t *o = &V32(a32(up.bp, up.bw, up.sx + x, up.sy + y, 0) & ~7u);   /* a row of a block is 0 1 4 5 8 9 12 13 */
                memcpy(o, p, 8); memcpy(o + 4, p + 8, 8); memcpy(o + 8, p + 16, 8); memcpy(o + 12, p + 24, 8);
            }
        return;
    }
    uint32_t n = bytes_of(up.psm, up.w, up.h), i = 0;
    uint32_t h = up.h, w = up.w;
    switch (up.psm) {
    case PSM_T8:
        if (!((up.sx | up.sy) & 15)) {
            if (!pat_ok) pats();
            for (uint32_t y = 0; y < h; y += 16) for (uint32_t x = 0; x < w; x += 16) {
                uint8_t *b = gs_vram + a8(up.bp, up.bw, up.sx + x, up.sy + y);
                uint32_t nx = w - x < 16 ? w - x : 16, ny = h - y < 16 ? h - y : 16;
                for (uint32_t j = 0; j < ny; j++) for (uint32_t k = 0; k < nx; k++) b[pat8[j][k]] = p[(y + j) * w + x + k];
            }
            return;
        }
        for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) gs_vram[a8(up.bp, up.bw, up.sx + x, up.sy + y)] = p[i++];
        return;
    case PSM_T4:
        if (!((up.sx & 31) | (up.sy & 15) | (w & 1))) {
            if (!pat_ok) pats();
            for (uint32_t y = 0; y < h; y += 16) for (uint32_t x = 0; x < w; x += 32) {
                uint8_t *b = gs_vram + (a4(up.bp, up.bw, up.sx + x, up.sy + y) >> 1);
                uint32_t nx = w - x < 32 ? w - x : 32, ny = h - y < 16 ? h - y : 16;
#ifdef __arm__
                if (nx == 32 && ny == 16) { t4_block(b, p + (y * w + x) / 2, w / 2); continue; }
#endif
                for (uint32_t j = 0; j < ny; j++) for (uint32_t k = 0; k < nx; k += 2) {
                    uint32_t v = p[((y + j) * w + x + k) >> 1], a = pat4[j][k], c = pat4[j][k + 1];
                    b[a >> 1] = (uint8_t)((b[a >> 1] & (0xF0 >> ((a & 1) * 4))) | ((v & 15) << ((a & 1) * 4)));
                    b[c >> 1] = (uint8_t)((b[c >> 1] & (0xF0 >> ((c & 1) * 4))) | ((v >> 4) << ((c & 1) * 4)));
                }
            }
            return;
        }
        for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++, i++) {
            uint32_t a = a4(up.bp, up.bw, up.sx + x, up.sy + y), v = (p[i >> 1] >> ((i & 1) * 4)) & 15;
            gs_vram[a >> 1] = (uint8_t)((gs_vram[a >> 1] & (0xF0 >> ((a & 1) * 4))) | (v << ((a & 1) * 4)));
        }
        return;
    }
    (void)n;
}
void (*gfx_drain)(void);
static uint64_t content(const uint8_t *p, uint32_t n)        /* hash64; data read in place is read for it only once */
{
    static struct { const uint8_t *p; uint32_t tok, n; uint64_t h; } c[64];
    if (p < gfx_src.p || p + n > gfx_src.p + gfx_src.n) return hash64(p, n);
    uint32_t i = (gfx_src.tok * 7 + (uint32_t)((uintptr_t)p >> 6)) & 63;
    if (c[i].tok != gfx_src.tok || c[i].p != p || c[i].n != n) { c[i].h = hash64(p, n); c[i].tok = gfx_src.tok; c[i].p = p; c[i].n = n; }
    return c[i].h;
}
static int upload_whole(const uint8_t *p, uint32_t n)
{
    uint32_t need = bytes_of(up.psm, up.w, up.h);
    if (up.x || up.y || up.nc || n < need || (up.psm != PSM_CT32 && up.psm != PSM_T8 && up.psm != PSM_T4)) return 0;
    if ((up.sx + up.w > 2048) || (up.sy + up.h > 2048) || (up.psm == PSM_CT32 && ((up.sx | up.w) & 7))) return 0;
    uint64_t hh = content(p, need);
    uint32_t id = (uint32_t)(hh ^ hh >> 32) ^ up.psm * 0x01000193u ^ up.w << 20 ^ up.h << 8;
    if (!id) id = 1;
    /* the same transfer as before to pages nobody wrote since: nothing to do, without going through the blocks */
    static struct { uint32_t to, at, size, id, gen; } last[256];
    uint32_t to = up.bp | up.bw << 14 | (uint32_t)up.psm << 20, at = up.sx | up.sy << 16, size = up.w | up.h << 16;
    uint32_t li = mix(mix(to, at), size) >> 24;
    uint32_t la = up.bp, lb = up.bp + block_span(up.bw, up.psm, up.sx + up.w, up.sy + up.h);
    int held = -1;                                           /* the same rectangle waits to be written */
    for (int i = 0; i < gs_lazy_n; i++) if (lazy[i].up.bp == up.bp && lazy[i].up.bw == up.bw && lazy[i].up.psm == up.psm && lazy[i].up.sx == up.sx && lazy[i].up.sy == up.sy && lazy[i].up.w == up.w && lazy[i].up.h == up.h) held = i;
    int place = p >= gfx_src.p && p + need <= gfx_src.p + gfx_src.n;
    if (held >= 0 && place && lazy[held].h == hh) { lazy[held].p = p; lazy[held].flip = gfx_stat.flips; }
    int seen = last[li].to == to && last[li].at == at && last[li].size == size && last[li].id == id;
    if (seen && last[li].gen == gs_range_gen(up.bp, up.bw, up.psm, up.sx + up.w, up.sy + up.h)) { gfx_stat.up_same++; gfx_stat.uploads++; up.on = 0; return 1; }
    n_part = 0;
    if (gs_lazy_n && (held < 0 || (up.sx | up.sy | up.w | up.h) & 31)) { lazy_range(la, lb); held = -1; }
    if (blk_mark(up.bp, up.bw, up.psm, up.sx, up.sy, up.w, up.h, id)) {
        last[li].to = to; last[li].at = at; last[li].size = size; last[li].id = id;
        last[li].gen = gs_range_gen(up.bp, up.bw, up.psm, up.sx + up.w, up.sy + up.h);
        gfx_stat.up_same++; gfx_stat.uploads++; up.on = 0;
        return 1;
    }
    if (place && need >= 65536 && !n_part && lb <= 0x4000 && (held >= 0 || gs_lazy_n < NLAZY) && !((up.sx | up.sy | up.w | up.h) & 31)) {
        if (held < 0) held = gs_lazy_n++; else gs_lazy_stat.dropped++;
        lazy[held] = (struct Lazy){p, need, la, lb, gfx_stat.flips, hh, up};
        touch(up.bp, up.bw, up.psm, up.sx + up.w, up.sy + up.h);
        upload_done();
        return 1;
    }
    if (held >= 0) { if (held != gs_lazy_n - 1) lazy[held] = lazy[gs_lazy_n - 1]; gs_lazy_n--; }   /* written over as a whole */
    write_whole(p);
    if (n_part < 256) for (int i = 0; i < n_part; i++) { uint64_t t = hash64(gs_vram + part[i] * 256u, 256); blk_id[part[i]] = (uint32_t)(t ^ t >> 32); }
    touch(up.bp, up.bw, up.psm, up.sx + up.w, up.sy + up.h);
    upload_done();
    return 1;
}
/* a transfer that comes in pieces is put together first: the fast ways above want it whole */
static struct { uint8_t *d; uint32_t n, need, cap; } gat;
static void upload_px(const uint8_t *p, uint32_t n);
static void upload(const uint8_t *p, uint32_t n)         /* image data */
{
    if (!up.on) return;
    if (!gat.n) {
        if (upload_whole(p, n)) return;
        uint32_t need = bytes_of(up.psm, up.w, up.h);
        if (up.x || up.y || up.nc || n >= need || need > (4u << 20) || (up.psm != PSM_CT32 && up.psm != PSM_T8 && up.psm != PSM_T4)) { upload_px(p, n); return; }
        if (gat.cap < need) {
            free(gat.d); gat.cap = need < (256u << 10) ? 256u << 10 : need;
            if (!(gat.d = malloc(gat.cap))) { gat.cap = 0; upload_px(p, n); return; }
        }
        gat.need = need;
    }
    uint32_t k = gat.need - gat.n < n ? gat.need - gat.n : n;
    memcpy(gat.d + gat.n, p, k); gat.n += k;
    if (gat.n < gat.need) return;
    gat.n = 0; gfx_stat.up_joined++;
    if (!upload_whole(gat.d, gat.need)) upload_px(gat.d, gat.need);
}
static void upload_cut(void)                             /* the game gives up a transfer: what came of it is written */
{
    uint32_t n = gat.n;
    gat.n = 0;
    if (n && up.on) upload_px(gat.d, n);
}
static void upload_px(const uint8_t *p, uint32_t n)
{
    if (!up.x && !up.y && !up.nc) { gs_sync(up.bp, up.bw, up.psm, up.sx + up.w, up.sy + up.h); gfx_stat.up_part++; blk_mark(up.bp, up.bw, up.psm, up.sx, up.sy, up.w, up.h, 0); touch(up.bp, up.bw, up.psm, up.sx + up.w, up.sy + up.h); }
    switch (up.psm) {
    case PSM_CT32: case PSM_Z32:
        for (; n >= 4 && up.on; n -= 4, p += 4) { uint32_t v; memcpy(&v, p, 4); up_px(v); }
        break;
    case PSM_CT24: case PSM_Z24:
        while (n && up.on) {
            up.carry[up.nc++] = *p++; n--;
            if (up.nc == 3) { up.nc = 0; up_px(up.carry[0] | up.carry[1] << 8 | (uint32_t)up.carry[2] << 16); }
        }
        break;
    case PSM_CT16: case PSM_CT16S: case PSM_Z16: case PSM_Z16S:
        for (; n >= 2 && up.on; n -= 2, p += 2) up_px((uint32_t)(p[0] | p[1] << 8));
        break;
    case PSM_T8: case PSM_T8H:
        for (; n && up.on; n--, p++) up_px(*p);
        break;
    default:
        for (; n && up.on; n--, p++) { up_px(*p & 15); if (up.on) up_px(*p >> 4); }
    }
}
static void trx_start(uint64_t dir)
{
    gsb_state_change(GS_TRXDIR);
    upload_cut();
    uint64_t b = gs_reg[GS_BITBLTBUF], pos = gs_reg[GS_TRXPOS], r = gs_reg[GS_TRXREG];
    uint32_t w = GS_F(r, 0, 12), h = GS_F(r, 32, 12);
    if ((dir & 3) == 0) {
        memset(&up, 0, sizeof up);
        up.bp = GS_F(b, 32, 14); up.bw = GS_F(b, 48, 6); up.psm = GS_F(b, 56, 6);
        up.sx = GS_F(pos, 32, 11); up.sy = GS_F(pos, 48, 11); up.w = w; up.h = h;
        up.on = w && h;
    } else if ((dir & 3) == 2) {
        uint32_t sbp = GS_F(b, 0, 14), sbw = GS_F(b, 16, 6), dbp = GS_F(b, 32, 14), dbw = GS_F(b, 48, 6);
        int sp = GS_F(b, 24, 6), dp = GS_F(b, 56, 6), dr = GS_F(pos, 59, 2);
        uint32_t sx = GS_F(pos, 0, 11), sy = GS_F(pos, 16, 11), dx = GS_F(pos, 32, 11), dy = GS_F(pos, 48, 11);
        gfx_stat.l2l++;
        if (gs_lazy_n) lazy_range(0, 0x4001);
        gsb_vram_needed(sbp, sbw, sp, sx, sy, w, h);
        for (uint32_t j = 0; j < h; j++)
            for (uint32_t i = 0; i < w; i++) {
                uint32_t x = dr & 2 ? w - 1 - i : i, y = dr & 1 ? h - 1 - j : j;
                gs_wr(dbp, dbw, dp, dx + x, dy + y, gs_rd(sbp, sbw, sp, sx + x, sy + y));
            }
        blk_mark(dbp, dbw, dp, dx, dy, w, h, 0); touch(dbp, dbw, dp, dx + w, dy + h);
        gsb_vram_changed(dbp, dbw, dp, dx, dy, w, h);
    } else if ((dir & 3) == 1) {
        if (gfx_stat.l2h++ < 8) LOG("GS: video memory read-back requested (%ux%u), not provided\n", w, h);
    }
}
static void vertex(uint32_t x, uint32_t y, uint32_t z, uint32_t f, int draw)
{
    int c = (gs_prim >> 9) & 1, type = gs_prim & 7;
    uint64_t of = gs_reg[GS_XYOFFSET_1 + c], q = gs_reg[GS_RGBAQ], st = gs_reg[GS_ST];
    static const uint8_t need[8] = {1, 2, 2, 3, 3, 3, 2, 9};
    GsVtx v;
    v.x = (int32_t)x - (int32_t)GS_F(of, 0, 16); v.y = (int32_t)y - (int32_t)GS_F(of, 32, 16); v.z = z; v.f = f;
    v.rgba = (uint32_t)q;
    uint32_t qb = (uint32_t)(q >> 32), sb = (uint32_t)st, tb = (uint32_t)(st >> 32);
    memcpy(&v.q, &qb, 4); memcpy(&v.s, &sb, 4); memcpy(&v.t, &tb, 4);
    v.u = GS_F(gs_reg[GS_UV], 0, 14); v.v = GS_F(gs_reg[GS_UV], 16, 14);
    gfx_stat.vtx++;
    if (type == 7) return;
    vq[nvq++] = v;
    if (nvq < need[type]) return;
    if (draw) {
        gfx_stat.prims[type]++;
        gsb_prim(type == 2 ? 1 : type == 4 || type == 5 ? 3 : type, vq, need[type]);
    }
    switch (type) {
    case 2: vq[0] = vq[1]; nvq = 1; break;
    case 4: vq[0] = vq[1]; vq[1] = vq[2]; nvq = 2; break;
    case 5: vq[1] = vq[2]; nvq = 2; break;
    default: nvq = 0;
    }
}
void gs_write(int r, uint64_t v)
{
    if (r >= 0x80) return;
#ifdef DJV_REGLOG
    if ((r == GS_XYOFFSET_1 || r == GS_XYOFFSET_2 || r == GS_FRAME_1 || r == GS_FRAME_2 || r == GS_ZBUF_2 || r == GS_BITBLTBUF || r == GS_ALPHA_1 || r==GS_ALPHA_2 || r==GS_TEST_1||r==GS_TEST_2) && hle_frame % 60 < 4 && gs_reg[r] != v) LOG("REG f%llu %02x %016llx\n", (unsigned long long)hle_frame, r, (unsigned long long)v);
#endif
    switch (r) {
    case GS_PRIM: gs_reg[r] = v; nvq = 0; update_prim(); return;
    case GS_PRMODECONT: case GS_PRMODE: gs_reg[r] = v; update_prim(); return;
    case GS_XYZF2: vertex(GS_F(v, 0, 16), GS_F(v, 16, 16), GS_F(v, 32, 24), (uint32_t)(v >> 56), 1); return;
    case GS_XYZF3: vertex(GS_F(v, 0, 16), GS_F(v, 16, 16), GS_F(v, 32, 24), (uint32_t)(v >> 56), 0); return;
    case GS_XYZ2: vertex(GS_F(v, 0, 16), GS_F(v, 16, 16), (uint32_t)(v >> 32), (uint32_t)(gs_reg[GS_FOG] >> 56), 1); return;
    case GS_XYZ3: vertex(GS_F(v, 0, 16), GS_F(v, 16, 16), (uint32_t)(v >> 32), (uint32_t)(gs_reg[GS_FOG] >> 56), 0); return;
    case GS_TEX0_1: case GS_TEX0_2: if (gs_reg[r] != v) { gsb_state_change(r); gs_reg[r] = v; } clut_load(v); return;
    case GS_TEX2_1: case GS_TEX2_2: {                       /* PSM and the CLUT fields of TEX0 */
        const uint64_t m = (0x3Full << 20) | (0x7FFFFFFull << 37);
        uint64_t *t = &gs_reg[GS_TEX0_1 + (r - GS_TEX2_1)];
        gsb_state_change(GS_TEX0_1 + (r - GS_TEX2_1));
        *t = (*t & ~m) | (v & m);
        clut_load(*t);
        return;
    }
    case GS_TRXDIR: gs_reg[r] = v; trx_start(v); return;
    case GS_HWREG: upload((const uint8_t *)&v, 8); return;
    case GS_SIGNAL: case GS_FINISH: return;                   /* CSR: set with the DMA start, hle_pack_gfx_dma */
    }
    if (gs_reg[r] != v) { gsb_state_change(r); gs_reg[r] = v; }
}

/* ------------------------------------------------------------------ GIF */
static struct Gif { uint32_t nloop, nreg, ri; int eop, flg, active, fresh; uint64_t regs; } gif[4];
static uint32_t gif_q;

/* Data that is no GIF data (a list torn or read at the wrong place) would set the GS's registers at random, and nothing
 * sets all of them right again: the picture would stay lost for good. What the game never writes is taken as the sign of it:
 * the rest of the packet is dropped (PATH1), or the path is closed until the next picture (PATH2, PATH3) */
static int now_path, torn, closed[4];
static const uint8_t *now_at;
static int bad_psm(uint32_t m) { return !(m <= 2 || m == 0x0A || m == 0x13 || m == 0x14 || m == 0x1B || m == 0x24 || m == 0x2C || (m >= 0x30 && m <= 0x32) || m == 0x3A); }
static int nonsense(int r, uint64_t v)
{
    switch (r) {
    case GS_TEX0_1: case GS_TEX0_2: return GS_F(v, 26, 4) > 10 || GS_F(v, 30, 4) > 10 || bad_psm(GS_F(v, 20, 6));
    case GS_FRAME_1: case GS_FRAME_2: return now_path == 1 || (v & 0xC0C0FE00u) || !GS_F(v, 16, 6) || bad_psm(GS_F(v, 24, 6));
    case GS_BITBLTBUF: return now_path == 1 || (v & 0xC0C0C000C0C0C000ull) || bad_psm(GS_F(v, 24, 6)) || bad_psm(GS_F(v, 56, 6));
    case GS_TRXREG: return now_path == 1 || (v & 0xFFFFF000FFFFF000ull);
    case GS_TRXDIR: return now_path == 1 || (v & 3) == 1;
    }
    return r > 0x62 || (now_path == 1 && r >= 0x18);
}
static void write_ad(int r, uint64_t v)
{
    if (torn) return;
    if (!nonsense(r, v)) { gs_write(r, v); return; }
    torn = 1;
    if (now_path > 1) closed[now_path] = 1;
    if (gfx_stat.torn++ < 40) {
        uint32_t w[8]; memcpy(w, now_at, 32);
        int in = gfx_src.p && now_at >= gfx_src.p && now_at < gfx_src.p + gfx_src.n;
        LOG("GS: nonsense from PATH%d: register %02x = %08x%08x; in a list %s %08x + %x at picture %u; it begins %08x %08x %08x %08x %08x %08x %08x %08x\n", now_path, r, (unsigned)(v >> 32), (unsigned)v,
            in ? "in place at" : "copied", in ? (unsigned)(gfx_src.p - hle_ram) : 0, gfx_src.n, gfx_stat.flips, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
    }
}
void gfx_flip(void)                                          /* between two pictures: nothing is under way */
{
    gfx_stat.flips++;
    for (int i = gs_lazy_n; i--;) if (gfx_stat.flips - lazy[i].flip > LAZY_AGE) lazy_write(i);
    for (int p = 1; p < 4; p++) {
        if (p > 1 && gif[p].active && !closed[p] && gfx_stat.cut++ < 20) LOG("GS: PATH%d ends a picture within a packet (%u left)\n", p, gif[p].nloop);
        gif[p].active = 0; closed[p] = 0;
    }
}
static void packed(int r, const uint64_t *d)
{
    uint64_t a = d[0], b = d[1];
    switch (r) {
    case 0: gs_write(GS_PRIM, a & 0x7FF); break;
    case 1: gs_write(GS_RGBAQ, (a & 0xFF) | ((a >> 24) & 0xFF00) | ((b & 0xFF) << 16) | (((b >> 32) & 0xFF) << 24) | (uint64_t)gif_q << 32); break;
    case 2: gs_write(GS_ST, a); gif_q = (uint32_t)b; break;
    case 3: gs_write(GS_UV, (a & 0x3FFF) | (((a >> 32) & 0x3FFF) << 16)); break;
    case 4: gs_write((b >> 47) & 1 ? GS_XYZF3 : GS_XYZF2, (a & 0xFFFF) | (((a >> 32) & 0xFFFF) << 16) | (((b >> 4) & 0xFFFFFF) << 32) | (((b >> 36) & 0xFF) << 56)); break;
    case 5: gs_write((b >> 47) & 1 ? GS_XYZ3 : GS_XYZ2, (a & 0xFFFF) | (((a >> 32) & 0xFFFF) << 16) | (b << 32)); break;
    case 10: gs_write(GS_FOG, ((b >> 36) & 0xFF) << 56); break;
    case 14: write_ad((int)(b & 0x7F), a); break;
    case 15: break;
    default: gs_write(r, a);
    }
}
static inline __attribute__((always_inline)) int gif_tag(struct Gif *g, const uint8_t *p)      /* returns 1: an empty last one */
{
    uint32_t w[4];
    memcpy(w, p, 16);
    g->nloop = w[0] & 0x7FFF; g->eop = (w[0] >> 15) & 1; g->flg = (int)(w[1] >> 26) & 3;
    g->nreg = w[1] >> 28; if (!g->nreg) g->nreg = 16;
    g->regs = w[2] | (uint64_t)w[3] << 32; g->ri = 0;
    gif_q = 0x3F800000;
    if (!g->nloop) return g->eop;
    if ((w[1] >> 14 & 1) && g->flg == 0) {
        uint32_t prim = (w[1] >> 15) & 0x7FF;
        if (gs_reg[GS_PRIM] == prim) nvq = 0; else gs_write(GS_PRIM, prim);
    }
    g->active = 1; g->fresh = 1;
    return 0;
}
/* one quadword; returns 1 when a packet (EOP) ended */
static int gif_qw(struct Gif *g, const uint8_t *p)
{
    uint64_t d[2];
    if (!g->active) return gif_tag(g, p);
    memcpy(d, p, 16);
    g->fresh = 0;
    if (g->flg == 0) {
        packed((int)(g->regs >> (4 * g->ri)) & 15, d);
        if (++g->ri == g->nreg) { g->ri = 0; g->nloop--; }
    } else if (g->flg == 1) {
        for (int i = 0; i < 2 && g->nloop; i++) {
            int r = (int)(g->regs >> (4 * g->ri)) & 15;
            if (r < 14) gs_write(r, d[i]);
            if (++g->ri == g->nreg) { g->ri = 0; g->nloop--; }
        }
    } else {
        upload(p, 16);
        g->nloop--;
    }
    if (g->nloop) return 0;
    g->active = 0;
    return g->eop;
}
/* (ST, RGBAQ, XYZF2) x n in one piece: to the back-end directly. Returns the quadwords used */
static uint32_t fast412(struct Gif *g, const uint8_t *p, uint32_t qwc)
{
    if ((g->nreg == 1 && (g->regs & 15) == 4) || (g->nreg == 3 && (g->regs & 0xFFF) == 0x444)) {      /* positions only (shadows) */
        uint32_t n = g->nloop * g->nreg;
        if (n > qwc || !g->fresh || nvq || !gsb_verts4(p, n)) return 0;
        gfx_stat.vtx += n;
        g->nloop = 0; g->active = 0;
        return n;
    }
    uint32_t k = g->nreg == 3 && (g->regs & 0xFFF) == 0x412 ? 1 : g->nreg == 9 && (g->regs & 0xFFFFFFFFFull) == 0x412412412ull ? 3 : 0;
    if (!k) return 0;
    uint32_t n = g->nloop * k;
    if (n * 3 > qwc || !g->fresh) return 0;                 /* in pieces: a strip goes on across them, the slow way does it */
    if (!gsb_verts412(p, n)) return 0;
    gfx_stat.vtx += n;
    g->nloop = 0; g->active = 0; nvq = 0;
    return n * 3;
}
void gfx_gif(int path, const uint8_t *data, uint32_t qwc)
{
    struct Gif *g = &gif[path];
    if (closed[path]) return;
    now_path = path; now_at = data; torn = 0;
    while (qwc) {
        if (torn) { g->active = 0; return; }
        if (g->active && g->flg >= 2) {                      /* image data in one piece */
            uint32_t n = g->nloop < qwc ? g->nloop : qwc;
            upload(data, n * 16);
            data += n * 16; qwc -= n; g->nloop -= n;
            if (!g->nloop) g->active = 0;
            continue;
        }
        if (g->active && !g->ri && g->flg == 0 && qwc >= 3) {
            uint32_t n = fast412(g, data, qwc);
            if (n) { data += n * 16; qwc -= n; continue; }
        }
        gif_qw(g, data);
        data += 16; qwc--;
    }
}
/* where the packets go: at once to the GS, or (the Vita) to the thread that is the GS */
void (*gif_out)(int path, const uint8_t *d, uint32_t qwc) = gfx_gif;
void (*gif_kick)(const uint8_t *a, uint32_t na, const uint8_t *b, uint32_t nb);
void gfx_kick_run(const uint8_t *d, uint32_t qwc) { gif[1].active = 0; gfx_gif(1, d, qwc); }
void geo_draw(const GeoB *b, int flagged, const uint8_t *d)      /* a batch transformed by geo.c */
{
    const GeoHead *h = (const GeoHead *)d;
    const uint8_t *f = d + sizeof *h;
    const uint32_t *t = h->tag[2], *u = h->tag[3];
    uint32_t prim = (t[1] >> 15) & 0x7FF, pl = (u[1] >> 15) & 0x7FF;
    gif[1].active = 0;
    if ((t[1] >> 14 & 1) && (u[1] >> 14 & 1) && (prim & 7) == 4 && pl == prim - 1 && (prim & 8) && !(prim & 0x100)) {
        gfx_gif(1, d, 2);
        if (gs_reg[GS_PRIM] == prim) nvq = 0; else gs_write(GS_PRIM, prim);
        if (gsb_geo(b, flagged == 1 || flagged == 2 ? f : NULL, (const GeoV *)(f + GEO_FLAGS(b)), h->extra[0])) { gfx_stat.vtx += b->nv; return; }
    }
    static uint32_t p[(1024 * 3 + 256) * 4];
    gfx_kick_run((const uint8_t *)p, geo_packet(b, flagged, d, p));
}
static uint32_t kick_len(uint32_t addr)                      /* quadwords of a packet in VU1 memory; 0 = no end */
{
    for (uint32_t n = 0; n < 1024;) {
        uint32_t w[2], nl, nr;
        memcpy(w, vu1_mem + ((addr + n) & 0x3FF) * 16, 8);
        nl = w[0] & 0x7FFF; nr = w[1] >> 28; if (!nr) nr = 16;
        n += 1 + (w[1] >> 27 & 1 ? nl : w[1] >> 26 & 1 ? (nl * nr + 1) / 2 : nl * nr);
        if (w[0] & 0x8000) return n <= 1024 ? n : 0;
    }
    return 0;
}
int gfx_kick_off;
void gfx_xgkick(uint32_t addr)
{
    struct Gif *g = &gif[1];
    if (gfx_kick_off) return;
    gfx_stat.xgk++;
    if (gif_kick) {
        uint32_t n = kick_len(addr), k = 0x400 - addr;
        if (n) { if (k > n) k = n; gif_kick(vu1_mem + addr * 16, k, vu1_mem, n - k); return; }
        if (gfx_stat.bad++ < 20) LOG("GFX: XGKICK at %03x has no end\n", addr);
        return;
    }
    now_path = 1; now_at = vu1_mem + addr * 16; torn = 0;   /* only here: with gif_kick this is not the GS's thread */
    g->active = 0;
    for (int n = 0; n < 1024; n++) {
        if (torn) { g->active = 0; return; }
        if (g->active && !g->ri && g->flg == 0) {
            uint32_t a = (addr + n) & 0x3FF, u = fast412(g, vu1_mem + a * 16, 0x400 - a);
            if (u) { n += (int)u - 1; if (!g->active && g->eop) return; continue; }
        }
        const uint8_t *q = vu1_mem + ((addr + n) & 0x3FF) * 16;
        int e = g->active ? gif_qw(g, q) : gif_tag(g, q);
        if (e && !g->active) return;
    }
    if (gfx_stat.bad++ < 20) LOG("GFX: XGKICK at %03x has no end\n", addr);
}

/* ------------------------------------------------------------------ VIF1 */
int gfx_path3_mask;
static struct { uint32_t cl, wl, mode, mask, row[4], col[4], base, ofst, tops, itops; int dbf; } vif = {.cl = 1, .wl = 1};
static uint32_t *pend; static uint32_t npend, cpend;

static void unpack(uint32_t cmd, uint32_t num, uint32_t imm, const uint32_t *w);
/* a batch's vertices are not brought to VU1's memory until it is known that its program really runs */
static struct { const uint32_t *w; uint32_t cmd, num, imm; } late;
extern void (*geo_check)(int, const uint32_t *, uint32_t, uint32_t);
static void unpack_late(void) { if (late.w) { const uint32_t *w = late.w; late.w = NULL; unpack(late.cmd, late.num, late.imm, w); } }
static int start_batch(uint32_t pc)
{
    int img = vu1_image(pc);
    if (img != 0 && img != 1) return 0;
    if (geo_check) { geo_check(img, late.w, late.num ? late.num : 256, vif.tops); return 0; }
    return geo_batch(img, late.w, late.num ? late.num : 256, vif.tops);
}
void (*geo_check)(int img, const uint32_t *w, uint32_t n, uint32_t tops);
static void start(uint32_t pc)
{
    int done = late.w && start_batch(pc);
    if (done) late.w = NULL; else unpack_late();
    vu1.top = vif.tops; vu1.itop = vif.itops;
    if (vif.dbf) { vif.tops = vif.base; vif.dbf = 0; } else { vif.tops = vif.base + vif.ofst; vif.dbf = 1; }
    vif.tops &= 0x3FF;
    gfx_stat.mscal++;
    if (!done) vu1_exec(pc);
}
static uint32_t unpack_words(uint32_t cmd, uint32_t num)
{
    uint32_t vn = (cmd >> 2) & 3, vl = cmd & 3, n = num ? num : 256, wl = vif.wl ? vif.wl : 256;
    if (wl > vif.cl) n = vif.cl * (n / wl) + ((n % wl) < vif.cl ? n % wl : vif.cl);
    return (((32u >> vl) * (vn + 1) * n + 31) / 32);
}
static void unpack(uint32_t cmd, uint32_t num, uint32_t imm, const uint32_t *w)
{
    uint32_t vn = (cmd >> 2) & 3, vl = cmd & 3, addr = imm & 0x3FF, n = num ? num : 256, wl = vif.wl ? vif.wl : 256;
    int usn = (imm >> 14) & 1, msk = (cmd >> 4) & 1;
    const uint8_t *p = (const uint8_t *)w;
    if (imm & 0x8000) {
        if (vu1_skip) return;                                /* vertices for a program that will not run */
        addr += vif.tops;
    }
    if ((cmd & 0x1F) == 0x0C && !vif.mode && vif.cl == vif.wl && (addr & 0x3FF) + n <= 0x400) {   /* V4-32, contiguous */
#ifdef __arm__
        uint32_t *o = (uint32_t *)(vu1_mem + (addr & 0x3FF) * 16);
        for (; n >= 2; n -= 2, w += 8, o += 8) {             /* the lists come from memory outside the caches */
            __builtin_prefetch((const uint8_t *)w + 320);
            uint32x4_t a = vld1q_u32(w), b = vld1q_u32(w + 4);
            vst1q_u32(o, a); vst1q_u32(o + 4, b);
        }
        if (n) vst1q_u32(o, vld1q_u32(w));
#else
        memcpy(vu1_mem + (addr & 0x3FF) * 16, w, n * 16);
#endif
        return;
    }
    uint32_t es = vl == 3 && vn == 3 ? 2 : (4u >> vl) * (vn + 1), cyc = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t d[4] = {0, 0, 0, 0};
        if (wl <= vif.cl || cyc < vif.cl) {
            if (vl == 3) {
                uint32_t c = (uint32_t)(p[0] | p[1] << 8);
                d[0] = (c & 31) << 3; d[1] = ((c >> 5) & 31) << 3; d[2] = ((c >> 10) & 31) << 3; d[3] = (c >> 15) << 7;
            } else {
                for (uint32_t k = 0; k <= vn; k++) {
                    if (vl == 0) memcpy(&d[k], p + 4 * k, 4);
                    else if (vl == 1) d[k] = usn ? (uint32_t)(p[2 * k] | p[2 * k + 1] << 8) : (uint32_t)(int16_t)(p[2 * k] | p[2 * k + 1] << 8);
                    else d[k] = usn ? p[k] : (uint32_t)(int8_t)p[k];
                }
                if (vn == 0) d[1] = d[2] = d[3] = d[0];
                else if (vn == 1) { d[2] = d[0]; d[3] = d[1]; }
                else if (vn == 2 && vl == 0 && i + 1 < n) memcpy(&d[3], p + 12, 4);
            }
            p += es;
        }
        uint32_t *o = (uint32_t *)(vu1_mem + (addr & 0x3FF) * 16), cy = cyc > 3 ? 3 : cyc;
        for (int k = 0; k < 4; k++) {
            uint32_t m = msk ? (vif.mask >> (cy * 8 + k * 2)) & 3 : 0;
            if (wl > vif.cl && cyc >= vif.cl && !m) m = 0;
            if (m == 0) {
                uint32_t v = d[k];
                if (vl != 3 || vn != 3) {
                    if (vif.mode == 1) v += vif.row[k];
                    else if (vif.mode == 2) v = vif.row[k] += v;
                }
                o[k] = v;
            } else if (m == 1) o[k] = vif.row[k];
            else if (m == 2) o[k] = vif.col[cy];
        }
        addr++;
        if (++cyc >= wl) { cyc = 0; if (vif.cl > wl) addr += vif.cl - wl; }
    }
}
static uint32_t direct;                                      /* quadwords of a running DIRECT */
static inline uint32_t vif_len(uint32_t c)                   /* the words after a VIF code */
{
    uint32_t cmd = (c >> 24) & 0x7F, num = (c >> 16) & 0xFF;
    switch (cmd) {
    case 0x20: return 1;
    case 0x30: case 0x31: return 4;
    case 0x4A: return (num ? num : 256) * 2;
    }
    return cmd >= 0x60 ? unpack_words(cmd, num) : 0;
}
static uint32_t vif_run(const uint32_t *w, uint32_t n)        /* returns the words used */
{
    uint32_t i = 0;
    while (i < n) {
        if (direct) {                                        /* DIRECT data in pieces */
            uint32_t k = (n - i) / 4;
            if (k > direct) k = direct;
            if (!k) { unpack_late(); return i; }
            gif_out(2, (const uint8_t *)(w + i), k);
            i += k * 4; direct -= k;
            continue;
        }
        uint32_t c = w[i], cmd = (c >> 24) & 0x7F, num = (c >> 16) & 0xFF, imm = c & 0xFFFF, len = vif_len(c);
        if (i + 1 + len > n) { unpack_late(); return i; }                       /* the rest comes with the next transfer */
        const uint32_t *d = w + i + 1;
        i += 1 + len;
        gfx_stat.vif[cmd]++;
        if (late.w && cmd >= 0x20) unpack_late();
        switch (cmd) {
        case 0x00: case 0x07: case 0x10: case 0x11: case 0x13: break;    /* NOP MARK FLUSHE FLUSH FLUSHA: all is done */
        case 0x01: vif.cl = imm & 0xFF; vif.wl = imm >> 8; break;
        case 0x02: vif.ofst = imm & 0x3FF; vif.dbf = 0; vif.tops = vif.base; break;
        case 0x03: vif.base = imm & 0x3FF; break;
        case 0x04: vif.itops = imm & 0x3FF; break;
        case 0x05: vif.mode = imm & 3; break;
        case 0x06: gfx_path3_mask = (imm >> 15) & 1; break;
        case 0x14: case 0x15: start(imm); break;
        case 0x17: start(vu1.pc); break;
        case 0x20: vif.mask = d[0]; break;
        case 0x30: memcpy(vif.row, d, 16); break;
        case 0x31: memcpy(vif.col, d, 16); break;
        case 0x4A: {
            uint32_t a = (imm * 8) & 0x3FFF, b = len * 4;
            if (a + b > 0x4000) b = 0x4000 - a;
            if (memcmp(vu1_code + a, d, b)) { memcpy(vu1_code + a, d, b); vu1_code_gen++; }
            break;
        }
        case 0x50: case 0x51: direct = imm ? imm : 65536; break;
        default:
            if (cmd == 0x6C && (imm & 0x8000) && !vu1_skip && !vif.mode && vif.cl == vif.wl && d >= (const uint32_t *)geo_src.p && w + i <= (const uint32_t *)(geo_src.p + geo_src.n) &&
                !(imm & 0x3FF)) { late.w = d; late.cmd = cmd; late.num = num; late.imm = imm; }
            else if (cmd >= 0x60) unpack(cmd, num, imm, d);
            else if (gfx_stat.bad++ < 20) LOG("GFX: unknown VIF code %08x\n", c);
        }
    }
    unpack_late();
    return i;
}
void gfx_vif1(const uint32_t *w, uint32_t n)
{
    while (npend && n) {                                     /* a code cut by the end of a transfer: only what it lacks */
        uint32_t need = direct ? 4 : 1 + vif_len(pend[0]), k = need > npend ? need - npend : 0;
        if (k > n) k = n;
        if (npend + k > cpend) { cpend = (npend + k) * 2; pend = realloc(pend, cpend * 4); }
        memcpy(pend + npend, w, k * 4);
        npend += k; w += k; n -= k;
        if (npend < need) return;
        uint32_t u = vif_run(pend, npend);
        npend -= u;
        if (npend) memmove(pend, pend + u, npend * 4);
    }
    if (!n) return;
    uint32_t u = vif_run(w, n);
    w += u; n -= u;
    if (!n) return;
    if (n > cpend) { cpend = n * 2; pend = realloc(pend, cpend * 4); }
    memcpy(pend, w, n * 4);
    npend = n;
}

/* ------------------------------------------------------------------ DMA (called by the core, hle_mmio.c) */
static struct P3 { uint8_t *d; uint32_t n, cap; } p3;        /* PATH3 data held while VIF1 masks the path */
static void p3_run(void)
{
    if (!p3.n) return;
    uint32_t n = p3.n; p3.n = 0;
    gif_out(3, p3.d, n);
}
void gfx_run_list(int ch, const uint8_t *p, uint32_t bytes)
{
    uint32_t qwc = bytes / 16;
    if (ch == 1) { gfx_vif1((const uint32_t *)p, bytes / 4); if (!gfx_path3_mask) p3_run(); return; }
    if (!gfx_path3_mask) { gif_out(3, p, qwc); return; }
    if (p3.n + qwc > p3.cap) { p3.cap = (p3.n + qwc) * 2; p3.d = realloc(p3.d, p3.cap * 16); }
    memcpy(p3.d + p3.n * 16, p, qwc * 16);
    p3.n += qwc;
}
void (*gfx_sink)(int ch, const uint8_t *p, uint32_t bytes) = gfx_run_list;
static void feed(int ch, const uint8_t *p, uint32_t qwc) { if (p && qwc) gfx_sink(ch, p, qwc * 16); }
void hle_pack_gfx_dma(int ch, uint32_t chcr, uint32_t *madr, uint32_t qwc, uint32_t *tadr)
{
    extern uint8_t *hle_dma_qw(uint32_t addr);
    hle_gs_csr |= 3;                                          /* SIGNAL / FINISH: the lists count as drawn at once */
    if (qwc) feed(ch, hle_dma_qw(*madr), qwc);
    *madr += qwc * 16;
    if (((chcr >> 2) & 3) != 1) return;
    if (qwc && ((chcr >> 28) & 7) == 0) return;               /* the tag already read was refe */
    if (qwc && ((chcr >> 28) & 7) == 7) return;
    uint32_t t = *tadr, stk[2]; int sp = 0;
    for (int guard = 0; guard < 200000; guard++) {
        uint8_t *tp = hle_dma_qw(t);
        if (!tp) break;
        uint32_t tag[4], n, a, data; int end = 0;
        memcpy(tag, tp, 16);
        n = tag[0] & 0xFFFF; a = tag[1];
        switch ((tag[0] >> 28) & 7) {
        case 0: data = a; end = 1; t += 16; break;
        case 1: data = t + 16; t = data + 16 * n; break;
        case 2: data = t + 16; t = a; break;
        case 3: case 4: data = a; t += 16; break;
        case 5: data = t + 16; if (sp < 2) stk[sp++] = data + 16 * n; t = a; break;
        case 6: data = t + 16; if (sp) t = stk[--sp]; else end = 1; break;
        default: data = t + 16; end = 1;
        }
        if ((chcr & 0x40) && ch == 1) gfx_sink(1, (const uint8_t *)(tag + 2), 8);
        if (n) feed(ch, hle_dma_qw(data), n);
        *madr = data + 16 * n;
        if (end || ((tag[0] >> 31) && (chcr & 0x80))) break;
    }
    *tadr = t;
}
void hle_pack_vif1_fifo(const uint32_t *w) { gfx_sink(1, (const uint8_t *)w, 16); }

void vu1_report(void);
void gfx_report(void)
{
    LOG("GFX: %u large uploads saved, %u written late, %u stale\n", gs_lazy_stat.dropped, gs_lazy_stat.written, gs_lazy_stat.stale);
    vu1_report();
#ifdef VU_MEMCHECK
    extern uint64_t vu_mem_out;
    LOG("GFX: %llu VU1 accesses outside the data memory\n", (unsigned long long)vu_mem_out);
#endif
    LOG("GFX: %llu VU1 programs (%llu instructions), %llu XGKICK, %llu vertices, %llu uploads (%llu px), %llu local copies, "
        "%llu read-backs, %llu problems, %u torn, %u cut\n", (unsigned long long)gfx_stat.mscal, (unsigned long long)vu1.instrs,
        (unsigned long long)gfx_stat.xgk, (unsigned long long)gfx_stat.vtx, (unsigned long long)gfx_stat.uploads,
        (unsigned long long)gfx_stat.upload_px, (unsigned long long)gfx_stat.l2l, (unsigned long long)gfx_stat.l2h,
        (unsigned long long)gfx_stat.bad, gfx_stat.torn, gfx_stat.cut);
    LOG("GFX: %llu uploads unchanged, %llu joined, %llu pixel by pixel\n", (unsigned long long)gfx_stat.up_same, (unsigned long long)gfx_stat.up_joined, (unsigned long long)gfx_stat.up_part);
    LOG("GFX: primitives by type:");
    for (int i = 0; i < 8; i++) LOG(" %llu", (unsigned long long)gfx_stat.prims[i]);
    LOG("\nGFX: VIF codes:");
    for (int i = 0; i < 128; i++) if (gfx_stat.vif[i]) LOG(" %02x:%llu", i, (unsigned long long)gfx_stat.vif[i]);
    LOG("\n");
}

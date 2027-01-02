#define _GNU_SOURCE
/* gs_soft.c - host back-end: draws into the exact GS video memory, slow and simple; the reference pictures. */
#include "hle.h"
#include "geo.h"
extern void (*geo_check)(int, const uint32_t *, uint32_t, uint32_t);
#include "ps2gfx.h"
#include <math.h>
#include <stdlib.h>
#include <fenv.h>

static struct Ctx {
    uint32_t fbp, fbw, fbm, zbp; int fpsm, zpsm, zmsk, ztst, zte;
    int sx0, sx1, sy0, sy1;
    uint32_t test; uint64_t alpha, texa, tex0, clamp;
    int tme, fge, abe, iip, fst, linmag, linmin, tpsm, tw, th, tcc, tfx, cpsm, csa;
    uint32_t tbp, tbw, fogcol; float lodk; int lcm, lodl;
} g;

static void setup(void)
{
    uint32_t p = gs_prim; int c = (p >> 9) & 1;
    uint64_t f = gs_reg[GS_FRAME_1 + c], z = gs_reg[GS_ZBUF_1 + c], s = gs_reg[GS_SCISSOR_1 + c], t1 = gs_reg[GS_TEX1_1 + c];
    g.fbp = GS_F(f, 0, 9) * 32; g.fbw = GS_F(f, 16, 6); g.fpsm = GS_F(f, 24, 6); g.fbm = (uint32_t)(f >> 32);
    g.zbp = GS_F(z, 0, 9) * 32; g.zpsm = GS_F(z, 24, 4) | 0x30; g.zmsk = (z >> 32) & 1;
    g.sx0 = GS_F(s, 0, 11); g.sx1 = GS_F(s, 16, 11); g.sy0 = GS_F(s, 32, 11); g.sy1 = GS_F(s, 48, 11);
    g.test = (uint32_t)gs_reg[GS_TEST_1 + c]; g.zte = (g.test >> 16) & 1; g.ztst = (g.test >> 17) & 3;
    g.alpha = gs_reg[GS_ALPHA_1 + c]; g.texa = gs_reg[GS_TEXA]; g.tex0 = gs_reg[GS_TEX0_1 + c]; g.clamp = gs_reg[GS_CLAMP_1 + c];
    g.iip = (p >> 3) & 1; g.tme = (p >> 4) & 1; g.fge = (p >> 5) & 1; g.abe = (p >> 6) & 1; g.fst = (p >> 8) & 1;
    g.tbp = GS_F(g.tex0, 0, 14); g.tbw = GS_F(g.tex0, 14, 6); g.tpsm = GS_F(g.tex0, 20, 6);
    g.tw = GS_F(g.tex0, 26, 4); g.th = GS_F(g.tex0, 30, 4); g.tcc = (g.tex0 >> 34) & 1; g.tfx = GS_F(g.tex0, 35, 2);
    g.cpsm = GS_F(g.tex0, 51, 4); g.csa = GS_F(g.tex0, 56, 5);
    if (g.tw > 10) g.tw = 10;
    if (g.th > 10) g.th = 10;
    g.linmag = (t1 >> 5) & 1; int mn = GS_F(t1, 6, 3); g.linmin = mn == 1 || mn >= 4;
    g.lcm = t1 & 1; g.lodl = GS_F(t1, 19, 2); g.lodk = (float)((int32_t)(GS_F(t1, 32, 12) << 20) >> 20) / 16.f;
    g.fogcol = (uint32_t)gs_reg[GS_FOGCOL];
}
static inline int wrap(int v, int size, int mode, int mn, int mx)
{
    switch (mode) {
    case 0: return v & (size - 1);
    case 1: return v < 0 ? 0 : v >= size ? size - 1 : v;
    case 2: return v < mn ? mn : v > mx ? mx : v;
    default: return (v & mn) | mx;
    }
}
static uint32_t texel(int u, int v)
{
    u = wrap(u, 1 << g.tw, GS_F(g.clamp, 0, 2), GS_F(g.clamp, 4, 10), GS_F(g.clamp, 14, 10));
    v = wrap(v, 1 << g.th, GS_F(g.clamp, 2, 2), GS_F(g.clamp, 24, 10), GS_F(g.clamp, 34, 10));
    uint32_t c = gs_rd(g.tbp, g.tbw, g.tpsm, u, v);
    switch (g.tpsm) {
    case PSM_CT32: case PSM_Z32: return c;
    case PSM_CT24: case PSM_Z24: return c | (((g.texa >> 15) & 1) && !c ? 0 : GS_F(g.texa, 0, 8) << 24);
    case PSM_CT16: case PSM_CT16S: case PSM_Z16: case PSM_Z16S: return gs_expand16(c, g.texa);
    }
    if (g.tpsm != PSM_T8 && g.tpsm != PSM_T8H) c = (c & 15) + g.csa * 16;
    if (g.cpsm == PSM_CT32 || g.cpsm == PSM_CT24) return gs_clut[c & 255];
    return gs_expand16(c >> 8 ? gs_clut[c & 255] >> 16 : gs_clut[c & 255] & 0xFFFF, g.texa);
}
static uint32_t sample(float fu, float fv, float lod)       /* texel coordinates */
{
    int lin = lod > 0 ? g.linmin : g.linmag;
    if (!lin) return texel((int)floorf(fu), (int)floorf(fv));
    fu -= .5f; fv -= .5f;
    int u = (int)floorf(fu), v = (int)floorf(fv), a = (int)((fu - u) * 16), b = (int)((fv - v) * 16);
    uint32_t t[4] = {texel(u, v), texel(u + 1, v), texel(u, v + 1), texel(u + 1, v + 1)}, r = 0;
    for (int k = 0; k < 32; k += 8) {
        int c = ((int)((t[0] >> k) & 255) * (16 - a) * (16 - b) + (int)((t[1] >> k) & 255) * a * (16 - b) +
                 (int)((t[2] >> k) & 255) * (16 - a) * b + (int)((t[3] >> k) & 255) * a * b) >> 8;
        r |= (uint32_t)c << k;
    }
    return r;
}
static inline int cl8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
static void pixel(int x, int y, uint32_t z, const int *vc, float s, float t, float q, int fog)
{
    if (x < g.sx0 || x > g.sx1 || y < g.sy0 || y > g.sy1) return;
    int C[4] = {vc[0], vc[1], vc[2], vc[3]};
    if (g.tme) {
        float u, v, lod = g.lodk;
        if (g.fst) { u = s; v = t; }
        else {
            float iq = q != 0 ? 1.f / q : 0;
            u = s * iq * (1 << g.tw); v = t * iq * (1 << g.th);
            if (!g.lcm) lod = (q != 0 ? log2f(fabsf(iq)) : 0) * (1 << g.lodl) + g.lodk;
        }
        if (!(fabsf(u) < 1e6f)) u = 0;
        if (!(fabsf(v) < 1e6f)) v = 0;
        uint32_t c = sample(u, v, lod);
        int T[4] = {c & 255, (c >> 8) & 255, (c >> 16) & 255, (int)(c >> 24)}, A = C[3];
        switch (g.tfx) {
        case 0: for (int i = 0; i < 3; i++) C[i] = cl8(T[i] * C[i] >> 7); if (g.tcc) C[3] = cl8(T[3] * A >> 7); break;
        case 1: for (int i = 0; i < 3; i++) C[i] = T[i]; if (g.tcc) C[3] = T[3]; break;
        case 2: for (int i = 0; i < 3; i++) C[i] = cl8((T[i] * C[i] >> 7) + A); if (g.tcc) C[3] = cl8(T[3] + A); break;
        default: for (int i = 0; i < 3; i++) C[i] = cl8((T[i] * C[i] >> 7) + A); if (g.tcc) C[3] = T[3];
        }
    }
    if (g.fge) for (int i = 0; i < 3; i++) C[i] = (C[i] * fog + (int)((g.fogcol >> (8 * i)) & 255) * (255 - fog)) >> 8;
    int wf = 1, wz = !g.zmsk, rgbonly = 0;
    if (g.test & 1) {
        int ref = GS_F(g.test, 4, 8), a = C[3], ok = 1;
        switch ((g.test >> 1) & 7) {
        case 0: ok = 0; break; case 1: ok = 1; break; case 2: ok = a < ref; break; case 3: ok = a <= ref; break;
        case 4: ok = a == ref; break; case 5: ok = a >= ref; break; case 6: ok = a > ref; break; case 7: ok = a != ref; break;
        }
        if (!ok) switch ((g.test >> 12) & 3) {
        case 0: return;
        case 1: wz = 0; break;
        case 2: wf = 0; break;
        default: wz = 0; rgbonly = 1;
        }
    }
    uint32_t d = gs_rd(g.fbp, g.fbw, g.fpsm, x, y);
    int d16 = (g.fpsm & 15) == 2 || (g.fpsm & 15) == 10, d24 = (g.fpsm & 15) == 1;
    if ((g.test >> 14) & 1) {
        int da = d16 ? (d >> 15) & 1 : d24 ? -1 : (int)(d >> 31);
        if (da >= 0 && da != (int)((g.test >> 15) & 1)) return;
    }
    if (g.zte) {
        if (g.ztst == 0) return;
        if ((g.zpsm & 15) == 1) { if (z > 0xFFFFFF) z = 0xFFFFFF; } else if ((g.zpsm & 15) == 2 || (g.zpsm & 15) == 10) { if (z > 0xFFFF) z = 0xFFFF; }
        if (g.ztst >= 2) {
            uint32_t o = gs_rd(g.zbp, g.fbw, g.zpsm, x, y);
            if (g.ztst == 2 ? z < o : z <= o) return;
        }
        if (wz) gs_wr(g.zbp, g.fbw, g.zpsm, x, y, z);
    }
    if (!wf) return;
    uint32_t dc = d16 ? gs_expand16(d, 0x8000000000ull | 0) : d;
    if (d24) dc = (dc & 0xFFFFFF) | 0x80000000u;
    int As = C[3];
    if (g.abe && !((gs_reg[GS_PABE] & 1) && !(As & 0x80))) {
        int a = GS_F(g.alpha, 0, 2), b = GS_F(g.alpha, 2, 2), cc = GS_F(g.alpha, 4, 2), dd = GS_F(g.alpha, 6, 2);
        int k = cc == 0 ? As : cc == 1 ? (int)(dc >> 24) : (int)GS_F(g.alpha, 32, 8);
        for (int i = 0; i < 3; i++) {
            int D = (dc >> (8 * i)) & 255, S = C[i];
#define SEL(v) ((v) == 0 ? S : (v) == 1 ? D : 0)
            int r = (((SEL(a) - SEL(b)) * k) >> 7) + SEL(dd);
            C[i] = (gs_reg[GS_COLCLAMP] & 1) ? cl8(r) : r & 255;
        }
    }
    int fba = gs_reg[GS_FBA_1 + ((gs_prim >> 9) & 1)] & 1;
    uint32_t o = (uint32_t)C[0] | (uint32_t)C[1] << 8 | (uint32_t)C[2] << 16 | (uint32_t)(C[3] | (fba ? 0x80 : 0)) << 24, m = g.fbm;
    if (rgbonly) m |= 0xFF000000u;
    if (d16) {
        o = ((o >> 3) & 0x1F) | ((o >> 6) & 0x3E0) | ((o >> 9) & 0x7C00) | ((o >> 16) & 0x8000);
        m = ((m >> 3) & 0x1F) | ((m >> 6) & 0x3E0) | ((m >> 9) & 0x7C00) | ((m >> 16) & 0x8000);
    }
    gs_wr(g.fbp, g.fbw, g.fpsm, x, y, (o & ~m) | (d & m));
}
static uint64_t n_px;
int gsb_off;                                                 /* 1 = skip drawing */
static void tex_co(const GsVtx *v, float *o)
{
    if (g.fst) { o[0] = v->u / 16.f; o[1] = v->v / 16.f; o[2] = 1; } else { o[0] = v->s; o[1] = v->t; o[2] = v->q; }
}
static void trace(int type, const GsVtx *v, int n);
static FILE *trf;
void gsb_prim(int type, const GsVtx *v, int n)
{
    if (gsb_off) return;
    setup();
    if (gs_lazy_n) {
        gs_sync(g.fbp, g.fbw, (int)g.fpsm, 1024, 512); gs_sync(g.zbp, g.fbw, (int)g.zpsm, 1024, 512);
        if (gs_prim >> 4 & 1) { uint64_t t = gs_reg[GS_TEX0_1 + (gs_prim >> 9 & 1)]; gs_sync(g.tbp, g.tbw, g.tpsm, 1u << GS_F(t, 26, 4), 1u << GS_F(t, 30, 4)); }
    }
    trace(type, v, n);
    if (!g.fbw) return;
    float tc[3][3];
    for (int i = 0; i < n; i++) tex_co(&v[i], tc[i]);
    const GsVtx *L = &v[n - 1];
#define COL(p, k) (int)(((p)->rgba >> (8 * (k))) & 255)
    int fc[4] = {COL(L, 0), COL(L, 1), COL(L, 2), COL(L, 3)};
    if (type == 0) { pixel((v[0].x + 8) >> 4, (v[0].y + 8) >> 4, v[0].z, fc, tc[0][0], tc[0][1], tc[0][2], v[0].f); return; }
    if (type == 1) {
        int dx = v[1].x - v[0].x, dy = v[1].y - v[0].y, st = (abs(dx) > abs(dy) ? abs(dx) : abs(dy)) >> 4;
        if (st > 4096) return;
        for (int i = 0; i < st || !i; i++) {
            float k = st ? (float)i / st : 0; int c[4];
            for (int j = 0; j < 4; j++) c[j] = g.iip ? (int)(COL(&v[0], j) + k * (COL(&v[1], j) - COL(&v[0], j))) : fc[j];
            pixel((int)(v[0].x + k * dx + 8) >> 4, (int)(v[0].y + k * dy + 8) >> 4, (uint32_t)(v[0].z + (double)k * ((double)v[1].z - v[0].z)), c,
                  tc[0][0] + k * (tc[1][0] - tc[0][0]), tc[0][1] + k * (tc[1][1] - tc[0][1]), tc[0][2] + k * (tc[1][2] - tc[0][2]),
                  (int)(v[0].f + k * ((int)v[1].f - (int)v[0].f)));
        }
        return;
    }
    if (type == 6) {
        int a = v[0].x <= v[1].x ? 0 : 1, b = v[0].y <= v[1].y ? 0 : 1;
        int x0 = (v[a].x + 15) >> 4, x1 = (v[!a].x + 15) >> 4, y0 = (v[b].y + 15) >> 4, y1 = (v[!b].y + 15) >> 4;
        float w = (float)(v[!a].x - v[a].x) / 16.f, h = (float)(v[!b].y - v[b].y) / 16.f;
        float q = tc[1][2];
        if (x0 < g.sx0) x0 = g.sx0;
        if (y0 < g.sy0) y0 = g.sy0;
        if (x1 > g.sx1 + 1) x1 = g.sx1 + 1;
        if (y1 > g.sy1 + 1) y1 = g.sy1 + 1;
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) {
                float kx = w > 0 ? (x - v[a].x / 16.f) / w : 0, ky = h > 0 ? (y - v[b].y / 16.f) / h : 0;
                pixel(x, y, L->z, fc, tc[a][0] + kx * (tc[!a][0] - tc[a][0]), tc[b][1] + ky * (tc[!b][1] - tc[b][1]), q, (int)L->f);
                n_px++;
            }
        return;
    }
    int64_t ar = (int64_t)(v[1].x - v[0].x) * (v[2].y - v[0].y) - (int64_t)(v[2].x - v[0].x) * (v[1].y - v[0].y);
    if (!ar) return;
    int o[3] = {0, 1, 2};
    if (ar < 0) { o[1] = 2; o[2] = 1; ar = -ar; }
    const GsVtx *A = &v[o[0]], *B = &v[o[1]], *C_ = &v[o[2]];
    int mnx = A->x, mxx = A->x, mny = A->y, mxy = A->y;
    for (int i = 1; i < 3; i++) { const GsVtx *q = &v[o[i]]; if (q->x < mnx) mnx = q->x; if (q->x > mxx) mxx = q->x; if (q->y < mny) mny = q->y; if (q->y > mxy) mxy = q->y; }
    int x0 = (mnx + 15) >> 4, x1 = mxx >> 4, y0 = (mny + 15) >> 4, y1 = mxy >> 4;
    if (x0 < g.sx0) x0 = g.sx0;
    if (y0 < g.sy0) y0 = g.sy0;
    if (x1 > g.sx1) x1 = g.sx1;
    if (y1 > g.sy1) y1 = g.sy1;
#define EDGE(P, Q, X, Y) ((int64_t)((Q)->x - (P)->x) * ((Y) - (P)->y) - (int64_t)((Q)->y - (P)->y) * ((X) - (P)->x))
#define TL(P, Q) (((Q)->y == (P)->y && (Q)->x > (P)->x) || (Q)->y < (P)->y ? 0 : -1)
    int ta = TL(B, C_), tb = TL(C_, A), tc_ = TL(A, B);
    double ia = 1.0 / (double)ar;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            int64_t e0 = EDGE(B, C_, x * 16, y * 16), e1 = EDGE(C_, A, x * 16, y * 16), e2 = EDGE(A, B, x * 16, y * 16);
            if (e0 + ta < 0 || e1 + tb < 0 || e2 + tc_ < 0) continue;
            double k0 = e0 * ia, k1 = e1 * ia, k2 = e2 * ia;
            float s[3]; int c[4];
            for (int j = 0; j < 3; j++) s[j] = (float)(k0 * tc[o[0]][j] + k1 * tc[o[1]][j] + k2 * tc[o[2]][j]);
            for (int j = 0; j < 4; j++) c[j] = g.iip ? cl8((int)(k0 * COL(A, j) + k1 * COL(B, j) + k2 * COL(C_, j) + 1e-6)) : fc[j];
            pixel(x, y, (uint32_t)(k0 * A->z + k1 * B->z + k2 * C_->z), c, s[0], s[1], s[2], (int)(k0 * A->f + k1 * B->f + k2 * C_->f));
            n_px++;
        }
}
void gsb_vram_changed(uint32_t a, uint32_t b, int c, uint32_t d, uint32_t e, uint32_t f, uint32_t h)
{
    if (trf) fprintf(trf, "UP bp %x bw %u psm %02x at %u,%u size %ux%u\n", a, b, c, d, e, f, h);
}
void gsb_vram_needed(uint32_t a, uint32_t b, int c, uint32_t d, uint32_t e, uint32_t f, uint32_t h) { (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)h; }

void gsb_state_change(int r) { (void)r; }
int gsb_geo(const GeoB *b, const uint8_t *f, const GeoV *v, uint32_t extra)
{
    uint64_t of = gs_reg[GS_XYOFFSET_1 + ((gs_prim >> 9) & 1)];
    const uint8_t *t = (const uint8_t *)b + b->tri;
    for (uint32_t i = 0; i < b->ntri + extra / 3; i++, t += 3) {
        GsVtx q[3];
        for (uint32_t k = 0; k < 3; k++) {
            uint32_t j = i < b->ntri ? t[k] : b->nv + (i - b->ntri) * 3 + k;
            if (f && i < b->ntri && f[j]) goto next;
            const GeoV *p = v + j; memset(&q[k], 0, sizeof q[k]);
            q[k].x = (int32_t)(p->x * 16) - (int32_t)GS_F(of, 0, 16); q[k].y = (int32_t)(p->y * 16) - (int32_t)GS_F(of, 32, 16);
            q[k].z = (uint32_t)(p->z * 4294967296.f); q[k].rgba = p->c; q[k].s = p->s; q[k].t = p->t; q[k].q = p->q;
        }
        gsb_prim(3, q, 3);
    next:;
    }
    return 1;
}
int gsb_verts4(const uint8_t *p, uint32_t n) { (void)p; (void)n; return 0; }
int gsb_verts412(const uint8_t *p, uint32_t n) { (void)p; (void)n; return 0; }

/* ---- pictures: DJV_SHOT=prefix, DJV_SHOTS=frame,frame,... or a-b/step; DJV_DRAW=n: drawing only n frames before each */
extern uint64_t hle_gs_priv(uint32_t off);
static const char *pre; static int trace_n;
static int want(uint64_t f, int lead)
{
    const char *s = getenv("DJV_SHOTS");
    while (s && *s) {
        char *e; long a = strtol(s, &e, 10), b = a, st = 1;
        if (*e == '-') b = strtol(e + 1, &e, 10);
        if (*e == '/') st = strtol(e + 1, &e, 10);
        for (long k = a; k <= b; k += st) if ((long)f <= k && (long)f + lead >= k) return (long)f == k ? 2 : 1;
        s = *e ? e + 1 : e;
    }
    return 0;
}
static void trace(int type, const GsVtx *v, int n)
{
    if (!trf) return;
    if (trace_n++ > 200000) return;
    fprintf(trf, "%d ctx%d fb %x/%d/%02x m%08x z %x/%02x m%d t%d sc %d-%d,%d-%d test %05x abe%d a%02llx fix%llu tme%d fst%d tbp %x tbw %d psm %02x %dx%d tfx%d tcc%d cbp %llx cpsm %d clamp %llx tex1 %llx |",
            type, (gs_prim >> 9) & 1, g.fbp, g.fbw, g.fpsm, g.fbm, g.zbp, g.zpsm, g.zmsk, g.ztst, g.sx0, g.sx1, g.sy0, g.sy1, g.test, g.abe,
            (unsigned long long)(g.alpha & 255), (unsigned long long)(g.alpha >> 32) & 255, g.tme, g.fst, g.tbp, g.tbw, g.tpsm, 1 << g.tw, 1 << g.th, g.tfx, g.tcc,
            (unsigned long long)(g.tex0 >> 37) & 0x3FFF, g.cpsm, (unsigned long long)g.clamp & 15, (unsigned long long)gs_reg[GS_TEX1_1 + ((gs_prim >> 9) & 1)]);
    for (int i = 0; i < n; i++) fprintf(trf, " (%.1f %.1f %x %08x %.3f %.3f %.3f %d,%d)", v[i].x / 16., v[i].y / 16., v[i].z, v[i].rgba, v[i].s, v[i].t, v[i].q, v[i].u >> 4, v[i].v >> 4);
    fputc('\n', trf);
}
static void shot(uint64_t frame)
{
    uint64_t pm = hle_gs_priv(0), smode2 = hle_gs_priv(0x20);
    int k = (pm & 2) ? 1 : 0;
    uint64_t fb = hle_gs_priv(k ? 0x90 : 0x70), ds = hle_gs_priv(k ? 0xA0 : 0x80);
    uint32_t bp = GS_F(fb, 0, 9) * 32, bw = GS_F(fb, 9, 6), px = GS_F(fb, 32, 11), py = GS_F(fb, 43, 11); int psm = GS_F(fb, 15, 5);
    int w = (int)(GS_F(ds, 32, 12) + 1) / (int)(GS_F(ds, 23, 4) + 1), h = (int)(GS_F(ds, 44, 11) + 1) / (int)(GS_F(ds, 27, 2) + 1);
    if ((smode2 & 3) == 3) h /= 2;
    LOG("SHOT frame %llu: PMODE %llx SMODE2 %llx DISPFB bp %x bw %u psm %d (%u,%u) display %dx%d\n", (unsigned long long)frame,
        (unsigned long long)pm, (unsigned long long)smode2, bp, bw, psm, px, py, w, h);
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024) { w = 640; h = 448; }
    char n[512]; snprintf(n, sizeof n, "%s%05llu.ppm", pre, (unsigned long long)frame);
    FILE *f = fopen(n, "wb"); if (!f) return;
    fprintf(f, "P6 %d %d 255\n", w, h);
    gs_lazy_flush();
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        uint32_t c = gs_rd(bp, bw, psm, px + x, py + y);
        if ((psm & 15) == 2 || (psm & 15) == 10) c = gs_expand16(c, 0);
        fputc(c & 255, f); fputc((c >> 8) & 255, f); fputc((c >> 16) & 255, f);
    }
    fclose(f);
}
static void dump(uint64_t frame);
void gsb_frame(uint64_t frame)                               /* at every vertical blank */
{
    static int init, lead; static uint64_t last_px;
    dump(frame);
    if (!init) {
        init = 1; pre = getenv("DJV_SHOT"); lead = getenv("DJV_DRAW") ? atoi(getenv("DJV_DRAW")) : 100000000;
        gsb_off = !pre;
    }
    if (!pre) return;
    if (trf) { fclose(trf); trf = NULL; }
    int w = want(frame, 0);
    if (w == 2) {
        shot(frame);
        LOG("GFX: %llu pixels since the last picture\n", (unsigned long long)(n_px - last_px)); last_px = n_px;
    }
    gsb_off = !want(frame, lead);
    const char *t = getenv("DJV_TRACE");
    if (t && (uint64_t)atoll(t) == frame) { char n[512]; snprintf(n, sizeof n, "%strace.txt", pre); trf = fopen(n, "w"); trace_n = 0; }
}

/* DJV_SKIPVU=1: like the Vita when it is behind, the vertex programs of every second picture do not run (the other
 * pictures must come out the same). DJV_SKIPDRAW=n: only every n-th picture is prepared at all (djv_draw.c); neither the
 * game's course nor the pictures that remain may change. DJV_DUMP=frame,...: the game's memory in a file */
#include "gfx_ref.h"
extern uint64_t hle_gs_priv(uint32_t off);
extern int djv_draw_skip;
static uint32_t lh, lt;
void hle_pack_gs_priv(uint32_t off, uint64_t v)
{
    static int on = -1, nth; static uint32_t n, from;
    (void)v;
    if (on < 0) { on = getenv("DJV_SKIPVU") != NULL; nth = getenv("DJV_SKIPDRAW") ? atoi(getenv("DJV_SKIPDRAW")) : 0; from = getenv("DJV_SKIPFROM") ? (uint32_t)atoi(getenv("DJV_SKIPFROM")) : 0; }
    if ((off != 0x70 && off != 0x90) || !(hle_gs_priv(0) & (off == 0x90 ? 2 : 1))) return;
    gfx_ref_flip();
    if (lt == lh) gfx_flip();                                /* (DJV_LATE: no picture is complete here) */
    if (!(on || nth)) return;
    n++;
    if (nth) vu1_skip = djv_draw_skip = n % (uint32_t)nth != 0 && hle_frame >= from; else vu1_skip = n & 1;
}
static void dump(uint64_t frame)
{
    for (const char *s = getenv("DJV_DUMP"); s && *s; s += strcspn(s, ","), s += *s == ',')
        if (strtoull(s, NULL, 10) == frame) {
            char n[512]; snprintf(n, sizeof n, "%sram%05llu", getenv("DJV_SHOT") ? getenv("DJV_SHOT") : "", (unsigned long long)frame);
            FILE *f = fopen(n, "wb"); if (f) { fwrite(hle_ram, 1, 32u << 20, f); fclose(f); }
        }
}

/* DJV_PIECE=n: the lists reach the VIF and the GIF in pieces of at most n bytes, as through a queue (a test: the pictures
 * must come out the same) */
static uint32_t piece;
static void in_pieces(int ch, const uint8_t *p, uint32_t n)
{
    while (n) { uint32_t k = n > piece ? piece : n; gfx_run_list(ch, p, k); p += k; n -= k; }
}
/* DJV_REF=1: the lists go as on the Vita, the changing head of a transfer as a copy and the rest in place (gfx_ref.c);
 * what changed unnoticed is counted */
#include "gfx_ref.h"
static uint64_t ref_all, ref_copied, ref_stale;
void geo_report(void);
static void ref_report(void)
{
    geo_report();
    LOG("GFX ref: %llu KB of lists, %llu KB copied, %u transfers in place, %u watched again, %llu lines changed unnoticed\n", (unsigned long long)(ref_all >> 10),
        (unsigned long long)(ref_copied >> 10), gfx_ref_stat.used, gfx_ref_stat.relearn, (unsigned long long)ref_stale);
}
static void by_copy(int ch, const uint8_t *p, uint32_t n) { ref_copied += n; gfx_run_list(ch, p, n); }
static void by_place(int ch, const uint8_t *p, uint32_t n, uint32_t tok)
{
    gfx_src = (struct GfxSrc){p, n, tok}; geo_src = gfx_src;
    gfx_run_list(ch, p, n);
    gfx_src.n = 0; gfx_src.p = NULL; geo_src = gfx_src;
}
static void by_ref(int ch, const uint8_t *p, uint32_t n)
{
    if ((ref_all += n) % 65536 < n && ref_all >> 28 != (ref_all - n) >> 28) ref_report();
    gfx_ref_send(ch, p, n, by_copy, by_place);
    if (ch == 1) ref_stale += (uint64_t)gfx_ref_stale(p, n);
}
/* DJV_GEOCHK=1: every batch by geo.c and by the program, and the packets of both compared */
static uint8_t cp[2][1100 * 16 * 4]; static uint32_t cn[2]; static uint64_t c_bat, c_vis, c_vtx, c_bad, c_pic;
static void c_send(const GeoB *b, int flagged, uint32_t bytes) { (void)bytes; cn[0] = geo_packet(b, flagged, cp[1], (uint32_t *)cp[0]); }
static uint8_t *c_room(uint32_t n) { (void)n; return cp[1]; }
static uint8_t cq[1100 * 16];
static void c_kick(const uint8_t *a, uint32_t na, const uint8_t *b, uint32_t nb) { memcpy(cq, a, na * 16); memcpy(cq + na * 16, b, nb * 16); cn[1] = na + nb; }
static void geo_cmp(int img, const uint32_t *w, uint32_t n, uint32_t tops)
{
    static uint8_t keep[0x4000]; static Vu1 v; extern int vu1_image(uint32_t);
    void (*k)(const uint8_t *, uint32_t, const uint8_t *, uint32_t) = gif_kick;
    memcpy(keep, vu1_mem, 0x4000); v = vu1;
    cn[0] = cn[1] = 0;
    uint32_t cu = geo_stat.culled, cl = geo_stat.clipped;
    int r = geo_batch(img, w, n, tops);
    memcpy(vu1_mem, keep, 0x4000);
    c_bat++;
    if (!r || geo_stat.clipped != cl) return;
    memcpy(vu1_mem + tops * 16, w, n * 16);
    vu1.top = tops; gif_kick = c_kick;
    uint64_t xg = gfx_stat.xgk;
    vu1_exec(img ? 0xB : 0xC);
    gfx_stat.xgk = xg; gif_kick = k;
    memcpy(vu1_mem, keep, 0x4000); vu1 = v;
    if (geo_stat.culled != cu) { if (cn[1]) c_pic++; return; }     /* dropped by a side the program looks at no more */
    c_vis++;
    uint32_t (*x)[4] = (uint32_t (*)[4])cp[0], (*y)[4] = (uint32_t (*)[4])cq; const char *what = NULL; uint32_t at = 0;
    if (cn[0] != cn[1]) what = "length";
    else for (uint32_t i = 0; i < 2; i++) if (memcmp(x[i], y[i], 16)) what = "head";
    for (uint32_t i = 2; i < cn[0] && !what;) {
        uint32_t m = x[i][0] & 0x7FFF, nr = x[i][1] >> 28 == 9 ? 3 : 1, strip = nr == 1;
        if (memcmp(x[i], y[i], 16)) { what = "tag"; at = i; break; }
        for (uint32_t j = 0; j < m * nr && !what; j++) {
            uint32_t *a = x[i + 1 + j * 3], *b = y[i + 1 + j * 3]; at = i + 1 + j * 3;
            int adc = strip ? j >= 2 : j % 3 == 2;
            if (adc && ((a[11] ^ b[11]) & 0x8000)) what = "adc";
            if (adc && (b[11] & 0x8000)) continue;
            c_vtx++;
            if (a[3 + 4] > 255) what = "?";
            int hid = 0; for (uint32_t q = j; q < j + 3 && q < m * nr; q++) hid |= y[i + 1 + q * 3 + 2][3] >> 15 & 1;
            if (hid) continue;
            if (memcmp(a, b, 12)) what = "st";
            for (int q = 4; q < 8; q++) if ((a[q] ^ b[q]) & 255) what = "colour";
            if ((a[8] ^ b[8]) & 0xFFFF || (a[9] ^ b[9]) & 0xFFFF || (a[10] ^ b[10]) & 0x0FFFFFF0) what = "position";
        }
        i += 1 + m * nr * 3;
    }
    if (what && cn[0] != cn[1]) { const float *K = (const float *)(vu1_mem + 51 * 16), *M = (const float *)(vu1_mem + 59 * 16), *f = (const float *)w;
        LOG("K %g | %g %g %g %g | %g %g %g %g | g %08x\n", K[3], K[4], K[5], K[6], K[7], K[11], K[15], K[19], K[23], ((const uint32_t *)K)[0]);
        for (int i = 0; i < 8; i++) { float x = f[(i & 1) * 4], y = f[(i >> 1 & 1) * 4 + 1], z = f[(i >> 2) * 4 + 2], p[4]; for (int k = 0; k < 4; k++) p[k] = M[k] * x + M[4 + k] * y + M[8 + k] * z + M[12 + k];
            LOG("  corner %g %g z %g w %g\n", p[0] / p[3] - K[4], p[1] / p[3] - K[5], p[2], p[3]); } }
    if (what && c_bad++ < 20) LOG("GEO check: image %d, batch of %u: length %u / %u: %s differs at %u (%08x %08x %08x %08x / %08x %08x %08x %08x)\n", img, n, cn[0], cn[1], what, at,
        x[at][0], x[at][1], x[at][2], x[at][3], y[at][0], y[at][1], y[at][2], y[at][3]);
}
void geo_report(void)
{
    if (geo_stat.made) LOG("GEO: %u batches made (%u not of the form, %u KB, %u times anew), %u drawn, %u out of sight, %u to clip; check: %llu batches, %llu packets, %llu vertices, %llu different, %llu out of sight that the program sent\n",
        geo_stat.made, geo_stat.refused, geo_stat.bytes >> 10, geo_stat.resets, geo_stat.drawn, geo_stat.culled, geo_stat.clipped, (unsigned long long)c_bat,
        (unsigned long long)c_vis, (unsigned long long)c_vtx, (unsigned long long)c_bad, (unsigned long long)c_pic);
}
/* DJV_PIPE=1: VU1's packets are cut out of its memory and copied first, as for a GS on another thread */
static uint8_t pbuf[1 << 20];
static void pipe_kick(const uint8_t *a, uint32_t na, const uint8_t *b, uint32_t nb)
{
    memcpy(pbuf, a, na * 16); memcpy(pbuf + na * 16, b, nb * 16);
    gfx_kick_run(pbuf, na + nb);
}
/* DJV_LATE=seed: the lists are run up to three pictures later, as on the Vita, where two other threads read them while the
 * game goes on. What was to be read in place must still be as it was when it was sent */
typedef struct { int ch; uint8_t *own; const uint8_t *p; uint32_t n, tok, frame; uint64_t h; } Late;
static Late lq[1 << 16]; static uint32_t late_rnd; static uint64_t late_refs, late_bad;
static uint64_t late_hash(const uint8_t *p, uint32_t n) { uint64_t h = n; const uint64_t *w = (const uint64_t *)p; for (uint32_t i = 0; i < n / 8; i++) h = (h ^ w[i]) * 0x9E3779B97F4A7C15ull, h ^= h >> 29; return h; }
static uint32_t late_rand(void) { late_rnd ^= late_rnd << 13; late_rnd ^= late_rnd >> 17; return late_rnd ^= late_rnd << 5; }
static void late_run1(void)
{
    Late *l = &lq[lt++ & 0xFFFF];
    if (l->own) { gfx_run_list(l->ch, l->own, l->n); free(l->own); l->own = NULL; return; }
    late_refs++;
    if (late_hash(l->p, l->n) != l->h && late_bad++ < 60)
        LOG("LATE: list %08x + %x (channel %d, sent in frame %u, run in %u) was written before it was read\n", (unsigned)(l->p - hle_ram), l->n, l->ch, l->frame, (unsigned)hle_frame);
    gfx_src = (struct GfxSrc){l->p, l->n, l->tok}; geo_src = gfx_src;
    gfx_run_list(l->ch, l->p, l->n);
    gfx_src.n = 0; gfx_src.p = NULL; geo_src = gfx_src;
}
static void late_put(int ch, const uint8_t *p, uint32_t n, int ref, uint32_t tok)
{
    if (lh - lt == 1 << 16) late_run1();
    Late *l = &lq[lh++ & 0xFFFF];
    *l = (Late){ch, NULL, p, n, tok, (uint32_t)hle_frame, 0};
    if (ref) l->h = late_hash(p, n); else { l->own = malloc(n); memcpy(l->own, p, n); }
}
static void late_drain(void) { while (lt != lh) late_run1(); gs_lazy_flush(); }
static void late_copy(int ch, const uint8_t *p, uint32_t n) { late_put(ch, p, n, 0, 0); }
static void late_ref(int ch, const uint8_t *p, uint32_t n, uint32_t tok) { late_put(ch, p, n, 1, tok); }
static void late(int ch, const uint8_t *p, uint32_t n)       /* DJV_LAG=n: always n pictures late */
{
    static uint32_t lag; static uint64_t f; static int fix = -1;
    if (fix < 0) fix = getenv("DJV_LAG") ? atoi(getenv("DJV_LAG")) : 9;
    gfx_ref_send(ch, p, n, late_copy, late_ref);
    if (f != hle_frame) { f = hle_frame; lag = fix == 9 ? late_rand() % 4 : (uint32_t)fix; if (f % 3000 == 0) LOG("LATE: %llu lists in place, %llu written too early; GFX bad %llu\n", (unsigned long long)late_refs, (unsigned long long)late_bad, (unsigned long long)gfx_stat.bad); }
    while (lt != lh && lq[lt & 0xFFFF].frame + lag < hle_frame) late_run1();
    for (uint32_t k = late_rand() % 3; k && lt != lh && lag < 2; k--) late_run1();
}
/* DJV_GUARD=1: what was sent to be read in place is write-protected for four pictures: who writes there is named, also when
 * he writes what is there already (the Vita's other threads may see the moment between) */
#include <signal.h>
#include <sys/mman.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <ucontext.h>
typedef struct { const uint8_t *p; uint32_t n, frame; int ch; } Guard;
static Guard gq[1 << 14]; static uint32_t g_h, g_t;
static struct { const uint8_t *p; uint32_t n, hits, f0, f1; int ch; void *pc; } gs_hit[256]; static int n_hit;
static struct { int k; void *pc[6]; uint32_t lo, hi, n, dif; } g_who[400]; static int n_who;
static void g_prot(const uint8_t *p, uint32_t n, int on)
{
    uintptr_t a = (uintptr_t)p & ~4095ul, b = ((uintptr_t)p + n + 4095) & ~4095ul;
    if (b > a) mprotect((void *)a, b - a, on ? PROT_READ : PROT_READ | PROT_WRITE);
}
static struct sigaction g_was;
static void g_segv(int sig, siginfo_t *si, void *uc)
{
    const uint8_t *a = si->si_addr; int found = 0;
    for (uint32_t i = g_t; i != g_h; i++) {
        Guard *g = &gq[i & 0x3FFF];
        if (a < g->p || a >= g->p + g->n) continue;
        found = 1;
        int k; for (k = 0; k < n_hit; k++) if (gs_hit[k].p == g->p && gs_hit[k].n == g->n) break;
        if (k == 256) break;
        if (k == n_hit) { n_hit++; gs_hit[k].p = g->p; gs_hit[k].n = g->n; gs_hit[k].ch = g->ch; gs_hit[k].f0 = (uint32_t)hle_frame; gs_hit[k].pc = (void *)((ucontext_t *)uc)->uc_mcontext.gregs[REG_RIP]; }
        gs_hit[k].hits++; gs_hit[k].f1 = (uint32_t)hle_frame;
        { void *b[12]; int m = backtrace(b, 12), w; uint32_t o = (uint32_t)(a - g->p); memset(b + m, 0, sizeof b - (size_t)m * sizeof *b);
          for (w = 0; w < n_who; w++) if (g_who[w].k == k && !memcmp(g_who[w].pc, b + 2, 6 * sizeof *b)) break;
          if (w < 400) { if (w == n_who) { n_who++; g_who[w].k = k; memcpy(g_who[w].pc, b + 2, 6 * sizeof *b); g_who[w].lo = o; }
            if (o < g_who[w].lo) g_who[w].lo = o; if (o > g_who[w].hi) g_who[w].hi = o; g_who[w].n++; } }
        break;
    }
    if (!found) for (uint32_t i = g_t; i != g_h; i++) { Guard *g = &gq[i & 0x3FFF]; uintptr_t q = (uintptr_t)a >> 12; if (q >= (uintptr_t)g->p >> 12 && q <= ((uintptr_t)g->p + g->n - 1) >> 12) found = 2; }
    if (!found) { g_was.sa_sigaction(sig, si, uc); return; }
    mprotect((void *)((uintptr_t)a & ~4095ul), 4096, PROT_READ | PROT_WRITE);
}
static void g_end(void)
{
    LOG("GUARD: %d lists written within four pictures after they were sent to be read in place\n", n_hit);
    for (int w = 0; w < n_who; w++) { Dl_info d = {0}; char t[200]; int o = 0; dladdr((void *)g_segv, &d); void *base = d.dli_fbase; 
        for (int i = 0; i < 6; i++) o += snprintf(t + o, sizeof t - (size_t)o, " %lx", (unsigned long)((char *)g_who[w].pc[i] - (char *)base));
        LOG("GUARDW: list %08x bytes %x-%x x%u by%s\n", (unsigned)(gs_hit[g_who[w].k].p - hle_ram), g_who[w].lo, g_who[w].hi, g_who[w].n, t); }
    for (int k = 0; k < n_hit; k++) { Dl_info d = {0}; dladdr(gs_hit[k].pc, &d);
        LOG("GUARD: %08x + %x channel %d: %u pages, frames %u-%u, first by %s+%lx\n", (unsigned)(gs_hit[k].p - hle_ram), gs_hit[k].n, gs_hit[k].ch, gs_hit[k].hits, gs_hit[k].f0, gs_hit[k].f1, d.dli_sname ? d.dli_sname : "?", (unsigned long)((char *)gs_hit[k].pc - (char *)d.dli_fbase)); }
}
static void g_drain(void) { gs_lazy_flush(); while (g_t != g_h) { Guard *g = &gq[g_t++ & 0x3FFF]; g_prot(g->p, g->n, 0); } }
static int g_keep = 4;                                       /* DJV_GUARD=n: pictures a list must stay as it is */
static void g_old(void)                                      /* the oldest: open again, unless it was sent once more since */
{
    Guard *g = &gq[g_t++ & 0x3FFF];
    for (uint32_t i = g_t; i != g_h; i++) if (gq[i & 0x3FFF].p == g->p) return;
    g_prot(g->p, g->n, 0);
}
static void g_ref(int ch, const uint8_t *p, uint32_t n, uint32_t tok)
{
    (void)tok;
    if (g_h - g_t == 1 << 14) g_old();
    gq[g_h++ & 0x3FFF] = (Guard){p, n, (uint32_t)hle_frame, ch};
    gfx_run_list(ch, p, n);
    g_prot(p, n, 1);
}
static void guard(int ch, const uint8_t *p, uint32_t n)
{
    static uint64_t f; static int on;
    if (!on) { struct sigaction sa; on = 1; memset(&sa, 0, sizeof sa); sa.sa_sigaction = g_segv; sa.sa_flags = SA_SIGINFO | SA_NODEFER; sigaction(SIGSEGV, &sa, &g_was); }
    while (g_t != g_h && gq[g_t & 0x3FFF].frame + (uint32_t)g_keep < hle_frame) g_old();
    if (f != hle_frame && (f = hle_frame) % 1500 == 0) g_end();
    gfx_ref_send(ch, p, n, gfx_run_list, g_ref);
}
__attribute__((constructor)) static void piece_init(void)
{
    if (getenv("DJV_GUARD")) { if (atoi(getenv("DJV_GUARD")) > 1) g_keep = atoi(getenv("DJV_GUARD")); gfx_sink = guard; gfx_drain = g_drain; return; }
    if (getenv("DJV_LATE")) { late_rnd = (uint32_t)atoi(getenv("DJV_LATE")) * 2654435761u | 1; gs_lazy_check = 1; gfx_sink = late; gfx_drain = late_drain; return; }
    if (getenv("DJV_PIPE")) gif_kick = pipe_kick;
    geo_off = getenv("DJV_NOGEO") != NULL;
    if (getenv("DJV_GEOCHK")) { geo_check = geo_cmp; geo_room = c_room; geo_send = c_send; }
    const char *v = getenv("DJV_PIECE");
    if (getenv("DJV_REF")) gs_lazy_check = 1, gfx_sink = by_ref;
    if (v && (piece = (uint32_t)atoi(v) & ~15u)) gfx_sink = in_pieces;
}

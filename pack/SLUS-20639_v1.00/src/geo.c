/* geo.c - the arena's and the wrestlers' geometry without the detour over VU1's memory.
 *
 * The game's lists hold the same batches for every picture: up to 85 vertices of 3 or 4 quadwords, then strips and
 * triangles as indices. The VU1 programs transform the vertices and copy them, one by one for each index, to a packet.
 * Here a batch that is read in place (gfx_ref.c) is turned once into a short form: half the memory to read for a picture,
 * triangles ready made. Its vertices are transformed from there straight to what the GPU takes, each one once.
 * Batches out of sight are dropped by their box alone; those across the near plane are cut here.
 * Same results as the programs (host: DJV_GEOCHK=1 compares every batch). */
#include "hle.h"
#include "geo.h"
#include "vu_fast.h"
#include <stdlib.h>
#include <malloc.h>

#define POOL (8u << 20)
#define NTAB 4096
static struct Ent { const uint32_t *p; uint32_t n, tok; GeoB *b; } tab[NTAB];
static uint8_t *pool; static uint32_t used;
struct GfxSrc geo_src;
struct GeoStat geo_stat;
int geo_off;

/* ---- the short form */
static GeoB *make(int img, const uint32_t *w, uint32_t n, uint32_t tops)
{
    static uint32_t q[256][4];
    static uint8_t tri[3 * 1024]; static uint8_t raw[1024];
    memcpy(q, w, n * 16);
    const float (*f)[4] = (const float (*)[4])q;
    uint32_t nv, n1, n2 = 0, first, ns, nt, at, mat = 0, ntri = 0, nraw = 0, vs;
    if (img == 0) { ns = q[2][0]; nt = q[2][1]; nv = n1 = q[2][2]; mat = q[2][3]; first = 3; at = 3 + 3 * nv; vs = 24; }
    else { n1 = q[0][0]; n2 = q[0][1]; nv = n1 + n2; ns = q[0][2]; nt = q[0][3] & 0x7FFF; first = 1; at = 1 + 3 * n1 + 4 * n2; vs = 40; }
    int ok = nv && nv <= 256 && at <= n && mat < 0x100 && ns < 1024 && nt < 1024 && n1 < 256 && n2 < 256;
#define ADDR(i) (first + (i) * 3 + ((i) > n1 ? (i) - n1 : 0))
    static uint8_t inv[1024];
    if (ok) {
        memset(inv, 255, sizeof inv);
        for (uint32_t i = 0; i < nv; i++) inv[ADDR(i)] = (uint8_t)i;
        for (uint32_t i = 0; i < nv && ok; i++) {
            const uint32_t *v = q[ADDR(i)]; const float *g = f[ADDR(i)];
            ok = v[2] == 0x3F800000 && v[11] == 0x3F800000;
            if (img == 0) for (int k = 4; k < 8; k++) ok &= g[k] >= 0 && g[k] < 256 && g[k] == (float)(int)g[k];
            else { ok &= v[7] == 0x3F800000; ok &= i < n1 ? v[3] < 0xF8 : v[12] < 0xF8 && v[14] < 0xF8; }
        }
        const uint32_t *x = q[at], *end = q[n];
#define TAKE(to) do { uint32_t a_; if (x >= end || (a_ = *x++ - tops) >= 1024 || inv[a_] == 255 || nraw >= sizeof raw) { ok = 0; to = 0; } else raw[nraw++] = (uint8_t)(to = inv[a_]); } while (0)
        for (uint32_t s = 0; s < ns && ok; s++) {
            uint32_t c = x < end ? *x++ : 0, a = 0, b = 0, d = 0;
            if (c < 3 || c > 255 || nraw >= sizeof raw) { ok = 0; break; }
            raw[nraw++] = (uint8_t)c;
            for (uint32_t i = 0; i < c && ok; i++) {
                a = b; b = d; TAKE(d);
                if (i >= 2 && a != b && b != d && a != d) { if (ntri >= 1024) { ok = 0; break; } tri[3 * ntri] = (uint8_t)a; tri[3 * ntri + 1] = (uint8_t)b; tri[3 * ntri++ + 2] = (uint8_t)d; }
            }
        }
        for (uint32_t s = 0; s < nt && ok; s++) {
            uint32_t a, b, d; TAKE(a); TAKE(b); TAKE(d);
            if (ntri >= 1024) { ok = 0; break; }
            tri[3 * ntri] = (uint8_t)a; tri[3 * ntri + 1] = (uint8_t)b; tri[3 * ntri++ + 2] = (uint8_t)d;
        }
    }
    GeoB h; memset(&h, 0, sizeof h);
    h.img = (uint8_t)img; h.no = !ok; h.nv = (uint16_t)nv; h.n2 = (uint16_t)n2; h.mat = (uint16_t)mat;
    uint32_t bytes = sizeof h;
    if (ok) {
        h.ntri = ntri; h.nraw = nraw;
        h.vert = bytes; bytes += img == 0 ? nv * vs : n1 * 32 + n2 * 40;
        h.bone = bytes; if (img) bytes += n1 + 2 * n2;
        h.tri = bytes; bytes += 3 * ntri + 16;               /* read in pieces of 16 */
        h.raw = bytes; bytes += nraw + 8;                    /* + the numbers of strips and triangles */
        if (img == 0) for (int k = 0; k < 3; k++) { h.lo[k] = f[0][k] < f[1][k] ? f[0][k] : f[1][k]; h.hi[k] = f[0][k] < f[1][k] ? f[1][k] : f[0][k]; }
    }
    h.bytes = bytes;
    bytes = (bytes + 63) & ~63u;
    if (!pool && !(pool = memalign(64, POOL))) { geo_off = 1; return NULL; }
    if (used + bytes > POOL) {                               /* full of old ones: from the start */
        if (geo_sync) geo_sync();
        memset(tab, 0, sizeof tab); used = 0; geo_stat.resets++;
    }
    uint8_t *o = pool + used; used += bytes;
    geo_stat.made++; geo_stat.refused += !ok; geo_stat.bytes = used;
    memcpy(o, &h, sizeof h);
    if (!ok) return (GeoB *)o;
    uint8_t *v = o + h.vert, *b = o + h.bone;
    for (uint32_t i = 0; i < nv; i++) {
        const uint32_t *s = q[ADDR(i)]; const float *g = f[ADDR(i)];
        memcpy(v, s, 8);
        if (img == 0) { memcpy(v + 8, s + 8, 12); for (int k = 0; k < 4; k++) v[20 + k] = (uint8_t)g[4 + k]; v += 24; continue; }
        memcpy(v + 8, s + 4, 12); memcpy(v + 20, s + 8, 12); v += 32;
        if (i < n1) *b++ = (uint8_t)s[3];
        else { memcpy(v, s + 13, 4); memcpy(v + 4, s + 15, 4); v += 8; *b++ = (uint8_t)s[12]; *b++ = (uint8_t)s[14]; }
    }
    memcpy(o + h.tri, tri, 3 * ntri);
    uint32_t c[2] = {ns, nt};
    memcpy(o + h.raw, c, 8); memcpy(o + h.raw + 8, raw, nraw);
    return (GeoB *)o;
}
static GeoB *find(int img, const uint32_t *w, uint32_t n, uint32_t tops)
{
    uint32_t i = ((uint32_t)((uintptr_t)w >> 2) * 2654435761u) >> 20, key = n | tops << 10 | (uint32_t)img << 20;
    struct Ent *old = &tab[i];
    for (int k = 0; k < 4; k++) {
        struct Ent *e = &tab[(i + k) & (NTAB - 1)];
        if (e->p == w && e->n == key) { if (e->tok == geo_src.tok) return e->b; old = e; break; }
        if (!e->p) { old = e; break; }
    }
    uint32_t r = geo_stat.resets;
    GeoB *b = make(img, w, n, tops);
    (void)r;
    *old = (struct Ent){w, key, geo_src.tok, b};
    return b;
}

/* ---- the box: -1 out of sight, 0 inside, 1 to be clipped. As the program does it, but all four sides are looked at */
static int box(const GeoB *b)
{
    const float *K = (const float *)(vu1_mem + 51 * 16), *M = (const float *)(vu1_mem + 59 * 16);
    float near_ = fabsf(K[7]), cx = K[4], cy = K[5], ly = fabsf(K[11]), hy = fabsf(K[15]), lx = fabsf(K[19]), hx = fabsf(K[23]), g = fabsf(K[3]);
    int all = 15, nearn = 0, guard = 0, wpos = 1;
    for (int i = 0; i < 8; i++) {
        float x = i & 1 ? b->hi[0] : b->lo[0], y = i & 2 ? b->hi[1] : b->lo[1], z = i & 4 ? b->hi[2] : b->lo[2], p[4];
        for (int k = 0; k < 4; k++) p[k] = M[k] * x + M[4 + k] * y + M[8 + k] * z + M[12 + k];
        if (p[2] < 0) return -1;
        nearn += p[2] > near_;
        if (p[3] <= 0) { wpos = 0; continue; }
        float sx = p[0] / p[3] - cx, sy = p[1] / p[3] - cy;
        all &= (sy < -ly) | (sy > hy) << 1 | (sx < -lx) << 2 | (sx > hx) << 3;
        guard |= fabsf(sx) > g || fabsf(sy) > g;
    }
    if (nearn == 8 || (wpos && all)) return -1;
    return nearn || guard || !wpos;
}

/* ---- the vertices */
#ifdef __ARM_NEON__
VI_ void out(GeoV *o, v4 st, v4 col, v4 pos, uint32_t xy)      /* st: s t q -, col and pos: integers, xy: which bits of x, y */
{
    const uint32x4_t msk = {xy, xy, 0x0FFFFFF0, 0};
    const float32x4_t scl = {1.f / 16, 1.f / 16, 1.f / 68719476736.f, 0};
    uint32_t *u = (uint32_t *)o;
    uint16x4_t c4 = vmovn_u32(vreinterpretq_u32_f32(col));
    uint32x2_t c = vreinterpret_u32_u8(vmovn_u16(vcombine_u16(c4, c4)));
    uint32x4_t pf = vreinterpretq_u32_f32(vmulq_f32(vcvtq_f32_s32(vreinterpretq_s32_u32(vandq_u32(vreinterpretq_u32_f32(pos), msk))), scl)), sq = vreinterpretq_u32_f32(st);
    uint32x2x2_t a = vtrn_u32(vget_high_u32(pf), vget_low_u32(sq));       /* z s | 0 t */
    uint32x2x2_t cf = vtrn_u32(c, a.val[1]);                               /* colour 0 | - t */
    vst1q_u32(u, vcombine_u32(vget_low_u32(pf), a.val[0]));
    vst1q_u32(u + 4, vcombine_u32(vext_u32(cf.val[1], vget_high_u32(sq), 1), cf.val[0]));
}
VI_ v4 xyz1(const float *p) { return vcombine_f32(vld1_f32(p), vld1_lane_f32(p + 2, vdup_n_f32(1.f), 0)); }
VI_ v4 bytes4(const void *p) { return vcvtq_f32_u32(vmovl_u16(vget_low_u16(vmovl_u8(vreinterpret_u8_u32(vld1_dup_u32((const uint32_t *)p)))))); }
VI_ v4 st1(const float *p) { return vcombine_f32(vld1_f32(p), vdup_n_f32(1.f)); }
#else
VI_ void out(GeoV *o, v4 st, v4 col, v4 pos, uint32_t xy)
{
    v4i c = (v4i)col, p = (v4i)pos;
    o->x = (float)(int)(p[0] & xy) * (1.f / 16); o->y = (float)(int)(p[1] & xy) * (1.f / 16);
    o->z = (float)((uint32_t)p[2] >> 4 & 0xFFFFFF) * (1.f / 4294967296.f);
    o->s = st[0]; o->t = st[1]; o->q = st[2]; o->fog = 0;
    o->c = (uint32_t)(c[0] & 255) | (uint32_t)(c[1] & 255) << 8 | (uint32_t)(c[2] & 255) << 16 | (uint32_t)(c[3] & 255) << 24;
}
VI_ v4 xyz1(const float *p) { return (v4){p[0], p[1], p[2], 1.f}; }
VI_ v4 bytes4(const void *p) { const uint8_t *b = p; return (v4){b[0], b[1], b[2], b[3]}; }
VI_ v4 st1(const float *p) { return (v4){p[0], p[1], 1.f, 1.f}; }
#endif
#define ROWS3(m, v) v_add(v_madd_l(v_madd_l(v_mul_l(v_load(m), v, 0), v_load((m) + 16), v, 1), v_load((m) + 32), v, 2), v_load((m) + 48))
static __attribute__((noinline)) void arena(const uint8_t *v, uint32_t n, GeoV *o)
{
    const uint8_t *M = vu1_mem + 59 * 16;
    const v4 m0 = v_load(M), m1 = v_load(M + 16), m2 = v_load(M + 32), m3 = v_load(M + 48), k = v_load(M + 64);
    for (; n; n--, v += 24, o++) {
        __builtin_prefetch(v + 160); 
        v4 c = xyz1((const float *)(v + 8));
        v4 p = v_add(v_madd_l(v_madd_l(v_mul_l(m0, c, 0), m1, c, 1), m2, c, 2), m3), q = vf_wdiv(p);
        out(o, v_mul(st1((const float *)v), v_sel(q, v_dup(q, 0), 2)), v_ftoi_0(v_mul(bytes4(v + 20), k)), v_ftoi_4(v_sel(p, v_mul(p, q), 12)), 0xFFFF);
    }
}
/* the same for a batch that reaches behind the near plane or far beside the screen: the GPU cuts at the sides itself,
 * so only the triangles across the near plane are cut here. Returns the vertices these add, -1: too many */
static void one(GeoV *o, v4 p, v4 st, v4 col)
{
    v4 q = vf_wdiv(p);
    out(o, v_mul(st, v_sel(q, v_dup(q, 0), 2)), v_ftoi_0(col), v_ftoi_4(v_sel(p, v_mul(p, q), 12)), ~0u);
}
static int arena_cut(const GeoB *b, uint8_t *f, GeoV *o, int *any)
{
    static float clip[256][4] __attribute__((aligned(16)));
    const uint8_t *M = vu1_mem + 59 * 16, *v = (const uint8_t *)b + b->vert, *t = (const uint8_t *)b + b->tri;
    const v4 m0 = v_load(M), m1 = v_load(M + 16), m2 = v_load(M + 32), m3 = v_load(M + 48), k = v_load(M + 64);
    const float near_ = fabsf(((const float *)vu1_mem)[51 * 4 + 7]);
    uint32_t hit = 0; int x = 0;
    for (uint32_t i = 0; i < b->nv; i++) {
        const uint8_t *w = v + i * 24;
        __builtin_prefetch(w + 160);
        v4 c = xyz1((const float *)(w + 8)), p = v_add(v_madd_l(v_madd_l(v_mul_l(m0, c, 0), m1, c, 1), m2, c, 2), m3);
        v_store((uint8_t *)clip[i], p);
        one(o + i, p, st1((const float *)w), v_mul(bytes4(w + 20), k));
        hit |= f[i] = clip[i][2] > near_;
    }
    if (!(*any = hit != 0)) return 0;
    for (uint32_t i = 0; i < b->ntri; i++, t += 3) {
        if (!(f[t[0]] ^ f[t[1]]) && !(f[t[0]] ^ f[t[2]])) continue;
        v4 p[4], s[4], c[4]; int n = 0;
        for (int e = 0; e < 3; e++) {
            uint32_t a = t[e], d = t[(e + 1) % 3]; const uint8_t *va = v + a * 24, *vd = v + d * 24;
            v4 pa = v_load((uint8_t *)clip[a]), sa = st1((const float *)va), ca = v_mul(bytes4(va + 20), k);
            if (!f[a]) { p[n] = pa; s[n] = sa; c[n++] = ca; }
            if (f[a] == f[d]) continue;
            float h = (near_ - clip[a][2]) / (clip[d][2] - clip[a][2]);
            p[n] = v_add(pa, v_mul_s(v_sub(v_load((uint8_t *)clip[d]), pa), h));
            s[n] = v_add(sa, v_mul_s(v_sub(st1((const float *)vd), sa), h));
            c[n] = v_add(ca, v_mul_s(v_sub(v_mul(bytes4(vd + 20), k), ca), h)); n++;
        }
        for (int j = 2; j < n; j++) {
            if (x + 3 > GEO_EXTRA) return -1;
            one(o + b->nv + x, p[0], s[0], c[0]); one(o + b->nv + x + 1, p[j - 1], s[j - 1], c[j - 1]); one(o + b->nv + x + 2, p[j], s[j], c[j]);
            x += 3;
        }
    }
    return x;
}
typedef struct { v4 k2, lim, c0, c1, c2, c3; } Lit;
#ifdef __ARM_NEON__
#define ANY_T uint32x4_t
#define FLAG(f, m) vst1q_lane_u8(f, vreinterpretq_u8_u32(m), 0)
#else
#define ANY_T vfm
#define FLAG(f, m) (*(f) = (uint8_t)(m)[0])
#endif
VI_ ANY_T lit(GeoV *o, uint8_t *f, const float *st, v4 p, v4 l, const Lit *L)
{
    v4 q = vf_wdiv(p), s = v_sel(p, v_mul(p, q), 12);
    ANY_T m = vf_outside(s, v_sub(s, L->k2), L->lim);
    FLAG(f, m);
    l = v_max(l, v_zero());
    l = v_madd_l(v_madd_l(v_madd_l(v_mul_l(L->c0, l, 0), L->c1, l, 1), L->c2, l, 2), L->c3, l, 3);
    out(o, v_mul(st1(st), v_sel(q, v_dup(q, 0), 2)), v_ftoi_0(l), v_ftoi_4(s), 0xFFFF);
    return m;
}
static __attribute__((noinline)) int skin(const GeoB *b, uint8_t *f, GeoV *o)
{
    const uint8_t *K = vu1_mem + 51 * 16, *v = (const uint8_t *)b + b->vert, *bn = (const uint8_t *)b + b->bone;
    const Lit L = {v_load(K + 16), vf_limits(v_zero(), v_load(K + 16), v_load(K)), v_load(K + 9 * 16), v_load(K + 10 * 16), v_load(K + 11 * 16), v_load(K + 12 * 16)};
    ANY_T any = {0};
    for (uint32_t n = b->nv - b->n2; n; n--, v += 32, o++) {
        const uint8_t *m = vu1_mem + *bn++ * 16;
        __builtin_prefetch(v + 160);
        v4 p = xyz1((const float *)(v + 20)), l = xyz1((const float *)(v + 8));
        any |= lit(o, f++, (const float *)v, ROWS3(m, p), ROWS3(m + 64, l), &L);
    }
    for (uint32_t n = b->n2; n; n--, v += 40, o++) {
        const uint8_t *m = vu1_mem + bn[0] * 16, *r = vu1_mem + bn[1] * 16; bn += 2;
        __builtin_prefetch(v + 160);
        v4 p = xyz1((const float *)(v + 20)), l = xyz1((const float *)(v + 8));
        float w0 = ((const float *)v)[8], w1 = ((const float *)v)[9];
        v4 a = v_add(v_mul_s(ROWS3(m, p), w0), v_mul_s(ROWS3(r, p), w1));
        l = v_add(v_mul_s(ROWS3(r + 64, l), w1), v_mul_s(ROWS3(m + 64, l), w0));
        any |= lit(o, f++, (const float *)v, a, l, &L);
    }
#ifdef __ARM_NEON__
    return vgetq_lane_u32(any, 0) != 0;
#else
    return any[0] != 0;
#endif
}

/* ---- */
static uint8_t here[sizeof(GeoHead) + 256 + (256 + GEO_EXTRA) * sizeof(GeoV)] __attribute__((aligned(64)));
static uint8_t *room_here(uint32_t n) { (void)n; return here; }
static void draw_here(const GeoB *b, int flagged, uint32_t bytes) { (void)bytes; geo_draw(b, flagged, here); }
uint8_t *(*geo_room)(uint32_t) = room_here;
void (*geo_send)(const GeoB *, int, uint32_t) = draw_here;
void (*geo_sync)(void);

int geo_batch(int img, const uint32_t *w, uint32_t n, uint32_t tops)
{
    if (geo_off) return 0;
    GeoB *b = find(img, w, n, tops);
    if (!b || b->no) return 0;
    int cut = 0;
    if (img == 0) {
        int r = box(b);
        if (r > 0) { geo_stat.clipped++; cut = 1; }
        if (r < 0) { geo_stat.culled++; return 1; }
        memcpy(vu1_mem + 16, vu1_mem + b->mat * 16, 16); memcpy(vu1_mem + 0x301 * 16, vu1_mem + b->mat * 16, 16);
    }
    const uint32_t *T = (const uint32_t *)vu1_mem;
    if (T[0x300 * 4] != 1 || T[0x300 * 4 + 1] >> 28 != 1 || (T[0x300 * 4 + 1] >> 26 & 3) || (T[0x300 * 4 + 2] & 15) != 14 ||
        (T[57 * 4 + 2] & 0xFFF) != 0x412 || (T[58 * 4 + 2] & 0xFFF) != 0x412) return 0;
    uint32_t bytes = (uint32_t)GEO_BYTES(b, cut ? GEO_EXTRA : 0);
    uint8_t *d = geo_room(bytes);
    memcpy(d, vu1_mem + 0x300 * 16, 32); memcpy(d + 32, vu1_mem + 57 * 16, 32);
    GeoV *o = (GeoV *)(d + sizeof(GeoHead) + GEO_FLAGS(b));
    int flagged = 0;
    ((GeoHead *)d)->extra[0] = 0;
    if (cut) {
        int x = arena_cut(b, d + sizeof(GeoHead), o, &flagged);
        if (x < 0) return 0;
        ((GeoHead *)d)->extra[0] = (uint32_t)x; bytes = (uint32_t)GEO_BYTES(b, (uint32_t)x); flagged = flagged ? 2 : 0;
        if (!flagged) flagged = 3;                           /* only the coordinates differ */
    } else if (img == 0) arena((const uint8_t *)b + b->vert, b->nv, o);
    else flagged = skin(b, d + sizeof(GeoHead), o);
    geo_stat.drawn++;
    geo_send(b, flagged, bytes);
    return 1;
}

/* ---- the GS side */
uint32_t geo_packet(const GeoB *b, int flagged, const uint8_t *d, uint32_t *p)
{
    const GeoHead *h = (const GeoHead *)d; const uint8_t *fl = d + sizeof *h, *r = (const uint8_t *)b + b->raw + 8;
    const GeoV *v = (const GeoV *)(fl + GEO_FLAGS(b));
    uint32_t c[2], *p0 = p;
    memcpy(c, r - 8, 8);
    memcpy(p, h->tag, 32); p += 8;
    for (uint32_t s = 0; s < c[0] + 1; s++) {
        uint32_t n = s < c[0] ? *r++ : c[1] * 3;
        memcpy(p, h->tag[s < c[0] ? 2 : 3], 16);
        p[0] = s < c[0] ? n : c[1] | 0x8000;
        p += 4;
        for (uint32_t i = 0; i < n; i++, p += 12) {
            const GeoV *o = v + r[i];
            int adc = flagged && i >= 2 && (fl[r[i]] | fl[r[i - 1]] | fl[r[i - 2]]);
            if (flagged && i < 2) adc = 1;
            memcpy(p, &o->s, 12); p[3] = 0;
            for (int k = 0; k < 4; k++) p[4 + k] = o->c >> (8 * k) & 255;
            p[8] = (uint32_t)(int)(o->x * 16); p[9] = (uint32_t)(int)(o->y * 16); p[10] = (uint32_t)(o->z * 4294967296.f) << 4; p[11] = adc ? 0x8000 : 0;
        }
        r += n;
    }
    return (uint32_t)(p - p0) / 4;
}

/* djv_math.c - the game's functions that cost most in a match, written by hand.
 *
 * 1. The 4x4 matrix products (about 4000 calls a picture) with NEON. The translated originals serve the PC test program
 *    and addresses outside main memory. The VU0 registers are left as the originals do.
 * 2. Sine and cosine, quaternion to matrix, the resampler and the adder of the game's sound mixer: the same operations
 *    in the same order as the originals, on the PC too; --selftest compares them with the originals.
 *    On the Vita the two sound loops use NEON, which rounds to nearest where the PS2 cuts off. */
#include <string.h>
#include <math.h>
#include "hle.h"
#if defined(__arm__) && !defined(DJV_NO_NATIVE)
#include <arm_neon.h>
void GUEST_FN(djv_MatMul)(R5900Ctx *c); void GUEST_FN(djv_MatMulBy)(R5900Ctx *c); void GUEST_FN(djv_MatMove)(R5900Ctx *c);
#define VF(n) ((float *)&c->vu0.vf[n])
static inline float *at(uint32_t a) { return (float *)(hle_ram + (a & 0x01FFFFF0u)); }
static inline int ram(uint32_t a) { return (a >> 28) != 7 && (a & 0x0E000000u) == 0; }
static inline float32x4_t row(float32x4_t a, float32x4_t b, float32x4_t d, float32x4_t e, float32x4_t m, float32x4_t *acc)
{
    float32x4_t t = vmulq_lane_f32(a, vget_low_f32(m), 0);
    t = vmlaq_lane_f32(t, b, vget_low_f32(m), 1);
    *acc = t = vmlaq_lane_f32(t, d, vget_high_f32(m), 0);
    return vmlaq_lane_f32(t, e, vget_high_f32(m), 1);
}
static inline void product(R5900Ctx *c, float *out, const float *m, float32x4_t a, float32x4_t b, float32x4_t d, float32x4_t e)
{
    float32x4_t m0 = vld1q_f32(m), m1 = vld1q_f32(m + 4), m2 = vld1q_f32(m + 8), m3 = vld1q_f32(m + 12), acc;
    float32x4_t r0 = row(a, b, d, e, m0, &acc), r1 = row(a, b, d, e, m1, &acc), r2 = row(a, b, d, e, m2, &acc), r3 = row(a, b, d, e, m3, &acc);
    vst1q_f32(VF(1), m0); vst1q_f32(VF(2), m1); vst1q_f32(VF(3), m2); vst1q_f32(VF(4), m3);
    vst1q_f32(VF(5), a); vst1q_f32(VF(6), b); vst1q_f32(VF(7), d); vst1q_f32(VF(8), e);
    vst1q_f32(VF(9), r0); vst1q_f32(VF(10), r1); vst1q_f32(VF(11), r2); vst1q_f32(VF(12), r3);
    vst1q_f32((float *)&c->vu0.acc, acc);
    vst1q_f32(out, r0); vst1q_f32(out + 4, r1); vst1q_f32(out + 8, r2); vst1q_f32(out + 12, r3);
}
HLE_FN(djv_MatMul)                                         /* a0 = a1 x a2 */
{
    uint32_t o = ARG(0), m = ARG(1), n = ARG(2);
    if (!ram(o) || !ram(m) || !ram(n)) { GUEST_FN(djv_MatMul)(c); return; }
    const float *q = at(n);
    product(c, at(o), at(m), vld1q_f32(q), vld1q_f32(q + 4), vld1q_f32(q + 8), vld1q_f32(q + 12));
}
HLE_FN(djv_MatMulBy)                                       /* a0 = a0 x a1 */
{
    uint32_t o = ARG(0), n = ARG(1);
    if (!ram(o) || !ram(n)) { GUEST_FN(djv_MatMulBy)(c); return; }
    const float *q = at(n);
    product(c, at(o), at(o), vld1q_f32(q), vld1q_f32(q + 4), vld1q_f32(q + 8), vld1q_f32(q + 12));
}
HLE_FN(djv_MatMove)                                        /* a0 = a0 x translation a1 */
{
    uint32_t o = ARG(0), n = ARG(1);
    if (!ram(o) || !ram(n)) { GUEST_FN(djv_MatMove)(c); return; }
    const float32x4_t x = {1, 0, 0, 0}, y = {0, 1, 0, 0}, z = {0, 0, 1, 0};
    product(c, at(o), at(o), x, y, z, vsetq_lane_f32(1.f, vld1q_f32(at(n)), 3));
}
#else
void GUEST_FN(djv_MatMul)(R5900Ctx *c); void GUEST_FN(djv_MatMulBy)(R5900Ctx *c); void GUEST_FN(djv_MatMove)(R5900Ctx *c);
HLE_FN(djv_MatMul) { GUEST_FN(djv_MatMul)(c); }
HLE_FN(djv_MatMulBy) { GUEST_FN(djv_MatMulBy)(c); }
HLE_FN(djv_MatMove) { GUEST_FN(djv_MatMove)(c); }
#endif

/* ------------------------------------------------------------------ 2 */
void GUEST_FN(djv_Cos)(R5900Ctx *c); void GUEST_FN(djv_Sin)(R5900Ctx *c); void GUEST_FN(djv_QuatMat)(R5900Ctx *c);
void GUEST_FN(djv_Resample)(R5900Ctx *c); void GUEST_FN(djv_MixAdd)(R5900Ctx *c);
static inline int in_ram(uint32_t a, uint32_t n) { return a < hle_ram_end && n <= hle_ram_end - a; }
#define RP(a) (hle_ram + (a))
/* main memory or the scratchpad (0x70000000: where the game mixes its sound); NULL: anything else */
static inline uint8_t *mem(uint32_t a, uint32_t n)
{
    uint32_t s = a - 0x70000000u;
    if (in_ram(a, n)) return RP(a);
    return s < HLE_SPR_SIZE && n <= HLE_SPR_SIZE - s ? hle_spr + s : NULL;
}
#define SINCOS 0x1E25E80u                                    /* where the originals leave (cosine, sine, 0, 0) */
#define SINCOS_K 0x25D570u                                   /* four factors of the series */
static inline float sincos_(R5900Ctx *c, int gp)             /* returns the sine of pi/2 - |x| */
{
    float x = FARG(0), z = 0.f, k, s, r, k0, k1, k2, k3, y; float *o = (float *)RP(SINCOS); const float *p = (const float *)RP(SINCOS_K);
    memcpy(&k, RP((uint32_t)c->r[28].d[0] + (uint32_t)gp), 4);
    int neg = x < z;
    x = neg ? k + x : k - x;
    s = x * x;
    k0 = p[0] * x * s * s; k1 = p[1] * x * s * s; k2 = p[2] * x * s * s; k3 = p[3] * x * s;
    k1 = k1 * s; k0 = k0 * s * s;
    r = x + k3; r = r + k2; r = r + k1; r = r + k0; r = z + r;
    y = sqrtf(fabsf(1.f - r * r));
    o[0] = neg ? z - y : z + y; o[1] = r; o[2] = o[3] = z;
    return r;
}
#ifndef HLE_VITA
extern int hle_selftest_pending; void hle_selftest_run(R5900Ctx *c);
#define SELFTEST if (hle_selftest_pending) { hle_selftest_pending = 0; hle_selftest_run(c); }
#else
#define SELFTEST
#endif
HLE_FN(djv_Cos) { SELFTEST sincos_(c, -29144); FRET(((float *)RP(SINCOS))[0]); }
HLE_FN(djv_Sin) { FRET(sincos_(c, -29140)); }
HLE_FN(djv_QuatMat)                                        /* a0: 4x4 matrix, a1: x y z w */
{
    uint32_t a = ARG(0), b = ARG(1);
    if (!in_ram(a, 64) || !in_ram(b, 16) || ((a | b) & 3) || (b < a + 64 && a < b + 16)) { GUEST_FN(djv_QuatMat)(c); return; }
    const float *q = (const float *)RP(b); float *o = (float *)RP(a), x = q[0], y = q[1], z = q[2], w = q[3];
    float xx = x * x, yy = y * y, zz = z * z, xy = x * y, xz = x * z, yz = y * z, wx = w * x, wy = w * y, wz = w * z, t;
    t = yy + zz; o[0] = 1.f - (t + t);
    t = xy - wz; o[1] = t + t;
    t = xz + wy; o[2] = t + t;
    t = xy + wz; o[4] = t + t;
    t = xx + zz; o[5] = 1.f - (t + t);
    t = yz - wx; o[6] = t + t;
    t = xz - wy; o[8] = t + t;
    t = yz + wx; o[9] = t + t;
    t = xx + yy; o[10] = 1.f - (t + t);
    o[3] = o[7] = o[11] = o[12] = o[13] = o[14] = 0.f; o[15] = 1.f;
}
HLE_FN(djv_MixAdd)                                         /* a2[] += a1[] x f12, a0 samples (in sixteens) */
{
    SELFTEST
    uint32_t n = (ARG(0) + 15) & ~15u, s = ARG(1), d = ARG(2);
    const float *p; float *o, g = FARG(0);
    if (!n || n > 0x10000 || (ARG(0) & 15) || ((s | d) & 15) || !(p = (const float *)mem(s, n * 4)) || !(o = (float *)mem(d, n * 4))) { GUEST_FN(djv_MixAdd)(c); return; }
#ifdef __ARM_NEON__
    for (; n; n -= 16, p += 16, o += 16) {
        __builtin_prefetch(p + 32); __builtin_prefetch(o + 32, 1);
        vst1q_f32(o, vmlaq_n_f32(vld1q_f32(o), vld1q_f32(p), g)); vst1q_f32(o + 4, vmlaq_n_f32(vld1q_f32(o + 4), vld1q_f32(p + 4), g));
        vst1q_f32(o + 8, vmlaq_n_f32(vld1q_f32(o + 8), vld1q_f32(p + 8), g)); vst1q_f32(o + 12, vmlaq_n_f32(vld1q_f32(o + 12), vld1q_f32(p + 12), g));
    }
#else
    for (uint32_t i = 0; i < n; i++) o[i] = o[i] + p[i] * g;
#endif
    c->r[2].d[0] = c->r[6].d[0];
}
/* a0: a voice {.., 8: where its samples come from, 1A: a byte for that, 1C: step (16.16), 20: position, 24: running,
 * 26: samples to look back, 28: the last four samples}, a1: samples wanted, a2: room for the input, a3: output */
struct Voice { uint32_t a0, a4, src, ac[3]; uint8_t b18, b19, chan, b1b; uint32_t step, pos; int16_t run, back; uint32_t last[4]; };
HLE_FN(djv_Resample)
{
    uint32_t a = ARG(0), n = ARG(1), in = ARG(2), out = ARG(3), m = (n + 15) & ~15u;
    struct Voice *v = (struct Voice *)RP(a); uint8_t *ip, *op;
    if (!in_ram(a, sizeof *v) || (a & 3) || !n || n > 0x4000 || (n & 15) || v->step == 0x10000 || v->step > 0x100000 || (in & 3) || (out & 15)) goto original;
    uint64_t end = (uint64_t)v->step * n + v->pos;
    if (end >> 32 || v->back < 0 || v->back > 4 || !(ip = mem(in, (uint32_t)(end >> 16) * 4 + 64)) || !(op = mem(out, m * 4))) goto original;
    int32_t want = (int32_t)(end >> 16);
    if (!v->run) {
        want += 4 - v->back;
        memset(ip, 0, 4u * (uint32_t)v->back); in += 4u * (uint32_t)v->back; ip += 4 * v->back;
    } else { memcpy(ip, v->last, 16); in += 16; ip += 16; }
    if (want > 0 && v->src) {                                /* the source writes (or finds) its next samples */
        uint32_t fn; memcpy(&fn, RP(v->src), 4);
        int32_t got = (int32_t)hle_call(c, fn, 5, v->src, (uint32_t)want, out, in, (uint32_t)v->chan);
        if (got <= 0) { if (!v->run) v->run = 1; memset(v->last, 0, 16); RET(got); return; }
    }
    if (v->run) ip -= 4 * (4 - v->back); else v->run = 1;
    const float *p = (const float *)ip; float *o = (float *)op; uint32_t t = v->pos, st = v->step;
#ifdef __ARM_NEON__
    uint32x4_t ph = {t, t + st, t + 2 * st, t + 3 * st}; const uint32x4_t dp = vdupq_n_u32(4 * st), lo = vdupq_n_u32(0xFFFF);
    for (uint32_t i = 0; i < m; i += 4, o += 4) {
        const float *q0 = p + (t >> 16), *q1 = p + ((t + st) >> 16), *q2 = p + ((t + 2 * st) >> 16), *q3 = p + ((t + 3 * st) >> 16);
        float32x4x2_t ab = vuzpq_f32(vcombine_f32(vld1_f32(q0), vld1_f32(q1)), vcombine_f32(vld1_f32(q2), vld1_f32(q3)));
        vst1q_f32(o, vmlaq_f32(ab.val[0], vsubq_f32(ab.val[1], ab.val[0]), vcvtq_n_f32_u32(vandq_u32(ph, lo), 16)));
        ph = vaddq_u32(ph, dp); t += 4 * st;
    }
#else
    for (uint32_t i = 0; i < m; i++, t += st) { const float *q = p + (t >> 16); o[i] = (q[1] - q[0]) * ((float)(int)(t & 0xFFFF) * (1.f / 65536)) + q[0]; }
#endif
    memcpy(v->last, p + ((int32_t)(t >> 16) - v->back), 16);
    v->pos = t & 0xFFFF;
    RET(n);
    return;
original:
    GUEST_FN(djv_Resample)(c);
}

#ifndef HLE_VITA
/* --selftest: both versions on made-up data */
static uint32_t rnd(void) { static uint32_t s = 1; s = s * 1664525u + 1013904223u; return s >> 8; }
static float rndf(float k) { return ((int)(rnd() & 0xFFFF) - 0x8000) * k / 0x8000; }
static float worst;
static int same(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i += 4) { uint32_t x, y; memcpy(&x, a + i, 4); memcpy(&y, b + i, 4); 
        if (x == y || !((x | y) & 0x7FFFFFFFu)) continue;
#ifdef __ARM_NEON__
        float v, w; memcpy(&v, a + i, 4); memcpy(&w, b + i, 4);
        float d = fabsf(v - w) / fmaxf(65536.f, fmaxf(fabsf(v), fabsf(w)));      /* against the largest step of a sample */
        if (d > worst) worst = d;
        if (d <= 3.f / 8388608) continue;                    /* three times the last digit */
#endif
        return 0;
    }
    return 1;
}
void hle_selftest_run(R5900Ctx *c)
{
    static const char *const name[5] = {"cosine", "sine", "quaternion", "adder", "resampler"};
    enum { M = 0x1800000, N = 0x20000 };
    static uint8_t before[N], keep[N], got[N], spr[3][HLE_SPR_SIZE]; int bad[5] = {0}, runs = 20000, orig = 0;
    R5900Ctx c0 = *c, c1; uint8_t sc[16]; memcpy(sc, RP(SINCOS), 16); memcpy(before, RP(M), N); memcpy(spr[0], hle_spr, HLE_SPR_SIZE);
    for (int k = 0; k < runs; k++) {
        int f = k % 5;
        *c = c0;
        for (uint32_t i = 0; i < N; i += 4) if (!k || f == 2 || f >= 3) { if (k > 4 && i >= 0x2000) break; float v = rndf(f == 2 ? 1.f : 32768.f); memcpy(RP(M + i), &v, 4); }
        c->r[4].d[0] = M; c->r[5].d[0] = M + 0x100; c->r[6].d[0] = M + 0x10000; c->r[7].d[0] = M + 0x18000; c->fpr[12].f = f < 2 ? rndf(3.1415927f) : rndf(1.f);
        if (f == 3) { c->r[4].d[0] = 16 * (1 + rnd() % 32); c->r[5].d[0] = M + 0x1000; }
        if (f == 4) {
            struct Voice *v = (struct Voice *)RP(M);
            v->src = 0; v->step = rnd() % 0x20000 + 1; v->pos = rnd() & 0xFFFF; v->run = rnd() & 1; v->back = (int16_t)(rnd() % 5);
            for (int i = 0; i < 4; i++) { float x = rndf(32768.f); memcpy(&v->last[i], &x, 4); }
            c->r[5].d[0] = 16 * (1 + rnd() % 32); c->r[6].d[0] = M + 0x10000 + 16 * (rnd() % 16);
        }
        if (f >= 3) for (uint32_t i = 0x10000; i < 0x12000; i += 4) { float x = rndf(32768.f); memcpy(RP(M + i), &x, 4); }   /* the adder's results would grow */
        if (k / 5 & 1) c->r[6].d[0] = f == 3 ? 0x70002900u : f == 4 ? 0x70000000u : c->r[6].d[0];
        memcpy(hle_spr, RP(M + 0x3000), HLE_SPR_SIZE); memcpy(spr[1], hle_spr, HLE_SPR_SIZE);
        memcpy(keep, RP(M), N); c1 = *c;
        switch (f) { case 0: GUEST_FN(djv_Cos)(c); break; case 1: GUEST_FN(djv_Sin)(c); break; case 2: GUEST_FN(djv_QuatMat)(c); break; case 3: GUEST_FN(djv_MixAdd)(c); break; default: GUEST_FN(djv_Resample)(c); }
        memcpy(got, RP(M), N); memcpy(spr[2], hle_spr, HLE_SPR_SIZE); uint8_t s0[16]; memcpy(s0, RP(SINCOS), 16); uint32_t f0 = c->fpr[0].u, v0 = (uint32_t)c->r[2].d[0];
        memcpy(RP(M), keep, N); memcpy(hle_spr, spr[1], HLE_SPR_SIZE); *c = c1;
        switch (f) { case 0: hle_fn_djv_Cos(c); break; case 1: hle_fn_djv_Sin(c); break; case 2: hle_fn_djv_QuatMat(c); break; case 3: hle_fn_djv_MixAdd(c); break; default: hle_fn_djv_Resample(c); }
        int ok = same(got, RP(M), N) && same(spr[2], hle_spr, HLE_SPR_SIZE) && same(s0, RP(SINCOS), 16) && (f > 1 || f0 == c->fpr[0].u) && (f < 3 || v0 == (uint32_t)c->r[2].d[0]);
        bad[f] += !ok; orig += !memcmp(got, keep, N) && !memcmp(spr[2], spr[1], HLE_SPR_SIZE) && f > 1;
    }
    for (int f = 0; f < 5; f++) LOG("math check: %s: %d of %d differ\n", name[f], bad[f], runs / 5);
    LOG("math check: %d runs changed nothing; largest difference %.2f of the last digit\n", orig, worst * 8388608);
    memcpy(RP(M), before, N); memcpy(hle_spr, spr[0], HLE_SPR_SIZE); memcpy(RP(SINCOS), sc, 16); *c = c0;
}
#endif

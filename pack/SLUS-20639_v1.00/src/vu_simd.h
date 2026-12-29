/* vu_simd.h - the 4-lane vector operations of the translated VU1 microprograms: NEON on the Vita, GCC vectors on a PC.
 * Lane masks: x = 8 ... w = 1, as in the instructions. */
#ifndef VU_SIMD_H
#define VU_SIMD_H
#include "ps2gfx.h"
#include <math.h>
#define VI_ static inline __attribute__((always_inline))
/* the game's programs never leave the data memory (VU_MEMCHECK counts it on a PC), so the address is not wrapped */
#ifdef VU_MEMCHECK
extern uint64_t vu_mem_out;
#define MP(p, n) (vu_mem_out += (uint32_t)((p) + (n) * 16 - vu1_mem) > 0x3FF0, (p) + (n) * 16)
#define MQ(a) (vu_mem_out += (uint32_t)(a) > 0x3FF, vu1_mem + ((uint32_t)(a) & 0x3FF) * 16)
#else
#define MP(p, n) ((p) + (n) * 16)
#define MQ(a) (vu1_mem + (int32_t)(a) * 16)
#endif
VI_ float v_bits(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
VI_ uint32_t v_tobits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
void vu1_bad_jump(int to);
#if defined(__ARM_NEON__) || defined(__ARM_NEON)
#include <arm_neon.h>
typedef float32x4_t v4;
VI_ v4 v_load(const void *p) { return vld1q_f32((const float *)p); }
VI_ void v_store(void *p, v4 v) { vst1q_f32((float *)p, v); }
VI_ v4 v_zero(void) { return vdupq_n_f32(0); }
VI_ v4 v_unit(void) { return vsetq_lane_f32(1.f, vdupq_n_f32(0), 3); }
VI_ v4 v_ints(int i) { return vreinterpretq_f32_s32(vdupq_n_s32(i)); }
#define V_LN(b, k) ((k) < 2 ? vget_low_f32(b) : vget_high_f32(b))
#define v_add(a, b) vaddq_f32(a, b)
#define v_sub(a, b) vsubq_f32(a, b)
#define v_mul(a, b) vmulq_f32(a, b)
#define v_madd(c, a, b) vmlaq_f32(c, a, b)
#define v_msub(c, a, b) vmlsq_f32(c, a, b)
#define v_dup(b, k) vdupq_lane_f32(V_LN(b, k), (k) & 1)
#define v_add_l(a, b, k) vaddq_f32(a, v_dup(b, k))
#define v_sub_l(a, b, k) vsubq_f32(a, v_dup(b, k))
#define v_mul_l(a, b, k) vmulq_lane_f32(a, V_LN(b, k), (k) & 1)
#define v_madd_l(c, a, b, k) vmlaq_lane_f32(c, a, V_LN(b, k), (k) & 1)
#define v_msub_l(c, a, b, k) vmlsq_lane_f32(c, a, V_LN(b, k), (k) & 1)
#define v_add_s(a, s) vaddq_f32(a, vdupq_n_f32(s))
#define v_sub_s(a, s) vsubq_f32(a, vdupq_n_f32(s))
#define v_mul_s(a, s) vmulq_n_f32(a, s)
#define v_madd_s(c, a, s) vmlaq_n_f32(c, a, s)
#define v_msub_s(c, a, s) vmlsq_n_f32(c, a, s)
#define v_max(a, b) vmaxq_f32(a, b)
#define v_mini(a, b) vminq_f32(a, b)
VI_ v4 v_abs(v4 a) { return vabsq_f32(a); }
VI_ v4 v_mr32(v4 a) { return vextq_f32(a, a, 1); }
#define v_itof_0(a) vcvtq_f32_s32(vreinterpretq_s32_f32(a))
#define v_itof_4(a) vcvtq_n_f32_s32(vreinterpretq_s32_f32(a), 4)
#define v_itof_12(a) vcvtq_n_f32_s32(vreinterpretq_s32_f32(a), 12)
#define v_itof_15(a) vcvtq_n_f32_s32(vreinterpretq_s32_f32(a), 15)
#define v_ftoi_0(a) vreinterpretq_f32_s32(vcvtq_s32_f32(a))
#define v_ftoi_4(a) vreinterpretq_f32_s32(vcvtq_n_s32_f32(a, 4))
#define v_ftoi_12(a) vreinterpretq_f32_s32(vcvtq_n_s32_f32(a, 12))
#define v_ftoi_15(a) vreinterpretq_f32_s32(vcvtq_n_s32_f32(a, 15))
/* lanes stay in the NEON registers: no trip through the integer ones */
VI_ float32x2_t v_sel2(float32x2_t o, float32x2_t n, const int m)      /* m: 2 = lane 0, 1 = lane 1 */
{
    if (m == 3) return n;
    if (m == 0) return o;
    const uint32x2_t t = vreinterpret_u32_u64(vcreate_u64(0xFFFFFFFFull));
    return m == 2 ? vbsl_f32(t, n, o) : vbsl_f32(t, o, n);
}
VI_ v4 v_sel(v4 o, v4 n, const int m)
{
    if (m == 15) return n;
    return vcombine_f32(v_sel2(vget_low_f32(o), vget_low_f32(n), m >> 2), v_sel2(vget_high_f32(o), vget_high_f32(n), m & 3));
}
VI_ void v_store_m(void *p, v4 v, const int m)
{
    float *f = (float *)p;
    if (m == 14) { vst1_f32(f, vget_low_f32(v)); vst1q_lane_f32(f + 2, v, 2); return; }
    if (m == 12) { vst1_f32(f, vget_low_f32(v)); return; }
    if (m == 3) { vst1_f32(f + 2, vget_high_f32(v)); return; }
    if (m & 8) vst1q_lane_f32(f, v, 0);
    if (m & 4) vst1q_lane_f32(f + 1, v, 1);
    if (m & 2) vst1q_lane_f32(f + 2, v, 2);
    if (m & 1) vst1q_lane_f32(f + 3, v, 3);
}
#define v_lane(a, k) vget_lane_f32(V_LN(a, k), (k) & 1)
#define v_lane_u(a, k) vgetq_lane_u32(vreinterpretq_u32_f32(a), k)
VI_ int v_clip(v4 a, v4 b)                                    /* bits 0-5: x > w, x < -w, y ... */
{
    static const uint32_t bp[4] = {1, 4, 16, 0};       /* a negative one: the bit above */
    uint32x4_t m = vcagtq_f32(a, v_dup(b, 3)), sg = vshrq_n_u32(vreinterpretq_u32_f32(a), 31);
    uint32x4_t r = vandq_u32(vshlq_u32(vld1q_u32(bp), vreinterpretq_s32_u32(sg)), m);
    uint32x2_t s = vorr_u32(vget_low_u32(r), vget_high_u32(r));
    return (int)vget_lane_u32(vpadd_u32(s, s), 0);
}
VI_ v4 v_opmula(v4 a, v4 b)
#else
typedef float v4 __attribute__((vector_size(16), aligned(16), may_alias));
typedef int32_t v4i __attribute__((vector_size(16), aligned(16), may_alias));
VI_ v4 v_load(const void *p) { return *(const v4 *)p; }
VI_ void v_store(void *p, v4 v) { *(v4 *)p = v; }
VI_ v4 v_all(float f) { return (v4){f, f, f, f}; }
VI_ v4 v_zero(void) { return v_all(0); }
VI_ v4 v_unit(void) { return (v4){0, 0, 0, 1}; }
VI_ v4 v_ints(int i) { return (v4)(v4i){i, i, i, i}; }
#define v_dup(b, k) v_all((b)[k])
#define v_add(a, b) ((a) + (b))
#define v_sub(a, b) ((a) - (b))
#define v_mul(a, b) ((a) * (b))
#define v_madd(c, a, b) ((c) + (a) * (b))
#define v_msub(c, a, b) ((c) - (a) * (b))
VI_ v4 v_max(v4 a, v4 b) { v4i m = a > b; return (v4)(((v4i)a & m) | ((v4i)b & ~m)); }
VI_ v4 v_mini(v4 a, v4 b) { v4i m = a > b; return (v4)(((v4i)b & m) | ((v4i)a & ~m)); }
#define v_add_l(a, b, k) v_add(a, v_dup(b, k))
#define v_sub_l(a, b, k) v_sub(a, v_dup(b, k))
#define v_mul_l(a, b, k) v_mul(a, v_dup(b, k))
#define v_madd_l(c, a, b, k) v_madd(c, a, v_dup(b, k))
#define v_msub_l(c, a, b, k) v_msub(c, a, v_dup(b, k))
#define v_add_s(a, s) v_add(a, v_all(s))
#define v_sub_s(a, s) v_sub(a, v_all(s))
#define v_mul_s(a, s) v_mul(a, v_all(s))
#define v_madd_s(c, a, s) v_madd(c, a, v_all(s))
#define v_msub_s(c, a, s) v_msub(c, a, v_all(s))
VI_ v4 v_abs(v4 a) { return (v4)((v4i)a & (v4i){0x7FFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF}); }
VI_ v4 v_mr32(v4 a) { return (v4){a[1], a[2], a[3], a[0]}; }
VI_ v4 v_itof(v4 a, float s) { v4i i = (v4i)a; return (v4){(float)i[0] / s, (float)i[1] / s, (float)i[2] / s, (float)i[3] / s}; }
VI_ int v_f2i(float f) { return f >= 2147483648.f ? 0x7FFFFFFF : f <= -2147483648.f ? (int)0x80000000 : (int)f; }
VI_ v4 v_ftoi(v4 a, float s) { return (v4)(v4i){v_f2i(a[0] * s), v_f2i(a[1] * s), v_f2i(a[2] * s), v_f2i(a[3] * s)}; }
#define v_itof_0(a) v_itof(a, 1.f)
#define v_itof_4(a) v_itof(a, 16.f)
#define v_itof_12(a) v_itof(a, 4096.f)
#define v_itof_15(a) v_itof(a, 32768.f)
#define v_ftoi_0(a) v_ftoi(a, 1.f)
#define v_ftoi_4(a) v_ftoi(a, 16.f)
#define v_ftoi_12(a) v_ftoi(a, 4096.f)
#define v_ftoi_15(a) v_ftoi(a, 32768.f)
VI_ v4 v_sel(v4 o, v4 n, int m) { return (v4){m & 8 ? n[0] : o[0], m & 4 ? n[1] : o[1], m & 2 ? n[2] : o[2], m & 1 ? n[3] : o[3]}; }
VI_ void v_store_m(void *p, v4 v, int m) { uint32_t *f = (uint32_t *)p; v4i i = (v4i)v; for (int k = 0; k < 4; k++) if (m & (8 >> k)) f[k] = (uint32_t)i[k]; }
#define v_lane(a, k) ((a)[k])
#define v_lane_u(a, k) ((uint32_t)((v4i)(a))[k])
VI_ int v_clip(v4 a, v4 b)
{
    float w = fabsf(b[3]); int c = 0;
    for (int i = 0; i < 3; i++) { if (a[i] > w) c |= 1 << (2 * i); if (a[i] < -w) c |= 2 << (2 * i); }
    return c;
}
VI_ v4 v_opmula(v4 a, v4 b)
#endif
{ v4 x = v_zero(); float r[4] __attribute__((aligned(16))) = {v_lane(a, 1) * v_lane(b, 2), v_lane(a, 2) * v_lane(b, 0), v_lane(a, 0) * v_lane(b, 1), 0}; (void)x; return v_load(r); }
VI_ v4 v_opmsub(v4 c, v4 a, v4 b) { return v_sub(c, v_opmula(a, b)); }
#define v_max_l(a, b, k) v_max(a, v_dup(b, k))
#define v_mini_l(a, b, k) v_mini(a, v_dup(b, k))
VI_ float v_divf(float a, float b)
{
    if (b == 0.f) return v_bits(((v_tobits(a) ^ v_tobits(b)) & 0x80000000u) | 0x7F7FFFFFu);
    return a / b;
}
#define v_div(a, i, b, j) v_divf(v_lane(a, i), v_lane(b, j))
#define v_sqrt(a, i, b, j) sqrtf(fabsf(v_lane(b, j)))
#define v_rsqrt(a, i, b, j) v_divf(v_lane(a, i), sqrtf(fabsf(v_lane(b, j))))
#endif

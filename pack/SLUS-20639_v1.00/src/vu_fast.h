/* vu_fast.h - the two vertex loops that cost most in a match, written by hand; convert/vu1_to_c.py puts a call where it
 * finds them (by the hash of the loop). Same results as the instruction-by-instruction translation (DJV_VUCHK=1).
 *
 * A vertex is 3 quadwords (texture coordinates, normal, position) and becomes 3 quadwords for the GIF (texture
 * coordinates / w, colour, screen position); the word after the texture coordinates turns into the "do not draw" mark.
 * A bone matrix is 8 quadwords: 4 rows for positions, 4 for normals. */
#ifndef VU_FAST_H
#define VU_FAST_H
#include "vu_simd.h"
#define ROWS(m, v) v_madd_l(v_madd_l(v_madd_l(v_mul_l(v_load(m), v, 0), v_load((m) + 16), v, 1), v_load((m) + 32), v, 2), v_load((m) + 48), v, 3)
#ifdef __ARM_NEON__
VI_ v4 vf_limits(v4 k1, v4 k2, v4 k3)                         /* |k3.w| |k3.w| |k2.w| |k1.w| */
{
    float32x2_t a = vdup_lane_f32(vget_high_f32(k3), 1), b = vtrn_f32(vdup_lane_f32(vget_high_f32(k2), 1), vdup_lane_f32(vget_high_f32(k1), 1)).val[0];
    return vabsq_f32(vcombine_f32(a, b));
}
/* all ones when |d.x| or |d.y| or z or -z is over its limit */
VI_ uint32x4_t vf_outside(v4 s, v4 d, v4 lim)
{
    const float32x2_t pm = vreinterpret_f32_u64(vcreate_u64(0xBF8000003F800000ull));
    uint32x4_t m = vcgtq_f32(vcombine_f32(vabs_f32(vget_low_f32(d)), vmul_lane_f32(pm, vget_high_f32(s), 0)), lim);
    uint32x2_t o = vorr_u32(vget_low_u32(m), vget_high_u32(m));
    o = vpmax_u32(o, o);
    return vcombine_u32(o, o);
}
#define vf_pick(m, a, b) vbslq_f32(m, a, b)
VI_ v4 vf_word3(v4 v, v4 w) { return v_sel(v, w, 1); }
VI_ v4 vf_wdiv(v4 p)                                          /* 1 / p.w in both lanes of the lower half, never infinite */
{
    const float32x2_t big = vdup_n_f32(3.40282347e+38f);
    float32x2_t q = vdup_n_f32(1.f / vgetq_lane_f32(p, 3));
    q = vmax_f32(vmin_f32(q, big), vneg_f32(big));
    return vcombine_f32(q, q);
}
#else
typedef v4i vfm;
VI_ v4 vf_limits(v4 k1, v4 k2, v4 k3) { return v_abs((v4){k3[3], k3[3], k2[3], k1[3]}); }
VI_ vfm vf_outside(v4 s, v4 d, v4 lim)
{
    v4 a = v_abs(d);
    v4i m = (v4){a[0], a[1], s[2], -s[2]} > lim;
    int o = m[0] | m[1] | m[2] | m[3];
    return (vfm){o, o, o, o};
}
VI_ v4 vf_pick(vfm m, v4 a, v4 b) { return (v4)(((v4i)a & m) | ((v4i)b & ~m)); }
VI_ v4 vf_word3(v4 v, v4 w) { return v_sel(v, w, 1); }
VI_ v4 vf_wdiv(v4 p) { return v_all(v_divf(1.f, p[3])); }
#endif

/* p, l: position and light, both already through the bone matrices */
VI_ void vf_finish(uint8_t *r, v4 p, v4 l, int keep_st, v4 mark, v4 k2, v4 lim, v4 c0, v4 c1, v4 c2, v4 c3)
{
    v4 q = vf_wdiv(p), st = v_load(r), o;
    v4 s = v_sel(p, v_mul(p, q), 12);
#ifdef __ARM_NEON__
    uint32x4_t out = vf_outside(s, v_sub(s, k2), lim);
#else
    vfm out = vf_outside(s, v_sub(s, k2), lim);
#endif
    l = v_max(l, v_zero());
    l = v_madd_l(v_madd_l(v_madd_l(v_mul_l(c0, l, 0), c1, l, 1), c2, l, 2), c3, l, 3);
    o = v_mul(st, q);
    v_store(r, vf_pick(out, vf_word3(keep_st ? st : o, mark), vf_word3(o, v_zero())));
    v_store(r + 16, vf_pick(out, v_load(r + 16), v_ftoi_0(l)));
    v_store(r + 32, vf_pick(out, v_load(r + 32), v_ftoi_4(s)));
}
/* one bone a vertex; returns the next vertex */
static int __attribute__((noinline)) vu_skin1(int at, int n, int mark, const v4 *k, const v4 *c)
{
    uint8_t *r = MQ(at);
    v4 k2 = k[1], lim = vf_limits(k[0], k[1], k[2]), c0 = c[0], c1 = c[1], c2 = c[2], c3 = c[3], mk = v_ints((uint16_t)mark);
    at += 3 * n;
    if ((r - vu1_mem) / 16 + 3 * n > 0x400) n = (0x400 - (int)(r - vu1_mem) / 16) / 3;   /* never past the end of the memory */
    for (; n > 0; n--, r += 48) {
        const uint8_t *m = MQ(((int16_t *)r)[6]);
        v4 v = v_load(r + 32), p = ROWS(m, v);
        v = v_load(r + 16);
        v4 l = ROWS(m + 64, v);
        vf_finish(r, p, l, 1, mk, k2, lim, c0, c1, c2, c3);
    }
    return at;
}
/* two bones with weights: a fourth quadword (matrix, weight, matrix, weight) */
static int __attribute__((noinline)) vu_skin2(int at, int n, int mark, const v4 *k, const v4 *c)
{
    uint8_t *r = MQ(at);
    v4 k2 = k[1], lim = vf_limits(k[0], k[1], k[2]), c0 = c[0], c1 = c[1], c2 = c[2], c3 = c[3], mk = v_ints((uint16_t)mark);
    at += 4 * n;
    if ((r - vu1_mem) / 16 + 4 * n > 0x400) n = (0x400 - (int)(r - vu1_mem) / 16) / 4;   /* never past the end of the memory */
    for (; n > 0; n--, r += 64) {
        const uint8_t *a = MQ(((int16_t *)r)[24]), *b = MQ(((int16_t *)r)[28]);
        v4 w = v_load(r + 48), v = v_load(r + 32);
        v4 p = v_mul_l(ROWS(a, v), w, 1);
        p = v_add(p, v_mul_l(ROWS(b, v), w, 3));
        v = v_load(r + 16);
        v4 l = v_mul_l(ROWS(a + 64, v), w, 1);
        l = v_add(v_mul_l(ROWS(b + 64, v), w, 3), l);
        vf_finish(r, p, l, 0, mk, k2, lim, c0, c1, c2, c3);
    }
    return at;
}
#endif

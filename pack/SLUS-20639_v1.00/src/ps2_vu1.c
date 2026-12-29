/* ps2_vu1.c - VU1 interpreter: the reference for the translated microprograms. One instruction pair per cycle; FMAC
 * results after 4 cycles (readers stall), MAC / status / clip flags read by the flag instructions are those of
 * instructions issued at least 4 cycles before, Q and P appear when their unit finishes, a branch right after an
 * integer operation sees the register's old value. The FPU must round toward zero with denormals flushed. */
#include "hle.h"
#include "ps2gfx.h"
#ifdef VU_MEMCHECK
uint64_t vu_mem_out;
#endif
#include <math.h>
#include <stdlib.h>
#if defined(__SSE2__)
#include <xmmintrin.h>
#define FP_ENTER unsigned fpm = _mm_getcsr(); _mm_setcsr((fpm & ~0x603Fu) | 0xE040)      /* toward zero, FTZ, DAZ */
#define FP_LEAVE _mm_setcsr(fpm)
#elif defined(__arm__)
#define FP_ENTER uint32_t fpm; __asm__ volatile("vmrs %0, fpscr" : "=r"(fpm)); \
    __asm__ volatile("vmsr fpscr, %0" : : "r"(fpm | 0x01C00000u))
#define FP_LEAVE __asm__ volatile("vmsr fpscr, %0" : : "r"(fpm))
#endif

Vu1 vu1;
uint8_t vu1_mem[0x4000 + 16] __attribute__((aligned(16)));
uint8_t vu1_code[0x4000] __attribute__((aligned(16)));
uint32_t vu1_code_gen = 1;

static inline float fl(uint32_t v)                           /* operand: no denormals, no infinities */
{
    uint32_t e = v & 0x7F800000u;
    if (!e) v &= 0x80000000u; else if (e == 0x7F800000u) v = (v & 0x80000000u) | 0x7F7FFFFFu;
    float f; memcpy(&f, &v, 4); return f;
}
static inline uint32_t bits(float f)
{
    uint32_t v; memcpy(&v, &f, 4);
    uint32_t e = v & 0x7F800000u;
    if (!e) return v & 0x80000000u;
    if (e == 0x7F800000u) return (v & 0x80000000u) | 0x7F7FFFFFu;
    return v;
}
#define FS ((up >> 11) & 31)
#define FT ((up >> 16) & 31)
#define FD ((up >> 6) & 31)
#define DEST ((up >> 21) & 15)                                /* x = 8 ... w = 1 */

static uint32_t rdy[32][4];                                   /* cycle a lane becomes readable */
static uint32_t now, q_at, p_at, q_new, p_new;
static struct { uint32_t at, mac, st, clip; } fh[8];          /* flag results in flight */
static int fhn;
static uint32_t mac_v, st_v, clip_v;                          /* visible flags */
static uint32_t clip_cur, st_sticky;

static void flags_retire(void)
{
    int k = 0;
    while (k < fhn && fh[k].at <= now) { mac_v = fh[k].mac; st_v = fh[k].st | (st_v & 0xC30); clip_v = fh[k].clip; k++; }
    if (k) { memmove(fh, fh + k, (fhn - k) * sizeof fh[0]); fhn -= k; }
}
static uint32_t mac_cur;
static void flags_push(uint32_t mac, uint32_t st, uint32_t clip)
{
    if (fhn == 8) { mac_v = fh[0].mac; st_v = fh[0].st | (st_v & 0xC30); clip_v = fh[0].clip; memmove(fh, fh + 1, 7 * sizeof fh[0]); fhn--; }
    fh[fhn].at = now + 4; fh[fhn].mac = mac; fh[fhn].st = st; fh[fhn].clip = clip; fhn++;
}
static void stall(uint32_t r, uint32_t lanes)
{
    if (!r) return;
    for (int i = 0; i < 4; i++) if ((lanes & (8u >> i)) && (int32_t)(rdy[r][i] - now) > 0) now = rdy[r][i];
}

static VuQ ures; static int udst, umask, uacc;               /* the upper result, written after the lower ran */
static void fmac(const float *r, int mask, int fd, int acc)
{
    uint32_t mac = 0;
    for (int i = 0; i < 4; i++) {
        if (!(mask & (8 >> i))) continue;
        uint32_t raw; memcpy(&raw, &r[i], 4);
        uint32_t b = bits(r[i]);
        ures.w[i] = b;
        if (!(b & 0x7FFFFFFF)) mac |= 8u >> i;
        if (b >> 31) mac |= 0x80u >> i;
        if ((raw & 0x7F800000u) == 0x7F800000u) mac |= 0x8000u >> i;
        else if (!(raw & 0x7F800000u) && (raw & 0x7FFFFF)) mac |= 0x808u >> i;
    }
    uint32_t s = (mac & 15 ? 1 : 0) | (mac & 0xF0 ? 2 : 0) | (mac & 0xF00 ? 4 : 0) | (mac & 0xF000 ? 8 : 0);
    st_sticky |= s << 6;
    mac_cur = mac;
    flags_push(mac, s | (st_sticky & 0x3C0), clip_cur);
    udst = fd; umask = mask; uacc = acc;
}
static void upper(uint32_t up)
{
    uint32_t op = up & 63;
    const VuQ *s = &vu1.vf[FS], *t = &vu1.vf[FT];
    float a[4], b[4], r[4] = {0, 0, 0, 0};
    int mask = DEST, sp = op >= 60, x = sp ? (int)(((up >> 6) & 31) << 2 | (op & 3)) : (int)op;
    umask = 0; uacc = 0; udst = 0;
    if (sp && x == 47) return;                               /* NOP */
    stall(FS, sp && x == 31 ? 14 : (x == (sp ? 46 : 46)) ? 14 : mask);
    if (sp) {
        if (x >= 16 && x <= 23) {                            /* ITOFn / FTOIn */
            static const float m[4] = {1.f, 16.f, 4096.f, 32768.f};
            udst = (int)FT; umask = mask;
            for (int i = 0; i < 4; i++) {
                if (x < 20) ures.w[i] = bits((float)s->sw[i] / m[x & 3]);
                else {
                    float f = fl(s->w[i]) * m[x & 3];
                    ures.sw[i] = f >= 2147483648.f ? 0x7FFFFFFF : f <= -2147483648.f ? (int32_t)0x80000000 : (int32_t)f;
                }
            }
            return;
        }
        if (x == 29) { udst = (int)FT; umask = mask; for (int i = 0; i < 4; i++) ures.w[i] = s->w[i] & 0x7FFFFFFF; return; }
        if (x == 31) {                                       /* CLIP */
            stall(FT, 1);
            float w = fabsf(fl(t->w[3])); uint32_t c = 0;
            for (int i = 0; i < 3; i++) { float f = fl(s->w[i]); if (f > w) c |= 1u << (2 * i); if (f < -w) c |= 2u << (2 * i); }
            clip_cur = ((clip_cur << 6) | c) & 0xFFFFFF;
            flags_push(mac_cur, (st_sticky & 0x3C0) | (fhn ? fh[fhn - 1].st & 15 : st_v & 15), clip_cur);
            return;
        }
    }
    /* the second operand and the operation: 0 add 1 sub 2 madd 3 msub 4 max 5 min 6 mul 7 outer */
    int kind, src = -1, acc = sp;                            /* src: 0-3 broadcast lane, 4 vector, 5 I, 6 Q */
    if (!sp) {
        static const int8_t bk[7] = {0, 1, 2, 3, 4, 5, 6};
        if (x < 28) { kind = bk[x >> 2]; src = x & 3; }
        else {
            static const int8_t k2[20] = {6,4,6,5, 0,2,0,2, 1,3,1,3, 0,2,6,4, 1,3,7,5}, s2[20] = {6,5,5,5, 6,6,5,5, 6,6,5,5, 4,4,4,4, 4,4,4,4};
            if (x > 47) return;
            kind = k2[x - 28]; src = s2[x - 28];
        }
    } else {
        if (x < 16) { kind = x >> 2; src = x & 3; }
        else if (x >= 24 && x < 28) { kind = 6; src = x & 3; }
        else switch (x) {
        case 28: kind = 6; src = 6; break; case 30: kind = 6; src = 5; break;
        case 32: kind = 0; src = 6; break; case 33: kind = 2; src = 6; break;
        case 34: kind = 0; src = 5; break; case 35: kind = 2; src = 5; break;
        case 36: kind = 1; src = 6; break; case 37: kind = 3; src = 6; break;
        case 38: kind = 1; src = 5; break; case 39: kind = 3; src = 5; break;
        case 40: kind = 0; src = 4; break; case 41: kind = 2; src = 4; break; case 42: kind = 6; src = 4; break;
        case 44: kind = 1; src = 4; break; case 45: kind = 3; src = 4; break; case 46: kind = 7; src = 4; break;
        default: return;
        }
    }
    if (src < 4) stall(FT, 8u >> src); else if (src == 4) stall(FT, kind == 7 ? 14 : (uint32_t)mask);
    if (kind == 4 || kind == 5) {                            /* MAX / MINI: integer order, no flags */
        udst = (int)FD; umask = mask;
        for (int i = 0; i < 4; i++) {
            uint32_t p = s->w[i], q = src < 4 ? t->w[src] : src == 4 ? t->w[i] : vu1.i;
            int32_t ip = (int32_t)p, iq = (int32_t)q;
            int gt = (ip < 0 && iq < 0) ? ip < iq : ip > iq;
            ures.w[i] = (kind == 4) == gt ? p : q;
        }
        return;
    }
    if (kind == 7) {                                         /* OPMULA / OPMSUB */
        static const int j[3] = {1, 2, 0}, k[3] = {2, 0, 1};
        for (int i = 0; i < 3; i++) { r[i] = fl(s->w[j[i]]) * fl(t->w[k[i]]); if (!sp) r[i] = fl(vu1.acc.w[i]) - fl(bits(r[i])); }
        fmac(r, 14, (int)FD, acc);
        return;
    }
    if (src == 6 && (int32_t)(now - q_at) >= 0) vu1.q = q_new;
    for (int i = 0; i < 4; i++) {
        a[i] = fl(s->w[i]);
        b[i] = fl(src < 4 ? t->w[src] : src == 4 ? t->w[i] : src == 5 ? vu1.i : vu1.q);
        float ac = fl(vu1.acc.w[i]);
        switch (kind) {
        case 0: r[i] = a[i] + b[i]; break;
        case 1: r[i] = a[i] - b[i]; break;
        case 2: r[i] = ac + fl(bits(a[i] * b[i])); break;
        case 3: r[i] = ac - fl(bits(a[i] * b[i])); break;
        default: r[i] = a[i] * b[i];
        }
    }
    fmac(r, mask, (int)FD, acc);
}

static uint32_t pcv, br_to; static int br;                   /* br: 2 = branch issued, 1 = delay slot running */
static int vi_w = -1; static int32_t vi_old;                 /* the integer register written by the last instruction */
#define IS ((lo >> 11) & 15)
#define IT ((lo >> 16) & 15)
#define ID ((lo >> 6) & 15)
#define LFS ((lo >> 11) & 31)
#define LFT ((lo >> 16) & 31)
#define LD ((lo >> 21) & 15)
static int nvi_w; static int32_t nvi_old;
static inline void wvi(uint32_t r, int32_t v, int alu)
{
    if (!r) return;
    if (alu) { nvi_w = (int)r; nvi_old = vu1.vi[r]; }
    vu1.vi[r] = (int16_t)v;
}
static inline int32_t bvi(uint32_t r) { return (int)r == vi_w ? vi_old : vu1.vi[r]; }
static inline uint8_t *mq(int32_t a) { return vu1_mem + ((uint32_t)a & 0x3FF) * 16; }
static void wvf(uint32_t r, const uint32_t *v, uint32_t mask, uint32_t lat)
{
    if (!r) return;
    for (int i = 0; i < 4; i++) if (mask & (8u >> i)) { vu1.vf[r].w[i] = v[i]; rdy[r][i] = now + lat; }
}
static void branch(uint32_t to) { br = 2; br_to = to & 0x7FF; }
static int32_t imm11(uint32_t lo) { return (int32_t)(lo << 21) >> 21; }

static void lower(uint32_t lo)
{
    uint32_t t[4];
    int k;
    if (!(lo >> 31)) {
        uint32_t i15 = ((lo >> 10) & 0x7800) | (lo & 0x7FF), i12 = ((lo >> 10) & 0x800) | (lo & 0x7FF), i24 = lo & 0xFFFFFF;
        switch (lo >> 25) {
        case 0x00: memcpy(t, mq(vu1.vi[IS] + imm11(lo)), 16); wvf(LFT, t, LD, 4); return;                /* LQ */
        case 0x01: stall(LFS, LD); { uint32_t *m = (uint32_t *)mq(vu1.vi[IT] + imm11(lo)); for (k = 0; k < 4; k++) if (LD & (8u >> k)) m[k] = vu1.vf[LFS].w[k]; } return;
        case 0x04: { uint32_t *m = (uint32_t *)mq(vu1.vi[IS] + imm11(lo)); for (k = 0; k < 4; k++) if (LD & (8u >> k)) { wvi(IT, (int32_t)m[k], 0); break; } } return;
        case 0x05: { uint32_t *m = (uint32_t *)mq(vu1.vi[IS] + imm11(lo)); for (k = 0; k < 4; k++) if (LD & (8u >> k)) m[k] = (uint16_t)vu1.vi[IT]; } return;
        case 0x08: wvi(IT, vu1.vi[IS] + (int32_t)i15, 1); return;
        case 0x09: wvi(IT, vu1.vi[IS] - (int32_t)i15, 1); return;
        case 0x10: flags_retire(); wvi(1, clip_v == i24, 0); return;
        case 0x11: clip_cur = i24; flags_push(mac_cur, fhn ? fh[fhn - 1].st : st_v, i24); return;
        case 0x12: flags_retire(); wvi(1, (clip_v & i24) != 0, 0); return;
        case 0x13: flags_retire(); wvi(1, (clip_v | i24) == 0xFFFFFF, 0); return;
        case 0x14: flags_retire(); wvi(IT, (st_v & 0xFFF) == i12, 0); return;
        case 0x15: st_sticky = i12 & 0x3C0; st_v = (st_v & 0x3F) | (i12 & 0xFC0); for (k = 0; k < fhn; k++) fh[k].st = (fh[k].st & 15) | st_sticky; return;
        case 0x16: flags_retire(); wvi(IT, (int32_t)(st_v & i12), 0); return;
        case 0x17: flags_retire(); wvi(IT, (int32_t)((st_v & 0xFFF) | i12), 0); return;
        case 0x18: flags_retire(); wvi(IT, mac_v == (uint16_t)vu1.vi[IS], 0); return;
        case 0x1A: flags_retire(); wvi(IT, (int32_t)(mac_v & (uint32_t)vu1.vi[IS]), 0); return;
        case 0x1B: flags_retire(); wvi(IT, (int32_t)(mac_v | (uint32_t)vu1.vi[IS]), 0); return;
        case 0x1C: flags_retire(); wvi(IT, (int32_t)(clip_v & 0xFFF), 0); return;
        case 0x20: branch(pcv + 1 + (uint32_t)imm11(lo)); return;
        case 0x21: wvi(IT, (int32_t)((pcv + 2) & 0x7FF), 0); branch(pcv + 1 + (uint32_t)imm11(lo)); return;
        case 0x24: branch((uint32_t)bvi(IS)); return;
        case 0x25: { uint32_t to = (uint32_t)bvi(IS); wvi(IT, (int32_t)((pcv + 2) & 0x7FF), 0); branch(to); } return;
        case 0x28: if ((int16_t)bvi(IT) == (int16_t)bvi(IS)) branch(pcv + 1 + (uint32_t)imm11(lo)); return;
        case 0x29: if ((int16_t)bvi(IT) != (int16_t)bvi(IS)) branch(pcv + 1 + (uint32_t)imm11(lo)); return;
        case 0x2C: if ((int16_t)bvi(IS) < 0) branch(pcv + 1 + (uint32_t)imm11(lo)); return;
        case 0x2D: if ((int16_t)bvi(IS) > 0) branch(pcv + 1 + (uint32_t)imm11(lo)); return;
        case 0x2E: if ((int16_t)bvi(IS) <= 0) branch(pcv + 1 + (uint32_t)imm11(lo)); return;
        case 0x2F: if ((int16_t)bvi(IS) >= 0) branch(pcv + 1 + (uint32_t)imm11(lo)); return;
        }
        goto bad;
    }
    uint32_t f = lo & 63;
    if (f < 60) {
        switch (f) {
        case 48: wvi(ID, vu1.vi[IS] + vu1.vi[IT], 1); return;
        case 49: wvi(ID, vu1.vi[IS] - vu1.vi[IT], 1); return;
        case 50: wvi(IT, vu1.vi[IS] + ((int32_t)(lo << 21) >> 27), 1); return;
        case 52: wvi(ID, vu1.vi[IS] & vu1.vi[IT], 1); return;
        case 53: wvi(ID, vu1.vi[IS] | vu1.vi[IT], 1); return;
        }
        goto bad;
    }
    uint32_t x = ((lo >> 6) & 31) << 2 | (f & 3), fsf = (lo >> 21) & 3, ftf = (lo >> 23) & 3;
    const VuQ *S = &vu1.vf[LFS], *T = &vu1.vf[LFT];
    float a, b;
    switch (x) {
    case 48: stall(LFS, LD); if (LFT) wvf(LFT, S->w, LD, 4); return;                                   /* MOVE */
    case 49: stall(LFS, ((LD << 3) | (LD >> 1)) & 15 ? 15 : 0); t[0] = S->w[1]; t[1] = S->w[2]; t[2] = S->w[3]; t[3] = S->w[0]; wvf(LFT, t, LD, 4); return;
    case 52: memcpy(t, mq(vu1.vi[IS]), 16); wvf(LFT, t, LD, 4); wvi(IS, vu1.vi[IS] + 1, 1); return;    /* LQI */
    case 53: stall(LFS, LD); { uint32_t *m = (uint32_t *)mq(vu1.vi[IT]); for (k = 0; k < 4; k++) if (LD & (8u >> k)) m[k] = S->w[k]; } wvi(IT, vu1.vi[IT] + 1, 1); return;
    case 54: wvi(IS, vu1.vi[IS] - 1, 1); memcpy(t, mq(vu1.vi[IS]), 16); wvf(LFT, t, LD, 4); return;
    case 55: stall(LFS, LD); wvi(IT, vu1.vi[IT] - 1, 1); { uint32_t *m = (uint32_t *)mq(vu1.vi[IT]); for (k = 0; k < 4; k++) if (LD & (8u >> k)) m[k] = S->w[k]; } return;
    case 56: case 57: case 58:                                                                       /* DIV SQRT RSQRT */
        if (x != 57) stall(LFS, 8u >> fsf);
        stall(LFT, 8u >> ftf);
        if ((int32_t)(q_at - now) > 0) now = q_at;
        vu1.q = q_new;
        a = fl(S->w[fsf]); b = fl(T->w[ftf]);
        if (x == 57) q_new = bits(sqrtf(fabsf(b)));
        else {
            uint32_t sg = (S->w[fsf] ^ (x == 56 ? T->w[ftf] : 0)) & 0x80000000u;
            if (x == 58) b = sqrtf(fabsf(b));
            q_new = b == 0.f ? sg | 0x7F7FFFFFu : bits(a / b);
        }
        q_at = now + (x == 58 ? 13 : 7);
        return;
    case 59: if ((int32_t)(q_at - now) > 0) now = q_at; vu1.q = q_new; return;                        /* WAITQ */
    case 60: stall(LFS, 8u >> fsf); wvi(IT, (int16_t)S->w[fsf], 0); return;                           /* MTIR */
    case 61: t[0] = t[1] = t[2] = t[3] = (uint32_t)(int32_t)(int16_t)vu1.vi[IS]; wvf(LFT, t, LD, 4); return;   /* MFIR */
    case 62: { uint32_t *m = (uint32_t *)mq(vu1.vi[IS]); for (k = 0; k < 4; k++) if (LD & (8u >> k)) { wvi(IT, (int32_t)m[k], 0); break; } } return;
    case 63: { uint32_t *m = (uint32_t *)mq(vu1.vi[IS]); for (k = 0; k < 4; k++) if (LD & (8u >> k)) m[k] = (uint16_t)vu1.vi[IT]; } return;
    case 64: vu1.r = 0x3F800000 | (((vu1.r << 1) | (((vu1.r >> 4) ^ (vu1.r >> 22)) & 1)) & 0x7FFFFF); /* fallthrough */
    case 65: t[0] = t[1] = t[2] = t[3] = vu1.r; wvf(LFT, t, LD, 4); return;
    case 66: vu1.r = 0x3F800000 | (S->w[fsf] & 0x7FFFFF); return;
    case 67: vu1.r = 0x3F800000 | ((vu1.r ^ S->w[fsf]) & 0x7FFFFF); return;
    case 100: if ((int32_t)(now - p_at) >= 0) vu1.p = p_new; t[0] = t[1] = t[2] = t[3] = vu1.p; wvf(LFT, t, LD, 4); return;   /* MFP */
    case 104: wvi(IT, (int32_t)vu1.top, 0); return;
    case 105: wvi(IT, (int32_t)vu1.itop, 0); return;
    case 108: gfx_xgkick((uint32_t)vu1.vi[IS] & 0x3FF); return;
    case 123: if ((int32_t)(p_at - now) > 0) now = p_at; vu1.p = p_new; return;                       /* WAITP */
    }
    if (x >= 112 && x <= 126) {                                                                       /* EFU */
        static const uint8_t lat[16] = {11, 18, 18, 24, 54, 54, 12, 0, 12, 18, 12, 0, 29, 54, 44, 0};
        stall(LFS, 15);
        if ((int32_t)(p_at - now) > 0) now = p_at;
        vu1.p = p_new;
        float X = fl(S->w[0]), Y = fl(S->w[1]), Z = fl(S->w[2]), W = fl(S->w[3]), v = fl(S->w[fsf]), r = 0;
        switch (x) {
        case 112: r = X * X + Y * Y + Z * Z; break;
        case 113: r = X * X + Y * Y + Z * Z; r = r != 0 ? 1.f / r : 0; break;
        case 114: r = sqrtf(X * X + Y * Y + Z * Z); break;
        case 115: r = sqrtf(X * X + Y * Y + Z * Z); r = r != 0 ? 1.f / r : 0; break;
        case 116: r = X != 0 ? atan2f(Y, X) : 0; break;
        case 117: r = X != 0 ? atan2f(Z, X) : 0; break;
        case 118: r = X + Y + Z + W; break;
        case 120: r = sqrtf(fabsf(v)); break;
        case 121: r = sqrtf(fabsf(v)); r = r != 0 ? 1.f / r : 0; break;
        case 122: r = v != 0 ? 1.f / v : v; break;
        case 124: r = sinf(v); break;
        case 125: r = atanf(v); break;
        case 126: r = expf(-v); break;
        }
        p_new = bits(r);
        p_at = now + lat[x - 112];
        return;
    }
bad:
    if (gfx_stat.bad++ < 20) LOG("VU1: unknown lower instruction %08x at %03x\n", lo, pcv);
}

static struct { uint32_t code, pc; uint64_t n, ins, cyc; } prof[64];
static uint32_t code_id(void)
{
    static uint32_t gen, id;
    if (gen != vu1_code_gen) { gen = vu1_code_gen; id = 2166136261u; for (int i = 0; i < 0x4000; i += 4) id = (id ^ *(uint32_t *)(vu1_code + i)) * 16777619u; }
    return id;
}
static void prof_add(uint32_t pc, uint64_t ins, uint64_t cyc)
{
    uint32_t c = code_id();
    for (int i = 0; i < 64; i++)
        if (!prof[i].n || (prof[i].code == c && prof[i].pc == pc)) { prof[i].code = c; prof[i].pc = pc; prof[i].n++; prof[i].ins += ins; prof[i].cyc += cyc; return; }
}
static uint32_t chk_runs, chk_bad;
void vu1_report(void)
{
    if (chk_runs) LOG("VU1 check: %u programs compared, %u different\n", chk_runs, chk_bad);
    for (int i = 0; i < 64 && prof[i].n; i++)
        LOG("VU1 image %08x start %03x: %llu runs, %llu instructions, %llu cycles\n", prof[i].code, prof[i].pc,
            (unsigned long long)prof[i].n, (unsigned long long)prof[i].ins, (unsigned long long)prof[i].cyc);
}

void vu1_run(uint32_t pc)
{
    uint64_t i0 = vu1.instrs;
    pcv = pc & 0x7FF;
    FP_ENTER;
    br = 0; vi_w = -1;
    int end = 0;
    uint32_t t0 = now;
    vu1.vf[0].w[0] = vu1.vf[0].w[1] = vu1.vf[0].w[2] = 0; vu1.vf[0].w[3] = 0x3F800000; vu1.vi[0] = 0;
    for (uint32_t guard = 0; ; guard++) {
        uint32_t lo, up;
        memcpy(&lo, vu1_code + pcv * 8, 4); memcpy(&up, vu1_code + pcv * 8 + 4, 4);
        vu1.instrs++;
        nvi_w = -1;
        if ((int32_t)(now - q_at) >= 0) vu1.q = q_new;
        flags_retire();
        upper(up);
        VuQ keep; uint32_t kr = umask && !uacc ? (uint32_t)udst : 0;
        uint32_t s_now = now; int sm = umask, sa = uacc; VuQ sr = ures;
        if (up >> 31) vu1.i = lo;
        else {
            if (kr) keep = vu1.vf[kr];
            lower(lo);
            if (kr) vu1.vf[kr] = keep;                       /* both write one register: the upper result stays */
        }
        if (sa) { for (int i = 0; i < 4; i++) if (sm & (8 >> i)) vu1.acc.w[i] = sr.w[i]; }
        else if (kr) for (int i = 0; i < 4; i++) if (sm & (8 >> i)) { vu1.vf[kr].w[i] = sr.w[i]; rdy[kr][i] = s_now + 4; }
        vi_w = nvi_w; vi_old = nvi_old;
        now++;
        int was = br;
        if (end) { pcv = (pcv + 1) & 0x7FF; if (was == 1) pcv = br_to; break; }
        if ((up >> 30) & 1) end = 1;
        if (br == 1) { pcv = br_to; br = 0; }
        else { pcv = (pcv + 1) & 0x7FF; if (br == 2) br = 1; }
        if (guard > 2000000) { LOG("VU1: program at %03x does not end (now at %03x)\n", pc, pcv); gfx_stat.bad++; break; }
    }
    vu1.pc = pcv;
    /* the unit idles until everything has landed */
    now += 64;
    flags_retire();
    vu1.q = q_new; vu1.p = p_new;
    vu1.cycles += now - 64 - t0;
    prof_add(pc, vu1.instrs - i0, now - 64 - t0);
    FP_LEAVE;
}

/* ---- the translated programs */
void vu1_bad_jump(int to) { if (gfx_stat.bad++ < 20) LOG("VU1: translated program jumps to %03x\n", to); }
static int chk_near;
static void check(const Vu1Prog *p)                           /* both, from the same state */
{
    static uint8_t m0[0x4000], m1[0x4000]; static Vu1 v0, v1; static int have;
    memcpy(m0, vu1_mem, 0x4000); v0 = vu1;
    if (have) {                                               /* each keeps its own registers from program to program */
        memcpy(vu1.vf, v1.vf, sizeof vu1.vf); memcpy(vu1.vi, v1.vi, sizeof vu1.vi); vu1.clip = v1.clip;
    }
    have = 1;
    gfx_kick_off = 1; vu1_run(p->pc); gfx_kick_off = 0;
    memcpy(m1, vu1_mem, 0x4000); v1 = vu1;
    memcpy(vu1_mem, m0, 0x4000); vu1 = v0;
#if defined(__SSE2__)
    if (chk_near) { unsigned m = _mm_getcsr(); _mm_setcsr(m & ~0x6000u); p->fn(); _mm_setcsr(m); } else
#endif
    p->fn();
    chk_runs++;
    int bad = -1;
#ifdef __arm__
    const int tol = 256;                                      /* NEON rounds to nearest: the last digits differ */
#else
    const int tol = chk_near ? 256 : 0;                       /* DJV_VUCHK=3: how much the rounding of NEON changes */
#endif
    for (int i = 0; i < 0x1000; i++) {
        int d = (int)(((uint32_t *)vu1_mem)[i] - ((uint32_t *)m1)[i]);
        if (d > tol || d < -tol) { bad = i; break; }
    }
    if (bad >= 0 && chk_bad++ < 10)
        LOG("VU1 check: sig %08x pc %03x: word %03x.%d interpreter %08x translation %08x\n", p->sig, p->pc, bad >> 2, bad & 3,
            ((uint32_t *)m1)[bad], ((uint32_t *)vu1_mem)[bad]);
    vu1.instrs = v1.instrs;
}
int vu1_skip;
static uint32_t gen; static const Vu1Prog *cur;
int vu1_image(uint32_t pc)                                   /* which image's main program starts at pc; -1: another one */
{
    if (!cur || gen != vu1_code_gen || pc < 2) return -1;
    int i = (int)(cur - vu1_progs);
    return vu1_progs[i + 1].fn && vu1_progs[i + 1].sig == cur->sig && vu1_progs[i + 1].pc == pc ? i / 2 : -1;
}
void vu1_exec(uint32_t pc)
{
    static int chk = -1;
    if (chk < 0) { const char *e = getenv("DJV_VUCHK"); chk = e ? atoi(e) : 0; chk_near = chk == 3; if (chk == 2) cur = NULL; }
    if (&vu1_progs[0] && chk != 2) {
        if (gen != vu1_code_gen) {
            uint32_t h = 2166136261u;
            gen = vu1_code_gen;
            for (int i = 0; i < 512; i++) h = (h ^ ((uint32_t *)vu1_code)[i]) * 16777619u;
            for (cur = vu1_progs; cur->fn && cur->sig != h; cur++) ;
            if (!cur->fn) cur = NULL;
        }
        for (const Vu1Prog *p = cur; p && p->fn && p->sig == cur->sig; p++)
            if (p->pc == pc) {
                /* the main program of an image only turns vertices into packets; what it leaves behind is rewritten before use */
                if (vu1_skip && p != cur) return;
                FP_ENTER;
                if (chk) check(p); else p->fn();
                FP_LEAVE;
                return;
            }
    }
    vu1_run(pc);
}

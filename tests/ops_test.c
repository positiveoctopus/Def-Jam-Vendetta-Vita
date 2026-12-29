/* The helpers added to PS2RC's runtime header: PSRAW, VITOF0, VFTOI0, VSQRT, VMAX / VMINI. */
#include <stdio.h>
#include <fenv.h>
#include "r5900_rt.h"
static int bad;
static void eq(const char *n, uint32_t got, uint32_t want) { if (got != want) { printf("FAIL %s: %08x, expected %08x\n", n, got, want); bad = 1; } }
int main(void)
{
    static R5900Ctx c;
    fesetround(FE_TOWARDZERO);
    R5900Reg128 v = {0};
    v.w[0] = 0x80000000u; v.w[1] = 0x7FFF0000u; v.w[2] = 0xFFFF8000u; v.w[3] = 5;
    v = mmi_psraw(v, 16);
    eq("psraw0", v.w[0], 0xFFFF8000u); eq("psraw1", v.w[1], 0x7FFFu); eq("psraw2", v.w[2], 0xFFFFFFFFu); eq("psraw3", v.w[3], 0);
    R5900Reg128 hs = {0}, ht = {0};
    for (int i = 0; i < 4; i++) { hs.w[i] = 0xAAAA0010u + i; ht.w[i] = 0xBBBB0000u + i; }
    v = mmi_ppach(hs, ht);
    eq("ppach0", v.w[0], 0x00010000u); eq("ppach1", v.w[1], 0x00030002u); eq("ppach2", v.w[2], 0x00110010u); eq("ppach3", v.w[3], 0x00130012u);
    c.vu0.vf[2].w[0] = 3; c.vu0.vf[2].w[1] = (uint32_t)-7; c.vu0.vf[2].w[2] = 0x7FFFFFFF; c.vu0.vf[2].w[3] = 0;
    c.vu0.vf[1].w[3] = 0x1234;
    vu0_vitof0(&c, 0xE, 1, 2);
    eq("itof x", c.vu0.vf[1].w[0], 0x40400000u); eq("itof y", c.vu0.vf[1].w[1], 0xC0E00000u);
    eq("itof z (toward zero)", c.vu0.vf[1].w[2], 0x4EFFFFFFu); eq("itof w kept", c.vu0.vf[1].w[3], 0x1234);
    eq("ftoi 2.9", vu0_ftoi0(0x4039999Au), 2); eq("ftoi -2.9", vu0_ftoi0(0xC039999Au), (uint32_t)-2);
    eq("ftoi 0.5", vu0_ftoi0(0x3F000000u), 0); eq("ftoi big", vu0_ftoi0(0x4F800000u), 0x7FFFFFFFu);
    eq("ftoi -big", vu0_ftoi0(0xFF800000u), 0x80000000u);
    vu0_vsqrt(&c, 0x41100000u); eq("sqrt 9", c.vu0.vi[22], 0x40400000u);
    vu0_vsqrt(&c, 0xC0800000u); eq("sqrt -4", c.vu0.vi[22], 0x40000000u);
    vu0_vsqrt(&c, 0); eq("sqrt 0", c.vu0.vi[22], 0);
    uint32_t p1 = 0x3F800000u, p2 = 0x40000000u, n1 = 0xBF800000u, n2 = 0xC0000000u;
    eq("max(1,2)", vu0_minmax1(1, p1, p2), p2); eq("min(1,2)", vu0_minmax1(0, p1, p2), p1);
    eq("max(-1,-2)", vu0_minmax1(1, n1, n2), n1); eq("min(-1,-2)", vu0_minmax1(0, n1, n2), n2);
    eq("max(1,-2)", vu0_minmax1(1, p1, n2), p1); eq("min(1,-2)", vu0_minmax1(0, p1, n2), n2);
    eq("max(2,2)", vu0_minmax1(1, p2, p2), p2); eq("min(-2,-2)", vu0_minmax1(0, n2, n2), n2);
    puts(bad ? "ops: FAIL" : "ops: PASS");
    return bad;
}

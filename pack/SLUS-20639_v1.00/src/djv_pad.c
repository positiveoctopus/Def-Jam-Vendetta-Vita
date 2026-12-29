/* djv_pad.c - the game ignores a controller until it is a DualShock 2 in pressure mode (id 0x79), and it asks for that
 * mode only after it has set up the vibration motors; the core's pad has neither. Buttons report full pressure. */
#include "hle.h"

static int pressure;
extern int djv_stick;                                      /* a test aid, djv_debug.c */

HLE_SCE(djv_PadInfoAct)                                    /* scePadInfoAct(port, slot, actno, term): two motors */
{
    if (ARG(0) != 0 || ARG(1) != 0) { RET(0); return; }
    if (SARG(2) == -1) { RET(2); return; }
    RET(SARG(2) >= 0 && SARG(2) < 2 ? 1 : 0);
}
HLE_SCE(djv_PadInfoPressMode) { RET(ARG(0) == 0 && ARG(1) == 0); }
HLE_SCE(djv_PadEnterPressMode) { pressure = 1; RET(1); }
HLE_SCE(djv_PadExitPressMode) { pressure = 0; RET(1); }
HLE_SCE(djv_PadRead)                                       /* scePadRead(port, slot, rdata) */
{
    /* PS2 button bit of each pressure byte 8-19: right left up down, triangle circle cross square, L1 R1 L2 R2 */
    static const uint8_t bit[12] = {5, 7, 4, 6, 12, 13, 14, 15, 10, 11, 8, 9};
    uint8_t d[32] = {0}, st[4] = {0x80, 0x80, 0x80, 0x80};
    if (ARG(0) != 0 || ARG(1) != 0) { RET(0); return; }
    uint16_t down = hle_plat_pad_read(st);
    if (djv_stick >= 0) { st[0] = (uint8_t)(djv_stick >> 8); st[1] = (uint8_t)djv_stick; }
    d[1] = pressure ? 0x79 : 0x73;
    d[2] = (uint8_t)~down;
    d[3] = (uint8_t)(~down >> 8);
    memcpy(d + 4, st, 4);
    if (pressure)
        for (int i = 0; i < 12; i++) d[8 + i] = down >> bit[i] & 1 ? 0xFF : 0;
    gcopy_out(ARG(2), d, sizeof d);
    RET(32);
}
/* an empty memory card slot: -10 makes this game try again for ever, anything lower means "no card" */
int hle_pack_mc_nocard(void) { return -11; }

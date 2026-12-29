/* djv_draw.c - pictures that will not be shown are not prepared either. The game moves its world by one step per
 * vertical blank and draws every step; when the console is behind, the back-end sets djv_draw_skip for the next picture
 * and what only makes display lists is left out. The game never misses a step, and its memory stays the same byte for
 * byte (host: DJV_SKIPDRAW, DJV_DUMP), display lists apart: the arena's first pass draws random numbers and the wrestlers'
 * one leaves joints for the next step, so of these two only the costly calls are left out, not the functions. */
#include "hle.h"
#ifndef HLE_VITA
#include <stdlib.h>
static int part(int k)                                       /* a test: DJV_SKIPPART = which of them, as bits */
{
    static int m = -1;
    if (m < 0) m = getenv("DJV_SKIPPART") ? atoi(getenv("DJV_SKIPPART")) : 255;
    return m >> k & 1;
}
#else
#define part(k) 1
#endif

int djv_draw_skip;

#define LEAVE_OUT(name, k) void GUEST_FN(name)(R5900Ctx *c); \
    HLE_FN(name) { if (!(djv_draw_skip && part(k))) GUEST_FN(name)(c); }
LEAVE_OUT(djv_ModelDraw, 1)                                  /* its lists, sent */
LEAVE_OUT(djv_DrawFloor, 2)
LEAVE_OUT(djv_DrawFighter2, 4)
void GUEST_FN(djv_DrawArena2)(R5900Ctx *c);
HLE_FN(djv_DrawArena2)                                       /* f12: the step's time, for its moving parts */
{
    static float owed;
    if (djv_draw_skip && part(3)) { owed += c->fpr[12].f; return; }
    c->fpr[12].f += owed > .2f ? .2f : owed;
    owed = 0;
    GUEST_FN(djv_DrawArena2)(c);
}
static int in_arena;
void GUEST_FN(djv_DrawArena)(R5900Ctx *c); void GUEST_FN(djv_ModelJoints)(R5900Ctx *c);
HLE_FN(djv_DrawArena) { in_arena++; GUEST_FN(djv_DrawArena)(c); in_arena--; }
HLE_FN(djv_ModelJoints)                                      /* a model's joints: nobody asks for the crowd's */
{
    if (!(djv_draw_skip && in_arena && part(0))) GUEST_FN(djv_ModelJoints)(c);
}

/* ---- 16:9: the game's one perspective (4:3, 716 x 418) sees a third more to the sides; the back-end shows the picture
 * over the whole screen. Host: DJV_WIDE=1 */
int djv_wide;
void GUEST_FN(djv_SetFov)(R5900Ctx *c);
HLE_FN(djv_SetFov)
{
    GUEST_FN(djv_SetFov)(c);
#ifndef HLE_VITA
    static int e = -1;
    if (e < 0) { e = getenv("DJV_WIDE") != NULL; djv_wide = e; }
#endif
    if (djv_wide) *(float *)(hle_ram + 0x258040) *= .75f;
}

/* ps2gfx.h - the PS2 graphics path behind the EE: DMA chains, VIF1, VU1, GIF, GS registers and video memory.
 * Portable C; a back-end draws the primitives (host/gs_soft.c: software, exact video memory). */
#ifndef PS2GFX_H
#define PS2GFX_H
#include <stdint.h>
#include <string.h>

/* ---- VU1 */
typedef union { uint32_t w[4]; int32_t sw[4]; float f[4]; uint64_t d[2]; } VuQ;
typedef struct {
    VuQ vf[32], acc;
    int32_t vi[16];                       /* 16 bits used */
    uint32_t i, q, p, r;
    uint32_t mac, status, clip;           /* newest values */
    uint32_t top, itop, pc;
    uint64_t cycles, instrs;
} Vu1;
extern Vu1 vu1;
extern uint8_t vu1_mem[0x4000 + 16], vu1_code[0x4000];
extern uint32_t vu1_code_gen;             /* changes with every microcode upload */
void vu1_run(uint32_t pc);                /* the interpreter; pc = instruction index */
extern int vu1_skip;                     /* 1: this picture is not drawn: only the programs that set constants run */
void vu1_exec(uint32_t pc);               /* the translated program if there is one, else the interpreter */
int vu1_image(uint32_t pc);
typedef struct { uint32_t sig, pc; void (*fn)(void); } Vu1Prog;   /* convert/vu1_to_c.py; sig: hash of the first 256 pairs */
extern const Vu1Prog vu1_progs[] __attribute__((weak));
extern int gfx_kick_off;                  /* 1: XGKICK does nothing (comparison runs) */

/* ---- VIF1 / GIF */
void gfx_vif1(const uint32_t *w, uint32_t n);
void gfx_gif(int path, const uint8_t *data, uint32_t qwc);
void gfx_xgkick(uint32_t addr);           /* quadword address in VU1 data memory */
extern int gfx_path3_mask;
/* the packets for the GS in two halves: VIF1 and VU1 give them here (gif_kick: one XGKICK, up to two pieces), and what
 * gives them on, maybe on another thread, runs gfx_gif / gfx_kick_run in the same order */
extern void (*gif_out)(int path, const uint8_t *d, uint32_t qwc);
extern void (*gif_kick)(const uint8_t *a, uint32_t na, const uint8_t *b, uint32_t nb);
void gfx_kick_run(const uint8_t *d, uint32_t qwc);
extern int djv_draw_skip;                 /* the picture being prepared will not be shown (djv_draw.c) */

/* ---- GS */
enum { GS_PRIM, GS_RGBAQ, GS_ST, GS_UV, GS_XYZF2, GS_XYZ2, GS_TEX0_1, GS_TEX0_2, GS_CLAMP_1, GS_CLAMP_2, GS_FOG,
       GS_XYZF3 = 0x0C, GS_XYZ3, GS_TEX1_1 = 0x14, GS_TEX1_2, GS_TEX2_1, GS_TEX2_2, GS_XYOFFSET_1, GS_XYOFFSET_2,
       GS_PRMODECONT, GS_PRMODE, GS_TEXCLUT, GS_SCANMSK = 0x22, GS_MIPTBP1_1 = 0x34, GS_TEXA = 0x3B, GS_FOGCOL = 0x3D,
       GS_TEXFLUSH = 0x3F, GS_SCISSOR_1, GS_SCISSOR_2, GS_ALPHA_1, GS_ALPHA_2, GS_DIMX, GS_DTHE, GS_COLCLAMP,
       GS_TEST_1, GS_TEST_2, GS_PABE, GS_FBA_1, GS_FBA_2, GS_FRAME_1, GS_FRAME_2, GS_ZBUF_1, GS_ZBUF_2,
       GS_BITBLTBUF, GS_TRXPOS, GS_TRXREG, GS_TRXDIR, GS_HWREG, GS_SIGNAL = 0x60, GS_FINISH, GS_LABEL };
enum { PSM_CT32 = 0, PSM_CT24 = 1, PSM_CT16 = 2, PSM_CT16S = 10, PSM_T8 = 0x13, PSM_T4 = 0x14, PSM_T8H = 0x1B,
       PSM_T4HL = 0x24, PSM_T4HH = 0x2C, PSM_Z32 = 0x30, PSM_Z24, PSM_Z16, PSM_Z16S = 0x3A };
typedef struct { int32_t x, y; uint32_t z; uint32_t rgba; float s, t, q; int32_t u, v; uint32_t f; } GsVtx; /* x,y: 12.4 window */
extern uint64_t gs_reg[0x80];
extern uint32_t gs_prim;                  /* PRIM with PRMODE applied */
extern uint8_t gs_vram[0x400000];           /* read it only after gs_sync */
void gs_sync(uint32_t bp, uint32_t bw, int psm, uint32_t w, uint32_t h);
void gs_lazy_flush(void);
extern int gs_lazy_n, gs_lazy_check;
extern struct LazyStat { uint32_t dropped, written, stale; } gs_lazy_stat;
extern uint32_t gs_clut[256];             /* raw CLUT buffer: 32-bit entries, or 16-bit entries (low half) */
extern uint32_t gs_clut_gen;
#define GS_F(r, lo, n) ((uint32_t)((r) >> (lo)) & ((1u << (n)) - 1u))
uint32_t gs_rd(uint32_t bp, uint32_t bw, int psm, uint32_t x, uint32_t y);
void gs_wr(uint32_t bp, uint32_t bw, int psm, uint32_t x, uint32_t y, uint32_t v);
uint32_t gs_expand16(uint32_t c, uint64_t texa);
void gs_write(int r, uint64_t v);

/* ---- the back-end */
void gsb_state_change(int r);              /* a drawing register is about to get another value */
int gsb_verts4(const uint8_t *p, uint32_t n);       /* the same for XYZF2 only: one colour */
int gsb_verts412(const uint8_t *p, uint32_t n);  /* n x (ST, RGBAQ, XYZF2) of a packed primitive; 0 = not taken */
void gsb_prim(int type, const GsVtx *v, int n);   /* 0 point 1 line 3 triangle 6 sprite */
void gsb_vram_changed(uint32_t bp, uint32_t bw, int psm, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void gsb_vram_needed(uint32_t bp, uint32_t bw, int psm, uint32_t x, uint32_t y, uint32_t w, uint32_t h);

/* ---- who runs the lists: the EE side queues them (ch 1 VIF1, 2 GIF); by default they run at once */
void gfx_run_list(int ch, const uint8_t *p, uint32_t bytes);
extern void (*gfx_sink)(int ch, const uint8_t *p, uint32_t bytes);

extern struct GfxStat { uint64_t vif[128], mscal, xgk, prims[8], uploads, upload_px, vtx, l2l, l2h, bad, up_same, up_part, up_joined; uint32_t torn, cut, flips; } gfx_stat;
void gfx_flip(void);                         /* a picture is complete */
#endif

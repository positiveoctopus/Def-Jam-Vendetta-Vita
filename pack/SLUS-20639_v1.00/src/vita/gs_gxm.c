/* gs_gxm.c - PS Vita back-end of ps2gfx.h: the GS primitives as GXM draws, on a thread of its own.
 * The shaders are the compiled bank of VitaGS (MIT, Copyright (c) 2026 Sophie, LICENSE.VitaGS-shaders). */
#include "hle.h"
#include "geo.h"
#include "ps2gfx.h"
#include "gs_gxm.h"
#include <stdlib.h>
#include <malloc.h>
#include <psp2/gxm.h>
#include <psp2/display.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include "vgs_shader_bank_data.h"
#include <arm_neon.h>

#define SCR_W 960
#define SCR_H 544
#define FRAMES 3
#define VTX_MAX 60000
#define IDX_MAX 160000
#define UNI_BYTES (512 << 10)
typedef GeoV Vtx;

int djv_stretch;                                             /* 1: the picture fills the screen (16:9) */
static SceGxmContext *ctx;
static SceGxmShaderPatcher *patcher;
static SceGxmVertexProgram *vprog;
static const SceGxmProgram *vgxp, *fgxp[6];
static SceGxmShaderPatcherId fid[6];
static const SceGxmProgramParameter *u_vp, *u_fog[6], *u_par[6], *u_at[6], *u_cm[6], *u_cr[6];
static volatile unsigned int *notif;
static uint32_t fail_count;
#define CHK(e) do { int r_ = (e); if (r_ < 0 && fail_count++ < 40) LOG("GXM: %s = %08x (line %d)\n", #e, r_, __LINE__); } while (0)

static void *gpu_alloc(uint32_t type, uint32_t size, uint32_t attr, SceUID *id)
{
    uint32_t al = type == SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW ? 256 * 1024 : 4096;
    void *p = NULL;
    size = (size + al - 1) & ~(al - 1);
    SceUID u = sceKernelAllocMemBlock("djv_gpu", type, size, NULL);
    if (u < 0 || sceKernelGetMemBlockBase(u, &p) < 0) { LOG("GXM: no memory for %u KB (%08x)\n", size >> 10, (unsigned)u); return NULL; }
    CHK(sceGxmMapMemory(p, size, attr));
    if (id) *id = u;
    return p;
}
static void *usse_alloc(int frag, uint32_t size, unsigned int *off)
{
    void *p = NULL;
    SceUID u = sceKernelAllocMemBlock("djv_usse", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, (size + 4095) & ~4095u, NULL);
    if (u < 0 || sceKernelGetMemBlockBase(u, &p) < 0) return NULL;
    if (frag) CHK(sceGxmMapFragmentUsseMemory(p, size, off)); else CHK(sceGxmMapVertexUsseMemory(p, size, off));
    return p;
}

/* ---- simple texture memory: a CDRAM pool in power-of-two size classes */
#define POOL (40u << 20)
static uint8_t *pool; static uint32_t pool_top;
static void *freel[24];
static int cls(uint32_t n) { int c = 8; while ((1u << c) < n) c++; return c; }
static void *pool_get(uint32_t n)
{
    int c = cls(n);
    if (freel[c]) { void *p = freel[c]; freel[c] = *(void **)p; return p; }
    if (pool_top + (1u << c) > POOL) return NULL;
    void *p = pool + pool_top; pool_top += 1u << c;
    return p;
}
static void pool_put(void *p, uint32_t n) { int c = cls(n); *(void **)p = freel[c]; freel[c] = p; }

/* ---- screens and render targets */
typedef struct { SceGxmColorSurface cs; SceGxmSyncObject *sync; void *mem; uint32_t stride; } Screen;
static Screen scr[3];
static SceGxmRenderTarget *scr_rt;
static SceGxmDepthStencilSurface scr_ds;
typedef struct { uint32_t fbp, w, h; SceGxmRenderTarget *rt; SceGxmColorSurface cs; void *mem; SceUID id; uint32_t seen; uint64_t used; } Rtt;
#define NRTT 4
static Rtt rtt[NRTT];
static uint32_t scr_of[2] = {~0u, ~0u};                      /* GS frame base of the two display buffers ... */
static int scr_idx[2] = {-1, -1};                            /* ... and the screen each one has now */
static int shown = -1, prev_shown = -1;
static int cur_t = -1;                                       /* open scene: -1 none, 0-2 screen, 16+ render target */
static uint32_t frame_no; static int fidx;
static Vtx *vbuf[FRAMES]; static uint16_t *ibuf[FRAMES]; static uint8_t *ubuf[FRAMES];
static uint32_t nv, ni, nu;                                  /* used in this frame's buffers */
static uint32_t bv, bi;                                      /* start of the running batch */
int gxm_skip;                                                /* this frame is not drawn */
struct GxmStat gxm_stat;

typedef struct { void *base; } DispData;
static void disp_cb(const void *d)
{
    SceDisplayFrameBuf fb;
    memset(&fb, 0, sizeof fb);
    fb.size = sizeof fb; fb.base = ((const DispData *)d)->base; fb.pitch = SCR_W;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8; fb.width = SCR_W; fb.height = SCR_H;
    sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayWaitVblankStart();
}
static void *pat_alloc(void *u, SceSize n) { (void)u; return malloc(n); }
static void pat_free(void *u, void *p) { (void)u; free(p); }

int gxm_init(void)
{
    SceGxmInitializeParams ip;
    memset(&ip, 0, sizeof ip);
    ip.displayQueueMaxPendingCount = 1; ip.displayQueueCallback = disp_cb; ip.displayQueueCallbackDataSize = sizeof(DispData);
    ip.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;
    int r = sceGxmInitialize(&ip);
    LOG("GXM: init %08x\n", (unsigned)r);
    if (r < 0) return r;
    const uint32_t RW = SCE_GXM_MEMORY_ATTRIB_RW, RD = SCE_GXM_MEMORY_ATTRIB_READ;
    SceGxmContextParams cp;
    memset(&cp, 0, sizeof cp);
    unsigned int fuo = 0;
    const uint32_t UN = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, CD = SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW;
    cp.hostMem = malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE); cp.hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
    cp.vdmRingBufferMem = gpu_alloc(UN, SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE, RD, NULL); cp.vdmRingBufferMemSize = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
    cp.vertexRingBufferMem = gpu_alloc(UN, SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE, RD, NULL); cp.vertexRingBufferMemSize = SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE;
    cp.fragmentRingBufferMem = gpu_alloc(UN, SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE, RD, NULL); cp.fragmentRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE;
    cp.fragmentUsseRingBufferMem = usse_alloc(1, SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE, &fuo);
    cp.fragmentUsseRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE; cp.fragmentUsseRingBufferOffset = fuo;
    r = sceGxmCreateContext(&cp, &ctx);
    if (r < 0) { LOG("GXM: context %08x\n", (unsigned)r); return r; }
    SceGxmRenderTargetParams tp;
    memset(&tp, 0, sizeof tp);
    tp.width = SCR_W; tp.height = SCR_H; tp.scenesPerFrame = 2; tp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE; tp.driverMemBlock = -1;
    CHK(sceGxmCreateRenderTarget(&tp, &scr_rt));
    for (int i = 0; i < 3; i++) {
        scr[i].mem = gpu_alloc(CD, SCR_W * SCR_H * 4, RW, NULL);
        if (!scr[i].mem) return -1;
        memset(scr[i].mem, 0, SCR_W * SCR_H * 4);
        CHK(sceGxmColorSurfaceInit(&scr[i].cs, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                   SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, SCR_W, SCR_H, SCR_W, scr[i].mem));
        CHK(sceGxmSyncObjectCreate(&scr[i].sync));
    }
    uint32_t dn = ((SCR_W + 31) & ~31u) * ((SCR_H + 31) & ~31u);
    void *dm = gpu_alloc(CD, dn * 4, RW, NULL);
    CHK(sceGxmDepthStencilSurfaceInit(&scr_ds, SCE_GXM_DEPTH_STENCIL_FORMAT_DF32, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, (SCR_W + 31) & ~31u, dm, NULL));
    sceGxmDepthStencilSurfaceSetBackgroundDepth(&scr_ds, 0.f);
    pool = gpu_alloc(CD, POOL, RD, NULL);
    if (!pool) return -1;
    for (int i = 0; i < FRAMES; i++) {
        vbuf[i] = gpu_alloc(UN, VTX_MAX * sizeof(Vtx), RD, NULL); ibuf[i] = gpu_alloc(UN, IDX_MAX * 2, RD, NULL);
        ubuf[i] = gpu_alloc(UN, UNI_BYTES, RD, NULL);
        if (!vbuf[i] || !ibuf[i] || !ubuf[i]) return -1;
    }
    /* shaders */
    SceGxmShaderPatcherParams pp;
    memset(&pp, 0, sizeof pp);
    unsigned int pvo = 0, pfo = 0;
    pp.hostAllocCallback = pat_alloc; pp.hostFreeCallback = pat_free;
    pp.bufferMem = gpu_alloc(UN, 256 << 10, RD, NULL); pp.bufferMemSize = 256 << 10;
    pp.vertexUsseMem = usse_alloc(0, 64 << 10, &pvo); pp.vertexUsseMemSize = 64 << 10; pp.vertexUsseOffset = pvo;
    pp.fragmentUsseMem = usse_alloc(1, 512 << 10, &pfo); pp.fragmentUsseMemSize = 512 << 10; pp.fragmentUsseOffset = pfo;
    CHK(sceGxmShaderPatcherCreate(&pp, &patcher));
    static const char *nm[7] = {"vgs_v", "vgs_untex_opaque_f", "vgs_untex_atest_f", "vgs_tex_mod_opaque_f", "vgs_tex_mod_atest_f",
                                "vgs_tex_full_opaque_f", "vgs_tex_full_atest_f"};
    uint8_t *bank = memalign(16, sizeof kVgsShaderBankGxb);
    memcpy(bank, kVgsShaderBankGxb, sizeof kVgsShaderBankGxb);
    uint32_t cnt; memcpy(&cnt, bank + 8, 4);
    for (uint32_t i = 0; i < cnt; i++) {
        uint32_t e[6]; memcpy(e, bank + 16 + 24 * i, 24);
        for (int k = 0; k < 7; k++)
            if (!strcmp((char *)bank + e[2], nm[k])) {
                const SceGxmProgram *g = (const SceGxmProgram *)(bank + e[3]);
                if (k) fgxp[k - 1] = g; else vgxp = g;
            }
    }
    SceGxmShaderPatcherId vid;
    CHK(sceGxmProgramCheck(vgxp));
    CHK(sceGxmShaderPatcherRegisterProgram(patcher, vgxp, &vid));
    static const char *an[4] = {"a_pos", "a_stq", "a_color", "a_fog"};
    static const uint8_t ao[4] = {0, 12, 24, 28}, ac[4] = {3, 3, 4, 1};
    SceGxmVertexAttribute at[4]; SceGxmVertexStream vs = {sizeof(Vtx), SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
    for (int i = 0; i < 4; i++) {
        const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(vgxp, an[i]);
        at[i].streamIndex = 0; at[i].offset = ao[i]; at[i].componentCount = ac[i];
        at[i].format = i == 2 ? SCE_GXM_ATTRIBUTE_FORMAT_U8N : SCE_GXM_ATTRIBUTE_FORMAT_F32;
        at[i].regIndex = p ? sceGxmProgramParameterGetResourceIndex(p) : 0;
        if (!p) LOG("GXM: vertex shader has no %s\n", an[i]);
    }
    CHK(sceGxmShaderPatcherCreateVertexProgram(patcher, vid, at, 4, &vs, 1, &vprog));
    u_vp = sceGxmProgramFindParameterByName(vgxp, "u_vp");
    for (int i = 0; i < 6; i++) {
        CHK(sceGxmShaderPatcherRegisterProgram(patcher, fgxp[i], &fid[i]));
        u_fog[i] = sceGxmProgramFindParameterByName(fgxp[i], "u_fog_col"); u_par[i] = sceGxmProgramFindParameterByName(fgxp[i], "u_gs_params");
        u_at[i] = sceGxmProgramFindParameterByName(fgxp[i], "u_atest"); u_cm[i] = sceGxmProgramFindParameterByName(fgxp[i], "u_clamp_mode");
        u_cr[i] = sceGxmProgramFindParameterByName(fgxp[i], "u_clamp_rect");
    }
    notif = sceGxmGetNotificationRegion();
    for (int i = 0; i < FRAMES; i++) notif[i] = 0;
    LOG("GXM: ready; %s\n", vita_mem_line());
    return 0;
}

/* ---- fragment programs by shader and blending */
static struct { uint32_t key; SceGxmFragmentProgram *p; } fps[64]; static int nfps;
static SceGxmFragmentProgram *frag(int sh, int bf, int bs, int bd, int cm)
{
    uint32_t key = (uint32_t)sh | (uint32_t)bf << 4 | (uint32_t)bs << 8 | (uint32_t)bd << 12 | (uint32_t)cm << 16 | 1u << 31;
    for (int i = 0; i < nfps; i++) if (fps[i].key == key) return fps[i].p;
    if (nfps == 64) return fps[0].p;
    SceGxmBlendInfo b;
    memset(&b, 0, sizeof b);
    b.colorMask = cm; b.colorFunc = bf; b.alphaFunc = bf ? SCE_GXM_BLEND_FUNC_ADD : SCE_GXM_BLEND_FUNC_NONE;
    b.colorSrc = bs; b.colorDst = bd; b.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE; b.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO;
    SceGxmFragmentProgram *p = NULL;
    CHK(sceGxmShaderPatcherCreateFragmentProgram(patcher, fid[sh], SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE,
                                                 bf || cm != 15 ? &b : NULL, vgxp, &p));
    fps[nfps].key = key; fps[nfps].p = p;
    return fps[nfps++].p;
}

/* ---- textures: decoded from video memory once per content */
extern uint32_t gs_page_gen[512];
uint32_t gs_range_gen(uint32_t bp, uint32_t bw, int psm, uint32_t w, uint32_t h);
int gs_read_tex(uint32_t bp, uint32_t bw, int psm, uint32_t w, uint32_t h, void *out, uint32_t st);
uint32_t gs_content(uint32_t bp, uint32_t bw, int psm, uint32_t w, uint32_t h);
typedef struct { uint64_t key; uint32_t id, bytes, texa; uint64_t used; void *mem; int pal; SceGxmTexture t; } Tex;
#define NTEX 2048
static Tex tex[NTEX];
static struct { void *p; uint32_t n; uint32_t at; } dead[8192]; static int ndead;
static void scene_end(void);
static void reap(int all)
{
    int k = 0;
    for (int i = 0; i < ndead; i++)
        if (all || frame_no - dead[i].at > FRAMES) pool_put(dead[i].p, dead[i].n); else dead[k++] = dead[i];
    ndead = k;
}
static void kill_tex(Tex *t)
{
    if (t->mem) {
        if (ndead == 8192) { scene_end(); sceGxmFinish(ctx); reap(1); }
        dead[ndead].p = t->mem; dead[ndead].n = t->bytes; dead[ndead++].at = frame_no;
    }
    memset(t, 0, sizeof *t);
}
static void *tex_mem(uint32_t n)
{
    void *p = pool_get(n);
    if (p) return p;
    for (int i = 0; i < NTEX; i++) if (tex[i].mem && frame_no - tex[i].used > 30) kill_tex(&tex[i]);
    gxm_stat.tex_flush++;
    double t0 = hle_host_seconds();
    scene_end(); sceGxmFinish(ctx); reap(1);
    gxm_stat.fin_us += (uint64_t)((hle_host_seconds() - t0) * 1e6);
    if ((p = pool_get(n))) return p;
    /* what is free is in pieces of other sizes: everything from the start. The GPU is done with it, and the next draws
     * make their textures again */
    LOG("GXM: texture memory made anew (%u bytes wanted)\n", n);
    memset(tex, 0, sizeof tex); memset(freel, 0, sizeof freel);
    ndead = 0; pool_top = 0;
    return pool_get(n);
}
static void *uni_get(uint32_t n)
{
    nu = (nu + 63) & ~63u;
    if (nu + n > UNI_BYTES) return NULL;
    void *p = ubuf[fidx] + nu; nu += n;
    return p;
}
static SceGxmTexture *texture(uint64_t t0, uint64_t clamp, uint64_t t1)
{
    uint32_t tbp = GS_F(t0, 0, 14), tbw = GS_F(t0, 14, 6), w = 1u << (GS_F(t0, 26, 4) > 10 ? 10 : GS_F(t0, 26, 4)), h = 1u << (GS_F(t0, 30, 4) > 10 ? 10 : GS_F(t0, 30, 4));
    int psm = GS_F(t0, 20, 6), cpsm = GS_F(t0, 51, 4), csa = GS_F(t0, 56, 5);
    static SceGxmTexture out;
    int linear = (t1 >> 5) & 1, mn = GS_F(t1, 6, 3), i;
    linear |= mn == 1 || mn >= 4;
    if (psm == PSM_CT32 || psm == PSM_CT24)
        for (i = 0; i < NRTT; i++)
            if (rtt[i].rt && rtt[i].fbp == tbp && gs_range_gen(tbp, tbw, 0, w, h) <= rtt[i].used) {
                CHK(sceGxmTextureInitLinear(&out, rtt[i].mem, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, rtt[i].w, rtt[i].h, 0));
                goto params;
            }
    int pal = !(psm == PSM_CT32 || psm == PSM_CT24 || psm == PSM_CT16 || psm == PSM_CT16S || (psm & 0x30) == 0x30);
    uint64_t key = (t0 & 0x3FFFFFFFFull) | 1ull << 63;
    /* what the memory holds there now; worked out again only after a write to its pages */
    static struct { uint64_t key; uint32_t gen, id; } memo[256];
    uint32_t gen = gs_range_gen(tbp, tbw, psm, w, h), hsh = (uint32_t)((key ^ key >> 23 ^ key >> 11) * 2654435761u) >> 22, id;
    if (memo[hsh & 255].key != key || memo[hsh & 255].gen != gen) {
        memo[hsh & 255].key = key; memo[hsh & 255].gen = gen; memo[hsh & 255].id = gs_content(tbp, tbw, psm, w, h);
    }
    id = memo[hsh & 255].id;
    hsh = ((hsh ^ id) * 2654435761u) >> 21;
    Tex *t = NULL, *old = NULL;
    for (i = 0; i < 8; i++) {
        Tex *e = &tex[(hsh + i) & (NTEX - 1)];
        if (e->key == key && e->id == id) { t = e; break; }
        if (!old || (old->key && (!e->key || e->used < old->used))) old = e;
    }
    if (!t) { t = old; kill_tex(t); }
    uint32_t texa = pal ? 0 : (uint32_t)gs_reg[GS_TEXA] ^ (uint32_t)(gs_reg[GS_TEXA] >> 32) * 3u;
    if (t->key != key || t->id != id || t->texa != texa) {
        uint32_t st = (w + 7) & ~7u, n = st * h * (pal ? 1 : 4);
        kill_tex(t);
        void *m = tex_mem(n < 64 ? 64 : n);
        if (!m) { static int once; if (!once++) LOG("GXM: texture memory full\n"); return NULL; }
        gxm_stat.tex_new++; gxm_stat.tex_bytes += n;
        double t0_ = hle_host_seconds();
        gs_sync(tbp, tbw, psm, w, h);
        if (gs_read_tex(tbp, tbw, psm, w, h, m, st)) ;
        else if (pal) {
            uint8_t *d = m;
            for (uint32_t y = 0; y < h; y++, d += st) for (uint32_t x = 0; x < w; x++) d[x] = (uint8_t)gs_rd(tbp, tbw, psm, x, y);
        } else {
            uint32_t *d = m;
            for (uint32_t y = 0; y < h; y++, d += st) for (uint32_t x = 0; x < w; x++) {
                uint32_t c = gs_rd(tbp, tbw, psm, x, y);
                if ((psm & 15) == 2 || (psm & 15) == 10) c = gs_expand16(c, gs_reg[GS_TEXA]);
                else if ((psm & 15) == 1) c |= ((gs_reg[GS_TEXA] >> 15) & 1) && !c ? 0 : GS_F(gs_reg[GS_TEXA], 0, 8) << 24;
                d[x] = c;
            }
        }
        gxm_stat.tex_us += (uint64_t)((hle_host_seconds() - t0_) * 1e6);
        t->key = key; t->id = id; t->bytes = n < 64 ? 64 : n; t->mem = m; t->pal = pal; t->texa = texa;
        CHK(sceGxmTextureInitLinear(&t->t, m, pal ? SCE_GXM_TEXTURE_FORMAT_P8_ABGR : SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, w, h, 0));
    }
    t->used = frame_no;
    out = t->t;
    if (pal) {
        /* the palette of this draw: in the frame's own memory, reused while the CLUT stays */
        static uint32_t pg, pf; static int pc = -1; static uint64_t pta; static void *pp;
        int four = psm != PSM_T8 && psm != PSM_T8H, code = four ? 1 + csa : 0, c16 = !(cpsm == PSM_CT32 || cpsm == PSM_CT24);
        code |= c16 << 8;
        if (!pp || pg != gs_clut_gen || pf != frame_no || pc != code || pta != gs_reg[GS_TEXA]) {
            uint32_t *p = uni_get(1024);
            if (!p) return NULL;
            int k = four ? 16 : 256, base = four ? csa * 16 : 0;
            for (i = 0; i < k; i++) {
                int e = i + base;
                p[i] = c16 ? gs_expand16((gs_clut[e & 255] >> ((e >> 8 & 1) * 16)) & 0xFFFF, gs_reg[GS_TEXA]) : gs_clut[e & 255];
            }
            pp = p; pg = gs_clut_gen; pf = frame_no; pc = code; pta = gs_reg[GS_TEXA];
        }
        CHK(sceGxmTextureSetPalette(&out, pp));
    }
params:
    sceGxmTextureSetMagFilter(&out, linear ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetMinFilter(&out, linear ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetUAddrMode(&out, (clamp & 3) == 0 ? SCE_GXM_TEXTURE_ADDR_REPEAT : SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(&out, (clamp >> 2 & 3) == 0 ? SCE_GXM_TEXTURE_ADDR_REPEAT : SCE_GXM_TEXTURE_ADDR_CLAMP);
    return &out;
}

/* ---- scenes */
static void scene_end(void)
{
    if (cur_t < 0) return;
    CHK(sceGxmEndScene(ctx, NULL, NULL));
    cur_t = -1;
}
static uint32_t scenes_scr;
static void scene_begin(int t)
{
    if (cur_t == t) return;
    scene_end();
    double t0 = hle_host_seconds();
    if (t < 16) {
        /* the depth buffer survives a second scene of one frame only when it was stored: always stored, loaded on demand */
        sceGxmDepthStencilSurfaceSetForceLoadMode(&scr_ds, scenes_scr ? SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED : SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
        sceGxmDepthStencilSurfaceSetForceStoreMode(&scr_ds, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
        CHK(sceGxmBeginScene(ctx, 0, scr_rt, NULL, NULL, scr[t].sync, &scr[t].cs, &scr_ds));
        scenes_scr++;
    } else {
        Rtt *r = &rtt[t - 16];
        CHK(sceGxmBeginScene(ctx, 0, r->rt, NULL, NULL, NULL, &r->cs, NULL));
    }
    gxm_stat.scene_us += (uint64_t)((hle_host_seconds() - t0) * 1e6);
    gxm_stat.scenes++;
    cur_t = t;
}
static int free_screen(void)
{
    for (int i = 0; i < 3; i++) if (i != shown && i != prev_shown && i != scr_idx[0] && i != scr_idx[1]) return i;
    for (int i = 0; i < 3; i++) if (i != shown && i != prev_shown) return i;
    return 0;
}
static uint32_t disp_fbp[2] = {0, 0x800};                    /* what the game shows (learned from DISPFB) */
static void rtt_drop(Rtt *r)                                 /* the GPU must be done */
{
    if (r->rt) sceGxmDestroyRenderTarget(r->rt);
    if (r->mem) { sceGxmUnmapMemory(r->mem); sceKernelFreeMemBlock(r->id); }
    memset(r, 0, sizeof *r);
}
static int target(uint32_t fbp, uint32_t fbw)
{
    for (int i = 0; i < 2; i++)
        if (disp_fbp[i] == fbp) {
            if (scr_idx[i] < 0) { scr_idx[i] = free_screen(); if (scr_idx[!i] == scr_idx[i]) scr_idx[!i] = -1; scenes_scr = 0; }
            return scr_idx[i];
        }
    int free_ = -1;
    for (int i = 0; i < NRTT; i++) { if (rtt[i].rt && rtt[i].fbp == fbp) { rtt[i].seen = frame_no; return 16 + i; } if (!rtt[i].rt && free_ < 0) free_ = i; }
    if (free_ < 0) {                                         /* all taken: the one not used for longest */
        free_ = 0;
        for (int i = 1; i < NRTT; i++) if ((int32_t)(rtt[i].seen - rtt[free_].seen) < 0) free_ = i;
        if (rtt[free_].seen == frame_no) return -1;
        scene_end(); sceGxmFinish(ctx);
        rtt_drop(&rtt[free_]);
    }
    Rtt *r = &rtt[free_];
    r->fbp = fbp; r->seen = frame_no; r->w = fbw * 64; r->h = fbw * 64 <= 256 ? 256 : 512;
    r->mem = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, r->w * r->h * 4, SCE_GXM_MEMORY_ATTRIB_RW, &r->id);
    if (!r->mem) return -1;
    memset(r->mem, 0, r->w * r->h * 4);
    SceGxmRenderTargetParams tp;
    memset(&tp, 0, sizeof tp);
    tp.width = r->w; tp.height = r->h; tp.scenesPerFrame = 4; tp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE; tp.driverMemBlock = -1;
    CHK(sceGxmCreateRenderTarget(&tp, &r->rt));
    CHK(sceGxmColorSurfaceInit(&r->cs, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                               SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, r->w, r->h, r->w, r->mem));
    LOG("GXM: render target %ux%u for GS address %x\n", r->w, r->h, fbp);
    return 16 + free_;
}

/* ---- the picture shown last as a texture: when the camera changes for a finisher the game blends the other display
 * buffer over the new picture, with an alpha (TEXA) that sinks. That buffer is a screen of ours, not video memory */
static uint32_t disp_gen[2];
static uint32_t src_w = 512, src_h = 224;                    /* the size of the game's picture */
static int old_screen(uint64_t t0)
{
    int psm = GS_F(t0, 20, 6); uint32_t bp = GS_F(t0, 0, 14);
    if (shown < 0 || (psm != PSM_CT32 && psm != PSM_CT24)) return 0;
    for (int i = 0; i < 2; i++) if (disp_fbp[i] == bp) return gs_range_gen(bp, 8, 0, 512, 224) <= disp_gen[i];   /* nothing sent there since */
    return 0;
}
static SceGxmTexture *screen_texture(uint64_t t0, uint32_t v0)
{
    static SceGxmTexture out;
    float vw = djv_stretch ? 960 : 725, vx = (960 - vw) / 2, w = 1u << GS_F(t0, 26, 4), h = 1u << GS_F(t0, 30, 4);
    for (Vtx *v = vbuf[fidx] + v0; v < vbuf[fidx] + nv; v++) {       /* a few corners */
        v->s = (v->s * w / src_w * vw + vx * v->q) / 960; v->t = v->t * h / src_h;
    }
    CHK(sceGxmTextureInitLinear(&out, scr[shown].mem, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, SCR_W, SCR_H, 0));
    sceGxmTextureSetMagFilter(&out, SCE_GXM_TEXTURE_FILTER_LINEAR); sceGxmTextureSetMinFilter(&out, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetUAddrMode(&out, SCE_GXM_TEXTURE_ADDR_CLAMP); sceGxmTextureSetVAddrMode(&out, SCE_GXM_TEXTURE_ADDR_CLAMP);
    gxm_stat.old_scr++;
    return &out;
}

/* ---- batches */
static uint32_t bprim;                                       /* PRIM of the running batch */
static void uset(void *ub, const SceGxmProgramParameter *p, float a, float b, float c, float d)
{
    if (!p) return;
    float v[4] = {a, b, c, d};
    unsigned int n = sceGxmProgramParameterGetComponentCount(p) * sceGxmProgramParameterGetArraySize(p);
    CHK(sceGxmSetUniformDataF(ub, p, 0, n > 4 ? 4 : n, v));
}
static void flush(void)
{
    uint32_t n = ni - bi;
    uint32_t v0 = bv, i0 = bi;
    bv = nv; bi = ni;
    if (!n) return;
    uint32_t p = bprim; int c = (p >> 9) & 1;
    uint64_t fr = gs_reg[GS_FRAME_1 + c], zb = gs_reg[GS_ZBUF_1 + c], sc = gs_reg[GS_SCISSOR_1 + c], al = gs_reg[GS_ALPHA_1 + c];
    uint64_t t0 = gs_reg[GS_TEX0_1 + c], cl = gs_reg[GS_CLAMP_1 + c], t1 = gs_reg[GS_TEX1_1 + c];
    uint32_t test = (uint32_t)gs_reg[GS_TEST_1 + c], fbm = (uint32_t)(fr >> 32);
    uint32_t fbw = GS_F(fr, 16, 6);
    int ztst = (test >> 17) & 3, zte = (test >> 16) & 1;
    if (!fbw || (zte && ztst == 0)) return;
    int t = target(GS_F(fr, 0, 9) * 32, fbw);
    if (t < 0) return;
    int tme = (p >> 4) & 1, fge = (p >> 5) & 1, abe = (p >> 6) & 1;
    SceGxmTexture *tx = NULL;
    int old = tme && old_screen(t0);
    if (tme && !(tx = old ? screen_texture(t0, v0) : texture(t0, cl, t1))) { gxm_stat.lost++; return; }
    scene_begin(t);
    float vx, vy, vw, vh, gw, gh;
    if (t < 16) {
        vw = djv_stretch ? 960 : 725.f; vh = 544; vx = (960 - vw) / 2; vy = 0; gw = src_w; gh = src_h;
        sceGxmSetViewport(ctx, vx + vw / 2, vw / 2, vh / 2, -vh / 2, 0.f, 1.f);
    } else {
        Rtt *r = &rtt[t - 16];
        vw = gw = r->w; vh = gh = r->h; vx = vy = 0;
        r->used = gs_range_gen(r->fbp, fbw, 0, r->w, r->h);
        sceGxmSetViewport(ctx, vw / 2, vw / 2, vh / 2, -vh / 2, 0.f, 1.f);
    }
    int x0 = (int)(vx + GS_F(sc, 0, 11) * vw / gw), x1 = (int)(vx + (GS_F(sc, 16, 11) + 1) * vw / gw + .99f) - 1;
    int y0 = (int)(vy + GS_F(sc, 32, 11) * vh / gh), y1 = (int)(vy + (GS_F(sc, 48, 11) + 1) * vh / gh + .99f) - 1;
    int mx = t < 16 ? (int)(vx + vw) - 1 : (int)vw - 1, my = (int)vh - 1;
    if (x1 > mx) x1 = mx;
    if (y1 > my) y1 = my;
    if (x0 > x1 || y0 > y1) return;
    sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_OUTSIDE, x0, y0, x1, y1);
    /* blending: colour = (A - B) * C + D */
    int bf = SCE_GXM_BLEND_FUNC_NONE, bs = SCE_GXM_BLEND_FACTOR_ONE, bd = SCE_GXM_BLEND_FACTOR_ZERO;
    float ascale = 1.f, afix = -1.f;
    if (abe) {
        int A = al & 3, B = al >> 2 & 3, C = al >> 4 & 3, D = al >> 6 & 3;
        float fix = GS_F(al, 32, 8) / 128.f;
        ascale = 255.f / 128.f;
        if (C == 2) afix = fix > 1 ? 1 : fix;
        if (old && C == 0) {                                 /* the texture's alpha is TEXA's, not the screen's */
            float a = (t0 >> 34 & 1) ? (GS_F(t0, 20, 6) == PSM_CT24 ? GS_F(gs_reg[GS_TEXA], 0, 8) : 128) * (float)(vbuf[fidx][v0].c >> 24) / (128 * 128.f) : (vbuf[fidx][v0].c >> 24) / 128.f;
            afix = a > 1 ? 1 : a;
        }
        bf = SCE_GXM_BLEND_FUNC_ADD;
        if (C == 1) { static int once; if (!once++) LOG("GXM: blending with the frame's alpha (%02x) approximated\n", (unsigned)(al & 255)); afix = 1.f; }
        if (A == B || (C == 2 && fix == 0)) { bs = D == 0 ? SCE_GXM_BLEND_FACTOR_ONE : SCE_GXM_BLEND_FACTOR_ZERO; bd = D == 1 ? SCE_GXM_BLEND_FACTOR_ONE : SCE_GXM_BLEND_FACTOR_ZERO; }
        else if (A == 0 && B == 1 && D == 1) { bs = SCE_GXM_BLEND_FACTOR_SRC_ALPHA; bd = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; }
        else if (A == 0 && B >= 2 && D == 1) { bs = SCE_GXM_BLEND_FACTOR_SRC_ALPHA; bd = SCE_GXM_BLEND_FACTOR_ONE; }
        else if (A == 0 && B >= 2 && D >= 2) { bs = SCE_GXM_BLEND_FACTOR_SRC_ALPHA; bd = SCE_GXM_BLEND_FACTOR_ZERO; if (C == 2 && fix >= 1) bf = 0; }
        else if (A == 1 && B == 0 && D == 0) { bs = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; bd = SCE_GXM_BLEND_FACTOR_SRC_ALPHA; }
        else if (A == 1 && B >= 2 && D >= 2) { bs = SCE_GXM_BLEND_FACTOR_ZERO; bd = SCE_GXM_BLEND_FACTOR_SRC_ALPHA; }
        else if (A == 1 && B >= 2 && D == 0) { bs = SCE_GXM_BLEND_FACTOR_ONE; bd = SCE_GXM_BLEND_FACTOR_SRC_ALPHA; }
        else if (A >= 2 && B == 0 && D == 1) { bf = SCE_GXM_BLEND_FUNC_REVERSE_SUBTRACT; bs = SCE_GXM_BLEND_FACTOR_SRC_ALPHA; bd = SCE_GXM_BLEND_FACTOR_ONE; }
        else if (A >= 2 && B == 1 && D == 1) { bs = SCE_GXM_BLEND_FACTOR_ZERO; bd = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; }
        else { static uint32_t seen; if (!(seen >> (al & 31) & 1)) { seen |= 1u << (al & 31); LOG("GXM: blending %02x not provided\n", (unsigned)(al & 255)); } bf = 0; }
        if (bf == SCE_GXM_BLEND_FUNC_ADD && bs == SCE_GXM_BLEND_FACTOR_ONE && bd == SCE_GXM_BLEND_FACTOR_ZERO) bf = 0;
        if (!bf) { bs = SCE_GXM_BLEND_FACTOR_ONE; bd = SCE_GXM_BLEND_FACTOR_ZERO; }
    }
    int cm = 0;
    if ((fbm & 0xFF) != 0xFF) cm |= SCE_GXM_COLOR_MASK_R;
    if ((fbm & 0xFF00) != 0xFF00) cm |= SCE_GXM_COLOR_MASK_G;
    if ((fbm & 0xFF0000) != 0xFF0000) cm |= SCE_GXM_COLOR_MASK_B;
    if ((fbm >> 24) != 0xFF) cm |= SCE_GXM_COLOR_MASK_A;
    int ate = (test & 1) && ((test >> 1) & 7) != 1, wms = cl & 3, wmt = cl >> 2 & 3, tfx = GS_F(t0, 35, 2);
    int afail = (test >> 12) & 3, atst = (test >> 1) & 7;
    if (ate && afail == 1 && atst == 0) { ate = 0; }          /* never passes, writes colour only */
    int fail_fb = (test & 1) && afail == 1 && atst == 0;
    int sh = tme ? (tfx || wms > 1 || wmt > 1 ? 4 : 2) : 0;
    sh |= ate;
    sceGxmSetVertexProgram(ctx, vprog);
    sceGxmSetFragmentProgram(ctx, frag(sh, bf, bs, bd, cm));
    sceGxmSetFrontDepthFunc(ctx, !zte || ztst == 1 || t >= 16 ? SCE_GXM_DEPTH_FUNC_ALWAYS : ztst == 2 ? SCE_GXM_DEPTH_FUNC_GREATER_EQUAL : SCE_GXM_DEPTH_FUNC_GREATER);
    sceGxmSetFrontDepthWriteEnable(ctx, zte && !(zb >> 32 & 1) && !fail_fb && t < 16 ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    void *vu, *fu;
    CHK(sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu));
    uset(vu, u_vp, 2.f / gw, 2.f / gh, 0, 0);
    CHK(sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fu));
    uint32_t fc = (uint32_t)gs_reg[GS_FOGCOL];
    uset(fu, u_fog[sh], (fc & 255) / 255.f, (fc >> 8 & 255) / 255.f, (fc >> 16 & 255) / 255.f, fge);
    uset(fu, u_par[sh], tfx, (t0 >> 34) & 1, ascale, afix);
    uset(fu, u_at[sh], (test >> 1) & 7, GS_F(test, 4, 8) / 255.f, 0, 0);
    if (sh >= 4) {
        uset(fu, u_cm[sh], wms, wmt, 1u << GS_F(t0, 26, 4), 1u << GS_F(t0, 30, 4));
        uset(fu, u_cr[sh], GS_F(cl, 4, 10), GS_F(cl, 14, 10), GS_F(cl, 24, 10), GS_F(cl, 34, 10));
    }
    if (tx) CHK(sceGxmSetFragmentTexture(ctx, 0, tx));
    CHK(sceGxmSetVertexStream(ctx, 0, vbuf[fidx] + v0));
    CHK(sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, ibuf[fidx] + i0, n));
    gxm_stat.draws++;
}
void gsb_state_change(int r)
{
    if (ni == bi) return;
    int c = (bprim >> 9) & 1;
    switch (r) {
    case GS_ST: case GS_UV: case GS_RGBAQ: case GS_FOG: case GS_XYOFFSET_1: case GS_XYOFFSET_2: case GS_TEXFLUSH: case GS_TEXCLUT:
    case GS_BITBLTBUF: case GS_TRXPOS: case GS_TRXREG: case GS_LABEL: case GS_SCANMSK: case GS_DIMX: case GS_DTHE: case GS_HWREG: return;
    case GS_TEX0_1: case GS_TEX0_2: case GS_CLAMP_1: case GS_CLAMP_2: case GS_SCISSOR_1: case GS_SCISSOR_2: case GS_ALPHA_1: case GS_ALPHA_2:
        if ((r & 1) != c) return;
        break;
    case GS_TEX1_1: case GS_TEX1_2: case GS_FBA_1: case GS_FBA_2: case GS_FRAME_1: case GS_FRAME_2: case GS_ZBUF_1: case GS_ZBUF_2:
        if ((r & 1) != c) return;
        break;
    case GS_TEST_1: case GS_TEST_2: if ((r & 1) == c) return; break;       /* 0x47 / 0x48 */
    }
    flush();
}
static float sx_, sy_;                                       /* texture coordinate scale for UV vertices */
static int room(uint32_t v, uint32_t i)
{
    if (nv + v > VTX_MAX || ni + i > IDX_MAX) { gxm_stat.lost++; return 0; }
    if (nv + v - bv > 65000) flush();
    bprim = gs_prim;
    return 1;
}
static inline void put(Vtx *o, const GsVtx *v, uint32_t col, uint32_t z, uint32_t fog)
{
    int c = (gs_prim >> 9) & 1;
    o->x = v->x * (1.f / 16); o->y = (v->y + (int)(gs_reg[GS_XYOFFSET_1 + c] >> 32 & 15)) * (1.f / 16);   /* no half-line shift */
    o->z = z * (1.f / 4294967296.f);
    if (gs_prim & 0x100) { o->s = v->u * sx_; o->t = v->v * sy_; o->q = 1; } else { o->s = v->s; o->t = v->t; o->q = v->q; }
    o->c = col; o->fog = fog * (1.f / 255);
}
void gsb_prim(int type, const GsVtx *v, int n)
{
    if (gxm_skip) return;
    uint64_t t0 = gs_reg[GS_TEX0_1 + ((gs_prim >> 9) & 1)];
    sx_ = 1.f / (16u << GS_F(t0, 26, 4)); sy_ = 1.f / (16u << GS_F(t0, 30, 4));
    const GsVtx *L = &v[n - 1];
    if (type == 3) {
        if (!room(3, 3)) return;
        Vtx *o = vbuf[fidx] + nv; int g = (gs_prim >> 3) & 1;
        for (int i = 0; i < 3; i++) { put(o + i, &v[i], g ? v[i].rgba : L->rgba, v[i].z, v[i].f); ibuf[fidx][ni++] = (uint16_t)(nv - bv + i); }
        nv += 3;
    } else {
        GsVtx q[4];
        if (!room(4, 6)) return;
        if (type == 6) {
            q[0] = q[1] = q[2] = q[3] = *L;
            q[0].x = q[2].x = v[0].x; q[0].y = q[1].y = v[0].y;
            q[0].u = q[2].u = v[0].u; q[0].v = q[1].v = v[0].v;
            q[0].s = q[2].s = v[0].s; q[0].t = q[1].t = v[0].t;
        } else {                                             /* a line or point: one GS pixel wide */
            q[0] = q[1] = v[0]; q[2] = q[3] = *L;
            int dx = abs(L->x - v[0].x), dy = abs(L->y - v[0].y);
            if (n == 1) { q[1].x += 16; q[3].x += 16; q[2].y += 16; q[3].y += 16; }
            else if (dx > dy) { q[1].y += 16; q[3].y += 16; } else { q[1].x += 16; q[3].x += 16; }
        }
        Vtx *o = vbuf[fidx] + nv; uint16_t *ix = ibuf[fidx] + ni, b = (uint16_t)(nv - bv);
        for (int i = 0; i < 4; i++) put(o + i, &q[i], type == 1 && (gs_prim >> 3 & 1) ? q[i].rgba : L->rgba, type == 6 ? L->z : q[i].z, L->f);
        ix[0] = b; ix[1] = b + 1; ix[2] = b + 2; ix[3] = b + 1; ix[4] = b + 3; ix[5] = b + 2;
        nv += 4; ni += 6;
    }
}
static inline __attribute__((always_inline)) void vert412(uint32_t *u, const uint32_t *w, int ox, int oy)
{
#ifdef __arm__
    const uint32x4_t msk = {0xFFFF, 0xFFFF, 0x0FFFFFF0, 0xFF0}; const int32x4_t off = {ox, oy, 0, 0};
    const float32x4_t scl = {1.f / 16, 1.f / 16, 1.f / 68719476736.f, 1.f / (16 * 255)};
    uint32x4_t st = vld1q_u32(w), xy = vld1q_u32(w + 8);
    uint16x4_t c4 = vmovn_u32(vld1q_u32(w + 4));
    uint32x2_t col = vreinterpret_u32_u8(vmovn_u16(vcombine_u16(c4, c4)));
    uint32x4_t pf = vreinterpretq_u32_f32(vmulq_f32(vcvtq_f32_s32(vsubq_s32(vreinterpretq_s32_u32(vandq_u32(xy, msk)), off)), scl));
    uint32x2x2_t a = vtrn_u32(vget_high_u32(pf), vget_low_u32(st));       /* z s | fog t */
    uint32x2x2_t cf = vtrn_u32(col, a.val[1]);                             /* colour fog | colour t */
    vst1q_u32(u, vcombine_u32(vget_low_u32(pf), a.val[0]));
    vst1q_u32(u + 4, vcombine_u32(vext_u32(cf.val[1], vget_high_u32(st), 1), cf.val[0]));
#else
    Vtx *o = (Vtx *)u;
    u[3] = w[0]; u[4] = w[1]; u[5] = w[2];
    u[6] = (w[4] & 255) | (w[5] & 255) << 8 | (w[6] & 255) << 16 | w[7] << 24;
    o->x = (int)((w[8] & 0xFFFF) - ox) * (1.f / 16); o->y = (int)((w[9] & 0xFFFF) - oy) * (1.f / 16);
    o->z = (float)((w[10] >> 4) & 0xFFFFFF) * (1.f / 4294967296.f);
    o->fog = (w[11] >> 4 & 255) * (1.f / 255);
#endif
}
/* the VU1 output: (ST, RGBAQ, XYZF2) x n, smooth shaded strips and lists */
int gsb_verts412(const uint8_t *p, uint32_t n)
{
    int type = gs_prim & 7;
    if (gxm_skip) return 1;
    if (!(gs_prim & 8) || (gs_prim & 0x100) || type < 3 || type > 5) return 0;
    if (!room(n, n * 3 + 4)) return 1;                       /* + 4: what the last strip vertex writes and drops */
    const uint32_t *w = (const uint32_t *)p;
    int c = (gs_prim >> 9) & 1;
    uint64_t of = gs_reg[GS_XYOFFSET_1 + c];
    int ox = (int)GS_F(of, 0, 16), oy = (int)(GS_F(of, 32, 16) & ~15u);
    Vtx *o = vbuf[fidx] + nv; uint16_t *ix = ibuf[fidx] + ni; uint32_t b = nv - bv;
    gfx_stat.prims[type]++;
    if (type == 4) {                                         /* nearly everything: the indices are always written, and kept if drawn */
        uint32_t i = 0;
        for (; i < n && i < 2; i++, w += 12, o++) vert412((uint32_t *)o, w, ox, oy);
#ifdef __arm__
        uint16x4_t v = vadd_u16(vcreate_u16(0x0000000200010000ull), vdup_n_u16((uint16_t)b));
        const uint16x4_t one = vdup_n_u16(1);
        for (; i < n; i++, w += 12, o++) {
            vert412((uint32_t *)o, w, ox, oy);
            vst1_u16(ix, v); v = vadd_u16(v, one);
            ix += w[11] & 0x8000 ? 0 : 3;
        }
#else
        for (; i < n; i++, w += 12, o++) {
            uint32_t v = b + i;
            vert412((uint32_t *)o, w, ox, oy);
            ix[0] = (uint16_t)(v - 2); ix[1] = (uint16_t)(v - 1); ix[2] = (uint16_t)v;
            ix += w[11] & 0x8000 ? 0 : 3;
        }
#endif
    } else for (uint32_t i = 0, k = 0; i < n; i++, w += 12, o++) {
        uint32_t adc = w[11] >> 15 & 1, v = b + i;
        vert412((uint32_t *)o, w, ox, oy);
        if (type == 5) { if (i >= 2 && !adc) { ix[0] = (uint16_t)b; ix[1] = (uint16_t)(v - 1); ix[2] = (uint16_t)v; ix += 3; } }
        else if (++k == 3) { k = 0; if (!adc) { ix[0] = (uint16_t)(v - 2); ix[1] = (uint16_t)(v - 1); ix[2] = (uint16_t)v; ix += 3; } }
    }
    nv += n; ni = (uint32_t)(ix - ibuf[fidx]);
    return 1;
}
/* a batch of geo.c: its vertices are made already, only the drawing offset is missing */
int gsb_geo(const GeoB *b, const uint8_t *fl, const GeoV *v, uint32_t extra)
{
    if (gxm_skip) return 1;
    uint32_t n = b->nv + extra, nt = b->ntri;
    if (!room(n, nt * 3 + extra + 16)) return 1;                     /* + 16: the indices are written in pieces */
    uint64_t of = gs_reg[GS_XYOFFSET_1 + ((gs_prim >> 9) & 1)];
    float ox = (float)GS_F(of, 0, 16) * (1.f / 16), oy = (float)(GS_F(of, 32, 16) & ~15u) * (1.f / 16);
    Vtx *o = vbuf[fidx] + nv; uint16_t *ix = ibuf[fidx] + ni; uint32_t base = nv - bv;
    const uint8_t *t = (const uint8_t *)b + b->tri;
    gfx_stat.prims[4]++;
#ifdef __arm__
    const float32x4_t off = {ox, oy, 0, 0};
    for (uint32_t i = 0; i < n; i++, v++, o++) {
        __builtin_prefetch(v + 6);
        float32x4_t p = vld1q_f32((const float *)v), q = vld1q_f32((const float *)v + 4);
        vst1q_f32((float *)o, vsubq_f32(p, off)); vst1q_f32((float *)o + 4, q);
    }
#else
    for (uint32_t i = 0; i < n; i++) { memcpy(o + i, v + i, sizeof *o); o[i].x -= ox; o[i].y -= oy; }
#endif
    if (fl) for (uint32_t i = 0; i < nt; i++, t += 3) {
        ix[0] = (uint16_t)(base + t[0]); ix[1] = (uint16_t)(base + t[1]); ix[2] = (uint16_t)(base + t[2]);
        ix += fl[t[0]] | fl[t[1]] | fl[t[2]] ? 0 : 3;
    } else {
#ifdef __arm__
        const uint16x8_t k = vdupq_n_u16((uint16_t)base);
        for (uint32_t i = 0; i < nt * 3; i += 16) {
            uint8x16_t a = vld1q_u8(t + i);
            vst1q_u16(ix + i, vaddw_u8(k, vget_low_u8(a))); vst1q_u16(ix + i + 8, vaddw_u8(k, vget_high_u8(a)));
        }
#else
        for (uint32_t i = 0; i < nt * 3; i++) ix[i] = (uint16_t)(base + t[i]);
#endif
        ix += nt * 3;
    }
    for (uint32_t i = 0; i < extra; i++) *ix++ = (uint16_t)(base + b->nv + i);
    nv += n; ni = (uint32_t)(ix - ibuf[fidx]);
    return 1;
}
/* XYZF2 x n: strips and lists of one colour */
int gsb_verts4(const uint8_t *p, uint32_t n)
{
    int type = gs_prim & 7;
    if (gxm_skip) return 1;
    if ((gs_prim & 0x100) || type < 3 || type > 4) return 0;
    if (!room(n, n * 3)) return 1;
    const uint32_t *w = (const uint32_t *)p;
    int c = (gs_prim >> 9) & 1;
    uint64_t of = gs_reg[GS_XYOFFSET_1 + c], st = gs_reg[GS_ST], cq = gs_reg[GS_RGBAQ];
    int ox = (int)GS_F(of, 0, 16), oy = (int)(GS_F(of, 32, 16) & ~15u);
    const uint32_t a[12] = {(uint32_t)st, (uint32_t)(st >> 32), (uint32_t)(cq >> 32), 0, cq & 255, cq >> 8 & 255, cq >> 16 & 255, cq >> 24 & 255};
    Vtx *o = vbuf[fidx] + nv; uint16_t *ix = ibuf[fidx] + ni; uint32_t b = nv - bv;
    gfx_stat.prims[type]++;
    for (uint32_t i = 0, k = 0; i < n; i++, w += 4, o++) {
        uint32_t t[12], v = b + i;
        memcpy(t, a, 32); memcpy(t + 8, w, 16);
        vert412((uint32_t *)o, t, ox, oy);
        if (type == 3 ? ++k < 3 : i < 2) continue;
        k = 0;
        if (!(w[3] & 0x8000)) { ix[0] = (uint16_t)(v - 2); ix[1] = (uint16_t)(v - 1); ix[2] = (uint16_t)v; ix += 3; }
    }
    nv += n; ni = (uint32_t)(ix - ibuf[fidx]);
    return 1;
}
void gsb_vram_changed(uint32_t a, uint32_t b, int c, uint32_t d, uint32_t e, uint32_t f, uint32_t h) { (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)h; }
void gsb_vram_needed(uint32_t a, uint32_t b, int c, uint32_t d, uint32_t e, uint32_t f, uint32_t h) { (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)h; }

static void frame_next(void)
{
    frame_no++;
    fidx = frame_no % FRAMES;
    double t0 = hle_host_seconds();
    if (frame_no >= FRAMES) while ((int32_t)(notif[fidx] - (frame_no - FRAMES)) < 0) { sceKernelDelayThread(200); if (hle_host_seconds() - t0 > 2) { LOG("GXM: the GPU does not finish\n"); break; } }
    gxm_stat.wait_us += (uint64_t)((hle_host_seconds() - t0) * 1e6);
    nv = ni = nu = bv = bi = 0;
    reap(0);
}
/* the region clip works in tiles of 32 pixels: what it let through beside the picture is covered */
static void bars(void)
{
    if (nv + 8 > VTX_MAX || ni + 12 > IDX_MAX) return;
    const float x[4] = {0, 117.5f, 842.5f, 960};
    Vtx *o = vbuf[fidx] + nv; uint16_t *ix = ibuf[fidx] + ni;
    memset(o, 0, 8 * sizeof *o);
    for (int i = 0; i < 8; i++) { o[i].x = x[i >> 1]; o[i].y = (i & 1) ? 544.f : 0.f; o[i].c = 0xFF000000u; o[i].q = 1; }
    for (int i = 0; i < 2; i++, ix += 6) { int b = i * 4; ix[0] = b; ix[1] = b + 1; ix[2] = b + 2; ix[3] = b + 1; ix[4] = b + 3; ix[5] = b + 2; }
    sceGxmSetViewport(ctx, 480, 480, 272, -272, 0.f, 1.f);
    sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_NONE, 0, 0, 959, 543);
    sceGxmSetVertexProgram(ctx, vprog);
    sceGxmSetFragmentProgram(ctx, frag(0, 0, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, 15));
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    void *vu, *fu;
    CHK(sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu));
    uset(vu, u_vp, 2.f / 960, 2.f / 544, 0, 0);
    CHK(sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fu));
    uset(fu, u_fog[0], 0, 0, 0, 0); uset(fu, u_par[0], 0, 0, 1, -1); uset(fu, u_at[0], 1, 0, 0, 0);
    CHK(sceGxmSetVertexStream(ctx, 0, o));
    CHK(sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, ibuf[fidx] + ni, 12));
    nv += 8; ni += 12; bv = nv; bi = ni;
}
/* ---- movies: the decoder's pictures as they are; the GPU turns YCbCr into RGB */
static void *mv_mem[GXM_MOVIE_BUFS];
int gxm_movie_open(void)
{
    for (int i = 0; i < GXM_MOVIE_BUFS; i++)
        if (!mv_mem[i] && !(mv_mem[i] = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 640 * 448 * 3 / 2, SCE_GXM_MEMORY_ATTRIB_READ, NULL)))
            if (!(mv_mem[i] = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 640 * 448 * 3 / 2, SCE_GXM_MEMORY_ATTRIB_READ, NULL))) return -1;
    return 0;
}
void *gxm_movie_buf(int i) { return mv_mem[i]; }
static void show_screen(int s)
{
    SceGxmNotification nf = {notif + fidx, frame_no};
    CHK(sceGxmEndScene(ctx, NULL, &nf));
    cur_t = -1;
    sceGxmPadHeartbeat(&scr[s].cs, scr[s].sync);
    DispData d = {scr[s].mem};
    int old = shown < 0 ? s : shown;
    double t0 = hle_host_seconds();
    CHK(sceGxmDisplayQueueAddEntry(scr[old].sync, scr[s].sync, &d));
    gxm_stat.wait_us += (uint64_t)((hle_host_seconds() - t0) * 1e6);
    prev_shown = shown; shown = s;
    gxm_stat.frames++;
    frame_next();
}
void gxm_movie_show(int buf)                                 /* -1: a black picture */
{
    flush();
    scr_idx[0] = scr_idx[1] = -1;                            /* what the game had begun is not shown any more */
    scene_end();
    int s = free_screen();
    scenes_scr = 0;
    scene_begin(s);
    Vtx *o = vbuf[fidx] + nv; uint16_t *ix = ibuf[fidx] + ni;
    const float w = 725, x0 = (960 - w) / 2;                 /* always 4:3: they were filmed so */
    memset(o, 0, 8 * sizeof *o);
    for (int i = 0; i < 8; i++) {
        int m = i >= 4;                                      /* 0-3: black behind everything, 4-7: the picture */
        o[i].x = m ? x0 + ((i >> 1) & 1) * w : ((i >> 1) & 1) * 960.f; o[i].y = (i & 1) ? 544.f : 0.f;
        o[i].s = (i >> 1) & 1; o[i].t = i & 1; o[i].q = 1; o[i].c = m ? 0xFF808080u : 0xFF000000u;
    }
    for (int b = 0; b < 8; b += 4, ix += 6) { ix[0] = b; ix[1] = b + 1; ix[2] = b + 2; ix[3] = b + 1; ix[4] = b + 3; ix[5] = b + 2; }
    sceGxmSetViewport(ctx, 480, 480, 272, -272, 0.f, 1.f);
    sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_NONE, 0, 0, 959, 543);
    sceGxmSetVertexProgram(ctx, vprog);
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    static SceGxmTexture tx;
    for (int k = 0; k < (buf >= 0 ? 2 : 1); k++) {
        int sh = k ? 2 : 0;
        void *vu, *fu;
        sceGxmSetFragmentProgram(ctx, frag(sh, 0, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO, 15));
        CHK(sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu));
        uset(vu, u_vp, 2.f / 960, 2.f / 544, 0, 0);
        CHK(sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fu));
        uset(fu, u_fog[sh], 0, 0, 0, 0); uset(fu, u_par[sh], 0, 0, 1, -1); uset(fu, u_at[sh], 1, 0, 0, 0);
        if (k) {
            CHK(sceGxmTextureInitLinear(&tx, mv_mem[buf], SCE_GXM_TEXTURE_FORMAT_YUV420P3_CSC0, 640, 448, 0));
            sceGxmTextureSetMinFilter(&tx, SCE_GXM_TEXTURE_FILTER_LINEAR); sceGxmTextureSetMagFilter(&tx, SCE_GXM_TEXTURE_FILTER_LINEAR);
            sceGxmTextureSetUAddrMode(&tx, SCE_GXM_TEXTURE_ADDR_CLAMP); sceGxmTextureSetVAddrMode(&tx, SCE_GXM_TEXTURE_ADDR_CLAMP);
            sceGxmSetYuvProfile(ctx, 0, SCE_GXM_YUV_PROFILE_BT601_STANDARD);
            CHK(sceGxmSetFragmentTexture(ctx, 0, &tx));
        }
        CHK(sceGxmSetVertexStream(ctx, 0, o));
        CHK(sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, ibuf[fidx] + ni + 6 * k, 6));
    }
    nv += 8; ni += 12; bv = nv; bi = ni;
    show_screen(s);
}
/* the game shows the frame at fbp (GS block address) */
void gxm_present(uint32_t fbp, uint32_t w, uint32_t h)
{
    flush();
    int k = disp_fbp[0] == fbp ? 0 : disp_fbp[1] == fbp ? 1 : -1;
    if (k < 0) { static int nx; k = nx; nx ^= 1; disp_fbp[k] = fbp; scr_idx[k] = -1; LOG("GXM: display buffer %d at %x (%ux%u)\n", k, fbp, w, h); }
    if (w >= 256 && w <= 1024) src_w = w;
    if (h >= 200 && h <= 1024) src_h = h;
    disp_gen[k] = gs_range_gen(fbp, 8, 0, 512, 224);
    if (scr_idx[k] < 0) {                                    /* nothing new was drawn */
        gxm_stat.empty++;
        /* but the buffers, which only a shown picture empties, fill up: with them full nothing would ever be drawn again */
        if (nv > VTX_MAX / 2 || ni > IDX_MAX / 2 || nu > UNI_BYTES / 2) {
            if (gxm_stat.rescued++ < 20) LOG("GXM: buffers full without a picture (%u vertices, %u indices), emptied\n", nv, ni);
            scene_end(); sceGxmFinish(ctx);
            notif[fidx] = frame_no;
            frame_next();
        }
        return;
    }
    int s = scr_idx[k];
    scene_begin(s);
    if (!djv_stretch) bars();
    show_screen(s);
    scr_idx[k] = -1;
}

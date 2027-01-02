#ifndef GS_GXM_H
#define GS_GXM_H
#include <stdint.h>
int gxm_init(void);
void gxm_present(uint32_t fbp, uint32_t w, uint32_t h);
enum { GXM_MOVIE_BUFS = 6 };                                 /* 640x448 Y, Cb, Cr one after the other */
int gxm_movie_open(void);
void *gxm_movie_buf(int i);
void gxm_movie_show(int buf);
extern int gxm_skip, djv_stretch;
const char *vita_mem_line(void);
extern struct GxmStat { uint32_t frames, scenes, draws, tex_new, tex_flush, lost, empty, old_scr, rescued; uint64_t tex_bytes, wait_us, tex_us, fin_us, scene_us; } gxm_stat;
#endif

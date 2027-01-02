#ifndef GFX_REF_H
#define GFX_REF_H
#include <stdint.h>
int gfx_ref_split(int ch, const uint8_t *p, uint32_t n, uint32_t *head, uint32_t *tok);
void gfx_ref_send(int ch, const uint8_t *p, uint32_t n, void (*copy)(int, const uint8_t *, uint32_t), void (*ref)(int, const uint8_t *, uint32_t, uint32_t));
void gfx_ref_flip(void);
int gfx_ref_stale(const uint8_t *p, uint32_t n);
int gfx_ref_forget(const uint8_t *p, uint32_t n);
extern struct GfxRefStat { uint32_t used, relearn; uint64_t bytes; } gfx_ref_stat;
/* data read in place by the list that runs now: its content has a number, equal for equal content */
extern struct GfxSrc { const uint8_t *p; uint32_t n, tok; } gfx_src;
/* set where the lists run on a thread of their own: waits until it has read everything queued */
extern void (*gfx_drain)(void);
#endif

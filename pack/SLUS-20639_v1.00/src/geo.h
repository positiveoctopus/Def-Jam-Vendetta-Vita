#ifndef GEO_H
#define GEO_H
#include "ps2gfx.h"
#include "gfx_ref.h"
/* a batch of the arena's or the wrestlers' geometry in its short form, made once from the game's list (geo.c) */
typedef struct {
    uint8_t img, no; uint16_t nv, n2, mat;                   /* program; 1 = not of the known form; vertices, those with two bones; TEX0's place */
    uint32_t ntri, nraw, bytes;
    float lo[3], hi[3];                                      /* arena: the box around it */
    uint32_t vert, bone, tri, raw;                           /* where the parts start */
} GeoB;
/* a transformed vertex, as the back-end of the Vita takes it, but x and y still without XYOFFSET */
typedef struct { float x, y, z, s, t, q; uint32_t c; float fog; } GeoV;
typedef struct { uint32_t tag[4][4], extra[4]; } GeoHead;    /* A+D tag, TEX0, the strips' tag, the list's tag; vertices after
                                                              * the batch's own: single triangles, cut at the near plane */
/* the list that VIF1 reads in place now (p = NULL: none) */
extern struct GfxSrc geo_src;
/* 1: the batch is done (drawn or out of sight); 0: unpack it and run the program */
int geo_batch(int img, const uint32_t *w, uint32_t n, uint32_t tops);
/* flagged: 0 all triangles; 1 only those without a flagged vertex; 2 also the extra ones, x, y may be beyond 16 bits; 3 all, but such x, y
 * where the result goes: geo_room gives the place for head, flags (one byte a vertex, padded to 16) and vertices */
extern uint8_t *(*geo_room)(uint32_t bytes);
extern void (*geo_send)(const GeoB *b, int flagged, uint32_t bytes);
extern void (*geo_sync)(void);                               /* waits until nobody reads the short forms */
#define GEO_FLAGS(b) (((b)->nv + 15u) & ~15u)
#define GEO_EXTRA 192
#define GEO_BYTES(b, x) (sizeof(GeoHead) + GEO_FLAGS(b) + ((b)->nv + (x)) * sizeof(GeoV))
void geo_draw(const GeoB *b, int flagged, const uint8_t *d); /* the GS side */
int gsb_geo(const GeoB *b, const uint8_t *flags, const GeoV *v, uint32_t extra);  /* back-end; 0 = not taken: as a packet, then */
uint32_t geo_packet(const GeoB *b, int flagged, const uint8_t *d, uint32_t *out);     /* what the program would have sent */
extern struct GeoStat { uint32_t made, refused, drawn, culled, clipped, resets, bytes; } geo_stat;
extern int geo_off;
#endif

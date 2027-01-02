/* gfx_ref.c - which parts of the graphics lists never change.
 *
 * The game sends the same model and texture data from the same addresses for every picture and rewrites only the matrices
 * at the start of a transfer. The EE side used to copy all of it for the graphics thread, 1.5 MB a picture, nearly all
 * from and to memory outside the caches. Here every long transfer is watched for some pictures, line by line; after that
 * only its changing head is copied and the rest is read where it is. One line in 32 is still compared each time, in turn. */
#include "hle.h"
#include "gfx_ref.h"
#include <stdlib.h>

#define NREF 1024
#define TURNS 32
typedef struct { const uint8_t *p; uint32_t n, fix, dyn, seen, learn, turn, tok, last; uint32_t *h; } Ref;
static Ref tab[NREF];
static uint32_t serial, now;
struct GfxRefStat gfx_ref_stat;

static inline uint32_t line(const uint8_t *p)
{
    const uint32_t *w = (const uint32_t *)p;
    return w[0] * 0x9E3779B1u + w[1] * 0x85EBCA77u + w[2] * 0xC2B2AE3Du + w[3] * 0x27D4EB2Fu +
           w[4] * 0x165667B1u + w[5] * 0xFF51AFD7u + w[6] * 0xED558CCDu + w[7] * 0xC4CEB9FFu;
}
static void changed(Ref *r, uint32_t i)                      /* line i is not what it was: watched again, for longer */
{
    if ((i + 1) * 32 > r->dyn) r->dyn = (i + 1) * 32;
    r->seen = 0;
    if (r->learn < 512) r->learn *= 2;
    r->tok = ++serial;
    gfx_ref_stat.relearn++;
}
/* all lines from the changing part on against what they were; returns 1 when all are the same */
static int all(Ref *r)
{
    uint32_t m = r->n / 32, last = 0;
    for (uint32_t i = 0; i < m; i++) {
        uint32_t h = line(r->p + i * 32);
        __builtin_prefetch(r->p + i * 32 + 192);
        if (h != r->h[i]) { r->h[i] = h; last = i + 1; }
    }
    if (last * 32 <= r->dyn) return 1;
    r->dyn = last * 32;
    return 0;
}
/* a model's list begins with its matrices and constants, then come the batches. The former are always copied, even when
 * they have not changed for a while (a pause): the game writes them again while the last pictures are still to be read */
static uint32_t constants(const uint8_t *p, uint32_t n)
{
    const uint32_t *w = (const uint32_t *)p;
    uint32_t i = 0, m = n / 4;
    while (i < m) {
        uint32_t c = w[i], cmd = c >> 24 & 0x7F, num = c >> 16 & 0xFF;
        if (cmd <= 0x07 || cmd == 0x10 || cmd == 0x11 || cmd == 0x13) i++;
        else if (cmd == 0x20) i += 2;
        else if (cmd == 0x30 || cmd == 0x31) i += 5;
        else if (cmd == 0x4A) i += 1 + (num ? num : 256) * 2;
        else if (cmd >= 0x60 && !(c & 0x8000)) i += 1 + ((32u >> (cmd & 3)) * ((cmd >> 2 & 3) + 1) * (num ? num : 256) + 31) / 32;
        else break;
    }
    return i < m ? i * 4 : n;
}
/* what of a transfer must be copied: the first *head bytes (all of it: 0 is returned). The rest may be read in place */
int gfx_ref_split(int ch, const uint8_t *p, uint32_t n, uint32_t *head, uint32_t *tok)
{
    if (n < 6144 || (n & 15) || ((uintptr_t)p & 15)) return 0;
    uint32_t i = (uint32_t)(((uintptr_t)p >> 4) * 2654435761u ^ n * 0x85EBCA77u) >> 22;
    Ref *r = NULL, *old = NULL;
    now++;
    for (int k = 0; k < 8; k++) {
        Ref *e = &tab[(i + k) & (NREF - 1)];
        if (e->p == p && e->n == n) { r = e; break; }
        if (!old || e->last < old->last) old = e;
    }
    if (!r) {
        free(old->h);
        memset(old, 0, sizeof *old);
        old->last = now;
        if (!(old->h = malloc(n / 32 * 4))) return 0;
        r = old; r->p = p; r->n = n; r->learn = 6; r->tok = ++serial;
        all(r);
        r->dyn = r->fix = ch == 1 ? constants(p, n) : 0;
        return 0;
    }
    r->last = now;
    uint32_t end = n / 32;
    if (r->seen < r->learn) {
        if (all(r)) r->seen++;
        else {
            r->seen = 0; r->tok = ++serial;
            if (r->dyn > n / 2) r->seen = r->learn + 1;      /* a list built anew each time: watched no more ... */
        }
        return 0;
    }
    if (r->dyn > n / 2) {
        if (++r->turn >= 600) { r->turn = 0; r->seen = 0; all(r); r->dyn = r->fix; }     /* ... for a while */
        return 0;
    }
    if (ch != 1 && r->dyn) return 0;                         /* textures: whole or not at all */
    r->turn = (r->turn + 1) % TURNS;
    for (uint32_t k = (r->dyn + 31) / 32 + r->turn; k < end; k += TURNS) {
        if (k + 4 * TURNS < end) __builtin_prefetch(p + (k + 4 * TURNS) * 32);
        uint32_t h = line(p + k * 32);
        if (h != r->h[k]) { r->h[k] = h; changed(r, k); return 0; }
    }
    *head = r->dyn; *tok = r->tok;
    gfx_ref_stat.used++; gfx_ref_stat.bytes += n - r->dyn;
    return 1;
}
static uint32_t left;                                        /* of the last GIF tag: a transfer may end within its data */
void gfx_ref_flip(void) { left = 0; }                        /* a picture is complete */
/* One transfer in parts: what changes goes to copy, the rest to ref. Textures (PATH3) are cut at their GIF tags: the tags
 * are always copied, for the game writes another place in video memory into them for every picture, and only the pixels
 * may be read in place */
void gfx_ref_send(int ch, const uint8_t *p, uint32_t n, void (*copy)(int, const uint8_t *, uint32_t), void (*ref)(int, const uint8_t *, uint32_t, uint32_t))
{
    uint32_t head, tok;
    if (ch == 1) {
        if (!gfx_ref_split(1, p, n, &head, &tok)) { copy(1, p, n); return; }
        if (head) copy(1, p, head);
        ref(1, p + head, n - head, tok);
        return;
    }
    static int image;
    uint32_t i = 0, from = 0, q = n / 16;
    while (i < q) {
        if (!left) {
            uint32_t w[2], nl, nr;
            memcpy(w, p + i * 16, 8); i++;
            nl = w[0] & 0x7FFF; nr = w[1] >> 28; if (!nr) nr = 16;
            image = w[1] >> 27 & 1;
            left = image ? nl : w[1] >> 26 & 1 ? (nl * nr + 1) / 2 : nl * nr;
            continue;
        }
        uint32_t k = left < q - i ? left : q - i;
        if (image && gfx_ref_split(2, p + i * 16, k * 16, &head, &tok)) {
            if (i > from) copy(ch, p + from * 16, (i - from) * 16);
            ref(ch, p + i * 16, k * 16, tok);
            from = i + k;
        }
        i += k; left -= k;
    }
    if (q > from) copy(ch, p + from * 16, (q - from) * 16);
}
/* a test: is what gfx_ref_split just let through really as it was? */
int gfx_ref_stale(const uint8_t *p, uint32_t n)
{
    for (int k = 0; k < NREF; k++) if (tab[k].p == p && tab[k].n == n) {
        uint32_t c = 0;
        for (uint32_t i = (tab[k].dyn + 31) / 32; i < n / 32; i++) c += line(p + i * 32) != tab[k].h[i];
        return (int)c;
    }
    return 0;
}
/* the memory is about to be written by a disc read; 1 = something in it may still be read in place */
int gfx_ref_forget(const uint8_t *p, uint32_t n)
{
    int hit = 0;
    for (int k = 0; k < NREF; k++) if (tab[k].p && tab[k].p < p + n && p < tab[k].p + tab[k].n) {
        if (tab[k].seen >= tab[k].learn && tab[k].dyn <= tab[k].n / 2) hit = 1;
        free(tab[k].h); memset(&tab[k], 0, sizeof tab[k]);
    }
    return hit;
}

/* djv_debug.c - the game's own debug messages (a printf that the retail build keeps silent) go to the log. */
#include <stdio.h>
#include "hle.h"

HLE_SCE(djv_DebugPrint)                                    /* (format, ...): integer registers a1-t3, doubles as 64-bit */
{
    const char *f = gstr(ARG(0));
    char out[400];
    size_t n = 0;
    int reg = 5;                                           /* a1 */
    while (*f && n < sizeof out - 1) {
        if (*f != '%') { out[n++] = *f++; continue; }
        char spec[16];
        size_t k = 0;
        spec[k++] = *f++;
        while (*f && k < sizeof spec - 2 && !strchr("diouxXcsfgeEGp%", *f)) {
            if (*f != 'l' && *f != 'h' && *f != '*') spec[k++] = *f;
            f++;
        }
        if (!*f) break;
        char t = *f++;
        spec[k++] = t;
        spec[k] = 0;
        size_t room = sizeof out - n;
        int w;
        if (t == '%') { out[n++] = '%'; continue; }
        uint64_t v = reg <= 11 ? c->r[reg].d[0] : 0;
        reg++;
        if (strchr("fgeEG", t)) { double x; memcpy(&x, &v, 8); w = snprintf(out + n, room, spec, x); }
        else if (t == 's') w = snprintf(out + n, room, spec, v ? gstr((uint32_t)v) : "(null)");
        else if (t == 'p') w = snprintf(out + n, room, "%08x", (unsigned)v);
        else w = snprintf(out + n, room, spec, (int)v);
        if (w > 0) n += (size_t)w < room ? (size_t)w : room - 1;
    }
    while (n && out[n - 1] == '\n') n--;
    out[n] = 0;
    LOG("game: %s\n", out);
}

/* a test aid: "poke = FRAME:ADDR=HEX,..." in ps2rc.cfg (Vita), DJV_POKE (PC) writes to the game's memory at a frame; two
 * digits are a byte, eight a word; FRAME:R=XXYY holds the right stick there (R=8080: the centre again) */
#include <stdlib.h>
#include "hle_cfg.h"
int djv_stick = -1;
void djv_poke(uint64_t frame)
{
    static const char *s; static int init;
    if (!init) {
        init = 1; s = hle_cfg_get("poke");
#ifndef HLE_VITA
        if (getenv("DJV_POKE")) s = getenv("DJV_POKE");
#endif
    }
    for (const char *p = s; p && *p; p += strcspn(p, ","), p += *p == ',') {
        char *e;
        if (strtoull(p, &e, 10) != frame || *e != ':') continue;
        if (e[1] == 'R') { djv_stick = (int)strtol(e + 3, NULL, 16); continue; }
        uint32_t a = (uint32_t)strtoul(e + 1, &e, 16) & 0x1FFFFFF;
        if (*e != '=') continue;
        const char *h = e + 1;
        uint32_t v = (uint32_t)strtoul(h, &e, 16);
        memcpy(hle_ram + a, &v, e - h <= 2 ? 1 : 4);
        LOG("poke: %08x = %x\n", a, v);
    }
}

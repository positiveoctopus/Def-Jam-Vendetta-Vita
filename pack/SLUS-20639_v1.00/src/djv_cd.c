/* djv_cd.c - the disc library as this game uses it: raw sector reads that finish LATER and then call the callback.
 *
 * The game's streaming thread starts a read, sleeps on a semaphore and is woken by the sceCdCallback function; a read
 * that completed inside sceCdRead would call it before the thread waits. The PS2RC core keeps the callback but never
 * calls it (its other games read through their own IOP modules), so these replace the core's versions. */
#include "hle.h"
#include "gfx_ref.h"

#define US(n) ((uint64_t)(n) * (EE_HZ / 1000000))
enum { CD_FUNC_READ = 1, CD_FUNC_STOP = 7, CD_ERR_NONE = 0, CD_ERR_READ = 0x30, CD_TYPE_PS2DVD = 0x14 };

static uint32_t callback;
static uint64_t busy_until;
static int last_error;
static uint64_t n_reads, n_sectors, n_failed;

static void finish_later(R5900Ctx *c, int func, uint64_t cycles)
{
    busy_until = hle_vtime + cycles;
    if (callback) hle_alarm_add(busy_until, callback, 0, (uint32_t)c->r[28].d[0], ALARM_CALL, func);
}

HLE_FN(djv_CdCallback) { uint32_t old = callback; callback = ARG(0); RET(old); }

HLE_FN(djv_CdRead)                                           /* sceCdRead(lsn, sectors, buf, mode) -> 1 started */
{
    uint32_t lsn = ARG(0), n = ARG(1), buf = ARG(2) & 0x1FFFFFFF;
    if (hle_vtime < busy_until) { RET(0); return; }
    last_error = CD_ERR_NONE;
    if (gfx_ref_forget(gptr(buf, n * 2048), n * 2048) && gfx_drain) gfx_drain();     /* models of the last match */
    if (hle_disc_read_lsn(lsn, n, gptr(buf, n * 2048)) != 0) {
        LOG("CD: read of %u sector(s) at %u: not on the disc map\n", n, lsn);
        last_error = CD_ERR_READ;
        n_failed++;
    }
    n_reads++;
    n_sectors += n;
    VLOG("CD: read lsn %u x%u -> %08x (%s)\n", lsn, n, buf, hle_disc_name_of_lsn(lsn));
    finish_later(c, CD_FUNC_READ, US(200) + US(50) * n);
    RET(1);
}

HLE_FN(djv_CdSync)                                           /* sceCdSync(mode): 0 wait, 1 poll (1 = still busy) */
{
    if (!ARG(0)) while (hle_vtime < busy_until) hle_safe_point(c, US(50));
    else hle_safe_point(c, 500);
    RET(hle_vtime < busy_until);
}
HLE_FN(djv_CdGetError) { RET(last_error); }
HLE_FN(djv_CdGetDiskType) { RET(CD_TYPE_PS2DVD); }
HLE_FN(djv_CdGetToc) { memset(gptr(ARG(0), 1024), 0, 1024); RET(1); }
HLE_FN(djv_CdStop) { finish_later(c, CD_FUNC_STOP, US(200)); RET(1); }
HLE_FN(djv_CdInitEeCB) { RET(1); }                           /* the callback thread: callbacks come from the scheduler */

void djv_cd_report(void)
{
    LOG("CD: %llu reads, %llu sectors, %llu failed\n", (unsigned long long)n_reads, (unsigned long long)n_sectors,
        (unsigned long long)n_failed);
}

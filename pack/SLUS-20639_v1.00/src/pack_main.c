/* pack_main.c - the game pack's side of the HLE interface (hle/core/hle.h, "the game pack's interface").
 *
 * Every function here is optional: the core has empty defaults. Add only what the game needs, and list this
 * directory in pack.toml [build] sources = ["src"]. Hooks of the game's own functions are defined by name:
 *     HLE_FN(MyFunction) { ... GUEST_FN(MyFunction)(c); ... }      (MyFunction bound in hooks.def)
 */
#include "hle.h"

void djv_cd_report(void);
void djv_snd_init(void);
void djv_mtap_init(void);
void djv_snd_report(void);
void gfx_report(void);
void gsb_frame(uint64_t frame);
void djv_poke(uint64_t frame);
void djv_vita_init(void);
void djv_vita_vblank(uint64_t frame);

/* boot, after the IOP: the pack's modules (renderer boundary, tunables), its code-overlay table:
 *     rc_overlay_lookup[id] = ov<id>_rc_lookup; rc_overlay_lo / rc_overlay_hi = the overlay window */
void hle_pack_boot_init(void)
{
#ifdef HLE_VITA
    djv_vita_init();
#endif
}

/* end of run: the pack's report lines */
void hle_pack_report(void)
{
    gfx_report();
}

/* every vertical blank: the back-end shows or saves the picture */
void hle_pack_vblank(uint64_t frame)
{
    djv_poke(frame);
#ifdef HLE_VITA
    djv_vita_vblank(frame);
#else
    gsb_frame(frame);
#endif
}

/* the game's IOP-side services (SIF RPC servers): hle_rpc_register(server_id, handler) */
void hle_pack_iop_init(void)
{
    djv_snd_init();
    djv_mtap_init();
}

void hle_pack_iop_report(void)
{
    djv_cd_report();
    djv_snd_report();
}

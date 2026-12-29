/* djv_check.c - before anything else: are the files of the disc there? If not, says so on the screen and stops. */
#include <stdio.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include "debugScreen.h"                                     /* VitaSDK samples (MIT) */

static const struct { const char *name; uint32_t size; } need[] = {
    {"SLUS_206.39", 1733616}, {"DATA/DATA.BIN", 237606912}, {"AUDIO/MAIN.VIV", 89901640}, {"AUDIO/FLEX.VIV", 215248264},
    {"AUDIO/MUSIC.VIV", 378496088}, {"AUDIO/SPEECH.VIV", 6140924}, {"AUDIO/DEFJAM.AAD", 193284}, {"AUDIO/VOLUMES.TXT", 2631},
};
void djv_check_files(void)
{
    char p[128];
    int bad = 0;
    for (unsigned i = 0; i < sizeof need / sizeof need[0]; i++) {
        SceIoStat st;
        memset(&st, 0, sizeof st);
        snprintf(p, sizeof p, "%sdisc/%s", VITA_ROOT, need[i].name);
        int r = sceIoGetstat(p, &st);
        if (r >= 0 && (uint32_t)st.st_size == need[i].size) continue;
        if (!bad++) {
            psvDebugScreenInit();
            psvDebugScreenPrintf("Def Jam Vendetta\n\nThese files are not right / Questi file non vanno bene:\n\n");
        }
        if (r < 0) psvDebugScreenPrintf("  %s\n      missing / manca\n", p);
        else psvDebugScreenPrintf("  %s\n      %u bytes, expected / attesi %u\n", p, (unsigned)st.st_size, (unsigned)need[i].size);
    }
    if (!bad) return;
    psvDebugScreenPrintf("\nCopy the whole disc into / Copia tutto il disco in\n  %sdisc/\n\nX: exit / esci\n", VITA_ROOT);
    for (;;) {
        SceCtrlData c;
        if (sceCtrlPeekBufferPositive(0, &c, 1) > 0 && (c.buttons & (SCE_CTRL_CROSS | SCE_CTRL_START))) break;
        sceKernelDelayThread(50000);
    }
    sceKernelExitProcess(0);
}

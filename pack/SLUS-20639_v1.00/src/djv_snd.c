/* djv_snd.c - the game's sound driver (SNDDRV.IRX, RPC server 0x534E44 "SND"), EE side of the conversation.
 *
 * The driver talks to the game in three ways: RPC requests (0 = start, with the address of the report); SIF commands of
 * type 1 that ask it to move a block to sound memory (sample bank uploads: the game waits for each to be reported done);
 * and its own commands to the game - type 0, one beat per 512 samples, that wakes the game's sound thread, and type 2, a
 * block has been moved. At each beat the game sends one packet: its own 512-sample mix (music, speech) and the state of
 * the 48 hardware voices. The sound itself is made in djv_mix.c; here: beats, packets, block moves and the report. The
 * game's command handler is replaced, so no command packet has to exist in guest memory. */
#include "hle.h"
#include "djv_mix.h"

enum {
    SND_SERVER = 0x00534E44,
    SND_STATE = 0x00265940,                                /* the library's state block */
    ST_SEMA = 4780, ST_BEAT = 4876,                        /* ... the sound thread's semaphore, the last beat number */
    FN_ON_COMMAND = 0x001D6818,                            /* the game's command handler (hooked: djv_SndBeat) */
    FN_BLOCK_DONE = 0x001D55C8,                            /* (transfer id): removes it and starts the next */
    CMD_SIZE = 48, CMD_TYPE = 16, CMD_ID = 20, CMD_FROM = 24, CMD_TO = 28, CMD_BYTES = 32,
    IOP_BLOCK = 0x00100000, IOP_BLOCK_SIZE = 0x8000        /* the driver's buffer a block goes through */
};
#define BEAT_CYCLES ((uint64_t)EE_HZ * 512 / 48000)        /* 512 samples at 48 kHz */

static uint32_t n_calls[8], n_blocks, n_beats, n_packets, gp;
static uint64_t n_bytes, next_beat;
static uint32_t report_at;                                 /* where the game reads the driver's report */
static uint8_t iop_block[IOP_BLOCK_SIZE];
static int running;

static int snd_rpc(R5900Ctx *c, uint32_t fno, uint32_t mode, uint32_t send, uint32_t ssize, uint32_t recv, uint32_t rsize)
{
    (void)mode;
    n_calls[fno < 7 ? fno : 7]++;
    VLOG("SND: rpc %u send %08x/%u recv %08x/%u\n", fno, send, ssize, recv, rsize);
    if (recv && rsize) memset(gptr(recv, rsize), 0, rsize);
    gp = (uint32_t)c->r[28].d[0];
    if (fno == 0 && !running) {
        report_at = send && ssize >= 8 ? gw(send + 4) & 0x1FFFFFFF : 0;
        LOG("SND: start: report to %08x, version %06x, words %08x %08x %08x\n", report_at, gw(send), gw(send + 8),
            gw(send + 12), gw(send + 16));
        djv_mix_start();
        running = 1;
        next_beat = hle_vtime + BEAT_CYCLES;
        hle_alarm_add(next_beat, FN_ON_COMMAND, 0, gp, ALARM_CALL, 0);
    }
    return 0;
}

void hle_pack_sif_dma(uint32_t src, uint32_t dst, uint32_t size)
{
    if (!size || size > 0x10000) return;
    if (dst >= IOP_BLOCK) {                                /* a block on its way to sound memory */
        uint32_t o = dst - IOP_BLOCK;
        if (o + size <= IOP_BLOCK_SIZE) memcpy(iop_block + o, gptr(src & 0x1FFFFFFF, size), size);
        else LOG("SND: block of %u bytes to %08x is too large\n", size, dst);
    } else {
        n_packets++;
        djv_mix_packet(gptr(src & 0x1FFFFFFF, size), size);
    }
}

HLE_SCE(djv_SndBeat)                                       /* in place of the command handler: a type 0 command */
{
    if (report_at) djv_mix_report((uint32_t *)gptr(report_at, 272));
    n_beats++;
    sw_(SND_STATE + ST_BEAT, 1 + n_beats % 0xFFFF);        /* the packet's "address": told from IOP_BLOCK by its size */
    hle_sema_signal((int)gw(SND_STATE + ST_SEMA));
    next_beat += djv_mix_beat(BEAT_CYCLES);
    if (next_beat <= hle_vtime) next_beat = hle_vtime + BEAT_CYCLES;
    hle_alarm_add(next_beat, FN_ON_COMMAND, 0, gp, ALARM_CALL, 0);
    RET(0);
}

static void send_command(R5900Ctx *c)                      /* sceSifSendCmd(cmd, packet, size, src, dest, bytes) */
{
    uint32_t pkt = ARG(1) & 0x1FFFFFFF;
    if (ARG(0) == 0 && ARG(2) == CMD_SIZE && gw(pkt + CMD_TYPE) == 1) {
        uint32_t bytes = gh(pkt + CMD_BYTES);
        n_blocks++;
        n_bytes += bytes;
        uint32_t from = gw(pkt + CMD_FROM) - IOP_BLOCK;
        if (from + bytes <= IOP_BLOCK_SIZE) djv_mix_upload(gw(pkt + CMD_TO), iop_block + from, bytes);
        else LOG("SND: block from %08x?\n", gw(pkt + CMD_FROM));
        /* about 10 MB/s, like the sound memory's DMA */
        hle_alarm_add(hle_vtime + (uint64_t)EE_HZ / 20000 + (uint64_t)bytes * (EE_HZ / 10000000), FN_BLOCK_DONE, 0, gp,
                      ALARM_CALL, (int)gw(pkt + CMD_ID));
    } else {
        LOG("SND: unknown SIF command %08x, %u bytes, type %u\n", ARG(0), ARG(2), gw(pkt + CMD_TYPE));
    }
    RET(1);
}
HLE_SCE(djv_SifSendCmd) { send_command(c); }
HLE_SCE(djv_iSifSendCmd) { send_command(c); }

void djv_snd_init(void) { hle_rpc_register(SND_SERVER, snd_rpc); }
void djv_snd_report(void)
{
    LOG("SND: %u beats, %u packets, %u blocks (%llu bytes) to sound memory; rpc calls by function 0-6, other: "
        "%u %u %u %u %u %u %u, %u\n", n_beats, n_packets, n_blocks, (unsigned long long)n_bytes, n_calls[0], n_calls[1], n_calls[2],
        n_calls[3], n_calls[4], n_calls[5], n_calls[6], n_calls[7]);
    djv_mix_log();
}

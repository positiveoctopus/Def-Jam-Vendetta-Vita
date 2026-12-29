/* djv_mix.c - the sound made from the driver's packets (see djv_snd.c).
 *
 * A packet is a list of parts, each headed by its kind: 0 = header, 3 = 48 hardware voices (address, pitch, two
 * volumes, which of them are heard), 1 = the game's mix, 512 left then 512 right samples at 48 kHz, 6 = end. The voices
 * are ADPCM in sound memory, played by the rules of the driver: a changed address starts the voice (after stopping it
 * first if it still sounds), address 0 stops it, a voice that reaches an end without a loop reports address 0.
 *
 * Console: a thread takes the packets from a short queue and writes to the audio output, whose pace sets the pace of the
 * beats (djv_mix_beat keeps the queue filled). PC: mixed at once, optionally written to $DJV_WAV. */
#include "hle.h"
#include "djv_mix.h"
#include <stdlib.h>
#include <math.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif
#ifdef HLE_VITA
#include <psp2/audioout.h>
#include <psp2/kernel/threadmgr.h>
#endif

enum { N = 512, VOICES = 48, SPU_SIZE = 2 << 20, SILENT_END = 20544, PART_VOICES = 672 };
typedef struct { uint32_t addr; uint16_t pitch; int8_t vol[2]; } VoiceCmd;
typedef struct {
    int on, releasing;
    uint32_t at, loop, pos;                                /* next block, loop block, position in buf (12 bits fraction) */
    int32_t h1, h2, end;
    int16_t buf[3 + 28];                                   /* the last three samples and the current block */
    uint32_t cmd_addr;                                     /* the command being played */
    int vol[2];                                            /* current volume, 0..16383 */
} Voice;
typedef struct { uint64_t dry; VoiceCmd v[VOICES]; int16_t pcm[2 * N]; } Beat;

static uint8_t *spu;
static Voice voice[VOICES];
static uint32_t report[VOICES];
static int16_t gauss[256][4];
static uint32_t n_mixed, n_started, max_voices, n_clip, n_late, n_dropped, wet_seen;
static int32_t acc[2 * N] __attribute__((aligned(16)));

static void block(Voice *v)                                /* decode the next 16 bytes of the voice */
{
    static const int f0[16] = {0, 60, 115, 98, 122}, f1[16] = {0, 0, -52, -55, -60};
    const uint8_t *b = spu + (v->at & (SPU_SIZE - 16));
    int sh = b[0] & 15, k0 = f0[b[0] >> 4], k1 = f1[b[0] >> 4], fl = b[1];
    int32_t h1 = v->h1, h2 = v->h2;
    if (sh > 12) sh = 9;
    if (fl & 4) v->loop = v->at;
    memcpy(v->buf, v->buf + 28, 6);
    int16_t *o = v->buf + 3;
    for (int i = 2; i < 16; i++)
        for (int n = 0; n < 2; n++) {
            int32_t s = (int16_t)((n ? b[i] >> 4 : b[i] & 15) << 12) >> sh;
            s += (h1 * k0 + h2 * k1 + 32) >> 6;
            s = s < -32768 ? -32768 : s > 32767 ? 32767 : s;
            h2 = h1; h1 = s; *o++ = (int16_t)s;
        }
    v->h1 = h1; v->h2 = h2;
    v->at += 16;
    if (fl & 1) { v->at = v->loop; if (!(fl & 2)) v->end = 1; }   /* the end: the voice falls silent after this block */
}

static void play(Voice *v, uint32_t step, const int8_t *vol, int audible, int32_t *out)
{
    int16_t mono[N] __attribute__((aligned(16)));
    int n = 0;
    uint32_t pos = v->pos;
    if (step > 0x3FFF) step = 0x3FFF;
    while (n < N) {
        if (pos >= 28 << 12) {
            if (v->end) { v->on = 0; break; }
            pos -= 28 << 12;
            block(v);
        }
        int m = N - n, left = step ? (int)(((28u << 12) - 1 - pos) / step) + 1 : m;
        if (m > left) m = left;
        for (int e = n + m; n < e; n++, pos += step) {
            const int16_t *s = v->buf + (pos >> 12), *g = gauss[(pos >> 4) & 255];
#ifdef __ARM_NEON
            int32x4_t p = vmull_s16(vld1_s16(s), vld1_s16(g));
            int32x2_t q = vadd_s32(vget_low_s32(p), vget_high_s32(p));
            mono[n] = (int16_t)(vget_lane_s32(vpadd_s32(q, q), 0) >> 15);
#else
            mono[n] = (int16_t)((s[0] * g[0] + s[1] * g[1] + s[2] * g[2] + s[3] * g[3]) >> 15);
#endif
        }
    }
    v->pos = pos;
    for (int i = n; i < N; i++) mono[i] = 0;
    for (int ch = 0; ch < 2; ch++) {                       /* volume, slid over the beat like the driver does */
        int a = v->vol[ch], b = vol[ch] < 0 ? vol[ch] * 128 : vol[ch] * 129;
        v->vol[ch] = b;
        if (!audible || (!a && !b)) continue;
        int32_t *o = out + ch * N;
        int32_t g = a << 12, dg = ((b - a) << 12) / 128;    /* 128 samples: 2.7 ms */
        for (int i = 0; i < 128; i++) { g += dg; o[i] += (mono[i] * (g >> 12)) >> 14; }
#ifdef __ARM_NEON
        int16x4_t vb = vdup_n_s16((int16_t)b);
        for (int i = 128; i < N; i += 8) {
            int16x8_t m = vld1q_s16(mono + i);
            vst1q_s32(o + i, vsraq_n_s32(vld1q_s32(o + i), vmull_s16(vget_low_s16(m), vb), 14));
            vst1q_s32(o + i + 4, vsraq_n_s32(vld1q_s32(o + i + 4), vmull_s16(vget_high_s16(m), vb), 14));
        }
#else
        for (int i = 128; i < N; i++) o[i] += (mono[i] * b) >> 14;
#endif
    }
}

static void mix(const Beat *b, int16_t *out)               /* one beat, interleaved stereo */
{
    uint32_t used = 0;
    for (int i = 0; i < 2 * N; i++) acc[i] = b->pcm[i];
    for (int i = 0; i < VOICES; i++) {
        Voice *v = &voice[i];
        const VoiceCmd *k = &b->v[i];
        uint32_t a = k->addr & 0x7FFFFF;
        if (k->addr != v->cmd_addr) {
            if (!a) { v->on = 0; v->cmd_addr = k->addr; }
            else if (v->on) v->on = 0;                     /* stop first: it starts with the next beat */
            else {
                int8_t vol[2] = {k->vol[0], k->vol[1]};
                memset(v, 0, sizeof *v);
                v->on = 1; v->cmd_addr = k->addr;
                v->at = a & ~15u; v->loop = 20480; v->pos = 28 << 12;
                for (int c = 0; c < 2; c++) v->vol[c] = vol[c] < 0 ? vol[c] * 128 : vol[c] * 129;
                n_started++;
            }
        }
        if (v->on) { used++; play(v, k->pitch, k->vol, (int)(b->dry >> i & 1), acc); }
        report[i] = v->on && v->at >= SILENT_END ? v->at : 0;
    }
    if (getenv("DJV_SNDDBG") && (n_mixed % 200) == 0) {
        LOG("beat %u dry %llx used %u", n_mixed, (unsigned long long)b->dry, used);
        for (int i = 0; i < VOICES; i++) if (b->v[i].addr) LOG(" [%d %08x p%x %d %d on%d at%x]", i, b->v[i].addr, b->v[i].pitch, b->v[i].vol[0], b->v[i].vol[1], voice[i].on, voice[i].at);
        LOG("\n");
    }
    if (used > max_voices) max_voices = used;
    n_mixed++;
#ifdef __ARM_NEON
    for (int i = 0; i < N; i += 8) {
        int16x8x2_t s;
        s.val[0] = vcombine_s16(vqmovn_s32(vld1q_s32(acc + i)), vqmovn_s32(vld1q_s32(acc + i + 4)));
        s.val[1] = vcombine_s16(vqmovn_s32(vld1q_s32(acc + N + i)), vqmovn_s32(vld1q_s32(acc + N + i + 4)));
        vst2q_s16(out + 2 * i, s);
    }
#else
    for (int i = 0; i < N; i++)
        for (int c = 0; c < 2; c++) {
            int32_t s = acc[c * N + i];
            if (s != (int16_t)s) { n_clip++; s = s < 0 ? -32768 : 32767; }
            out[2 * i + c] = (int16_t)s;
        }
#endif
}

static int parse(const uint8_t *p, uint32_t size, Beat *b) /* packet -> beat */
{
    static int said;
    int got = 0;
    memset(b, 0, sizeof *b);
    for (uint32_t o = 0; o + 16 <= size;) {
        uint32_t kind = *(const uint32_t *)(p + o);
        if (kind == 0) o += 16;
        else if (kind == 3) {
            uint32_t n = *(const uint32_t *)(p + o + 4);
            const uint8_t *q = p + o + 8;
            if (n < PART_VOICES || o + 8 + n > size) break;
            if (((const uint32_t *)q)[0] || ((const uint32_t *)q)[1]) wet_seen++;
            memcpy(&b->dry, q + 8, 8);
            memcpy(b->v, q + 32, sizeof b->v);
            o += 8 + n; got |= 1;
        } else if (kind == 1) {
            uint32_t n = *(const uint16_t *)(p + o + 4);
            if (o + 16 + n > size || n < sizeof b->pcm) break;
            memcpy(b->pcm, p + o + 16, sizeof b->pcm);
            o += 16 + n; got |= 2;
        } else if (kind == 5) o += 16;
        else break;
    }
    if (got != 3 && said++ < 5) LOG("SND: packet of %u bytes not understood (%d)\n", size, got);
    return got;
}

#ifdef HLE_VITA
enum { QUEUE = 8, WANT = 4 };
static Beat queue[QUEUE];
static volatile uint32_t q_in, q_out;
static int sound_thread(SceSize n, void *p)
{
    static int16_t out[2][2 * N] __attribute__((aligned(64)));
    (void)n; (void)p;
    int port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, N, 48000, SCE_AUDIO_OUT_MODE_STEREO), k = 0, primed = 0;
    LOG("SND: audio port %08x\n", port);
    if (port < 0) return 0;
    for (;; k ^= 1) {
        uint32_t have = q_in - q_out;
        if (!primed && have >= 2) primed = 1;
        if (primed && have) {
            __sync_synchronize();
            mix(&queue[q_out % QUEUE], out[k]);
            __sync_synchronize();
            q_out++;
        } else { if (primed) { n_late++; primed = 0; } memset(out[k], 0, sizeof out[k]); }
        if (sceAudioOutOutput(port, out[k]) < 0) sceKernelDelayThread(10000);        /* never a busy loop (after a suspend) */
    }
}
#else
static FILE *wav;
static uint32_t wav_bytes;
#endif

void djv_mix_start(void)
{
    if (spu) return;
    spu = calloc(1, SPU_SIZE);
    if (!spu) { LOG("SND: no memory for sound memory\n"); return; }
    for (int i = 0; i < 256; i++) {                        /* a smooth four-point window, like the hardware's */
        double t = i / 256.0, w[4] = {(1 - t) * (1 - t) * (1 - t) / 6, (3 * t * t * t - 6 * t * t + 4) / 6,
                                      (-3 * t * t * t + 3 * t * t + 3 * t + 1) / 6, t * t * t / 6};
        for (int k = 0; k < 4; k++) gauss[i][k] = (int16_t)lrint(w[k] * 32767);
    }
#ifdef HLE_VITA
    SceUID t = sceKernelCreateThread("djv_sound", sound_thread, 0x10000100 - 30, 32 << 10, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (t < 0 || sceKernelStartThread(t, 0, NULL) < 0) LOG("SND: no sound thread %08x\n", t);
#else
    const char *w = getenv("DJV_WAV");
    if (w && (wav = fopen(w, "wb"))) { uint8_t h[44] = {0}; fwrite(h, 1, 44, wav); }
#endif
}

void djv_mix_upload(uint32_t addr, const uint8_t *from, uint32_t bytes)
{
    if (!spu) return;
    if (addr >= SPU_SIZE || bytes > SPU_SIZE - addr) { LOG("SND: upload of %u bytes to %08x\n", bytes, addr); return; }
    memcpy(spu + addr, from, bytes);
}

void djv_mix_packet(const uint8_t *p, uint32_t size)
{
    if (!spu) return;
#ifdef HLE_VITA
    if (q_in - q_out >= QUEUE) { n_dropped++; return; }
    if (!parse(p, size, &queue[q_in % QUEUE])) return;
    __sync_synchronize();
    q_in++;
#else
    static Beat b;
    static int16_t out[2 * N];
    parse(p, size, &b);
    mix(&b, out);
    if (wav) { fwrite(out, 1, sizeof out, wav); wav_bytes += sizeof out; }
#endif
}

void djv_mix_report(uint32_t *w)
{
    w[0] = 0;
    for (int i = 0; i < VOICES; i++) w[4 + i] = report[i];
    for (int i = 0; i < 16; i++) w[4 + VOICES + i] = 0xFFFFFFFFu;   /* the driver's own software voices: not used */
}

uint64_t djv_mix_beat(uint64_t cycles)
{
#ifdef HLE_VITA
    int have = (int)(q_in - q_out);                        /* the output's own clock leads: keep WANT beats waiting */
    if (have < 2) return cycles / 4;
    if (have < WANT) return cycles * 15 / 16;
    if (have > WANT) return cycles * 17 / 16;
#endif
    return cycles;
}

void djv_mix_log(void)
{
    LOG("SND: %u beats mixed, %u voices started, at most %u at once, %u samples clipped, %u gaps, %u dropped, reverb asked in %u\n",
        n_mixed, n_started, max_voices, n_clip, n_late, n_dropped, wet_seen);
#ifndef HLE_VITA
    if (wav) {
        uint32_t h[11] = {0x46464952, 36 + wav_bytes, 0x45564157, 0x20746D66, 16, 1 | 2 << 16, 48000, 192000, 4 | 16 << 16,
                          0x61746164, wav_bytes};
        fseek(wav, 0, SEEK_SET); fwrite(h, 4, 11, wav); fclose(wav); wav = NULL;
    }
#endif
}

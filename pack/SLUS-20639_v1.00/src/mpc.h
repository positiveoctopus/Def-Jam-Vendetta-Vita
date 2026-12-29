/* mpc.h - reads the game's .MPC movies as they are on the disc: MPEG-2 video and EA ADPCM sound (FFmpeg, mpc.c). */
#pragma once
#include <stdint.h>
typedef int (*MpcRead)(void *who, int64_t at, void *to, int n);     /* bytes read, <= 0 at the end */
enum { MPC_ERROR = -1, MPC_END = 0, MPC_PICTURE = 1, MPC_SOUND = 2 };
typedef struct {
    int width, height, rate, channels;                              /* set once known */
    const uint8_t *plane[3]; int stride[3];                         /* a picture (Y, Cb, Cr at half size) */
    const int16_t *pcm[2]; int samples;                             /* a piece of sound */
    int64_t number;                                                 /* pictures before this one */
    double fps;
} MpcOut;
typedef struct Mpc Mpc;
Mpc *mpc_open(MpcRead rd, void *who, int64_t size, MpcOut *o);
int mpc_next(Mpc *m, MpcOut *o);                                    /* one of the values above; planes valid until the next call */
void mpc_close(Mpc *m);

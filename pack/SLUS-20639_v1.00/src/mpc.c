/* mpc.c - see mpc.h. FFmpeg (LGPL 2.1+, libavformat/libavcodec), built with only the EA reader, the MPEG-2 decoder and
 * the EA ADPCM R1 decoder (tools/build_ffmpeg.sh). Compiled with -fno-short-enums like the library: nothing with an enum
 * leaves this file. Without the library (no DJV_FFMPEG) every movie fails to open and is skipped. */
#include "mpc.h"
#include <stdlib.h>
#include <string.h>
#ifdef DJV_FFMPEG
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
struct Mpc {
    MpcRead rd; void *who; int64_t at, size, pictures;
    AVIOContext *io; AVFormatContext *f; AVCodecContext *c[2]; int stream[2];
    AVPacket *p; AVFrame *fr; int pending, flushing;                /* the codec that may hold more output, 1 + index */
};
static int rd_(void *u, uint8_t *b, int n)
{
    Mpc *m = u;
    int r = m->at >= m->size ? 0 : m->rd(m->who, m->at, b, n);
    if (r <= 0) return AVERROR_EOF;
    m->at += r;
    return r;
}
static int64_t sk_(void *u, int64_t o, int w)
{
    Mpc *m = u;
    if (w & AVSEEK_SIZE) return m->size;
    w &= 3;
    m->at = w == 0 ? o : w == 1 ? m->at + o : m->size + o;
    return m->at;
}
void mpc_close(Mpc *m)
{
    if (!m) return;
    for (int i = 0; i < 2; i++) avcodec_free_context(&m->c[i]);
    if (m->f) avformat_close_input(&m->f);
    if (m->io) { av_freep(&m->io->buffer); avio_context_free(&m->io); }
    av_packet_free(&m->p); av_frame_free(&m->fr);
    free(m);
}
Mpc *mpc_open(MpcRead rd, void *who, int64_t size, MpcOut *o)
{
    Mpc *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->rd = rd; m->who = who; m->size = size; m->stream[0] = m->stream[1] = -1;
    av_log_set_level(AV_LOG_QUIET);
    uint8_t *b = av_malloc(128 << 10);
    m->io = avio_alloc_context(b, 128 << 10, 0, m, rd_, NULL, sk_);
    m->f = avformat_alloc_context(); m->p = av_packet_alloc(); m->fr = av_frame_alloc();
    if (!m->io || !m->f || !m->p || !m->fr) goto no;
    m->f->pb = m->io;
    if (avformat_open_input(&m->f, "", av_find_input_format("ea"), NULL) < 0) goto no;
    memset(o, 0, sizeof *o);
    o->fps = 30000.0 / 1001;
    for (unsigned i = 0; i < m->f->nb_streams; i++) {
        AVStream *s = m->f->streams[i];
        int k = s->codecpar->codec_type == AVMEDIA_TYPE_VIDEO ? 0 : s->codecpar->codec_type == AVMEDIA_TYPE_AUDIO ? 1 : -1;
        const AVCodec *d = avcodec_find_decoder(s->codecpar->codec_id);
        if (k < 0 || m->stream[k] >= 0 || !d) continue;
        if (!(m->c[k] = avcodec_alloc_context3(d)) || avcodec_parameters_to_context(m->c[k], s->codecpar) < 0) goto no;
        if (avcodec_open2(m->c[k], d, NULL) < 0) goto no;
        m->stream[k] = (int)i;
        if (k) { o->rate = m->c[k]->sample_rate; o->channels = m->c[k]->ch_layout.nb_channels; }
        else if (s->avg_frame_rate.num && s->avg_frame_rate.den) o->fps = av_q2d(s->avg_frame_rate);
    }
    if (m->stream[0] < 0) goto no;
    return m;
no: mpc_close(m);
    return NULL;
}
int mpc_next(Mpc *m, MpcOut *o)
{
    for (;;) {
        if (m->pending) {
            int k = m->pending - 1, r = avcodec_receive_frame(m->c[k], m->fr);
            if (r >= 0) {
                if (k) {
                    if (m->fr->format != AV_SAMPLE_FMT_S16P) return MPC_ERROR;
                    o->samples = m->fr->nb_samples;
                    for (int i = 0; i < 2; i++) o->pcm[i] = (const int16_t *)m->fr->extended_data[o->channels > 1 ? i : 0];
                    return MPC_SOUND;
                }
                if (m->fr->format != AV_PIX_FMT_YUV420P) return MPC_ERROR;
                o->width = m->fr->width; o->height = m->fr->height;
                for (int i = 0; i < 3; i++) { o->plane[i] = m->fr->data[i]; o->stride[i] = m->fr->linesize[i]; }
                o->number = m->pictures++;
                return MPC_PICTURE;
            }
            m->pending = 0;
            if (m->flushing) return MPC_END;
        }
        if (av_read_frame(m->f, m->p) < 0) {
            m->flushing = 1; m->pending = 1;
            avcodec_send_packet(m->c[0], NULL);
            continue;
        }
        int k = m->p->stream_index == m->stream[0] ? 0 : m->stream[1] >= 0 && m->p->stream_index == m->stream[1] ? 1 : -1;
        if (k >= 0) { avcodec_send_packet(m->c[k], m->p); m->pending = k + 1; }
        av_packet_unref(m->p);
    }
}
#else
Mpc *mpc_open(MpcRead rd, void *who, int64_t size, MpcOut *o) { (void)rd; (void)who; (void)size; (void)o; return 0; }
int mpc_next(Mpc *m, MpcOut *o) { (void)m; (void)o; return MPC_ERROR; }
void mpc_close(Mpc *m) { (void)m; }
#endif

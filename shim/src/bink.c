/* binkw32: the game's Bink 1 movies decoded by FFmpeg (libavformat's bink demuxer,
 * libavcodec's binkvideo and binkaudio_dct/rdft), picture and sound.
 *
 * The game's player (pun.exe 0x557DB0-0x558400) keeps one movie open, counts the
 * frames itself and runs, once per game frame:
 *   if (!BinkWait(b)) { BinkDoFrame(b); lock its texture;
 *                       BinkCopyToBufferRect(b, bits, pitch, h, 0, 0, 0, 0, w, h, 3);
 *                       unlock; BinkNextFrame(b); }
 * It takes BinkOpen == 0 as "movie ended" and opens it again, so BinkOpen must
 * not fail for an existing file: without FFmpeg (or when it fails) the movie still
 * runs for its length, black and silent.
 *
 * BINK structure handed to the game: Width +0, Height +4, Frames +8, FrameNum +0C,
 * FrameRate +14, FrameRateDiv +18.
 *
 * A worker thread per movie demuxes and decodes a few frames ahead into a small
 * queue of decoded YUV pictures (references to FFmpeg's frames, no copy), and
 * pushes the sound into a host audio stream of the DirectSound mixer
 * (movie_audio.h). BinkCopyToBufferRect converts the picture the game shows
 * straight into its buffer: pictures the game skips are never converted, and the
 * conversion runs on the game's thread while the worker decodes the next ones
 * (on the Vita with NEON, the worker on its own core). BinkWait follows that
 * stream's clock (the frames played) while there is sound, the wall clock
 * otherwise. Portable C and pthreads (the Vita build uses the same file). */
#include "movie_audio.h"
#include "platform.h"
#include "shim.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(PUN_HAVE_FFMPEG)
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#endif
#if defined(__vita__)
#include <arm_neon.h>
#include <psp2/kernel/threadmgr.h>
#endif

#define MAX_MOVIES 8
#define NSLOT 4               /* decoded pictures ahead of the game */
#define AUDIO_SECONDS 2.0f    /* ring of the movie's sound */
#define OPEN_NO_SOUND 0x4000u /* BINKSNDTRACK with BinkSetSoundTrack(0, 0): no sound */

typedef struct Movie {
    uint32_t guest;             /* BINK structure in guest memory, 0 = free slot */
    uint32_t frames, rate, div; /* from the file header */
    uint32_t w, h;
    uint32_t frame;             /* BinkNextFrame calls so far: the frame the game wants */
    uint32_t start_ms;
    char path[1100];
    char name[128];
    int want_sound;

    /* the decoder (worker thread) */
    int worker;                 /* thread started */
    pthread_t th;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    int ready, failed, eof, stop, rewind, started;
    void *slot[NSLOT];          /* decoded pictures (AVFrame references) */
    int64_t slot_idx[NSLOT];
    int head, count;            /* queue of decoded pictures, oldest at head */
    int64_t decoded;            /* pictures decoded so far (the next one's index) */
    int shown;                  /* the head picture is the one DoFrame chose */
    AudioStream *audio;         /* set by the worker */
    int audio_rate;
    int audio_eof;
    float gain;

    /* clock */
    double last_ms;
    uint32_t last_tick;

    /* statistics, logged at BinkClose */
    uint32_t copies, stalls, stall_ms, dropped, copy_flags;
    uint64_t copy_us;
} Movie;

static Movie movies[MAX_MOVIES];
static uint64_t big_copy_us;   /* when a picture of a screen-sized movie was copied */
static uint32_t pending_tracks = 1;   /* BinkSetSoundTrack's count, for the next open */

static Movie *movie_of(uint32_t b)
{
    for (int i = 0; i < MAX_MOVIES; i++)
        if (b && movies[i].guest == b)
            return &movies[i];
    return NULL;
}

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static void abs_deadline(struct timespec *ts, int ms)
{
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_nsec += (long)ms * 1000000L;
    ts->tv_sec += ts->tv_nsec / 1000000000L;
    ts->tv_nsec %= 1000000000L;
}

static void sleep_ms(int ms)
{
    struct timespec ts = { 0, (long)ms * 1000000L };
    nanosleep(&ts, NULL);
}

/* ---- the decoder ------------------------------------------------------------- */

#if defined(PUN_HAVE_FFMPEG)

/* Bink surface types (the low bits of BinkCopyToBufferRect's flags). */
enum { BINKSURFACE32 = 3, BINKSURFACE32R = 4, BINKSURFACE32A = 5, BINKSURFACE32RA = 6, BINKSURFACE555 = 9,
       BINKSURFACE565 = 10 };

/* One pixel, BT.601 limited range (Bink 1 is yuv420p "tv"), 16.16 fixed point. */
static inline void yuv_px(int y, int u, int v, uint8_t *r8, uint8_t *g8, uint8_t *b8)
{
    u -= 128;
    v -= 128;
    int yy = (y - 16) * 76309;
    int r = (yy + 104597 * v + 32768) >> 16;
    int g = (yy - 25675 * u - 53279 * v + 32768) >> 16;
    int b = (yy + 132201 * u + 32768) >> 16;
    *r8 = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
    *g8 = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
    *b8 = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
}

/* n pixels from x of one picture row into the surface type's pixels at d. */
static void yuv_row(uint8_t *d, const uint8_t *py, const uint8_t *pu, const uint8_t *pv, const uint8_t *pa,
                    int x, int n, int type)
{
    int swap = type == BINKSURFACE32R || type == BINKSURFACE32RA;
    int i = 0;
#if defined(__vita__) || defined(PUN_BINK_NEON_TEST)
    /* NEON, 16 pixels a step from an even x (6-bit coefficients, within 1-2 of
     * the 16.16 path below). */
    if (!(x & 1) && (type == BINKSURFACE32 || type == BINKSURFACE32A || swap)) {
        const int16x8_t k16 = vdupq_n_s16(16), k128 = vdupq_n_s16(128);
        for (; i + 16 <= n; i += 16, d += 64) {
            uint8x16_t y8 = vld1q_u8(py + x + i);
            int16x8_t u = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(pu + ((x + i) >> 1)))), k128);
            int16x8_t v = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(pv + ((x + i) >> 1)))), k128);
            int16x8_t cr = vmulq_n_s16(v, 102);
            int16x8_t cg = vaddq_s16(vmulq_n_s16(u, 25), vmulq_n_s16(v, 52));
            int16x8_t cb = vmulq_n_s16(u, 129);
            int16x8x2_t r2 = vzipq_s16(cr, cr), g2 = vzipq_s16(cg, cg), b2 = vzipq_s16(cb, cb);
            uint8x16_t a8 = pa ? vld1q_u8(pa + x + i) : vdupq_n_u8(0xFF);
            for (int h = 0; h < 2; h++) {
                uint8x8_t yh = h ? vget_high_u8(y8) : vget_low_u8(y8);
                int16x8_t yy = vmulq_n_s16(vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(yh)), k16), 74);
                uint8x8x4_t px;
                uint8x8_t r = vqrshrun_n_s16(vqaddq_s16(yy, r2.val[h]), 6);
                uint8x8_t g = vqrshrun_n_s16(vqsubq_s16(yy, g2.val[h]), 6);
                uint8x8_t b = vqrshrun_n_s16(vqaddq_s16(yy, b2.val[h]), 6);
                px.val[0] = swap ? r : b;
                px.val[1] = g;
                px.val[2] = swap ? b : r;
                px.val[3] = h ? vget_high_u8(a8) : vget_low_u8(a8);
                vst4_u8(d + h * 32, px);
            }
        }
    }
#endif
    for (; i < n; i++) {
        int xx = x + i;
        uint8_t r, g, b;
        yuv_px(py[xx], pu[xx >> 1], pv[xx >> 1], &r, &g, &b);
        uint8_t a = pa ? pa[xx] : 0xFF;
        switch (type) {
        case BINKSURFACE565:
        case BINKSURFACE555: {
            uint16_t c = type == BINKSURFACE565 ? (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | b >> 3)
                                                : (uint16_t)((r >> 3) << 10 | (g >> 3) << 5 | b >> 3);
            d[0] = (uint8_t)c;
            d[1] = (uint8_t)(c >> 8);
            d += 2;
            break;
        }
        default:   /* 32 / 32A: B, G, R, A in memory (D3DFMT_A8R8G8B8); 32R / 32RA: R, G, B, A */
            d[0] = swap ? r : b;
            d[1] = g;
            d[2] = swap ? b : r;
            d[3] = a;
            d += 4;
            break;
        }
    }
}

static AVCodecContext *open_decoder(AVStream *st)
{
    const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec)
        return NULL;
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    if (!ctx)
        return NULL;
    ctx->thread_count = 1;
    if (avcodec_parameters_to_context(ctx, st->codecpar) < 0 || avcodec_open2(ctx, codec, NULL) < 0) {
        avcodec_free_context(&ctx);
        return NULL;
    }
    return ctx;
}

/* Waits for a free picture slot; 0 when asked to stop. */
static int wait_slot(Movie *m)
{
    pthread_mutex_lock(&m->lock);
    while (!m->stop && m->count == NSLOT)
        pthread_cond_wait(&m->cond, &m->lock);
    int ok = !m->stop;
    pthread_mutex_unlock(&m->lock);
    return ok;
}

static void push_picture(Movie *m, const AVFrame *f)
{
    if (!wait_slot(m))
        return;
    /* Only the worker adds pictures: the tail slot is not in the queue, so it is
     * written without the lock. */
    pthread_mutex_lock(&m->lock);
    int s = (m->head + m->count) % NSLOT;
    pthread_mutex_unlock(&m->lock);
    AVFrame *slot = m->slot[s];
    av_frame_unref(slot);
    if (f->width >= (int)m->w && f->height >= (int)m->h &&
        (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVA420P))
        av_frame_ref(slot, f);   /* fails only out of memory: the slot stays empty (black) */
    else {
        static int warned;
        if (!warned++)
            rt_log("Bink %s: picture %dx%d format %d not converted", m->name, f->width, f->height, f->format);
    }
    pthread_mutex_lock(&m->lock);
    m->slot_idx[s] = m->decoded++;
    m->count++;
    pthread_cond_broadcast(&m->cond);
    pthread_mutex_unlock(&m->lock);
}

static void push_sound(Movie *m, const AVFrame *f, float **buf, int *buf_frames)
{
    AudioStream *as = m->audio;
    int n = f->nb_samples, ch = f->ch_layout.nb_channels;
    if (!as || n <= 0 || ch <= 0)
        return;
    if (*buf_frames < n) {
        free(*buf);
        *buf = malloc((size_t)n * 2u * sizeof(float));
        *buf_frames = *buf ? n : 0;
        if (!*buf)
            return;
    }
    float *o = *buf;
    int planar = f->format == AV_SAMPLE_FMT_FLTP;
    if (f->format != AV_SAMPLE_FMT_FLTP && f->format != AV_SAMPLE_FMT_FLT) {
        static int warned;
        if (!warned++)
            rt_log("Bink %s: sample format %d not converted", m->name, f->format);
        return;
    }
    int r = ch > 1 ? 1 : 0;
    for (int i = 0; i < n; i++) {
        if (planar) {
            o[2 * i] = ((const float *)f->extended_data[0])[i];
            o[2 * i + 1] = ((const float *)f->extended_data[r])[i];
        } else {
            o[2 * i] = ((const float *)f->data[0])[i * ch];
            o[2 * i + 1] = ((const float *)f->data[0])[i * ch + r];
        }
    }
    int done = 0;
    while (done < n && !__atomic_load_n(&m->stop, __ATOMIC_ACQUIRE)) {
        done += audio_stream_write(as, o + 2 * done, n - done);
        if (done < n)
            sleep_ms(5);   /* the ring drains in real time */
    }
}

static void *worker_main(void *arg)
{
    Movie *m = arg;
#if defined(__vita__)
    /* Off the game's core 0 and the GL thread's core 1 (render_queue.c): the fourth
     * core when open (CapUnlocker), else the third (platform_place_media_thread);
     * above the game's priority so it keeps ahead. */
    platform_place_media_thread();
    sceKernelChangeThreadPriority(sceKernelGetThreadId(), 0x10000100 - 4);
#endif
    AVFormatContext *fmt = NULL;
    AVCodecContext *vdec = NULL, *adec = NULL;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    float *abuf = NULL;
    int abuf_frames = 0, vs = -1, as = -1;

    if (!pkt || !frame || avformat_open_input(&fmt, m->path, NULL, NULL) < 0 ||
        avformat_find_stream_info(fmt, NULL) < 0) {
        rt_log("Bink %s: FFmpeg cannot open it (black, silent)", m->name);
        goto fail;
    }
    vs = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (vs < 0 || !(vdec = open_decoder(fmt->streams[vs]))) {
        rt_log("Bink %s: no video decoder (black, silent)", m->name);
        goto fail;
    }
    if (m->want_sound) {
        as = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
        if (as >= 0 && !(adec = open_decoder(fmt->streams[as]))) {
            rt_log("Bink %s: no audio decoder (%s): silent", m->name,
                   avcodec_get_name(fmt->streams[as]->codecpar->codec_id));
            as = -1;
        }
    }
    for (unsigned i = 0; i < fmt->nb_streams; i++)
        if ((int)i != vs && (int)i != as)
            fmt->streams[i]->discard = AVDISCARD_ALL;
    AudioStream *astream = NULL;
    if (adec) {
        astream = audio_stream_open(adec->sample_rate, AUDIO_SECONDS);
        if (astream)
            audio_stream_pause(astream, 1);
    }
    pthread_mutex_lock(&m->lock);
    m->audio = astream;
    m->audio_rate = adec ? adec->sample_rate : 0;
    if (astream) {
        audio_stream_set_gain(astream, m->gain);
        if (m->started)
            audio_stream_pause(astream, 0);
    }
    m->ready = 1;
    pthread_cond_broadcast(&m->cond);
    pthread_mutex_unlock(&m->lock);
    rt_log("Bink %s: decoding %s %dx%d%s%s, %d Hz %d ch", m->name, avcodec_get_name(vdec->codec_id), vdec->width,
           vdec->height, adec ? ", " : "", adec ? avcodec_get_name(adec->codec_id) : " (no sound)",
           adec ? adec->sample_rate : 0, adec ? adec->ch_layout.nb_channels : 0);

    for (;;) {
        pthread_mutex_lock(&m->lock);
        while (!m->stop && (m->count == NSLOT || (m->eof && !m->rewind)))
            pthread_cond_wait(&m->cond, &m->lock);
        if (m->stop) {
            pthread_mutex_unlock(&m->lock);
            break;
        }
        if (m->eof && m->rewind) {
            /* The game went past the last frame: the movie loops. */
            m->eof = 0;
            m->rewind = 0;
            m->audio_eof = 0;
            pthread_mutex_unlock(&m->lock);
            av_seek_frame(fmt, vs, 0, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(vdec);
            if (adec)
                avcodec_flush_buffers(adec);
            continue;
        }
        pthread_mutex_unlock(&m->lock);

        int r = av_read_frame(fmt, pkt);
        if (r < 0) {
            /* Drain the decoders, then wait for a rewind or the close. */
            avcodec_send_packet(vdec, NULL);
            while (avcodec_receive_frame(vdec, frame) == 0)
                push_picture(m, frame);
            if (adec) {
                avcodec_send_packet(adec, NULL);
                while (avcodec_receive_frame(adec, frame) == 0)
                    push_sound(m, frame, &abuf, &abuf_frames);
            }
            pthread_mutex_lock(&m->lock);
            m->eof = 1;
            m->audio_eof = 1;
            pthread_cond_broadcast(&m->cond);
            pthread_mutex_unlock(&m->lock);
            continue;
        }
        if (pkt->stream_index == vs) {
            if (avcodec_send_packet(vdec, pkt) == 0)
                while (avcodec_receive_frame(vdec, frame) == 0)
                    push_picture(m, frame);
        } else if (pkt->stream_index == as && astream) {
            if (avcodec_send_packet(adec, pkt) == 0)
                while (avcodec_receive_frame(adec, frame) == 0)
                    push_sound(m, frame, &abuf, &abuf_frames);
        }
        av_packet_unref(pkt);
    }
    free(abuf);
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&vdec);
    avcodec_free_context(&adec);
    avformat_close_input(&fmt);
    return NULL;

fail:
    free(abuf);
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&vdec);
    avcodec_free_context(&adec);
    avformat_close_input(&fmt);
    pthread_mutex_lock(&m->lock);
    m->failed = 1;
    m->ready = 1;
    pthread_cond_broadcast(&m->cond);
    pthread_mutex_unlock(&m->lock);
    return NULL;
}

static void worker_start(Movie *m)
{
    for (int i = 0; i < NSLOT; i++) {
        m->slot[i] = av_frame_alloc();
        if (!m->slot[i]) {
            rt_log("Bink %s: no memory for the pictures (black, silent)", m->name);
            for (int k = 0; k < i; k++)
                av_frame_free((AVFrame **)&m->slot[k]);
            return;
        }
    }
    pthread_mutex_init(&m->lock, NULL);
    pthread_cond_init(&m->cond, NULL);
    m->worker = pthread_create(&m->th, NULL, worker_main, m) == 0;
    if (!m->worker) {
        pthread_cond_destroy(&m->cond);
        pthread_mutex_destroy(&m->lock);
        for (int i = 0; i < NSLOT; i++)
            av_frame_free((AVFrame **)&m->slot[i]);
    }
}

static void slots_free(Movie *m)
{
    for (int i = 0; i < NSLOT; i++)
        av_frame_free((AVFrame **)&m->slot[i]);
}

#else /* no FFmpeg: black and silent */

static void worker_start(Movie *m) { (void)m; }
static void slots_free(Movie *m) { (void)m; }

#endif

static void worker_stop(Movie *m)
{
    if (!m->worker)
        return;
    pthread_mutex_lock(&m->lock);
    m->stop = 1;
    pthread_cond_broadcast(&m->cond);
    pthread_mutex_unlock(&m->lock);
    pthread_join(m->th, NULL);
    audio_stream_close(m->audio);
    m->audio = NULL;
    pthread_cond_destroy(&m->cond);
    pthread_mutex_destroy(&m->lock);
    slots_free(m);
    m->worker = 0;
}

/* Milliseconds of movie played: the sound's clock while there is sound, the wall
 * clock otherwise (no sound track, or the sound has ended). Never goes back. */
static double movie_ms(Movie *m)
{
    uint32_t now = win32_tick_count();
    double ms;
    AudioStream *as = NULL;
    int audio_live = 0;
    if (m->worker) {
        pthread_mutex_lock(&m->lock);
        as = m->audio;
        audio_live = as && !(m->audio_eof && audio_stream_queued(as) < 2);
        pthread_mutex_unlock(&m->lock);
    }
    if (!m->started)
        ms = 0.0;
    else if (audio_live)
        ms = audio_stream_clock(as) * 1000.0 / (double)m->audio_rate;
    else
        ms = m->last_ms + (double)(uint32_t)(now - m->last_tick);
    if (ms < m->last_ms)
        ms = m->last_ms;
    m->last_ms = ms;
    m->last_tick = now;
    return ms;
}

/* ---- the binkw32 calls --------------------------------------------------------- */

/* BinkOpen(name, flags) */
SHIM(binkw32, _BinkOpen_8)
{
    const char *name = ARG(0) ? gstr(ARG(0)) : "";
    uint32_t flags = ARG(1);
    char path[1100];
    win_path_to_host(name, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    uint8_t h[36];
    if (!f || fread(h, 1, sizeof(h), f) != sizeof(h) || memcmp(h, "BIK", 3) != 0) {
        if (f)
            fclose(f);
        stdcall_ret(c, 0, 2);
        return;
    }
    fclose(f);
    Movie *m = NULL;
    for (int i = 0; i < MAX_MOVIES && !m; i++)
        if (!movies[i].guest)
            m = &movies[i];
    if (!m) {
        rt_log("BinkOpen(%s): more than %d movies open", name, MAX_MOVIES);
        stdcall_ret(c, 0, 2);
        return;
    }
    memset(m, 0, sizeof(*m));
#define LE32(o) ((uint32_t)h[o] | (uint32_t)h[o + 1] << 8 | (uint32_t)h[o + 2] << 16 | (uint32_t)h[o + 3] << 24)
    m->frames = LE32(8) ? LE32(8) : 1u;
    m->rate = LE32(28) ? LE32(28) : 30u;
    m->div = LE32(32) ? LE32(32) : 1u;
    m->w = LE32(20);
    m->h = LE32(24);
#undef LE32
    /* FFmpeg reads "ux0:data/..." as a URL of protocol "ux0": name the file protocol. */
#if defined(__vita__)
    snprintf(m->path, sizeof(m->path), "file:%s", path);
#else
    snprintf(m->path, sizeof(m->path), "%s", path);
#endif
    const char *base = strrchr(name, '\\');
    snprintf(m->name, sizeof(m->name), "%s", base ? base + 1 : name);
    m->want_sound = !((flags & OPEN_NO_SOUND) && pending_tracks == 0);
    m->gain = 1.0f;
    pending_tracks = 1;
    m->guest = heap_alloc(0x200);
    memset(gptr(m->guest), 0, 0x200);
    WR32(m->guest + 0x00u, m->w);
    WR32(m->guest + 0x04u, m->h);
    WR32(m->guest + 0x08u, m->frames);
    WR32(m->guest + 0x0Cu, 1u);
    WR32(m->guest + 0x14u, m->rate);
    WR32(m->guest + 0x18u, m->div);
    m->start_ms = win32_tick_count();
    m->last_tick = m->start_ms;
    if (m->w && m->h && m->w <= 4096 && m->h <= 4096)
        worker_start(m);
    rt_log("BinkOpen(%s, %08X): %ux%u, %u frames at %u/%u fps, %s%s", name, flags, m->w, m->h, m->frames, m->rate,
           m->div, m->worker ? "decoding" : "black (no decoder)", m->want_sound ? "" : ", no sound asked");
    stdcall_ret(c, m->guest, 2);
}

SHIM(binkw32, _BinkClose_4)
{
    Movie *m = movie_of(ARG(0));
    if (m) {
        rt_log("BinkClose(%s): %u frames asked of %u, %u copies (%.2f ms each), %u stalls (%u ms), %u dropped, "
               "copy flags %08X",
               m->name, m->frame, m->frames, m->copies, m->copies ? (double)m->copy_us / m->copies / 1000.0 : 0.0,
               m->stalls, m->stall_ms, m->dropped, m->copy_flags);
        worker_stop(m);
        heap_free(m->guest);
        m->guest = 0;
    }
    stdcall_ret(c, 0, 1);
}

/* BinkWait: 1 while the next frame is not due yet. */
SHIM(binkw32, _BinkWait_4)
{
    Movie *m = movie_of(ARG(0));
    uint32_t wait = 0;
    if (m) {
        if (!m->started) {
            /* The clock starts with the first frame the game asks for. */
            wait = 0;
        } else {
            double due = (double)m->frame * 1000.0 * m->div / m->rate;
            wait = movie_ms(m) < due;
        }
    }
    stdcall_ret(c, wait, 1);
}

/* BinkDoFrame: makes the picture of frame m->frame the current one. Waits for the
 * worker only when it is behind (it decodes NSLOT pictures ahead). */
SHIM(binkw32, _BinkDoFrame_4)
{
    Movie *m = movie_of(ARG(0));
    if (m && !m->started) {
        m->started = 1;
        m->last_tick = win32_tick_count();
        m->last_ms = 0.0;
        if (m->worker) {
            pthread_mutex_lock(&m->lock);
            if (m->audio)
                audio_stream_pause(m->audio, 0);
            pthread_mutex_unlock(&m->lock);
        }
    }
    if (m && m->worker) {
        int64_t want = m->frame;
        uint64_t t0 = 0;
        pthread_mutex_lock(&m->lock);
        for (;;) {
            /* Pictures the game went past are recycled (keep the last one at the end). */
            while (m->count > 0 && m->slot_idx[m->head] < want && (m->count > 1 || !m->eof)) {
                if (m->slot_idx[m->head] != want - 1 || !m->shown)
                    m->dropped++;
                m->head = (m->head + 1) % NSLOT;
                m->count--;
                m->shown = 0;
                pthread_cond_broadcast(&m->cond);
            }
            if (m->failed || m->stop)
                break;
            if (m->count > 0 && m->slot_idx[m->head] >= want)
                break;
            if (m->eof && m->count <= 1) {
                if (want >= m->decoded) {
                    /* Past the end: the game loops the movie. */
                    m->rewind = 1;
                    pthread_cond_broadcast(&m->cond);
                    if (m->count == 1) {
                        m->head = (m->head + 1) % NSLOT;
                        m->count = 0;
                    }
                    m->decoded = want;   /* the next picture decoded is frame `want` */
                } else
                    break;
            }
            if (!t0)
                t0 = now_us();
            struct timespec ts;
            abs_deadline(&ts, 50);
            if (pthread_cond_timedwait(&m->cond, &m->lock, &ts) != 0 && now_us() - t0 > 500000u) {
                rt_log("Bink %s: frame %lld not decoded after 500 ms", m->name, (long long)want);
                break;
            }
        }
        if (m->count > 0)
            m->shown = 1;
        pthread_mutex_unlock(&m->lock);
        if (t0) {
            m->stalls++;
            m->stall_ms += (uint32_t)((now_us() - t0) / 1000u);
        }
    }
    stdcall_ret(c, 0, 1);
}

SHIM(binkw32, _BinkNextFrame_4)
{
    Movie *m = movie_of(ARG(0));
    if (m) {
        m->frame++;
        WR32(m->guest + 0x0Cu, m->frame % m->frames + 1u);
    }
    stdcall_ret(c, 0, 1);
}

/* The rectangle (sx, sy, w, h) of a decoded picture into dest, converted. */
static void copy_picture(const void *pic, uint8_t *dest, uint32_t pitch, uint32_t sx, uint32_t sy, uint32_t w,
                         uint32_t h, int type)
{
#if defined(PUN_HAVE_FFMPEG)
    const AVFrame *f = pic;
    if (!f->data[0]) {
        for (uint32_t y = 0; y < h; y++)
            memset(dest + y * pitch, 0, w * (type == BINKSURFACE565 || type == BINKSURFACE555 ? 2u : 4u));
        return;
    }
    const int alpha = f->format == AV_PIX_FMT_YUVA420P && f->data[3];
    for (uint32_t y = sy; y < sy + h; y++)
        yuv_row(dest + (y - sy) * pitch, f->data[0] + (size_t)y * (size_t)f->linesize[0],
                f->data[1] + (size_t)(y >> 1) * (size_t)f->linesize[1],
                f->data[2] + (size_t)(y >> 1) * (size_t)f->linesize[2],
                alpha ? f->data[3] + (size_t)y * (size_t)f->linesize[3] : NULL, (int)sx, (int)w, type);
#else
    (void)pic; (void)dest; (void)pitch; (void)sx; (void)sy; (void)w; (void)h; (void)type;
#endif
}

int bink_big_movie_shown(void)
{
    return big_copy_us && now_us() - big_copy_us < 250000u;
}

/* BinkCopyToBufferRect(bink, dest, destpitch, destheight, destx, desty,
 *                      srcx, srcy, srcw, srch, flags) */
SHIM(binkw32, _BinkCopyToBufferRect_44)
{
    Movie *m = movie_of(ARG(0));
    uint32_t dest = ARG(1), pitch = ARG(2), dheight = ARG(3), dx = ARG(4), dy = ARG(5);
    uint32_t sx = ARG(6), sy = ARG(7), sw = ARG(8), sh = ARG(9), flags = ARG(10);
    int type = (int)(flags & 0xFu);
    if (m && !m->copies)
        rt_log("BinkCopyToBufferRect(%s): dest %08X pitch %u height %u at %u,%u, src %u,%u %ux%u, flags %08X", m->name,
               dest, pitch, dheight, dx, dy, sx, sy, sw, sh, flags);
    if (m && type != BINKSURFACE32 && type != BINKSURFACE32A && type != BINKSURFACE32R && type != BINKSURFACE32RA &&
        type != BINKSURFACE565 && type != BINKSURFACE555) {
        static int warned;
        if (!warned++)
            rt_log("BinkCopyToBufferRect: surface type %d not supported, drawn as 32-bit", type);
        type = BINKSURFACE32;
    }
    if (m) {
        m->copies++;
        m->copy_flags = flags;
        if (sw >= 480u)
            big_copy_us = now_us();
    }
    if (m && m->worker && dest && pitch) {
        uint64_t t0 = now_us();
        int bpp = type == BINKSURFACE565 || type == BINKSURFACE555 ? 2 : 4;
        pthread_mutex_lock(&m->lock);
        /* The head picture is not touched by the worker while it is queued. */
        const void *pic = m->count > 0 && m->shown ? m->slot[m->head] : NULL;
        pthread_mutex_unlock(&m->lock);
        if (pic && sx < m->w && sy < m->h) {
            uint32_t w = sw, h = sh;
            if (w > m->w - sx)
                w = m->w - sx;
            if (h > m->h - sy)
                h = m->h - sy;
            if (dheight && h > (dheight > dy ? dheight - dy : 0))
                h = dheight > dy ? dheight - dy : 0;
            if (w > (pitch / (uint32_t)bpp > dx ? pitch / (uint32_t)bpp - dx : 0))
                w = pitch / (uint32_t)bpp > dx ? pitch / (uint32_t)bpp - dx : 0;
            copy_picture(pic, g_mem + dest + dy * pitch + dx * (uint32_t)bpp, pitch, sx, sy, w, h, type);
        }
        m->copy_us += now_us() - t0;
    }
    stdcall_ret(c, 0, 11);
}

/* BinkSetVolume(bink, track, volume): 32768 is the movie's own level. */
SHIM(binkw32, _BinkSetVolume_12)
{
    Movie *m = movie_of(ARG(0));
    uint32_t vol = ARG(2);
    if (m) {
        m->gain = (float)vol / 32768.0f;
        rt_log("BinkSetVolume(%s, track %u): %u (gain %.2f)", m->name, ARG(1), vol, m->gain);
        if (m->worker) {
            pthread_mutex_lock(&m->lock);
            if (m->audio)
                audio_stream_set_gain(m->audio, m->gain);
            pthread_mutex_unlock(&m->lock);
        }
    }
    stdcall_ret(c, 0, 3);
}

/* BinkSetSoundTrack(count, tracks): the tracks of the next BinkOpen with
 * BINKSNDTRACK. The game passes (0, 0) when it has no DirectSound. */
SHIM(binkw32, _BinkSetSoundTrack_8)
{
    pending_tracks = ARG(0);
    stdcall_ret(c, 0, 2);
}

SHIM(binkw32, _BinkSetMemory_8) { stdcall_ret(c, 0, 2); }

/* BinkSetSoundSystem(BinkOpenDirectSound, IDirectSound *): the sound goes to the
 * DirectSound mixer anyway. */
SHIM(binkw32, _BinkSetSoundSystem_8)
{
    static int logged;
    if (!logged++)
        rt_log("BinkSetSoundSystem(%08X, %08X): movie sound through the DirectSound mixer", ARG(0), ARG(1));
    stdcall_ret(c, 1, 2);
}

SHIM(binkw32, _BinkOpenDirectSound_4) { stdcall_ret(c, 0, 1); }

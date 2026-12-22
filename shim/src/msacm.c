/* msacm32.dll: one codec, Microsoft ADPCM to PCM.
 *
 * Every sound of the game is MS ADPCM (format tag 2) in its .vpp archives:
 * audio.vpp mono 22 kHz (512-byte blocks), stereo 44 kHz (2048) and mono 44 kHz
 * (1024); music.vpp stereo 44 kHz; voice.vpp mono 22 kHz. The game (0x535F60)
 * looks for the driver whose short name is "MS-ADPCM" with acmDriverEnum /
 * acmDriverDetailsA, opens it, and converts with acmStreamOpen(MS ADPCM -> PCM,
 * ACM_STREAMOPENF_NONREALTIME), acmStreamSize, Prepare/Convert/Unprepare.
 */
#include "shim.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define MMSYSERR_NOERROR 0u
#define MMSYSERR_INVALHANDLE 5u
#define MMSYSERR_NOTSUPPORTED 8u
#define MMSYSERR_INVALFLAG 10u
#define MMSYSERR_INVALPARAM 11u
#define ACMERR_NOTPOSSIBLE 512u

#define WAVE_FORMAT_PCM 1u
#define WAVE_FORMAT_ADPCM 2u

#define DRIVER_ID 0xAC110001u      /* HACMDRIVERID of the one driver */
#define DRIVER_HANDLE 0xAC120001u  /* HACMDRIVER */
#define STREAM_BASE 0xAC130000u    /* HACMSTREAM = base + slot */

static int trace_acm(void)
{
    static int t = -1;
    if (t < 0)
        t = getenv("PUN_TRACE_ACM") != NULL;
    return t;
}

/* ---- the decoder ---------------------------------------------------------------- */

static const int adapt_table[16] = { 230, 230, 230, 230, 307, 409, 512, 614,
                                     768, 614, 512, 409, 307, 230, 230, 230 };

typedef struct Stream {
    int channels;
    uint32_t block;          /* nBlockAlign */
    uint32_t spb;            /* samples per block (per channel) */
    int ncoef;
    int16_t coef[256][2];
    int out_bits;            /* 16 or 8 */
} Stream;

static int16_t clamp16(int v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }

static void put(uint8_t *out, uint32_t i, int bits, int16_t v)
{
    if (bits == 8)
        out[i] = (uint8_t)((v >> 8) + 128);
    else
        memcpy(out + i * 2u, &v, 2);
}

static inline void st16(uint8_t *d, int v)
{
    const int16_t x = (int16_t)v;
    memcpy(d, &x, 2);
}

/* One sample from a 4-bit code: the prediction from the two previous samples, the
 * code times the step, the step adapted. Integer division by 256 rounds toward
 * zero (as the reference decoder). */
static inline int adpcm_sample(int code, int c1, int c2, int *s1, int *s2, int *delta)
{
    const int signed_code = code >= 8 ? code - 16 : code;
    const int predicted = (*s1 * c1 + *s2 * c2) / 256;
    const int v = clamp16(predicted + signed_code * *delta);
    *s2 = *s1;
    *s1 = v;
    int d = adapt_table[code] * *delta / 256;
    *delta = d < 16 ? 16 : d;
    return v;
}

/* Decode one block of `len` bytes (a whole block, or the shorter last one of a
 * sound) into `out`; returns the frames written. The nibbles, high one first,
 * alternate between the channels. Mono and stereo to 16 bits have their own
 * loops (the game thread decodes the sounds it starts: the general loop's
 * nibble % channels was a library division per sample on the Vita). */
static uint32_t decode_block(const Stream *s, const uint8_t *in, uint32_t len, uint8_t *out)
{
    int ch = s->channels;
    uint32_t hdr = 7u * (uint32_t)ch;
    if (len < hdr)
        return 0;
    int pred[2], delta[2], s1[2], s2[2];
    const uint8_t *p = in;
    for (int k = 0; k < ch; k++) {
        pred[k] = *p++;
        if (pred[k] >= s->ncoef)
            pred[k] = 0;
    }
    for (int k = 0; k < ch; k++, p += 2)
        delta[k] = (int16_t)(p[0] | p[1] << 8);
    for (int k = 0; k < ch; k++, p += 2)
        s1[k] = (int16_t)(p[0] | p[1] << 8);
    for (int k = 0; k < ch; k++, p += 2)
        s2[k] = (int16_t)(p[0] | p[1] << 8);
    uint32_t frames = 2u + (len - hdr) * 2u / (uint32_t)ch;
    if (frames > s->spb)
        frames = s->spb;
    uint32_t o = 0;
    /* The header holds the first two samples, the older one first. */
    for (int k = 0; k < ch; k++)
        put(out, o++, s->out_bits, (int16_t)s2[k]);
    for (int k = 0; k < ch; k++)
        put(out, o++, s->out_bits, (int16_t)s1[k]);
    uint32_t nibbles = (frames - 2u) * (uint32_t)ch;
    if (s->out_bits == 16 && ch == 1) {
        const int c1 = s->coef[pred[0]][0], c2 = s->coef[pred[0]][1];
        uint8_t *d = out + 2u * o;
        uint32_t n = 0;
        for (; n + 2u <= nibbles; n += 2u, d += 4) {
            const int byte = p[n >> 1];
            st16(d, adpcm_sample(byte >> 4, c1, c2, &s1[0], &s2[0], &delta[0]));
            st16(d + 2, adpcm_sample(byte & 0x0F, c1, c2, &s1[0], &s2[0], &delta[0]));
        }
        if (n < nibbles)
            st16(d, adpcm_sample(p[n >> 1] >> 4, c1, c2, &s1[0], &s2[0], &delta[0]));
        return frames;
    }
    if (s->out_bits == 16 && ch == 2) {
        const int a1 = s->coef[pred[0]][0], a2 = s->coef[pred[0]][1];
        const int b1 = s->coef[pred[1]][0], b2 = s->coef[pred[1]][1];
        uint8_t *d = out + 2u * o;
        for (uint32_t n = 0; n < nibbles; n += 2u, d += 4) {   /* (nibbles even: two per frame) */
            const int byte = p[n >> 1];
            st16(d, adpcm_sample(byte >> 4, a1, a2, &s1[0], &s2[0], &delta[0]));
            st16(d + 2, adpcm_sample(byte & 0x0F, b1, b2, &s1[1], &s2[1], &delta[1]));
        }
        return frames;
    }
    for (uint32_t n = 0; n < nibbles; n++) {
        int k = ch == 1 ? 0 : (int)(n & 1u);
        int code = (n & 1u) ? (p[n >> 1] & 0x0F) : (p[n >> 1] >> 4);
        int v = adpcm_sample(code, s->coef[pred[k]][0], s->coef[pred[k]][1], &s1[k], &s2[k], &delta[k]);
        put(out, o++, s->out_bits, (int16_t)v);
    }
    return frames;
}

/* ---- streams -------------------------------------------------------------------- */

#define MAX_STREAMS 64
static Stream *streams[MAX_STREAMS];
static pthread_mutex_t acm_lock = PTHREAD_MUTEX_INITIALIZER;

static Stream *stream_of(uint32_t h)
{
    uint32_t i = h - STREAM_BASE;
    return i < MAX_STREAMS ? streams[i] : NULL;
}

static uint32_t frame_bytes(const Stream *s) { return (uint32_t)s->channels * (uint32_t)s->out_bits / 8u; }

/* The standard coefficient pairs, for a format that leaves them out. */
static const int16_t std_coef[7][2] = { { 256, 0 }, { 512, -256 }, { 0, 0 }, { 192, 64 },
                                        { 240, 0 }, { 460, -208 }, { 392, -232 } };

/* acmStreamOpen(&has, had, &wfxSrc, &wfxDst, &filter, callback, instance, flags) */
SHIM(msacm32, acmStreamOpen)
{
    uint32_t phas = ARG(0), src = ARG(2), dst = ARG(3), flags = ARG(7);
    uint32_t stag = RD16(src), dtag = RD16(dst);
    uint32_t sch = RD16(src + 2u), srate = RD32(src + 4u), salign = RD16(src + 12u), sbits = RD16(src + 14u);
    uint32_t dch = RD16(dst + 2u), drate = RD32(dst + 4u), dbits = RD16(dst + 14u);
    uint32_t cb = RD16(src + 16u);
    static int logged;
    if (trace_acm() || ++logged <= 12)
        rt_log("acmStreamOpen: tag %u %uch %u Hz %u bits align %u cbSize %u -> tag %u %uch %u Hz %u bits (flags %X)",
               stag, sch, srate, sbits, salign, cb, dtag, dch, drate, dbits, flags);
    if (stag != WAVE_FORMAT_ADPCM || dtag != WAVE_FORMAT_PCM || sch != dch || srate != drate || sch < 1u ||
        sch > 2u || (dbits != 16u && dbits != 8u) || salign < 7u * sch) {
        rt_log("acmStreamOpen: conversion not supported");
        if (phas)
            WR32(phas, 0);
        stdcall_ret(c, ACMERR_NOTPOSSIBLE, 8);
        return;
    }
    if (flags & 1u) {   /* ACM_STREAMOPENF_QUERY: the answer is yes */
        stdcall_ret(c, MMSYSERR_NOERROR, 8);
        return;
    }
    Stream *s = calloc(1, sizeof(*s));
    s->channels = (int)sch;
    s->block = salign;
    s->out_bits = (int)dbits;
    s->spb = (salign - 7u * sch) * 2u / sch + 2u;
    if (cb >= 4u) {
        uint32_t spb = RD16(src + 18u), n = RD16(src + 20u);
        if (spb)
            s->spb = spb;
        if (n > 256u)
            n = 256u;
        if (cb >= 4u + n * 4u) {
            s->ncoef = (int)n;
            for (uint32_t i = 0; i < n; i++) {
                s->coef[i][0] = (int16_t)RD16(src + 22u + i * 4u);
                s->coef[i][1] = (int16_t)RD16(src + 24u + i * 4u);
            }
        }
    }
    if (!s->ncoef) {
        s->ncoef = 7;
        memcpy(s->coef, std_coef, sizeof(std_coef));
    }
    uint32_t h = 0;
    pthread_mutex_lock(&acm_lock);
    for (uint32_t i = 0; i < MAX_STREAMS; i++)
        if (!streams[i]) {
            streams[i] = s;
            h = STREAM_BASE + i;
            break;
        }
    pthread_mutex_unlock(&acm_lock);
    if (!h) {
        rt_log("acmStreamOpen: more than %d streams open", MAX_STREAMS);
        free(s);
        stdcall_ret(c, ACMERR_NOTPOSSIBLE, 8);
        return;
    }
    if (phas)
        WR32(phas, h);
    stdcall_ret(c, MMSYSERR_NOERROR, 8);
}

SHIM(msacm32, acmStreamClose)
{
    uint32_t h = ARG(0);
    pthread_mutex_lock(&acm_lock);
    Stream *s = stream_of(h);
    if (s)
        streams[h - STREAM_BASE] = NULL;
    pthread_mutex_unlock(&acm_lock);
    free(s);
    stdcall_ret(c, s ? MMSYSERR_NOERROR : MMSYSERR_INVALHANDLE, 2);
}

/* acmStreamSize(has, bytes, &out, flags): ACM_STREAMSIZEF_SOURCE (0) gives the
 * PCM bytes `bytes` of ADPCM make (a last partial block counts whole);
 * ACM_STREAMSIZEF_DESTINATION (1) the ADPCM bytes that fit in `bytes` of PCM. */
SHIM(msacm32, acmStreamSize)
{
    Stream *s = stream_of(ARG(0));
    uint32_t n = ARG(1), flags = ARG(3) & 0xFu, r;
    if (!s) {
        stdcall_ret(c, MMSYSERR_INVALHANDLE, 4);
        return;
    }
    uint32_t pcm_block = s->spb * frame_bytes(s);
    if (flags == 0u)
        r = (n + s->block - 1u) / s->block * pcm_block;
    else if (flags == 1u)
        r = n / pcm_block * s->block;
    else {
        stdcall_ret(c, MMSYSERR_INVALFLAG, 4);
        return;
    }
    if (trace_acm())
        rt_log("acmStreamSize(%X, %u, %s) -> %u", ARG(0), n, flags ? "dst" : "src", r);
    WR32(ARG(2), r);
    stdcall_ret(c, r ? MMSYSERR_NOERROR : ACMERR_NOTPOSSIBLE, 4);
}

/* ACMSTREAMHEADER: cbStruct +0, fdwStatus +4, dwUser +8, pbSrc +12, cbSrcLength
 * +16, cbSrcLengthUsed +20, dwSrcUser +24, pbDst +28, cbDstLength +32,
 * cbDstLengthUsed +36, dwDstUser +40. */
#define ACMSTREAMHEADER_STATUSF_DONE 0x00010000u
#define ACMSTREAMHEADER_STATUSF_PREPARED 0x00020000u

SHIM(msacm32, acmStreamPrepareHeader)
{
    if (!stream_of(ARG(0))) {
        stdcall_ret(c, MMSYSERR_INVALHANDLE, 3);
        return;
    }
    uint32_t hdr = ARG(1);
    WR32(hdr + 4u, (RD32(hdr + 4u) & ~ACMSTREAMHEADER_STATUSF_DONE) | ACMSTREAMHEADER_STATUSF_PREPARED);
    stdcall_ret(c, MMSYSERR_NOERROR, 3);
}

SHIM(msacm32, acmStreamUnprepareHeader)
{
    if (!stream_of(ARG(0))) {
        stdcall_ret(c, MMSYSERR_INVALHANDLE, 3);
        return;
    }
    uint32_t hdr = ARG(1);
    WR32(hdr + 4u, RD32(hdr + 4u) & ~ACMSTREAMHEADER_STATUSF_PREPARED);
    stdcall_ret(c, MMSYSERR_NOERROR, 3);
}

/* acmStreamConvert(has, &header, flags): whole blocks while they fit in the
 * destination; a shorter tail (the last block of a sound) is decoded too. */
SHIM(msacm32, acmStreamConvert)
{
    Stream *s = stream_of(ARG(0));
    uint32_t hdr = ARG(1);
    if (!s) {
        stdcall_ret(c, MMSYSERR_INVALHANDLE, 3);
        return;
    }
    uint32_t src = RD32(hdr + 12u), slen = RD32(hdr + 16u);
    uint32_t dst = RD32(hdr + 28u), dlen = RD32(hdr + 32u);
    uint32_t fb = frame_bytes(s), pcm_block = s->spb * fb;
    uint32_t used = 0, made = 0;
    while (used < slen) {
        uint32_t len = slen - used < s->block ? slen - used : s->block;
        uint32_t room = dlen - made;
        if (room >= pcm_block) {
            made += decode_block(s, gptr(src + used), len, gptr(dst + made)) * fb;
        } else {
            /* Decode aside and keep what fits only when the block is the last one;
             * otherwise stop and let the caller come back with more room. */
            if (len == s->block || room == 0u)
                break;
            uint8_t *buf = malloc(pcm_block);
            uint32_t f = decode_block(s, gptr(src + used), len, buf);
            int fits = f * fb <= room;
            if (fits)
                memcpy(gptr(dst + made), buf, f * fb);
            free(buf);
            if (!fits)
                break;
            made += f * fb;
        }
        used += len;
    }
    WR32(hdr + 20u, used);
    WR32(hdr + 36u, made);
    WR32(hdr + 4u, RD32(hdr + 4u) | ACMSTREAMHEADER_STATUSF_DONE);
    if (trace_acm())
        rt_log("acmStreamConvert(%X, flags %X): %u/%u bytes -> %u/%u bytes", ARG(0), ARG(2), used, slen, made, dlen);
    stdcall_ret(c, MMSYSERR_NOERROR, 3);
}

/* ---- the driver ----------------------------------------------------------------- */

SHIM(msacm32, acmGetVersion) { stdcall_ret(c, 0x04000000u, 0); }

/* acmDriverEnum(callback, instance, flags): the one driver, MS-ADPCM. The
 * callback is BOOL callback(hadid, instance, fdwSupport). */
SHIM(msacm32, acmDriverEnum)
{
    uint32_t args[3] = { DRIVER_ID, ARG(1), 0x00000001u };   /* ACMDRIVERDETAILS_SUPPORTF_CODEC */
    guest_call(c, ARG(0), 3, args);
    stdcall_ret(c, MMSYSERR_NOERROR, 3);
}

static void put_str(uint32_t at, uint32_t size, const char *s)
{
    memset(gptr(at), 0, size);
    strncpy((char *)gptr(at), s, size - 1u);
}

/* acmDriverDetailsA(hadid, &ACMDRIVERDETAILSA, 0) */
SHIM(msacm32, acmDriverDetailsA)
{
    uint32_t id = ARG(0), d = ARG(1);
    if (id != DRIVER_ID && id != DRIVER_HANDLE) {
        stdcall_ret(c, MMSYSERR_INVALHANDLE, 3);
        return;
    }
    uint32_t size = RD32(d);
    if (size < 0x398u) {
        stdcall_ret(c, MMSYSERR_INVALPARAM, 3);
        return;
    }
    memset(gptr(d + 4u), 0, 0x398u - 4u);
    WR32(d + 4u, 0x63647561u);   /* fccType "audc" */
    WR16(d + 12u, 1u);           /* wMid: Microsoft */
    WR16(d + 14u, 33u);          /* wPid: MM_MSFT_ACM_MSADPCM */
    WR32(d + 16u, 0x04000000u);
    WR32(d + 20u, 0x04000000u);
    WR32(d + 24u, 0x00000001u);  /* fdwSupport: codec */
    WR32(d + 28u, 2u);           /* format tags: PCM, ADPCM */
    put_str(d + 40u, 32u, "MS-ADPCM");
    put_str(d + 72u, 128u, "Microsoft ADPCM CODEC");
    stdcall_ret(c, MMSYSERR_NOERROR, 3);
}

/* acmDriverOpen(&had, hadid, 0) */
SHIM(msacm32, acmDriverOpen)
{
    if (ARG(1) != DRIVER_ID) {
        stdcall_ret(c, MMSYSERR_INVALHANDLE, 3);
        return;
    }
    WR32(ARG(0), DRIVER_HANDLE);
    rt_log("acmDriverOpen: MS-ADPCM");
    stdcall_ret(c, MMSYSERR_NOERROR, 3);
}

SHIM(msacm32, acmDriverClose) { stdcall_ret(c, MMSYSERR_NOERROR, 2); }
SHIM(msacm32, acmDriverPriority) { stdcall_ret(c, MMSYSERR_NOERROR, 3); }

/* acmMetrics(hao, metric, &value): ACM_METRIC_DRIVER_SUPPORT (0x65) is the one
 * the game asks; the others answer "not supported". */
SHIM(msacm32, acmMetrics)
{
    uint32_t metric = ARG(1);
    if (metric == 0x65u) {
        WR32(ARG(2), 0x00000001u);   /* codec, enabled */
        stdcall_ret(c, MMSYSERR_NOERROR, 3);
        return;
    }
    rt_log("acmMetrics(%X, %u): not supported", ARG(0), metric);
    stdcall_ret(c, MMSYSERR_NOTSUPPORTED, 3);
}

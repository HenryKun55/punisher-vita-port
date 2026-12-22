/* winmm.dll: the buffered RIFF reader (mmio*) on host files.
 *
 * The game reads its sounds the DirectX SDK way (CWaveFile, 0x53D310): it opens
 * a .vpp archive by name with MMIO_READ | MMIO_ALLOCBUF, seeks to the entry,
 * descends RIFF/WAVE, "fmt " and "data", and reads the samples either with
 * mmioRead or straight from the I/O buffer (mmioGetInfo / mmioAdvance /
 * mmioSetInfo). Only reading is implemented; writing answers an error.
 *
 * The handle keeps a window of the file in a guest buffer: buf_off is the file
 * offset of its first byte, buf_len the bytes valid in it, next the read
 * position inside it. The file position the game sees is buf_off + next.
 */
#include "shim.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MMIOERR_CANNOTREAD 261u
#define MMIOERR_CANNOTSEEK 263u
#define MMIOERR_CHUNKNOTFOUND 265u
#define MMIOERR_UNBUFFERED 266u
#define MMSYSERR_INVALHANDLE 5u

#define MMIO_RWMODE 0x3u
#define MMIO_FINDCHUNK 0x10u
#define MMIO_FINDRIFF 0x20u
#define MMIO_FINDLIST 0x40u

#define FCC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
#define FCC_RIFF FCC('R', 'I', 'F', 'F')
#define FCC_LIST FCC('L', 'I', 'S', 'T')

#define MAX_MMIO 64
#define DEFAULT_BUFFER 8192u

typedef struct Mmio {
    FILE *f;
    uint32_t size;       /* file size */
    uint32_t buf, cap;   /* guest I/O buffer and its size */
    uint32_t buf_off, buf_len, next;
} Mmio;

static Mmio *handles[MAX_MMIO];
static pthread_mutex_t mmio_lock = PTHREAD_MUTEX_INITIALIZER;

/* Handles are 0x4D10 + slot: never 0, never a guest pointer. */
#define HANDLE_BASE 0x4D10u

static Mmio *mmio_of(uint32_t h)
{
    uint32_t i = h - HANDLE_BASE;
    return i < MAX_MMIO ? handles[i] : NULL;
}

static int trace_mmio(void)
{
    static int t = -1;
    if (t < 0)
        t = getenv("PUN_TRACE_MMIO") != NULL;
    return t;
}

static uint32_t mmio_tell(const Mmio *m) { return m->buf_off + m->next; }

/* Drop the buffer window and put the read position at `pos`. */
static void mmio_moveto(Mmio *m, uint32_t pos)
{
    m->buf_off = pos;
    m->buf_len = 0;
    m->next = 0;
}

/* Read `n` bytes at the current position into host memory; returns the count. */
static uint32_t mmio_read_host(Mmio *m, void *dst, uint32_t n)
{
    uint8_t *d = dst;
    uint32_t got = 0;
    /* What the buffer still holds first, then the file. */
    if (m->next < m->buf_len) {
        uint32_t k = m->buf_len - m->next;
        if (k > n)
            k = n;
        memcpy(d, gptr(m->buf + m->next), k);
        m->next += k;
        got = k;
    }
    if (got < n) {
        uint32_t pos = mmio_tell(m), k = 0;
        if (fseek(m->f, (long)pos, SEEK_SET) == 0)
            k = (uint32_t)fread(d + got, 1, n - got, m->f);
        mmio_moveto(m, pos + k);
        got += k;
    }
    return got;
}

/* mmioOpenA(name, &MMIOINFO or NULL, flags) */
SHIM(winmm, mmioOpenA)
{
    const char *name = ARG(0) ? gstr(ARG(0)) : "";
    uint32_t info = ARG(1), flags = ARG(2);
    if ((flags & MMIO_RWMODE) != 0 || (info && RD32(info + 4u))) {
        /* writing, or a custom I/O procedure (memory files): not used by the game */
        rt_log("mmioOpenA(%s, flags %08X, ioproc %08X): only plain reading is supported", name, flags,
               info ? RD32(info + 4u) : 0u);
        if (info)
            WR32(info + 12u, MMIOERR_CANNOTREAD);
        stdcall_ret(c, 0, 3);
        return;
    }
    char path[1100];
    win_path_to_host(name, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) {
        rt_log("mmioOpenA(%s): cannot open %s", name, path);
        if (info)
            WR32(info + 12u, 257u);   /* MMIOERR_FILENOTFOUND */
        stdcall_ret(c, 0, 3);
        return;
    }
    Mmio *m = calloc(1, sizeof(*m));
    m->f = f;
    fseek(f, 0, SEEK_END);
    m->size = (uint32_t)ftell(f);
    m->cap = info && RD32(info + 20u) ? RD32(info + 20u) : DEFAULT_BUFFER;
    m->buf = heap_alloc(m->cap);
    uint32_t h = 0;
    pthread_mutex_lock(&mmio_lock);
    for (uint32_t i = 0; i < MAX_MMIO; i++)
        if (!handles[i]) {
            handles[i] = m;
            h = HANDLE_BASE + i;
            break;
        }
    pthread_mutex_unlock(&mmio_lock);
    if (!h) {
        rt_log("mmioOpenA(%s): more than %d files open", name, MAX_MMIO);
        fclose(f);
        heap_free(m->buf);
        free(m);
        stdcall_ret(c, 0, 3);
        return;
    }
    static int opens;
    if (trace_mmio() || ++opens <= 8)
        rt_log("mmioOpenA(%s) -> %X (%u bytes)", name, h, m->size);
    stdcall_ret(c, h, 3);
}

SHIM(winmm, mmioClose)
{
    uint32_t h = ARG(0);
    pthread_mutex_lock(&mmio_lock);
    Mmio *m = mmio_of(h);
    if (m)
        handles[h - HANDLE_BASE] = NULL;
    pthread_mutex_unlock(&mmio_lock);
    if (!m) {
        stdcall_ret(c, MMSYSERR_INVALHANDLE, 2);
        return;
    }
    fclose(m->f);
    heap_free(m->buf);
    free(m);
    stdcall_ret(c, 0, 2);
}

/* mmioRead(h, buffer, count): bytes read, 0 at the end, -1 on error. */
SHIM(winmm, mmioRead)
{
    Mmio *m = mmio_of(ARG(0));
    int32_t n = (int32_t)ARG(2);
    if (!m || n < 0) {
        stdcall_ret(c, 0xFFFFFFFFu, 3);
        return;
    }
    uint32_t got = mmio_read_host(m, gptr(ARG(1)), (uint32_t)n);
    stdcall_ret(c, got, 3);
}

/* mmioSeek(h, offset, origin): the new position, -1 on error. */
SHIM(winmm, mmioSeek)
{
    Mmio *m = mmio_of(ARG(0));
    int32_t off = (int32_t)ARG(1);
    uint32_t origin = ARG(2);
    if (!m || origin > 2u) {
        stdcall_ret(c, 0xFFFFFFFFu, 3);
        return;
    }
    int64_t base = origin == 0 ? 0 : origin == 1 ? (int64_t)mmio_tell(m) : (int64_t)m->size;
    int64_t pos = base + off;
    if (pos < 0) {
        stdcall_ret(c, 0xFFFFFFFFu, 3);
        return;
    }
    /* Inside the current window: keep the buffer. */
    if ((uint64_t)pos >= m->buf_off && (uint64_t)pos <= (uint64_t)m->buf_off + m->buf_len)
        m->next = (uint32_t)pos - m->buf_off;
    else
        mmio_moveto(m, (uint32_t)pos);
    stdcall_ret(c, (uint32_t)pos, 3);
}

/* MMCKINFO: ckid +0, cksize +4, fccType +8, dwDataOffset +12, dwFlags +16. */

/* mmioDescend(h, &ck, &parent or NULL, flags) */
SHIM(winmm, mmioDescend)
{
    Mmio *m = mmio_of(ARG(0));
    uint32_t ck = ARG(1), parent = ARG(2), flags = ARG(3);
    if (!m || !ck) {
        stdcall_ret(c, MMSYSERR_INVALHANDLE, 4);
        return;
    }
    uint32_t want_id = RD32(ck), want_type = RD32(ck + 8u);
    uint32_t end = m->size;
    if (parent) {
        uint64_t e = (uint64_t)RD32(parent + 12u) + RD32(parent + 4u);
        if (e < end)
            end = (uint32_t)e;
    }
    for (;;) {
        uint32_t at = mmio_tell(m);
        uint32_t hdr[3];
        if (at + 8u > end || mmio_read_host(m, hdr, 8) != 8u)
            break;
        uint32_t id = hdr[0], size = hdr[1], type = 0;
        int container = id == FCC_RIFF || id == FCC_LIST;
        if (container && mmio_read_host(m, &hdr[2], 4) == 4u)
            type = hdr[2];
        int match;
        if (flags & MMIO_FINDCHUNK)
            match = id == want_id;
        else if (flags & MMIO_FINDRIFF)
            match = id == FCC_RIFF && type == want_type;
        else if (flags & MMIO_FINDLIST)
            match = id == FCC_LIST && type == want_type;
        else
            match = 1;
        if (match) {
            WR32(ck, id);
            WR32(ck + 4u, size);
            WR32(ck + 8u, type);
            WR32(ck + 12u, at + 8u);
            WR32(ck + 16u, 0);
            if (trace_mmio())
                rt_log("mmioDescend(%X): %.4s %.4s at %u, %u bytes", ARG(0), (const char *)&id,
                       container ? (const char *)&type : "    ", at, size);
            stdcall_ret(c, 0, 4);
            return;
        }
        uint64_t skip = (uint64_t)at + 8u + size + (size & 1u);
        if (skip > end)
            break;
        mmio_moveto(m, (uint32_t)skip);
    }
    if (trace_mmio())
        rt_log("mmioDescend(%X, %.4s): not found", ARG(0), (const char *)&want_id);
    stdcall_ret(c, MMIOERR_CHUNKNOTFOUND, 4);
}

/* mmioAscend(h, &ck, flags): to the end of the chunk, past its pad byte. */
SHIM(winmm, mmioAscend)
{
    Mmio *m = mmio_of(ARG(0));
    uint32_t ck = ARG(1);
    if (!m || !ck) {
        stdcall_ret(c, MMSYSERR_INVALHANDLE, 3);
        return;
    }
    uint32_t size = RD32(ck + 4u);
    uint64_t pos = (uint64_t)RD32(ck + 12u) + size + (size & 1u);
    mmio_moveto(m, pos > m->size ? m->size : (uint32_t)pos);
    stdcall_ret(c, 0, 3);
}

/* MMIOINFO (72 bytes): dwFlags +0, fccIOProc +4, pIOProc +8, wErrorRet +12,
 * htask +16, cchBuffer +20, pchBuffer +24, pchNext +28, pchEndRead +32,
 * pchEndWrite +36, lBufOffset +40, lDiskOffset +44, adwInfo +48, reserved +60,
 * hmmio +68. */
static void info_write(uint32_t info, uint32_t h, const Mmio *m)
{
    memset(gptr(info), 0, 72);
    WR32(info + 20u, m->cap);
    WR32(info + 24u, m->buf);
    WR32(info + 28u, m->buf + m->next);
    WR32(info + 32u, m->buf + m->buf_len);
    WR32(info + 36u, m->buf + m->cap);
    WR32(info + 40u, m->buf_off);
    WR32(info + 44u, m->buf_off + m->buf_len);
    WR32(info + 68u, h);
}

/* Take back the read position the game advanced through pchNext. */
static void info_read(uint32_t info, Mmio *m)
{
    uint32_t next = RD32(info + 28u);
    if (next >= m->buf && next <= m->buf + m->buf_len)
        m->next = next - m->buf;
}

SHIM(winmm, mmioGetInfo)
{
    Mmio *m = mmio_of(ARG(0));
    if (!m) {
        stdcall_ret(c, MMSYSERR_INVALHANDLE, 3);
        return;
    }
    info_write(ARG(1), ARG(0), m);
    stdcall_ret(c, 0, 3);
}

SHIM(winmm, mmioSetInfo)
{
    Mmio *m = mmio_of(ARG(0));
    if (!m) {
        stdcall_ret(c, MMSYSERR_INVALHANDLE, 3);
        return;
    }
    info_read(ARG(1), m);
    stdcall_ret(c, 0, 3);
}

/* mmioAdvance(h, &info, MMIO_READ): refill the buffer from the read position. At
 * the end of the file the buffer comes back empty (pchNext == pchEndRead). */
SHIM(winmm, mmioAdvance)
{
    Mmio *m = mmio_of(ARG(0));
    uint32_t info = ARG(1);
    if (!m) {
        stdcall_ret(c, MMSYSERR_INVALHANDLE, 3);
        return;
    }
    if (ARG(2) != 0u) {   /* MMIO_WRITE */
        stdcall_ret(c, MMIOERR_CANNOTREAD, 3);
        return;
    }
    if (info)
        info_read(info, m);
    uint32_t pos = mmio_tell(m);
    mmio_moveto(m, pos);
    if (fseek(m->f, (long)pos, SEEK_SET) != 0) {
        stdcall_ret(c, MMIOERR_CANNOTSEEK, 3);
        return;
    }
    m->buf_len = (uint32_t)fread(gptr(m->buf), 1, m->cap, m->f);
    if (info)
        info_write(info, ARG(0), m);
    stdcall_ret(c, 0, 3);
}

/* Native versions of the game's inflate wrappers (zlib 1.1, statically linked in
 * the game). The packed files are read in 16 KiB pieces by f_0049F1D0, the one
 * caller, through one z_stream at 0x00BC606C:
 *
 *   0x00527B70  inflateInit_ of the stream (its own zalloc/zfree on a pool)
 *   0x00527B00  (out, out_size, &produced, in, in_size, &consumed): inflate with
 *               Z_SYNC_FLUSH, total_in/total_out zeroed first; returns produced
 *   0x00527B60  inflateEnd
 *
 * In the first mission the game keeps reading such files: the recompiled inflate
 * was ~9 ms a frame of the game thread at 240 MHz. These run the host's zlib on a
 * host z_stream instead (inflating is deterministic: the same bytes come out). The
 * guest's stream and its pool are left as they were: nothing else reads them.
 * The pieces may end a byte apart from the game's (zlib 1.1 holds a byte back on
 * some flushes): the caller only appends them, so the file comes out the same.
 *
 * punisher.cfg native_check=1 (PUN_NATIVE_CHECK=1): the game's own inflate runs,
 * the host one runs on the same input into a buffer of its own, and each file's
 * whole output is compared; counts in the log. */

#include "recomp.h"
#include "runtime.h"

#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define STRM 0x00BC606Cu

static z_stream hz;
static int hz_open;

/* check mode: each file's whole output from both sides (the pieces may end a
 * byte apart: zlib 1.1 holds a byte back on some flushes that the host's gives
 * out at once), compared when the file ends. */
typedef struct {
    uint8_t *p;
    uint32_t n, cap;
} Bytes;
static Bytes host_bytes, game_bytes;
static uint8_t *chk_out;
static uint32_t chk_cap, chk_pending, chk_out_addr, chk_pa;
static uint32_t chk_files, chk_bad;
static uint64_t chk_total;

static void bytes_add(Bytes *b, const uint8_t *p, uint32_t n)
{
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2u;
        b->p = realloc(b->p, b->cap);
    }
    memcpy(b->p + b->n, p, n);
    b->n += n;
}

static void check_pending(void)
{
    if (!chk_pending)
        return;
    chk_pending = 0;
    bytes_add(&game_bytes, g_mem + chk_out_addr, RD32(chk_pa));
}

static void check_file(void)
{
    check_pending();
    if (!host_bytes.n && !game_bytes.n)
        return;
    chk_files++;
    chk_total += game_bytes.n;
    if (host_bytes.n != game_bytes.n || memcmp(host_bytes.p, game_bytes.p, game_bytes.n)) {
        if (chk_bad++ < 10)
            rt_log("native zlib: file %u differs: %u bytes out of the host's, %u of the game's", chk_files,
                   host_bytes.n, game_bytes.n);
    }
    if (chk_files % 100u == 1u)
        rt_log("native zlib: %u files checked (%llu KiB), %u differ", chk_files,
               (unsigned long long)(chk_total >> 10), chk_bad);
    host_bytes.n = game_bytes.n = 0;
}

static void host_init(void)
{
    if (hz_open)
        inflateEnd(&hz);
    memset(&hz, 0, sizeof(hz));
    hz_open = inflateInit(&hz) == Z_OK;
    if (!hz_open)
        rt_log("native zlib: inflateInit failed");
}

static void host_end(void)
{
    if (hz_open)
        inflateEnd(&hz);
    hz_open = 0;
}

/* 0x00527B70: inflateInit of the stream (cdecl, no arguments). */
int rt_native_inflate_init(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx;
    (void)eax;
    if (!rt_native_on())
        return 0;
    if (rt_native_check())
        check_file();
    host_init();
    if (rt_native_check())
        return 0;   /* the game's own stream too */
    c->r[1] = 0;
    c->r[2] = 0;
    *ret = ((uint64_t)(esp + 4u) << 32) | 0u;   /* (Z_OK) */
    return 1;
}

/* 0x00527B60: inflateEnd of the stream (cdecl). */
int rt_native_inflate_end(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx;
    (void)eax;
    if (!rt_native_on())
        return 0;
    host_end();
    if (rt_native_check()) {
        check_file();
        return 0;
    }
    c->r[1] = 0;
    c->r[2] = 0;
    *ret = ((uint64_t)(esp + 4u) << 32) | 0u;
    return 1;
}

/* 0x00527B00: one inflate step (cdecl). */
int rt_native_inflate_step(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx;
    (void)eax;
    if (!rt_native_on())
        return 0;
    check_pending();
    if (!hz_open)
        return 0;   /* (not initialized here: the game's own) */
    const uint32_t out = RD32(esp + 4u), out_size = RD32(esp + 8u), pa = RD32(esp + 12u);
    const uint32_t in = RD32(esp + 16u), in_size = RD32(esp + 20u), ca = RD32(esp + 24u);
    const int check = rt_native_check();
    uint8_t *dst = g_mem + out;
    if (check) {
        if (chk_cap < out_size) {
            free(chk_out);
            chk_cap = out_size;
            chk_out = malloc(chk_cap ? chk_cap : 1u);
        }
        dst = chk_out;
    }
    hz.next_in = g_mem + in;
    hz.avail_in = in_size;
    hz.total_in = 0;
    hz.next_out = dst;
    hz.avail_out = out_size;
    hz.total_out = 0;
    inflate(&hz, Z_SYNC_FLUSH);
    const uint32_t produced = (uint32_t)hz.total_out, consumed = (uint32_t)hz.total_in;
    if (check) {
        bytes_add(&host_bytes, chk_out, produced);
        chk_pending = 1;   /* the game's own inflate runs; its output is taken at the next call */
        chk_out_addr = out;
        chk_pa = pa;
        return 0;
    }
    RT_REPORT_WRITE(out, produced);
    WR32(pa, produced);
    WR32(ca, consumed);
    c->r[1] = ca;         /* ecx, edx as the wrapper leaves them */
    c->r[2] = consumed;
    *ret = ((uint64_t)(esp + 4u) << 32) | produced;
    return 1;
}

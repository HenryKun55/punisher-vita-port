/* Native versions of the two string scans that dominate the game's text parsers while
 * a level loads (tables, scripts: tens of thousands of calls):
 *
 *   0x005DAD60  strstr(haystack, needle), the C runtime's (cdecl). Both strings are
 *               NUL-terminated guest memory; the answer is standard strstr's.
 *   0x00526170  the parser's "is this position inside a comment?" (thiscall, ecx = the
 *               parser, [ecx+4] its read pointer, one argument: the position, ret 4).
 *               It walks the bytes from the read pointer to the position byte by byte
 *               with a three-state machine ('//' to the CR, '/' '*' to '*' '/'), once
 *               more from the start for every question: the recompiled loop was ~170 ms
 *               of a 3.5 s load. Only '/', CR and '*' change the state, so the walk jumps
 *               from one of those to the next with memchr; the states, the answer and the
 *               registers it leaves (eax = the position with al replaced, ecx, edx) are
 *               the same as the original's (see tools/test/native_text_test.c, which runs
 *               this code against a byte-for-byte copy of the original loop).
 *
 * rt_native_text_off (punisher.cfg native_text=0 / PUN_NATIVE_TEXT=0): the guest code runs. */
#include "recomp.h"
#include "runtime.h"
#include "native_text.h"

#include <string.h>

/* The comment state after the bytes [p, end) from state 0; the original's loop. */
uint32_t pun_comment_state(const uint8_t *p, const uint8_t *end)
{
    uint32_t st = 0;
    while (p != end) {
        const uint8_t *q;
        if (st == 0) {
            q = memchr(p, '/', (size_t)(end - p));
            if (!q)
                return st;
            if (q[1] == '/')
                st = 1;
            if (q[1] == '*')
                st = 2;
            p = q + 1;
        } else if (st == 1) {
            q = memchr(p, 0x0D, (size_t)(end - p));
            if (!q)
                return st;
            st = 0;
            p = q + 1;
        } else {
            q = memchr(p, '*', (size_t)(end - p));
            if (!q)
                return st;
            if (q[1] == '/')
                st = 0;
            p = q + 1;
        }
    }
    return st;
}

/* strstr: the needle's first byte found with strchr (word at a time in newlib), the rest compared.
 * newlib's own strstr (two-way, set up on every call) cost 164 ms of a 5 s load against the
 * recompiled loop's 194. A haystack shorter than the needle: memcmp stops at the NUL, which
 * differs from the needle's byte there. */
const char *pun_strstr(const char *h, const char *n)
{
    const char c = n[0];
    if (!c)
        return h;
    const size_t m = strlen(n + 1);
    const char *p = h;
    while ((p = strchr(p, c)) != NULL) {
        if (m == 0 || memcmp(p + 1, n + 1, m) == 0)
            return p;
        p++;
    }
    return NULL;
}

/* 0x00526170 */
int rt_native_comment_state(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)eax;
    if (!rt_native_on())
        return 0;
    const uint32_t cur = RD32(ecx + 4u), tgt = RD32(esp + 4u);
    uint32_t st = 0;
    if (cur != tgt)
        st = pun_comment_state(g_mem + cur, g_mem + tgt);
    c->r[1] = cur != tgt ? 0u : ecx;
    c->r[2] = st;
    *ret = ((uint64_t)(esp + 8u) << 32) | ((tgt & ~0xFFu) | (st ? 1u : 0u));
    return 1;
}

/* 0x005DAD60 */
int rt_native_strstr(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)c;
    (void)ecx;
    (void)eax;
    if (!rt_native_on())
        return 0;
    const uint32_t s = RD32(esp + 4u), n = RD32(esp + 8u);
    const char *r = pun_strstr((const char *)(g_mem + s), (const char *)(g_mem + n));
    *ret = ((uint64_t)(esp + 4u) << 32) | (r ? (uint32_t)((const uint8_t *)r - g_mem) : 0u);
    return 1;
}

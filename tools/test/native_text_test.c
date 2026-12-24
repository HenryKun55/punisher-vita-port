/* Host test of runtime/src/native_text.c's comment scan against a byte-for-byte copy of the
 * game's loop (f_00526170's machine code, instruction by instruction), on random buffers full of
 * '/', '*' and CR, and of strstr against a reference search.
 *   cc -O2 -I runtime/include -o /tmp/native_text_test tools/test/native_text_test.c runtime/src/native_text.c
 * (the test supplies the few runtime symbols native_text.c needs). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the original: eax = read pointer, esi = position, edx = state (0 none, 1 line, 2 block) */
static uint32_t original(const uint8_t *eax, const uint8_t *esi)
{
    uint32_t edx = 0;
    if (eax == esi)
        return 0;
    do {
        uint32_t ecx = edx;
        if (ecx == 0) {
            if (*eax == 0x2f) {
                uint8_t cl = eax[1];
                if (cl == 0x2f)
                    edx = 1;
                if (cl == 0x2a)
                    edx = 2;
            }
        } else if (ecx == 1) {
            if (*eax == 0x0d)
                edx = 0;
        } else {
            if (*eax == 0x2a && eax[1] == 0x2f)
                edx = 0;
        }
        eax++;
    } while (eax != esi);
    return edx;
}

uint32_t pun_comment_state(const uint8_t *p, const uint8_t *end);
const char *pun_strstr(const char *h, const char *n);
uint8_t *g_mem;
int rt_native_on(void) { return 1; }
int rt_native_check(void) { return 0; }

int main(void)
{
    static uint8_t buf[4096];
    const uint8_t alpha[] = {'/', '/', '*', '*', 0x0d, 0x0d, 'a', 'b', ' ', '\n'};
    unsigned long bad = 0, n = 0;
    srand(12345);
    for (int iter = 0; iter < 200000; iter++) {
        int len = 1 + rand() % 200;
        for (int i = 0; i <= len + 1; i++)
            buf[i] = alpha[rand() % sizeof(alpha)];
        int a = rand() % len, b = a + rand() % (len - a + 1);
        uint32_t want = original(buf + a, buf + b), got = b == a ? 0 : pun_comment_state(buf + a, buf + b);
        n++;
        if (want != got) {
            if (bad++ < 5)
                printf("MISMATCH iter %d [%d,%d): original %u, native %u\n", iter, a, b, want, got);
        }
    }
    printf("comment state: %lu cases, %lu mismatches\n", n, bad);
    unsigned long sbad = 0, sn = 0;
    const char sa[] = {'a', 'b', 'a', 'b', 'c', '/', '*'};
    for (int iter = 0; iter < 300000; iter++) {
        int hl = rand() % 60, nl = 1 + rand() % 5;
        static char h[80], nd[8];
        for (int i = 0; i < hl; i++)
            h[i] = sa[rand() % sizeof(sa)];
        h[hl] = 0;
        for (int i = 0; i < nl; i++)
            nd[i] = sa[rand() % sizeof(sa)];
        nd[nl] = 0;
        if (rand() % 20 == 0)
            nd[0] = 0;
        sn++;
        if (pun_strstr(h, nd) != strstr(h, nd)) {
            if (sbad++ < 5)
                printf("STRSTR MISMATCH '%s' in '%s'\n", nd, h);
        }
    }
    printf("strstr: %lu cases, %lu mismatches\n", sn, sbad);
    bad += sbad;
    return bad != 0;
}

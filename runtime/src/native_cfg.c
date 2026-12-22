/* Switches of the hand-written natives (runtime/src/native_*.c), read once.
 *
 *   native=0        (punisher.cfg on the Vita, PUN_NATIVE=0 on the desktop): every
 *                   native declines and the recompiled code runs.
 *   native_check=1  (PUN_NATIVE_CHECK=1): natives that support it compute their
 *                   result aside, let the recompiled code run and compare.
 *   native_simd=0   (PUN_NATIVE_SIMD=0): natives with a NEON path use their scalar one.
 *   native_static=0 (PUN_NATIVE_STATIC=0): the static meshes' strips of 0x0051C2D0 are drawn
 *                   one by one again (native_strips.c, to compare). */
#include "runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int st_on = -1, st_check, st_simd = 1, st_static = 1;

static void native_cfg_init(void)
{
    st_on = 1;
    st_check = 0;
#if defined(__vita__)
    FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
    if (f) {
        char buf[128];
        while (fgets(buf, sizeof(buf), f)) {
            if (!strncmp(buf, "native=0", 8))
                st_on = 0;
            if (!strncmp(buf, "native_check=1", 14))
                st_check = 1;
            if (!strncmp(buf, "native_simd=0", 13))
                st_simd = 0;
            if (!strncmp(buf, "native_static=0", 15))
                st_static = 0;
        }
        fclose(f);
    }
#else
    const char *e = getenv("PUN_NATIVE"), *k = getenv("PUN_NATIVE_CHECK");
    st_on = !(e && e[0] == '0');
    st_check = k && k[0] == '1';
    const char *v = getenv("PUN_NATIVE_SIMD");
    st_simd = !(v && v[0] == '0');
    const char *w = getenv("PUN_NATIVE_STATIC");
    st_static = !(w && w[0] == '0');
#endif
    rt_log("natives: %s%s%s", st_on ? "on" : "off (native=0)", st_on && st_check ? ", checked against the recompiled code" : "",
           st_on && !st_simd ? ", scalar (native_simd=0)" : "");
}

int rt_native_on(void)
{
    if (st_on < 0)
        native_cfg_init();
    return st_on;
}

int rt_native_simd(void)
{
    if (st_on < 0)
        native_cfg_init();
    return st_simd;
}

int rt_native_static(void)
{
    if (st_on < 0)
        native_cfg_init();
    return st_on && st_static;
}

int rt_native_check(void)
{
    if (st_on < 0)
        native_cfg_init();
    return st_on && st_check;
}

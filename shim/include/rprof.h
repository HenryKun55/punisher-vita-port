/* Where the render thread's time goes (console logs): a few accumulators per
 * phase of a draw and a table of time per recorded command, logged every 10 s
 * ("rprof:" lines) by the render thread. rprof=1 in punisher.cfg turns it on
 * (off by default: the cost is two clock reads per phase and per command, ~13000 a frame). */
#ifndef PUN_RPROF_H
#define PUN_RPROF_H

#include <stdint.h>
#if defined(__vita__)
#include <psp2/kernel/processmgr.h>
#else
#include <time.h>
#endif

enum { RP_BKDRAW, RP_STATES, RP_STAGES, RP_XFORM, RP_GLDRAW, RP_N };

extern int rp_on;
extern uint64_t rp_us[RP_N], rp_cnt[RP_N], rp_slow_cnt[RP_N], rp_slow_us[RP_N];

static inline uint64_t rp_now_always(void)
{
#if defined(__vita__)
    return sceKernelGetProcessTimeWide();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000ull + (uint64_t)t.tv_nsec / 1000ull;
#endif
}

static inline uint64_t rp_now(void)
{
    if (!rp_on)
        return 0;
#if defined(__vita__)
    return sceKernelGetProcessTimeWide();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000ull + (uint64_t)t.tv_nsec / 1000ull;
#endif
}

/* Adds the time since t0 (from rp_now) to a phase; a call over 300 us counts as slow. */
static inline void rp_add(int ph, uint64_t t0)
{
    if (!rp_on)
        return;
    const uint64_t d = rp_now() - t0;
    rp_us[ph] += d;
    rp_cnt[ph]++;
    if (d >= 300u) {
        rp_slow_cnt[ph]++;
        rp_slow_us[ph] += d;
    }
}

#endif

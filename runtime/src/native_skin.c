/* Native version of the CPU skinning of 0x0051C6F0 (the loop between its vertex
 * buffer Lock and Unlock, 0x0051C713..0x0051C8E0) and of the vector x 4x4 matrix
 * product it calls per bone (0x005A3454). Together about 70% of the game code's
 * own time in the first mission on the Mac (docs/PERF.md).
 *
 * 0x0051C6F0(mesh): Lock(mesh+0x20 vertex buffer, 0, mesh+0x38 bytes, &dst, 0), then
 *   for every group g < word mesh+0x14 (groups at mesh+0x10, 12 bytes: first, count),
 *     influence = mesh+0x18 + 8 g (dword bone count n, then n bone bytes)
 *     for every i in [first, first + count):
 *       off = 44 * (int16) remap[i]   (remap at mesh+0x44)
 *       p = src(mesh+0x40) + off: position x y z, then n - 1 weights (the last is
 *         1 - the sum of the others)
 *       acc = 0; for b < n: o = (x y z 1) * bone matrix (0x0093D120 + 64 bone)
 *                            acc += o * weight
 *       dst + off: acc.xyz (0 0 0 when n <= 0)
 *   then Unlock.
 * 0x005A3454(out, in, m) (stdcall, 3 arguments, returns out):
 *   out[j] = ((in0 m[j] + in1 m[4 + j]) + in2 m[8 + j]) + in3 m[12 + j]
 *
 * Single precision in the guest's order: the game runs the x87 at 24 bits (Direct3D
 * sets it), so this is what the PC computes; the recompiled code keeps doubles, so
 * the two differ in the last bits of some results (counted as roundings by the
 * checks). NEON (Vita and arm64) does the four columns at once: vmla/vmul are not
 * fused, so it rounds as the scalar code does (denormals flush to zero on the Vita).
 *
 * The loop's frame locals are dead after it, so only the output positions are
 * written; the block's continuation (0x0051C8E0) needs only esi (the mesh) and esp,
 * which the native code leaves as they are.
 *
 * Checks: native_check=1 (PUN_NATIVE_CHECK=1) computes the skinning into a copy of
 * the locked range, lets the recompiled loop run and compares the two at the
 * continuation (rt_block_skin_end); 0x005A3454 is checked by the difftest build. */
#include "recomp.h"
#include "runtime.h"
#include "nstat.h"

#include <math.h>
#include <stdatomic.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__vita__)
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#else
#include <pthread.h>
#include <sched.h>
#endif
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define SKIN_NEON 1
#endif

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif

#define BONES 0x0093D120u

static inline float ldf(const uint8_t *p)
{
    float v;
    memcpy(&v, p, 4);
    return v;
}

static inline void stf(uint8_t *p, float v) { memcpy(p, &v, 4); }

#if defined(SKIN_NEON)
/* acc + v * s, the product rounded before the sum: vmla on ARMv7 (the Vita) is
 * not fused; on AArch64 arm_neon.h's vmla is a plain expression that clang may
 * fuse (its header is outside this file's FP_CONTRACT OFF), so it is spelled out. */
static inline float32x4_t mla_n(float32x4_t acc, float32x4_t v, float s)
{
#if defined(__aarch64__)
    return vaddq_f32(acc, vmulq_n_f32(v, s));
#else
    return vmlaq_n_f32(acc, v, s);
#endif
}

/* One bone's transform of the position (x y) (z .): ((r0 x + r1 y) + r2 z) + r3,
 * rows from m. */
static inline __attribute__((always_inline)) float32x4_t bone_xf(float32x4_t r0, float32x4_t r1, float32x4_t r2,
                                                                  float32x4_t r3, float32x2_t xy, float32x2_t zw)
{
#if defined(__aarch64__)
    float32x4_t o = vmulq_lane_f32(r0, xy, 0);
    o = vaddq_f32(o, vmulq_lane_f32(r1, xy, 1));
    o = vaddq_f32(o, vmulq_lane_f32(r2, zw, 0));
#else
    float32x4_t o = vmulq_lane_f32(r0, xy, 0);
    o = vmlaq_lane_f32(o, r1, xy, 1);
    o = vmlaq_lane_f32(o, r2, zw, 0);
#endif
    return vaddq_f32(o, r3);
}

/* The vertices first..end of a group through its NB bones (NEON). NB is a
 * constant once inlined: the bone loop unrolls. With 1 or 2 bones the rows stay in
 * registers; with 3 or 4 they are read from the bone palette for every vertex
 * (12 or 16 rows held over the loop were spilled to the stack by the compiler and
 * reloaded for every vertex anyway; the groups are the mesh's strips, ~3 to 5
 * vertices each). The position and the first weight come in one load (x y z w0),
 * the next two in another. The same roundings as the scalar code (mla_n): each
 * product rounded before its sum, acc = ((0 + o0 w0) + o1 w1) + ..., the weights'
 * sum in order and the last weight 1 - sum. Returns the new end of the bytes written. */
static inline __attribute__((always_inline)) int32_t skin_group_neon(const int NB, const uint8_t *bones, const uint8_t *in,
                                                                     const uint8_t *src, const uint8_t *remap, uint8_t *dst,
                                                                     int32_t first, int32_t end, int32_t hi)
{
    const int KEEP = NB <= 2;
    const float *mp[4];
    float32x4_t k0[4], k1[4], k2[4], k3[4];
#pragma GCC unroll 4
    for (int b = 0; b < NB; b++) {
        mp[b] = (const float *)(const void *)(bones + 64u * in[4 + b]);
        if (KEEP) {
            k0[b] = vld1q_f32(mp[b]);
            k1[b] = vld1q_f32(mp[b] + 4);
            k2[b] = vld1q_f32(mp[b] + 8);
            k3[b] = vld1q_f32(mp[b] + 12);
        }
    }
    for (int32_t i = first; i < end; i++) {
        int16_t rr;
        memcpy(&rr, remap + 2 * i, 2);
        const int32_t off = 44 * (int32_t)rr;
        if (off + 12 > hi)
            hi = off + 12;
        const float *s = (const float *)(const void *)(src + off);
        const float32x4_t p = vld1q_f32(s);   /* x y z w0 (vld1.32: element alignment) */
        const float32x2_t w12 = NB > 2 ? vld1_f32(s + 4) : vdup_n_f32(0.0f);
        const float32x2_t xy = vget_low_f32(p), zw = vget_high_f32(p);
        float32x4_t acc = vdupq_n_f32(0.0f);
        float sumw = 0.0f;
#pragma GCC unroll 4
        for (int b = 0; b < NB; b++) {
            const float32x4_t o =
                KEEP ? bone_xf(k0[b], k1[b], k2[b], k3[b], xy, zw)
                     : bone_xf(vld1q_f32(mp[b]), vld1q_f32(mp[b] + 4), vld1q_f32(mp[b] + 8), vld1q_f32(mp[b] + 12), xy, zw);
            float w;
            if (b == NB - 1) {
                w = 1.0f - sumw;
            } else {
                w = b == 0 ? vgetq_lane_f32(p, 3) : b == 1 ? vget_lane_f32(w12, 0) : vget_lane_f32(w12, 1);
                sumw = sumw + w;
            }
            acc = mla_n(acc, o, w);
        }
        float *d = (float *)(void *)(dst + off);
        vst1_f32(d, vget_low_f32(acc));   /* (vst1.32: element alignment) */
        vst1q_lane_f32(d + 2, acc, 2);
    }
    return hi;
}

#if defined(__arm__)
/* 3 or 4 bones on the Vita (ARMv7 NEON), a vertex at a time in assembly: GCC kept
 * the 12 or 16 row addresses on the stack and moved the weights through memory
 * (~70 instructions a vertex); here a bone is one vldmia of its matrix and four
 * operations. The same operations in the same order as skin_group_neon: o =
 * ((r0 x + r1 y) + r2 z) + r3 (vmul, vmla, vmla, vadd; vmla is not fused on
 * ARMv7), acc = ((0 + o0 w0) + o1 w1) + ..., the weights' sum in VFP (as the C
 * code's scalar float) in order, the last weight 1 - sum.
 * Registers: q0 = x y z w0, d2 = w1 w2, s6 = the sum, s7 = 1, q2 = acc, q3 = o,
 * q8-q11 = the bone's rows. */
#define SKIN_BONE(M) \
    "vldmia " M ", {d16-d23}\n\t" \
    "vmul.f32 q3, q8, d0[0]\n\t" \
    "vmla.f32 q3, q9, d0[1]\n\t" \
    "vmla.f32 q3, q10, d1[0]\n\t" \
    "vadd.f32 q3, q3, q11\n\t"
#define SKIN_CLOBBERS "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "d16", "d17", "d18", "d19", "d20", "d21", \
                      "d22", "d23", "memory"

static __attribute__((noinline)) int32_t skin_group_asm(int32_t nb, const uint8_t *bones, const uint8_t *in,
                                                        const uint8_t *src, const uint8_t *remap, uint8_t *dst,
                                                        int32_t first, int32_t end, int32_t hi)
{
    const float *m0 = (const float *)(const void *)(bones + 64u * in[4]);
    const float *m1 = (const float *)(const void *)(bones + 64u * in[5]);
    const float *m2 = (const float *)(const void *)(bones + 64u * in[6]);
    const float *m3 = (const float *)(const void *)(bones + 64u * in[nb == 4 ? 7 : 6]);
    for (int32_t i = first; i < end; i++) {
        int16_t rr;
        memcpy(&rr, remap + 2 * i, 2);
        const int32_t off = 44 * (int32_t)rr;
        if (off + 12 > hi)
            hi = off + 12;
        const uint8_t *sp = src + off;
        uint8_t *dp = dst + off;
        if (nb == 3) {
            __asm__("vld1.32 {d0-d1}, [%[s]]\n\t"
                    "vldr d2, [%[s], #16]\n\t"
                    SKIN_BONE("%[m0]")
                    "vmov.i32 q2, #0\n\t"
                    "vadd.f32 s6, s8, s3\n\t"
                    "vmla.f32 q2, q3, d1[1]\n\t"
                    SKIN_BONE("%[m1]")
                    "vadd.f32 s6, s6, s4\n\t"
                    "vmla.f32 q2, q3, d2[0]\n\t"
                    SKIN_BONE("%[m2]")
                    "vmov.f32 s7, #1.0\n\t"
                    "vsub.f32 s6, s7, s6\n\t"
                    "vmla.f32 q2, q3, d3[0]\n\t"
                    "vst1.32 {d4}, [%[d]]\n\t"
                    "vstr s10, [%[d], #8]\n\t"
                    :
                    : [s] "r"(sp), [d] "r"(dp), [m0] "r"(m0), [m1] "r"(m1), [m2] "r"(m2)
                    : SKIN_CLOBBERS);
        } else {
            __asm__("vld1.32 {d0-d1}, [%[s]]\n\t"
                    "vldr d2, [%[s], #16]\n\t"
                    SKIN_BONE("%[m0]")
                    "vmov.i32 q2, #0\n\t"
                    "vadd.f32 s6, s8, s3\n\t"
                    "vmla.f32 q2, q3, d1[1]\n\t"
                    SKIN_BONE("%[m1]")
                    "vadd.f32 s6, s6, s4\n\t"
                    "vmla.f32 q2, q3, d2[0]\n\t"
                    SKIN_BONE("%[m2]")
                    "vadd.f32 s6, s6, s5\n\t"
                    "vmla.f32 q2, q3, d2[1]\n\t"
                    SKIN_BONE("%[m3]")
                    "vmov.f32 s7, #1.0\n\t"
                    "vsub.f32 s6, s7, s6\n\t"
                    "vmla.f32 q2, q3, d3[0]\n\t"
                    "vst1.32 {d4}, [%[d]]\n\t"
                    "vstr s10, [%[d], #8]\n\t"
                    :
                    : [s] "r"(sp), [d] "r"(dp), [m0] "r"(m0), [m1] "r"(m1), [m2] "r"(m2), [m3] "r"(m3)
                    : SKIN_CLOBBERS);
        }
    }
    return hi;
}
#endif
#endif

static int use_simd = -1;

/* The skinning of one mesh into dst (host pointer of the locked range), with the
 * bone matrices at `bones` (the palette 0x0093D120 or a copy of it); returns the
 * end of the bytes written (from dst). Every vertex of a group has the same
 * bones: their matrices are loaded once per group. */
static uint32_t skin_with(uint32_t mesh, uint8_t *dst, const uint8_t *bones)
{
    if (use_simd < 0)
        use_simd = rt_native_simd();
    int32_t hi = 0;
    const uint32_t ngroups = RD16(mesh + 0x14u);
    const uint32_t groups = RD32(mesh + 0x10u), infl = RD32(mesh + 0x18u);
    const uint8_t *src = g_mem + RD32(mesh + 0x40u);
    const uint8_t *remap = g_mem + RD32(mesh + 0x44u);
    for (uint32_t g = 0; g < ngroups; g++) {
        const int32_t first = (int32_t)RD32(groups + 12u * g);
        const int32_t end = first + (int32_t)RD32(groups + 12u * g + 4u);
        const uint8_t *in = g_mem + infl + 8u * g;
        int32_t nb;
        memcpy(&nb, in, 4);
        if (first >= end)
            continue;
        if (nb <= 0) {
            for (int32_t i = first; i < end; i++) {
                int16_t r;
                memcpy(&r, remap + 2 * i, 2);
                const int32_t off = 44 * (int32_t)r;
                if (off + 12 > hi)
                    hi = off + 12;
                memset(dst + off, 0, 12);   /* (+0.0f) */
            }
            continue;
        }
#if defined(SKIN_NEON)
#if defined(__arm__)
        if (use_simd && (nb == 3 || nb == 4)) {
            hi = skin_group_asm(nb, bones, in, src, remap, dst, first, end, hi);
            continue;
        }
#endif
        if (use_simd && nb <= 4) {
            hi = nb == 1   ? skin_group_neon(1, bones, in, src, remap, dst, first, end, hi)
                 : nb == 2 ? skin_group_neon(2, bones, in, src, remap, dst, first, end, hi)
                 : nb == 3 ? skin_group_neon(3, bones, in, src, remap, dst, first, end, hi)
                           : skin_group_neon(4, bones, in, src, remap, dst, first, end, hi);
            continue;
        }
#endif
        for (int32_t i = first; i < end; i++) {
            int16_t r;
            memcpy(&r, remap + 2 * i, 2);
            const int32_t off = 44 * (int32_t)r;
            const uint8_t *s = src + off;
            uint8_t *d = dst + off;
            if (off + 12 > hi)
                hi = off + 12;
            const float x = ldf(s), y = ldf(s + 4), z = ldf(s + 8);
            float sumw = 0.0f;
            float a0 = 0.0f, a1 = 0.0f, a2 = 0.0f;
            for (int32_t b = 0; b < nb; b++) {
                const uint8_t *m = bones + 64u * in[4 + b];
                const float o0 = ((x * ldf(m) + y * ldf(m + 16)) + z * ldf(m + 32)) + ldf(m + 48);
                const float o1 = ((x * ldf(m + 4) + y * ldf(m + 20)) + z * ldf(m + 36)) + ldf(m + 52);
                const float o2 = ((x * ldf(m + 8) + y * ldf(m + 24)) + z * ldf(m + 40)) + ldf(m + 56);
                float w;
                if (b == nb - 1) {
                    w = 1.0f - sumw;
                } else {
                    w = ldf(s + 12 + 4 * b);
                    sumw = sumw + w;
                }
                a0 = o0 * w + a0;
                a1 = o1 * w + a1;
                a2 = o2 * w + a2;
            }
            stf(d, a0);
            stf(d + 4, a1);
            stf(d + 8, a2);
        }
    }
    return (uint32_t)hi;
}

static uint32_t skin(uint32_t mesh, uint8_t *dst) { return skin_with(mesh, dst, g_mem + BONES); }

/* The byte span the skinning of a mesh writes from dst (for the check's copy and
 * the vertex buffer mirrors). */
static uint32_t skin_span(uint32_t mesh)
{
    const uint32_t ngroups = RD16(mesh + 0x14u), groups = RD32(mesh + 0x10u), remap = RD32(mesh + 0x44u);
    int32_t hi = 0;
    for (uint32_t g = 0; g < ngroups; g++) {
        const int32_t first = (int32_t)RD32(groups + 12u * g);
        const int32_t end = first + (int32_t)RD32(groups + 12u * g + 4u);
        for (int32_t i = first; i < end; i++) {
            const int32_t off = 44 * (int32_t)(int16_t)RD16(remap + 2u * (uint32_t)i);
            if (off + 12 > hi)
                hi = off + 12;
        }
    }
    return (uint32_t)hi;
}

/* stats=1: the vertices skinned (the items of NS_SKIN); a repeat is the same mesh
 * skinned again in a frame into the same buffer with the same bone matrices. */
static uint32_t skin_stat(uint32_t mesh, uint32_t dst)
{
    const uint32_t ngroups = RD16(mesh + 0x14u), groups = RD32(mesh + 0x10u), infl = RD32(mesh + 0x18u);
    uint32_t nv = 0, h = 2166136261u;
    for (uint32_t g = 0; g < ngroups; g++) {
        nv += RD32(groups + 12u * g + 4u);
        const int32_t nb = (int32_t)RD32(infl + 8u * g);
        for (int32_t b = 0; b < nb && b < 4; b++) {
            const uint8_t *m = g_mem + BONES + 64u * g_mem[infl + 8u * g + 4u + (uint32_t)b];
            for (int k = 0; k < 64; k++)
                h = (h ^ m[k]) * 16777619u;
        }
    }
    nstat_seen(NS_SKIN, mesh, dst, h);
    return nv;
}

/* ---- the check (native_check=1) ------------------------------------------ */

static uint8_t *chk_buf;
static uint32_t chk_cap, chk_dst, chk_len, chk_calls, chk_bad, chk_round, chk_far, chk_maxulp;
static uint64_t chk_words;
static int chk_pending;

static void check_begin(uint32_t mesh, uint32_t dst)
{
    const uint32_t len = skin_span(mesh);
    if (len > chk_cap) {
        free(chk_buf);
        chk_cap = len + 65536u;
        chk_buf = malloc(chk_cap);
        if (!chk_buf) {
            chk_cap = 0;
            return;
        }
    }
    memcpy(chk_buf, g_mem + dst, len);
    skin(mesh, chk_buf);
    chk_dst = dst;
    chk_len = len;
    chk_pending = 1;
}

/* Distance in units in the last place between two floats of the same sign. */
static uint32_t ulps(float a, float b)
{
    int32_t ia, ib;
    memcpy(&ia, &a, 4);
    memcpy(&ib, &b, 4);
    if ((ia < 0) != (ib < 0))
        return 0xFFFFFFFFu;
    return ia > ib ? (uint32_t)(ia - ib) : (uint32_t)(ib - ia);
}

/* Block hook at the continuation 0x0051C8E0 (never takes over): the recompiled
 * loop has run; compare what it wrote with the native result. A word is a
 * rounding when it is within 1e-5 of the recompiled value relative to max(|v|, 1)
 * (a few ulps, more where the bones' sum cancels); the log gives how many were
 * more than 4 ulps apart and the largest distance. */
int rt_block_skin_end(Ctx *c)
{
    (void)c;
    if (!chk_pending)
        return 0;
    chk_pending = 0;
    chk_calls++;
    chk_words += chk_len / 4u;
    for (uint32_t i = 0; i + 4u <= chk_len; i += 4u) {
        if (!memcmp(chk_buf + i, g_mem + chk_dst + i, 4))
            continue;
        const float a = ldf(chk_buf + i), b = ldf(g_mem + chk_dst + i);
        const float mag = fabsf(b) > 1.0f ? fabsf(b) : 1.0f;
        if (fabsf(a - b) <= 1e-5f * mag) {
            const uint32_t u = ulps(a, b);
            chk_round++;
            if (u > 4u)
                chk_far++;
            if (u > chk_maxulp && u != 0xFFFFFFFFu)
                chk_maxulp = u;
        } else if (chk_bad++ < 20) {
            rt_log("native skin: call %u byte %u native %.9g recompiled %.9g", chk_calls, i, (double)a, (double)b);
        }
    }
    if (chk_calls % 2000u == 0u)
        rt_log("native skin: %u meshes checked (%llu words), %u differ, %u roundings (%u over 4 ulps, max %u)",
               chk_calls, (unsigned long long)chk_words, chk_bad, chk_round, chk_far, chk_maxulp);
    return 0;
}

/* ---- the skinning on a worker thread --------------------------------------
 * The skinning (~5 ms a frame at 240 MHz in the first mission's alley) and the
 * copy of the skinned buffer into the frame's memory for the render thread
 * (~1.5 ms) run on the third core (where only the sound and the movies run),
 * overlapped with the rest of the game frame:
 *   - the skin hook queues a job (the mesh, the locked buffer, a copy of the bone
 *     palette: the game rewrites it for the next mesh) and returns;
 *   - the draw of that buffer (d3d8.c pk_record_ex) queues the copy of its
 *     vertices into the frame's memory after it, and records a wait for that copy
 *     before the draw on the render thread;
 *   - anything else reading the buffer on the game thread (a Lock, a draw that is
 *     not recorded) waits for its jobs first (rt_skin_pending / rt_skin_wait).
 * The jobs run in order; the results are the same bytes as the inline skinning. */
enum { JOB_SKIN = 1, JOB_COPY = 2 };
typedef struct SkinJob {
    uint32_t kind, mesh, dst, span;   /* skin: mesh, guest buffer, bytes it may write */
    const uint8_t *bones;             /* skin: the palette copy */
    uint8_t *ref;                     /* skin, skin_async=2: the inline result to compare */
    void *cdst;                       /* copy: host destination, guest source, bytes */
    uint32_t csrc, clen;
} SkinJob;
#define SKIN_JOBS 1024u
#define BONE_HALF (512u * 1024u)   /* the palette copies: two halves used in turn */
static SkinJob skin_jobs[SKIN_JOBS];
static _Atomic uint32_t skin_head, skin_done, skin_idle;
static uint8_t *bone_arena;
static uint32_t bone_used, bone_half, bone_half_last[2];   /* bytes used in the half in use; last job of each */
static uint32_t pend_lo = 0xFFFFFFFFu, pend_hi;   /* guest range of the jobs queued since the queue was last seen empty */
static int skin_async = -1;
static uint64_t st_async_jobs, st_async_waits;
static _Atomic uint32_t chk_async_meshes, chk_async_bad;   /* skin_async=2 */

#if defined(__vita__)
static SceUID skin_sema;
static void skin_sleep(void) { sceKernelWaitSema(skin_sema, 1, NULL); }
static void skin_wake(void) { sceKernelSignalSema(skin_sema, 1); }
static void skin_pause(void) { sceKernelDelayThread(20); }
#else
static pthread_mutex_t skin_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t skin_cv = PTHREAD_COND_INITIALIZER;
static int skin_signals;
static void skin_sleep(void)
{
    pthread_mutex_lock(&skin_mx);
    while (!skin_signals)
        pthread_cond_wait(&skin_cv, &skin_mx);
    skin_signals--;
    pthread_mutex_unlock(&skin_mx);
}
static void skin_wake(void)
{
    pthread_mutex_lock(&skin_mx);
    skin_signals++;
    pthread_cond_signal(&skin_cv);
    pthread_mutex_unlock(&skin_mx);
}
static void skin_pause(void) { sched_yield(); }
#endif

static void skin_worker_loop(void)
{
    for (;;) {
        uint32_t done = atomic_load_explicit(&skin_done, memory_order_relaxed);
        while (done != atomic_load_explicit(&skin_head, memory_order_acquire)) {
            const SkinJob *j = &skin_jobs[done % SKIN_JOBS];
            if (j->kind == JOB_SKIN) {
                skin_with(j->mesh, g_mem + j->dst, j->bones);
                if (j->ref) {
                    /* Every vertex the inline skinning wrote (the positions): the same bytes. */
                    const uint32_t m = j->mesh, ng = RD16(m + 0x14u), groups = RD32(m + 0x10u), remap = RD32(m + 0x44u);
                    int bad = 0;
                    for (uint32_t g = 0; g < ng && !bad; g++) {
                        const int32_t first = (int32_t)RD32(groups + 12u * g);
                        const int32_t end = first + (int32_t)RD32(groups + 12u * g + 4u);
                        for (int32_t i = first; i < end && !bad; i++) {
                            const int32_t off = 44 * (int32_t)(int16_t)RD16(remap + 2u * (uint32_t)i);
                            bad = memcmp(j->ref + off, g_mem + j->dst + off, 12) != 0;
                        }
                    }
                    free(j->ref);
                    atomic_fetch_add(&chk_async_meshes, 1u);
                    if (bad && atomic_fetch_add(&chk_async_bad, 1u) < 10u)
                        rt_log("native skin: worker result differs from the inline skinning (mesh %08X)", m);
                }
            } else
                memcpy(j->cdst, g_mem + j->csrc, j->clen);
            done++;
            atomic_store_explicit(&skin_done, done, memory_order_release);
        }
        atomic_store(&skin_idle, 1);
        if (done != atomic_load(&skin_head)) {
            atomic_store(&skin_idle, 0);
            continue;
        }
        skin_sleep();
    }
}

#if defined(__vita__)
static int skin_worker_entry(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    skin_worker_loop();
    return 0;
}
#else
static void *skin_worker_entry(void *arg)
{
    (void)arg;
    skin_worker_loop();
    return NULL;
}
#endif

static int skin_async_on(void)
{
    if (skin_async >= 0)
        return skin_async;
    skin_async = 1;
#if defined(__vita__)
    FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
    if (f) {
        char buf[128];
        while (fgets(buf, sizeof(buf), f))
            if (!strncmp(buf, "skin_async=", 11))
                skin_async = buf[11] - '0';
        fclose(f);
    }
#else
    const char *e = getenv("PUN_SKIN_ASYNC");
    if (e && e[0] >= '0' && e[0] <= '2')
        skin_async = e[0] - '0';
#endif
    if (skin_async) {
        bone_arena = malloc(2u * BONE_HALF);
#if defined(__vita__)
        skin_sema = sceKernelCreateSema("pun_skin", 0, 0, 0x7FFFFFFF, NULL);
        /* The third core: the sound mixer, the movies and the profiler's sampler. */
        SceUID t = sceKernelCreateThread("pun_skin", skin_worker_entry, 0x10000100, 0x10000, 0,
                                         SCE_KERNEL_CPU_MASK_USER_2, NULL);
        if (!bone_arena || skin_sema < 0 || t < 0 || sceKernelStartThread(t, 0, NULL) < 0)
            skin_async = 0;
#else
        pthread_t t;
        if (!bone_arena || pthread_create(&t, NULL, skin_worker_entry, NULL) != 0)
            skin_async = 0;
#endif
    }
    rt_log("native skin: %s", !skin_async      ? "inline (skin_async=0)"
                              : skin_async == 2 ? "on a worker thread, checked against the inline skinning (skin_async=2)"
                                                : "on a worker thread");
    return skin_async;
}

int rt_skin_queues(void) { return rt_native_on() && !rt_native_check() && skin_async_on() > 0; }

/* Time spent waiting for the worker (microseconds since the last take), by the game thread
 * and by the render thread (the perf: line of the log): whether the worker's core holds the frame. */
static atomic_uint_fast64_t skin_wait_us[2];

static uint64_t skin_clock_us(void)
{
#if defined(__vita__)
    return sceKernelGetProcessTimeWide();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
#endif
}

static void skin_wait_on(uint32_t seq, int who)
{
    if ((int32_t)(atomic_load_explicit(&skin_done, memory_order_acquire) - seq) >= 0)
        return;
    st_async_waits++;
    const uint64_t t0 = skin_clock_us();
    for (int spin = 0; (int32_t)(atomic_load_explicit(&skin_done, memory_order_acquire) - seq) < 0; spin++)
        if (spin > 64)
            skin_pause();
    atomic_fetch_add_explicit(&skin_wait_us[who], skin_clock_us() - t0, memory_order_relaxed);
}

void rt_skin_wait(uint32_t seq) { skin_wait_on(seq, 0); }
void rt_skin_wait_render(uint32_t seq) { skin_wait_on(seq, 1); }

uint64_t rt_skin_take_wait_us(int render)
{
    return atomic_exchange_explicit(&skin_wait_us[render ? 1 : 0], 0, memory_order_relaxed);
}

void rt_skin_drain(void)
{
    if (skin_async > 0)
        rt_skin_wait(atomic_load_explicit(&skin_head, memory_order_relaxed));
}

/* (Jobs reading the range count too: a copy queued must not see later writes.) */
uint32_t rt_skin_pending(uint32_t addr, uint32_t len)   /* (game thread) */
{
    if (skin_async <= 0)
        return 0;
    const uint32_t head = atomic_load_explicit(&skin_head, memory_order_relaxed);
    const uint32_t done = atomic_load_explicit(&skin_done, memory_order_acquire);
    if (head == done) {
        pend_lo = 0xFFFFFFFFu;
        pend_hi = 0;
        return 0;
    }
    if (addr >= pend_hi || addr + len <= pend_lo)
        return 0;
    for (uint32_t k = head; k != done; k--) {   /* jobs done+1 .. head, latest first */
        const SkinJob *j = &skin_jobs[(k - 1u) % SKIN_JOBS];
        if (j->kind == JOB_SKIN ? addr < j->dst + j->span && j->dst < addr + len
                                : addr < j->csrc + j->clen && j->csrc < addr + len)
            return k;
    }
    return 0;
}

/* A slot for job head + 1 (the game thread is the only producer). */
static SkinJob *job_slot(void)
{
    const uint32_t head = atomic_load_explicit(&skin_head, memory_order_relaxed);
    if (head - atomic_load_explicit(&skin_done, memory_order_acquire) >= SKIN_JOBS)
        rt_skin_wait(head - SKIN_JOBS + 1u);
    return &skin_jobs[head % SKIN_JOBS];
}

static uint32_t job_publish(void)
{
    const uint32_t seq = atomic_load_explicit(&skin_head, memory_order_relaxed) + 1u;
    atomic_store_explicit(&skin_head, seq, memory_order_release);
    if (atomic_exchange(&skin_idle, 0))
        skin_wake();
    st_async_jobs++;
    return seq;
}

static void pend_add(uint32_t lo, uint32_t n)
{
    if (lo < pend_lo)
        pend_lo = lo;
    if (lo + n > pend_hi)
        pend_hi = lo + n;
}

uint32_t rt_skin_copy(void *dst, uint32_t src, uint32_t len)
{
    pend_add(src, len);
    SkinJob *j = job_slot();
    j->kind = JOB_COPY;
    j->cdst = dst;
    j->csrc = src;
    j->clen = len;
    return job_publish();
}

/* Queues the skinning of mesh into guest dst; 0 when it must run inline. */
static int skin_queue(uint32_t mesh, uint32_t dst)
{
    if (skin_async_on() <= 0)
        return 0;
    /* The bones the mesh uses: palette entries 0 .. the highest one named (per mesh:
     * its influences are static data). */
    static struct {
        uint32_t mesh, infl, ngroups, top;
    } tops[256];
    const uint32_t ngroups = RD16(mesh + 0x14u), infl = RD32(mesh + 0x18u);
    const uint32_t th = (mesh >> 4 ^ mesh >> 12) & 255u;
    uint32_t top = 0;
    if (tops[th].mesh == mesh && tops[th].infl == infl && tops[th].ngroups == ngroups) {
        top = tops[th].top;
    } else {
        for (uint32_t g = 0; g < ngroups; g++) {
            const uint8_t *in = g_mem + infl + 8u * g;
            int32_t nb;
            memcpy(&nb, in, 4);
            for (int32_t b = 0; b < nb && b < 4; b++)
                if (in[4 + b] > top)
                    top = in[4 + b];
        }
        tops[th].mesh = mesh;
        tops[th].infl = infl;
        tops[th].ngroups = ngroups;
        tops[th].top = top;
    }
    const uint32_t bytes = 64u * (top + 1u);
    if (bone_used + bytes > BONE_HALF) {
        /* The other half: free once the last job that took bones from it is done. */
        bone_half ^= 1u;
        rt_skin_wait(bone_half_last[bone_half]);
        bone_used = 0;
    }
    uint8_t *bones = bone_arena + bone_half * BONE_HALF + bone_used;
    bone_used += (bytes + 15u) & ~15u;
    memcpy(bones, g_mem + BONES, bytes);
    pend_add(dst, RD32(mesh + 0x38u));
    SkinJob *j = job_slot();
    j->kind = JOB_SKIN;
    j->mesh = mesh;
    j->dst = dst;
    j->span = RD32(mesh + 0x38u);   /* the bytes the game Locked */
    j->bones = bones;
    j->ref = NULL;
    if (skin_async == 2 && (j->ref = malloc(j->span + 16u)) != NULL) {
        memcpy(j->ref, g_mem + dst, j->span);
        skin(mesh, j->ref);
    }
    bone_half_last[bone_half] = job_publish();
    RT_REPORT_WRITE(dst, j->span);
    if ((st_async_jobs & (skin_async == 2 ? 0x3FFu : 0xFFFFu)) == 0u)
        rt_log("native skin: %llu jobs queued, %llu waits for them; checked %u meshes, %u differ",
               (unsigned long long)st_async_jobs, (unsigned long long)st_async_waits,
               (unsigned)atomic_load(&chk_async_meshes), (unsigned)atomic_load(&chk_async_bad));
    return 1;
}

/* Block hook at 0x0051C713 (right after the Lock; esp is the frame base with the
 * locked pointer at esp + 0x18, esi the mesh). */
int rt_block_skin(Ctx *c)
{
    if (!rt_native_on())
        return 0;
    const uint32_t mesh = c->r[6], dst = RD32(c->r[4] + 0x18u);
    if (rt_native_check()) {
        check_begin(mesh, dst);
        return 0;
    }
    if (skin_queue(mesh, dst)) {
        if (g_nstat)
            nstat_add(NS_SKIN, 1u, skin_stat(mesh, dst), 0);
        return 1;
    }
    NSTAT_BEGIN();
    const uint32_t span = skin(mesh, g_mem + dst);
    RT_REPORT_WRITE(dst, span);   /* (a vertex buffer the render thread reads a mirror of) */
    NSTAT_END(NS_SKIN, skin_stat(mesh, dst));
    return 1;
}

/* 0x005A3454: out = in * m (4-vector by 4x4 matrix), stdcall (ret 0xC), eax = out. */
int rt_native_vec4_mat4(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx;
    (void)eax;
    if (!rt_native_on())
        return 0;
    const uint32_t out = RD32(esp + 4u), in = RD32(esp + 8u), m = RD32(esp + 12u);
    const float i0 = ldf(g_mem + in), i1 = ldf(g_mem + in + 4u), i2 = ldf(g_mem + in + 8u), i3 = ldf(g_mem + in + 12u);
    float o[4];
    for (int j = 0; j < 4; j++) {
        const uint8_t *mj = g_mem + m + 4u * (uint32_t)j;
        o[j] = ((i0 * ldf(mj) + i1 * ldf(mj + 16)) + i2 * ldf(mj + 32)) + i3 * ldf(mj + 48);
    }
    for (int j = 0; j < 4; j++)
        rt_stf32(g_mem + out + 4u * (uint32_t)j, o[j]);
    c->r[1] = out;   /* ecx = out, edx = m (as the x86 leaves them) */
    c->r[2] = m;
    *ret = ((uint64_t)(esp + 4u + 12u) << 32) | out;
    return 1;
}

/* 0x005A34ED(out, a, b): out = a b (4x4, row vectors), stdcall (ret 0xC), eax = out.
 *   out[r][j] = (a[r][0] b[0][j] + a[r][1] b[1][j]) + (a[r][2] b[2][j] + a[r][3] b[3][j])
 * in single precision (the game's x87 runs at 24 bits). out may be a or b: the
 * guest computes from the original values in every case (column by column when
 * out is b, through a stack copy of b when it is both), so both are read first.
 * ecx and edx as the guest leaves them: a + 64 and b (the copy below the stack
 * when out == a == b), or a and b when only b is out. */
int rt_native_mat4_mul(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx;
    (void)eax;
    if (!rt_native_on())
        return 0;
    const uint32_t out = RD32(esp + 4u), a = RD32(esp + 8u), b = RD32(esp + 12u);
    float A[16], B[16], O[16];
    memcpy(A, g_mem + a, 64);
    memcpy(B, g_mem + b, 64);
#if defined(SKIN_NEON)
    const float32x4_t b0 = vld1q_f32(B), b1 = vld1q_f32(B + 4), b2 = vld1q_f32(B + 8), b3 = vld1q_f32(B + 12);
    for (int r = 0; r < 4; r++) {
        const float32x4_t p01 = vaddq_f32(vmulq_n_f32(b0, A[4 * r]), vmulq_n_f32(b1, A[4 * r + 1]));
        const float32x4_t p23 = vaddq_f32(vmulq_n_f32(b2, A[4 * r + 2]), vmulq_n_f32(b3, A[4 * r + 3]));
        vst1q_f32(O + 4 * r, vaddq_f32(p01, p23));
    }
#else
    for (int r = 0; r < 4; r++)
        for (int j = 0; j < 4; j++)
            O[4 * r + j] = (A[4 * r] * B[j] + A[4 * r + 1] * B[4 + j]) + (A[4 * r + 2] * B[8 + j] + A[4 * r + 3] * B[12 + j]);
#endif
    for (int k = 0; k < 16; k++)
        rt_stf32(g_mem + out + 4u * (uint32_t)k, O[k]);
    if (out == b && a != out) {
        c->r[1] = a;
        c->r[2] = b;
    } else {
        c->r[1] = a + 64u;
        c->r[2] = out == b ? esp - 0x44u : b;   /* (out == a == b: the copy at the guest's ebp - 0x40) */
    }
    if (out == b && a == out) {
        /* The guest's copy of b below the stack (dead after the return, as it leaves it). */
        memcpy(g_mem + esp - 0x44u, B, 64);
    }
    *ret = ((uint64_t)(esp + 4u + 12u) << 32) | out;
    return 1;
}

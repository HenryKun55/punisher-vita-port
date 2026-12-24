/* Native versions of the game's binary min-heap (the open list of its path search,
 * the 0x555xxx group: ~2 ms a frame in the heaviest mission).
 *
 * The heap object (ecx): size at +8, array of element pointers at +0x24. An element
 * has two floats (+0x84, +0x8c) whose sum is its key, and its own index at +0xac.
 *   0x005552F0 sift-down(index)   (ret 4)
 *   0x005553C0 sift-up(index), then falls into 0x005552F0   (not an entry: reached
 *              by jumps from the two functions below)
 *   0x00555450 push(element): appended, sift-up of its index (ret 4)
 *   0x00555490 update(element): sift-up of its current index (ret 4)
 * The guest compares keys on the x87 (a sum of two floats, exact in a double); when
 * the left child wins, the comparison of the right one is made against that key
 * rounded to a float (it went through a float store), as here. Only strictly smaller
 * keys win (ties and NaNs keep the parent). Register results the guest leaves
 * (the x87 status word in eax) are dead at every call site; edx is the final index.
 * The guest also leaves the left key in its argument slot (esp + 4): dead too. */
#include "recomp.h"
#include "runtime.h"

#define H_SIZE 8u
#define H_ARR 0x24u
#define E_A 0x84u
#define E_B 0x8Cu
#define E_IDX 0xACu

static inline double key_of(uint32_t e)
{
    return rt_ldf32(g_mem + e + E_B) + rt_ldf32(g_mem + e + E_A);
}

static inline uint32_t slot(uint32_t ecx, int32_t i)
{
    return RD32(ecx + H_ARR) + 4u * (uint32_t)i;
}

static inline void put(uint32_t ecx, int32_t i, uint32_t e)
{
    rt_st32(g_mem + slot(ecx, i), e);
    rt_st32(g_mem + e + E_IDX, (uint32_t)i);
}

static int32_t sift_down(uint32_t ecx, int32_t i)
{
    const double cur = key_of(RD32(slot(ecx, i)));
    for (;;) {
        const int32_t n = (int32_t)RD32(ecx + H_SIZE);
        const int32_t l = (int32_t)((uint32_t)i * 2u + 1u), r = (int32_t)((uint32_t)i * 2u + 2u);
        int32_t e = i;
        double best = cur;
        if (l < n) {
            const double lk = key_of(RD32(slot(ecx, l)));
            if (lk < cur) {
                e = l;
                best = (double)(float)lk;
            }
        }
        if (r < n && key_of(RD32(slot(ecx, r))) < best)
            e = r;
        if (e == i)
            return i;
        const uint32_t a = RD32(slot(ecx, i)), b = RD32(slot(ecx, e));
        put(ecx, e, a);
        put(ecx, i, b);
        i = e;
    }
}

static int32_t sift_up(uint32_t ecx, int32_t i)
{
    const uint32_t item = RD32(slot(ecx, i));
    if (i > 0) {
        int32_t p = (i - 1) >> 1;
        for (;;) {
            const uint32_t pe = RD32(slot(ecx, p));
            if (!(key_of(item) < key_of(pe)))
                break;
            put(ecx, i, pe);
            i = p;
            p = (p - 1) >> 1;
            if (!(i > 0))
                break;
        }
    }
    put(ecx, i, item);
    return i;
}

static int finish(uint32_t esp, uint32_t ecx, Ctx *c, int32_t i, uint64_t *ret)
{
    const int32_t at = sift_down(ecx, i);
    c->r[2] = (uint32_t)at;
    *ret = ((uint64_t)(esp + 8u) << 32) | (uint32_t)at;
    return 1;
}

int rt_native_heap_down(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)eax;
    if (!rt_native_on())
        return 0;
    return finish(esp, ecx, c, (int32_t)RD32(esp + 4u), ret);
}

int rt_native_heap_push(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)eax;
    if (!rt_native_on())
        return 0;
    const uint32_t item = RD32(esp + 4u);
    const int32_t n = (int32_t)RD32(ecx + H_SIZE);
    put(ecx, n, item);
    rt_st32(g_mem + ecx + H_SIZE, (uint32_t)n + 1u);
    return finish(esp, ecx, c, sift_up(ecx, n), ret);
}

int rt_native_heap_update(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)eax;
    if (!rt_native_on())
        return 0;
    const uint32_t item = RD32(esp + 4u);
    return finish(esp, ecx, c, sift_up(ecx, (int32_t)RD32(item + E_IDX)), ret);
}

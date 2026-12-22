/* QA: the player's health set from the input script, "life=F" (platform_common.c):
 * F of the most (0..1), once, at the next drawing of the HUD's health
 * (f_0046A4D0, PATCHES in tools/recomp/gen.py), to compare its bar with the
 * value (the HUD at the corners or in the 4:3 middle, hud_anchor.c).
 *
 * f_0046A4D0 (eax = the player's status): its +0x2C is the player's handle,
 * f_004167C0 (handle) its object; the object's +0xD8 is its health and +0x49C
 * the most (by difficulty: Easy 5, Normal 3, Hard 2; f_00462120). The health
 * and its most are logged each time "life=" runs. */
#include <string.h>

#include "runtime.h"
#include "shim.h"

static float pending = -1.0f;

void qa_life_set(float f)
{
    pending = f;
}

int pun_hud_health(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx;
    (void)ret;
    if (pending < 0.0f || !eax)
        return 0;
    const uint32_t saved[8] = { c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], c->r[5], c->r[6], c->r[7] };
    c->r[4] = esp;
    const uint32_t arg = RD32(eax + 0x2Cu);
    const uint32_t obj = guest_call(c, 0x004167C0u, 1, &arg);
    memcpy(c->r, saved, sizeof(saved));
    if (!obj)
        return 0;
    float life, most;
    uint32_t v = RD32(obj + 0xD8u), m = RD32(obj + 0x49Cu);
    memcpy(&life, &v, 4);
    memcpy(&most, &m, 4);
    const float now = most * pending;
    memcpy(&v, &now, 4);
    WR32(obj + 0xD8u, v);
    rt_log("qa: life %.2f of %.2f set to %.2f", life, most, now);
    pending = -1.0f;
    return 0;
}

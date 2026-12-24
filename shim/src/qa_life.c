/* QA: the player's health set from the input script, "life=F" (platform_common.c):
 * F of the most (0..1), once, at the next drawing of the HUD's health
 * (f_0046A4D0, PATCHES in tools/recomp/gen.py), to compare its bar with the
 * value (the HUD at the corners or in the 4:3 middle, hud_anchor.c).
 *
 * f_0046A4D0 (eax = the player's status): its +0x2C is the player's handle,
 * f_004167C0 (handle) its object; the object's +0xD8 is its health and +0x49C
 * the most (by difficulty: Easy 5, Normal 3, Hard 2; f_00462120). The health
 * and its most are logged each time "life=" runs. */
#include <stdlib.h>
#include <string.h>

#include "runtime.h"
#include "shim.h"

static float pending = -1.0f;
static int lifelog = -1;

static float f32(uint32_t v)
{
    float f;
    memcpy(&f, &v, 4);
    return f;
}

/* PUN_QA_LIFELOG=1: each change of the player's health is logged with what decides the
 * damage the player takes: the difficulty of the profile record ([0x00667618] + 0x260:
 * 0 Easy, 1 Normal, 2 Hard; f_004620D0 turns it into the damage multiplier 0.5, 1, 2
 * that f_004AA710 applies to a player at 0x004AA7FE), the most health, the cheats on
 * (profile +0x74CB, 7 bytes) and the used-in-play flag. */
static void log_state(uint32_t obj)
{
    const uint32_t prof = RD32(0x00667618u);
    const uint32_t cls = RD32(obj + 0x260u);
    rt_log("qa: life %.3f of %.3f (class %.3f); difficulty %u; cheats on %u%u%u%u%u%u%u; used %u",
           f32(RD32(obj + 0xD8u)), f32(RD32(obj + 0x49Cu)), cls ? f32(RD32(cls + 0x248u)) : -1.0f,
           prof ? RD32(prof + 0x260u) : 99u, g_mem[prof + 0x74CBu], g_mem[prof + 0x74CCu], g_mem[prof + 0x74CDu],
           g_mem[prof + 0x74CEu], g_mem[prof + 0x74CFu], g_mem[prof + 0x74D0u], g_mem[prof + 0x74D1u],
           (RD32(prof + 0x644u) >> 1) & 1u);
}

void qa_life_set(float f)
{
    pending = f;
}

int pun_hud_health(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx;
    (void)ret;
    if (lifelog < 0) {
        const char *e = getenv("PUN_QA_LIFELOG");
        lifelog = e && e[0] == '1';
    }
    if ((pending < 0.0f && !lifelog && !qa_god()) || !eax)
        return 0;
    const uint32_t saved[8] = { c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], c->r[5], c->r[6], c->r[7] };
    c->r[4] = esp;
    const uint32_t arg = RD32(eax + 0x2Cu);
    const uint32_t obj = guest_call(c, 0x004167C0u, 1, &arg);
    memcpy(c->r, saved, sizeof(saved));
    if (!obj)
        return 0;
    if (pending < 0.0f && qa_god()) {   /* QA autoplay: the health kept at its most */
        const uint32_t most = RD32(obj + 0x49Cu);
        if (RD32(obj + 0xD8u) != most)
            WR32(obj + 0xD8u, most);
        if (!lifelog)
            return 0;
    }
    if (pending < 0.0f) {
        static uint32_t last = 0xFFFFFFFFu;
        if (RD32(obj + 0xD8u) != last) {
            last = RD32(obj + 0xD8u);
            log_state(obj);
        }
        return 0;
    }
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

/* Options of the port that act on the game's own code (hooks in
 * tools/recomp/gen.py); the menu pages are in menu_options.c. */
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "runtime.h"
#include "lang.h"
#include "settings.h"
#include "shim.h"

/* PATCHES f_00558390: play a movie (name, 0, 1), cdecl. With skip_intro the
 * intro (intro.bik, 28 s at every start) is not played; the game goes on as
 * after it. Every other movie plays. */
int pun_movie_play(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)c; (void)ecx; (void)eax;
    if (!g_settings.skip_intro)
        return 0;
    const char *name = (const char *)(g_mem + RD32(esp + 4u));
    size_t n = strlen(name);
    if (n < 9 || strcasecmp(name + n - 9, "intro.bik") != 0)
        return 0;
    rt_log("skip intro: %s not played", name);
    *ret = ((uint64_t)(esp + 4u) << 32) | 0u;
    return 1;
}

/* PATCHES f_004DD4E0: the string table is set up for a language (cdecl, its
 * index: the column of strings.tbl). The game passes 0 (English); the language
 * setting replaces it, then the game's code runs. Brazilian Portuguese runs the
 * game in English with our text over it (lang.c). */
int pun_strings_language(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)c; (void)ecx; (void)eax; (void)ret;
    uint32_t lang = (uint32_t)g_settings.language;
    lang_literals(lang == LANG_PT_BR);
    if (lang == LANG_PT_BR) {
        lang_start();   /* English tables, our text in place of theirs (lang.c) */
        lang = 0;
    }
    if (lang > 4u)
        lang = 0;
    if (RD32(esp + 4u) != lang) {
        rt_log("language: strings.tbl column %u", lang);
        WR32(esp + 4u, lang);
    }
    return 0;
}

/* PATCHES f_004DA1C0: checks a profile's record (cdecl, the record: its two magic
 * dwords) and is called by both profile loaders (f_00488840's, the profile menu's)
 * right after f_004DEB60 read the file into [0x00667618]. A profile made on the PC
 * carries that PC's keyboard and mouse bindings in its record (the controls at
 * +0x10: the mouse sensitivity floats, then 34 actions x 16 bytes from +0x38: a
 * key and a mouse button each), and the port presses the game's default keys for its
 * controller (pad_input.c): a rebound action would never fire. On the Vita the
 * controls go back to the game's defaults, f_0046D700 (its "restore defaults" of
 * CONFIGURE COMMANDS), in the record in memory only: the rest (progress, medals,
 * cheats, difficulty, sound) is not touched, and the file changes only when the
 * game saves the profile itself. PUN_RESET_BINDINGS=1 does it on the desktop too
 * (QA); 0 not even on the Vita. */
#define PROFILE_CONTROLS 0x10u
#define PROFILE_CONTROLS_END 0x258u   /* the last action's entry ends here */
int pun_profile_loaded(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx; (void)eax; (void)ret;
    const char *env = getenv("PUN_RESET_BINDINGS");
#if defined(__vita__)
    const int want = !env || env[0] != '0';
#else
    const int want = env && env[0] == '1';
#endif
    const uint32_t rec = RD32(esp + 4u);
    if (!want || !rec)
        return 0;
    uint8_t before[PROFILE_CONTROLS_END - PROFILE_CONTROLS];
    memcpy(before, g_mem + rec + PROFILE_CONTROLS, sizeof(before));
    const uint32_t saved[8] = { c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], c->r[5], c->r[6], c->r[7] };
    c->r[4] = esp;
    const uint32_t arg = rec + PROFILE_CONTROLS;
    guest_call(c, 0x0046D700u, 1, &arg);
    memcpy(c->r, saved, sizeof(saved));
    int changed = 0;
    for (uint32_t i = 0; i < sizeof(before); i += 4)
        changed += memcmp(before + i, g_mem + rec + PROFILE_CONTROLS + i, 4) != 0;
    if (changed)
        rt_log("profile: PC key bindings replaced by the defaults the Vita controls use (%d of %u words differed)",
               changed, (unsigned)(sizeof(before) / 4u));
    else
        rt_log("profile: key bindings already the defaults");
    return 0;
}

/* PATCHES f_0045D280: the game's frame function (each frame: the timers, the
 * post effects, the HUD). Slaughter mode (quick kills, interrogations) turns the
 * screen black and white through the byte at 0x0070E231, which the game sets when
 * the kill starts (f_004D84xx) and f_0045D630 fades in and out. The PC patch "No
 * Black & White" writes 0 to 0x0070E230 and 0x0070E231 (and the two bytes above
 * the mode dword at 0x0070E22C, always 0) every 30 ms; with the execution filter
 * on Colour we clear the flag at the start of each frame, before the game reads
 * it, then run the game's code. */
#define SLAUGHTER_FILTER 0x0070E231u
#define PLAYER_PTR 0x007CF804u
#define PLAYER_FADE_IN 0x1690u   /* the player's timers the fade to black and white runs on: in, */
#define PLAYER_FADE_OUT 0x1694u  /* then the hold and the fade out */

/* QA, "slaughter=MS" in the input script: what a kill's start does to the filter (the
 * flag, and the fade timer 0x1690 of the player set MS ahead with f_00525B60), without
 * a fight to get there. Run on the game thread, at the next frame. */
static volatile int qa_slaughter_ms;
void qa_slaughter_set(int ms)
{
    qa_slaughter_ms = ms;
}

static void qa_slaughter_run(Ctx *c, uint32_t esp)
{
    const uint32_t player = RD32(PLAYER_PTR);
    const int ms = qa_slaughter_ms;
    qa_slaughter_ms = 0;
    if (!player)
        return;
    const uint32_t saved[8] = { c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], c->r[5], c->r[6], c->r[7] };
    c->r[4] = esp;
    uint32_t arg = 400;                  /* the fade in runs 400 ms (the amount 0 to 1) ... */
    c->r[1] = player + PLAYER_FADE_IN;   /* ecx: the timer (this) */
    guest_call(c, 0x00525B60u, 1, &arg);
    arg = (uint32_t)ms;                  /* ... then the hold and the fade out, MS in all */
    c->r[1] = player + PLAYER_FADE_OUT;
    guest_call(c, 0x00525B60u, 1, &arg);
    memcpy(c->r, saved, sizeof(saved));
    g_mem[SLAUGHTER_FILTER] = 1;
    rt_log("qa: slaughter mode's black and white for %d ms", ms);
}

int pun_frame_filter(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx; (void)eax; (void)ret;
    if (qa_slaughter_ms > 0)
        qa_slaughter_run(c, esp);
    static uint8_t seen;
    static int logged;
    if (g_mem[SLAUGHTER_FILTER] != seen) {   /* a kill's start or end (the first 20, for QA) */
        seen = g_mem[SLAUGHTER_FILTER];
        if (logged++ < 20)
            rt_log("execution filter: the game's black and white flag %s (%s)", seen ? "on" : "off",
               g_settings.execution_colour ? "colour: cleared" : "black and white");
    }
    if (g_settings.execution_colour)
        g_mem[SLAUGHTER_FILTER] = 0;
    return 0;
}

/* BLOCK_HOOKS 0x004DDCE1, the start's logo hold in f_004DDA80: after the game's
 * set-up (nothing is loaded from here on) a loop reads the clock until 8 s have gone
 * by since the game's start (cmp eax, 0x1F40), 1.6 million calls to 0x005258C0 (the
 * clock) in 5 s on the game thread, the picture of the logos not changing. On the Vita
 * the hold is 2.5 s from here, and any button ends it (a button already down when it
 * starts does not). The game goes on at 0x004DDCFB as after the loop. The PC keeps its 8 s. */
#if defined(__vita__)
#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#define LOGO_HOLD_US 2500000
#define LOGO_BUTTONS (SCE_CTRL_SELECT | SCE_CTRL_START | SCE_CTRL_UP | SCE_CTRL_RIGHT | SCE_CTRL_DOWN | \
                      SCE_CTRL_LEFT | SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_TRIANGLE | \
                      SCE_CTRL_CIRCLE | SCE_CTRL_CROSS | SCE_CTRL_SQUARE)

int pun_logo_hold(Ctx *c)
{
    (void)c;
    SceCtrlData pad;
    memset(&pad, 0, sizeof(pad));
    sceCtrlPeekBufferPositive(0, &pad, 1);
    unsigned held = pad.buttons & LOGO_BUTTONS;
    SceInt64 t0 = sceKernelGetProcessTimeWide();
    int skipped = 0;
    while (sceKernelGetProcessTimeWide() - t0 < LOGO_HOLD_US) {
        sceCtrlPeekBufferPositive(0, &pad, 1);
        unsigned now = pad.buttons & LOGO_BUTTONS;
        if (now & ~held) {
            skipped = 1;
            break;
        }
        held = now;
        sceKernelDelayThread(5000);
    }
    rt_log("logo hold: %lld ms%s", (long long)((sceKernelGetProcessTimeWide() - t0) / 1000), skipped ? ", skipped" : "");
    return 1;
}
#else
int pun_logo_hold(Ctx *c)
{
    (void)c;
    return 0;
}
#endif

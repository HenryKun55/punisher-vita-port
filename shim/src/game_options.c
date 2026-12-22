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

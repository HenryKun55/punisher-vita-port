/* PS Vita start-up screen: the port's version and the update check over the boot
 * picture, before the game starts. See vita_bootui.c. */
#ifndef VITA_BOOTUI_H
#define VITA_BOOTUI_H

#include <stdint.h>

/* framebuffer: the 960x544 ABGR display buffer showing the boot picture. Returns when
 * the game can start (or does not return: an update is being installed). */
void vita_bootui_run(uint32_t *framebuffer);

/* Starts the update check in the background (unless punisher.cfg says update_check=0), so
 * that it runs during the splash; vita_bootui_run then waits for its answer. */
void vita_bootui_start_check(void);

/* A full-screen message on black (the game data was not found, main.c): in English, and also the
 * Portuguese one when the game's or the system's language is. Waits for a button and closes
 * the game: does not return. */
void vita_bootui_message(const char *title_en, const char *title_pt, const char *detail_en, const char *detail_pt)
    __attribute__((noreturn));
/* A message the boot screen shows instead of starting (pun.exe not usable): vita_bootui_run
 * waits for a button and closes the game. */
void vita_bootui_set_error(const char *en, const char *pt);

#endif

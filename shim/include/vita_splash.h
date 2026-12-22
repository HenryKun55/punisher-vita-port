/* PS Vita animated boot splash (app0:splash/: the poster, the logo, the blood). See vita_splash.c. */
#ifndef VITA_SPLASH_H
#define VITA_SPLASH_H

#include <stdint.h>

/* framebuffer: the 960x544 ABGR display buffer of the boot picture (not shown yet).
 * Plays the opening and leaves the buffer black on screen (the game comes next); returns 0
 * (and leaves the buffer as it was) when the app has no splash pictures. */
int vita_splash_run(uint32_t *framebuffer);

#endif

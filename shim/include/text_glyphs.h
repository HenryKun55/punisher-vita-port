/* The controller's buttons as pictures inside the game's texts
 * (shim/src/text_glyphs.c): a button is a control byte in the string. */
#ifndef PUN_TEXT_GLYPHS_H
#define PUN_TEXT_GLYPHS_H

#include <stddef.h>

/* In the order of the menu art's ART_BTN_* (menu_art.h). */
enum {
    TG_CROSS, TG_CIRCLE, TG_SQUARE, TG_TRIANGLE, TG_L, TG_R, TG_START, TG_SELECT,
    TG_UP, TG_DOWN, TG_LEFT, TG_RIGHT, TG_DPAD, TG_LSTICK, TG_RSTICK,
    TG_REAR_UL, TG_REAR_UR, TG_REAR_LL, TG_REAR_LR, TG_FRONT_TL, TG_FRONT_TR,
    TG_LB, TG_RB, TG_L3, TG_R3,
    TEXT_GLYPH_COUNT
};

/* The byte that stands for a button in a text. */
char text_glyph_code(int glyph);
/* A PadControl's picture (the move stick's directions: the stick), or -1. */
int text_glyph_of_control(int control);
/* A binding as its buttons ("L+X" for a combination). */
void text_glyph_binding(int binding, char *out, size_t n);
/* A text with tokens: {CROSS} {CIRCLE} {SQUARE} {TRIANGLE} {L} {R} {START}
 * {SELECT} {UP} {DOWN} {LEFT} {RIGHT} {DPAD} {LSTICK} {RSTICK} {REAR_UL}
 * {REAR_UR} {REAR_LL} {REAR_LR} {FRONT_TL} {FRONT_TR} {LB} {RB} {L3} {R3}, and
 * {MOVE} / {LOOK} (the sticks as set, swap_sticks) and {CONTINUE} (the continue
 * action's buttons): each one becomes its button's byte. */
void text_glyph_expand(const char *in, char *out, size_t n);

#endif

/* The port's menu text in the game's languages (shim/src/menu_text.c). Strings
 * are Latin-1, like the game's. */
#ifndef PUN_MENU_TEXT_H
#define PUN_MENU_TEXT_H

#include <stddef.h>

/* The columns of the text table (menu_text.c). */
enum { MENU_LANG_EN, MENU_LANG_FR, MENU_LANG_ES, MENU_LANG_IT, MENU_LANG_PT, MENU_LANGS };

/* MENU_LANG_*: the language the game started with. */
int menu_language(void);
/* The port's text for an English string (itself when there is no translation). */
const char *tr(const char *english);
/* The game's own string id (strings.tbl, as loaded for the language), or
 * tr(fallback) before the table is loaded. */
const char *game_text(int id, const char *fallback);
/* Latin-1 upper case (the menus' rows are in capitals). */
void text_upper(char *dst, const char *src, size_t n);

/* The controller's buttons by name, in the game's language (Latin-1). */
const char *button_name(int control);
void binding_text(int binding, char *out, size_t n);
/* Every frame: the game's keyboard sentences swapped for controller ones while
 * the controller is in use (pad_show_buttons), and back. */
void menu_text_pad_strings(void);
/* A text the game draws, with the controller in use: its mouse phrases as the
 * controller's (1 and the new text in out), or 0. */
int menu_text_controller_text(const char *in, char *out, size_t n);

#endif

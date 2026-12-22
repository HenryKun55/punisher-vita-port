/* Brazilian Portuguese over the game's English tables (shim/src/lang.c). */
#ifndef PUN_LANG_H
#define PUN_LANG_H

/* The language setting's value for pt-BR (0 English, 2 French, 3 Spanish,
 * 4 Italian are strings.tbl's columns; the game runs in English under ours). */
#include <stddef.h>

#define LANG_PT_BR 5

int lang_ptbr(void);
void lang_start(void);
/* The game's literals that are no table's text (the help bar's "Arrow Keys:") in
 * pt-BR (on) or as they are (off). */
void lang_literals(int on);
/* The folder of the pt-BR files, ending in '/' (lang/textures/ is in it). */
void lang_dir(char *out, size_t size);
/* UTF-8 to the game's Windows-1252 (malloc'd). */
char *lang_to_cp1252(const char *s);

#endif

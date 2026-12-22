/* Texture dumping and replacement by content hash (shim/src/texture_files.c). */
#ifndef PUN_TEXTURE_FILES_H
#define PUN_TEXTURE_FILES_H

#include <stdint.h>

/* With texture_dump on, saves the texture (RGBA bytes) as <hash>.png once. */
void texfile_dump(uint64_t hash, int w, int h, const uint32_t *rgba);
/* With texture_replacement on, the pixels of <hash>*.png (RGBA bytes, kept
 * for the run) and their size, else NULL. */
const uint32_t *texfile_replacement(uint64_t hash, int *w, int *h);

/* In pt-BR, the texture with our text laid over it (lang/textures/<hash>.png,
 * the game's pixels from rgba(surface), sw x sh, scaled up to it), else NULL. */
const uint32_t *texfile_lang(uint64_t hash, int sw, int sh, uint32_t *(*rgba)(void *), void *surface,
                             int *w, int *h);

#endif

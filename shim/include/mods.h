/* Mod folders and the Gore option (shim/src/mods.c). */
#ifndef PUN_MODS_H
#define PUN_MODS_H

#include <stddef.h>
#include <stdint.h>

/* The mods folder (PUN_MODS, else mods/ beside punisher.toml; the Vita's
 * ux0:data/punisher/mods). */
const char *mods_dir(void);
/* Builds the index of the files the mods replace (and the Gore Patch tables
 * when the gore option is on). After settings_load. */
void mods_init(void);
/* The game's path below its folder ("dvd_pc/data/tables.vpp"): 1 and the host
 * path in out when a mod replaces that file. */
int mods_lookup(const char *rest, char *out, size_t out_size);
int mods_active_count(void);

/* The Gore Patch's edit of env_kills.tbl / of a retail tables.vpp (tests). */
char *mods_gore_edit(const char *in, size_t n, size_t *out_n);
int mods_gore_vpp(const uint8_t *d, size_t n, uint8_t **out, size_t *out_n);

#endif

/* The game's install folder (PS Vita): see runtime/src/install.c. */
#ifndef INSTALL_H
#define INSTALL_H

typedef struct {
    int ok;              /* 1: a complete install; dir is it */
    int flat;            /* the packfiles are in dvd_pc/, not dvd_pc/data/ */
    int exe;             /* (not ok) a pun.exe was found, in dir */
    int data_dir;        /* (not ok) dvd_pc/data/ exists */
    int have, n_missing; /* (not ok) packfiles found / missing (of the required ones) */
    char dir[1024];
    char missing[256];   /* (not ok) the first missing packfiles, comma separated */
} InstallResult;

extern int g_data_flat;   /* win_path_to_host drops the data/ level of dvd_pc/data/ */

/* Looks for the install; returns 1 and fills r->dir (without a trailing slash) when found. */
int install_find(InstallResult *r);

#endif

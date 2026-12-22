/* Finds the user's PC installation of the game (PS Vita): the folder with pun.exe and the
 * data the game opens as it starts. Meant to forgive the usual install mistakes:
 *   - everything copied into ux0:data/punisher/ itself, without the pc/ folder;
 *   - the folder named "The Punisher" instead of punisher;
 *   - dvd_pc/data/'s files moved up into dvd_pc/ (the shim then drops the data/ level:
 *     g_data_flat, see win_path_to_host in kernel32.c).
 * Every check is logged with the path tried. */
#include "runtime.h"
#include "install.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

int g_data_flat;

/* The packfiles every start opens (a complete dvd_pc is 247 files, ~1.8 GB). */
static const char *const k_required[] = {
    "tables.vpp", "misc.vpp", "misc_pc.vpp", "shaders.vpp", "audio.vpp", "music.vpp",
    "voice.vpp", "perm_mot.vpp", "mini.vpp", "legals.vpp", "thp_guns.vpp",
};
#define N_REQUIRED ((int)(sizeof(k_required) / sizeof(k_required[0])))

/* Where the game folder may be, in order. */
static const char *const k_roots[] = {
    "ux0:data/punisher/pc",
    "ux0:data/punisher",
    "ux0:data/The Punisher/pc",
    "ux0:data/The Punisher",
    "ux0:data/ThePunisher/pc",
    "ux0:data/ThePunisher",
    "ux0:data/The_Punisher/pc",
    "ux0:data/The_Punisher",
    "ux0:data/pc",
};
#define N_ROOTS ((int)(sizeof(k_roots) / sizeof(k_roots[0])))

static int is_file(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && !S_ISDIR(st.st_mode);
}

static int is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* How many of the required packfiles are in folder (log: every one tried). */
static int count_required(const char *folder, char *missing, size_t missing_size, int *n_missing)
{
    char path[1100];
    int have = 0;
    *n_missing = 0;
    for (int i = 0; i < N_REQUIRED; i++) {
        snprintf(path, sizeof(path), "%s/%s", folder, k_required[i]);
        int ok = is_file(path);
        rt_log("install: %s -> %s", path, ok ? "found" : "MISSING");
        if (ok) {
            have++;
            continue;
        }
        if (*n_missing < 4 && missing) {
            size_t n = strlen(missing);
            snprintf(missing + n, missing_size - n, "%s%s", n ? ", " : "", k_required[i]);
        }
        (*n_missing)++;
    }
    return have;
}

static int count_files(const char *path, int depth)
{
    DIR *d = opendir(path);
    int n = 0;
    if (!d)
        return 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.')
            continue;
        char sub[1100];
        snprintf(sub, sizeof(sub), "%s/%s", path, e->d_name);
        if (is_dir(sub)) {
            if (depth < 6)
                n += count_files(sub, depth + 1);
        } else {
            n++;
        }
    }
    closedir(d);
    return n;
}

int install_find(InstallResult *r)
{
    memset(r, 0, sizeof(*r));
    rt_log("install: looking for pun.exe and dvd_pc/data (the layout is ux0:data/punisher/pc/pun.exe, "
           "ux0:data/punisher/pc/dvd_pc/data/*.vpp)");
    int best = -1;   /* the first folder with pun.exe, for the report if none is complete */
    for (int i = 0; i < N_ROOTS; i++) {
        char path[1100];
        snprintf(path, sizeof(path), "%s/pun.exe", k_roots[i]);
        int exe = is_file(path);
        rt_log("install: %s -> %s", path, exe ? "found" : "not found");
        if (!exe)
            continue;
        if (best < 0)
            best = i;

        char nested[1100], flat[1100], miss_n[256] = "", miss_f[256] = "";
        int nm_n, nm_f;
        snprintf(nested, sizeof(nested), "%s/dvd_pc/data", k_roots[i]);
        snprintf(flat, sizeof(flat), "%s/dvd_pc", k_roots[i]);
        rt_log("install: %s is %s", nested, is_dir(nested) ? "a folder" : "not a folder");
        int have_n = count_required(nested, miss_n, sizeof(miss_n), &nm_n);
        if (nm_n == 0) {
            snprintf(r->dir, sizeof(r->dir), "%s", k_roots[i]);
            r->ok = 1;
            rt_log("install: using %s (data in dvd_pc/data)", r->dir);
            break;
        }
        rt_log("install: dvd_pc/data lacks %d of %d packfiles; trying dvd_pc/ itself", nm_n, N_REQUIRED);
        int have_f = count_required(flat, miss_f, sizeof(miss_f), &nm_f);
        if (nm_f == 0) {
            snprintf(r->dir, sizeof(r->dir), "%s", k_roots[i]);
            r->ok = 1;
            r->flat = 1;
            rt_log("install: using %s, the packfiles are in dvd_pc/ (the data/ level is dropped)", r->dir);
            break;
        }
        /* incomplete: the report of the first one found, or the one with more files */
        if (i == best || have_n > r->have) {
            snprintf(r->dir, sizeof(r->dir), "%s", k_roots[i]);
            snprintf(r->missing, sizeof(r->missing), "%s", have_f > have_n ? miss_f : miss_n);
            r->n_missing = have_f > have_n ? nm_f : nm_n;
            r->have = have_f > have_n ? have_f : have_n;
            r->data_dir = is_dir(nested);
        }
    }
    if (r->ok) {
        char dvd[1100];
        snprintf(dvd, sizeof(dvd), "%s/dvd_pc", r->dir);
        rt_log("install: dvd_pc holds %d files (a complete one: 247)", count_files(dvd, 0));
        return 1;
    }
    r->exe = best >= 0;
    if (best < 0)
        rt_log("install: pun.exe not found in any of the %d folders", N_ROOTS);
    else
        rt_log("install: pun.exe is in %s but the data is incomplete (%d of %d packfiles)", r->dir, r->have,
               N_REQUIRED);
    return 0;
}

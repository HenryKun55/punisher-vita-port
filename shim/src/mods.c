/* Mods: folders that replace game files, and the Gore option.
 *
 * A mod is a folder under mods/ (PC: beside punisher.toml; Vita:
 * ux0:data/punisher/mods/) laid out like the game's folder:
 *
 *     mods/<name>/dvd_pc/data/tables.vpp         replaces <game>/dvd_pc/data/tables.vpp
 *     mods/<name>/dvd_pc/data/shipping/zoo/zoo1.vpp ...
 *
 * The game's own files are never touched: the path the game asks for is
 * looked up in the mods' index first (win_path_to_host, kernel32.c). Folders
 * apply in alphabetical order, a later one over an earlier one; a folder whose
 * name starts with '.' or '-' is off. Only files under dvd_pc/ are replaced
 * (profiles and the other writable places are never redirected), and only
 * files the game already has: a directory listing is the game's own.
 *
 * Gore "Gore patch": the port builds the gore tables itself from the player's
 * own tables.vpp (mods_gore_edit below describes what changes, written from
 * what the PC Gore Patch 3.7 does to env_kills.tbl, not copied from it) and
 * keeps the result in mods/.cache/gore/, redone when tables.vpp changes. It is
 * the first folder, so a mod folder with its own tables.vpp (Extended Cut's
 * already includes the gore) wins over it. Nothing of the game ships. */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#ifndef MODS_TEST
#include "runtime.h"
#include "settings.h"
#include "mods.h"
#else
#include "mods.h"
#define rt_log(...) fprintf(stderr, __VA_ARGS__), fputc('\n', stderr)
#endif

/* ---- the gore patch's edit of env_kills.tbl ------------------------------ */

typedef struct Buf {
    char *p;
    size_t n, cap;
} Buf;

static void buf_add(Buf *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        b->p = realloc(b->p, b->cap);
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

static char *find_n(const char *h, size_t hn, const char *needle)
{
    size_t nn = strlen(needle);
    if (nn > hn)
        return NULL;
    for (size_t i = 0; i + nn <= hn; i++)
        if (h[i] == needle[0] && !memcmp(h + i, needle, nn))
            return (char *)h + i;
    return NULL;
}

static const char *const rail_groups[] = { "DClub Railing", "Zoo Railing", "Zoo Railing 2", "Harbor Railing",
                                           "Harbor Railing 2", "Harbor Railing 3" };

/* One group's text (from "$Group:" up to the next one). Returns 1 when it
 * changed (appended to out), 0 when it is copied as it is. */
static int gore_group(const char *name, const char *g, size_t n, Buf *out)
{
    int rail = 0;
    for (size_t i = 0; i < sizeof(rail_groups) / sizeof(rail_groups[0]); i++)
        rail |= !strcmp(name, rail_groups[i]);

    if (rail && !find_n(g, n, "\"blood_area2\"")) {
        /* The rail pushes: the thug's head bleeds when he lands (a death effect at
         * the head) and the DamageFlags no longer say "no_blood". */
        const char *skel = find_n(g, n, "$Skel:");
        size_t head_n = skel ? (size_t)(skel - g) : n;
        const char *acc = find_n(g, head_n, "+Damage1:");
        const char *flags = find_n(g, head_n, "\"no_blood\"");
        if (acc && flags) {
            const char *eol = acc;
            while (eol > g && eol[-1] != '\n')
                eol--;
            if (eol > g) {
                buf_add(out, g, (size_t)(eol - g));
                static const char add[] = "+EffectPos:       \"head\"\r\n+EffectDeath:  \"blood_area2\"\r\n";
                buf_add(out, add, sizeof(add) - 1);
                const char *rest = eol;
                const char *nb = find_n(rest, n - (size_t)(rest - g), "\"no_blood\"");
                size_t cut = (size_t)(nb - rest);
                if (cut && rest[cut - 1] == ' ')
                    cut--;
                buf_add(out, rest, cut);
                rest = nb + strlen("\"no_blood\"");
                buf_add(out, rest, n - (size_t)(rest - g));
                return 1;
            }
        }
    } else if (!strcmp(name, "Mortuary Piano")) {
        /* the piano's hit throws blood from the head instead of the coffin's splinters */
        const char *t = "+EffectDamage:    \"env_kill_cskt_hit\"";
        const char *at = find_n(g, n, t);
        if (at) {
            size_t k = (size_t)(at - g) + strlen(t);
            buf_add(out, g, (size_t)(at - g));
            static const char add[] = "+EffectDamage:    \"blood_hit_0\"\r\n+EffectPos:       \"head\"";
            buf_add(out, add, sizeof(add) - 1);
            buf_add(out, g + k, n - k);
            return 1;
        }
    } else if (!strcmp(name, "Drugboat Forklift")) {
        /* the fork hit's first camera cut one frame later, after the blood starts */
        const char *fh = find_n(g, n, "\"pnsh_fork_hit.rfa\"");
        const char *c = fh ? find_n(fh, n - (size_t)(fh - g), "\"camera1\" 0") : NULL;
        if (c && !isdigit((unsigned char)c[11])) {
            buf_add(out, g, (size_t)(c - g) + 10);
            buf_add(out, "1", 1);
            buf_add(out, c + 11, n - (size_t)(c - g) - 11);
            return 1;
        }
    }
    buf_add(out, g, n);
    return 0;
}

/* env_kills.tbl of the Gore Patch: returns a malloc'd copy with the edits (its
 * size in *out_n), or NULL when no group needs them (already patched, or not
 * the tables this edit knows). */
char *mods_gore_edit(const char *in, size_t n, size_t *out_n)
{
    Buf out = { 0 };
    int changed = 0;
    size_t i = 0;
    while (i < n) {
        /* the group starting at i: up to the next line that starts with "$Group:" */
        size_t j = i + 1;
        while (j < n) {
            const char *nl = memchr(in + j, '\n', n - j);
            if (!nl) {
                j = n;
                break;
            }
            j = (size_t)(nl - in) + 1;
            if (j + 7 <= n && !memcmp(in + j, "$Group:", 7))
                break;
        }
        char name[96] = "";
        if (n - i >= 7 && !memcmp(in + i, "$Group:", 7)) {
            const char *q = memchr(in + i, '"', j - i);
            const char *q2 = q ? memchr(q + 1, '"', j - i - (size_t)(q + 1 - (in + i))) : NULL;
            if (q2 && (size_t)(q2 - q - 1) < sizeof(name)) {
                memcpy(name, q + 1, (size_t)(q2 - q - 1));
                name[q2 - q - 1] = 0;
            }
        }
        changed |= gore_group(name, in + i, j - i, &out);
        i = j;
    }
    if (!changed) {
        free(out.p);
        return NULL;
    }
    *out_n = out.n;
    return out.p;
}

/* ---- the gore tables.vpp -------------------------------------------------- */

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint8_t *read_all(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = sz > 0 ? malloc((size_t)sz) : NULL;
    if (d && fread(d, 1, (size_t)sz, f) != (size_t)sz) {
        free(d);
        d = NULL;
    }
    fclose(f);
    *n = d ? (size_t)sz : 0;
    return d;
}

/* The Volition packfile (version 3, raw entries, each padded to 2048): the same
 * archive with env_kills.tbl made by mods_gore_edit, entry sizes and the total
 * size updated, the other entries byte for byte. Returns 0 on success. */
int mods_gore_vpp(const uint8_t *d, size_t n, uint8_t **out, size_t *out_n)
{
    if (n < 2048 || rd32(d + 4) != 3)
        return -1;
    uint32_t cnt = rd32(d + 8);
    size_t off = 2048 + ((size_t)cnt * 32 + 2047) / 2048 * 2048;
    if (cnt == 0 || cnt > 4096 || off > n)
        return -1;
    int target = -1;
    size_t target_off = 0, pos = off;
    for (uint32_t i = 0; i < cnt; i++) {
        const uint8_t *e = d + 2048 + (size_t)i * 32;
        uint32_t sz = rd32(e + 24), csz = rd32(e + 28);
        if (sz != csz)
            return -2;   /* compressed entries: not this archive */
        if (!strncasecmp((const char *)e, "env_kills.tbl", 24)) {
            target = (int)i;
            target_off = pos;
        }
        pos += ((size_t)csz + 2047) / 2048 * 2048;
    }
    if (pos > n || n - pos > 4096 || target < 0)   /* the retail file ends with one empty block */
        return -1;
    const uint8_t *te = d + 2048 + (size_t)target * 32;
    size_t tsz = rd32(te + 24), new_n = 0;
    char *nt = mods_gore_edit((const char *)d + target_off, tsz, &new_n);
    if (!nt)
        return 1;   /* nothing to change */
    size_t old_pad = (tsz + 2047) / 2048 * 2048, new_pad = (new_n + 2047) / 2048 * 2048;
    size_t total = n - old_pad + new_pad;
    uint8_t *o = calloc(1, total);
    if (!o) {
        free(nt);
        return -3;
    }
    memcpy(o, d, target_off);
    memcpy(o + target_off, nt, new_n);
    memcpy(o + target_off + new_pad, d + target_off + old_pad, n - target_off - old_pad);
    free(nt);
    wr32(o + 12, (uint32_t)total);
    wr32(o + 2048 + (size_t)target * 32 + 24, (uint32_t)new_n);
    wr32(o + 2048 + (size_t)target * 32 + 28, (uint32_t)new_n);
    *out = o;
    *out_n = total;
    return 0;
}

#ifndef MODS_TEST

/* ---- folders and the index ------------------------------------------------ */

#define MAX_MOD_FILES 1024
typedef struct ModFile {
    char key[160];    /* "dvd_pc/data/..." lower case */
    char *path;       /* the file on disk */
    int used;         /* the game asked for it (logged once) */
} ModFile;

static ModFile files[MAX_MOD_FILES];
static int nfiles;
static char mods_root[1024];
static int mods_loaded;     /* the folders that apply */
static int gore_on;         /* the gore tables are the Gore Patch's (built here or a mod's) */

const char *mods_dir(void)
{
    if (mods_root[0])
        return mods_root;
#if defined(__vita__)
    snprintf(mods_root, sizeof(mods_root), "ux0:data/punisher/mods");
#else
    const char *e = getenv("PUN_MODS");
    if (e && e[0]) {
        snprintf(mods_root, sizeof(mods_root), "%s", e);
    } else {
        char dir[1024];
        snprintf(dir, sizeof(dir), "%s", settings_path());
        char *s = strrchr(dir, '/');
        if (s)
            *s = 0;
        else
            snprintf(dir, sizeof(dir), ".");
        snprintf(mods_root, sizeof(mods_root), "%s/mods", dir);
    }
#endif
    return mods_root;
}

static void index_add(const char *key, const char *path)
{
    for (int i = 0; i < nfiles; i++)
        if (!strcmp(files[i].key, key)) {   /* a later folder replaces an earlier one */
            free(files[i].path);
            files[i].path = strdup(path);
            files[i].used = 0;
            return;
        }
    if (nfiles >= MAX_MOD_FILES || strlen(key) >= sizeof(files[0].key))
        return;
    snprintf(files[nfiles].key, sizeof(files[nfiles].key), "%s", key);
    files[nfiles++].path = strdup(path);
}

static void scan(const char *dir, const char *rel, int depth)
{
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        char path[1500], key[300];
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        snprintf(key, sizeof(key), "%s/%s", rel, e->d_name);
        struct stat st;
        if (stat(path, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < 6)
                scan(path, key, depth + 1);
        } else {
            for (char *c = key; *c; c++)
                *c = (char)tolower((unsigned char)*c);
            index_add(key, path);
        }
    }
    closedir(d);
}

static int cmp_names(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* ---- the Gore Patch tables, built from the player's own tables.vpp ---------- */

static void mkdirs(const char *path)
{
    char tmp[1100];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0755);
            *p = '/';
        }
    mkdir(tmp, 0755);
}

/* 1: the folder mods/.cache/gore is ready (or already was), 0: it could not be made */
static int gore_cache(char *root, size_t root_n)
{
    char src[1100], dir[1100], dst[1200], stamp[1200], want[96], have[96] = "";
    snprintf(src, sizeof(src), "%s/dvd_pc/data/tables.vpp", g_game_dir);
    snprintf(root, root_n, "%s/.cache/gore", mods_dir());
    snprintf(dir, sizeof(dir), "%s/dvd_pc/data", root);
    snprintf(dst, sizeof(dst), "%s/tables.vpp", dir);
    snprintf(stamp, sizeof(stamp), "%s/stamp.txt", root);
    struct stat st;
    if (stat(src, &st) != 0) {
        rt_log("mods: gore: %s not found", src);
        return 0;
    }
    snprintf(want, sizeof(want), "gore1 %lld %lld", (long long)st.st_size, (long long)st.st_mtime);
    FILE *f = fopen(stamp, "r");
    if (f) {
        if (fgets(have, sizeof(have), f))
            have[strcspn(have, "\r\n")] = 0;
        fclose(f);
    }
    if (!strcmp(have, want) && stat(dst, &st) == 0) {
        rt_log("mods: gore: tables ready (%s)", dst);
        return 1;
    }
    size_t n = 0, on = 0;
    uint8_t *d = read_all(src, &n), *o = NULL;
    if (!d) {
        rt_log("mods: gore: cannot read %s", src);
        return 0;
    }
    int r = mods_gore_vpp(d, n, &o, &on);
    free(d);
    if (r == 1) {
        rt_log("mods: gore: tables.vpp already has the gore (nothing to change)");
        remove(dst);
        return 0;
    }
    if (r != 0) {
        rt_log("mods: gore: tables.vpp is not the retail one (%d): the gore option has no effect", r);
        return 0;
    }
    mkdirs(dir);
    FILE *w = fopen(dst, "wb");
    int ok = w && fwrite(o, 1, on, w) == on;
    if (w)
        ok = fclose(w) == 0 && ok;
    free(o);
    if (!ok) {
        rt_log("mods: gore: cannot write %s", dst);
        remove(dst);
        return 0;
    }
    stat(src, &st);
    if ((f = fopen(stamp, "w"))) {
        fprintf(f, "%s\n", want);
        fclose(f);
    }
    rt_log("mods: gore: tables built (%u bytes) in %s", (unsigned)on, dst);
    return 1;
}

void mods_init(void)
{
    char *names[128];
    int nn = 0;
    nfiles = 0;
    mods_loaded = 0;
    gore_on = 0;
    if (g_settings.gore) {
        char root[1100];
        if (gore_cache(root, sizeof(root))) {
            char dvd[1200];
            snprintf(dvd, sizeof(dvd), "%s/dvd_pc", root);
            scan(dvd, "dvd_pc", 0);
            gore_on = 1;
        }
    }
    if (g_settings.mods) {
        DIR *d = opendir(mods_dir());
        struct dirent *e;
        while (d && (e = readdir(d)) && nn < 128) {
            if (e->d_name[0] == '.' || e->d_name[0] == '-')
                continue;
            char p[1200];
            struct stat st;
            snprintf(p, sizeof(p), "%s/%s", mods_dir(), e->d_name);
            if (stat(p, &st) == 0 && S_ISDIR(st.st_mode))
                names[nn++] = strdup(e->d_name);
        }
        if (d)
            closedir(d);
        qsort(names, (size_t)nn, sizeof(names[0]), cmp_names);
        for (int i = 0; i < nn; i++) {
            char p[1300];
            int before = nfiles;
            snprintf(p, sizeof(p), "%s/%s/dvd_pc", mods_dir(), names[i]);
            scan(p, "dvd_pc", 0);
            rt_log("mods: %s: %d file(s)%s", names[i], nfiles - before,
                   nfiles == before ? " (no dvd_pc/ folder or nothing in it)" : "");
            mods_loaded++;
            free(names[i]);
        }
    }
    for (int i = 0; i < nfiles; i++)
        rt_log("mods: %s -> %s", files[i].key, files[i].path);
    if (nfiles)
        rt_log("mods: %d file(s) replace the game's (%s)", nfiles, mods_dir());
}

int mods_lookup(const char *rest, char *out, size_t out_size)
{
    if (!nfiles || strncasecmp(rest, "dvd_pc/", 7) != 0)
        return 0;
    for (int i = 0; i < nfiles; i++)
        if (!strcasecmp(files[i].key, rest)) {
            snprintf(out, out_size, "%s", files[i].path);
            if (!files[i].used) {
                files[i].used = 1;
                rt_log("mods: the game opens %s from %s", files[i].key, files[i].path);
            }
            return 1;
        }
    return 0;
}

int mods_active_count(void) { return mods_loaded + gore_on; }

#endif /* !MODS_TEST */

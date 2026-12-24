/* QA autoplay: a test that takes the game, with no human input, into a chosen level
 * and keeps it there while the log records the frame times (tools/qa/chop2_autoplay.sh
 * writes the file; the Vita3K run and the console run use the same one).
 *
 * Everything hangs on one file, off by default and harmless when absent:
 * ux0:data/punisher/qa_autoplay.txt on the Vita, the file PUN_QA_FILE names on the
 * desktop. Its lines:
 *   qa_level=chop2.rfl   the level the game loads in place of qa_from (default chop1.rfl),
 *   qa_god=1             the player's health kept at its most (qa_life.c),
 *   do=ACTION            one action of the input script (platform_common.c), in order.
 * With the file present the profiles are the game's own folder "profiles_qa" (emptied at
 * start), never "profiles": the run creates its profile there, and the real ones are
 * neither listed nor written. Without the file nothing here does anything. */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "runtime.h"
#include "shim.h"

#define QA_MAX_SCRIPT 16384
static char qa_level_to[64];
static char qa_level_from[64] = "chop1.rfl";
static int qa_god_on;
static char qa_script_buf[QA_MAX_SCRIPT];
static int qa_loaded, qa_present;

static const char *qa_file_path(void)
{
#if defined(__vita__)
    return "ux0:data/punisher/qa_autoplay.txt";
#else
    const char *e = getenv("PUN_QA_FILE");
    return e && e[0] ? e : NULL;
#endif
}

static void qa_load(void)
{
    if (qa_loaded)
        return;
    qa_loaded = 1;
    const char *path = qa_file_path();
    FILE *f = path ? fopen(path, "r") : NULL;
    if (!f)
        return;
    qa_present = 1;
    char line[600];
    size_t sl = 0;
    while (fgets(line, sizeof(line), f)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r' || line[n - 1] == ' '))
            line[--n] = 0;
        if (!n || line[0] == '#')
            continue;
        if (!strncmp(line, "qa_level=", 9))
            snprintf(qa_level_to, sizeof(qa_level_to), "%s", line + 9);
        else if (!strncmp(line, "qa_from=", 8))
            snprintf(qa_level_from, sizeof(qa_level_from), "%s", line + 8);
        else if (!strncmp(line, "qa_god=", 7))
            qa_god_on = atoi(line + 7) != 0;
        else if (!strncmp(line, "do=", 3)) {
            int w = snprintf(qa_script_buf + sl, sizeof(qa_script_buf) - sl, "0:%s,", line + 3);
            if (w > 0 && sl + (size_t)w < sizeof(qa_script_buf))
                sl += (size_t)w;
            else
                break;
        }
    }
    fclose(f);
    rt_log("qa autoplay: %s read: level %s -> %s, god %d, %u script bytes; profiles in profiles_qa", path,
           qa_level_from, qa_level_to[0] ? qa_level_to : "(unchanged)", qa_god_on, (unsigned)sl);
}

int qa_autoplay_active(void)
{
    qa_load();
    return qa_present;
}

const char *qa_autoplay_script(void)
{
    qa_load();
    return qa_script_buf[0] ? qa_script_buf : NULL;
}

int qa_god(void)
{
    qa_load();
    return qa_god_on;
}

/* "profiles/..." of the game's own paths into "profiles_qa/...": a folder of its own, emptied
 * at the first use, so that the run's profile is the only one and nothing of the user's
 * is listed, loaded or written. Returns 1 when it rewrote *rest. */
int qa_profiles_path(const char *root, const char *rest, char *out, size_t out_size)
{
    if (!qa_autoplay_active() || strncasecmp(rest, "profiles", 8) != 0 || (rest[8] != '/' && rest[8] != 0))
        return 0;
    static int prepared;
    char dir[1100];
    snprintf(dir, sizeof(dir), "%s/profiles_qa", root);
    if (!prepared) {
        prepared = 1;
        mkdir(dir, 0755);
        DIR *d = opendir(dir);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (e->d_name[0] == '.')
                    continue;
                char p[1300];
                snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
                unlink(p);
            }
            closedir(d);
        }
        rt_log("qa autoplay: profiles folder %s emptied", dir);
    }
    snprintf(out, out_size, "%s%s", dir, rest + 8);
    return 1;
}

/* PATCHES f_00494620: load a level (cdecl, the name: a buffer in the game's memory, "chop1.rfl").
 * The name goes to the log (the call count is small: a few per mission); with qa_level the
 * level named by qa_from loads as qa_level. */
int pun_level_load(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)c; (void)ecx; (void)eax; (void)ret;
    char *name = (char *)(g_mem + RD32(esp + 4u));
    char low[48];
    size_t i = 0;
    for (; i + 1 < sizeof(low) && name[i]; i++)
        low[i] = (char)tolower((unsigned char)name[i]);
    low[i] = 0;
    rt_log("level load: %s", low);   /* lower case: the game's table has both spellings (Chopa.rfl, chop1.rfl) */
    qa_load();
    if (qa_level_to[0] && !strcasecmp(name, qa_level_from)) {
        rt_log("qa autoplay: level %s loads as %s", name, qa_level_to);
        snprintf(name, 48, "%s", qa_level_to);
    }
    return 0;
}

/* Brazilian Portuguese, the port's fifth language (language setting LANG_PT_BR).
 *
 * The release carries English, French, Spanish and Italian as columns of its
 * tables (strings.tbl and the "En:"/"Fr:"... entries of levels.tbl, extras.tbl,
 * inter_voice.tbl...). Portuguese is not there and the user's files are never
 * changed: the game runs in English (column 0, English fonts, which carry every
 * Latin-1 letter) and, when its table parser has a file in memory, the English
 * text of each entry is replaced by ours from data/lang/pt_br.txt (shipped next
 * to the Mac build, app0:lang/ in the vpk). Keys: strings.tbl by its #id, the
 * other tables by the order of their "En:" entries (tools/lang/ptbr.py uses the
 * same rule and checks the file against the user's tables). An entry with no
 * translation stays English.
 *
 * Hook: BLOCK_HOOKS 0x005270B7 in f_00526F90 (the parser opens a file: buffer at
 * +0x00, file name at +0x08, size at +0x24), where both of its paths (the file
 * read into the parser's stack heap, or a slice of a preloaded packfile) meet. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif !defined(__vita__)
#include <unistd.h>
#endif

#include "runtime.h"
#include "settings.h"
#include "shim.h"
#include "lang.h"

typedef struct Entry {
    char *key;
    char *text;        /* Windows-1252, as the game's tables */
} Entry;

typedef struct Table {
    char name[32];
    Entry *e;
    int n, cap;
} Table;

#define MAX_TABLES 160   /* 7 global and 97 levels' text */
static Table tables[MAX_TABLES];
static int ntables;
static int loaded;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

int lang_ptbr(void) { return g_settings.language == LANG_PT_BR; }

/* UTF-8 to Windows-1252 (the game's font pages hold its 224 characters 0x20-0xFF). */
static const struct { unsigned cp; unsigned char b; } cp1252_hi[] = {
    { 0x20AC, 0x80 }, { 0x201A, 0x82 }, { 0x0192, 0x83 }, { 0x201E, 0x84 }, { 0x2026, 0x85 },
    { 0x2020, 0x86 }, { 0x2021, 0x87 }, { 0x02C6, 0x88 }, { 0x2030, 0x89 }, { 0x0160, 0x8A },
    { 0x2039, 0x8B }, { 0x0152, 0x8C }, { 0x017D, 0x8E }, { 0x2018, 0x91 }, { 0x2019, 0x92 },
    { 0x201C, 0x93 }, { 0x201D, 0x94 }, { 0x2022, 0x95 }, { 0x2013, 0x96 }, { 0x2014, 0x97 },
    { 0x02DC, 0x98 }, { 0x2122, 0x99 }, { 0x0161, 0x9A }, { 0x203A, 0x9B }, { 0x0153, 0x9C },
    { 0x017E, 0x9E }, { 0x0178, 0x9F },
};

char *lang_to_cp1252(const char *s)
{
    size_t n = strlen(s);
    char *out = malloc(n + 1), *o = out;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        unsigned cp = *p++;
        if (cp >= 0xC0) {
            int more = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : 1;
            cp &= 0x3Fu >> more;
            while (more-- && (*p & 0xC0) == 0x80)
                cp = (cp << 6) | (*p++ & 0x3Fu);
        }
        unsigned char b = '?';
        if (cp < 0x80 || (cp >= 0xA0 && cp <= 0xFF))
            b = (unsigned char)cp;
        else
            for (size_t i = 0; i < sizeof(cp1252_hi) / sizeof(cp1252_hi[0]); i++)
                if (cp1252_hi[i].cp == cp)
                    b = cp1252_hi[i].b;
        *o++ = (char)b;
    }
    *o = 0;
    return out;
}

static Table *table_get(const char *name, int create)
{
    for (int i = 0; i < ntables; i++)
        if (!strcasecmp(tables[i].name, name))
            return &tables[i];
    if (!create)
        return NULL;
    if (ntables == MAX_TABLES) {
        rt_log("lang: more than %d tables, [%s] left out", MAX_TABLES, name);
        return NULL;
    }
    Table *t = &tables[ntables++];
    snprintf(t->name, sizeof(t->name), "%s", name);
    return t;
}

static const char *table_find(const Table *t, const char *key, size_t klen)
{
    for (int i = 0; i < t->n; i++)
        if (strlen(t->e[i].key) == klen && !memcmp(t->e[i].key, key, klen))
            return t->e[i].text;
    return NULL;
}

static void lang_path(char *out, size_t size)
{
    const char *e = getenv("PUN_LANG_FILE");
    if (e && e[0]) {
        snprintf(out, size, "%s", e);
        return;
    }
#if defined(__vita__)
    snprintf(out, size, "app0:lang/pt_br.txt");
#else
    char exe[1024] = "";
#if defined(__APPLE__)
    uint32_t n = sizeof(exe);
    if (_NSGetExecutablePath(exe, &n) != 0)
        exe[0] = 0;
#else
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    exe[n > 0 ? n : 0] = 0;
#endif
    char *slash = strrchr(exe, '/');
    if (slash)
        slash[1] = 0;
    else
        exe[0] = 0;
    snprintf(out, size, "%slang/pt_br.txt", exe);
#endif
}

/* The folder of the pt-BR files (lang/ beside the executable, app0:lang on the
 * Vita, or PUN_LANG_FILE's), with its '/'. */
void lang_dir(char *out, size_t size)
{
    lang_path(out, size);
    char *slash = strrchr(out, '/');
    if (slash)
        slash[1] = 0;
    else
        out[0] = 0;
}

/* data/lang/pt_br.txt: "[table]" lines, then `key = "text"` lines (UTF-8). */
static void lang_load(void)
{
    if (loaded)
        return;
    loaded = 1;
    char path[1100];
    lang_path(path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) {
        rt_log("lang: %s not found, the text stays English", path);
        return;
    }
    char line[2048];
    Table *t = NULL;
    int count = 0;
    while (fgets(line, sizeof(line), f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t')
            s++;
        size_t n = strlen(s);
        while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t'))
            s[--n] = 0;
        if (!n || s[0] == '#')
            continue;
        if (s[0] == '[' && s[n - 1] == ']') {
            s[n - 1] = 0;
            t = table_get(s + 1, 1);
            continue;
        }
        char *eq = strchr(s, '='), *q1 = eq ? strchr(eq, '"') : NULL, *q2 = strrchr(s, '"');
        if (!t || !eq || !q1 || q2 == q1)
            continue;
        char *k = s, *ke = eq;
        while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t'))
            ke--;
        *ke = 0;
        *q2 = 0;
        if (t->n == t->cap) {
            t->cap = t->cap ? t->cap * 2 : 256;
            t->e = realloc(t->e, (size_t)t->cap * sizeof(Entry));
        }
        t->e[t->n].key = strdup(k);
        t->e[t->n].text = lang_to_cp1252(q1 + 1);
        t->n++;
        count++;
    }
    fclose(f);
    rt_log("lang: pt-BR, %d texts in %d tables from %s", count, ntables, path);
}

void lang_start(void)
{
    if (lang_ptbr())
        lang_load();
}

/* The kind of table: the column with the English and how its entries are keyed. */
enum { KEY_ORDINAL, KEY_HASH_ID, KEY_LINE_ID };

static int table_kind(const char *name, const char **column)
{
    size_t n = strlen(name);
    if (!strcasecmp(name, "strings.tbl")) {
        *column = "En:";
        return KEY_HASH_ID;            /* "#<id>" lines */
    }
    if (n > 9 && !strcasecmp(name + n - 9, "_text.tbl")) {
        *column = "Text:";
        return KEY_LINE_ID;            /* "<id> \"sound.wav\"" lines (a level's speech and prompts) */
    }
    *column = "En:";
    return KEY_ORDINAL;
}

/* The game text with our entries in place of the English ones. */
static char *rewrite(const Table *t, const char *src, size_t len, size_t *out_len, int *replaced, int *total)
{
    const char *column;
    int kind = table_kind(t->name, &column);
    size_t clen = strlen(column);
    size_t cap = len + len / 2 + 4096, o = 0;
    char *out = malloc(cap);
    char id[16] = "";
    int ordinal = 0;
    size_t i = 0;
#define PUT(p, n) do { size_t n_ = (n); if (o + n_ + 1 > cap) { cap = (o + n_) * 2; out = realloc(out, cap); } \
                       memcpy(out + o, (p), n_); o += n_; } while (0)
    while (i < len) {
        int line_start = i == 0 || src[i - 1] == '\n';
        /* strings.tbl: "#<digits>" alone on its line names the entries after it;
         * a level's text table: "<digits>" then blanks and a quote starts an entry. */
        if (line_start && ((kind == KEY_HASH_ID && src[i] == '#') ||
                           (kind == KEY_LINE_ID && src[i] >= '0' && src[i] <= '9'))) {
            size_t j = i + (kind == KEY_HASH_ID), k = 0;
            char d[16];
            while (j < len && src[j] >= '0' && src[j] <= '9' && k < sizeof(d) - 1)
                d[k++] = src[j++];
            size_t e = j;
            while (e < len && (src[e] == ' ' || src[e] == '\t'))
                e++;
            int ok = kind == KEY_HASH_ID ? (e == len || src[e] == '\r' || src[e] == '\n')
                                         : (e > j && e < len && src[e] == '"');
            if (k && ok) {
                d[k] = 0;
                memcpy(id, d, k + 1);
            }
        }
        if (src[i] == column[0] && i + clen <= len && !memcmp(src + i, column, clen)) {
            size_t j = i + clen;
            while (j < len && (src[j] == ' ' || src[j] == '\t' || src[j] == '\r' || src[j] == '\n'))
                j++;
            if (j < len && src[j] == '"') {
                size_t q = j + 1;
                while (q < len && src[q] != '"')
                    q++;
                if (q < len) {
                    char key[16];
                    if (kind == KEY_ORDINAL)
                        snprintf(key, sizeof(key), "%d", ordinal);
                    else
                        snprintf(key, sizeof(key), "%s", id);
                    ordinal++;
                    (*total)++;
                    const char *pt = key[0] ? table_find(t, key, strlen(key)) : NULL;
                    if (pt) {
                        PUT(src + i, j + 1 - i);
                        PUT(pt, strlen(pt));
                        (*replaced)++;
                    } else {
                        PUT(src + i, q - i);
                    }
                    PUT("\"", 1);
                    i = q + 1;
                    continue;
                }
            }
        }
        PUT(src + i, 1);
        i++;
    }
#undef PUT
    out[o] = 0;
    *out_len = o;
    return out;
}

/* Our buffers, freed once their parser has moved on (closed or reopened). */
static struct { uint32_t parser, buf; } live[16];

int pun_lang_parse_ready(Ctx *c)
{
    if (!lang_ptbr())
        return 0;
    uint32_t parser = c->r[6];   /* esi */
    uint32_t buf = RD32(parser), size = RD32(parser + 0x24u);
    if (!buf)
        return 0;
    char name[33];
    memcpy(name, g_mem + parser + 8u, 32);
    name[32] = 0;
    pthread_mutex_lock(&lock);
    lang_load();
    for (int i = 0; i < 16; i++)
        if (live[i].buf && RD32(live[i].parser) != live[i].buf) {
            heap_free(live[i].buf);
            live[i].buf = 0;
        }
    const Table *t = table_get(name, 0);
    if (!t) {
        pthread_mutex_unlock(&lock);
        return 0;
    }
    size_t len = strnlen((const char *)g_mem + buf, size);
    size_t out_len;
    int replaced = 0, total = 0;
    char *text = rewrite(t, (const char *)g_mem + buf, len, &out_len, &replaced, &total);
    uint32_t nb = heap_alloc((uint32_t)out_len + 1u);
    if (nb) {
        memcpy(g_mem + nb, text, out_len + 1);
        WR32(parser, nb);
        WR32(parser + 0x24u, (uint32_t)out_len);
        int slot = 0;
        for (int i = 0; i < 16; i++)
            if (!live[i].buf) { slot = i; break; }
        if (live[slot].buf)
            heap_free(live[slot].buf);
        live[slot].parser = parser;
        live[slot].buf = nb;
        rt_log("lang: %s, %d of %d texts in pt-BR", name, replaced, total);
    }
    free(text);
    pthread_mutex_unlock(&lock);
    return 0;
}

/* BLOCK_HOOKS 0x4A310C, in the table loader 0x4A30D0(name, text): the text is in
 * memory (a level's <level>_text.tbl, from its packfile) and goes to 0x5270D0,
 * which keeps no name for pun_lang_parse_ready. eax (the text) becomes our copy,
 * kept until the next one (the parse is over by then). */
int pun_lang_parse_memory(Ctx *c)
{
    static uint32_t last;
    if (!lang_ptbr())
        return 0;
    uint32_t buf = c->r[0], name_va = RD32(c->r[4] + 0x44u);
    if (!buf || !name_va)
        return 0;
    char name[64];
    snprintf(name, sizeof(name), "%s", (const char *)g_mem + name_va);
    const char *base = name;
    for (const char *p = name; *p; p++)
        if (*p == '/' || *p == '\\')
            base = p + 1;
    pthread_mutex_lock(&lock);
    lang_load();
    const Table *t = table_get(base, 0);
    if (t) {
        size_t out_len;
        int replaced = 0, total = 0;
        char *text = rewrite(t, (const char *)g_mem + buf, strlen((const char *)g_mem + buf),
                             &out_len, &replaced, &total);
        uint32_t nb = heap_alloc((uint32_t)out_len + 1u);
        if (nb) {
            memcpy(g_mem + nb, text, out_len + 1);
            if (last)
                heap_free(last);
            last = nb;
            c->r[0] = nb;
            rt_log("lang: %s, %d of %d texts in pt-BR", base, replaced, total);
        }
        free(text);
    }
    pthread_mutex_unlock(&lock);
    return 0;
}

/* PATCHES f_004DD530, XSTR(text, id) (cdecl): a string-table slot for id, or,
 * while the table is not loaded yet (the static constructors that name the menus'
 * items: War Zone, Armory, Options...), a slot holding the English default. Ours
 * replaces that default, then the game's code runs. */
int pun_lang_xstr(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)c; (void)ecx; (void)eax; (void)ret;
    static uint32_t guest_text[2048];
    int32_t id = (int32_t)RD32(esp + 8u);
    if (!lang_ptbr() || id < 0 || id >= 2048)
        return 0;
    pthread_mutex_lock(&lock);
    lang_load();
    if (!guest_text[id]) {
        const Table *t = table_get("strings.tbl", 0);
        char key[16];
        snprintf(key, sizeof(key), "%d", id);
        const char *pt = t ? table_find(t, key, strlen(key)) : NULL;
        if (pt)
            guest_text[id] = scratch_strdup(pt);
    }
    if (guest_text[id])
        WR32(esp + 4u, guest_text[id]);
    pthread_mutex_unlock(&lock);
    return 0;
}

/* The game's fonts (.vf2) draw every Latin-1 letter, but their kerning pairs
 * leave the accented ones out: "OPÇÕES" came out as "OP Ç Õ ES" in the title font,
 * where P-C or O-E are pulled together and P-Ç, Õ-E are not. Each accented letter
 * gets the pairs of its base letter (both sides) that it does not have.
 *
 * VF2 (version 2): header 0x40 bytes (+0x0C character count, +0x10 first
 * character, +0x20 kerning pair count); the pairs (first, second: character
 * index, s8 offset, pad), sorted by first; 16 bytes per character (+0x0C u16:
 * its first pair, 0xFFFF none); then two arrays of 4 bytes per character.
 *
 * BLOCK_HOOKS 0x00518CC5 in f_00518C50 (load a font): the file has just been read
 * into the block at esi (+0x18), edi bytes; the game sets its pointers after. The
 * block is made again, larger, from the same pool (0x00676A60). */
static int base_letter(int ch)
{
    static const char *const groups[] = {
        "A\xC0\xC1\xC2\xC3\xC4", "E\xC8\xC9\xCA\xCB", "I\xCC\xCD\xCE\xCF", "O\xD2\xD3\xD4\xD5\xD6",
        "U\xD9\xDA\xDB\xDC", "C\xC7", "N\xD1", "a\xE0\xE1\xE2\xE3\xE4", "e\xE8\xE9\xEA\xEB",
        "i\xEC\xED\xEE\xEF", "o\xF2\xF3\xF4\xF5\xF6", "u\xF9\xFA\xFB\xFC", "c\xE7", "n\xF1",
    };
    for (size_t g = 0; g < sizeof(groups) / sizeof(groups[0]); g++)
        for (const char *p = groups[g] + 1; *p; p++)
            if ((unsigned char)*p == ch)
                return (unsigned char)groups[g][0];
    return ch;
}

static int pair_cmp(const void *a, const void *b)
{
    const uint8_t *x = a, *y = b;
    return x[0] != y[0] ? x[0] - y[0] : x[1] - y[1];
}

#define FONT_POOL 0x676A60u
#define FONT_POOL_ALLOC 0x461470u   /* thiscall (size, 0) */

int pun_lang_font_loaded(Ctx *c)
{
    if (!lang_ptbr())
        return 0;
    uint32_t block = c->r[6], size = c->r[7];
    const uint8_t *f = g_mem + block + 0x18u;
    if (size < 0x40u || memcmp(f, "VFNT", 4) || RD32(block + 0x18u + 4u) != 2u)
        return 0;
    uint32_t n = RD32(block + 0x18u + 0x0Cu), first = RD32(block + 0x18u + 0x10u);
    uint32_t nk = RD32(block + 0x18u + 0x20u);
    uint32_t chars = 0x40u + nk * 4u;
    if (n == 0 || n > 256 || first > 255 || chars + n * 24u > size)
        return 0;
    uint8_t (*pairs)[4] = malloc((size_t)(nk + 1) * 64u * 4u);
    size_t np = 0, cap = (size_t)(nk + 1) * 64u;
    memcpy(pairs, f + 0x40, nk * 4u);
    np = nk;
    /* have[a][b]: the pair exists */
    static uint8_t have[256][256];
    memset(have, 0, sizeof(have));
    for (size_t i = 0; i < np; i++)
        have[pairs[i][0]][pairs[i][1]] = 1;
    size_t orig = np;
    for (uint32_t x = 0; x < n; x++) {
        int bx = base_letter((int)(x + first)) - (int)first;
        if (bx == (int)x || bx < 0 || bx >= (int)n)
            continue;
        for (size_t i = 0; i < orig && np < cap; i++) {
            if (pairs[i][0] == bx && !have[x][pairs[i][1]]) {
                uint8_t p[4] = { (uint8_t)x, pairs[i][1], pairs[i][2], pairs[i][3] };
                memcpy(pairs[np++], p, 4);
                have[x][pairs[i][1]] = 1;
            }
            if (pairs[i][1] == bx && !have[pairs[i][0]][x]) {
                uint8_t p[4] = { pairs[i][0], (uint8_t)x, pairs[i][2], pairs[i][3] };
                memcpy(pairs[np++], p, 4);
                have[pairs[i][0]][x] = 1;
            }
        }
    }
    /* accented next to accented: the pairs of their base letters */
    for (uint32_t x = 0; x < n; x++)
        for (uint32_t y = 0; y < n; y++) {
            int bx = base_letter((int)(x + first)) - (int)first, by = base_letter((int)(y + first)) - (int)first;
            if ((bx == (int)x && by == (int)y) || have[x][y] || bx < 0 || by < 0 || np >= cap)
                continue;
            for (size_t i = 0; i < orig; i++)
                if (pairs[i][0] == bx && pairs[i][1] == by) {
                    uint8_t p[4] = { (uint8_t)x, (uint8_t)y, pairs[i][2], pairs[i][3] };
                    memcpy(pairs[np++], p, 4);
                    have[x][y] = 1;
                    break;
                }
        }
    if (np == nk) {
        free(pairs);
        return 0;
    }
    qsort(pairs, np, 4, pair_cmp);
    uint32_t nsize = size + (uint32_t)(np - nk) * 4u;
    uint32_t a[2] = { nsize + 0x18u, 0 };
    c->r[1] = FONT_POOL;
    uint32_t nb = guest_call(c, FONT_POOL_ALLOC, 2, a);
    if (!nb) {
        free(pairs);
        return 0;
    }
    uint8_t *o = g_mem + nb + 0x18u;
    f = g_mem + block + 0x18u;
    memcpy(g_mem + nb, g_mem + block, 0x18u);
    memcpy(o, f, 0x40u);
    memcpy(o + 0x40, pairs, np * 4u);
    memcpy(o + 0x40 + np * 4u, f + chars, size - chars);
    WR32(nb + 0x18u + 0x20u, (uint32_t)np);
    uint8_t *ch = o + 0x40 + np * 4u;
    for (uint32_t x = 0; x < n; x++) {
        uint16_t idx = 0xFFFFu;
        for (size_t i = 0; i < np; i++)
            if (pairs[i][0] == x) { idx = (uint16_t)i; break; }
        memcpy(ch + x * 16u + 12u, &idx, 2);
    }
    free(pairs);
    c->r[6] = nb;
    c->r[7] = nsize;
    rt_log("lang: font kerning, %u pairs + %u for the accented letters", nk, (uint32_t)(np - nk));
    return 0;
}

/* Key names: f_0046CE30(scan code) returns the game's literal for the key, never a
 * table text ("Up", "Space", "Pad 1"...): in pt-BR the ones that have a name of ours.
 * Keyed by the address of the game's literal; the switch is read from the image
 * (a byte index at 0x0046D210, a jump table at 0x0046D090, each case
 * "mov eax, literal; ret"). PATCHES 0x0046CE30; declines in the other languages. */
static const struct { uint32_t va; const char *pt; } key_names[] = {
    { 0x5FADDCu, "Espa\xE7o" },   { 0x5FAD68u, "Cima" },      { 0x5FAD60u, "Baixo" },
    { 0x5FAD58u, "Esq." },    { 0x5FAD50u, "Dir." },   { 0x5FADCCu, "CtrlE" },
    { 0x5FADC4u, "CtrlD" },   { 0x5FADBCu, "ShiftE" }, { 0x5FADB4u, "ShiftD" },
    { 0x5FADA8u, "Bksp" },   { 0x5FAD2Cu, "PrtSc" },     { 0x5FACF4u, "NumEnt" },
    { 0x5FAD1Cu, "Num -" },       { 0x5FAD14u, "Num +" },     { 0x5FAD0Cu, "Num ." },
    { 0x5FAD04u, "Num /" },       { 0x5FACFCu, "Num *" },     { 0x5FACECu, "Num 0" },
    { 0x5FACE4u, "Num 1" },       { 0x5FACDCu, "Num 2" },     { 0x5FACD4u, "Num 3" },
    { 0x5FACCCu, "Num 4" },       { 0x5FACC4u, "Num 5" },     { 0x5FACBCu, "Num 6" },
    { 0x5FACB4u, "Num 7" },       { 0x5FACACu, "Num 8" },     { 0x5FACA4u, "Num 9" },
};

int pun_lang_key_name(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)c; (void)ecx; (void)eax;
    if (!lang_ptbr())
        return 0;
    uint32_t i = RD32(esp + 4u) - 1u;
    if (i > 0xD2u)
        return 0;
    uint32_t target = RD32(0x46D090u + 4u * g_mem[0x46D210u + i]);
    if (g_mem[target] != 0xB8u)
        return 0;
    uint32_t lit = RD32(target + 1u);
    static uint32_t guest[sizeof(key_names) / sizeof(key_names[0])];
    for (size_t k = 0; k < sizeof(key_names) / sizeof(key_names[0]); k++)
        if (key_names[k].va == lit) {
            if (!guest[k])
                guest[k] = scratch_strdup(key_names[k].pt);
            *ret = ((uint64_t)(esp + 4u) << 32) | guest[k];   /* cdecl: ret */
            return 1;
        }
    return 0;
}

/* The help bar of the controls screen (f_00479xxx) puts the game's literals in
 * place, never a table text: "Arrow Keys:" is the only one with a word in it. Our
 * text goes over it while pt-BR is on (it fits), the English back otherwise. */
static const struct { uint32_t va; uint32_t cap; const char *pt; } literals[] = {
    { 0x5FBB40u, 11u, "Setas:" },
};

void lang_literals(int on)
{
    static char saved[sizeof(literals) / sizeof(literals[0])][16];
    static int applied;
    if (on == applied)
        return;
    for (size_t k = 0; k < sizeof(literals) / sizeof(literals[0]); k++) {
        char *p = (char *)g_mem + literals[k].va;
        if (on) {
            memcpy(saved[k], p, literals[k].cap + 1u);
            memset(p, 0, literals[k].cap + 1u);
            memcpy(p, literals[k].pt, strlen(literals[k].pt));
        } else {
            memcpy(p, saved[k], literals[k].cap + 1u);
        }
    }
    applied = on;
}

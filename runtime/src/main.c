/* Loads pun.exe into guest memory, wires imports to host thunks, and runs it. */
#include "runtime.h"
#include "install.h"
#if defined(__vita__)
#include <psp2/io/stat.h>
#include "vita_bootui.h"
#endif

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char g_game_dir[1024];

static Ctx g_ctx;

/* ---- logging ------------------------------------------------------------ */

static FILE *log_file;

void platform_shutdown(void);

uint32_t win32_perf_counter_ms(void);

static double log_time(void)
{
    return (double)win32_perf_counter_ms() / 1000.0;
}

/* One line per call, whole lines even from several threads. The log file is
 * buffered and written out at most every 250 ms (on the Vita every write is a
 * slow call into the file system) and at once for fatal errors (rt_log_flush).
 * The Vita has no console: stderr only on the desktop. */
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;
static double log_flushed_at;

void rt_log_flush(void)
{
    pthread_mutex_lock(&log_lock);
    if (log_file)
        fflush(log_file);
    pthread_mutex_unlock(&log_lock);
}

/* Everything logged so far on disk, now: flushed, closed and opened again to append (on the
 * Vita, and in Vita3K, a flushed file can still show as empty until it is closed). */
void rt_log_sync(void)
{
    pthread_mutex_lock(&log_lock);
    if (log_file) {
        fflush(log_file);
#if defined(__vita__)
        fclose(log_file);
        log_file = fopen("ux0:data/punisher/punisher.log", "a");
        if (log_file)
            setvbuf(log_file, NULL, _IOFBF, 64 * 1024);
#endif
    }
    pthread_mutex_unlock(&log_lock);
}

/* The input script's "wait=TEXT": the next log line holding TEXT (platform_common.c). */
char g_log_wait[128];
volatile int g_log_wait_hit;

void rt_log(const char *fmt, ...)
{
    char line[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (g_log_wait[0] && strstr(line, g_log_wait))
        g_log_wait_hit = 1;
    double t = log_time();
    pthread_mutex_lock(&log_lock);
#if !defined(__vita__)
    fprintf(stderr, "[%7.3f] %s\n", t, line);
#endif
    if (log_file) {
        fprintf(log_file, "[%7.3f] %s\n", t, line);
        if (t - log_flushed_at >= 0.25) {
            fflush(log_file);
            log_flushed_at = t;
        }
    }
    pthread_mutex_unlock(&log_lock);
}

void rt_fatal(Ctx *c, const char *fmt, ...)
{
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    rt_log("FATAL: %s", msg);
    if (c) {
        rt_log("  eax=%08X ecx=%08X edx=%08X ebx=%08X", c->r[0], c->r[1], c->r[2], c->r[3]);
        rt_log("  esp=%08X ebp=%08X esi=%08X edi=%08X", c->r[4], c->r[5], c->r[6], c->r[7]);
        rt_log("  stack:");
        for (uint32_t i = 0; i < 16u; i++) {
            uint32_t a = c->r[4] + i * 4u;
            if (a < GUEST_STACK_BASE || a >= GUEST_STACK_BASE + GUEST_STACK_SIZE)
                break;
            rt_log("    [esp+%02X] %08X", i * 4u, RD32(a));
        }
    }
    rt_log_flush();
    platform_shutdown();
    exit(1);
}

void rt_missing_import(Ctx *c, const char *name)
{
    rt_fatal(c, "import not implemented: %s (called from %08X)", name, RD32(c->r[4]));
}

/* ---- thunks ------------------------------------------------------------- */

static GuestFn thunk_fns[THUNK_MAX];
static const char *thunk_names[THUNK_MAX];
static uint32_t thunk_count;

/* Call thunk `i` with eax, ecx and esp already stored in the context (what
 * rt_dispatch does for a thunk address, without the range check and lookup). */
/* PUN_LOG_CALLS=T: log every host call (imports, COM methods) from T seconds
 * after start for 100 ms (diagnostics). */
static double log_calls_at = -1.0;

static void log_call(uint32_t i);

static uint64_t thunk_run(Ctx *c, uint32_t i)
{
    const uint32_t target = THUNK_BASE + i * THUNK_STRIDE;
    if (log_calls_at >= 0.0)
        log_call(i);
#ifdef PUN_PROFILE
    uint32_t prof_prev = c->prof->cur;
    c->prof->cur = target;
#endif
    g_current_thunk = target;
    thunk_fns[i](c);
#ifdef PUN_PROFILE
    c->prof->cur = prof_prev;
#endif
    return ((uint64_t)c->r[4] << 32) | c->r[0];
}

/* Dispatch entries for the first THUNK_FAST_MAX thunks, cached by indirect call
 * sites like the entries of generated functions: `fast` is a per-thunk entry with
 * the GuestFastFn convention (the thunk index is a constant in it). */
#define THUNK_FAST_MAX 1024u
#define TF1(n)                                                                  \
    static uint64_t thunk_fast_##n(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax) \
    {                                                                           \
        c->r[0] = eax;                                                          \
        c->r[1] = ecx;                                                          \
        c->r[4] = esp;                                                          \
        return thunk_run(c, 0##n);                                              \
    }
#define TF8(n) TF1(n##0) TF1(n##1) TF1(n##2) TF1(n##3) TF1(n##4) TF1(n##5) TF1(n##6) TF1(n##7)
#define TF64(n) TF8(n##0) TF8(n##1) TF8(n##2) TF8(n##3) TF8(n##4) TF8(n##5) TF8(n##6) TF8(n##7)
#define TF512(n) TF64(n##0) TF64(n##1) TF64(n##2) TF64(n##3) TF64(n##4) TF64(n##5) TF64(n##6) TF64(n##7)
TF512(0)
TF512(1)
#define TP1(n) thunk_fast_##n,
#define TP8(n) TP1(n##0) TP1(n##1) TP1(n##2) TP1(n##3) TP1(n##4) TP1(n##5) TP1(n##6) TP1(n##7)
#define TP64(n) TP8(n##0) TP8(n##1) TP8(n##2) TP8(n##3) TP8(n##4) TP8(n##5) TP8(n##6) TP8(n##7)
#define TP512(n) TP64(n##0) TP64(n##1) TP64(n##2) TP64(n##3) TP64(n##4) TP64(n##5) TP64(n##6) TP64(n##7)
static const GuestFastFn thunk_fast[THUNK_FAST_MAX] = {TP512(0) TP512(1)};
static GuestFunc thunk_entries[THUNK_FAST_MAX];

static uint32_t thunk_add(GuestFn fn, const char *name)
{
    if (thunk_count == THUNK_MAX)
        rt_fatal(NULL, "too many host thunks");
    uint32_t i = thunk_count;
    uint32_t addr = THUNK_BASE + i * THUNK_STRIDE;
    thunk_fns[i] = fn;
    thunk_names[i] = name;
    if (i < THUNK_FAST_MAX) {
        thunk_entries[i].fn = fn;
        thunk_entries[i].fast = thunk_fast[i];
        thunk_entries[i].addr = addr;
    }
    thunk_count = i + 1u;
    return addr;
}

uint32_t thunk_register(GuestFn fn, const char *name)
{
    for (uint32_t i = 0; i < thunk_count; i++)
        if (thunk_fns[i] == fn)
            return THUNK_BASE + i * THUNK_STRIDE;
    return thunk_add(fn, name);
}

uint32_t thunk_register_unique(GuestFn fn, const char *name)
{
    return thunk_add(fn, name);
}

void thunk_set_fast(GuestFn fn, GuestFastFn fast)
{
#ifndef PUN_PROFILE
    for (uint32_t i = 0; i < thunk_count && i < THUNK_FAST_MAX; i++)
        if (thunk_fns[i] == fn)
            thunk_entries[i].fast = fast;
#else
    (void)fn;
    (void)fast;
#endif
}

GuestFn thunk_lookup(uint32_t addr)
{
    uint32_t i = (addr - THUNK_BASE) / THUNK_STRIDE;
    return i < thunk_count ? thunk_fns[i] : NULL;
}

const GuestFunc *thunk_entry(uint32_t addr)
{
    uint32_t i = (addr - THUNK_BASE) / THUNK_STRIDE;
    return i < thunk_count && i < THUNK_FAST_MAX ? &thunk_entries[i] : NULL;
}

const char *thunk_name(uint32_t addr)
{
    uint32_t i = (addr - THUNK_BASE) / THUNK_STRIDE;
    return i < thunk_count ? thunk_names[i] : "?";
}

/* ---- guest calls -------------------------------------------------------- */

uint32_t guest_call(Ctx *c, uint32_t fn, int nargs, const uint32_t *args)
{
    uint32_t saved[8];
    memcpy(saved, c->r, sizeof(saved));
    uint32_t esp = c->r[4];
    for (int i = nargs - 1; i >= 0; i--) {
        esp -= 4u;
        WR32(esp, args[i]);
    }
    esp -= 4u;
    WR32(esp, GUEST_RETURN_MAGIC);
    c->r[4] = esp;
    rt_dispatch(c, fn);
    uint32_t ret = c->r[0];
    memcpy(c->r, saved, sizeof(saved));
    return ret;
}

/* ---- PE loader ---------------------------------------------------------- */

static uint8_t *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)n);
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return buf;
}

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

uint32_t shim_import_data(const char *dll, const char *name);

/* The pun.exe the port was recompiled from (US 1.0, 2605056 bytes, sha1
 * 29c68e54...): its code is gone (it runs as C), but its data sections are read
 * from the file at start, and the recompiled code assumes them. Two FNV-1a 64
 * fingerprints: the whole file, and the sections that are not code. The large
 * address aware flag (one bit of the header, set by the Extended Cut installer)
 * is ignored in both. The Gore Patch's US exe is this very file; a UK/EU exe
 * (2719744 bytes) is another build. */
#define EXE_SIZE 2605056u
#define EXE_FULL 0xEB5B16D00ACE10B9ull
#define EXE_DATA 0x5B81CBD94885AD1Cull

static uint64_t fnv64(uint64_t h, const uint8_t *p, size_t n)
{
    while (n--)
        h = (h ^ *p++) * 0x100000001B3ull;
    return h;
}

void platform_exe_error(const char *en, const char *pt);

static void check_exe(const char *path, uint8_t *d, size_t size)
{
    uint64_t full = 0, data = 0;
    uint32_t pe = size > 0x40 ? rd32(d + 0x3C) : 0;
    if (pe && pe + 24u < size && !memcmp(d + pe, "PE\0\0", 4)) {
        uint8_t laa = d[pe + 4u + 18u];
        d[pe + 4u + 18u] = (uint8_t)(laa & ~0x20u);
        full = fnv64(0xCBF29CE484222325ull, d, size);
        uint16_t nsec = rd16(d + pe + 6u), opt_size = rd16(d + pe + 20u);
        uint32_t sh = pe + 24u + opt_size;
        data = 0xCBF29CE484222325ull;
        for (uint16_t i = 0; i < nsec && sh + 40u <= size; i++, sh += 40u) {
            uint32_t raw_size = rd32(d + sh + 16u), raw_off = rd32(d + sh + 20u), flags = rd32(d + sh + 36u);
            if (!(flags & 0x20000000u) && raw_off <= size && raw_size <= size - raw_off)
                data = fnv64(data, d + raw_off, raw_size);
        }
        d[pe + 4u + 18u] = laa;
    }
    if (size == EXE_SIZE && full == EXE_FULL) {
        rt_log("pun.exe: the US 1.0 build the port is made from (%s)", path);
        return;
    }
    if (data == EXE_DATA) {
        rt_log("pun.exe: %s has the US 1.0 data but other code (a patched exe: %u bytes, fingerprint %016llX). "
               "The port runs its own recompiled code: the exe's code changes have no effect.",
               path, (unsigned)size, (unsigned long long)full);
        return;
    }
    char en[900], pt[900];
    snprintf(en, sizeof(en),
             "%s is not the pun.exe this port was made from (the original US release, %u bytes). "
             "Yours has %u bytes (fingerprint %016llX): another release (UK/EU?) or a modded exe. "
             "The port runs its own copy of the game's code, so it cannot use it: put the US pun.exe "
             "back in the game folder (the Gore Patch's US pun.exe is the same file). "
             "A mod's tables and archives (dvd_pc) go in the mods folder instead; see docs/VITA.md.",
             path, EXE_SIZE, (unsigned)size, (unsigned long long)full);
    snprintf(pt, sizeof(pt),
             "%s n\xE3o \xE9 o pun.exe do qual o port foi feito (o original da vers\xE3o americana, %u bytes). "
             "O seu tem %u bytes (impress\xE3o %016llX): outra vers\xE3o (UK/EU?) ou um exe modificado. "
             "O port roda a sua pr\xF3pria c\xF3pia do c\xF3" "digo do jogo e n\xE3o consegue us\xE1-lo: ponha o pun.exe americano "
             "de volta na pasta do jogo (o pun.exe US do Gore Patch \xE9 o mesmo arquivo). "
             "Tabelas e arquivos de um mod (dvd_pc) v\xE3o na pasta mods; veja docs/VITA.md.",
             path, EXE_SIZE, (unsigned)size, (unsigned long long)full);
    rt_log("FATAL: %s", en);
    platform_exe_error(en, pt);
}

static uint32_t load_exe(const char *path)
{
    size_t size;
    uint8_t *d = read_file(path, &size);
    if (!d)
        rt_fatal(NULL, "cannot read %s", path);
    check_exe(path, d, size);
    uint32_t pe = rd32(d + 0x3C);
    if (memcmp(d + pe, "PE\0\0", 4) != 0)
        rt_fatal(NULL, "%s is not a PE file", path);
    uint32_t coff = pe + 4u;
    uint16_t nsec = rd16(d + coff + 2u);
    uint16_t opt_size = rd16(d + coff + 16u);
    uint32_t opt = coff + 20u;
    uint32_t entry = rd32(d + opt + 16u);
    uint32_t base = rd32(d + opt + 28u);
    uint32_t hdr_size = rd32(d + opt + 60u);
    if (base != GUEST_IMAGE_BASE)
        rt_fatal(NULL, "unexpected image base %08X", base);
    memcpy(g_mem + base, d, hdr_size);
    uint32_t sh = opt + opt_size;
    for (uint16_t i = 0; i < nsec; i++, sh += 40u) {
        uint32_t vsize = rd32(d + sh + 8u);
        uint32_t va = rd32(d + sh + 12u);
        uint32_t raw_size = rd32(d + sh + 16u);
        uint32_t raw_off = rd32(d + sh + 20u);
        uint32_t n = raw_size < vsize || !vsize ? raw_size : vsize;
        memset(g_mem + base + va, 0, vsize > raw_size ? vsize : raw_size);
        memcpy(g_mem + base + va, d + raw_off, n);
    }
    free(d);

    /* Point every IAT slot at the host implementation's thunk, or at the
     * variable for the imports that are data (msvcrt's _iob...). */
    for (uint32_t i = 0; i < g_guest_import_count; i++) {
        const GuestImport *imp = &g_guest_imports[i];
        uint32_t data = shim_import_data(imp->dll, imp->name);
        WR32(imp->slot, data ? data : thunk_register(imp->fn, imp->name));
    }
    return base + entry;
}

/* Thread information block: SEH chain head, stack bounds, self pointer. */
uint32_t thread_setup_tib(Ctx *c, uint32_t stack_lo, uint32_t stack_hi)
{
    uint32_t tib = heap_alloc(0x1000);
    memset(g_mem + tib, 0, 0x1000);
    WR32(tib + 0x00u, 0xFFFFFFFFu);
    WR32(tib + 0x04u, stack_hi);
    WR32(tib + 0x08u, stack_lo);
    WR32(tib + 0x18u, tib);
    c->fs_base = tib;
    return tib;
}

extern void win32_init(int argc, char **argv);
uint32_t shim_import_data(const char *dll, const char *name);

void rt_log_thunk_call(uint32_t addr)
{
    if (log_calls_at >= 0.0)
        log_call((addr - THUNK_BASE) / THUNK_STRIDE);
}

static void log_call(uint32_t i)
{
    double t = log_time();
    if (t >= log_calls_at && t < log_calls_at + 0.1)
        rt_log("call %s", thunk_names[i]);
}

/* Diagnostic entry probes (PUN_PROBES at configure time): log the call. */
void rt_probe(Ctx *c, uint32_t func)
{
    rt_log("probe %08X: ret=%08X ecx=%08X args %08X %08X %08X", func, RD32(c->r[4]), c->r[1],
           RD32(c->r[4] + 4u), RD32(c->r[4] + 8u), RD32(c->r[4] + 12u));
}

#if defined(__vita__)
/* No usable install: a full-screen message (English, and the player's language), a button
 * press, and the game closes. Does not return. */
static void install_failed(const InstallResult *r) __attribute__((noreturn));
static void install_failed(const InstallResult *r)
{
    char en[2400], pt[2400], found[1100], found_pt[1100], miss_pt[300], short_en[200], short_pt[200];
    if (!r->exe) {
        snprintf(found, sizeof(found), "no pun.exe in ux0:data/punisher/pc or ux0:data/punisher");
        snprintf(found_pt, sizeof(found_pt), "nenhum pun.exe em ux0:data/punisher/pc ou ux0:data/punisher");
        snprintf(short_en, sizeof(short_en), "Game data not found");
        snprintf(short_pt, sizeof(short_pt), "Dados do jogo n\xE3o encontrados");
    } else {
        snprintf(found, sizeof(found), "pun.exe in %s, but %s", r->dir,
                 r->data_dir ? "dvd_pc/data/ lacks" : "no dvd_pc/data/ with");
        snprintf(found_pt, sizeof(found_pt), "pun.exe em %s, mas %s", r->dir,
                 r->data_dir ? "faltam em dvd_pc/data/" : "n\xE3o h\xE1 dvd_pc/data/ com");
        snprintf(short_en, sizeof(short_en), "Game data incomplete");
        snprintf(short_pt, sizeof(short_pt), "Dados do jogo incompletos");
    }
    char miss[300] = "";
    miss_pt[0] = 0;
    if (r->exe)
    {
        snprintf(miss_pt, sizeof(miss_pt), " %s", r->missing);
        if (r->n_missing > 4)
            snprintf(miss_pt + strlen(miss_pt), sizeof(miss_pt) - strlen(miss_pt), " e mais %d", r->n_missing - 4);
        snprintf(miss, sizeof(miss), " %s", r->missing);
        if (r->n_missing > 4)
            snprintf(miss + strlen(miss), sizeof(miss) - strlen(miss), " and %d more", r->n_missing - 4);
    }
    snprintf(en, sizeof(en),
             "Copy your own PC installation of the game to ux0:data/punisher/pc/ so that these exist:\n"
             "ux0:data/punisher/pc/pun.exe\nux0:data/punisher/pc/dvd_pc/data/ (misc.vpp, tables.vpp, audio.vpp...)\n"
             "Found: %s%s.\nDetails: ux0:data/punisher/punisher.log", found, miss);
    snprintf(pt, sizeof(pt),
             "Copie a sua instala\xE7\xE3o do jogo de PC para ux0:data/punisher/pc/ de modo que existam:\n"
             "ux0:data/punisher/pc/pun.exe\nux0:data/punisher/pc/dvd_pc/data/ (misc.vpp, tables.vpp, audio.vpp...)\n"
             "Encontrado: %s%s.\nDetalhes: ux0:data/punisher/punisher.log", found_pt, miss_pt);
    rt_log("install: showing the message \"%s\"; the game closes after a button", short_en);
    rt_log_sync();
    vita_bootui_message(short_en, short_pt, en, pt);
}
#endif

int main(int argc, char **argv)
{
    const char *dir = getenv("PUN_DIR");
    if (argc > 1)
        dir = argv[1];
#if defined(__vita__)
    sceIoMkdir("ux0:data/punisher", 0777);   /* the log needs it, whatever the install looks like */
    log_file = fopen("ux0:data/punisher/punisher.log", "w");
    if (log_file)
        setvbuf(log_file, NULL, _IOFBF, 64 * 1024);
    InstallResult inst;
    if (!dir) {
        if (!install_find(&inst)) {
            install_failed(&inst);   /* does not return */
        }
        dir = inst.dir;
        g_data_flat = inst.flat;
    }
#else
    if (!dir)
        dir = ".";
    log_file = fopen(getenv("PUN_LOG") ? getenv("PUN_LOG") : "punisher.log", "w");
#endif
    snprintf(g_game_dir, sizeof(g_game_dir), "%s", dir);
#if !defined(__vita__)
    if (log_file)
        setvbuf(log_file, NULL, _IOFBF, 64 * 1024);
#endif

    mem_init();
    mem_report("start");
    if (getenv("PUN_LOG_CALLS"))
        log_calls_at = atof(getenv("PUN_LOG_CALLS"));
    char exe[1100];
    snprintf(exe, sizeof(exe), "%s/pun.exe", g_game_dir);
    uint32_t entry = load_exe(exe);
    rt_log("loaded %s, entry %08X, %u functions, %u imports", exe, entry, g_guest_func_count, g_guest_import_count);

#ifdef PUN_PROFILE
    rt_prof_start();
#endif
    Ctx *c = &g_ctx;
#ifdef PUN_PROFILE
    c->prof = &rt_prof_main;
#endif
    rt_fninit(c);
    thread_setup_tib(c, GUEST_STACK_BASE, GUEST_STACK_BASE + GUEST_STACK_SIZE);
    c->r[4] = GUEST_STACK_BASE + GUEST_STACK_SIZE - 64u;
    win32_init(argc, argv);

    c->r[4] -= 4u;
    WR32(c->r[4], GUEST_RETURN_MAGIC);
    rt_dispatch(c, entry);
    rt_log("guest entry point returned, eax=%08X", c->r[0]);
    return (int)c->r[0];
}

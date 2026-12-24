/* Render thread: records the renderer's GL calls and replays them on another
 * core (see render_queue.h).
 *
 * Commands go into per-frame slots (two: the frame being recorded and the one
 * being executed). A slot owns chained chunks of command records (function +
 * arguments) and two chained data arenas (copied payloads, streamed vertices).
 * The game thread publishes the number of commands recorded so far; the render
 * thread executes up to that number, so recording never takes a lock. A frame's
 * slot is reused only after the render thread has executed it.
 */
#include "platform.h"
#include "runtime.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(__APPLE__)
#define GL_SILENCE_DEPRECATION
#include <OpenGL/gl.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#elif defined(__vita__)
#include <vitaGL.h>
#include <psp2/gxm.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#else
#include <GL/gl.h>
#include <pthread.h>
#include <semaphore.h>
#endif

#define RQ_NO_REDIRECT
#include "render_queue.h"
#include "rprof.h"
#include "render_backend.h"

int rq_on;

/* ---- semaphores and the thread ------------------------------------------------ */

#if defined(__vita__)
typedef SceUID Sema;
static void sema_init(Sema *s, const char *name) { *s = sceKernelCreateSema(name, 0, 0, 0x7FFFFFFF, NULL); }
static void sema_signal(Sema *s) { sceKernelSignalSema(*s, 1); }
static void sema_wait(Sema *s) { sceKernelWaitSema(*s, 1, NULL); }
#elif defined(__APPLE__)
typedef dispatch_semaphore_t Sema;
static void sema_init(Sema *s, const char *name) { (void)name; *s = dispatch_semaphore_create(0); }
static void sema_signal(Sema *s) { dispatch_semaphore_signal(*s); }
static void sema_wait(Sema *s) { dispatch_semaphore_wait(*s, DISPATCH_TIME_FOREVER); }
#else
typedef sem_t Sema;
static void sema_init(Sema *s, const char *name) { (void)name; sem_init(s, 0, 0); }
static void sema_signal(Sema *s) { sem_post(s); }
static void sema_wait(Sema *s) { while (sem_wait(s) != 0) {} }
#endif

/* The game thread's wait: on macOS the main thread also runs the main queue,
 * which the GL thread's buffer swap may need (window updates). */
static void sema_wait_game(Sema *s)
{
#if defined(__APPLE__)
    while (dispatch_semaphore_wait(*s, dispatch_time(DISPATCH_TIME_NOW, 2000000)) != 0)
        platform_service_main();
#else
    sema_wait(s);
#endif
}

/* ---- memory ------------------------------------------------------------------ */

typedef RqChunk Chunk;   /* rq_fast.h (rq_begin_fast) */
_Static_assert(RQ_MAX_ARGS == RQ_FAST_MAX_ARGS, "rq_fast.h argument limit");

static Chunk *chunk_new(size_t cap)
{
    /* 16-byte aligned (memalign is not on every libc), the block's own address
     * kept before it for chunk_free. */
    uint8_t *raw = malloc(sizeof(Chunk) + cap + 16u + sizeof(void *));
    if (!raw)
        rt_fatal(NULL, "render queue: out of memory (%zu bytes)", cap);
    uint8_t *p = raw + sizeof(void *);
    Chunk *c = (Chunk *)(void *)(p + ((16u - ((uintptr_t)p & 15u)) & 15u));
    memcpy((uint8_t *)c - sizeof(void *), &raw, sizeof(void *));
    c->next = NULL;
    c->cap = cap;
    c->used = 0;
    return c;
}

static void chunk_free(Chunk *c)
{
    void *raw;
    memcpy(&raw, (uint8_t *)c - sizeof(void *), sizeof(void *));
    free(raw);
}

/* A chain of chunks used as one bump allocator; reset keeps the chunks. */
typedef struct Arena {
    Chunk *first, *cur;
    size_t chunk_size;
    size_t total;      /* bytes of all its chunks */
} Arena;

/* Bytes of chunks an arena may hold before the game thread waits for the render
 * thread instead of allocating more (Vita: the host heap has little to spare; a
 * loading frame records tens of MiB of texture uploads). Unbounded elsewhere. */
#if defined(__vita__)
#define ARENA_CAP (4u << 20)
#else
#define ARENA_CAP ((size_t)-1)
#endif
static uint32_t cap_waits;      /* back-pressure waits, logged */
static size_t arena_peak;       /* the most chunk bytes held by all arenas, logged */
static size_t arena_bytes;      /* now */

static Chunk *arena_chunk_new(Arena *a, size_t cap)
{
    Chunk *c = chunk_new(cap);
    a->total += cap;
    arena_bytes += cap;
    if (arena_bytes > arena_peak)
        arena_peak = arena_bytes;
    return c;
}

static void arena_reset(Arena *a)
{
    a->cur = a->first;
    a->cur->used = 0;
#if defined(__vita__)
    /* Chunks made for one oversized payload (a big texture upload), and chunks
     * past the cap, go back to the heap once their frame has been executed. */
    for (Chunk **pc = &a->first->next; *pc;) {
        Chunk *c = *pc;
        if (c->cap > a->chunk_size || a->total > ARENA_CAP) {
            *pc = c->next;
            a->total -= c->cap;
            arena_bytes -= c->cap;
            chunk_free(c);
        } else
            pc = &c->next;
    }
#endif
}

static void wait_all_executed(void);

/* Makes room for n bytes at a->cur (moving on or chaining a new chunk). */
static uint8_t *arena_room(Arena *a, size_t n)
{
    Chunk *c = a->cur;
    if (c->cap - c->used >= n)
        return c->mem + c->used;
    if (c->next && c->next->cap >= n) {
        c = c->next;
    } else if (a->total + (n > a->chunk_size ? n : a->chunk_size) > ARENA_CAP && a->first != c) {
        /* Back-pressure: once the render thread has executed every command
         * recorded so far, only a->cur can hold data still to be referenced (what
         * the caller took since its last command: a payload never spans chunks).
         * The others are moved after it and reused. */
        wait_all_executed();
        cap_waits++;
        Chunk *last = a->first;
        while (last->next)
            last = last->next;
        Chunk *rest = a->first;          /* first .. the chunk before c */
        Chunk *before = rest;
        while (before->next != c)
            before = before->next;
        before->next = NULL;
        last->next = rest;               /* c .. last, then first .. before */
        if (last == c)
            c->next = rest;
        a->first = c;
        /* The next chunk with room for n, freeing the reused ones too small. */
        Chunk **pn = &c->next;
        while (*pn && (*pn)->cap < n) {
            Chunk *small = *pn;
            *pn = small->next;
            a->total -= small->cap;
            arena_bytes -= small->cap;
            chunk_free(small);
        }
        if (*pn) {
            c = *pn;
        } else {
            Chunk *nc = arena_chunk_new(a, n > a->chunk_size ? n : a->chunk_size);
            nc->next = NULL;
            *pn = nc;
            c = nc;
        }
    } else {
        Chunk *nc = arena_chunk_new(a, n > a->chunk_size ? n : a->chunk_size);
        nc->next = c->next;
        c->next = nc;
        c = nc;
    }
    c->used = 0;
    a->cur = c;
    return c->mem;
}

#define CMD_CHUNK (256u << 10)
#define DATA_CHUNK (2u << 20)
#define VTX_CHUNK (4u << 20)
#define NSLOTS 2u

typedef void (*CmdFn)(const void *args);
typedef RqCmdHdr CmdHdr;

typedef struct Slot {
    Chunk *cmd_first;
    Arena data, vtx;
} Slot;

static Slot slots[NSLOTS];

/* Game thread recording state. */
RqChunk *rq_rec_chunk;
uint64_t rq_rec_cmds;          /* commands recorded */
static uint32_t rec_frame;     /* frame being recorded */
static size_t vtx_reserved;

/* Shared counters. */
static _Atomic uint64_t pub_cmds;      /* commands the render thread may execute */
static _Atomic uint64_t done_cmds;     /* executed (updated when the render thread catches up) */
static _Atomic uint32_t done_frames;   /* frames fully executed */
static _Atomic int render_idle;        /* the render thread is (about to be) waiting for work */
static _Atomic int game_waiting;
static _Atomic uint64_t busy_us, busy_total_us;
static Sema render_sema, game_sema;
static int started;

/* Markers compared by the render thread (never called). */
static void cmd_end_frame(const void *a) { (void)a; }
static void cmd_exit(const void *a) { (void)a; }

static void *rq_cmd(CmdFn fn, uint32_t args)
{
    uint32_t size = (uint32_t)((sizeof(CmdHdr) + args + 15u) & ~(size_t)15u);
    Chunk *c = rq_rec_chunk;
    if (c->cap - c->used < size + sizeof(CmdHdr)) {
        CmdHdr *j = (CmdHdr *)(void *)(c->mem + c->used);
        j->fn = NULL;
        j->size = 0;
        rq_rec_cmds++;
        if (!c->next)
            c->next = chunk_new(CMD_CHUNK);
        c = c->next;
        c->used = 0;
        rq_rec_chunk = c;
    }
    CmdHdr *h = (CmdHdr *)(void *)(c->mem + c->used);
    h->fn = fn;
    h->size = size;
    c->used += size;
    rq_rec_cmds++;
    return h + 1;
}

void *rq_data(size_t n)
{
    Arena *a = &slots[rec_frame % NSLOTS].data;
    n = (n + 15u) & ~(size_t)15u;
    uint8_t *p = arena_room(a, n);
    a->cur->used += n;
    return p;
}

void *rq_vtx_reserve(size_t n)
{
    Arena *a = &slots[rec_frame % NSLOTS].vtx;
    vtx_reserved = n;
    return arena_room(a, (n + 15u) & ~(size_t)15u);
}

void rq_vtx_commit(size_t used)
{
    Arena *a = &slots[rec_frame % NSLOTS].vtx;
    if (used > vtx_reserved)
        used = vtx_reserved;
    a->cur->used += (used + 15u) & ~(size_t)15u;
    vtx_reserved = 0;
}

static void publish(void)
{
    atomic_store(&pub_cmds, rq_rec_cmds);
    if (atomic_exchange(&render_idle, 0))
        sema_signal(&render_sema);
}

/* Game thread: waits until *ctr >= target. */
static void wait_for(_Atomic uint64_t *ctr, uint64_t target)
{
    if (atomic_load(ctr) >= target)
        return;
    atomic_store(&game_waiting, 1);
    while (atomic_load(ctr) < target)
        sema_wait_game(&game_sema);
    atomic_store(&game_waiting, 0);
}

static void wait_frames(uint32_t target)
{
    if (atomic_load(&done_frames) >= target)
        return;
    atomic_store(&game_waiting, 1);
    while (atomic_load(&done_frames) < target)
        sema_wait_game(&game_sema);
    atomic_store(&game_waiting, 0);
}

static void notify_game(void)
{
    if (atomic_load(&game_waiting))
        sema_signal(&game_sema);
}

uint32_t rq_rec_frame(void) { return rec_frame; }

uint64_t rq_mark(void)
{
    return rq_rec_cmds;
}

int rq_passed(uint64_t mark)
{
    return !rq_on || atomic_load_explicit(&done_cmds, memory_order_acquire) >= mark;
}

void rq_sync(void)
{
    if (!rq_on)
        return;
    publish();
    wait_for(&done_cmds, rq_rec_cmds);
}

static void wait_all_executed(void) { rq_sync(); }

/* ---- render thread ------------------------------------------------------------- */

extern uint64_t win32_perf_counter(void);

/* The render thread's own clock: win32_perf_counter is the game's (PUN_FAKE_CLOCK
 * advances it per call, so calls from here would change the game's timing). */
static uint64_t thread_clock_us(void)
{
#if defined(__vita__)
    return sceKernelGetProcessTimeWide();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000ull + (uint64_t)t.tv_nsec / 1000ull;
#endif
}
int rp_on = 0;
uint64_t rp_us[RP_N], rp_cnt[RP_N], rp_slow_cnt[RP_N], rp_slow_us[RP_N];

/* Time per recorded command (by function), for the "rprof:" lines. */
#define RP_FN 96
static struct {
    const void *fn;
    uint64_t n, us, max;
} rp_fn[RP_FN];
static uint64_t rp_win_start, rp_win_frames, rp_win_cmds, rp_cpu_prev;

static void rp_fn_add(const void *fn, uint64_t us)
{
    unsigned i = (unsigned)(((uintptr_t)fn >> 2) * 2654435761u) % RP_FN;
    for (unsigned k = 0; k < RP_FN; k++, i = (i + 1) % RP_FN)
        if (rp_fn[i].fn == fn || !rp_fn[i].fn) {
            rp_fn[i].fn = fn;
            rp_fn[i].n++;
            rp_fn[i].us += us;
            if (us > rp_fn[i].max)
                rp_fn[i].max = us;
            return;
        }
}

static void rp_report(uint64_t now, int tid_cpu)
{
    const uint64_t wall = now - rp_win_start;
    const double fr = rp_win_frames ? (double)rp_win_frames : 1.0;
    uint64_t cpu = 0;
#if defined(__vita__)
    SceKernelThreadInfo ti;
    memset(&ti, 0, sizeof(ti));
    ti.size = sizeof(ti);
    if (tid_cpu > 0 && sceKernelGetThreadInfo(tid_cpu, &ti) == 0) {
        cpu = (uint64_t)ti.runClocks;
    }
#else
    (void)tid_cpu;
#endif
    rt_log("rprof: %.1f s, %llu frames, %llu commands: the thread ran %.2f ms of %.2f ms wall a frame (cpu clock %llu us)",
           (double)wall / 1e6, (unsigned long long)rp_win_frames, (unsigned long long)rp_win_cmds,
           (double)(cpu - rp_cpu_prev) / fr / 1000.0, (double)wall / fr / 1000.0, (unsigned long long)cpu);
    rp_cpu_prev = cpu;
    static const char *const nm[RP_N] = { "bk_draw", "states", "stages", "xform", "gl draw" };
    char line[400];
    int len = 0;
    for (int i = 0; i < RP_N; i++) {
        len += snprintf(line + len, sizeof(line) - (size_t)len, "%s%s %.2f ms %.0f calls (slow>300us: %.2f ms in %.1f)", i ? "; " : "", nm[i],
                        (double)rp_us[i] / fr / 1000.0, (double)rp_cnt[i] / fr, (double)rp_slow_us[i] / fr / 1000.0,
                        (double)rp_slow_cnt[i] / fr);
        rp_us[i] = rp_cnt[i] = rp_slow_cnt[i] = rp_slow_us[i] = 0;
    }
    rt_log("rprof: per frame: %s", line);
    /* The five commands that took most: address (arm-vita-eabi-addr2line -fe punisher), calls and ms a frame, longest. */
    for (int top = 0; top < 6; top++) {
        int b = -1;
        for (int i = 0; i < RP_FN; i++)
            if (rp_fn[i].fn && (b < 0 || rp_fn[i].us > rp_fn[b].us))
                b = i;
        if (b < 0 || !rp_fn[b].us)
            break;
        rt_log("rprof: command %p (bk_draw%+ld): %.2f ms %.1f calls a frame, longest %.2f ms", rp_fn[b].fn, (long)((intptr_t)rp_fn[b].fn - (intptr_t)(uintptr_t)bk_draw), (double)rp_fn[b].us / fr / 1000.0,
               (double)rp_fn[b].n / fr, (double)rp_fn[b].max / 1000.0);
        rp_fn[b].us = 0;
    }
    memset(rp_fn, 0, sizeof(rp_fn));
    rp_win_start = now;
    rp_win_frames = rp_win_cmds = 0;
}

static _Atomic int gl_ready;

static void rp_config(void)
{
#if defined(__vita__)
    rp_on = 0;   /* off unless rprof=1: the clock reads cost on the console, and a freeze was seen with it on */
    FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
    if (f) {
        char buf[128];
        while (fgets(buf, sizeof(buf), f))
            if (!strncmp(buf, "rprof=", 6))
                rp_on = buf[6] == '1';
        fclose(f);
    }
#else
    const char *e = getenv("PUN_RPROF");
    rp_on = e && e[0] == '1';
#endif
    /* The module may load at another address than it was linked at (the log's addresses are shifted
     * by this base minus bk_draw's address in `nm -n punisher`). */
    rt_log("render: code base: bk_draw is at %p (rprof lines give each command as bk_draw+offset)", (const void *)bk_draw);
    rt_log("render: time per phase (rprof) %s", rp_on ? "on" : "off (rprof=1 turns it on)");
}

static void render_loop(void)
{
    rp_config();
    platform_gl_init();
    atomic_store(&gl_ready, 1);
    notify_game();
    uint32_t frame = 0;
    Chunk *c = slots[0].cmd_first;
    size_t off = 0;
    uint64_t done = 0;
    for (;;) {
        uint64_t pub = atomic_load(&pub_cmds);
        if (done == pub) {
            atomic_store(&done_cmds, done);
            notify_game();
#if defined(PUN_PROFILE)
            rt_prof_render = PROF_H_RIDLE;
#endif
            atomic_store(&render_idle, 1);
            if (atomic_load(&pub_cmds) == done)
                sema_wait(&render_sema);
            else
                atomic_store(&render_idle, 0);
#if defined(PUN_PROFILE)
            rt_prof_render = PROF_H_RUN;
#endif
            continue;
        }
        uint64_t t0 = thread_clock_us();
        while (done < pub) {
            if (!c) {
                c = slots[frame % NSLOTS].cmd_first;
                off = 0;
            }
            const CmdHdr *h = (const CmdHdr *)(const void *)(c->mem + off);
            done++;
            if (!h->fn) {
                c = c->next;
                off = 0;
                continue;
            }
            off += h->size;
            if (h->fn == cmd_end_frame) {
                frame++;
                c = NULL;
                const uint64_t t1 = thread_clock_us();
                if (rp_on) {
                    if (!rp_win_start)
                        rp_win_start = t1;
                    rp_win_frames++;
                    if (t1 - rp_win_start >= 10000000u)
                        rp_report(t1,
#if defined(__vita__)
                                  sceKernelGetThreadId()
#else
                                  0
#endif
                        );
                }
                atomic_fetch_add(&busy_us, t1 - t0);
                atomic_fetch_add(&busy_total_us, t1 - t0);
                t0 = t1;
                atomic_store(&done_cmds, done);
                atomic_store(&done_frames, frame);
                notify_game();
                continue;
            }
            if (h->fn == cmd_exit) {
                atomic_store(&done_cmds, done);
                notify_game();
                return;
            }
#if defined(PUN_PROFILE)
            /* Samples outside a section name the command (a host address: f_8xxxxxxx
             * in profile.txt; arm-vita-eabi-addr2line -fe build-vita-prof/punisher). */
            rt_prof_render = (uint32_t)(uintptr_t)h->fn & ~1u;
#endif
            if (rp_on) {
                const uint64_t c0 = thread_clock_us();
                h->fn(h + 1);
                rp_fn_add((const void *)h->fn, thread_clock_us() - c0);
                rp_win_cmds++;
            } else
                h->fn(h + 1);
#if defined(PUN_PROFILE)
            rt_prof_render = PROF_H_RUN;
#endif
            /* rq_passed: the game thread may reuse memory this command read. */
            atomic_store_explicit(&done_cmds, done, memory_order_release);
        }
        const uint64_t t1 = thread_clock_us();
        atomic_fetch_add(&busy_us, t1 - t0);
        atomic_fetch_add(&busy_total_us, t1 - t0);
    }
}

#if defined(__vita__)
static SceUID render_tid;
static int render_entry(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    render_loop();
    return sceKernelExitThread(0);
}
#else
static pthread_t render_tid;
static void *render_entry(void *arg)
{
    (void)arg;
    render_loop();
    return NULL;
}
#endif

/* 2 (debug): the game waits for every frame to be drawn before going on (same
 * command streams with single-thread timing, for comparing images). */
static int lockstep;

static int want_thread(void)
{
    int on = 1;
    const char *e = getenv("PUN_RENDER_THREAD");
    if (e) {
        on = e[0] != '0';
        lockstep = e[0] == '2';
    }
#if defined(__vita__)
    FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
    if (f) {
        char buf[128];
        while (fgets(buf, sizeof(buf), f))
            if (strncmp(buf, "render_thread=", 14) == 0)
                on = buf[14] != '0';
        fclose(f);
    }
#endif
    return on;
}

void rq_start(void)
{
    if (started)
        return;
    started = 1;
    if (!want_thread()) {
        rt_log("render thread: off");
        platform_gl_init();
        return;
    }
    for (unsigned i = 0; i < NSLOTS; i++) {
        slots[i].cmd_first = chunk_new(CMD_CHUNK);
        slots[i].data.first = slots[i].data.cur = arena_chunk_new(&slots[i].data, DATA_CHUNK);
        slots[i].data.chunk_size = DATA_CHUNK;
        slots[i].vtx.first = slots[i].vtx.cur = arena_chunk_new(&slots[i].vtx, VTX_CHUNK);
        slots[i].vtx.chunk_size = VTX_CHUNK;
    }
    rq_rec_chunk = slots[0].cmd_first;
    sema_init(&render_sema, "pun_rq_render");
    sema_init(&game_sema, "pun_rq_game");
    platform_gl_release();
#if defined(__vita__)
    /* The game on core 0, GL on core 1 (the profiler samples from core 2). */
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_0);
    render_tid = sceKernelCreateThread("pun_render", render_entry, 0x10000100, 1u << 20, 0,
                                       SCE_KERNEL_CPU_MASK_USER_1, NULL);
    if (render_tid < 0 || sceKernelStartThread(render_tid, 0, NULL) < 0)
        rt_fatal(NULL, "render thread: cannot start (%08X)", (unsigned)render_tid);
#else
    if (pthread_create(&render_tid, NULL, render_entry, NULL) != 0)
        rt_fatal(NULL, "render thread: cannot start");
#endif
    atomic_store(&game_waiting, 1);
    while (!atomic_load(&gl_ready))
        sema_wait_game(&game_sema);
    atomic_store(&game_waiting, 0);
    rq_on = 1;
    rt_log("render thread: on");
}

static void cmd_swap(const void *a)
{
    (void)a;
#if defined(PUN_PROFILE)
    rt_prof_render = PROF_H_RSWAP;
#endif
    platform_swap();
#if defined(PUN_PROFILE)
    rt_prof_render = PROF_H_RUN;
#endif
}

uint64_t rq_swap_end_frame(void)
{
    uint64_t t0 = win32_perf_counter();
    if (!rq_on) {
        platform_swap();
        return win32_perf_counter() - t0;
    }
    rq_cmd(cmd_swap, 0);
    rq_cmd(cmd_end_frame, 0);
    publish();
    /* At most one frame in flight: the slot recorded next held the frame before this one. */
    wait_frames(lockstep ? rec_frame + 1u : rec_frame);
    rec_frame++;
    Slot *s = &slots[rec_frame % NSLOTS];
    rq_rec_chunk = s->cmd_first;
    rq_rec_chunk->used = 0;
    arena_reset(&s->data);
    arena_reset(&s->vtx);
#if defined(__vita__)
    static size_t logged_peak;
    static uint32_t logged_waits;
    if (arena_peak != logged_peak || cap_waits != logged_waits) {
        if ((rec_frame & 255u) == 0) {
            rt_log("render queue: data/vertex arenas %u KiB (peak %u KiB), %u waits at the %u KiB cap",
                   (unsigned)(arena_bytes >> 10), (unsigned)(arena_peak >> 10), cap_waits,
                   (unsigned)(ARENA_CAP >> 10));
            logged_peak = arena_peak;
            logged_waits = cap_waits;
        }
    }
#endif
    return win32_perf_counter() - t0;
}

void rq_shutdown(void)
{
    if (!rq_on)
        return;
    /* A fatal error on the render thread itself: it cannot wait for itself. */
#if defined(__vita__)
    if (sceKernelGetThreadId() == render_tid)
        return;
#else
    if (pthread_equal(pthread_self(), render_tid))
        return;
#endif
    rq_cmd(cmd_exit, 0);
    publish();
    wait_for(&done_cmds, rq_rec_cmds);
#if defined(__vita__)
    sceKernelWaitThreadEnd(render_tid, NULL, NULL);
#else
    pthread_join(render_tid, NULL);
#endif
    rq_on = 0;
    rt_log("render thread: stopped");
}

void render_shutdown(void)
{
    rq_shutdown();
}

uint64_t rq_take_busy_us(void)
{
    return atomic_exchange(&busy_us, 0);
}

uint64_t rq_busy_total_us(void)
{
    return atomic_load(&busy_total_us);
}

/* ---- name mapping ---------------------------------------------------------------
 * Names handed to the game thread are the recorder's; the render thread creates
 * the GL object on first bind. Freed names are reused only after their delete
 * was recorded, and the stream keeps the order. */
typedef struct Names {
    GLuint next;
    GLuint *free_list;
    uint32_t nfree, free_cap;
    GLuint *map;       /* render thread: recorder name -> GL name */
    uint32_t map_cap;
} Names;
static Names tex_names, buf_names;

/* The render thread also asks for names (its own buffers: the vertex arena, the
 * resident pool's): rq_gen_buffer_fresh hands it new ones only, never a name the
 * game freed. A freed name's delete may still be in the stream ahead of the
 * render thread: with that name the render thread's buffer would be the game's
 * old object, and the delete, when it ran, would free whatever the object then
 * pointed at (on the Vita, vglBufferData points it into the resident pool: vitaGL
 * would hand a piece of the pool to its allocator). The two threads share `next`
 * and the free list: a lock around them. */
static atomic_flag names_lock = ATOMIC_FLAG_INIT;
static void names_acquire(void)
{
    while (atomic_flag_test_and_set_explicit(&names_lock, memory_order_acquire))
        ;
}
static void names_release(void)
{
    atomic_flag_clear_explicit(&names_lock, memory_order_release);
}

static GLuint name_alloc(Names *n)
{
    names_acquire();
    GLuint v = n->nfree ? n->free_list[--n->nfree] : ++n->next;
    names_release();
    return v;
}

static void name_free(Names *n, GLuint v)
{
    names_acquire();
    if (n->nfree == n->free_cap) {
        n->free_cap = n->free_cap ? n->free_cap * 2u : 256u;
        n->free_list = realloc(n->free_list, n->free_cap * sizeof(GLuint));
    }
    n->free_list[n->nfree++] = v;
    names_release();
}

static GLuint *name_slot(Names *n, GLuint v)
{
    if (v >= n->map_cap) {
        uint32_t cap = n->map_cap ? n->map_cap : 1024u;
        while (cap <= v)
            cap *= 2u;
        n->map = realloc(n->map, cap * sizeof(GLuint));
        memset(n->map + n->map_cap, 0, (cap - n->map_cap) * sizeof(GLuint));
        n->map_cap = cap;
    }
    return &n->map[v];
}

/* Names the recorder hands out are small counts. A value past this is not a name (the stage
 * marker DRAW_STAGE_PLAIN, 0xFFFFFFFF, reached here once): name_slot would double its table
 * size until the 32-bit counter wrapped to 0 and spin forever on the render thread. */
#define NAME_LIMIT 0x01000000u

GLuint rq_tex_name(GLuint name)
{
    if (!rq_on || !name)
        return name;
    if (name >= NAME_LIMIT) {
        static int logged;
        if (!logged++)
            rt_log("render: texture name %08X is not a name (ignored)", (unsigned)name);
        return 0;
    }
    GLuint *s = name_slot(&tex_names, name);
    if (!*s)
        glGenTextures(1, s);
    return *s;
}

GLuint rq_buf_name(GLuint name)
{
    if (!rq_on || !name)
        return name;
    if (name >= NAME_LIMIT) {
        static int logged;
        if (!logged++)
            rt_log("render: buffer name %08X is not a name (ignored)", (unsigned)name);
        return 0;
    }
    GLuint *s = name_slot(&buf_names, name);
    if (!*s)
        glGenBuffers(1, s);
    return *s;
}

/* ---- generic commands ---------------------------------------------------------- */

static _Alignas(16) uint8_t direct_args[RQ_MAX_ARGS];
static CmdFn direct_fn;

void rq_exec(void (*fn)(const void *args), const void *args, size_t size)
{
    if (!rq_on) {
        fn(args);
        return;
    }
    if (size)
        memcpy(rq_cmd(fn, (uint32_t)size), args, size);
    else
        rq_cmd(fn, 0);
}

void *rq_begin(void (*fn)(const void *args), size_t size)
{
    if (size > RQ_MAX_ARGS)
        rt_fatal(NULL, "render queue: command arguments too large (%zu)", size);
    if (!rq_on) {
        direct_fn = fn;
        return direct_args;
    }
    return rq_cmd(fn, (uint32_t)size);
}

void rq_end(void)
{
    if (!rq_on)
        direct_fn(direct_args);
}

/* ---- wrappers ------------------------------------------------------------------- */

#define Q0(name)                                                                      \
    static void x_##name(const void *p) { (void)p; name(); }                          \
    void q_##name(void)                                                               \
    {                                                                                 \
        if (!rq_on) {                                                                 \
            name();                                                                   \
            return;                                                                   \
        }                                                                             \
        rq_cmd(x_##name, 0);                                                          \
    }
#define Q1(name, T1)                                                                  \
    typedef struct { T1 a1; } a_##name;                                               \
    static void x_##name(const void *p) { const a_##name *a = p; name(a->a1); }       \
    void q_##name(T1 a1)                                                              \
    {                                                                                 \
        if (!rq_on) {                                                                 \
            name(a1);                                                                 \
            return;                                                                   \
        }                                                                             \
        a_##name *a = rq_cmd(x_##name, sizeof(*a));                                   \
        a->a1 = a1;                                                                   \
    }
#define Q2(name, T1, T2)                                                              \
    typedef struct { T1 a1; T2 a2; } a_##name;                                        \
    static void x_##name(const void *p) { const a_##name *a = p; name(a->a1, a->a2); } \
    void q_##name(T1 a1, T2 a2)                                                       \
    {                                                                                 \
        if (!rq_on) {                                                                 \
            name(a1, a2);                                                             \
            return;                                                                   \
        }                                                                             \
        a_##name *a = rq_cmd(x_##name, sizeof(*a));                                   \
        a->a1 = a1;                                                                   \
        a->a2 = a2;                                                                   \
    }
#define Q3(name, T1, T2, T3)                                                          \
    typedef struct { T1 a1; T2 a2; T3 a3; } a_##name;                                 \
    static void x_##name(const void *p)                                               \
    {                                                                                 \
        const a_##name *a = p;                                                        \
        name(a->a1, a->a2, a->a3);                                                    \
    }                                                                                 \
    void q_##name(T1 a1, T2 a2, T3 a3)                                                \
    {                                                                                 \
        if (!rq_on) {                                                                 \
            name(a1, a2, a3);                                                         \
            return;                                                                   \
        }                                                                             \
        a_##name *a = rq_cmd(x_##name, sizeof(*a));                                   \
        a->a1 = a1;                                                                   \
        a->a2 = a2;                                                                   \
        a->a3 = a3;                                                                   \
    }
#define Q4(name, T1, T2, T3, T4)                                                      \
    typedef struct { T1 a1; T2 a2; T3 a3; T4 a4; } a_##name;                          \
    static void x_##name(const void *p)                                               \
    {                                                                                 \
        const a_##name *a = p;                                                        \
        name(a->a1, a->a2, a->a3, a->a4);                                             \
    }                                                                                 \
    void q_##name(T1 a1, T2 a2, T3 a3, T4 a4)                                         \
    {                                                                                 \
        if (!rq_on) {                                                                 \
            name(a1, a2, a3, a4);                                                     \
            return;                                                                   \
        }                                                                             \
        a_##name *a = rq_cmd(x_##name, sizeof(*a));                                   \
        a->a1 = a1;                                                                   \
        a->a2 = a2;                                                                   \
        a->a3 = a3;                                                                   \
        a->a4 = a4;                                                                   \
    }
/* Array parameters copied by value (n floats). */
#define QV1(name, n)                                                                  \
    typedef struct { GLfloat v[n]; } a_##name;                                        \
    static void x_##name(const void *p)                                               \
    {                                                                                 \
        a_##name a = *(const a_##name *)p;                                            \
        name(a.v);                                                                    \
    }                                                                                 \
    void q_##name(const GLfloat *v)                                                   \
    {                                                                                 \
        a_##name a;                                                                   \
        memcpy(a.v, v, sizeof(a.v));                                                  \
        if (!rq_on) {                                                                 \
            name(a.v);                                                                \
            return;                                                                   \
        }                                                                             \
        *(a_##name *)rq_cmd(x_##name, sizeof(a)) = a;                                 \
    }
#define QV2(name, T1, n)                                                              \
    typedef struct { T1 a1; GLfloat v[n]; } a_##name;                                 \
    static void x_##name(const void *p)                                               \
    {                                                                                 \
        a_##name a = *(const a_##name *)p;                                            \
        name(a.a1, a.v);                                                              \
    }                                                                                 \
    void q_##name(T1 a1, const GLfloat *v)                                            \
    {                                                                                 \
        a_##name a;                                                                   \
        a.a1 = a1;                                                                    \
        memcpy(a.v, v, sizeof(a.v));                                                  \
        if (!rq_on) {                                                                 \
            name(a.a1, a.v);                                                          \
            return;                                                                   \
        }                                                                             \
        *(a_##name *)rq_cmd(x_##name, sizeof(a)) = a;                                 \
    }
#define QV3(name, T1, T2)                                                             \
    typedef struct { T1 a1; T2 a2; GLfloat v[4]; } a_##name;                          \
    static void x_##name(const void *p)                                               \
    {                                                                                 \
        a_##name a = *(const a_##name *)p;                                            \
        name(a.a1, a.a2, a.v);                                                        \
    }                                                                                 \
    void q_##name(T1 a1, T2 a2, const GLfloat *v)                                     \
    {                                                                                 \
        a_##name a;                                                                   \
        a.a1 = a1;                                                                    \
        a.a2 = a2;                                                                    \
        memcpy(a.v, v, (a2 == 0x1204 /* GL_SPOT_DIRECTION */ ? 3u : 4u) * sizeof(GLfloat)); \
        if (!rq_on) {                                                                 \
            name(a.a1, a.a2, a.v);                                                    \
            return;                                                                   \
        }                                                                             \
        *(a_##name *)rq_cmd(x_##name, sizeof(a)) = a;                                 \
    }

Q1(glEnable, GLenum)
Q1(glDisable, GLenum)
Q1(glEnableClientState, GLenum)
Q1(glDisableClientState, GLenum)
Q2(glBlendFunc, GLenum, GLenum)
Q1(glDepthFunc, GLenum)
Q1(glDepthMask, GLboolean)
Q2(glAlphaFunc, GLenum, GLfloat)
Q1(glCullFace, GLenum)
Q1(glFrontFace, GLenum)
Q1(glShadeModel, GLenum)
Q2(glPolygonMode, GLenum, GLenum)
Q1(glActiveTexture, GLenum)
Q1(glClientActiveTexture, GLenum)
Q3(glTexEnvi, GLenum, GLenum, GLint)
Q3(glTexEnvf, GLenum, GLenum, GLfloat)
QV3(glTexEnvfv, GLenum, GLenum)
Q2(glFogi, GLenum, GLint)
Q2(glFogf, GLenum, GLfloat)
QV2(glFogfv, GLenum, 4)
Q4(glColor4f, GLfloat, GLfloat, GLfloat, GLfloat)
Q4(glViewport, GLint, GLint, GLsizei, GLsizei)
Q2(glDepthRange, rq_gldouble, rq_gldouble)
Q1(glMatrixMode, GLenum)
QV1(glLoadMatrixf, 16)
Q4(glClearColor, GLfloat, GLfloat, GLfloat, GLfloat)
Q1(glClearDepth, rq_gldouble)
Q4(glColorMask, GLboolean, GLboolean, GLboolean, GLboolean)
Q1(glClear, GLbitfield)
Q4(glScissor, GLint, GLint, GLsizei, GLsizei)
Q1(glBegin, GLenum)
Q0(glEnd)
Q2(glVertex2f, GLfloat, GLfloat)
Q2(glTexCoord2f, GLfloat, GLfloat)
Q2(glPixelStorei, GLenum, GLint)
Q3(glTexParameteri, GLenum, GLenum, GLint)
QV3(glLightfv, GLenum, GLenum)
QV2(glLightModelfv, GLenum, 4)
QV3(glMaterialfv, GLenum, GLenum)
Q3(glMaterialf, GLenum, GLenum, GLfloat)
Q2(glColorMaterial, GLenum, GLenum)
Q4(glVertexPointer, GLint, GLenum, GLsizei, const void *)
Q4(glColorPointer, GLint, GLenum, GLsizei, const void *)
Q3(glNormalPointer, GLenum, GLsizei, const void *)
Q4(glTexCoordPointer, GLint, GLenum, GLsizei, const void *)
Q3(glDrawArrays, GLenum, GLint, GLsizei)
#if defined(__vita__)
Q1(glUseProgram, GLuint)
Q2(vglBufferData, GLenum, const void *)
#else
Q3(glLightf, GLenum, GLenum, GLfloat)
Q3(glFogCoordPointer, GLenum, GLsizei, const void *)
Q1(glFogCoordf, GLfloat)
Q3(glMultiTexCoord2f, GLenum, GLfloat, GLfloat)
#endif

/* Indices: copied unless an element buffer is bound (then `indices` is an offset). */
static GLuint rec_ibo;

typedef struct {
    GLenum mode;
    GLuint start, end;
    GLsizei count;
    GLenum type;
    const void *indices;
} a_draw_range;

static void x_draw_range(const void *p)
{
    const a_draw_range *a = p;
    glDrawRangeElements(a->mode, a->start, a->end, a->count, a->type, a->indices);
}

void q_glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const void *indices)
{
    if (!rq_on) {
        glDrawRangeElements(mode, start, end, count, type, indices);
        return;
    }
    if (!rec_ibo && indices) {
        size_t bytes = (size_t)count * (type == GL_UNSIGNED_SHORT ? 2u : type == GL_UNSIGNED_BYTE ? 1u : 4u);
        void *copy = rq_data(bytes);
        memcpy(copy, indices, bytes);
        indices = copy;
    }
    a_draw_range *a = rq_cmd(x_draw_range, sizeof(*a));
    a->mode = mode;
    a->start = start;
    a->end = end;
    a->count = count;
    a->type = type;
    a->indices = indices;
}

/* Names */
typedef struct {
    GLenum target;
    GLuint name;
} a_bind;

static void x_bind_texture(const void *p)
{
    const a_bind *a = p;
    glBindTexture(a->target, rq_tex_name(a->name));
}

static void x_bind_buffer(const void *p)
{
    const a_bind *a = p;
    glBindBuffer(a->target, rq_buf_name(a->name));
}

static void x_delete_texture(const void *p)
{
    const a_bind *a = p;
    GLuint *s = name_slot(&tex_names, a->name);
    if (*s)
        glDeleteTextures(1, s);
    *s = 0;
}

static void x_delete_buffer(const void *p)
{
    const a_bind *a = p;
    GLuint *s = name_slot(&buf_names, a->name);
    if (*s)
        glDeleteBuffers(1, s);
    *s = 0;
}

void q_glGenTextures(GLsizei n, GLuint *names)
{
    if (!rq_on) {
        glGenTextures(n, names);
        return;
    }
    for (GLsizei i = 0; i < n; i++)
        names[i] = name_alloc(&tex_names);
}

void q_glGenBuffers(GLsizei n, GLuint *names)
{
    if (!rq_on) {
        glGenBuffers(n, names);
        return;
    }
    for (GLsizei i = 0; i < n; i++)
        names[i] = name_alloc(&buf_names);
}

GLuint rq_gen_buffer_fresh(void)
{
    if (!rq_on) {
        GLuint b = 0;
        glGenBuffers(1, &b);
        return b;
    }
    names_acquire();
    GLuint v = ++buf_names.next;
    names_release();
    return v;
}

void q_glDeleteTextures(GLsizei n, const GLuint *names)
{
    if (!rq_on) {
        glDeleteTextures(n, names);
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        if (!names[i])
            continue;
        a_bind *a = rq_cmd(x_delete_texture, sizeof(*a));
        a->target = 0;
        a->name = names[i];
        name_free(&tex_names, names[i]);
    }
}

void q_glDeleteBuffers(GLsizei n, const GLuint *names)
{
    if (!rq_on) {
        glDeleteBuffers(n, names);
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        if (!names[i])
            continue;
        if (names[i] == rec_ibo)
            rec_ibo = 0;
        a_bind *a = rq_cmd(x_delete_buffer, sizeof(*a));
        a->target = 0;
        a->name = names[i];
        name_free(&buf_names, names[i]);
    }
}

void q_glBindTexture(GLenum target, GLuint name)
{
    if (!rq_on) {
        glBindTexture(target, name);
        return;
    }
    a_bind *a = rq_cmd(x_bind_texture, sizeof(*a));
    a->target = target;
    a->name = name;
}

void q_glBindBuffer(GLenum target, GLuint name)
{
    if (!rq_on) {
        glBindBuffer(target, name);
        return;
    }
    if (target == GL_ELEMENT_ARRAY_BUFFER)
        rec_ibo = name;
    a_bind *a = rq_cmd(x_bind_buffer, sizeof(*a));
    a->target = target;
    a->name = name;
}

/* Data */
typedef struct {
    GLenum target;
    size_t size;
    const void *data;
    GLenum usage;
} a_buffer_data;

static void x_buffer_data(const void *p)
{
    const a_buffer_data *a = p;
    glBufferData(a->target, (GLsizei)a->size, a->data, a->usage);
}

void q_glBufferData(GLenum target, size_t size, const void *data, GLenum usage)
{
    if (!rq_on) {
        glBufferData(target, (GLsizei)size, data, usage);
        return;
    }
    void *copy = NULL;
    if (data) {
        copy = rq_data(size);
        memcpy(copy, data, size);
    }
    a_buffer_data *a = rq_cmd(x_buffer_data, sizeof(*a));
    a->target = target;
    a->size = size;
    a->data = copy;
    a->usage = usage;
}

typedef struct {
    GLenum target;
    GLint level, ifmt, x, y;
    GLsizei w, h;
    GLint border;
    GLenum fmt, type;
    const void *pixels;
} a_tex;

static void x_tex_image(const void *p)
{
    const a_tex *a = p;
    glTexImage2D(a->target, a->level, a->ifmt, a->w, a->h, a->border, a->fmt, a->type, a->pixels);
}

static void x_tex_sub_image(const void *p)
{
    const a_tex *a = p;
    glTexSubImage2D(a->target, a->level, a->x, a->y, a->w, a->h, a->fmt, a->type, a->pixels);
}

/* Bytes of a w x h RGBA8 (or BGRA8) image with the renderer's alignment of 4. */
static size_t image_bytes(GLsizei w, GLsizei h)
{
    return (size_t)w * (size_t)h * 4u;
}

static void tex_record(CmdFn fn, GLenum target, GLint level, GLint ifmt, GLint x, GLint y, GLsizei w, GLsizei h,
                       GLint border, GLenum fmt, GLenum type, const void *pixels)
{
    a_tex *a = rq_cmd(fn, sizeof(*a));
    a->target = target;
    a->level = level;
    a->ifmt = ifmt;
    a->x = x;
    a->y = y;
    a->w = w;
    a->h = h;
    a->border = border;
    a->fmt = fmt;
    a->type = type;
    a->pixels = pixels;
}

static const void *copy_pixels(GLenum type, GLsizei w, GLsizei h, const void *pixels)
{
    if (!pixels)
        return NULL;
    if (type != GL_UNSIGNED_BYTE)
        rt_fatal(NULL, "render queue: unsupported pixel type %04X", type);
    size_t n = image_bytes(w, h);
    void *copy = rq_data(n);
    memcpy(copy, pixels, n);
    return copy;
}

void q_glTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint border, GLenum fmt,
                    GLenum type, const void *pixels)
{
    if (!rq_on) {
        glTexImage2D(target, level, ifmt, w, h, border, fmt, type, pixels);
        return;
    }
    tex_record(x_tex_image, target, level, ifmt, 0, 0, w, h, border, fmt, type, copy_pixels(type, w, h, pixels));
}

void q_glTexImage2D_owned(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint border, GLenum fmt,
                          GLenum type, const void *pixels)
{
    if (!rq_on) {
        glTexImage2D(target, level, ifmt, w, h, border, fmt, type, pixels);
        return;
    }
    tex_record(x_tex_image, target, level, ifmt, 0, 0, w, h, border, fmt, type, pixels);
}

/* Vita: vitaGL swizzles a compressed level into the texture with an asynchronous
 * sceGxmTransferCopy, then may realloc (next level) or free (re-upload of a
 * texture never drawn) that block at once: wait for the copy first, or it writes
 * into freed memory (render_gl.c texture_get). */
#if defined(__vita__)
/* S3TC bytes uploaded, and what the same levels took as RGBA8 (logged). */
static uint64_t s3tc_bytes, s3tc_rgba_bytes;
#endif

static void compressed_upload_done(GLsizei w, GLsizei h, GLsizei bytes)
{
#if defined(__vita__)
    sceGxmTransferFinish();
    s3tc_bytes += (uint64_t)bytes;
    s3tc_rgba_bytes += (uint64_t)w * (uint64_t)h * 4u;
    static uint64_t logged;
    if (s3tc_bytes >= logged + (4u << 20)) {
        logged = s3tc_bytes;
        rt_log("textures: %u KiB of S3TC uploaded (%u KiB as RGBA8)", (unsigned)(s3tc_bytes >> 10),
               (unsigned)(s3tc_rgba_bytes >> 10));
    }
#else
    (void)w; (void)h; (void)bytes;
#endif
}

static void x_compressed_tex_image(const void *p)
{
    const a_tex *a = p;
    /* x holds the byte size of the compressed image. */
    glCompressedTexImage2D(a->target, a->level, (GLenum)a->ifmt, a->w, a->h, 0, a->x, a->pixels);
    compressed_upload_done(a->w, a->h, a->x);
}

void q_glCompressedTexImage2D_owned(GLenum target, GLint level, GLenum ifmt, GLsizei w, GLsizei h, GLsizei bytes,
                                    const void *data)
{
    if (!rq_on) {
        glCompressedTexImage2D(target, level, ifmt, w, h, 0, bytes, data);
        compressed_upload_done(w, h, bytes);
        return;
    }
    tex_record(x_compressed_tex_image, target, level, (GLint)ifmt, bytes, 0, w, h, 0, 0, 0, data);
}

void q_glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type,
                       const void *pixels)
{
    if (!rq_on) {
        glTexSubImage2D(target, level, x, y, w, h, fmt, type, pixels);
        return;
    }
    tex_record(x_tex_sub_image, target, level, 0, x, y, w, h, 0, fmt, type, copy_pixels(type, w, h, pixels));
}

/* Synchronous calls */
typedef struct {
    GLint x, y;
    GLsizei w, h;
    GLenum fmt, type;
    void *out;
} a_read;

static void x_read_pixels(const void *p)
{
    const a_read *a = p;
    glReadPixels(a->x, a->y, a->w, a->h, a->fmt, a->type, a->out);
}

void q_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, void *out)
{
    if (!rq_on) {
        glReadPixels(x, y, w, h, fmt, type, out);
        return;
    }
    a_read *a = rq_cmd(x_read_pixels, sizeof(*a));
    a->x = x;
    a->y = y;
    a->w = w;
    a->h = h;
    a->fmt = fmt;
    a->type = type;
    a->out = out;
    rq_sync();
}

#if defined(__vita__)
typedef struct {
    uint32_t size;
    void **out;
} a_alloc;

static void x_force_alloc(const void *p)
{
    const a_alloc *a = p;
    *a->out = vglForceAlloc(a->size);
}

void *q_vglForceAlloc(uint32_t size)
{
    if (!rq_on)
        return vglForceAlloc(size);
    void *r = NULL;
    a_alloc *a = rq_cmd(x_force_alloc, sizeof(*a));
    a->size = size;
    a->out = &r;
    rq_sync();
    return r;
}
#endif

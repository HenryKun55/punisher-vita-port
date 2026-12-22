/* The Win32 calls pun.exe makes beyond the common set in kernel32.c / user32.c:
 * TLS and the other C runtime start-up calls, the monitor and registry probes,
 * and the winmm timers. The RIFF reader (mmio) is in mmio.c, the MS ADPCM codec
 * (msacm32) in msacm.c, the Bink movies (binkw32) in bink.c. */
#include "shim.h"

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define ERROR_FILE_NOT_FOUND 2u
#define INVALID_FILE_ATTRIBUTES 0xFFFFFFFFu

/* ---- thread-local storage (from the doc1 port) -------------------------------- */

#define TLS_SLOTS 64u
static uint8_t tls_used[TLS_SLOTS];

/* Each host thread's slots, found by rt_thread_tag (__thread is not per thread on
 * the Vita). The game thread is nearly always the first entry. */
#define TLS_THREADS 32u
static struct {
    uintptr_t tag;
    uint32_t v[TLS_SLOTS];
} tls_threads[TLS_THREADS];
static uint32_t tls_nthreads;
static pthread_mutex_t tls_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t *tls_slots(void)
{
    uintptr_t t = rt_thread_tag();
    uint32_t n = __atomic_load_n(&tls_nthreads, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; i++)
        if (tls_threads[i].tag == t)
            return tls_threads[i].v;
    pthread_mutex_lock(&tls_lock);
    uint32_t i = tls_nthreads;
    if (i == TLS_THREADS)
        rt_fatal(NULL, "TLS: more than %u threads", TLS_THREADS);
    tls_threads[i].tag = t;
    __atomic_store_n(&tls_nthreads, i + 1u, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&tls_lock);
    return tls_threads[i].v;
}

SHIM(kernel32, TlsAlloc)
{
    pthread_mutex_lock(&tls_lock);
    uint32_t r = 0xFFFFFFFFu;   /* TLS_OUT_OF_INDEXES */
    for (uint32_t i = 0; i < TLS_SLOTS; i++)
        if (!tls_used[i]) {
            tls_used[i] = 1;
            r = i;
            break;
        }
    pthread_mutex_unlock(&tls_lock);
    stdcall_ret(c, r, 0);
}

SHIM(kernel32, TlsFree)
{
    uint32_t i = ARG(0);
    if (i < TLS_SLOTS)
        tls_used[i] = 0;
    stdcall_ret(c, i < TLS_SLOTS, 1);
}

SHIM(kernel32, TlsGetValue)
{
    uint32_t i = ARG(0);
    win32_set_last_error(0);
    stdcall_ret(c, i < TLS_SLOTS ? tls_slots()[i] : 0u, 1);
}

SHIM(kernel32, TlsSetValue)
{
    uint32_t i = ARG(0);
    if (i < TLS_SLOTS)
        tls_slots()[i] = ARG(1);
    stdcall_ret(c, i < TLS_SLOTS, 2);
}

/* ---- the rest of kernel32 -------------------------------------------------------- */

SHIM(kernel32, SetLastError) { win32_set_last_error(ARG(0)); stdcall_ret(c, 0, 1); }
SHIM(kernel32, GetCurrentProcessId) { stdcall_ret(c, 0x10u, 0); }
SHIM(kernel32, IsBadCodePtr) { stdcall_ret(c, ARG(0) == 0, 1); }
SHIM(kernel32, IsBadWritePtr) { stdcall_ret(c, ARG(0) == 0 && ARG(1) != 0, 2); }
SHIM(kernel32, SetUnhandledExceptionFilter) { stdcall_ret(c, 0, 1); }
SHIM(kernel32, SetEnvironmentVariableA) { stdcall_ret(c, 1, 2); }
SHIM(kernel32, HeapSize) { stdcall_ret(c, heap_size(ARG(2)), 3); }

SHIM(kernel32, InterlockedExchange)
{
    uint32_t *p = (uint32_t *)gptr(ARG(0));
    stdcall_ret(c, __atomic_exchange_n(p, ARG(1), __ATOMIC_SEQ_CST), 2);
}

/* VirtualProtect(address, size, new protection, &old protection): memory is all
 * read-write-execute here. */
SHIM(kernel32, VirtualProtect)
{
    if (ARG(3))
        WR32(ARG(3), 0x40u);   /* PAGE_EXECUTE_READWRITE */
    stdcall_ret(c, 1, 4);
}

SHIM(kernel32, QueryPerformanceFrequency)
{
    /* win32_perf_counter counts microseconds. */
    WR32(ARG(0), 1000000u);
    WR32(ARG(0) + 4u, 0);
    stdcall_ret(c, 1, 1);
}

SHIM(kernel32, lstrcpyA)
{
    strcpy(gstr(ARG(0)), gstr(ARG(1)));
    stdcall_ret(c, ARG(0), 2);
}

/* TIME_ZONE_INFORMATION (172 bytes): UTC, no daylight saving. */
SHIM(kernel32, GetTimeZoneInformation)
{
    memset(gptr(ARG(0)), 0, 172);
    stdcall_ret(c, 0, 1);   /* TIME_ZONE_ID_UNKNOWN */
}

/* SYSTEM_INFO: one Pentium-class processor, 4 KiB pages. */
SHIM(kernel32, GetSystemInfo)
{
    uint32_t p = ARG(0);
    memset(gptr(p), 0, 36);
    WR32(p + 4u, 4096u);            /* dwPageSize */
    WR32(p + 8u, 0x00010000u);      /* lpMinimumApplicationAddress */
    WR32(p + 12u, 0x7FFEFFFFu);     /* lpMaximumApplicationAddress */
    WR32(p + 16u, 1u);              /* dwActiveProcessorMask */
    WR32(p + 20u, 1u);              /* dwNumberOfProcessors */
    WR32(p + 24u, 586u);            /* dwProcessorType: PROCESSOR_INTEL_PENTIUM */
    WR32(p + 28u, 65536u);          /* dwAllocationGranularity */
    WR16(p + 32u, 6u);              /* wProcessorLevel */
    stdcall_ret(c, 0, 1);
}

SHIM(kernel32, GetFileAttributesA)
{
    char path[1100];
    win_path_to_host(gstr(ARG(0)), path, sizeof(path));
    struct stat st;
    uint32_t r;
    if (stat(path, &st) != 0) {
        win32_set_last_error(ERROR_FILE_NOT_FOUND);
        r = INVALID_FILE_ATTRIBUTES;
    } else {
        r = S_ISDIR(st.st_mode) ? 0x10u : 0x80u;   /* DIRECTORY : NORMAL */
    }
    stdcall_ret(c, r, 1);
}

/* CompareStringA/W(locale, flags, s1, n1, s2, n2): 1 less, 2 equal, 3 greater.
 * NORM_IGNORECASE (1) is the only flag honoured; a length of -1 means up to the 0. */
static uint32_t compare_result(int d) { return d < 0 ? 1u : d > 0 ? 3u : 2u; }

SHIM(kernel32, CompareStringA)
{
    const uint8_t *a = (const uint8_t *)gstr(ARG(2)), *b = (const uint8_t *)gstr(ARG(4));
    int32_t na = (int32_t)ARG(3), nb = (int32_t)ARG(5);
    if (na < 0) na = (int32_t)strlen((const char *)a);
    if (nb < 0) nb = (int32_t)strlen((const char *)b);
    int ic = ARG(1) & 1u, d = 0;
    for (int32_t i = 0; !d && (i < na || i < nb); i++) {
        int x = i < na ? a[i] : -1, y = i < nb ? b[i] : -1;
        if (ic && x >= 0 && y >= 0) { x = tolower(x); y = tolower(y); }
        d = x - y;
    }
    stdcall_ret(c, compare_result(d), 6);
}

SHIM(kernel32, CompareStringW)
{
    uint32_t a = ARG(2), b = ARG(4);
    int32_t na = (int32_t)ARG(3), nb = (int32_t)ARG(5);
    if (na < 0) for (na = 0; RD16(a + 2u * (uint32_t)na); na++) {}
    if (nb < 0) for (nb = 0; RD16(b + 2u * (uint32_t)nb); nb++) {}
    int ic = ARG(1) & 1u, d = 0;
    for (int32_t i = 0; !d && (i < na || i < nb); i++) {
        int x = i < na ? RD16(a + 2u * (uint32_t)i) : -1, y = i < nb ? RD16(b + 2u * (uint32_t)i) : -1;
        if (ic && x >= 0 && x < 128 && y >= 0 && y < 128) { x = tolower(x); y = tolower(y); }
        d = x - y;
    }
    stdcall_ret(c, compare_result(d), 6);
}

/* ---- user32 ------------------------------------------------------------------------ */

SHIM(user32, GetMessageTime) { stdcall_ret(c, win32_tick_count(), 0); }
SHIM(user32, SetKeyboardState) { stdcall_ret(c, 1, 1); }
SHIM(user32, SetActiveWindow) { stdcall_ret(c, ARG(0), 1); }

/* The screen the game sees: the same size GetSystemMetrics reports. */
static void screen_rect(uint32_t r)
{
    WR32(r, 0);
    WR32(r + 4u, 0);
    WR32(r + 8u, 1024u);
    WR32(r + 12u, 768u);
}

/* GetMonitorInfoA(monitor, &MONITORINFO): cbSize, rcMonitor, rcWork, dwFlags. */
SHIM(user32, GetMonitorInfoA)
{
    uint32_t mi = ARG(1);
    screen_rect(mi + 4u);
    screen_rect(mi + 20u);
    WR32(mi + 36u, 1u);   /* MONITORINFOF_PRIMARY */
    stdcall_ret(c, 1, 2);
}

/* SystemParametersInfoA(action, uiParam, pvParam, winIni) */
SHIM(user32, SystemParametersInfoA)
{
    uint32_t action = ARG(0), pv = ARG(2), r = 1;
    if (action == 0x30u && pv)          /* SPI_GETWORKAREA */
        screen_rect(pv);
    else if ((action & 0xFFFFu) < 0x2000u && pv && (action & 1u) == 0)
        WR32(pv, 0);                    /* other SPI_GET*: off / zero */
    stdcall_ret(c, r, 4);
}

/* ---- advapi32: registry.c ---- */

/* ---- winmm: time and timers ------------------------------------------------------ */

SHIM(winmm, timeGetTime) { stdcall_ret(c, win32_tick_count(), 0); }
SHIM(winmm, timeBeginPeriod) { stdcall_ret(c, 0, 1); }
SHIM(winmm, timeEndPeriod) { stdcall_ret(c, 0, 1); }

/* timeSetEvent(delay ms, resolution, callback, user, flags): callback(id, 0, user,
 * 0, 0) on a guest stack of its own, once or periodically.
 *
 * Most timers run on a host thread of their own, as on Windows. The loading-screen
 * timer (0x004852F0) does not: it draws the loading screen through Direct3D 8
 * (0x485000: text, fades, 0x510D50 Present and PeekMessage) while the game thread
 * loads the level, and the device was created without D3DCREATE_MULTITHREADED.
 * The game keeps the two apart with a pair of flags: the game thread sets
 * [0x74AC2C] and spins while [0x74AC2D] (the callback busy) is set (0x484A60,
 * 0x4852A0, 0x516940); the callback returns at once when [0x74AC2C] is set. That
 * Dekker-like handshake has no barriers, and the recompiled spin loop reads the flag
 * once (`ldrb; cbnz self`): the game thread either hangs or does not wait at all, and
 * the callback then records Direct3D work into the render queue at the same time as
 * the game thread (crashes in render_loop, f_004852F0, Cocoa aborts in PeekMessage).
 * So such a timer runs on the thread that created it (the game thread), at the
 * points where a preemption by the real timer thread would have been harmless: the
 * game's own file reads, seeks, sleeps and waits (win32_timers_poll). Every callback
 * is then one possible interleaving of the original program, without data races; the
 * loading screen keeps animating because the loader reads its files all the time.
 * (threads.c logs a callback that takes a critical section the game thread holds.) */
#define MAX_TIMERS 16
typedef struct Timer {
    uint32_t id, delay, proc, user, periodic;
    volatile int stop;
    int on_owner;               /* runs on the creating thread from win32_timers_poll */
    uintptr_t owner;            /* rt_thread_tag of the creating thread */
    uint32_t next;              /* tick of the next call (owner timers) */
    int running;                /* owner timers: a callback is on the stack */
    uint32_t calls;
    pthread_t th;
    Ctx ctx;
    uint32_t stack;
} Timer;
static Timer *timers[MAX_TIMERS];
static pthread_mutex_t timer_lock = PTHREAD_MUTEX_INITIALIZER;
static int owner_timers;        /* number of live owner timers (fast path of the poll) */
#define TIMER_STACK (256u * 1024u)

/* Callbacks that must not run concurrently with the game thread (see above). */
static const uint32_t owner_thread_procs[] = {
    0x004852F0u,   /* loading screen: Direct3D 8 on a device without MULTITHREADED */
};

uint32_t thread_setup_tib(Ctx *c, uint32_t stack_lo, uint32_t stack_hi);
uint32_t threads_cs_enter_callback(void);
void threads_cs_leave_callback(uint32_t prev);

static void timer_fire(Timer *t)
{
    uint32_t args[5] = { t->id, 0, t->user, 0, 0 };
    t->ctx.r[4] = t->stack + TIMER_STACK - 16u;
    t->calls++;
    guest_call(&t->ctx, t->proc, 5, args);
}

static void *timer_main(void *arg)
{
    Timer *t = arg;
    uint64_t next = win32_tick_count() + t->delay;
    while (!t->stop) {
        uint32_t now = win32_tick_count();
        if ((int64_t)(next - now) > 0) {
            usleep((useconds_t)((next - now) * 1000u));
            continue;
        }
        timer_fire(t);
        if (!t->periodic)
            break;
        next += t->delay ? t->delay : 1u;
    }
    return NULL;
}

/* Called by the shims of the calls a loading thread makes all the time (ReadFile,
 * SetFilePointer, Sleep, WaitForSingleObject): runs the owner timers that are due
 * when the caller is their owner. */
void win32_timers_poll(void)
{
    if (!__atomic_load_n(&owner_timers, __ATOMIC_ACQUIRE))
        return;
    uintptr_t self = rt_thread_tag();
    for (int i = 0; i < MAX_TIMERS; i++) {
        pthread_mutex_lock(&timer_lock);
        Timer *t = timers[i];
        int due = t && t->on_owner && t->owner == self && !t->running && !t->stop &&
                  (int32_t)(win32_tick_count() - t->next) >= 0;
        if (due)
            t->running = 1;
        pthread_mutex_unlock(&timer_lock);
        if (!due)
            continue;
        uint32_t cs_prev = threads_cs_enter_callback();
        timer_fire(t);
        threads_cs_leave_callback(cs_prev);
        uint32_t now = win32_tick_count();
        t->next += t->delay ? t->delay : 1u;
        if ((int32_t)(now - t->next) > 0)   /* late: no burst of calls to catch up */
            t->next = now + (t->delay ? t->delay : 1u);
        t->running = 0;
        if (!t->periodic) {
            /* One-shot: done, the slot is freed as Windows does. */
            pthread_mutex_lock(&timer_lock);
            if (timers[i] == t) {
                timers[i] = NULL;
                __atomic_fetch_sub(&owner_timers, 1, __ATOMIC_RELEASE);
            }
            pthread_mutex_unlock(&timer_lock);
        }
    }
}

SHIM(winmm, timeSetEvent)
{
    uint32_t delay = ARG(0), proc = ARG(2), user = ARG(3), flags = ARG(4);
    if (flags & 0x30u) {   /* TIME_CALLBACK_EVENT_SET / _PULSE: not used by the game */
        rt_log("timeSetEvent: event callbacks are not supported (flags %X)", flags);
        stdcall_ret(c, 0, 5);
        return;
    }
    pthread_mutex_lock(&timer_lock);
    int slot = -1;
    for (int i = 0; i < MAX_TIMERS; i++)
        if (!timers[i]) { slot = i; break; }
    if (slot < 0) {
        pthread_mutex_unlock(&timer_lock);
        stdcall_ret(c, 0, 5);
        return;
    }
    Timer *t = calloc(1, sizeof(*t));
    t->id = (uint32_t)slot + 1u;
    t->delay = delay;
    t->proc = proc;
    t->user = user;
    t->periodic = flags & 1u;   /* TIME_PERIODIC */
    for (size_t i = 0; i < sizeof(owner_thread_procs) / sizeof(owner_thread_procs[0]); i++)
        if (proc == owner_thread_procs[i])
            t->on_owner = 1;
    t->owner = rt_thread_tag();
    t->next = win32_tick_count() + delay;
    t->stack = heap_alloc(TIMER_STACK);
    rt_fninit(&t->ctx);
#ifdef PUN_PROFILE
    t->ctx.prof = calloc(1, sizeof(RtProf));   /* host calls write through it */
#endif
    t->ctx.fcw = c->fcw;
    thread_setup_tib(&t->ctx, t->stack, t->stack + TIMER_STACK);
    timers[slot] = t;
    if (t->on_owner)
        __atomic_fetch_add(&owner_timers, 1, __ATOMIC_RELEASE);
    else
        pthread_create(&t->th, NULL, timer_main, t);
    pthread_mutex_unlock(&timer_lock);
    rt_log("timeSetEvent: timer %u every %u ms -> %08X(%08X)%s%s", t->id, delay, proc, user,
           t->periodic ? "" : " once", t->on_owner ? " (on the game thread)" : "");
    stdcall_ret(c, t->id, 5);
}

SHIM(winmm, timeKillEvent)
{
    uint32_t id = ARG(0);
    Timer *t = NULL;
    pthread_mutex_lock(&timer_lock);
    if (id >= 1u && id <= MAX_TIMERS) {
        t = timers[id - 1u];
        timers[id - 1u] = NULL;
        if (t && t->on_owner)
            __atomic_fetch_sub(&owner_timers, 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&timer_lock);
    if (!t) {
        stdcall_ret(c, 97u, 1);   /* MMSYSERR_INVALPARAM */
        return;
    }
    t->stop = 1;
    if (!t->on_owner && !pthread_equal(t->th, pthread_self()))
        pthread_join(t->th, NULL);
    rt_log("timeKillEvent: timer %u (%08X) after %u calls", t->id, t->proc, t->calls);
    /* The guest stack and the Timer stay allocated: a callback may still be on them
     * when the game kills its own timer from inside it. */
    stdcall_ret(c, 0, 1);
}

/* ---- winmm: the RIFF reader (mmio) is in mmio.c ---------------------------------- */

/* ---- msacm32 is in msacm.c ------------------------------------------------------- */

/* ---- binkw32 is in bink.c --------------------------------------------------------- */

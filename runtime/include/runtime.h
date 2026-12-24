/* Host-side runtime: guest memory layout, heap, thunks, guest calls, logging. */
#ifndef PUN_RUNTIME_H
#define PUN_RUNTIME_H

#include "recomp.h"

#include <stdarg.h>
#include <stddef.h>

/* Guest address space layout. */
#define GUEST_NULL_GUARD   0x00010000u   /* [0, guard) is never mapped */
#define GUEST_SCRATCH_BASE 0x00010000u   /* host-owned static structures (TIB, strings) */
#define GUEST_SCRATCH_END  0x003FF000u
#define GUEST_IMAGE_BASE   0x00400000u
#define GUEST_STACK_BASE   0x01000000u
#define GUEST_STACK_SIZE   0x00800000u
#define GUEST_HEAP_BASE    0x02000000u

/* Host thunks: fake guest code addresses that dispatch to host functions. They
 * are inside the mapped guest space (between the image and the stack): the
 * game's Intel-compiled code sometimes reads a few bytes at an imported
 * function's address (a dead load), which must not fault. */
#define THUNK_BASE   0x00F00000u
#define THUNK_STRIDE 4u
#define THUNK_MAX    8192u

/* Return address pushed when the host calls into guest code. */
#define GUEST_RETURN_MAGIC 0xFDFDFD00u

extern uint32_t g_guest_mem_size;

void mem_init(void);
/* Logs the host memory budget (Vita). */
void mem_report(const char *where);
uint32_t mem_heap_limit(void);

/* Scratch allocator for host-owned guest structures that live forever. */
uint32_t scratch_alloc(uint32_t size, uint32_t align);
uint32_t scratch_strdup(const char *s);

/* General guest heap (backs HeapAlloc / VirtualAlloc / COM objects). */
uint32_t heap_alloc(uint32_t size);
uint32_t heap_realloc(uint32_t ptr, uint32_t size);
void heap_free(uint32_t ptr);
uint32_t heap_size(uint32_t ptr);

uint32_t thunk_register(GuestFn fn, const char *name);
uint32_t thunk_register_unique(GuestFn fn, const char *name);
/* Gives every thunk of fn its own entry for cached call sites (GuestFastFn
 * convention: arguments read from the guest stack at esp, the result in the
 * return value; it leaves eax, ecx and esp in the context as the thunk would).
 * Not in profiling builds, which bill thunks in the generic entry. */
void thunk_set_fast(GuestFn fn, GuestFastFn fast);
extern uint32_t g_current_thunk;   /* address of the thunk last executed (for error messages) */
GuestFn thunk_lookup(uint32_t addr);
/* Dispatch entry of a thunk (`fast` with the GuestFastFn convention) for the
 * indirect call caches, or NULL when it has none. */
const GuestFunc *thunk_entry(uint32_t addr);
const char *thunk_name(uint32_t addr);
/* PUN_LOG_CALLS diagnostics: log a host call made through a thunk address. */
void rt_log_thunk_call(uint32_t addr);

/* Call guest code from the host (stdcall or cdecl; stack is restored either way). */
uint32_t guest_call(Ctx *c, uint32_t fn, int nargs, const uint32_t *args);
/* A cheap identity of the calling host thread: on the Vita the thread's TLS
 * pointer (TPIDRURO, one instruction; pthread_self is a system call and a list
 * search, and __thread variables are not per thread there). From the doc1 port. */
#if defined(__vita__)
static inline uintptr_t rt_thread_tag(void)
{
    uintptr_t v;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(v));
    return v;
}
#else
#include <pthread.h>
static inline uintptr_t rt_thread_tag(void) { return (uintptr_t)pthread_self(); }
#endif

/* Host pointer for a guest address. */
static inline void *gptr(uint32_t a) { return a ? (void *)(g_mem + a) : NULL; }
static inline char *gstr(uint32_t a) { return a ? (char *)(g_mem + a) : NULL; }
/* Guest buffer the host writes into (never NULL, unlike gstr). */
static inline char *gbuf(uint32_t a) { return (char *)(g_mem + a); }

/* Stack arguments of a stdcall import: ARG(0) is the first parameter. */
#define ARG(n) RD32(c->r[4] + 4u + 4u * (uint32_t)(n))

static inline void stdcall_ret(Ctx *c, uint32_t value, int nargs)
{
    c->r[0] = value;
    c->r[4] += 4u + 4u * (uint32_t)nargs;
}

void rt_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Native code writing guest memory a vertex buffer may hold (shim/src/d3d8.c keeps
 * the copies the render thread reads of the buffers the game rewrites up to date). */
void d3d_mem_written(uint32_t addr, uint32_t len);
void rt_fatal(Ctx *c, const char *fmt, ...) __attribute__((format(printf, 2, 3), noreturn));
void rt_missing_import(Ctx *c, const char *name);
/* Writes out the buffered log (before exiting). */
void rt_log_flush(void);
void rt_log_sync(void);   /* flushed and closed/reopened: on disk now (Vita) */
/* Hand-written natives (runtime/src/native_cfg.c): on unless native=0; native_check=1
 * compares them with the recompiled code. */
int rt_native_on(void);
int rt_native_check(void);
int rt_native_simd(void);   /* native_simd=0: the scalar paths */
/* The skinning on a worker thread (runtime/src/native_skin.c, skin_async=0 turns it
 * off): jobs run in order, numbered from 1. rt_skin_pending: the last unfinished job
 * writing guest memory in [addr, addr + len) (0: none); rt_skin_wait: until job
 * `seq` is done (any thread); rt_skin_drain: until every job is done;
 * rt_skin_copy: a copy of guest memory into host memory queued after the jobs so
 * far (returns its number: the copy is valid once it is done). */
uint32_t rt_skin_pending(uint32_t addr, uint32_t len);
void rt_skin_wait(uint32_t seq);
void rt_skin_wait_render(uint32_t seq);   /* the same, from the render thread (counted apart) */
uint64_t rt_skin_take_wait_us(int render);   /* microseconds waited since the last take */
void rt_skin_drain(void);
uint32_t rt_skin_copy(void *dst, uint32_t src, uint32_t len);
int rt_skin_queues(void);   /* the skin hook queues its work (no inline write) */

/* Game data directory (contains pun.exe and the game folders). */
extern char g_game_dir[1024];
extern char g_log_wait[128];
extern volatile int g_log_wait_hit;

#endif

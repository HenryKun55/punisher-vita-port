/* Guest address space, scratch allocator and guest heap. */
#include "runtime.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(__vita__)
#include <malloc.h>
/* newlib heap: the guest address space (160 MiB) plus host allocations (thread
 * stacks, the shader compiler, the renderer's buffers); textures live in vitaGL's
 * pools. With the extended memory mode (ATTRIBUTE2=12 in param.sfo); the rest of
 * it is vitaGL's. */
int _newlib_heap_size_user = 272 * 1024 * 1024;
#else
#include <sys/mman.h>
#endif

uint32_t g_guest_mem_size;

void mem_init(void)
{
#if defined(__vita__)
    g_guest_mem_size = 0x0A000000u;   /* 160 MiB: image + 128 MiB guest heap */
    g_mem = memalign(4096, g_guest_mem_size);
    if (!g_mem) {
        fprintf(stderr, "cannot allocate guest memory\n");
        exit(1);
    }
    memset(g_mem, 0, GUEST_HEAP_BASE);
#else
    g_guest_mem_size = 0x40000000u;   /* 1 GiB, committed lazily by the OS */
    void *p = mmap(NULL, 0x100000000ull, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) {
        perror("mmap guest space");
        exit(1);
    }
    g_mem = p;
    /* Everything but the null guard is read/write. Addresses past the heap stay
     * PROT_NONE so wild pointers fault instead of silently corrupting. */
    if (mprotect(g_mem + GUEST_NULL_GUARD, g_guest_mem_size - GUEST_NULL_GUARD, PROT_READ | PROT_WRITE) != 0) {
        perror("mprotect guest space");
        exit(1);
    }
#endif
}

uint32_t mem_heap_limit(void) { return g_guest_mem_size; }

#if defined(__vita__)
#include <psp2/kernel/sysmem.h>
#endif

#if defined(__vita__) && defined(PUN_MEMTRACE)
/* ---- host allocation trace (-DPUN_MEMTRACE=ON, Vita) ----------------------
 * malloc/calloc/realloc/memalign/posix_memalign/free are wrapped at link time
 * (-Wl,--wrap, CMakeLists.txt): every block is kept in a pointer table with the
 * return address of its caller, and the bytes live per call site are summed.
 * mem_report logs the sites holding most memory now and at the peak. A return
 * address maps to the ELF with
 *   arm-vita-eabi-addr2line -fe build-vita/punisher <addr - base + elf mem_report>
 * (the log gives the run time address of mem_report as "base"). */
#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>

void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t m);
void *__real_realloc(void *p, size_t n);
void *__real_memalign(size_t a, size_t n);
int __real_posix_memalign(void **r, size_t a, size_t n);
void __real_free(void *p);

#define MT_SITES 2048u
#define MT_PTRS (1u << 17)
typedef struct { uintptr_t ra; size_t live, peak_live; uint32_t blocks, allocs; } MtSite;
typedef struct { uintptr_t p; uint32_t size; uint32_t site; } MtPtr;
static MtSite mt_site[MT_SITES];
static MtPtr mt_ptr[MT_PTRS];
static uint32_t mt_nsites, mt_nptrs, mt_lost;
static size_t mt_live, mt_peak, mt_snap_live;
#define MT_TOP 12
static MtSite mt_snap[MT_TOP];
static SceKernelLwMutexWork mt_mutex;
static atomic_int mt_state;   /* 0 none, 1 initialising, 2 ready */

static void mt_lock(void)
{
    int st = atomic_load(&mt_state);
    if (st != 2) {
        int zero = 0;
        if (atomic_compare_exchange_strong(&mt_state, &zero, 1)) {
            sceKernelCreateLwMutex(&mt_mutex, "pun_memtrace", 0, 0, NULL);
            atomic_store(&mt_state, 2);
        }
        while (atomic_load(&mt_state) != 2) {}
    }
    sceKernelLockLwMutex(&mt_mutex, 1, NULL);
}
static void mt_unlock(void) { sceKernelUnlockLwMutex(&mt_mutex, 1); }

static uint32_t mt_hash(uintptr_t p) { return (uint32_t)((p >> 3) * 2654435761u) & (MT_PTRS - 1u); }

static uint32_t mt_site_of(uintptr_t ra)
{
    uint32_t h = (uint32_t)((ra >> 1) * 2654435761u) & (MT_SITES - 1u);
    for (uint32_t i = 0; i < MT_SITES; i++, h = (h + 1u) & (MT_SITES - 1u)) {
        if (mt_site[h].ra == ra)
            return h;
        if (!mt_site[h].ra && mt_nsites < MT_SITES - 1u) {
            mt_site[h].ra = ra;
            mt_nsites++;
            return h;
        }
    }
    return 0;   /* full: counted on whatever site 0 is */
}

static void mt_snapshot(void)
{
    /* The MT_TOP sites holding most memory now (selection, no allocation). */
    memset(mt_snap, 0, sizeof(mt_snap));
    for (uint32_t i = 0; i < MT_SITES; i++) {
        if (!mt_site[i].ra || !mt_site[i].live)
            continue;
        int k = MT_TOP;
        while (k > 0 && mt_snap[k - 1].live < mt_site[i].live)
            k--;
        if (k >= MT_TOP)
            continue;
        memmove(&mt_snap[k + 1], &mt_snap[k], (MT_TOP - 1 - k) * sizeof(MtSite));
        mt_snap[k] = mt_site[i];
    }
}

static void mt_remove(uintptr_t p)
{
    uint32_t h = mt_hash(p);
    for (uint32_t n = 0; n < MT_PTRS; n++, h = (h + 1u) & (MT_PTRS - 1u)) {
        if (!mt_ptr[h].p)
            return;   /* not tracked (allocated inside libc, or the table was full) */
        if (mt_ptr[h].p != p)
            continue;
        MtSite *s = &mt_site[mt_ptr[h].site];
        s->live -= mt_ptr[h].size;
        s->blocks--;
        mt_live -= mt_ptr[h].size;
        mt_nptrs--;
        /* Backward-shift deletion keeps the probe chains whole. */
        uint32_t hole = h;
        for (uint32_t j = (h + 1u) & (MT_PTRS - 1u); mt_ptr[j].p; j = (j + 1u) & (MT_PTRS - 1u)) {
            uint32_t home = mt_hash(mt_ptr[j].p);
            if (((j - home) & (MT_PTRS - 1u)) >= ((j - hole) & (MT_PTRS - 1u))) {
                mt_ptr[hole] = mt_ptr[j];
                hole = j;
            }
        }
        mt_ptr[hole].p = 0;
        return;
    }
}

static void mt_add(uintptr_t p, size_t size, uintptr_t ra)
{
    if (!p)
        return;
    mt_remove(p);   /* the same block seen twice (posix_memalign -> memalign) */
    if (mt_nptrs >= MT_PTRS - MT_PTRS / 8u) {
        mt_lost++;
        return;
    }
    uint32_t si = mt_site_of(ra);
    uint32_t h = mt_hash(p);
    while (mt_ptr[h].p)
        h = (h + 1u) & (MT_PTRS - 1u);
    mt_ptr[h].p = p;
    mt_ptr[h].size = (uint32_t)size;
    mt_ptr[h].site = si;
    mt_nptrs++;
    MtSite *s = &mt_site[si];
    s->live += size;
    s->blocks++;
    s->allocs++;
    if (s->live > s->peak_live)
        s->peak_live = s->live;
    mt_live += size;
    if (mt_live > mt_peak) {
        mt_peak = mt_live;
        if (mt_live >= mt_snap_live + (512u << 10)) {
            mt_snapshot();
            mt_snap_live = mt_live;
        }
    }
}

/* vitaGL's allocator of GPU-mapped memory (wrapped too): blocks it takes from
 * the newlib heap once its pools are full are counted at the site that called it,
 * not inside it. */
static volatile SceUID mt_outer_thread;
static volatile uintptr_t mt_outer_ra;
#define MT_RA_NOW ((uintptr_t)__builtin_extract_return_addr(__builtin_return_address(0)))
#define MT_RA (mt_outer_ra && mt_outer_thread == sceKernelGetThreadId() ? mt_outer_ra : MT_RA_NOW)

uint8_t *__real_vgl_reserve_data_pool(uint32_t n);
uint8_t *__wrap_vgl_reserve_data_pool(uint32_t n)
{
    uintptr_t ra = MT_RA_NOW;
    if (mt_outer_ra)
        return __real_vgl_reserve_data_pool(n);
    mt_outer_thread = sceKernelGetThreadId();
    mt_outer_ra = ra;
    uint8_t *p = __real_vgl_reserve_data_pool(n);
    mt_outer_ra = 0;
    return p;
}

void *__real_gpu_alloc_mapped_aligned_for_cpu(size_t a, size_t n);
void *__wrap_gpu_alloc_mapped_aligned_for_cpu(size_t a, size_t n)
{
    uintptr_t ra = MT_RA_NOW;
    if (mt_outer_ra)
        return __real_gpu_alloc_mapped_aligned_for_cpu(a, n);
    mt_outer_thread = sceKernelGetThreadId();
    mt_outer_ra = ra;
    void *p = __real_gpu_alloc_mapped_aligned_for_cpu(a, n);
    mt_outer_ra = 0;
    return p;
}

void *__wrap_malloc(size_t n)
{
    void *p = __real_malloc(n);
    mt_lock();
    mt_add((uintptr_t)p, n, MT_RA);
    mt_unlock();
    return p;
}

void *__wrap_calloc(size_t n, size_t m)
{
    void *p = __real_calloc(n, m);
    mt_lock();
    mt_add((uintptr_t)p, n * m, MT_RA);
    mt_unlock();
    return p;
}

void *__wrap_realloc(void *old, size_t n)
{
    void *p = __real_realloc(old, n);
    mt_lock();
    if (old && (p || !n))
        mt_remove((uintptr_t)old);
    mt_add((uintptr_t)p, n, MT_RA);
    mt_unlock();
    return p;
}

void *__wrap_memalign(size_t a, size_t n)
{
    void *p = __real_memalign(a, n);
    mt_lock();
    mt_add((uintptr_t)p, n, MT_RA);
    mt_unlock();
    return p;
}

int __wrap_posix_memalign(void **r, size_t a, size_t n)
{
    int e = __real_posix_memalign(r, a, n);
    if (e == 0) {
        mt_lock();
        mt_add((uintptr_t)*r, n, MT_RA);
        mt_unlock();
    }
    return e;
}

void __wrap_free(void *p)
{
    if (p) {
        mt_lock();
        mt_remove((uintptr_t)p);
        mt_unlock();
    }
    __real_free(p);
}

static void mt_log_top(const char *what, const MtSite *top, size_t total)
{
    rt_log("memtrace, top sites %s (of %u KiB traced):", what, (unsigned)(total >> 10));
    for (int i = 0; i < MT_TOP && top[i].ra; i++)
        rt_log("  site %08X: %u KiB live in %u blocks (peak %u KiB, %u allocations)", (unsigned)top[i].ra,
               (unsigned)(top[i].live >> 10), top[i].blocks, (unsigned)(top[i].peak_live >> 10), top[i].allocs);
}

static void mt_report(void)
{
    static MtSite now[MT_TOP], peak[MT_TOP];
    static size_t logged_peak;
    mt_lock();
    MtSite keep[MT_TOP];
    memcpy(keep, mt_snap, sizeof(keep));
    memcpy(peak, mt_snap, sizeof(peak));
    size_t live = mt_live, pk = mt_peak, snap_live = mt_snap_live;
    uint32_t nptrs = mt_nptrs, lost = mt_lost, nsites = mt_nsites;
    mt_snapshot();
    memcpy(now, mt_snap, sizeof(now));
    memcpy(mt_snap, keep, sizeof(keep));
    mt_unlock();
    rt_log("memtrace: %u KiB traced in %u blocks at %u sites (%u untraced), peak %u KiB; base mem_report=%08X",
           (unsigned)(live >> 10), nptrs, nsites, lost, (unsigned)(pk >> 10), (unsigned)(uintptr_t)&mem_report);
    mt_log_top("now", now, live);
    if (snap_live > logged_peak) {
        mt_log_top("at the peak", peak, snap_live);
        logged_peak = snap_live;
    }
}
#endif

#if defined(__vita__) && !defined(PUN_MEMTRACE)
/* A failed allocation, in the log with its size and caller (the heap's real room is
 * logged with it): the console's crashes "in some areas" were not explained by any
 * line of punisher.log. The wrappers cost one test per call (CMakeLists.txt). The
 * log line is the whole of it: the callers go on (or crash) as before. */
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t m);
void *__real_realloc(void *p, size_t n);
void *__real_memalign(size_t a, size_t n);
int __real_posix_memalign(void **r, size_t a, size_t n);

static void alloc_failed(const char *what, size_t n, uintptr_t ra)
{
    static volatile int busy;
    static int logged;
    if (busy || logged >= 40)
        return;
    busy = 1;
    logged++;
    rt_log("MALLOC FAILED: %s(%u bytes) called from %08X (failure %d)", what, (unsigned)n, (unsigned)ra, logged);
    mem_report("malloc failed");
    rt_log_flush();
    busy = 0;
}
#define ALLOC_RA ((uintptr_t)__builtin_extract_return_addr(__builtin_return_address(0)))

void *__wrap_malloc(size_t n)
{
    void *p = __real_malloc(n);
    if (!p && n)
        alloc_failed("malloc", n, ALLOC_RA);
    return p;
}

void *__wrap_calloc(size_t n, size_t m)
{
    void *p = __real_calloc(n, m);
    if (!p && n && m)
        alloc_failed("calloc", n * m, ALLOC_RA);
    return p;
}

void *__wrap_realloc(void *old, size_t n)
{
    void *p = __real_realloc(old, n);
    if (!p && n)
        alloc_failed("realloc", n, ALLOC_RA);
    return p;
}

void *__wrap_memalign(size_t a, size_t n)
{
    void *p = __real_memalign(a, n);
    if (!p && n)
        alloc_failed("memalign", n, ALLOC_RA);
    return p;
}

int __wrap_posix_memalign(void **r, size_t a, size_t n)
{
    int e = __real_posix_memalign(r, a, n);
    if (e && n)
        alloc_failed("posix_memalign", n, ALLOC_RA);
    return e;
}
#endif

/* Host memory budget in the log (Vita: newlib heap and the system's free memory). */
void mem_report(const char *where)
{
#if defined(__vita__)
    struct mallinfo mi = mallinfo();
    SceKernelFreeMemorySizeInfo fm;
    memset(&fm, 0, sizeof(fm));
    fm.size = sizeof(fm);
    sceKernelGetFreeMemorySize(&fm);
    /* The peaks since start: newlib in use, system main memory free at the least. */
    static size_t peak_used, low_main = (size_t)-1;
    if ((size_t)mi.uordblks > peak_used)
        peak_used = (size_t)mi.uordblks;
    if ((size_t)fm.size_user < low_main)
        low_main = (size_t)fm.size_user;
    /* "free in it" is what the arena taken so far still holds: the heap goes on growing
     * to its size (_newlib_heap_size_user), so the room left is the heap's size less
     * what is in use. */
    extern int _newlib_heap_size_user;
    const size_t heap = (size_t)_newlib_heap_size_user;
    const size_t room = heap > (size_t)mi.uordblks ? heap - (size_t)mi.uordblks : 0;
    rt_log("memory (%s): newlib %u KiB in use (peak %u) of %u KiB taken, heap %u KiB, room left %u KiB; system free: "
           "main %u KiB (low %u), cdram %u KiB, phycont %u KiB",
           where, (unsigned)(mi.uordblks >> 10), (unsigned)(peak_used >> 10), (unsigned)(mi.arena >> 10),
           (unsigned)(heap >> 10), (unsigned)(room >> 10), (unsigned)(fm.size_user >> 10), (unsigned)(low_main >> 10),
           (unsigned)(fm.size_cdram >> 10), (unsigned)(fm.size_phycont >> 10));
#if defined(PUN_MEMTRACE)
    mt_report();
#endif
#else
    (void)where;
#endif
}

/* ---- scratch ------------------------------------------------------------ */

static uint32_t scratch_top = GUEST_SCRATCH_BASE;

static pthread_mutex_t scratch_lock = PTHREAD_MUTEX_INITIALIZER;

uint32_t scratch_alloc(uint32_t size, uint32_t align)
{
    pthread_mutex_lock(&scratch_lock);
    uint32_t a = (scratch_top + align - 1u) & ~(align - 1u);
    if (a + size > GUEST_SCRATCH_END) {
        fprintf(stderr, "guest scratch area exhausted\n");
        exit(1);
    }
    scratch_top = a + size;
    pthread_mutex_unlock(&scratch_lock);
    memset(g_mem + a, 0, size);
    return a;
}

uint32_t scratch_strdup(const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1u;
    uint32_t a = scratch_alloc(n, 1);
    memcpy(g_mem + a, s, n);
    return a;
}

/* ---- heap ---------------------------------------------------------------
 * Boundary-tag allocator with segregated free lists. Every block starts with a
 * 16-byte header: size|used, previous block size, and free-list links. Payloads
 * are 16-byte aligned, which also satisfies what MSVC code expects from HeapAlloc.
 */

#define HDR 16u
#define MIN_BLOCK 32u
#define NBINS 64

static uint32_t heap_start, heap_end;
static uint32_t bins[NBINS];

static inline uint32_t b_size(uint32_t b) { return RD32(b) & ~15u; }
static inline int b_used(uint32_t b) { return (int)(RD32(b) & 1u); }
static inline void b_set(uint32_t b, uint32_t size, int used) { WR32(b, size | (uint32_t)used); }
static inline uint32_t b_prev_size(uint32_t b) { return RD32(b + 4u); }

static int bin_of(uint32_t size)
{
    if (size < 1024u)
        return (int)(size / 32u);                       /* 0..31, exact classes */
    int lg = 31 - __builtin_clz(size);                   /* 10..31 */
    int bin = 32 + (lg - 10) * 2 + (int)((size >> (lg - 1)) & 1u);
    return bin < NBINS ? bin : NBINS - 1;
}

static void list_remove(uint32_t b)
{
    uint32_t prev = RD32(b + 8u), next = RD32(b + 12u);
    if (prev)
        WR32(prev + 12u, next);
    else
        bins[bin_of(b_size(b))] = next;
    if (next)
        WR32(next + 8u, prev);
}

static void list_insert(uint32_t b)
{
    int i = bin_of(b_size(b));
    WR32(b + 8u, 0);
    WR32(b + 12u, bins[i]);
    if (bins[i])
        WR32(bins[i] + 8u, b);
    bins[i] = b;
}

static void set_block(uint32_t b, uint32_t size, int used)
{
    b_set(b, size, used);
    uint32_t n = b + size;
    if (n < heap_end)
        WR32(n + 4u, size);
}

static void heap_init(void)
{
    heap_start = GUEST_HEAP_BASE;
    heap_end = mem_heap_limit() - HDR;
    uint32_t size = heap_end - heap_start;
    set_block(heap_start, size, 0);
    WR32(heap_start + 4u, 0);
    b_set(heap_end, 0, 1);       /* sentinel */
    list_insert(heap_start);
}

static uint32_t heap_alloc_locked(uint32_t size)
{
    if (!heap_start)
        heap_init();
    uint32_t need = (size + HDR + 15u) & ~15u;
    if (need < MIN_BLOCK)
        need = MIN_BLOCK;
    for (int i = bin_of(need); i < NBINS; i++) {
        for (uint32_t b = bins[i]; b; b = RD32(b + 12u)) {
            uint32_t bs = b_size(b);
            if (bs < need)
                continue;
            list_remove(b);
            if (bs - need >= MIN_BLOCK) {
                set_block(b, need, 1);
                uint32_t rest = b + need;
                set_block(rest, bs - need, 0);
                list_insert(rest);
            } else {
                set_block(b, bs, 1);
            }
            return b + HDR;
        }
    }
    return 0;
}

static void heap_free_locked(uint32_t ptr)
{
    if (!ptr)
        return;
    uint32_t b = ptr - HDR;
    uint32_t size = b_size(b);
    uint32_t n = b + size;
    if (n < heap_end && !b_used(n)) {
        list_remove(n);
        size += b_size(n);
    }
    if (b > heap_start) {
        uint32_t p = b - b_prev_size(b);
        if (!b_used(p)) {
            list_remove(p);
            size += b_size(p);
            b = p;
        }
    }
    set_block(b, size, 0);
    list_insert(b);
}

uint32_t heap_size(uint32_t ptr)
{
    return ptr ? b_size(ptr - HDR) - HDR : 0;
}

/* The guest threads share the heap. */
static pthread_mutex_t heap_lock = PTHREAD_MUTEX_INITIALIZER;

/* Highest address handed out so far, logged in 16 MiB steps (memory budget). */
static uint32_t heap_top, heap_top_logged;

uint32_t heap_alloc(uint32_t size)
{
    pthread_mutex_lock(&heap_lock);
    uint32_t p = heap_alloc_locked(size);
    if (p && p + size > heap_top) {
        heap_top = p + size;
        if (heap_top - GUEST_HEAP_BASE >= heap_top_logged + (16u << 20)) {
            heap_top_logged = (heap_top - GUEST_HEAP_BASE) & ~((16u << 20) - 1u);
            rt_log("guest heap: %u MiB in use at the top", (heap_top - GUEST_HEAP_BASE) >> 20);
        }
    }
    pthread_mutex_unlock(&heap_lock);
    if (!p)
        rt_log("guest heap: out of memory for %u bytes", size);
    return p;
}

void heap_free(uint32_t ptr)
{
    pthread_mutex_lock(&heap_lock);
    heap_free_locked(ptr);
    pthread_mutex_unlock(&heap_lock);
}

uint32_t heap_realloc(uint32_t ptr, uint32_t size)
{
    if (!ptr)
        return heap_alloc(size);
    pthread_mutex_lock(&heap_lock);
    uint32_t old = heap_size(ptr);
    uint32_t n = ptr;
    if (size > old) {
        n = heap_alloc_locked(size);
        if (n) {
            memcpy(g_mem + n, g_mem + ptr, old);
            heap_free_locked(ptr);
        }
    }
    pthread_mutex_unlock(&heap_lock);
    return n;
}

/* The kernel semaphores the program holds (Vita): sceKernelCreateSema and
 * sceKernelDeleteSema wrapped at link time (-Wl,--wrap, CMakeLists.txt).
 *
 * The console has a limit on them that the emulator does not: the vitasdk's
 * pthread makes every mutex and condition variable a semaphore, OpenSSL takes
 * a lock (an rwlock: several of them) per certificate and per BIO, and the
 * update check's full certificate list ran out of them ("BIO_new: malloc
 * failure"). The update check logs the count (vita_update.c). */
#if defined(__vita__)
#include <psp2/kernel/threadmgr.h>

#include "vita_update.h"

SceUID __real_sceKernelCreateSema(const char *name, SceUInt attr, int init, int max, SceKernelSemaOptParam *opt);
int __real_sceKernelDeleteSema(SceUID id);

static volatile int s_live, s_peak, s_refused, s_last_error;

SceUID __wrap_sceKernelCreateSema(const char *name, SceUInt attr, int init, int max, SceKernelSemaOptParam *opt)
{
    SceUID id = __real_sceKernelCreateSema(name, attr, init, max, opt);
    if (id >= 0) {
        int n = __atomic_add_fetch(&s_live, 1, __ATOMIC_RELAXED);
        if (n > s_peak)
            s_peak = n;
    } else {
        __atomic_add_fetch(&s_refused, 1, __ATOMIC_RELAXED);
        s_last_error = id;
    }
    return id;
}

int __wrap_sceKernelDeleteSema(SceUID id)
{
    int r = __real_sceKernelDeleteSema(id);
    if (r >= 0)
        __atomic_sub_fetch(&s_live, 1, __ATOMIC_RELAXED);
    return r;
}

void vita_sema_count(int *live, int *peak, int *refused, int *last_error)
{
    *live = s_live;
    *peak = s_peak;
    *refused = s_refused;
    *last_error = s_last_error;
}
#endif

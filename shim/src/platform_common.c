/* Platform-independent input plumbing shared by the SDL and Vita backends. */
#include "settings.h"
#include "menu_art.h"
#include "pad_input.h"
#include "platform.h"
#include "runtime.h"
#include "shim.h"
#if defined(__vita__)
uint64_t rq_busy_total_us(void);   /* render_queue.c (its header needs GL) */
#endif

#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8_t g_key_state[256];
int g_trace_next_frame;
MouseState g_mouse;

#define KEYQ 256
static KeyEvent keyq[KEYQ];
static unsigned keyq_head, keyq_tail;

void platform_push_key(uint8_t dik, int down)
{
    unsigned next = (keyq_tail + 1u) % KEYQ;
    if (next == keyq_head)
        return;
    keyq[keyq_tail].dik = dik;
    keyq[keyq_tail].down = (uint8_t)down;
    keyq[keyq_tail].time = win32_tick_count();
    keyq_tail = next;
}

int platform_pop_key_event(KeyEvent *out)
{
    if (keyq_head == keyq_tail)
        return 0;
    *out = keyq[keyq_head];
    keyq_head = (keyq_head + 1u) % KEYQ;
    return 1;
}

/* Press or release a key the way the real keyboard does: DirectInput state and
 * buffer, plus the Win32 key messages (the game reads its keys from those). */
void platform_key(uint8_t dik, int down)
{
    g_key_state[dik] = down ? 0x80 : 0;
    platform_push_key(dik, down);
    user32_key_message(dik, down, 0);
}

static void ft_init_once(void);

/* PUN_INPUT_FILE=path: more script read while the game runs, one action per line
 * (same actions as PUN_INPUT, without the time), done as soon as it is read. A QA
 * script appends to the file when the log shows the game is ready for it. On the
 * Vita (no environment) the file is ux0:data/punisher/input_more.txt, used when it
 * exists at start (tools/qa/vita_mission.sh writes it through Vita3K's ux0). */
#if defined(__vita__)
#define INPUT_MORE_PATH "ux0:data/punisher/input_more.txt"
static const char *input_more_path(void)
{
    FILE *f = fopen(INPUT_MORE_PATH, "r");
    if (!f)
        return NULL;
    fclose(f);
    return INPUT_MORE_PATH;
}
#else
static const char *input_more_path(void) { return getenv("PUN_INPUT_FILE"); }
#endif
static char in_buf[16384];
static size_t in_len;
static long in_off;

/* New complete lines of the file appended to the script as "<now>:action,". */
static const char *input_file_poll(const char *script, Uint32 now)
{
    static const char *path;
    static int init;
    static Uint32 last;
    if (!init) {
        init = 1;
        path = input_more_path();
    }
    if (!path || (last && now - last < 50u))
        return script;
    last = now ? now : 1;
    FILE *f = fopen(path, "r");
    if (!f)
        return script;
    char line[600];
    if (fseek(f, in_off, SEEK_SET) == 0) {
        if (!script || !*script)
            in_len = 0, script = NULL;   /* all done: start the buffer over */
        while (fgets(line, sizeof(line), f)) {
            size_t n = strlen(line);
            if (!n || line[n - 1] != '\n')
                break;                   /* a line still being written */
            in_off += (long)n;
            line[--n] = 0;
            if (n && line[n - 1] == '\r')
                line[--n] = 0;
            if (!n || line[0] == '#')
                continue;
            int w = snprintf(in_buf + in_len, sizeof(in_buf) - in_len, "%u:%s,", (unsigned)now, line);
            if (w <= 0 || (size_t)w >= sizeof(in_buf) - in_len) {
                rt_log("[input] PUN_INPUT_FILE: buffer full, line dropped");
                continue;
            }
            if (!script)
                script = in_buf + in_len;
            in_len += (size_t)w;
        }
    }
    fclose(f);
    return script;
}

/* PUN_INPUT="ms:action,ms:action,...": scripted input for automated testing.
 * Actions: a DIK code in hex (tap), "mx+N"/"my+N" relative mouse motion, "lmb" click,
 * "pad+N"/"pad-N" press/release pad control N (hex, PadControl in pad_input.h) the
 * way the Vita's pad does (shim/src/pad_input.c), "axisN=V" set controller axis N
 * (PadAxis: 0 lx, 1 ly, 2 rx, 3 ry, 4 lt, 5 rt) to V in -100..100 (held until
 * set again; desktop), "ptr=X/Y" the host mouse moving to window point X,Y (desktop:
 * through the real mouse's handling), "key+K"/"key-K" hold/release DIK
 * code K (hex), "diag=N" renderer diagnostic mode N, "shot=NAME" a screenshot of
 * the next frame named NAME (Vita: captured from the Vita3K window by
 * tools/qa_vita3k.sh), "dump=NAME" the executable's data section into NAME.bin
 * (finding game state by comparing dumps), "profreset" restart the profile (PUN_PROFILE builds),
 * "overlay=1|0" open or close the F10 overlay (desktop), "set=KEY=N" change a
 * setting (settings.c) as the overlay would,
 * "gyro=YAW/PITCH" a scripted turn of the console in rad/s (pad_input.c),
 * "slaughter=MS" the game's black and white of a kill started, MS long (game_options.c),
 * "life=F" the player's health to F of its most (0..1, qa_life.c),
 * "mark=NAME" end the frame-time segment so far (logged) and start one named NAME,
 * "wait=TEXT" hold the script until a log line holding TEXT is written (or "wait=TEXT@SECONDS": or
 * that long has passed; default 600 s), "sleep=MS" hold it MS (the times of a wait-driven script
 * are all 0: it follows the game, not a clock; tools/qa/chop2_autoplay.sh),
 * "quit" end the process (the profile written first). */
static Uint32 qa_deadline;
void platform_scripted_input(void)
{
    static const char *script;
    static int init;
    static Uint32 t0;
    if (!init) {
        init = 1;
        script = getenv("PUN_INPUT");
#if defined(__vita__)
        /* No environment on the Vita: read the script from a file. */
        static char buf[4096];
        FILE *f = fopen("ux0:data/punisher/input.txt", "r");
        if (f) {
            size_t n = fread(buf, 1, sizeof(buf) - 1, f);
            buf[n] = 0;
            fclose(f);
            script = buf;
        }
#endif
        /* QA autoplay (qa_level.c): ux0:data/punisher/qa_autoplay.txt, its do= lines, are the script */
        if (qa_autoplay_script()) {
            static char qa_buf[16384];
            snprintf(qa_buf, sizeof(qa_buf), "%s", qa_autoplay_script());
            script = qa_buf;
        }
        /* The fixed script first, then the file (its times restart from now). */
        if (script && input_more_path()) {
            snprintf(in_buf, sizeof(in_buf), "%s%s", script, script[0] && script[strlen(script) - 1] != ',' ? "," : "");
            in_len = strlen(in_buf);
            script = in_buf;
        }
        t0 = win32_tick_count();
        ft_init_once();
    }
    pad_tick();
    static uint8_t release_dik;
    static int release_lmb;
    static Uint32 release_at;
    /* Nothing scripted (left): no clock query. Called on every message poll, at a
     * rate that follows real time, so a query here would make PUN_FAKE_CLOCK runs
     * depend on real time (and costs a system call on the Vita). */
    static int file_mode = -1;
    if (file_mode < 0)
        file_mode = input_more_path() != NULL;
    if (file_mode)
        script = input_file_poll(script, win32_tick_count() - t0);
    if (qa_deadline && (!script || !*script) && win32_tick_count() - t0 >= qa_deadline) {   /* a script that ended or never will */
        rt_log("[input] deadline reached: quit");
        platform_shutdown();
        exit(0);
    }
    if ((!script || !*script) && !release_dik && !release_lmb)
        return;
    Uint32 now = win32_tick_count() - t0;
    static Uint32 dbg;
    static int input_debug = -1;
    if (input_debug < 0)
        input_debug = getenv("PUN_INPUT_DEBUG") != NULL;
    if (input_debug && now / 2000u != dbg) {
        dbg = now / 2000u;
        rt_log("[input-debug] now %u rel %u/%d at %u next '%.12s'", now, release_dik, release_lmb, release_at,
               script ? script : "(end)");
    }
    if ((release_dik || release_lmb) && now >= release_at) {
        if (release_dik) {
            platform_key(release_dik, 0);
            release_dik = 0;
        }
        if (release_lmb) {
            g_mouse.buttons[0] = 0;
            user32_post_message(0x0202, 0, ((uint32_t)g_mouse.y << 16) | ((uint32_t)g_mouse.x & 0xFFFFu));
            release_lmb = 0;
        }
    }
    static int waiting;
    static Uint32 wait_until, hold_until;
    if (qa_deadline && now >= qa_deadline) {
        rt_log("[input] deadline reached: quit");
        platform_shutdown();
        exit(0);
    }
    if (waiting) {
        if (!g_log_wait_hit && now < wait_until)
            return;
        rt_log("[input] wait '%s' %s", g_log_wait, g_log_wait_hit ? "seen" : "timed out");
        g_log_wait[0] = 0;
        g_log_wait_hit = 0;
        waiting = 0;
    }
    while (script && *script && !release_dik && !release_lmb) {
        unsigned long at = strtoul(script, NULL, 10);
        if (now < at || now < hold_until)
            return;
        const char *act = strchr(script, ':');
        if (!act)
            break;
        act++;
        const char *end = strchr(act, ',');
        size_t n = end ? (size_t)(end - act) : strlen(act);
        char buf[600];
        snprintf(buf, sizeof(buf), "%.*s", (int)n, act);
        rt_log("[input] t=%lu %s", at, buf);
        if (!strncmp(buf, "diag=", 5) || !strncmp(buf, "shot=", 5) || !strcmp(buf, "quit") ||
            !strcmp(buf, "profreset")) {
            if (buf[0] == 'p') {
#ifdef PUN_PROFILE
                rt_prof_reset(0);   /* measure from here (after loading) */
#endif
            } else if (buf[0] == 'd')
                render_diag_set(atoi(buf + 5));
            else if (buf[0] == 's')
                render_shot_request(buf + 5);
            else {
                rt_log("[input] quit");
#ifdef PUN_PROFILE
                rt_prof_flush();
#endif
                platform_shutdown();
                exit(0);
            }
            script = end ? end + 1 : NULL;
            continue;
        }
        if (!strncmp(buf, "sleep=", 6)) {
            hold_until = now + (Uint32)atoi(buf + 6);
            script = end ? end + 1 : NULL;
            continue;
        }
        if (!strncmp(buf, "arm=", 4)) {
            /* listen for TEXT from now on (before the action that causes it), a "wait=@SEC" then waits for it */
            snprintf(g_log_wait, sizeof(g_log_wait), "%s", buf + 4);
            g_log_wait_hit = 0;
            script = end ? end + 1 : NULL;
            continue;
        }
        if (!strncmp(buf, "deadline=", 9)) {
            qa_deadline = (Uint32)atoi(buf + 9) * 1000u;   /* the run ends (quit) this many seconds in, whatever it waits for */
            script = end ? end + 1 : NULL;
            continue;
        }
        if (!strncmp(buf, "wait=", 5)) {
            const char *at_sign = strrchr(buf + 5, '@');
            unsigned secs = at_sign ? (unsigned)atoi(at_sign + 1) : 600u;
            size_t tl = at_sign ? (size_t)(at_sign - (buf + 5)) : strlen(buf + 5);
            if (tl) {   /* "wait=@SEC": for the text "arm=" set */
                snprintf(g_log_wait, sizeof(g_log_wait), "%.*s", (int)tl, buf + 5);
                g_log_wait_hit = 0;
            }
            wait_until = now + secs * 1000u;
            waiting = 1;
            script = end ? end + 1 : NULL;
            return;
        }
        if (!strncmp(buf, "life=", 5)) {
            qa_life_set((float)atof(buf + 5));   /* the player's health, F of the most (qa_life.c) */
            script = end ? end + 1 : NULL;
            continue;
        }
        if (!strncmp(buf, "slaughter=", 10)) {
            qa_slaughter_set(atoi(buf + 10));   /* slaughter mode's black and white, MS long (game_options.c) */
            script = end ? end + 1 : NULL;
            continue;
        }
        if (!strncmp(buf, "art=", 4)) {
            g_menu_art_off = atoi(buf + 4) == 0;   /* the port's menu art off (QA) */
            script = end ? end + 1 : NULL;
            continue;
        }
        if (!strncmp(buf, "mark=", 5)) {
            platform_frame_time_mark(buf + 5);   /* a new frame-time segment */
            script = end ? end + 1 : NULL;
            continue;
        }
        if (!strncmp(buf, "dump=", 5)) {
            /* pun.exe's data section (0x61E000..0x1104154, bss included), for
             * finding game state by comparing dumps. */
            char path[64];
            snprintf(path, sizeof(path), "%s.bin", buf + 5);
            FILE *f = fopen(path, "wb");
            if (f) {
                fwrite(g_mem + 0x61E000u, 1, 0xAE6154u, f);
                fclose(f);
            }
            script = end ? end + 1 : NULL;
            continue;
        }
        if (!strncmp(buf, "skip=", 5)) {
            /* "skip=A-B": drop the draw calls A..B-1 of every frame (d3d8.c), "skip=0-0" ends it */
            extern uint32_t g_skip_draw_lo, g_skip_draw_hi;
            const char *dash = strchr(buf + 5, '-');
            g_skip_draw_lo = (uint32_t)strtoul(buf + 5, NULL, 10);
            g_skip_draw_hi = dash ? (uint32_t)strtoul(dash + 1, NULL, 10) : g_skip_draw_lo + 1u;
            script = end ? end + 1 : NULL;
            continue;
        }
        if (strcmp(buf, "trace") == 0) {
            g_trace_next_frame = 1;   /* log the next frame's draws and save it */
            script = end ? end + 1 : NULL;
            continue;
        }
#if !defined(__vita__)
        if (!strncmp(buf, "overlay=", 8)) {
            platform_overlay_set(atoi(buf + 8) != 0);   /* the F10 overlay (QA) */
            script = end ? end + 1 : NULL;
            continue;
        }
#endif
        if (!strncmp(buf, "set=", 4) && strchr(buf + 4, '=')) {
            /* "set=KEY=VALUE": change a setting as the overlay does (QA). */
            const char *eq = strchr(buf + 4, '=');
            for (int i = 0; i < settings_count(); i++) {
                SettingOption *o = settings_option(i);
                if (strlen(o->key) == (size_t)(eq - buf - 4) && !strncmp(o->key, buf + 4, (size_t)(eq - buf - 4)))
                    settings_set(o, atoi(eq + 1));
            }
            script = end ? end + 1 : NULL;
            continue;
        }
#if !defined(__vita__)
        if (!strncmp(buf, "ptr=", 4) && strchr(buf, '/')) {
            platform_host_pointer(atoi(buf + 4), atoi(strchr(buf, '/') + 1), -1);
            script = end ? end + 1 : NULL;
            continue;
        }
#endif
        if (!strncmp(buf, "gyro=", 5) && strchr(buf, '/')) {
            pad_gyro_script((float)atof(buf + 5), (float)atof(strchr(buf, '/') + 1));   /* rad/s (pad_input.c) */
            script = end ? end + 1 : NULL;
            continue;
        }
        if (!strncmp(buf, "axis", 4) && strchr(buf, '=')) {
            pad_axis_set((PadAxis)atoi(buf + 4), atoi(strchr(buf, '=') + 1));
            script = end ? end + 1 : NULL;
            continue;
        }
        if ((!strncmp(buf, "pad", 3) || !strncmp(buf, "key", 3)) && (buf[3] == '+' || buf[3] == '-')) {
            uint32_t v = (uint32_t)strtoul(buf + 4, NULL, 16);
            if (buf[0] == 'p') {
                pad_control((PadControl)v, buf[3] == '+');
            } else {
                pad_key((uint8_t)v, buf[3] == '+');
            }
            script = end ? end + 1 : NULL;
            continue;
        }
        if (strcmp(buf, "lmb") == 0) {
            g_mouse.buttons[0] = 0x80;
            user32_post_message(0x0201, 0, ((uint32_t)g_mouse.y << 16) | ((uint32_t)g_mouse.x & 0xFFFFu));
            release_lmb = 1;
        } else if (buf[0] == 'm' && (buf[1] == 'x' || buf[1] == 'y')) {
            int v = atoi(buf + 2);
            if (buf[1] == 'x') {
                g_mouse.dx += v;
                g_mouse.x += v;
            } else {
                g_mouse.dy += v;
                g_mouse.y += v;
            }
            user32_post_message(0x0200, 0, ((uint32_t)g_mouse.y << 16) | ((uint32_t)g_mouse.x & 0xFFFFu));
        } else {
            uint8_t dik = (uint8_t)strtoul(buf, NULL, 16);
            platform_key(dik, 1);
            release_dik = dik;
        }
        release_at = now + 100;
        script = end ? end + 1 : NULL;
    }
}


/* ---- frame-time summary (QA) ------------------------------------------------
 * Frame times of the game thread (Present to Present) and of the render thread
 * (swap to swap; with the render thread off both are the game thread), on a host
 * clock (the game's clock may be fake). Logged every 10 s, per segment between
 * "mark=NAME" script actions, and for the whole run at exit. */
#define FT_BUCKET_US 100u            /* 0.1 ms buckets */
#define FT_BUCKETS 5001              /* up to 500 ms, the last one holds the rest */

typedef struct FtHist {
    uint32_t n[FT_BUCKETS];
    uint64_t count, sum_us, max_us;
} FtHist;

enum { FT_WINDOW, FT_SEGMENT, FT_TOTAL, FT_SPANS };
static FtHist ft_hist[FT_THREADS][FT_SPANS];
static uint64_t ft_last[FT_THREADS];
static uint64_t ft_span_start[FT_SPANS];
#if defined(__vita__)
static uint64_t ft_busy_start[FT_SPANS];   /* rq_busy_total_us at the span's start */
#endif
static char ft_segment_name[32] = "start";
static SDL_mutex *ft_lock;
static const char *const ft_thread_names[FT_THREADS] = { "game", "render", "swap-block" };

static uint64_t ft_now_us(void)
{
    static uint64_t freq;
    if (!freq)
        freq = SDL_GetPerformanceFrequency();
    return SDL_GetPerformanceCounter() * 1000000ull / freq;
}

static void ft_add(FtHist *h, uint64_t us)
{
    uint64_t b = us / FT_BUCKET_US;
    h->n[b < FT_BUCKETS ? b : FT_BUCKETS - 1]++;
    h->count++;
    h->sum_us += us;
    if (us > h->max_us)
        h->max_us = us;
}

/* Upper edge of the bucket holding the p-th percentile, in ms. */
static double ft_pct(const FtHist *h, double p)
{
    uint64_t want = (uint64_t)(p * (double)h->count + 0.999999), seen = 0;
    for (int i = 0; i < FT_BUCKETS; i++) {
        seen += h->n[i];
        if (seen >= want && seen)
            return i == FT_BUCKETS - 1 ? (double)h->max_us / 1000.0 : (double)(i + 1) * FT_BUCKET_US / 1000.0;
    }
    return 0.0;
}

static void ft_log_span(const char *what, int span, uint64_t now)
{
    char line[512];
    int len = snprintf(line, sizeof(line), "frametime %s (%.1f s):", what,
                       (double)(now - ft_span_start[span]) / 1e6);
    for (int t = 0; t < FT_THREADS && len < (int)sizeof(line); t++) {
        const FtHist *h = &ft_hist[t][span];
        if (!h->count)
            continue;
        len += snprintf(line + len, sizeof(line) - (size_t)len,
                        " %s %llu frames avg %.2f p50 %.1f p95 %.1f max %.1f ms%s", ft_thread_names[t],
                        (unsigned long long)h->count, (double)h->sum_us / (double)h->count / 1000.0,
                        ft_pct(h, 0.50), ft_pct(h, 0.95), (double)h->max_us / 1000.0, t + 1 < FT_THREADS ? ";" : "");
    }
#if defined(__vita__)
    /* The render thread's share: its time running commands per frame, without the
     * swap's wait (render CPU), and that wait (display/GPU), so a slow window shows
     * whether the game, the render thread or the GPU held it. */
    {
        const uint64_t busy = rq_busy_total_us(), frames = ft_hist[FT_RENDER][span].count;
        const uint64_t wait = ft_hist[FT_SWAP][span].sum_us, spent = busy - ft_busy_start[span];
        if (frames && len < (int)sizeof(line))
            snprintf(line + len, sizeof(line) - (size_t)len, "; render cpu avg %.2f ms + swap wait %.2f ms",
                     (double)(spent > wait ? spent - wait : 0) / (double)frames / 1000.0,
                     (double)wait / (double)frames / 1000.0);
    }
#endif
    rt_log("%s", line);
}

static void ft_reset(int span, uint64_t now)
{
#if defined(__vita__)
    ft_busy_start[span] = rq_busy_total_us();
#endif
    for (int t = 0; t < FT_THREADS; t++)
        memset(&ft_hist[t][span], 0, sizeof(FtHist));
    ft_span_start[span] = now;
}

static void ft_init_once(void)
{
    static SDL_SpinLock init_lock;
    if (SDL_AtomicGetPtr((void **)&ft_lock))
        return;
    SDL_AtomicLock(&init_lock);
    if (!ft_lock) {
        uint64_t now = ft_now_us();
        for (int s = 0; s < FT_SPANS; s++)
            ft_span_start[s] = now;
        SDL_AtomicSetPtr((void **)&ft_lock, SDL_CreateMutex());
    }
    SDL_AtomicUnlock(&init_lock);
}

void platform_frame_time(int thread, uint64_t dur_us)
{
    if (thread < 0 || thread >= FT_THREADS)
        return;
    ft_init_once();
    uint64_t now = ft_now_us();
    SDL_LockMutex(ft_lock);
    if (dur_us == UINT64_MAX) {
        /* A frame boundary: the time since the previous one of this thread. */
        if (ft_last[thread])
            dur_us = now - ft_last[thread];
        ft_last[thread] = now;
    }
    if (dur_us != UINT64_MAX)
        for (int s = 0; s < FT_SPANS; s++)
            ft_add(&ft_hist[thread][s], dur_us);
    if (now - ft_span_start[FT_WINDOW] >= 10000000u) {
        ft_log_span("10s", FT_WINDOW, now);
        ft_reset(FT_WINDOW, now);
#if defined(__vita__)
        mem_report("10s");   /* the memory budget over the run (peaks included) */
#endif
    }
    SDL_UnlockMutex(ft_lock);
}

void platform_frame_time_mark(const char *name)
{
    ft_init_once();
    uint64_t now = ft_now_us();
    SDL_LockMutex(ft_lock);
    char what[48];
    snprintf(what, sizeof(what), "segment %s", ft_segment_name);
    ft_log_span(what, FT_SEGMENT, now);
    ft_reset(FT_SEGMENT, now);
    snprintf(ft_segment_name, sizeof(ft_segment_name), "%s", name);
    SDL_UnlockMutex(ft_lock);
}

void platform_frame_time_summary(void)
{
    static int done;
    if (!ft_lock || done)
        return;
    done = 1;
    uint64_t now = ft_now_us();
    SDL_LockMutex(ft_lock);
    char what[48];
    snprintf(what, sizeof(what), "segment %s", ft_segment_name);
    ft_log_span(what, FT_SEGMENT, now);
    ft_log_span("total", FT_TOTAL, now);
    SDL_UnlockMutex(ft_lock);
}

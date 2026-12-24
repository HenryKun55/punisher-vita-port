/* PlayStation Vita implementation of the platform layer: vitaGL for video,
 * sceCtrl and the touch panels sent as the game's key and mouse input, SDL for audio. */
#if defined(__vita__)
#include "platform.h"
#include "bench.h"
#include "pad_input.h"
#include "runtime.h"
#include "settings.h"
#include "vita_bootui.h"
#include "vita_splash.h"

#include <SDL.h>
#include <psp2/appmgr.h>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/motion.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <psp2/touch.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vitaGL.h>

/* The private vitaGL's count of the ffp programs it made this frame (patch 0013): [0] vertex and
 * [1] fragment compiled by the shader compiler, [2] and [3] read from the cache (the card's, or
 * the package's), [4] us in the compiles, [5] us in the reads. The key names the cache's folder
 * (patch 0014). */
extern void vglFfpStats(uint32_t out[6]) __attribute__((weak));
extern unsigned vglFfpShaderKey(void) __attribute__((weak));


#define SCREEN_W 960
#define SCREEN_H 544

static int mode_w = 640, mode_h = 480;
static int gl_ready;

/* ---- boot picture --------------------------------------------------------
 * vitaGL only starts with the display mode, a few seconds in. Meanwhile the app's
 * pic0.png (the key art at 960x544, made by tools/make_vita_livearea.py or art_local) is shown,
 * or the animated opening plays and ends on black (vita_splash.c),
 * from a plain display buffer, with the version and the update check drawn over it
 * (vita_bootui.c); it is released once vitaGL has presented two frames. */
#define BOOT_FB_SIZE 0x200000u   /* 960 x 544 x 4 rounded up to the CDRAM granularity */

static SceUID boot_fb_block = -1;
static uint32_t *boot_fb_base;
static int boot_fb_swaps;

/* Decodes app0:sce_sys/pic0.png (960x544) into fb as R, G, B, A bytes. */
static int boot_picture_decode(uint8_t *fb)
{
    png_image img;
    memset(&img, 0, sizeof(img));
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_file(&img, "app0:sce_sys/pic0.png"))
        return 0;
    if (img.width != SCREEN_W || img.height != SCREEN_H) {
        png_image_free(&img);
        return 0;
    }
    img.format = PNG_FORMAT_RGBA;
    int ok = png_image_finish_read(&img, NULL, fb, SCREEN_W * 4, NULL) != 0;
    png_image_free(&img);
    return ok;
}

static void boot_picture_show(void)
{
    SceUID block = sceKernelAllocMemBlock("pun_boot_fb", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, BOOT_FB_SIZE, NULL);
    void *base = NULL;
    if (block < 0 || sceKernelGetMemBlockBase(block, &base) < 0)
        return;
    memset(base, 0, BOOT_FB_SIZE);
    /* The animated opening (vita_splash.c), when the app has its pictures: it ends with
     * this buffer on screen, black. */
    if (vita_splash_run(base)) {
        boot_fb_block = block;
        boot_fb_base = base;
        return;
    }
    if (!boot_picture_decode(base)) {
        rt_log("boot picture: app0:sce_sys/pic0.png not usable");
        sceKernelFreeMemBlock(block);
        return;
    }
    SceDisplayFrameBuf dfb;
    memset(&dfb, 0, sizeof(dfb));
    dfb.size = sizeof(dfb);
    dfb.base = base;
    dfb.pitch = SCREEN_W;
    dfb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    dfb.width = SCREEN_W;
    dfb.height = SCREEN_H;
    if (sceDisplaySetFrameBuf(&dfb, SCE_DISPLAY_SETBUF_NEXTFRAME) < 0) {
        sceKernelFreeMemBlock(block);
        return;
    }
    boot_fb_block = block;
    boot_fb_base = base;
}

/* punisher.cfg cpu_mhz=444 (default) / 333 / 240...: the CPU clock, to measure what
 * the game needs (the GPU stays at its highest, 222 MHz). */
static int cfg_cpu_mhz(void)
{
    int mhz = 444;
    FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof(line), f))
            if (!strncmp(line, "cpu_mhz=", 8))
                mhz = atoi(line + 8);
        fclose(f);
    }
    return mhz >= 111 && mhz <= 444 ? mhz : 444;
}

/* punisher.cfg core3=0: never the fourth core (default: used when available). */
static int cfg_core3(void)
{
    int on = 1;
    FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof(line), f))
            if (!strncmp(line, "core3=", 6))
                on = atoi(line + 6) != 0;
        fclose(f);
    }
    return on;
}

/* The fourth core (SCE_KERNEL_CPU_MASK_SYSTEM) is the system's unless a plugin
 * such as CapUnlocker opens it to applications: the affinity change then succeeds,
 * otherwise it returns an error and the thread goes to the third core. Decided at
 * the first call, logged once. */
int platform_place_media_thread(void)
{
    static int core;   /* 0: not decided yet */
    const SceUID self = sceKernelGetThreadId();
    if (core == 0) {
        int r = cfg_core3() ? sceKernelChangeThreadCpuAffinityMask(self, SCE_KERNEL_CPU_MASK_SYSTEM) : -1;
        core = r >= 0 ? 3 : 2;
        rt_log("vita: movies and sound on core %d (%s)", core,
               core == 3 ? "the fourth core is open: CapUnlocker" :
               cfg_core3() ? "the fourth core is the system's" : "core3=0");
        if (core == 3)
            return core;
    } else if (core == 3 && sceKernelChangeThreadCpuAffinityMask(self, SCE_KERNEL_CPU_MASK_SYSTEM) >= 0) {
        return core;
    }
    sceKernelChangeThreadCpuAffinityMask(self, SCE_KERNEL_CPU_MASK_USER_2);
    return 2;
}

/* A pun.exe the port cannot use (main.c): the boot screen says so, a button closes. */
void platform_exe_error(const char *en, const char *pt)
{
    vita_bootui_set_error(en, pt);
    platform_init();
    rt_log_flush();
    exit(1);
}

void platform_init(void)
{
    const int mhz = cfg_cpu_mhz();
    scePowerSetArmClockFrequency(mhz);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
    vita_bootui_start_check();   /* the update check runs during the splash */
    boot_picture_show();
    /* The version and the update check over the boot picture (vita_bootui.c). */
    vita_bootui_run(boot_fb_base);
    if (SDL_Init(SDL_INIT_AUDIO | SDL_INIT_TIMER) != 0)
        rt_fatal(NULL, "SDL_Init: %s", SDL_GetError());
    rt_log("vita: CPU at %d MHz (asked %d), GPU %d MHz", scePowerGetArmClockFrequency(), mhz,
           scePowerGetGpuClockFrequency());
}

void platform_create_window(int w, int h, const char *title)
{
    (void)title;
    mode_w = w;
    mode_h = h;
}

void platform_show_window(int show) { (void)show; }
void platform_set_title(const char *title) { (void)title; }
static int exit_watchdog(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    sceKernelDelayThread(3 * 1000 * 1000);
    sceKernelExitProcess(0);
    return 0;
}

/* SDL_Quit is skipped: after a fatal error (MessageBox + ExitProcess) it was
 * seen not to return on hardware, leaving the process alive in the background
 * (the shell could not start another app until a reboot). Exiting the process
 * stops every thread, the audio one included, before the memory goes away.
 * The render thread is stopped first (its GPU work must end before the memory goes);
 * should that never finish (a stuck GPU job), a watchdog ends the process anyway. */
void platform_shutdown(void)
{
    rt_log_flush();
    SceUID w = sceKernelCreateThread("pun_exit_watchdog", exit_watchdog, 0x10000100, 0x4000, 0, 0, NULL);
    if (w >= 0)
        sceKernelStartThread(w, 0, NULL);
    render_shutdown();
    sceKernelExitProcess(0);
}

void platform_show_cursor(int show) { (void)show; }
void platform_capture_mouse(int on) { (void)on; }

void platform_set_video_mode(int w, int h)
{
    mode_w = w;
    mode_h = h;
}

/* On the thread that makes every GL call (see render_queue.c). */
/* ---- frame pacing ---------------------------------------------------------
 * punisher.cfg fps=30 (default): every frame stays on screen for two vertical
 * blanks (vitaGL's display queue waits for them after each flip), so the picture
 * changes every 33.3 ms exactly, never 16.7 then 50. The game's own limiter
 * (f_00524A90, shortest frame 1/120 s) is left as it is: the display paces the
 * frames, through the render queue (two frame slots) that blocks the game thread
 * when the render thread waits for the display, so the game measures even steps
 * (its logic is time based: dt is the measured frame time, clamped to 0.25 s).
 * fps=60: one vertical blank (what vitaGL does by default); fps=0: no wait. */
static void frame_pacing_init(void)
{
    int fps = 30;
    FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof(line), f))
            if (!strncmp(line, "fps=", 4))
                fps = atoi(line + 4);
        fclose(f);
    }
    int interval = fps <= 0 ? 0 : fps >= 60 ? 1 : fps >= 30 ? 2 : 3;
    eglSwapInterval(0, interval);
    rt_log("vita: frame pacing %s (%d vertical blank%s per frame)",
           interval ? (interval == 1 ? "60 fps" : interval == 2 ? "30 fps" : "20 fps") : "off", interval,
           interval == 1 ? "" : "s");
}

void platform_gl_init(void)
{
    if (!gl_ready) {
        /* 8 MiB for immediate-mode/legacy state; textures go to vitaGL's own pools.
         * vitaGL takes all the main RAM but ram_threshold for its pools: what stays
         * free is what the game's threads (their stacks), the audio, the update
         * check and the shader compiler allocate from the kernel (most of their
         * memory comes from the newlib heap, sized in memory.c). */
        mem_report("before vitaGL");
        vglInitExtended(0x800000, SCREEN_W, SCREEN_H, 0x1800000, SCE_GXM_MULTISAMPLE_NONE);
        mem_report("after vitaGL");
        if (vglFfpShaderKey)
            rt_log("shaders: ffp programs in ux0:data/punisher/shaders/v29-%u (and app0:shaders)", vglFfpShaderKey());
        frame_pacing_init();
        gl_ready = 1;
    }
}

void platform_gl_release(void) {}
void platform_service_main(void) {}

void platform_get_video_mode(int *w, int *h)
{
    *w = mode_w;
    *h = mode_h;
}

void platform_get_drawable_size(int *w, int *h)
{
    *w = SCREEN_W;
    *h = SCREEN_H;
}

void platform_swap(void)
{
    /* Frame-time summary: the render thread's frames (swap to swap) and the time
     * the swap blocks (the display queue's vertical blanks and the GPU). */
    platform_frame_time(FT_RENDER, UINT64_MAX);
    const uint64_t t0 = sceKernelGetProcessTimeWide();
    vglSwapBuffers(GL_FALSE);
    platform_frame_time(FT_SWAP, sceKernelGetProcessTimeWide() - t0);
    if (vglFfpStats) {
        static uint32_t ffp_tot[6];
        static unsigned ffp_frames;
        uint32_t st[6];
        vglFfpStats(st);
        ffp_frames++;
        if (st[0] | st[1] | st[2] | st[3]) {
            for (int i = 0; i < 6; i++)
                ffp_tot[i] += st[i];
            rt_log("shaders: frame %u: %u vertex + %u fragment compiled (%.1f ms), %u + %u read from the cache (%.1f ms)"
                   "; so far %u compiled, %u read",
                   ffp_frames, st[0], st[1], st[4] / 1000.0, st[2], st[3], st[5] / 1000.0,
                   ffp_tot[0] + ffp_tot[1], ffp_tot[2] + ffp_tot[3]);
        }
    }
    /* vitaGL's buffers are on screen: the boot picture's can go. */
    if (boot_fb_block >= 0 && ++boot_fb_swaps >= 2) {
        sceDisplayWaitVblankStart();
        sceKernelFreeMemBlock(boot_fb_block);
        boot_fb_block = -1;
    }
}

/* ---- controls -----------------------------------------------------------
 * The buttons and the touch zones are controls; pad_input.c turns each into the
 * action it is bound to (the CONTROLS page), and the sticks into movement and
 * looking (pad_sticks: dead zones, sensitivity, inversion, swap). The touch
 * panels follow the front_touch / rear_touch settings. */

static const struct {
    uint32_t button;
    PadControl control;
} button_map[] = {
    { SCE_CTRL_CROSS, PAD_CROSS },
    { SCE_CTRL_CIRCLE, PAD_CIRCLE },
    { SCE_CTRL_SQUARE, PAD_SQUARE },
    { SCE_CTRL_TRIANGLE, PAD_TRIANGLE },
    { SCE_CTRL_LTRIGGER, PAD_L },
    { SCE_CTRL_RTRIGGER, PAD_R },
    { SCE_CTRL_SELECT, PAD_SELECT },
    { SCE_CTRL_START, PAD_START },
    { SCE_CTRL_UP, PAD_DPAD_UP },
    { SCE_CTRL_DOWN, PAD_DPAD_DOWN },
    { SCE_CTRL_LEFT, PAD_DPAD_LEFT },
    { SCE_CTRL_RIGHT, PAD_DPAD_RIGHT },
};
#define N_BUTTONS (sizeof(button_map) / sizeof(button_map[0]))

static uint32_t prev_buttons;

/* A stick axis, 0..255 -> -100..100. */
static int stick_axis(int v)
{
    v = (v - 128) * 100 / 127;
    return v < -100 ? -100 : v > 100 ? 100 : v;
}

static void post_mouse_move(void)
{
    user32_post_message(0x0200, 0, ((uint32_t)g_mouse.y << 16) | ((uint32_t)g_mouse.x & 0xFFFFu));
}

/* Relative mouse motion (looking), the cursor kept on the screen. */
static void mouse_motion(int32_t mx, int32_t my)
{
    if (!mx && !my)
        return;
    g_mouse.dx += mx;
    g_mouse.dy += my;
    g_mouse.x += mx;
    g_mouse.y += my;
    if (g_mouse.x < 0) g_mouse.x = 0;
    if (g_mouse.y < 0) g_mouse.y = 0;
    if (g_mouse.x >= mode_w) g_mouse.x = mode_w - 1;
    if (g_mouse.y >= mode_h) g_mouse.y = mode_h - 1;
    post_mouse_move();
}

/* ---- touch panels ---- */

#define TOUCH_LOOK_SCALE 0.5f   /* mouse counts per front panel unit (1920 across) */
/* The front panel's corner buttons: the top 22 % of the height, 16 % of the
 * width at each side (about 1.3 cm square on the console), where the HUD has
 * nothing to tap; the rest of the panel stays for looking. */
#define FRONT_CORNER_W 16
#define FRONT_CORNER_H 22

static int aspect_keep;
static int rear_mid_x = 960, rear_mid_y = 544;
static int front_w = 1920, front_h = 1088;
static int front_sampling = -1, rear_sampling = -1;

static void touch_init(void)
{
    FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof(line), f))
            if (!strncmp(line, "aspect=", 7))
                aspect_keep = !strncmp(line + 7, "keep", 4);   /* as render_gl.c: fill unless keep */
        fclose(f);
    }
    SceTouchPanelInfo info;
    if (sceTouchGetPanelInfo(SCE_TOUCH_PORT_FRONT, &info) >= 0 && info.maxAaX > info.minAaX &&
        info.maxAaY > info.minAaY) {
        front_w = info.maxAaX + 1;
        front_h = info.maxAaY + 1;
    }
    if (sceTouchGetPanelInfo(SCE_TOUCH_PORT_BACK, &info) >= 0 && info.maxAaY > info.minAaY) {
        rear_mid_x = (info.minAaX + info.maxAaX) / 2;
        rear_mid_y = (info.minAaY + info.maxAaY) / 2;
    }
    rt_log("touch: front %dx%d, rear quarters split at %d,%d", front_w, front_h, rear_mid_x, rear_mid_y);
}

/* The panels' sampling follows the settings (changed on the CONTROLS page). */
static void touch_sampling(void)
{
    if (front_sampling != (g_settings.front_touch != 0)) {
        front_sampling = g_settings.front_touch != 0;
        sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, front_sampling ? SCE_TOUCH_SAMPLING_STATE_START
                                                                      : SCE_TOUCH_SAMPLING_STATE_STOP);
    }
    if (rear_sampling != (g_settings.rear_touch != 0)) {
        rear_sampling = g_settings.rear_touch != 0;
        sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, rear_sampling ? SCE_TOUCH_SAMPLING_STATE_START
                                                                    : SCE_TOUCH_SAMPLING_STATE_STOP);
    }
}

/* Front panel position -> game screen position, through the image's place on
 * the display (stretched, or 4:3 with bars with aspect=keep). */
static void touch_to_game(int tx, int ty, int32_t *gx, int32_t *gy)
{
    int x0 = 0, w = front_w;
    if (aspect_keep) {
        w = front_h * 4 / 3;
        x0 = (front_w - w) / 2;
    }
    int x = (int)((int64_t)(tx - x0) * mode_w / w), y = (int)((int64_t)ty * mode_h / front_h);
    *gx = x < 0 ? 0 : x >= mode_w ? mode_w - 1 : x;
    *gy = y < 0 ? 0 : y >= mode_h ? mode_h - 1 : y;
}

/* Front: in play a touch starting in a top corner is that corner's button (held
 * while the finger stays down), anywhere else a drag turns the view like the
 * mouse; in the menus the cursor goes where the finger is and a tap clicks
 * (button down once the cursor is there, up when the finger lifts). */
static void front_touch(void)
{
    static int active, menu, clicking, last_x, last_y, corner = -1;
    static float acc_x, acc_y;
    SceTouchData t;
    int down = sceTouchPeek(SCE_TOUCH_PORT_FRONT, &t, 1) >= 0 && t.reportNum > 0;
    if (!down) {
        if (clicking)
            pad_mouse_button(0, 0);
        if (corner >= 0)
            pad_control((PadControl)corner, 0);
        active = clicking = 0;
        corner = -1;
        return;
    }
    int x = t.report[0].x, y = t.report[0].y;
    if (!active) {
        active = 1;
        menu = !pad_in_gameplay() && !pad_capturing_key();
        last_x = x;
        last_y = y;
        acc_x = acc_y = 0.0f;
        if (!menu && y < front_h * FRONT_CORNER_H / 100) {
            if (x < front_w * FRONT_CORNER_W / 100)
                corner = PAD_FRONT_TL;
            else if (x >= front_w * (100 - FRONT_CORNER_W) / 100)
                corner = PAD_FRONT_TR;
            if (corner >= 0)
                pad_control((PadControl)corner, 1);
        }
        if (!menu)
            return;
    }
    if (corner >= 0)
        return;
    if (menu) {
        int32_t gx, gy;
        touch_to_game(x, y, &gx, &gy);
        if (gx != g_mouse.x || gy != g_mouse.y) {
            g_mouse.dx += gx - g_mouse.x;
            g_mouse.dy += gy - g_mouse.y;
            g_mouse.x = gx;
            g_mouse.y = gy;
            post_mouse_move();
        } else if (!clicking) {
            clicking = 1;
            pad_mouse_button(0, 1);
        }
        return;
    }
    acc_x += (float)(x - last_x) * TOUCH_LOOK_SCALE;
    acc_y += (float)(y - last_y) * TOUCH_LOOK_SCALE;
    last_x = x;
    last_y = y;
    int32_t mx = (int32_t)acc_x, my = (int32_t)acc_y;
    acc_x -= (float)mx;
    acc_y -= (float)my;
    mouse_motion(mx, my);
}

/* Rear: the panel's four quarters are four controls (seen from the front: the
 * rear panel's x runs the same way as the front's). */
static void rear_touch(void)
{
    static int held = -1;
    SceTouchData t;
    int want = -1;
    if (sceTouchPeek(SCE_TOUCH_PORT_BACK, &t, 1) >= 0 && t.reportNum > 0) {
        int up = t.report[0].y < rear_mid_y, left = t.report[0].x < rear_mid_x;
        want = up ? (left ? PAD_REAR_UL : PAD_REAR_UR) : (left ? PAD_REAR_LL : PAD_REAR_LR);
    }
    if (want == held)
        return;
    if (held >= 0)
        pad_control((PadControl)held, 0);
    if (want >= 0)
        pad_control((PadControl)want, 1);
    held = want;
}

static void gyro_poll(void);

void platform_pump(void)
{
    static uint64_t last_look, last_pump;
    static int touch_ready;
    platform_scripted_input();
    if (bench_enabled())
        return;   /* the benchmark drives the game; the pad would disturb it */
    /* The game polls input and messages many times per frame; the pad only
     * needs sampling every couple of milliseconds. */
    uint64_t t = sceKernelGetProcessTimeWide();
    if (t - last_pump < 2000u)
        return;
    last_pump = t;
    if (!touch_ready) {
        touch_ready = 1;
        touch_init();
    }
    touch_sampling();
    SceCtrlData pad;
    if (sceCtrlPeekBufferPositive(0, &pad, 1) < 0)
        return;
    for (unsigned i = 0; i < N_BUTTONS; i++) {
        uint32_t b = button_map[i].button;
        int down = (pad.buttons & b) != 0;
        if (down != ((prev_buttons & b) != 0))
            pad_control(button_map[i].control, down);
    }
    /* Debug combos, only with the performance overlay on (overlay=1 in punisher.cfg). */
    const uint32_t diag = SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_SELECT;
    const int debug = render_overlay_enabled();
    if (debug && (pad.buttons & diag) == diag && (prev_buttons & diag) != diag)
        render_diag_cycle();
    const uint32_t trace = SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_START;
    if (debug && (pad.buttons & trace) == trace && (prev_buttons & trace) != trace && !g_trace_next_frame)
        g_trace_next_frame = 1;   /* log the next frame's draws and save its image */
#ifdef PUN_PROFILE
    /* Profile builds: L + R + Triangle restarts the profile (measure from here, e.g.
     * once in the mission; profile.txt and calls.txt are rewritten every 10 s). */
    const uint32_t prof = SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_TRIANGLE;
    if ((pad.buttons & prof) == prof && (prev_buttons & prof) != prof) {
        rt_log("profile: restarted (L + R + Triangle)");
        rt_prof_reset(0);
    }
#endif
    prev_buttons = pad.buttons;

    if (front_sampling)
        front_touch();
    if (rear_sampling)
        rear_touch();

    /* The sticks: movement and looking (scaled by the elapsed time). */
    uint64_t now = sceKernelGetProcessTimeWide();
    float dt = last_look ? (float)(now - last_look) / 1000000.0f : 0.0f;
    if (dt > 0.1f)
        dt = 0.1f;
    last_look = now;
    int32_t mx, my;
    /* A scripted axis (QA, "axisN=V") stands for that stick axis while set. */
    int ax[4] = { stick_axis(pad.lx), stick_axis(pad.ly), stick_axis(pad.rx), stick_axis(pad.ry) };
    for (int i = 0; i < 4; i++)
        if (pad_axis_scripted((PadAxis)i))
            ax[i] = pad_axis_scripted((PadAxis)i);
    gyro_poll();
    pad_sticks(ax[0], ax[1], ax[2], ax[3], dt, &mx, &my);
    mouse_motion(mx, my);
}

/* The motion sensors (sceMotion) while the gyro aim setting is on: the angular velocity
 * in rad/s of the console (x pitch, y yaw, z roll in the console's axes, z out of the
 * screen) for pad_gyro. Sampling starts with the setting and stops with it. */
static void gyro_poll(void)
{
    static int sampling;
    if (!g_settings.gyro_mode) {
        if (sampling) {
            sceMotionStopSampling();
            sampling = 0;
            pad_gyro(0.0f, 0.0f);
        }
        return;
    }
    if (!sampling) {
        if (sceMotionStartSampling() < 0)
            return;
        sceMotionSetTiltCorrection(0);
        sceMotionSetGyroBiasCorrection(1);
        sampling = 1;
        rt_log("gyro: sampling started");
    }
    SceMotionState st;
    if (sceMotionGetState(&st) < 0)
        return;
    /* turning the console to the right: negative about y; the top tilting up: negative about x */
    pad_gyro(-st.angularVelocity.y, -st.angularVelocity.x);
}

/* The restart-only settings: the game loads its own eboot again (a clean start:
 * render targets, memory and threads made anew with the new settings). */
void platform_restart(void)
{
    rt_log("restart: app0:eboot.bin");
    fflush(NULL);
    sceAppMgrLoadExec("app0:eboot.bin", NULL, NULL);
    rt_log("restart: sceAppMgrLoadExec failed");
}

void platform_wait(void)
{
    SDL_Delay(5);
    platform_pump();
}

#endif

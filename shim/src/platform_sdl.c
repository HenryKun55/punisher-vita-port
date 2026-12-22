/* SDL2 implementation of the platform layer (desktop). */
#if !defined(__vita__)
#include "platform.h"
#include "settings.h"
#include "overlay.h"
#include "bench.h"
#include "pad_input.h"
#include "movie_audio.h"
#include "runtime.h"

#include <SDL.h>
#include <unistd.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__APPLE__)
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <CoreFoundation/CoreFoundation.h>
#include <pthread.h>
#endif


static SDL_Window *window;
static SDL_GLContext gl;
static int mode_w = 640, mode_h = 480;
static int window_shown;


/* ---- key tables --------------------------------------------------------- */

static uint8_t sdl_to_dik(SDL_Scancode s)
{
    if (s >= SDL_SCANCODE_A && s <= SDL_SCANCODE_Z) {
        static const uint8_t letters[26] = {
            0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
            0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,
        };
        return letters[s - SDL_SCANCODE_A];
    }
    if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_0)
        return (uint8_t)(0x02 + (s - SDL_SCANCODE_1));
    if (s >= SDL_SCANCODE_F1 && s <= SDL_SCANCODE_F10)
        return (uint8_t)(0x3B + (s - SDL_SCANCODE_F1));
    switch (s) {
    case SDL_SCANCODE_ESCAPE: return 0x01;
    case SDL_SCANCODE_MINUS: return 0x0C;
    case SDL_SCANCODE_EQUALS: return 0x0D;
    case SDL_SCANCODE_BACKSPACE: return 0x0E;
    case SDL_SCANCODE_TAB: return 0x0F;
    case SDL_SCANCODE_LEFTBRACKET: return 0x1A;
    case SDL_SCANCODE_RIGHTBRACKET: return 0x1B;
    case SDL_SCANCODE_RETURN: return 0x1C;
    case SDL_SCANCODE_LCTRL: return 0x1D;
    case SDL_SCANCODE_SEMICOLON: return 0x27;
    case SDL_SCANCODE_APOSTROPHE: return 0x28;
    case SDL_SCANCODE_GRAVE: return 0x29;
    case SDL_SCANCODE_LSHIFT: return 0x2A;
    case SDL_SCANCODE_BACKSLASH: return 0x2B;
    case SDL_SCANCODE_COMMA: return 0x33;
    case SDL_SCANCODE_PERIOD: return 0x34;
    case SDL_SCANCODE_SLASH: return 0x35;
    case SDL_SCANCODE_RSHIFT: return 0x36;
    case SDL_SCANCODE_KP_MULTIPLY: return 0x37;
    case SDL_SCANCODE_LALT: return 0x38;
    case SDL_SCANCODE_SPACE: return 0x39;
    case SDL_SCANCODE_CAPSLOCK: return 0x3A;
    case SDL_SCANCODE_NUMLOCKCLEAR: return 0x45;
    case SDL_SCANCODE_SCROLLLOCK: return 0x46;
    case SDL_SCANCODE_KP_7: return 0x47;
    case SDL_SCANCODE_KP_8: return 0x48;
    case SDL_SCANCODE_KP_9: return 0x49;
    case SDL_SCANCODE_KP_MINUS: return 0x4A;
    case SDL_SCANCODE_KP_4: return 0x4B;
    case SDL_SCANCODE_KP_5: return 0x4C;
    case SDL_SCANCODE_KP_6: return 0x4D;
    case SDL_SCANCODE_KP_PLUS: return 0x4E;
    case SDL_SCANCODE_KP_1: return 0x4F;
    case SDL_SCANCODE_KP_2: return 0x50;
    case SDL_SCANCODE_KP_3: return 0x51;
    case SDL_SCANCODE_KP_0: return 0x52;
    case SDL_SCANCODE_KP_PERIOD: return 0x53;
    case SDL_SCANCODE_F11: return 0x57;
    case SDL_SCANCODE_F12: return 0x58;
    case SDL_SCANCODE_KP_ENTER: return 0x9C;
    case SDL_SCANCODE_RCTRL: return 0x9D;
    case SDL_SCANCODE_KP_DIVIDE: return 0xB5;
    case SDL_SCANCODE_RALT: return 0xB8;
    case SDL_SCANCODE_PAUSE: return 0xC5;
    case SDL_SCANCODE_HOME: return 0xC7;
    case SDL_SCANCODE_UP: return 0xC8;
    case SDL_SCANCODE_PAGEUP: return 0xC9;
    case SDL_SCANCODE_LEFT: return 0xCB;
    case SDL_SCANCODE_RIGHT: return 0xCD;
    case SDL_SCANCODE_END: return 0xCF;
    case SDL_SCANCODE_DOWN: return 0xD0;
    case SDL_SCANCODE_PAGEDOWN: return 0xD1;
    case SDL_SCANCODE_INSERT: return 0xD2;
    case SDL_SCANCODE_DELETE: return 0xD3;
    case SDL_SCANCODE_LGUI: return 0xDB;
    case SDL_SCANCODE_RGUI: return 0xDC;
    default: return 0;
    }
}

static uint32_t sdl_to_vk(SDL_Scancode s)
{
    if (s >= SDL_SCANCODE_A && s <= SDL_SCANCODE_Z)
        return 'A' + (uint32_t)(s - SDL_SCANCODE_A);
    if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_9)
        return '1' + (uint32_t)(s - SDL_SCANCODE_1);
    if (s == SDL_SCANCODE_0)
        return '0';
    if (s >= SDL_SCANCODE_F1 && s <= SDL_SCANCODE_F12)
        return 0x70u + (uint32_t)(s - SDL_SCANCODE_F1);
    if (s >= SDL_SCANCODE_KP_1 && s <= SDL_SCANCODE_KP_9)
        return 0x61u + (uint32_t)(s - SDL_SCANCODE_KP_1);
    switch (s) {
    case SDL_SCANCODE_KP_0: return 0x60;
    case SDL_SCANCODE_BACKSPACE: return 0x08;
    case SDL_SCANCODE_TAB: return 0x09;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return 0x0D;
    case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return 0x10;
    case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return 0x11;
    case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return 0x12;
    case SDL_SCANCODE_PAUSE: return 0x13;
    case SDL_SCANCODE_CAPSLOCK: return 0x14;
    case SDL_SCANCODE_ESCAPE: return 0x1B;
    case SDL_SCANCODE_SPACE: return 0x20;
    case SDL_SCANCODE_PAGEUP: return 0x21;
    case SDL_SCANCODE_PAGEDOWN: return 0x22;
    case SDL_SCANCODE_END: return 0x23;
    case SDL_SCANCODE_HOME: return 0x24;
    case SDL_SCANCODE_LEFT: return 0x25;
    case SDL_SCANCODE_UP: return 0x26;
    case SDL_SCANCODE_RIGHT: return 0x27;
    case SDL_SCANCODE_DOWN: return 0x28;
    case SDL_SCANCODE_INSERT: return 0x2D;
    case SDL_SCANCODE_DELETE: return 0x2E;
    case SDL_SCANCODE_KP_MULTIPLY: return 0x6A;
    case SDL_SCANCODE_KP_PLUS: return 0x6B;
    case SDL_SCANCODE_KP_MINUS: return 0x6D;
    case SDL_SCANCODE_KP_PERIOD: return 0x6E;
    case SDL_SCANCODE_KP_DIVIDE: return 0x6F;
    case SDL_SCANCODE_SEMICOLON: return 0xBA;
    case SDL_SCANCODE_EQUALS: return 0xBB;
    case SDL_SCANCODE_COMMA: return 0xBC;
    case SDL_SCANCODE_MINUS: return 0xBD;
    case SDL_SCANCODE_PERIOD: return 0xBE;
    case SDL_SCANCODE_SLASH: return 0xBF;
    case SDL_SCANCODE_GRAVE: return 0xC0;
    case SDL_SCANCODE_LEFTBRACKET: return 0xDB;
    case SDL_SCANCODE_BACKSLASH: return 0xDC;
    case SDL_SCANCODE_RIGHTBRACKET: return 0xDD;
    case SDL_SCANCODE_APOSTROPHE: return 0xDE;
    default: return 0;
    }
}

/* ---- window ------------------------------------------------------------- */

static pthread_t main_thread;

/* PUN_HIDDEN (automated runs): the window is not the user's while the game
 * renders and saves screenshots. 1 = never shown; "offscreen" = shown, but placed
 * beyond the desktop; "background" = shown in the middle of the screen, to watch.
 * In every mode the app does not take focus or show in the Dock
 * (SDL_HINT_MAC_BACKGROUND_APP) and keeps its windowed size. */
static int hidden_mode = -1;   /* 0 off, 1 hidden, 2 off-screen, 3 in the background */

static int hidden(void)
{
    if (hidden_mode < 0) {
        const char *e = getenv("PUN_HIDDEN");
        hidden_mode = !e || !e[0] || e[0] == '0'  ? 0
                      : !strcmp(e, "offscreen")  ? 2
                      : !strcmp(e, "background") ? 3
                                                 : 1;
    }
    return hidden_mode;
}

static void place_offscreen(void)
{
    int x = 0;
    for (int i = 0; i < SDL_GetNumVideoDisplays(); i++) {
        SDL_Rect r;
        if (SDL_GetDisplayBounds(i, &r) == 0 && r.x + r.w > x)
            x = r.x + r.w;
    }
    SDL_SetWindowPosition(window, x + 4000, 4000);
}

/* The desktop in pixels (points x the backing scale on a Retina display), for the
 * game's resolution (settings.c), measured with a hidden probe window. */
static void measure_desktop(void)
{
    SDL_DisplayMode dm;
    if (SDL_GetDesktopDisplayMode(0, &dm) != 0)
        return;
    int pw = dm.w, ph = dm.h;
    SDL_Window *probe = SDL_CreateWindow("", 0, 0, 100, 100, SDL_WINDOW_HIDDEN | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_OPENGL);
    if (probe) {
        int dw = 0, dh = 0;
        SDL_GL_GetDrawableSize(probe, &dw, &dh);
        if (dw >= 100) {
            pw = dm.w * dw / 100;
            ph = dm.h * dw / 100;
        }
        SDL_DestroyWindow(probe);
    }
    rt_log("desktop: %dx%d points, %dx%d pixels", dm.w, dm.h, pw, ph);
    settings_set_desktop(pw, ph);
}

int platform_place_media_thread(void) { return 0; }

void platform_init(void)
{
    main_thread = pthread_self();
    if (hidden())
        SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS | SDL_INIT_TIMER) != 0)
        rt_fatal(NULL, "SDL_Init: %s", SDL_GetError());
    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0)
        rt_log("SDL game controllers unavailable: %s", SDL_GetError());
    measure_desktop();
}

/* Window size for a w x h game: a whole multiple (at most 2x), or scaled down,
 * so the window with its title bar fits the screen's usable area. */
static void window_size_for(int w, int h, int *ww, int *wh)
{
    /* PUN_WINDOW=WxH: that size in points (tests of other aspect ratios). */
    const char *env = getenv("PUN_WINDOW");
    if (env && sscanf(env, "%dx%d", ww, wh) == 2 && *ww > 0 && *wh > 0)
        return;
    SDL_Rect r = { 0, 0, 1280, 720 };
    SDL_GetDisplayUsableBounds(0, &r);
    int maxw = r.w * 9 / 10, maxh = r.h * 9 / 10 - 40;
    double k = 2.0;
    if (w * k > maxw)
        k = (double)maxw / w;
    if (h * k > maxh)
        k = (double)maxh / h;
    *ww = (int)(w * k);
    *wh = (int)(h * k);
}

void platform_create_window(int w, int h, const char *title)
{
    if (window)
        return;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    mode_w = w;
    mode_h = h;
    int ww, wh;
    window_size_for(w, h, &ww, &wh);
    window = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, ww, wh,
                              SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE);
    if (!window)
        rt_fatal(NULL, "SDL_CreateWindow: %s", SDL_GetError());
    if (hidden() == 2)
        place_offscreen();
    if (hidden() == 3)
        rt_log("window: shown without focus (PUN_HIDDEN=background)");
    else if (hidden())
        rt_log("window: kept off screen (PUN_HIDDEN=%s)", hidden() == 2 ? "offscreen" : "1");
}

void platform_show_window(int show)
{
    if (!window || show == window_shown)
        return;
    window_shown = show;
    if (show && hidden() == 1)
        return;
    if (show)
        SDL_ShowWindow(window);
    else
        SDL_HideWindow(window);
}

void platform_set_title(const char *title)
{
    if (window)
        SDL_SetWindowTitle(window, title);
}

void platform_set_video_mode(int w, int h)
{
    if (!window)
        platform_create_window(w, h, "The Punisher");
    if (w != mode_w || h != mode_h) {
        mode_w = w;
        mode_h = h;
        int ww, wh;
        window_size_for(w, h, &ww, &wh);
        SDL_SetWindowSize(window, ww, wh);
        if (hidden() == 2)
            place_offscreen();
        else
            SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }
    if (!gl) {
        gl = SDL_GL_CreateContext(window);
        if (!gl)
            rt_fatal(NULL, "SDL_GL_CreateContext: %s", SDL_GetError());
        int ww, wh;
        SDL_GetWindowSize(window, &ww, &wh);
        rt_log("window %dx%d points for %dx%d", ww, wh, w, h);
        SDL_ShowCursor(SDL_DISABLE);
    }
    platform_show_window(1);
}

void platform_get_video_mode(int *w, int *h)
{
    *w = mode_w;
    *h = mode_h;
}

void platform_get_window_points(int *w, int *h)
{
    SDL_GetWindowSize(window, w, h);
}

void platform_get_drawable_size(int *w, int *h)
{
    SDL_GL_GetDrawableSize(window, w, h);
}

/* Window title with the frame rate, made on the GL thread at the swap and set on
 * the main thread (window calls belong there) by platform_pump. */
static char pending_title[96];
static atomic_int title_pending;

void platform_swap(void)
{
    /* Frame rate and average frame time in the title, refreshed once a second. */
    static Uint64 last, freq;
    static unsigned frames;
    if (!freq) {
        freq = SDL_GetPerformanceFrequency();
        last = SDL_GetPerformanceCounter();
    }
    frames++;
    Uint64 now = SDL_GetPerformanceCounter();
    if (now - last >= freq && !atomic_load(&title_pending)) {
        double secs = (double)(now - last) / (double)freq;
        snprintf(pending_title, sizeof(pending_title), "The Punisher - %.1f fps (%.1f ms)", frames / secs,
                 secs * 1000.0 / frames);
        atomic_store(&title_pending, 1);
        static int log_fps = -1;   /* PUN_LOG_FPS=1: the title's numbers in the log too */
        if (log_fps < 0)
            log_fps = getenv("PUN_LOG_FPS") != NULL;
        if (log_fps)
            rt_log("fps: %.1f (%.2f ms)", frames / secs, secs * 1000.0 / frames);
        frames = 0;
        last = now;
    }
    /* V-Sync (the setting, or PUN_VSYNC=0|1), set here where the context is current. */
    static int vsync_set = -1;
    const char *vs = getenv("PUN_VSYNC");
    int vsync = vs ? vs[0] != '0' : g_settings.vsync != 0;
    if (vsync != vsync_set) {
        vsync_set = vsync;
        SDL_GL_SetSwapInterval(vsync);
        rt_log("v-sync %s", vsync ? "on" : "off");
    }
    platform_frame_time(FT_RENDER, UINT64_MAX);
    SDL_GL_SwapWindow(window);
    platform_frame_time(FT_SWAP, (SDL_GetPerformanceCounter() - now) * 1000000ull / freq);
}

void platform_gl_init(void)
{
    if (SDL_GL_MakeCurrent(window, gl) != 0)
        rt_fatal(NULL, "SDL_GL_MakeCurrent: %s", SDL_GetError());
}

void platform_gl_release(void)
{
    SDL_GL_MakeCurrent(window, NULL);
}

void platform_service_main(void)
{
#if defined(__APPLE__)
    /* Runs blocks the GL thread queued on the main queue (context updates in the swap). */
    if (pthread_main_np())
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true);
#endif
}

/* Closing the window asks the game to quit (WM_CLOSE). The game may not act on
 * it (it is loading, or ignores it: DisableAltF4), so the process ends anyway
 * shortly after. */
static int quit_watchdog(void *unused)
{
    (void)unused;
    SDL_Delay(1500);
    rt_log("window closed: ending the process");
    _exit(0);
}

static void quit_watchdog_start(void)
{
    static int started;
    if (!started) {
        started = 1;
        SDL_DetachThread(SDL_CreateThread(quit_watchdog, "pun_quit", NULL));
    }
}

/* Mouse: the game acquires the DirectInput mouse for the whole session and
 * uses it two ways (pad_in_gameplay()):
 *   - menus: it moves its own cursor by the relative motion. The host pointer
 *     stays free and hidden over the window, and each motion moves the game's
 *     cursor to where the pointer is (handle_event); clicks pass through.
 *   - play: the mouse aims. Entering play captures it (relative mode: unlimited
 *     turning); Cmd or leaving the window releases it and a click captures it
 *     again (that click is not passed on). PUN_GRAB=0: no capture on entering
 *     play, only by a click.
 * Re-applied whenever the window gets focus, because macOS ignores relative
 * mode for an unfocused window. */
static int mouse_capture_wanted, user_grab, auto_grab = -1, aiming;

static int host_input_off(void)
{
    static int off = -1;
    if (off < 0)
        off = getenv("PUN_NO_HOST_INPUT") != NULL || bench_enabled();
    return off;
}

static void apply_mouse_capture(void)
{
    if (!window)
        return;
    int on = mouse_capture_wanted && aiming && user_grab && !host_input_off() && !overlay_is_open() &&
             (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS);
    if (on == (SDL_GetRelativeMouseMode() == SDL_TRUE))
        return;
    SDL_SetWindowGrab(window, on ? SDL_TRUE : SDL_FALSE);
    SDL_SetRelativeMouseMode(on ? SDL_TRUE : SDL_FALSE);
}

/* Follows the game between its menus and play (called on every pump). */
static void track_mouse_mode(void)
{
    int now = pad_in_gameplay();
    if (now == aiming)
        return;
    aiming = now;
    if (auto_grab < 0) {
        const char *g = getenv("PUN_GRAB");
        auto_grab = !(g && g[0] == '0');
    }
    user_grab = aiming && auto_grab;
    g_mouse.dx = g_mouse.dy = 0;
    apply_mouse_capture();
}

void platform_capture_mouse(int on)
{
    mouse_capture_wanted = on;
    apply_mouse_capture();
}

/* Stop the audio thread (it reads guest memory) before the process goes away. */
void platform_shutdown(void)
{
    platform_frame_time_summary();
    rt_log_flush();
    render_shutdown();
    SDL_Quit();
}

/* A pun.exe the port cannot use (main.c): a message box, then out. */
void platform_exe_error(const char *en, const char *pt)
{
    (void)pt;
    if (SDL_Init(SDL_INIT_VIDEO) == 0)
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "The Punisher", en, NULL);
    rt_log_flush();
    exit(1);
}

/* The game draws its own cursor in the menus and aims in play: the host
 * pointer stays hidden over the window whatever the game asks. */
void platform_show_cursor(int show)
{
    (void)show;
    SDL_ShowCursor(SDL_DISABLE);
}

/* ---- events ------------------------------------------------------------- */

/* Window coordinates -> game resolution, through the image's place in the
 * window (4:3 with bars, or stretched with PUN_ASPECT=fill, as render_gl.c). */
static void to_game(int wx, int wy, int32_t *gx, int32_t *gy)
{
    static int fill = -1;
    if (fill < 0) {
        const char *v = getenv("PUN_ASPECT");
        fill = v && strncmp(v, "fill", 4) == 0;
    }
    int ww, wh;
    SDL_GetWindowSize(window, &ww, &wh);
    int x0 = 0, y0 = 0, vw = ww, vh = wh;
    if (!fill && (int64_t)ww * mode_h > (int64_t)wh * mode_w)
        vw = (int)((int64_t)wh * mode_w / mode_h);
    else if (!fill)
        vh = (int)((int64_t)ww * mode_h / mode_w);
    x0 = (ww - vw) / 2;
    y0 = (wh - vh) / 2;
    int32_t x = vw > 0 ? (int32_t)((int64_t)(wx - x0) * mode_w / vw) : wx;
    int32_t y = vh > 0 ? (int32_t)((int64_t)(wy - y0) * mode_h / vh) : wy;
    *gx = x < 0 ? 0 : x >= mode_w ? mode_w - 1 : x;
    *gy = y < 0 ? 0 : y >= mode_h ? mode_h - 1 : y;
}

/* Menus: move the game's cursor to the host pointer (window coordinates). The
 * game adds the DirectInput motion to its cursor at its next read, so the motion
 * pending is the distance left (set, not added). */
static void menu_pointer(int wx, int wy)
{
    int32_t cx, cy;
    to_game(wx, wy, &g_mouse.x, &g_mouse.y);
    if (pad_menu_cursor(&cx, &cy)) {
        g_mouse.dx = g_mouse.x - cx;
        g_mouse.dy = g_mouse.y - cy;
    }
}

/* ---- game controller ----------------------------------------------------
 * The first SDL game controller drives the pad controls of pad_input.c (the
 * Vita's layout, plus the bumpers and stick clicks): buttons by name, the left
 * stick's four directions, the triggers as L and R, the right stick as mouse
 * motion (aiming in play, the cursor in the menus). PUN_PAD_SENS=<multiplier>
 * scales the right stick in play (default 1.0). */

static SDL_GameController *controller;
static SDL_JoystickID controller_id = -1;

static const struct {
    SDL_GameControllerButton button;
    PadControl control;
} controller_buttons[] = {
    { SDL_CONTROLLER_BUTTON_A, PAD_CROSS },
    { SDL_CONTROLLER_BUTTON_B, PAD_CIRCLE },
    { SDL_CONTROLLER_BUTTON_X, PAD_SQUARE },
    { SDL_CONTROLLER_BUTTON_Y, PAD_TRIANGLE },
    { SDL_CONTROLLER_BUTTON_BACK, PAD_SELECT },
    { SDL_CONTROLLER_BUTTON_START, PAD_START },
    { SDL_CONTROLLER_BUTTON_DPAD_UP, PAD_DPAD_UP },
    { SDL_CONTROLLER_BUTTON_DPAD_DOWN, PAD_DPAD_DOWN },
    { SDL_CONTROLLER_BUTTON_DPAD_LEFT, PAD_DPAD_LEFT },
    { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, PAD_DPAD_RIGHT },
    { SDL_CONTROLLER_BUTTON_LEFTSHOULDER, PAD_LB },
    { SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, PAD_RB },
    { SDL_CONTROLLER_BUTTON_LEFTSTICK, PAD_L3 },
    { SDL_CONTROLLER_BUTTON_RIGHTSTICK, PAD_R3 },
};
#define N_CONTROLLER_BUTTONS (sizeof(controller_buttons) / sizeof(controller_buttons[0]))
static uint8_t controller_held[N_CONTROLLER_BUTTONS];

static void controller_open(int index)
{
    if (controller || !SDL_IsGameController(index))
        return;
    controller = SDL_GameControllerOpen(index);
    if (!controller)
        return;
    controller_id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(controller));
    rt_log("game controller: %s", SDL_GameControllerName(controller));
}

static void controller_close(SDL_JoystickID id)
{
    if (!controller || id != controller_id)
        return;
    for (unsigned i = 0; i < N_CONTROLLER_BUTTONS; i++)
        if (controller_held[i]) {
            controller_held[i] = 0;
            pad_control(controller_buttons[i].control, 0);
        }
    SDL_GameControllerClose(controller);
    controller = NULL;
    controller_id = -1;
    rt_log("game controller removed");
}

static void controller_button(const SDL_ControllerButtonEvent *e, int down)
{
    if (e->which != controller_id)
        return;
    for (unsigned i = 0; i < N_CONTROLLER_BUTTONS; i++)
        if (controller_buttons[i].button == e->button && controller_held[i] != down) {
            controller_held[i] = (uint8_t)down;
            pad_control(controller_buttons[i].control, down);
        }
}

/* PUN_PAD_SENS=<multiplier>: scales the look stick in play on top of the settings
 * (the menus' cursor too: a test knob). */
static float look_scale(void)
{
    static float sens = -1.0f;
    if (sens < 0.0f) {
        const char *e = getenv("PUN_PAD_SENS");
        sens = e ? strtof(e, NULL) : 1.0f;
        if (!(sens >= 0.1f && sens <= 10.0f))
            sens = 1.0f;
    }
    return sens;
}

/* An axis, -100..100 (triggers 0..100): the controller's plus the scripted one. */
static int axis_value(PadAxis a)
{
    static const SDL_GameControllerAxis sdl_axis[PAD_AXIS_COUNT] = {
        SDL_CONTROLLER_AXIS_LEFTX, SDL_CONTROLLER_AXIS_LEFTY, SDL_CONTROLLER_AXIS_RIGHTX,
        SDL_CONTROLLER_AXIS_RIGHTY, SDL_CONTROLLER_AXIS_TRIGGERLEFT, SDL_CONTROLLER_AXIS_TRIGGERRIGHT,
    };
    int v = pad_axis_scripted(a);
    if (controller && !host_input_off())
        v += SDL_GameControllerGetAxis(controller, sdl_axis[a]) * 100 / 32767;
    return v < -100 ? -100 : v > 100 ? 100 : v;
}

#define TRIGGER_PRESS 30
#define TRIGGER_RELEASE 20

static void controller_poll(void)
{
    static uint8_t trigger_held[2];
    static Uint64 last;
    static int sticks_moved;
    if (overlay_is_open())
        return;
    int lx = axis_value(PAD_AXIS_LX), ly = axis_value(PAD_AXIS_LY);
    int rx = axis_value(PAD_AXIS_RX), ry = axis_value(PAD_AXIS_RY);
    if (!controller && !lx && !ly && !rx && !ry && !pad_axis_scripted(PAD_AXIS_LT) &&
        !pad_axis_scripted(PAD_AXIS_RT) && !sticks_moved && !trigger_held[0] && !trigger_held[1]) {
        last = 0;
        return;
    }
    sticks_moved = lx || ly || rx || ry;
    /* Triggers: L and R, with some hysteresis. */
    for (int i = 0; i < 2; i++) {
        int v = axis_value(i ? PAD_AXIS_RT : PAD_AXIS_LT);
        int t = trigger_held[i] ? v > TRIGGER_RELEASE : v > TRIGGER_PRESS;
        if (t != trigger_held[i]) {
            trigger_held[i] = (uint8_t)t;
            pad_control(i ? PAD_R : PAD_L, t);
        }
    }
    /* The sticks: movement and looking, scaled by the elapsed time (pad_input.c:
     * dead zones, sensitivity, inversion, swap). */
    Uint64 now = SDL_GetPerformanceCounter();
    float dt = last ? (float)(now - last) / (float)SDL_GetPerformanceFrequency() : 0.0f;
    if (dt > 0.1f)
        dt = 0.1f;
    last = now;
    int32_t mx, my;
    pad_sticks(lx, ly, rx, ry, dt * look_scale(), &mx, &my);
    if (mx || my) {
        g_mouse.dx += mx;
        g_mouse.dy += my;
        g_mouse.x += mx;
        g_mouse.y += my;
        g_mouse.x = g_mouse.x < 0 ? 0 : g_mouse.x >= mode_w ? mode_w - 1 : g_mouse.x;
        g_mouse.y = g_mouse.y < 0 ? 0 : g_mouse.y >= mode_h ? mode_h - 1 : g_mouse.y;
    }
}

/* The overlay opened or closed: the game's keys are let go, the mouse is
 * released (the overlay draws its own pointer) or captured again. */
static void overlay_changed(void)
{
    memset(g_key_state, 0, sizeof(g_key_state));
    memset(g_mouse.buttons, 0, sizeof(g_mouse.buttons));
    g_mouse.dx = g_mouse.dy = 0;
    apply_mouse_capture();
}

/* Scripted "overlay=1/0" (QA): open or close the overlay. */
void platform_overlay_set(int open)
{
    if (open != overlay_is_open()) {
        overlay_set_open(open);
        overlay_changed();
    }
}

static void handle_event_from(const SDL_Event *e, int scripted)
{
    /* PUN_NO_HOST_INPUT=1 and benchmarks: automated runs ignore the real keyboard,
     * mouse and controllers. */
    if (host_input_off() && !scripted && e->type != SDL_QUIT && e->type != SDL_WINDOWEVENT)
        return;
    /* The F10 overlay takes its key and, while open, every input event. */
    int was_open = overlay_is_open();
    if (overlay_event(e)) {
        if (overlay_is_open() != was_open)
            overlay_changed();
        return;
    }
    switch (e->type) {
    case SDL_QUIT:
        user32_post_message(0x0010, 0, 0);   /* WM_CLOSE */
        quit_watchdog_start();
        break;
    case SDL_KEYDOWN:
    case SDL_KEYUP: {
        if (e->type == SDL_KEYDOWN && e->key.keysym.sym == SDLK_p && (e->key.keysym.mod & KMOD_GUI)) {
            g_trace_next_frame = 1;    /* Cmd+P: dump the next frame's draws */
            break;
        }
        int down = e->type == SDL_KEYDOWN;
        if (down)
            pad_note_keyboard();
        if (down && (e->key.keysym.sym == SDLK_LGUI || e->key.keysym.sym == SDLK_RGUI) && user_grab) {
            user_grab = 0;             /* Cmd: let go of the mouse */
            apply_mouse_capture();
            break;
        }
        uint8_t dik = sdl_to_dik(e->key.keysym.scancode);
        if (dik) {
            if (!e->key.repeat) {
                g_key_state[dik] = down ? 0x80 : 0;
                platform_push_key(dik, down);
            }
        }
        uint32_t vk = sdl_to_vk(e->key.keysym.scancode);
        if (vk) {
            uint32_t lparam = 1u | ((uint32_t)(dik & 0x7F) << 16) | (dik & 0x80 ? 1u << 24 : 0u);
            if (!down)
                lparam |= 0xC0000000u;
            else if (e->key.repeat)
                lparam |= 0x40000000u;
            int sys = (e->key.keysym.mod & KMOD_ALT) != 0;
            user32_post_message(down ? (sys ? 0x0104u : 0x0100u) : (sys ? 0x0105u : 0x0101u), vk, lparam);
            /* Control characters that SDL does not deliver as text input. */
            if (down && (vk == 0x08 || vk == 0x0D || vk == 0x1B || vk == 0x09))
                user32_post_message(0x0102, vk, lparam);
        }
        break;
    }
    case SDL_TEXTINPUT:
        for (const unsigned char *p = (const unsigned char *)e->text.text; *p; p++)
            if (*p >= 0x20 && *p < 0x80)
                user32_post_message(0x0102, *p, 1);
        break;
    case SDL_MOUSEMOTION:
        if (!aiming) {
            menu_pointer(e->motion.x, e->motion.y);
        } else if (SDL_GetRelativeMouseMode()) {
            g_mouse.dx += e->motion.xrel;   /* aiming only while captured */
            g_mouse.dy += e->motion.yrel;
        }
        user32_post_message(0x0200, 0, ((uint32_t)g_mouse.y << 16) | ((uint32_t)g_mouse.x & 0xFFFFu));
        break;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP: {
        int down = e->type == SDL_MOUSEBUTTONDOWN;
        if (down)
            pad_note_keyboard();
        if (down && aiming && mouse_capture_wanted && !SDL_GetRelativeMouseMode()) {
            user_grab = 1;             /* a click captures the mouse (and is not passed on) */
            apply_mouse_capture();
            break;
        }
        int b = e->button.button == SDL_BUTTON_LEFT ? 0 : e->button.button == SDL_BUTTON_RIGHT ? 1 :
                e->button.button == SDL_BUTTON_MIDDLE ? 2 : 3;
        if (!aiming)
            menu_pointer(e->button.x, e->button.y);
        g_mouse.buttons[b] = down ? 0x80 : 0;
        static const uint32_t msgs[3][2] = { { 0x0202, 0x0201 }, { 0x0205, 0x0204 }, { 0x0208, 0x0207 } };
        if (b < 3)
            user32_post_message(msgs[b][down], 0, ((uint32_t)g_mouse.y << 16) | ((uint32_t)g_mouse.x & 0xFFFFu));
        break;
    }
    case SDL_CONTROLLERDEVICEADDED:
        controller_open(e->cdevice.which);
        break;
    case SDL_CONTROLLERDEVICEREMOVED:
        controller_close(e->cdevice.which);
        break;
    case SDL_CONTROLLERBUTTONDOWN:
    case SDL_CONTROLLERBUTTONUP:
        controller_button(&e->cbutton, e->type == SDL_CONTROLLERBUTTONDOWN);
        break;
    case SDL_MOUSEWHEEL:
        g_mouse.dz += e->wheel.y * 120;
        break;
    case SDL_WINDOWEVENT:
        if (e->window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
            apply_mouse_capture();
            user32_post_message(0x001C, 1, 0);   /* WM_ACTIVATEAPP */
            user32_post_message(0x0006, 1, 0);   /* WM_ACTIVATE */
        } else if (e->window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            memset(g_key_state, 0, sizeof(g_key_state));
            if (aiming)
                user_grab = 0;
            apply_mouse_capture();
        }
        break;
    default:
        break;
    }
}

static void handle_event(const SDL_Event *e)
{
    handle_event_from(e, 0);
}

/* Scripted host pointer (PUN_INPUT "ptr=X/Y", window points):
 * motion or a left click as the real mouse would send them, past the
 * PUN_NO_HOST_INPUT filter (tests of the menu pointer and the capture). */
void platform_host_pointer(int wx, int wy, int button)
{
    static int last_x, last_y;
    SDL_Event e;
    memset(&e, 0, sizeof(e));
    if (button < 0) {
        e.type = SDL_MOUSEMOTION;
        e.motion.x = wx;
        e.motion.y = wy;
        e.motion.xrel = wx - last_x;
        e.motion.yrel = wy - last_y;
    } else {
        e.type = button ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.x = wx;
        e.button.y = wy;
    }
    last_x = wx;
    last_y = wy;
    handle_event_from(&e, 1);
}

/* Display mode and output size from the settings, when they change (never with
 * PUN_HIDDEN: test windows stay off the screen). */
static void apply_display(void)
{
    static uint32_t seen;
    static int mode = -1, out_w, out_h;
    if (!window || seen == g_settings_serial)
        return;
    seen = g_settings_serial;
    if (hidden())
        return;
    int w = g_settings.width, h = g_settings.height;
    if (mode == g_settings.display_mode && out_w == w && out_h == h)
        return;
    int first = mode < 0;
    mode = g_settings.display_mode;
    out_w = w;
    out_h = h;
    if (first && mode == DISPLAY_WINDOWED && !(w && h))
        return;   /* the window as made */
    int pw, ph, dw, dh;
    SDL_GetWindowSize(window, &pw, &ph);
    SDL_GL_GetDrawableSize(window, &dw, &dh);
    double backing = pw > 0 ? (double)dw / pw : 1.0;
    if (mode == DISPLAY_WINDOWED) {
        SDL_SetWindowFullscreen(window, 0);
        if (w && h) {
            SDL_SetWindowSize(window, (int)(w / backing), (int)(h / backing));
            SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
        }
    } else if (mode == DISPLAY_BORDERLESS) {
        SDL_SetWindowFullscreen(window, SDL_WINDOW_FULLSCREEN_DESKTOP);
    } else {
        SDL_DisplayMode dm;
        if (SDL_GetDesktopDisplayMode(0, &dm) == 0) {
            if (w && h) {
                dm.w = (int)(w / backing);
                dm.h = (int)(h / backing);
            }
            SDL_SetWindowDisplayMode(window, &dm);
        }
        SDL_SetWindowFullscreen(window, SDL_WINDOW_FULLSCREEN);
    }
    SDL_GL_GetDrawableSize(window, &dw, &dh);
    rt_log("display: %s, %dx%d pixels", mode == DISPLAY_WINDOWED ? "windowed" : mode == DISPLAY_BORDERLESS ? "borderless" : "fullscreen",
           dw, dh);
}

/* pause_on_focus_loss: while the window is in the background the game thread
 * waits here (the game's clock then sees one long frame, which it caps at
 * 0.25 s) and the sound is stopped. Not with PUN_HIDDEN (never focused). */
static void pause_while_unfocused(void)
{
    if (!g_settings.pause_on_focus_loss || hidden() || !window || !window_shown || overlay_is_open())
        return;
    if (SDL_GetWindowFlags(window) & (SDL_WINDOW_INPUT_FOCUS | SDL_WINDOW_HIDDEN))
        return;
    rt_log("focus lost: paused");
    audio_pause(1);
    while (!(SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) && g_settings.pause_on_focus_loss) {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 100))
            handle_event(&e);
        platform_service_main();
    }
    audio_pause(0);
    rt_log("focus back: resumed");
}

void platform_pump(void)
{
    /* Window events belong to the main thread (Cocoa aborts otherwise). The game
     * also pumps from its loading-screen timer (0x004852F0, timeSetEvent): those
     * calls only see the events the main thread already queued. */
    if (!pthread_equal(pthread_self(), main_thread))
        return;
    /* Pumping Cocoa events is expensive; the game asks many times per frame. */
    static Uint64 last_pump;
    Uint64 now = SDL_GetPerformanceCounter();
    if (last_pump && now - last_pump < SDL_GetPerformanceFrequency() / 1000u)
        return;
    last_pump = now;
    if (atomic_load(&title_pending)) {
        SDL_SetWindowTitle(window, pending_title);
        atomic_store(&title_pending, 0);
    }
    platform_scripted_input();
    settings_apply_frame_limit();
    apply_display();
    track_mouse_mode();
    SDL_Event e;
    while (SDL_PollEvent(&e))
        handle_event(&e);
    controller_poll();
    pause_while_unfocused();
}

void platform_wait(void)
{
    SDL_Event e;
    if (SDL_WaitEventTimeout(&e, 10))
        handle_event(&e);
    platform_pump();
}

#endif

#if !defined(__vita__)
void platform_restart(void)
{
    char path[4096];
#if defined(__APPLE__)
    uint32_t n = sizeof(path);
    if (_NSGetExecutablePath(path, &n) != 0)
        return;
    char **argv = *_NSGetArgv();
#else
    ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (n <= 0)
        return;
    path[n] = 0;
    static char *argv_fallback[] = { path, ".", NULL };
    char **argv = argv_fallback;
#endif
    rt_log("restart: %s", path);
    fflush(NULL);
    if (window)
        SDL_SetWindowFullscreen(window, 0);   /* give the display its mode back first */
    execv(path, argv);
    rt_log("restart: execv failed");
}
#endif

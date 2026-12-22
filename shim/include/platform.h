/* Host platform layer (SDL2): window, GL context, input state, audio device. */
#ifndef PUN_PLATFORM_H
#define PUN_PLATFORM_H

#include <stdint.h>

void platform_init(void);
void platform_create_window(int w, int h, const char *title);
void platform_show_window(int show);
void platform_set_title(const char *title);
/* Vita: puts the calling thread (movie decoding, sound mixing) on the fourth core
 * when the game may use it (CapUnlocker; punisher.cfg core3=0 turns it off),
 * else on the third, next to the skinning worker. Desktop: nothing. Returns the
 * core used (2 or 3; 0 on the desktop). */
int platform_place_media_thread(void);
/* Stop audio before exiting; on the Vita this also ends the process. */
void platform_shutdown(void);
/* Start the game again (the restart-only settings): the Vita loads its own
 * eboot.bin again, the desktop runs its own executable again with the same
 * arguments. Does not return when it works. */
void platform_restart(void);

/* Switch the game's back-buffer resolution; creates the GL context on first use. */
void platform_set_video_mode(int w, int h);
void platform_get_video_mode(int *w, int *h);
/* Drawable size in pixels (may differ from the game resolution). */
void platform_get_drawable_size(int *w, int *h);
/* Window size in points (input coordinates; desktop). */
void platform_get_window_points(int *w, int *h);
void platform_swap(void);
/* GL context ownership: platform_gl_init runs on the thread that makes every GL
 * call (initializes the context or makes it current there); platform_gl_release
 * gives up the calling thread's claim before another thread takes it. */
void platform_gl_init(void);
void platform_gl_release(void);
/* Called by the game thread while it waits for the GL thread (macOS: runs work
 * the GL thread queued on the main thread). */
void platform_service_main(void);
/* Stops the render thread (drains its queue); safe to call when it is not running. */
void render_shutdown(void);

/* Pump host events: posts Win32 messages and updates the input state below. */
void platform_pump(void);
/* Renderer: step to the next live diagnostic mode, or set one. */
void render_diag_cycle(void);
void render_diag_set(int mode);
/* Renderer: screenshot of the next presented frame under `name` (QA scripts). */
void render_shot_request(const char *name);
int render_overlay_enabled(void);
/* Block until at least one event is available, then pump. */
void platform_wait(void);
void platform_show_cursor(int show);
/* Keep the host cursor inside the window and report relative motion. */
void platform_capture_mouse(int on);

/* Keyboard state indexed by DirectInput DIK_* code. */
extern uint8_t g_key_state[256];
/* Set by the Cmd+P hotkey: log every draw of the next frame (1 = armed, 2 = tracing). */
extern int g_trace_next_frame;
/* bink.c: a movie the size of the game's screen gave a picture in the last
 * quarter second (hud_anchor.c keeps the wide screen's sides black for it). */
int bink_big_movie_shown(void);

/* Buffered keyboard events for DirectInput (DIK code, pressed). */
typedef struct KeyEvent {
    uint8_t dik;
    uint8_t down;
    uint32_t time;
} KeyEvent;
int platform_pop_key_event(KeyEvent *out);
void platform_push_key(uint8_t dik, int down);
/* Key press/release as from a keyboard: DirectInput state + buffer and, for the
 * menu keys (Esc, Enter, arrows), the matching Win32 key messages. */
void platform_key(uint8_t dik, int down);
/* Desktop: a host mouse motion (button -1) or left button change (0 up, 1 down)
 * at window point (wx, wy), handled as a real one (scripted tests). */
void platform_host_pointer(int wx, int wy, int button);
/* Open or close the F10 settings overlay (scripted input; desktop). */
void platform_overlay_set(int open);
/* Feed PUN_INPUT scripted events (testing aid); called from platform_pump. */
void platform_scripted_input(void);

/* Mouse: accumulated relative motion since the last read, absolute position, buttons. */
typedef struct MouseState {
    int32_t dx, dy, dz;
    int32_t x, y;
    uint8_t buttons[4];
} MouseState;
extern MouseState g_mouse;

/* Frame-time summary (QA): a frame of `thread` ended (dur_us UINT64_MAX: measured
 * from the previous call) or took dur_us. Logged every 10 s, per "mark=NAME"
 * segment of the input script and for the whole run by platform_frame_time_summary. */
enum { FT_GAME, FT_RENDER, FT_SWAP, FT_THREADS };
void platform_frame_time(int thread, uint64_t dur_us);
void platform_frame_time_mark(const char *name);
void platform_frame_time_summary(void);

/* Called by the platform for every translated window message. */
void user32_post_message(uint32_t msg, uint32_t wparam, uint32_t lparam);
/* WM_KEYDOWN / WM_KEYUP (and WM_CHAR for the control keys) for DirectInput code dik. */
void user32_key_message(uint8_t dik, int down, int repeat);

#endif

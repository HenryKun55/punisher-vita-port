/* The F10 settings overlay (shim/src/overlay.cpp, Dear ImGui) and the FPS counter.
 * Events come from the main thread (platform_sdl.c), drawing happens on the
 * GL thread just before the swap: the overlay queues the events between them. */
#ifndef PUN_OVERLAY_H
#define PUN_OVERLAY_H

#ifdef __cplusplus
extern "C" {
#endif

#if defined(PUN_OVERLAY)
/* Main thread: an SDL_Event. Returns 1 when the overlay takes it (the game must
 * not see it): every input event while the overlay is open, and its own key. */
int overlay_event(const void *sdl_event);
int overlay_is_open(void);
void overlay_set_open(int open);
/* GL thread, before the swap: draws the overlay (when open) and the FPS counter
 * (when on) over the frame. fb = drawable pixels, win = window points. */
void overlay_render(int fb_w, int fb_h, int win_w, int win_h);
#else
static inline int overlay_event(const void *e) { (void)e; return 0; }
static inline int overlay_is_open(void) { return 0; }
static inline void overlay_set_open(int open) { (void)open; }
static inline void overlay_render(int fb_w, int fb_h, int win_w, int win_h)
{
    (void)fb_w; (void)fb_h; (void)win_w; (void)win_h;
}
#endif

#ifdef __cplusplus
}
#endif

#endif

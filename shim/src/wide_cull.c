/* The game's visibility at the view the port draws (PATCHES in tools/recomp/gen.py).
 *
 * With widescreen (hor+) and the field of view setting the backend widens the
 * game's perspective when it draws (render_backend.c, load_transforms), but the
 * game culls with its own 4:3 view: objects outside the 4:3 area and inside the
 * wider one were not drawn, and popped in at the sides as the camera turned.
 *
 * The game's frustum (0x00515890, its 3D setup): the view's x and y scales
 * 1 / (z tan(fov / 2)) at 0x00913514 and 0x00913518 (y with 4:3); from them
 *   0x00515110  the planes of the whole screen's frustum (at 0x00913520, count
 *               0x009132C4), the ones every cull test reads (0x00512B90 box,
 *               0x00512B40 point, 0x00515FA0, the rooms' 0x004A07F0);
 *   0x00515CC0  (whole, x0, y0, x1, y1): the whole screen's (0x00515110), or a
 *               screen rectangle's (a room seen through a portal), its corners
 *               taken back through the same scales (0x005127F0);
 *   0x004A12A0  the rooms seen this frame, through their portals: each portal
 *               clipped to the frustum and projected with the device's
 *               projection (GetTransform, 0x00513F50) to its screen rectangle.
 * While these run, the scales are the widened view's (x times the backend's
 * hor+ and field of view factors, y times the field of view's) and GetTransform
 * gives the widened projection, so the rectangles and the planes made from them
 * agree with what is drawn. The scales go back after: everything else the game
 * does with them (its own projections of sprites, detail by screen size) stays
 * as at 4:3. The wide_cull setting off leaves the game's 4:3 culling. */
#include <string.h>

#include "render.h"
#include "runtime.h"
#include "settings.h"
#include "shim.h"

#define VIEW_XS 0x00913514u
#define VIEW_YS 0x00913518u

extern int g_view_widen;   /* d3d8.c, GetTransform */

static int depth;

static int widened(Ctx *c, uint32_t fn, uint32_t esp, int nargs, uint64_t *ret)
{
    if (depth)
        return 0;
    if (!g_settings.wide_cull)
        return 0;
    float sx, sy;
    render_view_scale(&sx, &sy);
    if (sx == 1.0f && sy == 1.0f)
        return 0;
    static float logged;
    if (logged != sx) {
        logged = sx;
        rt_log("wide cull: the game's view x %.3f y %.3f", (double)sx, (double)sy);
    }
    uint32_t args[5];
    for (int i = 0; i < nargs; i++)
        args[i] = RD32(esp + 4u + 4u * (uint32_t)i);
    const uint32_t xs0 = RD32(VIEW_XS), ys0 = RD32(VIEW_YS);
    float xs, ys;
    memcpy(&xs, &xs0, 4);
    memcpy(&ys, &ys0, 4);
    xs *= sx;
    ys *= sy;
    memcpy(g_mem + VIEW_XS, &xs, 4);
    memcpy(g_mem + VIEW_YS, &ys, 4);
    depth = 1;
    g_view_widen = 1;
    c->r[4] = esp;
    const uint32_t r = guest_call(c, fn, nargs, args);
    g_view_widen = 0;
    depth = 0;
    WR32(VIEW_XS, xs0);
    WR32(VIEW_YS, ys0);
    *ret = ((uint64_t)(esp + 4u) << 32) | r;   /* cdecl: the caller pops the arguments */
    return 1;
}

/* PATCHES f_00515110: the whole screen's frustum planes (no arguments). */
int pun_cull_full(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx; (void)eax;
    return widened(c, 0x00515110u, esp, 0, ret);
}

/* PATCHES f_00515CC0: the frustum of the whole screen or of a screen rectangle
 * (whole, x0, y0, x1, y1). */
int pun_cull_rect(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx; (void)eax;
    return widened(c, 0x00515CC0u, esp, 5, ret);
}

/* PATCHES f_004A12A0: the rooms seen through their portals (two arguments). */
int pun_cull_rooms(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx; (void)eax;
    return widened(c, 0x004A12A0u, esp, 2, ret);
}

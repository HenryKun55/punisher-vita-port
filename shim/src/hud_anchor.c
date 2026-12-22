/* The game's 2D at the wide screen (PATCHES in tools/recomp/gen.py): the HUD at
 * its corners, the subtitles and messages on its sides, the menus' backgrounds
 * over its whole width and their headers at its edges.
 *
 * The game draws all its 2D in the coordinates of its 640x480 screen; with
 * widescreen the backend puts that 2D in the 4:3 middle of the wide picture.
 * Here every 2D piece gets an anchor (render state RS_HUD_ANCHOR, carried by the
 * draw to the backend, render.h): a left or right one is drawn in a 4:3 region
 * moved to that side of the wide screen (render_backend.c, region_hud), a
 * background one also mirrored into the sides (load_screen_ortho_mirror); the rest stays.
 * Each kind follows its own option (hud, subtitles, menus); with an option at
 * "4:3 middle" its pieces get no anchor.
 *
 * What is what (found with the d3d8 trace's call chains, "callers"):
 *   0x00465530  the HUD's drawing (from 0x0045D280, "Hud Render Phase 2"): the
 *               player's status (0x0046BA20: health and armour 0x0046A4D0,
 *               score 0x0046B300), ...;
 *   0x00467D00  the messages: speech subtitles, tips, a cutscene's place and
 *               time ("RYKER'S ISLAND -- ..."), when called by the HUD (0x0045D280
 *               or 0x00465530), not by the menus;
 *   what the HUD projects from the world stays where the 3D puts it:
 *               0x004685C0 (markers, through 0x00513F50), 0x0046C7B0 (the
 *               target's reticle, 0x00513F50), 0x00461300 (0x00513AB0);
 *   the rest is the menus (and the game's full-screen 2D in play: the pause
 *               menu, overlays).
 *
 * The side of a piece: the third of the screen its middle is in (left, centre,
 * right), from the arguments of the game's 2D primitives (0x00519CA0 a bitmap:
 * x, y, w, h; 0x005110B0 a rectangle; 0x00510FC0 a line), x from the left of
 * the game's 2D clip window. Inside a window smaller than the screen (a tip's
 * box) everything takes the window's side. A text (0x005186B0: x, y, string,
 * font; x 0x8000 = each line centred in the window) is measured with the game's
 * own measure (0x00518520) and takes one side for all its lines; a framed box
 * (0x004F75F0) takes its window's.
 *
 * In the menus only two things move: a bitmap or rectangle that reaches a side
 * of the screen (a background, the header's and footer's bands, a cutscene's
 * black bars) is mirrored into the wide screen's sides, seamless at the 4:3
 * edge and nothing stretched; and the header's and footer's pieces (the title,
 * the button hints, the version) go to the edge of their half. The menus' items stay where the game put
 * them, where the mouse and the Vita's touch find them. */
#include <string.h>

#include "platform.h"
#include "render.h"
#include "runtime.h"
#include "settings.h"
#include "shim.h"

enum { K_MENU, K_HUD, K_SUB, K_WORLD };
enum { SIDE_LEFT, SIDE_CENTER, SIDE_RIGHT };

static int kind = K_MENU;   /* what is being drawn */
static int forced;          /* the anchor of the text or box being drawn, 0 none */
static uint32_t cur;        /* the anchor set */

/* The game's 2D clip window (0x00510870 sets it, 0x00510AF0 back to the whole
 * screen): the primitives' x and y are from its corner; the screen's size. */
#define CLIP_X 0x0091325Cu
#define CLIP_Y 0x00913260u
#define CLIP_W 0x00913264u
#define CLIP_H 0x00913268u
#define SCREEN_W 0x00913250u
#define SCREEN_H 0x00913254u
/* The text's fonts: the one being drawn, the default, the table by number. */
#define FONT_CUR 0x00913CA8u
#define FONT_DEFAULT 0x00913CACu
#define FONT_TABLE 0x00913C88u

static int32_t screen_w(void)
{
    const int32_t w = (int32_t)RD32(SCREEN_W);
    return w > 0 ? w : 640;
}

static int32_t screen_h(void)
{
    const int32_t h = (int32_t)RD32(SCREEN_H);
    return h > 0 ? h : 480;
}

static int widescreen(void)
{
    return g_settings.widescreen;
}

/* The anchor of a piece on a side, for the kind being drawn. */
static uint32_t anchor_for(int side)
{
    switch (kind) {
    case K_HUD:
        if (g_settings.hud_layout != HUD_LAYOUT_EDGES)
            return HUD_CENTER;
        return side == SIDE_LEFT ? HUD_LEFT : side == SIDE_RIGHT ? HUD_RIGHT : HUD_CENTER;
    case K_SUB:
        if (g_settings.subtitles != SUBTITLES_WIDE)
            return HUD_CENTER;
        return side == SIDE_LEFT ? SUB_LEFT : side == SIDE_RIGHT ? SUB_RIGHT : HUD_CENTER;
    case K_MENU:
        if (g_settings.menus != MENUS_FULL)
            return HUD_NONE;
        return side == SIDE_LEFT ? MENU_LEFT : side == SIDE_RIGHT ? MENU_RIGHT : HUD_NONE;
    default:
        return HUD_NONE;
    }
}

/* The anchor when no piece says otherwise. */
static uint32_t anchor_default(void)
{
    return kind == K_HUD || kind == K_SUB ? HUD_CENTER : HUD_NONE;
}

/* In a traced frame (d3d8 trace): each piece's arguments and anchor. */
static void trace(const char *what, uint32_t esp, uint32_t a)
{
    if (g_trace_next_frame != 2)
        return;
    rt_log("hud %s kind %d anchor %u args %d %d %d %d %d clip %d %d %d %d", what, kind, a, (int32_t)RD32(esp + 4u),
           (int32_t)RD32(esp + 8u), (int32_t)RD32(esp + 12u), (int32_t)RD32(esp + 16u), (int32_t)RD32(esp + 20u),
           (int32_t)RD32(CLIP_X), (int32_t)RD32(CLIP_Y), (int32_t)RD32(CLIP_W), (int32_t)RD32(CLIP_H));
}

static void set_anchor(uint32_t a)
{
    if (a != cur) {
        cur = a;
        d3d_set_hud_anchor(a);
    }
}

static int side_of(int32_t x0, int32_t x1)
{
    const int32_t w = screen_w();
    const int32_t mid = (x0 + x1) / 2;
    return mid < w / 3 ? SIDE_LEFT : mid > w * 2 / 3 ? SIDE_RIGHT : SIDE_CENTER;
}

/* A menu header's or footer's piece: left or right half (a key hint and its
 * action, two texts, stay together however long the language makes them). */
static int half_of(int32_t x0, int32_t x1)
{
    return (x0 + x1) / 2 < screen_w() / 2 ? SIDE_LEFT : SIDE_RIGHT;
}

static int window_is_screen(void)
{
    return (int32_t)RD32(CLIP_X) <= 0 && (int32_t)RD32(CLIP_W) >= screen_w();
}

/* A piece from x0 to x1 in the clip window: inside a window smaller than the
 * screen (a message box) the window's side, so the box and its text go
 * together; else the piece's own. */
static int side_in_window(int32_t x0, int32_t x1)
{
    const int32_t cx = (int32_t)RD32(CLIP_X), cw = (int32_t)RD32(CLIP_W);
    if (!window_is_screen())
        return side_of(cx, cx + cw);
    return side_of(cx + x0, cx + x1);
}

/* A menu piece from y0 to y1 (clip window) in the header's or footer's band. */
static int in_band(int32_t y0, int32_t y1)
{
    const int32_t cy = (int32_t)RD32(CLIP_Y), h = screen_h();
    return cy + y1 <= h * 92 / 480 || cy + y0 >= h * 440 / 480;
}

/* Calls the guest function fn as its caller did (arguments copied below the
 * caller's esp, eax and ecx as given) and returns the caller's esp and eax after
 * it, whatever its convention (ret or ret N). */
static uint64_t call_through(Ctx *c, uint32_t fn, uint32_t esp, uint32_t ecx, uint32_t eax, int nargs)
{
    uint32_t sp = esp - 4u * (uint32_t)nargs - 4u;
    for (int i = 0; i < nargs; i++)
        WR32(sp + 4u + 4u * (uint32_t)i, RD32(esp + 4u + 4u * (uint32_t)i));
    WR32(sp, GUEST_RETURN_MAGIC);
    c->r[0] = eax;
    c->r[1] = ecx;
    c->r[4] = sp;
    rt_dispatch(c, fn);
    const uint32_t popped = c->r[4] - (sp + 4u);   /* the arguments the callee took off (ret N) */
    return ((uint64_t)(esp + 4u + popped) << 32) | c->r[0];
}

/* Runs fn as kind k. */
static int as_kind(Ctx *c, uint32_t fn, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret, int k, int nargs)
{
    static int depth;
    if (depth > 32)
        return 0;
    const int saved = kind, saved_forced = forced;
    kind = k;
    forced = 0;
    set_anchor(anchor_default());
    depth++;
    *ret = call_through(c, fn, esp, ecx, eax, nargs);
    depth--;
    kind = saved;
    forced = saved_forced;
    set_anchor(forced ? (uint32_t)forced : anchor_default());
    return 1;
}

/* PATCHES f_00465530: the HUD's drawing. */
int pun_hud_draw(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    static int inside;
    if (inside || !widescreen())
        return 0;
    inside = 1;
    int r = as_kind(c, 0x00465530u, esp, ecx, eax, ret, K_HUD, 4);
    inside = 0;
    return r;
}

/* PATCHES f_00467D00: the messages (subtitles, tips); only when called by the
 * HUD (0x0045D280, or 0x00465530 while drawing), not by the menus. */
int pun_hud_messages(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    static int inside;
    const uint32_t from = RD32(esp);
    if (inside || !widescreen() || !(kind == K_HUD || (from >= 0x0045D280u && from < 0x0045DE00u)))
        return 0;
    inside = 1;
    int r = as_kind(c, 0x00467D00u, esp, ecx, eax, ret, K_SUB, 4);
    inside = 0;
    return r;
}

/* PATCHES f_004685C0, f_0046C7B0, f_00461300: what the HUD projects from the world. */
static int world(Ctx *c, uint32_t fn, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret, int *inside)
{
    if (*inside || kind == K_MENU || kind == K_WORLD)
        return 0;
    *inside = 1;
    int r = as_kind(c, fn, esp, ecx, eax, ret, K_WORLD, 6);
    *inside = 0;
    return r;
}

int pun_hud_markers(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    static int inside;
    return world(c, 0x004685C0u, esp, ecx, eax, ret, &inside);
}

int pun_hud_reticle(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    static int inside;
    return world(c, 0x0046C7B0u, esp, ecx, eax, ret, &inside);
}

int pun_hud_world(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    static int inside;
    return world(c, 0x00461300u, esp, ecx, eax, ret, &inside);
}

/* fn drawn with one anchor for all its pieces, then the anchor back. */
static int whole(Ctx *c, uint32_t fn, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret, int nargs,
                 uint32_t anchor, int *inside)
{
    if (*inside || forced)
        return 0;
    *inside = 1;
    forced = (int)anchor;
    set_anchor(anchor);
    *ret = call_through(c, fn, esp, ecx, eax, nargs);
    forced = 0;
    set_anchor(anchor_default());
    *inside = 0;
    return 1;
}

/* The width of the widest line of a text in font, by the game's measure: 0x00518520
 * (eax = a line) gives the x that centres the line in the clip window. */
static int32_t text_width(Ctx *c, uint32_t esp, uint32_t str, int32_t font_arg)
{
    const uint32_t font = font_arg >= 0 && font_arg < 8 ? RD32(FONT_TABLE + 4u * (uint32_t)font_arg) : RD32(FONT_DEFAULT);
    if (!font || !str)
        return 0;
    uint32_t saved[8];
    memcpy(saved, c->r, sizeof(saved));
    const uint32_t old_font = RD32(FONT_CUR);
    WR32(FONT_CUR, font);
    const int32_t cw = (int32_t)RD32(CLIP_W);
    const uint32_t sp = (esp - 0x200u) & ~15u;
    int32_t widest = 0;
    uint32_t p = str;
    for (int line = 0; line < 16; line++) {
        WR32(sp, GUEST_RETURN_MAGIC);
        c->r[0] = p;
        c->r[4] = sp;
        rt_dispatch(c, 0x00518520u);
        const int32_t w = cw - 2 * (int32_t)c->r[0];
        widest = w > widest ? w : widest;
        while (RD8(p) && RD8(p) != '\n')
            p++;
        if (!RD8(p))
            break;
        p++;
    }
    WR32(FONT_CUR, old_font);
    memcpy(c->r, saved, sizeof(saved));
    return widest;
}

/* A text at (x, y) of str in font, its width times scale: one anchor for it all. */
static int text(Ctx *c, uint32_t fn, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret, int32_t x, int32_t y,
                uint32_t str, int32_t font, float scale, int *inside)
{
    if (*inside || forced || !str || !widescreen() || kind == K_WORLD)
        return 0;
    if (kind == K_MENU && (g_settings.menus != MENUS_FULL || !in_band(y, y + 24)))
        return 0;
    int side;
    if (x == 0x8000) {
        const int32_t cx = (int32_t)RD32(CLIP_X), cw = (int32_t)RD32(CLIP_W);
        side = side_of(cx, cx + cw);
    } else {
        const int32_t x1 = x + (int32_t)((float)text_width(c, esp, str, font) * scale);
        if (kind == K_MENU) {
            const int32_t cx = (int32_t)RD32(CLIP_X);
            side = half_of(cx + x, cx + x1);
        } else {
            side = side_in_window(x, x1);
        }
    }
    const uint32_t a = anchor_for(side);
    trace("text", esp, a);
    if (kind == K_MENU && a == HUD_NONE)
        return 0;
    return whole(c, fn, esp, ecx, eax, ret, 12, a, inside);
}

/* f_005186B0 (through pun_text): a text (x, y, string, font, ...); x 0x8000: each
 * line centred. */
int pun_hud_text(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    static int inside;
    return text(c, 0x005186B0u, esp, ecx, eax, ret, (int32_t)RD32(esp + 4u), (int32_t)RD32(esp + 8u), RD32(esp + 12u),
                (int32_t)RD32(esp + 16u), 1.0f, &inside);
}

/* PATCHES f_005186B0, the one patch of the game's text drawing: two features hook it.
 * The HUD's anchor goes first; its call through the game's function comes back here,
 * nested, and then the buttons' pictures (text_glyphs.c) draw the text. A dictionary of
 * patches keeps one function per address, so the two must be chained here, not listed twice.
 * menu_options.c also sees each text (its width) for CONFIGURE COMMANDS' columns. */
int pun_draw_text(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret);
void menu_options_text_seen(Ctx *c, uint32_t esp);
int pun_text(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    menu_options_text_seen(c, esp);   /* CONFIGURE COMMANDS lays its columns out from what it draws */
    if (pun_hud_text(c, esp, ecx, eax, ret))
        return 1;
    return pun_draw_text(c, esp, ecx, eax, ret);
}

/* PATCHES f_00518800: a scaled text (x, y, scale x, scale y, string, font, ...):
 * the menus' titles, the HUD's score. */
int pun_hud_text_scaled(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    static int inside;
    float sx;
    const uint32_t bits = RD32(esp + 12u);
    memcpy(&sx, &bits, 4);
    if (!(sx > 0.05f && sx < 20.0f))
        sx = 1.0f;
    return text(c, 0x00518800u, esp, ecx, eax, ret, (int32_t)RD32(esp + 4u), (int32_t)RD32(esp + 8u), RD32(esp + 20u),
                (int32_t)RD32(esp + 24u), sx, &inside);
}

/* PATCHES f_004F75F0: a framed box around the clip window. */
int pun_hud_box(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    static int inside;
    if (inside || forced || !widescreen() || kind == K_MENU || kind == K_WORLD)
        return 0;
    const int32_t cx = (int32_t)RD32(CLIP_X), cw = (int32_t)RD32(CLIP_W);
    const uint32_t a = anchor_for(side_of(cx, cx + cw));
    trace("box", esp, a);
    return whole(c, 0x004F75F0u, esp, ecx, eax, ret, 12, a, &inside);
}

/* A menu piece from (x, y) to (x + w, y + h) in the clip window: reaching a side
 * of the screen, mirrored there (a background); in the header's or footer's band,
 * at its side's edge; else where it is. */
static uint32_t menu_anchor(int32_t x, int32_t y, int32_t w, int32_t h)
{
    const int32_t cx = (int32_t)RD32(CLIP_X), sw = screen_w();
    const int32_t x0 = cx + x, x1 = cx + x + w;
    const int left = x0 <= 0 && x1 > 0, right = x1 >= sw && x0 < sw;
    if ((left || right) && window_is_screen()) {
        const int32_t cy = (int32_t)RD32(CLIP_Y);
        if (left && right && cy + y <= 0 && cy + y + h >= screen_h())
            return bink_big_movie_shown() ? HUD_NONE : BG_FULL;   /* a movie: black sides */
        if (left && right)
            return BG_LR;
        /* at one side only: a picture the height of the screen (not a panel at the side) */
        if (cy + y <= screen_h() / 20 && cy + y + h >= screen_h() * 19 / 20)
            return left ? BG_L : BG_R;
    }
    if (in_band(y, y + h))
        return anchor_for(half_of(x0, x1));
    return HUD_NONE;
}

/* A primitive: in the HUD or the messages its side for the pieces after it; in
 * the menus run with its anchor, then none again. */
static int piece(Ctx *c, uint32_t fn, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret, int32_t x, int32_t y,
                 int32_t w, int32_t h, int textured, const char *what, int *inside)
{
    if (forced || *inside || !widescreen() || kind == K_WORLD)
        return 0;
    if (kind != K_MENU) {
        const uint32_t a = anchor_for(side_in_window(x, x + w));
        trace(what, esp, a);
        set_anchor(a);
        return 0;
    }
    if (g_settings.menus != MENUS_FULL)
        return 0;
    uint32_t a = menu_anchor(x, y, w, h);
    if ((a == BG_L || a == BG_R || a == BG_LR || a == BG_FULL) && !textured && h < screen_h() / 8)
        a = HUD_NONE;   /* a thin coloured bar: a line of a list, not a background */
    if (a == HUD_NONE)
        return 0;
    trace(what, esp, a);
    *inside = 1;
    set_anchor(a);
    *ret = call_through(c, fn, esp, ecx, eax, 16);
    set_anchor(HUD_NONE);
    *inside = 0;
    return 1;
}

/* PATCHES f_00519CA0 (bitmap, x, y, w, h, ...). */
int pun_hud_bitmap(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    static int inside;
    return piece(c, 0x00519CA0u, esp, ecx, eax, ret, (int32_t)RD32(esp + 8u), (int32_t)RD32(esp + 12u),
                 (int32_t)RD32(esp + 16u), (int32_t)RD32(esp + 20u), 1, "bitmap", &inside);
}

/* PATCHES f_005110B0 (x, y, w, h, ...). */
int pun_hud_rect(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    static int inside;
    return piece(c, 0x005110B0u, esp, ecx, eax, ret, (int32_t)RD32(esp + 4u), (int32_t)RD32(esp + 8u),
                 (int32_t)RD32(esp + 12u), (int32_t)RD32(esp + 16u), 0, "rect", &inside);
}

/* PATCHES f_00510FC0 (x0, y0, x1, y1, ...): the HUD's and messages' lines only. */
int pun_hud_line(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ret;
    if (forced || !widescreen() || kind == K_MENU || kind == K_WORLD)
        return 0;
    const uint32_t a = anchor_for(side_in_window((int32_t)RD32(esp + 4u), (int32_t)RD32(esp + 12u)));
    trace("line", esp, a);
    set_anchor(a);
    (void)c; (void)ecx; (void)eax;
    return 0;
}

/* The controller's buttons as pictures inside the game's own texts (PATCHES in
 * tools/recomp/gen.py).
 *
 * A button is a control byte in a string (text_glyph_code: 0x01..0x1F but tab,
 * new line and carriage return), which the game's text drawing skips. Here:
 *   0x00518470  a character's metrics (al the character, dl the next one, the
 *               advance to [esp+4]'s pointer, the quad's width to ecx's): a
 *               button gets its picture's width, so every measure (the width
 *               of a line, 0x00518520; of a text, 0x005185E0: centring, the
 *               tutorial boxes' sizes and line breaks) counts it;
 *   0x005186B0  draw a text (x, y, text, font, a4, a5; x 0x8000 centres each
 *               line): a text with buttons is drawn in pieces, the game's own
 *               drawing for the words and the game's sprite drawing (0x00510C20,
 *               as for each letter) with the buttons' texture for the buttons,
 *               a line at a time, centred with the buttons counted;
 *   0x0050BEB0, 0x00519670  a texture id's size and binding: TEXT_GLYPH_TEX is
 *               the buttons' texture, made here (d3d8_texture_bgra) from the
 *               atlas tools/make_menu_art.py draws.
 * The game's scaled text drawing (0x00518800, a few menu titles) is left
 * alone: no text with buttons goes there. */
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "menu_art.h"
#include "menu_text.h"
#include "pad_input.h"
#include "runtime.h"
#include "settings.h"
#include "shim.h"
#include "text_glyphs.h"

#define TEXT_GLYPH_TEX 0x7FFF0001u   /* a texture id past the game's own */
#define F_DRAW_TEXT 0x005186B0u
#define F_TEXT_SIZE 0x005185E0u      /* (&w, &h, text, length, font) */
#define F_FONT 0x005185B0u           /* (font): its line height, and current */
#define F_SPRITE 0x00510C20u
#define CUR_FONT 0x00913CA8u
#define PEN_X 0x00913CB0u
#define PEN_Y 0x00913CB4u
#define SCREEN_W 0x00913264u
#define BOUND_TEX 0x006767F8u         /* the texture bound per stage (by handle) */

uint32_t d3d8_texture_bgra(uint32_t w, uint32_t h, const uint8_t *bgra);
void d3d8_set_texture(uint32_t stage, uint32_t obj);

extern const int menu_text_glyph_w, menu_text_glyph_h;
extern const unsigned menu_text_glyph_z_size;
extern const unsigned char menu_text_glyph_z[];
extern const ArtSprite menu_text_glyph_rects[TEXT_GLYPH_COUNT];

/* ---- codes ------------------------------------------------------------------ */

static const char *const glyph_names[TEXT_GLYPH_COUNT] = {
    "CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "L", "R", "START", "SELECT",
    "UP", "DOWN", "LEFT", "RIGHT", "DPAD", "LSTICK", "RSTICK",
    "REAR_UL", "REAR_UR", "REAR_LL", "REAR_LR", "FRONT_TL", "FRONT_TR",
    "LB", "RB", "L3", "R3",
};

/* glyph -> byte: 1..8, 11, 12, 14..30 (not tab, new line, carriage return) */
static int code_of(int g)
{
    if (g < 8)
        return g + 1;
    if (g < 10)
        return g + 3;
    return g + 4;
}

static int glyph_of_code(unsigned char ch)
{
    if (ch >= 1 && ch <= 8)
        return ch - 1;
    if (ch == 11 || ch == 12)
        return ch - 3;
    if (ch >= 14 && ch < 14 + TEXT_GLYPH_COUNT - 10)
        return ch - 4;
    return -1;
}

char text_glyph_code(int glyph) { return (glyph >= 0 && glyph < TEXT_GLYPH_COUNT) ? (char)code_of(glyph) : '?'; }

int text_glyph_of_control(int control)
{
    switch (control) {
    case PAD_CROSS: return TG_CROSS;
    case PAD_CIRCLE: return TG_CIRCLE;
    case PAD_SQUARE: return TG_SQUARE;
    case PAD_TRIANGLE: return TG_TRIANGLE;
    case PAD_L: return TG_L;
    case PAD_R: return TG_R;
    case PAD_START: return TG_START;
    case PAD_SELECT: return TG_SELECT;
    case PAD_DPAD_UP: return TG_UP;
    case PAD_DPAD_DOWN: return TG_DOWN;
    case PAD_DPAD_LEFT: return TG_LEFT;
    case PAD_DPAD_RIGHT: return TG_RIGHT;
    case PAD_LSTICK_UP: case PAD_LSTICK_DOWN: case PAD_LSTICK_LEFT: case PAD_LSTICK_RIGHT:
        return g_settings.swap_sticks ? TG_RSTICK : TG_LSTICK;
    case PAD_REAR_UL: return TG_REAR_UL;
    case PAD_REAR_UR: return TG_REAR_UR;
    case PAD_REAR_LL: return TG_REAR_LL;
    case PAD_REAR_LR: return TG_REAR_LR;
    case PAD_FRONT_TL: return TG_FRONT_TL;
    case PAD_FRONT_TR: return TG_FRONT_TR;
    case PAD_LB: return TG_LB;
    case PAD_RB: return TG_RB;
    case PAD_L3: return TG_L3;
    case PAD_R3: return TG_R3;
    default: return -1;
    }
}

void text_glyph_binding(int b, char *out, size_t n)
{
    static const int mod_control[PAD_MOD_COUNT] = { -1, PAD_L, PAD_R, PAD_SELECT };
    size_t i = 0;
    if (n < 4) {
        if (n)
            out[0] = 0;
        return;
    }
    int mod = PAD_BIND_MOD(b), g = b ? text_glyph_of_control(PAD_BIND_CONTROL(b)) : -1;
    if (g < 0) {
        out[0] = '?';
        out[1] = 0;
        return;
    }
    if (mod > 0 && mod < PAD_MOD_COUNT) {
        out[i++] = text_glyph_code(text_glyph_of_control(mod_control[mod]));
        out[i++] = '+';
    }
    out[i++] = text_glyph_code(g);
    out[i] = 0;
}

void text_glyph_expand(const char *in, char *out, size_t n)
{
    size_t o = 0;
    if (!n)
        return;
    while (*in && o + 1 < n) {
        const char *close = *in == '{' ? strchr(in, '}') : NULL;
        if (close && close - in < 24) {
            char name[24];
            size_t len = (size_t)(close - in - 1);
            memcpy(name, in + 1, len);
            name[len] = 0;
            char sub[8] = "";
            if (!strcmp(name, "MOVE") || !strcmp(name, "LOOK")) {
                int left = (name[0] == 'M') != (g_settings.swap_sticks != 0);
                sub[0] = text_glyph_code(left ? TG_LSTICK : TG_RSTICK);
                sub[1] = 0;
            } else if (!strcmp(name, "CONTINUE")) {
                text_glyph_binding(g_settings.bind[PAD_ACTION_CONTINUE], sub, sizeof(sub));
            } else {
                for (int g = 0; g < TEXT_GLYPH_COUNT; g++)
                    if (!strcmp(name, glyph_names[g])) {
                        sub[0] = text_glyph_code(g);
                        sub[1] = 0;
                    }
            }
            if (sub[0]) {
                for (const char *s = sub; *s && o + 1 < n; s++)
                    out[o++] = *s;
                in = close + 1;
                continue;
            }
        }
        out[o++] = *in++;
    }
    out[o] = 0;
}

/* ---- sizes ------------------------------------------------------------------ */

/* A button in a font of line height lh: its picture's height, width, the
 * advance after it and how far below the line's top it starts. */
static void glyph_size(int g, int lh, int *w, int *h, int *adv, int *dy)
{
    int ih = lh * 23 / 20;   /* a little over the line: the letters fill less than it */
    if (ih < 6)
        ih = 6;
    const ArtSprite *r = &menu_text_glyph_rects[g];
    *h = ih;
    *w = (r->w * ih + r->h / 2) / r->h;
    *adv = *w + (lh >= 12 ? 2 : 1);
    *dy = (lh - ih) / 2 - 1;
}

static int font_line(uint32_t font)
{
    if (!font)
        return 16;
    int lh = (int)RD32(font + 0x30u);
    return lh > 0 && lh < 200 ? lh : 16;
}

static int has_glyph(uint32_t s)
{
    for (uint32_t i = 0; i < 4096u; i++) {
        unsigned char ch = g_mem[s + i];
        if (!ch)
            return 0;
        if (glyph_of_code(ch) >= 0)
            return 1;
    }
    return 0;
}

/* 0x00518470: a character's metrics. */
int pun_char_metrics(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)c;
    int g = glyph_of_code((unsigned char)(eax & 0xFFu));
    if (g < 0)
        return 0;
    int w, h, adv, dy;
    glyph_size(g, font_line(RD32(CUR_FONT)), &w, &h, &adv, &dy);
    WR32(ecx, (uint32_t)w);
    WR32(RD32(esp + 4u), (uint32_t)adv);
    *ret = ((uint64_t)(esp + 4u) << 32) | 0u;
    return 1;
}

/* ---- the texture --------------------------------------------------------------- */

static uint32_t glyph_tex;

static uint32_t texture(void)
{
    if (glyph_tex)
        return glyph_tex;
    uLongf n = (uLongf)menu_text_glyph_w * (uLongf)menu_text_glyph_h * 4u;
    uint8_t *px = malloc(n);
    if (!px || uncompress(px, &n, menu_text_glyph_z, menu_text_glyph_z_size) != Z_OK) {
        free(px);
        rt_log("text glyphs: the atlas does not unpack");
        return 0;
    }
    glyph_tex = d3d8_texture_bgra((uint32_t)menu_text_glyph_w, (uint32_t)menu_text_glyph_h, px);
    free(px);
    rt_log("text glyphs: %dx%d texture for the buttons in the game's texts", menu_text_glyph_w, menu_text_glyph_h);
    return glyph_tex;
}

/* 0x0050BEB0 (id, &w, &h): a texture's size. */
int pun_tex_size(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)c; (void)ecx;
    if (RD32(esp + 4u) != TEXT_GLYPH_TEX)
        return 0;
    WR32(RD32(esp + 8u), (uint32_t)menu_text_glyph_w);
    WR32(RD32(esp + 12u), (uint32_t)menu_text_glyph_h);
    *ret = ((uint64_t)(esp + 4u) << 32) | eax;
    return 1;
}

/* 0x00519670 (id, stage, &u scale, &v scale): bind a texture. */
int pun_tex_bind(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)c; (void)ecx; (void)eax;
    if (RD32(esp + 4u) != TEXT_GLYPH_TEX)
        return 0;
    uint32_t stage = RD32(esp + 8u), us = RD32(esp + 12u), vs = RD32(esp + 16u);
    const float one = 1.0f;
    uint32_t onebits;
    memcpy(&onebits, &one, 4);
    if (us)
        WR32(us, onebits);
    if (vs)
        WR32(vs, onebits);
    d3d8_set_texture(stage, texture());
    if (stage < 4u)
        WR32(BOUND_TEX + stage * 4u, 0xFFFFFFFEu);   /* the game binds its next one again */
    *ret = ((uint64_t)(esp + 4u) << 32) | 1u;
    return 1;
}

/* ---- drawing ---------------------------------------------------------------------- */

static int depth;
static uint32_t piece, size_out;

static void draw_piece(Ctx *c, uint32_t x, uint32_t y, const char *s, size_t n, const uint32_t *rest)
{
    if (n > 1023)
        n = 1023;
    memcpy(g_mem + piece, s, n);
    g_mem[piece + n] = 0;
    uint32_t a[6] = { x, y, piece, rest[0], rest[1], rest[2] };
    guest_call(c, F_DRAW_TEXT, 6, a);
}

/* 0x005186B0 (x, y, text, font, a4, a5). */
int pun_draw_text(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx;
    uint32_t x = RD32(esp + 4u), y = RD32(esp + 8u), str = RD32(esp + 12u);
    if (depth || !str)
        return 0;
    char text[1024];
    size_t len = 0;
    while (len < sizeof(text) - 1 && g_mem[str + len]) {
        text[len] = (char)g_mem[str + len];
        len++;
    }
    text[len] = 0;
    char swapped[1024];
    if (menu_text_controller_text(text, swapped, sizeof(swapped))) {
        memcpy(text, swapped, sizeof(text));
        len = strlen(text);
    } else if (!has_glyph(str)) {
        return 0;
    }
    c->r[4] = esp;   /* the guest calls below push under the return address */
    if (!piece) {
        piece = scratch_alloc(1024, 4);
        size_out = scratch_alloc(8, 4);
    }
    const uint32_t rest[3] = { RD32(esp + 16u), RD32(esp + 20u), RD32(esp + 24u) };
    const uint32_t font = rest[0];
    static int logged;
    if (!logged) {
        logged = 1;
        rt_log("text glyphs: a text with buttons (font %u, %08X %08X)", font, rest[1], rest[2]);
    }
    depth = 1;
    uint32_t fa[1] = { font };
    int lh = (int)guest_call(c, F_FONT, 1, fa);
    uint32_t pen = x, cy = y;
    for (size_t at = 0; at <= len;) {
        size_t end = at;
        while (end < len && text[end] != '\n')
            end++;
        /* the line's start: centred with the buttons counted */
        uint32_t lx = x;
        if (x == 0x8000u) {
            memcpy(g_mem + piece, text + at, end - at);
            g_mem[piece + end - at] = 0;
            uint32_t sa[5] = { size_out, size_out + 4u, piece, (uint32_t)(end - at), font };
            guest_call(c, F_TEXT_SIZE, 5, sa);
            lx = (uint32_t)(((int32_t)RD32(SCREEN_W) - (int32_t)RD32(size_out)) / 2);
        }
        pen = lx;
        size_t run = at;
        for (size_t i = at; i <= end; i++) {
            int g = i < end ? glyph_of_code((unsigned char)text[i]) : -1;
            if (i < end && g < 0)
                continue;
            if (i > run) {
                draw_piece(c, pen, cy, text + run, i - run, rest);
                pen = RD32(PEN_X);
            }
            run = i + 1;
            if (g < 0)
                continue;
            int w, h, adv, dy;
            glyph_size(g, lh, &w, &h, &adv, &dy);
            const ArtSprite *r = &menu_text_glyph_rects[g];
            uint32_t sa[14] = { TEXT_GLYPH_TEX, pen, cy + (uint32_t)dy, (uint32_t)w, (uint32_t)h,
                                (uint32_t)r->x, (uint32_t)r->y, (uint32_t)r->w, (uint32_t)r->h, 0, 0,
                                rest[1], rest[2], 0 };
            guest_call(c, F_SPRITE, 14, sa);
            pen += (uint32_t)adv;
        }
        if (end >= len)
            break;
        cy += (uint32_t)lh;
        at = end + 1;
    }
    WR32(PEN_X, pen);
    WR32(PEN_Y, cy);
    depth = 0;
    *ret = ((uint64_t)(esp + 4u) << 32) | eax;
    return 1;
}

/* The port's own menu art (tools/make_menu_art.py draws it at build time): the
 * Vita's button glyphs, a drawing of the Vita for the controls diagram, the
 * pages' icons, markers, and the Oswald font. The menu pages queue sprites and
 * text in the game's 640x480 menu coordinates during a frame; they are drawn
 * over the finished frame when it is presented (shim/src/menu_art.c). */
#ifndef PUN_MENU_ART_H
#define PUN_MENU_ART_H

#include <stdint.h>

enum {
    ART_BTN_CROSS, ART_BTN_CIRCLE, ART_BTN_SQUARE, ART_BTN_TRIANGLE,
    ART_BTN_L, ART_BTN_R, ART_BTN_START, ART_BTN_SELECT,
    ART_BTN_UP, ART_BTN_DOWN, ART_BTN_LEFT, ART_BTN_RIGHT, ART_BTN_DPAD,
    ART_BTN_LSTICK, ART_BTN_RSTICK,
    ART_BTN_REAR_UL, ART_BTN_REAR_UR, ART_BTN_REAR_LL, ART_BTN_REAR_LR,
    ART_BTN_FRONT_TL, ART_BTN_FRONT_TR,
    ART_BTN_LB, ART_BTN_RB, ART_BTN_L3, ART_BTN_R3,
    ART_PLUS, ART_RESTART, ART_ARROW_UP, ART_ARROW_DOWN, ART_SKULL,
    ART_ICON_DISPLAY, ART_ICON_GRAPHICS, ART_ICON_SOUND, ART_ICON_CONTROLLER, ART_ICON_BUTTONS,
    ART_ICON_GENERAL, ART_ICON_RESTART,
    ART_VITA_FRONT, ART_VITA_REAR, ART_WHITE,
    ART_COUNT
};

typedef struct ArtSprite {
    int16_t x, y, w, h;         /* in the atlas (pixels) */
} ArtSprite;

typedef struct ArtGlyph {
    int16_t x, y, w, h, ox, oy, adv;   /* atlas pixels; offsets and advance at the atlas scale */
} ArtGlyph;

typedef struct ArtFont {
    int ascent, line;
    ArtGlyph g[256];            /* Latin-1 */
} ArtFont;

typedef struct ArtPoint {
    const char *name;
    int x, y;                   /* game pixels inside the sprite */
} ArtPoint;

/* generated */
extern const int menu_art_w, menu_art_h, menu_art_scale;
extern const unsigned menu_art_z_size;
extern const unsigned char menu_art_z[];
extern const ArtSprite menu_art_sprites[ART_COUNT];
extern const ArtFont menu_art_font_small, menu_art_font_big;
extern const ArtPoint menu_art_front_points[], menu_art_rear_points[];

enum { ART_FONT_SMALL, ART_FONT_BIG };
enum { ART_LEFT, ART_CENTER, ART_RIGHT };

/* Queue (game thread, menu coordinates). Colors are 0xAARRGGBB. */
void art_sprite(int id, float x, float y, float w, float h, uint32_t argb);
/* A sprite at its own size (game pixels) times scale, top left at x, y. */
void art_sprite_at(int id, float x, float y, float scale, uint32_t argb);
float art_sprite_w(int id);
float art_sprite_h(int id);
void art_rect(float x, float y, float w, float h, uint32_t argb);
/* Latin-1 text; returns its width. size: the font's height multiplier (1 = its own). */
float art_text(int font, float x, float y, float size, int align, uint32_t argb, const char *latin1);
float art_text_width(int font, float size, const char *latin1);
/* Clip the queued draws to a rectangle (0 w: off). */
void art_clip(float x, float y, float w, float h);
/* The game's menu coordinate space (its back buffer: 640x480 unless the
 * game_resolution setting chose a larger layout). */
void art_space(int w, int h);
/* Opacity (0..1) of what is queued from here on (a page fading in). */
void art_fade(float a);
/* Called when the frame is presented (render_gl.c): sends what was queued. */
void menu_art_present(void);
extern int g_menu_art_off;
extern volatile int g_menu_art_uploaded;

/* Backend (render thread): draws a batch. */
typedef struct ArtQuad {
    float x0, y0, x1, y1;       /* menu coordinates */
    uint16_t u0, v0, u1, v1;    /* atlas pixels */
    uint32_t argb;
} ArtQuad;
typedef struct ArtCmd {
    const uint32_t *atlas;      /* RGBA pixels, uploaded once (then NULL) */
    int atlas_w, atlas_h;
    int space_w, space_h;
    const ArtQuad *q;           /* rq_data memory */
    uint32_t n;
    int clip[4];                /* per batch: x, y, w, h in menu coordinates (w 0: none) */
} ArtCmd;
void bk_art(const void *art_cmd);

#endif

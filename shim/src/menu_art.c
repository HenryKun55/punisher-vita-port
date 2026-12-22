/* The port's menu art, queued by the menu pages (game thread) and drawn over the
 * finished frame when it is presented (bk_art in render_backend.c, on the render
 * thread). See menu_art.h; the art itself is made by tools/make_menu_art.py. */
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#if defined(__APPLE__)
#define GL_SILENCE_DEPRECATION
#include <OpenGL/gl.h>
#elif defined(__vita__)
#include <vitaGL.h>
#else
#include <GL/gl.h>
#endif

#include "menu_art.h"
#include "render.h"
#include "render_queue.h"
#include "runtime.h"

#define MAX_QUADS 3072
#define MAX_BATCHES 16

static ArtQuad quads[MAX_QUADS];
static uint32_t n_quads;
static struct {
    uint32_t first;
    int clip[4];
} batches[MAX_BATCHES];
static int n_batches;
static int cur_clip[4];
static int space_w = 640, space_h = 480;

static uint32_t *atlas;          /* decoded once, handed to the render thread once */
static int atlas_state;          /* 0 not decoded, 1 decoded (send), 2 sent, -1 failed */

static void decode_atlas(void)
{
    if (atlas_state)
        return;
    uLongf n = (uLongf)menu_art_w * (uLongf)menu_art_h * 4u;
    atlas = malloc(n);
    if (!atlas || uncompress((Bytef *)atlas, &n, menu_art_z, menu_art_z_size) != Z_OK ||
        n != (uLongf)menu_art_w * (uLongf)menu_art_h * 4u) {
        rt_log("menu art: cannot decode the atlas");
        free(atlas);
        atlas = NULL;
        atlas_state = -1;
        return;
    }
    atlas_state = 1;
    rt_log("menu art: %dx%d atlas (%u KiB compressed)", menu_art_w, menu_art_h, menu_art_z_size / 1024u);
}

void art_space(int w, int h)
{
    if (w > 0 && h > 0) {
        space_w = w;
        space_h = h;
    }
}

static void new_batch(void)
{
    if (n_batches && batches[n_batches - 1].first == n_quads) {
        memcpy(batches[n_batches - 1].clip, cur_clip, sizeof(cur_clip));
        return;
    }
    if (n_batches == MAX_BATCHES)
        return;
    batches[n_batches].first = n_quads;
    memcpy(batches[n_batches].clip, cur_clip, sizeof(cur_clip));
    n_batches++;
}

void art_clip(float x, float y, float w, float h)
{
    cur_clip[0] = (int)x;
    cur_clip[1] = (int)y;
    cur_clip[2] = w > 0.0f ? (int)(w + 0.999f) : 0;
    cur_clip[3] = h > 0.0f ? (int)(h + 0.999f) : 0;
    new_batch();
}

static uint32_t art_alpha = 255u;

void art_fade(float a)
{
    art_alpha = a <= 0.0f ? 0u : a >= 1.0f ? 255u : (uint32_t)(a * 255.0f);
}

static void quad(float x0, float y0, float x1, float y1, int u0, int v0, int u1, int v1, uint32_t argb)
{
    static int registered;
    if (!registered) {
        registered = 1;
        render_add_present_draw(menu_art_present);   /* drawn over the finished frame */
    }
    if (n_quads == MAX_QUADS)
        return;
    if (!n_batches)
        new_batch();
    ArtQuad *q = &quads[n_quads++];
    q->x0 = x0;
    q->y0 = y0;
    q->x1 = x1;
    q->y1 = y1;
    q->u0 = (uint16_t)u0;
    q->v0 = (uint16_t)v0;
    q->u1 = (uint16_t)u1;
    q->v1 = (uint16_t)v1;
    q->argb = art_alpha >= 255u ? argb : (argb & 0x00FFFFFFu) | ((argb >> 24) * art_alpha / 255u) << 24;
}

void art_sprite(int id, float x, float y, float w, float h, uint32_t argb)
{
    if (id < 0 || id >= ART_COUNT)
        return;
    const ArtSprite *s = &menu_art_sprites[id];
    quad(x, y, x + w, y + h, s->x, s->y, s->x + s->w, s->y + s->h, argb);
}

float art_sprite_w(int id) { return id >= 0 && id < ART_COUNT ? (float)menu_art_sprites[id].w / (float)menu_art_scale : 0; }
float art_sprite_h(int id) { return id >= 0 && id < ART_COUNT ? (float)menu_art_sprites[id].h / (float)menu_art_scale : 0; }

void art_sprite_at(int id, float x, float y, float scale, uint32_t argb)
{
    art_sprite(id, x, y, art_sprite_w(id) * scale, art_sprite_h(id) * scale, argb);
}

void art_rect(float x, float y, float w, float h, uint32_t argb)
{
    const ArtSprite *s = &menu_art_sprites[ART_WHITE];
    /* the middle of the white sprite: no filtering at its edges */
    quad(x, y, x + w, y + h, s->x + 1, s->y + 1, s->x + s->w - 1, s->y + s->h - 1, argb);
}

static const ArtFont *font_of(int f) { return f == ART_FONT_BIG ? &menu_art_font_big : &menu_art_font_small; }

float art_text_width(int font, float size, const char *s)
{
    const ArtFont *f = font_of(font);
    float w = 0.0f, k = size / (float)menu_art_scale;
    for (; *s; s++)
        w += (float)f->g[(uint8_t)*s].adv * k;
    return w;
}

float art_text(int font, float x, float y, float size, int align, uint32_t argb, const char *s)
{
    const ArtFont *f = font_of(font);
    float k = size / (float)menu_art_scale, w = art_text_width(font, size, s);
    if (align == ART_CENTER)
        x -= w * 0.5f;
    else if (align == ART_RIGHT)
        x -= w;
    for (; *s; s++) {
        const ArtGlyph *g = &f->g[(uint8_t)*s];
        if (g->w > 0)
            quad(x + (float)g->ox * k, y + (float)g->oy * k, x + (float)(g->ox + g->w) * k,
                 y + (float)(g->oy + g->h) * k, g->x, g->y, g->x + g->w, g->y + g->h, argb);
        x += (float)g->adv * k;
    }
    return w;
}

volatile int g_menu_art_uploaded;   /* set by bk_art once the atlas is a texture */
int g_menu_art_off;   /* QA: "art=0" in the input script draws none */

void menu_art_present(void)
{
    if (!n_quads || g_menu_art_off) {
        n_quads = 0;
        n_batches = 0;
        memset(cur_clip, 0, sizeof(cur_clip));
        return;
    }
    if (atlas_state == 2 && g_menu_art_uploaded && atlas) {
        free(atlas);   /* the GPU has its copy: 2 MiB back (the Vita's heap is tight) */
        atlas = NULL;
    }
    decode_atlas();
    if (atlas_state < 0) {
        n_quads = 0;
        n_batches = 0;
        return;
    }
    for (int b = 0; b < n_batches; b++) {
        uint32_t first = batches[b].first, end = b + 1 < n_batches ? batches[b + 1].first : n_quads;
        if (end <= first)
            continue;
        ArtCmd c;
        memset(&c, 0, sizeof(c));
        if (atlas_state == 1) {
            /* freed once the render thread says it uploaded them */
            c.atlas = atlas;
            atlas_state = 2;
        }
        c.atlas_w = menu_art_w;
        c.atlas_h = menu_art_h;
        c.space_w = space_w;
        c.space_h = space_h;
        c.n = end - first;
        ArtQuad *q = rq_data(c.n * sizeof(ArtQuad));
        memcpy(q, quads + first, c.n * sizeof(ArtQuad));
        c.q = q;
        memcpy(c.clip, batches[b].clip, sizeof(c.clip));
        rq_exec(bk_art, &c, sizeof(c));
    }
    n_quads = 0;
    n_batches = 0;
    memset(cur_clip, 0, sizeof(cur_clip));
}

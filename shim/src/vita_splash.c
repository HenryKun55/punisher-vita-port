/* PS Vita animated boot splash, drawn by the CPU straight into display buffers before
 * vitaGL and the game start (platform_vita.c).
 *
 * The opening (docs/VITA_ART.md), from the pictures in app0:splash/ (960x544 each, made by
 * tools/art/make_variants.py from the user's own art, never in the repo):
 *   0.0 s      app0:sce_sys/pic0.png, the poster: the picture the system shows while the
 *              app loads, so the first frame is that picture, pixel for pixel (no fade, no
 *              black between them); it holds, sharp;
 *   1.2-2.8 s  it goes out of focus (bg.png to bg_blur1.png to bg_blur2.png) and darkens;
 *   2.4-3.4 s  logo.png (RGBA) appears and comes into focus (from logo_blur.png);
 *   3.6-5.2 s  blood.png (RGBA, the skull's red) runs down over the skull: each pixel turns
 *              red when blood_time.png (grey: 0-250, 255 never) is reached;
 *   6.0-6.6 s  everything fades to black, and the game starts (the version and the update
 *              panel of vita_bootui.c go over the black).
 * The times above are the choreography's own; it is played 2.64 times faster (SHOW_US, 2.5 s).
 * Any button skips to the end. Only pic0.png and logo.png are needed: a missing blur stays
 * sharp, no blood.png no blood. The timeline is also in tools/art/make_variants.py, which
 * draws the previews with it: change both together.
 *
 * A frame is made in RAM (the display buffers are write-combined: slow to read) and copied
 * into the back buffer, shown at the next vertical blank: 60 frames a second. The clock is
 * the real one, so a slow frame is skipped, never stretched. */
#if defined(__vita__)
#include "vita_splash.h"
#include "runtime.h"

#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <arm_neon.h>
#include <png.h>
#include <stdlib.h>
#include <string.h>

#define SW 960
#define SH 544
#define FB_SIZE 0x200000u   /* 960 x 544 x 4 rounded up to the CDRAM granularity */

/* The timeline (us), as in tools/art/make_variants.py */
#define BLUR1_0 1200000
#define BLUR1_1 2000000
#define BLUR2_0 2000000
#define BLUR2_1 2800000
#define DARK_0 1200000
#define DARK_1 2800000
#define DARK_TO 0.55f
#define LOGO_IN_0 2400000
#define LOGO_IN_1 3200000
#define FOCUS_0 2400000
#define FOCUS_1 3400000
#define BLOOD_0 3600000
#define BLOOD_1 5200000
#define OUT_0 6000000
#define OUT_1 6600000
#define END_US 6600000   /* the length of the choreography above */
#define SHOW_US 2500000  /* how long it plays: the whole sequence is run faster (any button still skips it) */
#define BLOOD_EDGE 96   /* the blood's edge: full 255 / 96 levels of blood_time behind its front */

#define ANY_BUTTON (SCE_CTRL_SELECT | SCE_CTRL_START | SCE_CTRL_UP | SCE_CTRL_RIGHT | SCE_CTRL_DOWN | SCE_CTRL_LEFT | \
                    SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_TRIANGLE | SCE_CTRL_CIRCLE | SCE_CTRL_CROSS | \
                    SCE_CTRL_SQUARE)

/* A layer: the box of its visible pixels, premultiplied RGBA (and for the blood, its times). */
typedef struct {
    uint32_t *px, *px2;   /* px2: the second picture in the same box (the blurred logo) */
    uint8_t *time;
    int x, y, w, h;
} Layer;

static void *load_png(const char *path, int gray)
{
    png_image img;
    memset(&img, 0, sizeof(img));
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_file(&img, path))
        return NULL;
    void *px = NULL;
    const int bpp = gray ? 1 : 4;
    if (img.width == SW && img.height == SH && (px = malloc((size_t)SW * SH * bpp)) != NULL) {
        img.format = gray ? PNG_FORMAT_GRAY : PNG_FORMAT_RGBA;
        if (!png_image_finish_read(&img, NULL, px, SW * bpp, NULL)) {
            free(px);
            px = NULL;
        }
    } else if (img.width != SW || img.height != SH) {
        rt_log("splash: %s is not 960x544", path);
    }
    png_image_free(&img);
    return px;
}

static void grow_box(const uint32_t *full, int *x0, int *y0, int *x1, int *y1)
{
    for (int y = 0; y < SH; y++)
        for (int x = 0; x < SW; x++)
            if (full[y * SW + x] >> 24) {
                if (x < *x0) *x0 = x;
                if (x > *x1) *x1 = x;
                if (y < *y0) *y0 = y;
                if (y > *y1) *y1 = y;
            }
}

/* The box of full, premultiplied. */
static uint32_t *crop_pm(const uint32_t *full, const Layer *l)
{
    uint32_t *out = malloc((size_t)l->w * l->h * 4);
    if (!out)
        return NULL;
    for (int y = 0; y < l->h; y++)
        for (int x = 0; x < l->w; x++) {
            uint32_t p = full[(y + l->y) * SW + x + l->x], a = p >> 24;
            uint32_t r = (p & 0xFF) * a / 255, g = (p >> 8 & 0xFF) * a / 255, b = (p >> 16 & 0xFF) * a / 255;
            out[y * l->w + x] = a << 24 | b << 16 | g << 8 | r;
        }
    return out;
}

/* A layer from one or two full-screen pictures (the second may be NULL: the first again). */
static int layer_make(Layer *l, const uint32_t *a, const uint32_t *b)
{
    int x0 = SW, y0 = SH, x1 = -1, y1 = -1;
    grow_box(a, &x0, &y0, &x1, &y1);
    if (b)
        grow_box(b, &x0, &y0, &x1, &y1);
    if (x1 < 0)
        return 0;
    l->x = x0, l->y = y0, l->w = x1 - x0 + 1, l->h = y1 - y0 + 1;
    if (!(l->px = crop_pm(a, l)))
        return 0;
    l->px2 = b ? crop_pm(b, l) : NULL;
    return !b || l->px2;
}

static void layer_free(Layer *l)
{
    free(l->px);
    free(l->px2);
    free(l->time);
    memset(l, 0, sizeof(*l));
}

/* p times f/256 (f 0-256), the four bytes at once in two halves */
static inline uint32_t scale_px(uint32_t p, uint32_t f)
{
    uint32_t rb = ((p & 0x00FF00FFu) * f >> 8) & 0x00FF00FFu;
    uint32_t ga = (((p >> 8) & 0x00FF00FFu) * f) & 0xFF00FF00u;
    return rb | ga;
}

/* premultiplied p over the opaque d, each channel held at 255 */
static inline uint32_t over(uint32_t p, uint32_t d)
{
    uint32_t a = p >> 24;
    d = scale_px(d, 256 - a - (a >> 7));
    uint32_t r = (p & 0xFF) + (d & 0xFF), g = (p >> 8 & 0xFF) + (d >> 8 & 0xFF), b = (p >> 16 & 0xFF) + (d >> 16 & 0xFF);
    return 0xFF000000u | (b > 255 ? 255 : b) << 16 | (g > 255 ? 255 : g) << 8 | (r > 255 ? 255 : r);
}

static float ramp(int64_t t, int64_t from, int64_t to)
{
    return t <= from ? 0.0f : t >= to ? 1.0f : (float)(t - from) / (float)(to - from);
}

static float ease(float x, int power)
{
    float r = 1.0f - x;
    return power == 3 ? 1.0f - r * r * r : 1.0f - r * r;
}

static uint32_t weight(float f)
{
    return f <= 0.0f ? 0 : f >= 1.0f ? 256 : (uint32_t)(f * 256.0f + 0.5f);
}

typedef struct {
    const uint32_t *bg, *blur1, *blur2;
    Layer logo, blood;
} Splash;

/* ---- the pixel loops, NEON: 4 to 8 pixels at a time (the scalar ones finish a row) ---- */

/* out = (a * fa + b * fb) / 256 per byte, alpha 255; fa + fb <= 256 (b may be NULL) */
static void mix_rows(uint32_t *out, const uint32_t *a, const uint32_t *b, uint32_t fa, uint32_t fb, int n)
{
    const uint32x4_t opaque = vdupq_n_u32(0xFF000000u);
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        uint8x16_t va = vld1q_u8((const uint8_t *)(a + i));
        uint16x8_t lo = vmulq_n_u16(vmovl_u8(vget_low_u8(va)), (uint16_t)fa);
        uint16x8_t hi = vmulq_n_u16(vmovl_u8(vget_high_u8(va)), (uint16_t)fa);
        if (b) {
            uint8x16_t vb = vld1q_u8((const uint8_t *)(b + i));
            lo = vmlaq_n_u16(lo, vmovl_u8(vget_low_u8(vb)), (uint16_t)fb);
            hi = vmlaq_n_u16(hi, vmovl_u8(vget_high_u8(vb)), (uint16_t)fb);
        }
        uint8x16_t r = vcombine_u8(vshrn_n_u16(lo, 8), vshrn_n_u16(hi, 8));
        vst1q_u32(out + i, vorrq_u32(vreinterpretq_u32_u8(r), opaque));
    }
    for (; i < n; i++)
        out[i] = (scale_px(a[i], fa) + (b ? scale_px(b[i], fb) : 0)) | 0xFF000000u;
}

/* premultiplied p (8 pixels, its four channels apart) over the opaque d, stored at o */
static inline void over8(uint32_t *o, uint16x8_t pr, uint16x8_t pg, uint16x8_t pb, uint16x8_t pa)
{
    uint8x8x4_t d = vld4_u8((const uint8_t *)o);
    /* 256 - a - a / 128: 256 for a clear pixel, 0 for an opaque one */
    uint16x8_t inv = vsubq_u16(vsubq_u16(vdupq_n_u16(256), pa), vshrq_n_u16(pa, 7));
    uint8x8x4_t r;
    r.val[0] = vqmovn_u16(vaddq_u16(pr, vshrq_n_u16(vmulq_u16(vmovl_u8(d.val[0]), inv), 8)));
    r.val[1] = vqmovn_u16(vaddq_u16(pg, vshrq_n_u16(vmulq_u16(vmovl_u8(d.val[1]), inv), 8)));
    r.val[2] = vqmovn_u16(vaddq_u16(pb, vshrq_n_u16(vmulq_u16(vmovl_u8(d.val[2]), inv), 8)));
    r.val[3] = vdup_n_u8(255);
    vst4_u8((uint8_t *)o, r);
}

/* row of the logo: (sharp * ws + blurred * wb) / 256 over o */
static void logo_row(uint32_t *o, const uint32_t *ps, const uint32_t *pbl, uint32_t ws, uint32_t wb, int n)
{
    int x = 0;
    for (; x + 8 <= n; x += 8) {
        uint8x8x4_t s = vld4_u8((const uint8_t *)(ps + x));
        uint16x8_t c[4];
        for (int k = 0; k < 4; k++)
            c[k] = vmulq_n_u16(vmovl_u8(s.val[k]), (uint16_t)ws);
        if (wb) {
            uint8x8x4_t bl = vld4_u8((const uint8_t *)(pbl + x));
            for (int k = 0; k < 4; k++)
                c[k] = vmlaq_n_u16(c[k], vmovl_u8(bl.val[k]), (uint16_t)wb);
        }
        uint16x8_t pa = vshrq_n_u16(c[3], 8);
        if (vget_lane_u64(vreinterpret_u64_u8(vmovn_u16(pa)), 0) == 0)
            continue;   /* all clear */
        over8(o + x, vshrq_n_u16(c[0], 8), vshrq_n_u16(c[1], 8), vshrq_n_u16(c[2], 8), pa);
    }
    for (; x < n; x++) {
        uint32_t p = scale_px(ps[x], ws) + (wb ? scale_px(pbl[x], wb) : 0);
        if (p >> 24)
            o[x] = over(p, o[x]);
    }
}

/* row of the blood: coverage = (level - time) * BLOOD_EDGE, levelq = level * BLOOD_EDGE */
static void blood_row(uint32_t *o, const uint32_t *pp, const uint8_t *tm, int16_t levelq, int n)
{
    int x = 0;
    const int16x8_t lq = vdupq_n_s16(levelq);
    for (; x + 8 <= n; x += 8) {
        uint8x8_t t = vld1_u8(tm + x);
        int16x8_t c = vsubq_s16(lq, vreinterpretq_s16_u16(vmulq_n_u16(vmovl_u8(t), BLOOD_EDGE)));
        uint8x8_t cov = vbic_u8(vqmovun_s16(c), vceq_u8(t, vdup_n_u8(255)));   /* 255: never */
        if (vget_lane_u64(vreinterpret_u64_u8(cov), 0) == 0)
            continue;
        uint16x8_t w = vaddw_u8(vmovl_u8(cov), vshr_n_u8(cov, 7));   /* 0-256 */
        uint8x8x4_t s = vld4_u8((const uint8_t *)(pp + x));
        over8(o + x, vshrq_n_u16(vmulq_u16(vmovl_u8(s.val[0]), w), 8), vshrq_n_u16(vmulq_u16(vmovl_u8(s.val[1]), w), 8),
              vshrq_n_u16(vmulq_u16(vmovl_u8(s.val[2]), w), 8), vshrq_n_u16(vmulq_u16(vmovl_u8(s.val[3]), w), 8));
    }
    for (; x < n; x++) {
        if (tm[x] == 255)
            continue;
        int32_t cov = levelq - (int32_t)tm[x] * BLOOD_EDGE;
        if (cov <= 0)
            continue;
        uint32_t p = cov >= 255 ? pp[x] : scale_px(pp[x], (uint32_t)cov + 1);
        if (p >> 24)
            o[x] = over(p, o[x]);
    }
}

static void frame_at(uint32_t *out, const Splash *s, int64_t t)
{
    /* the poster: two of its focus levels mixed, darkened */
    const float b1 = ramp(t, BLUR1_0, BLUR1_1), b2 = ramp(t, BLUR2_0, BLUR2_1);
    const float bright = 1.0f - (1.0f - DARK_TO) * ramp(t, DARK_0, DARK_1);
    const uint32_t *pa = b2 > 0.0f ? s->blur1 : s->bg, *pb = b2 > 0.0f ? s->blur2 : s->blur1;
    const float w = b2 > 0.0f ? b2 : b1;
    const uint32_t wall = weight(bright);
    uint32_t fb = weight(w * bright);
    if (fb > wall)
        fb = wall;
    const uint32_t fa = wall - fb;
    if (fa == 256)
        memcpy(out, pa, (size_t)SW * SH * 4);
    else if (fb == 0 || pa == pb)
        mix_rows(out, pa, NULL, wall, 0, SW * SH);
    else
        mix_rows(out, pa, pb, fa, fb, SW * SH);

    /* the logo, coming into focus */
    const float k = ease(ramp(t, LOGO_IN_0, LOGO_IN_1), 3), focus = ease(ramp(t, FOCUS_0, FOCUS_1), 3);
    const Layer *l = &s->logo;
    if (k > 0.0f) {
        /* the two weights add up to the opacity, never past 256 (a byte would spill over) */
        const uint32_t wk = weight(k), ws = weight(focus * k) > wk ? wk : weight(focus * k);
        const uint32_t wb = l->px2 ? wk - ws : 0, wsharp = l->px2 ? ws : wk;
        for (int y = 0; y < l->h; y++)
            logo_row(out + (y + l->y) * SW + l->x, l->px + y * l->w, l->px2 ? l->px2 + y * l->w : NULL, wsharp, wb, l->w);
    }

    /* the blood, down the skull */
    const Layer *b = &s->blood;
    if (b->px && t >= BLOOD_0) {
        const int16_t levelq = (int16_t)(ramp(t, BLOOD_0, BLOOD_1) * 255.0f * BLOOD_EDGE);
        for (int y = 0; y < b->h; y++)
            blood_row(out + (y + b->y) * SW + b->x, b->px + y * b->w, b->time + (y + b->y) * SW + b->x, levelq, b->w);
    }

    /* the fade to black */
    const uint32_t keep = weight(1.0f - ramp(t, OUT_0, OUT_1));
    if (keep < 256)
        mix_rows(out, out, NULL, keep, 0, SW * SH);
}

static void show(void *base)
{
    SceDisplayFrameBuf dfb;
    memset(&dfb, 0, sizeof(dfb));
    dfb.size = sizeof(dfb);
    dfb.base = base;
    dfb.pitch = SW;
    dfb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    dfb.width = SW;
    dfb.height = SH;
    sceDisplaySetFrameBuf(&dfb, SCE_DISPLAY_SETBUF_NEXTFRAME);
}

int vita_splash_run(uint32_t *framebuffer)
{
    uint32_t *bg = NULL, *blur1 = NULL, *blur2 = NULL, *logo = NULL, *logo_blur = NULL, *blood = NULL, *work = NULL;
    uint8_t *time = NULL;
    Splash s;
    SceUID block = -1;
    void *second = NULL;
    int played = 0;
    memset(&s, 0, sizeof(s));

    if (!framebuffer)
        return 0;
    const SceInt64 load0 = sceKernelGetProcessTimeWide();
    /* no logo: no opening (the still pic0.png is shown instead, platform_vita.c) */
    if (!(logo = load_png("app0:splash/logo.png", 0)))
        return 0;
    if (!(bg = load_png("app0:sce_sys/pic0.png", 0))) {
        rt_log("splash: app0:sce_sys/pic0.png not usable");
        goto out;
    }
    blur1 = load_png("app0:splash/bg_blur1.png", 0);
    blur2 = load_png("app0:splash/bg_blur2.png", 0);
    logo_blur = load_png("app0:splash/logo_blur.png", 0);
    blood = load_png("app0:splash/blood.png", 0);
    time = blood ? load_png("app0:splash/blood_time.png", 1) : NULL;
    if (!layer_make(&s.logo, logo, logo_blur)) {
        rt_log("splash: app0:splash/logo.png is empty");
        goto out;
    }
    if (blood && time && layer_make(&s.blood, blood, NULL)) {
        s.blood.time = time;   /* full screen, indexed by screen position */
        time = NULL;
    } else {
        layer_free(&s.blood);
    }
    free(logo);
    free(logo_blur);
    free(blood);
    logo = logo_blur = blood = NULL;
    s.bg = bg;
    s.blur1 = blur1 ? blur1 : bg;
    s.blur2 = blur2 ? blur2 : s.blur1;

    block = sceKernelAllocMemBlock("pun_splash_fb", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, FB_SIZE, NULL);
    if (block < 0 || sceKernelGetMemBlockBase(block, &second) < 0 || !(work = malloc((size_t)SW * SH * 4))) {
        rt_log("splash: no memory for the frames");
        goto out;
    }
    const int load_ms = (int)((sceKernelGetProcessTimeWide() - load0) / 1000);

    uint32_t *buf[2] = {framebuffer, second};
    int back = 1, frames = 0, skipped = 0, slow = 0;
    const SceInt64 start = sceKernelGetProcessTimeWide();
    SceInt64 worst = 0;
    SceCtrlData pad;
    memset(&pad, 0, sizeof(pad));
    sceCtrlPeekBufferPositive(0, &pad, 1);
    unsigned held = pad.buttons & ANY_BUTTON;   /* a button still down from the LiveArea does not skip */
    for (;;) {
        SceInt64 t = sceKernelGetProcessTimeWide() - start;
        sceCtrlPeekBufferPositive(0, &pad, 1);
        unsigned now = pad.buttons & ANY_BUTTON;
        if (now & ~held) {
            skipped = 1;
            break;
        }
        held = now;
        if (t >= SHOW_US)
            break;
        t = t * END_US / SHOW_US;
        SceInt64 t0 = sceKernelGetProcessTimeWide();
        frame_at(work, &s, t);
        memcpy(buf[back], work, (size_t)SW * SH * 4);
        SceInt64 spent = sceKernelGetProcessTimeWide() - t0;
        if (spent > worst)
            worst = spent;
        if (spent > 16000)
            slow++;
        show(buf[back]);
        sceDisplayWaitVblankStart();
        back ^= 1;
        frames++;
    }
    /* the end: black, in the boot picture's buffer, which stays */
    memset(framebuffer, 0, (size_t)SW * SH * 4);
    show(framebuffer);
    sceDisplayWaitVblankStart();
    sceDisplayWaitVblankStart();   /* the other buffer is off screen from here */
    rt_log("splash: %d frames in %lld ms, %d over 16 ms (worst %lld us), loaded in %d ms%s%s", frames,
           (long long)((sceKernelGetProcessTimeWide() - start) / 1000), slow, (long long)worst, load_ms,
           s.blood.px ? "" : ", no blood", skipped ? ", skipped" : "");
    played = 1;
out:
    if (block >= 0)
        sceKernelFreeMemBlock(block);
    free(work);
    free(bg);
    free(blur1);
    free(blur2);
    free(logo);
    free(logo_blur);
    free(blood);
    free(time);
    layer_free(&s.logo);
    layer_free(&s.blood);
    return played;
}

#endif

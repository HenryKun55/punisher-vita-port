/* Renderer front end for the DirectDraw / Direct3D 7 shims: keeps the D3D state,
 * batches and packs vertices, uploads textures, and sends GL work to the backend
 * (render_backend.c, on the render thread when it runs). */
#include "platform.h"
#include "bench.h"
#include "tick_test.h"
#include "overlay.h"
#include "settings.h"
#include "post_aa.h"
#include "texture_files.h"
#include "render.h"

#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#if defined(__APPLE__)
#define GL_SILENCE_DEPRECATION
#include <OpenGL/gl.h>
#elif defined(__vita__)
#include <vitaGL.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#else
#include <GL/gl.h>
#endif
/* Every gl* call below goes through the render thread's recorder. */
#include "render_queue.h"
#include "rprof.h"
#include "render_backend.h"

RenderState g_rs;
uint32_t g_rs_serial;
uint32_t g_rs_parts;
uint32_t g_light_serial;
uint32_t g_frame_serial;
static uint32_t perf_gpu_draws;   /* draws actually submitted to GL this frame */
static void perf_frame_begin_swap(void);
static void perf_swap(void);

extern uint64_t win32_perf_counter(void);   /* microseconds */

/* Timestamps for the per-section draw counters (DS/DT/DP/DG/DO on the overlay).
 * Each is a system call on the Vita and a draw takes several: off unless
 * PUN_FINE_TIMING=1 (desktop) or fine_timing=1 in punisher.cfg (Vita). */
static int fine_timing = -1;

static uint64_t fine_now(void)
{
    if (fine_timing < 0) {
        const char *e = getenv("PUN_FINE_TIMING");
        fine_timing = e && e[0] == '1';
#if defined(__vita__)
        FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
        if (f) {
            char buf[128];
            while (fgets(buf, sizeof(buf), f))
                if (strncmp(buf, "fine_timing=", 12) == 0)
                    fine_timing = buf[12] == '1';
            fclose(f);
        }
#endif
    }
    return fine_timing ? win32_perf_counter() : 0u;
}

/* Same for the draw front end: never on the render thread (the pack thread), whose
 * clock queries would change the game's (PUN_FAKE_CLOCK advances per query). */
static uint64_t fine_now_fe(void)
{
    return g_pack_thread ? 0u : fine_now();
}

/* Per-frame render counters, averaged over one second and shown by the overlay
 * (see perf_overlay_draw for the on-screen labels). */
enum {
    PC_STATE_US,    /* apply_states + apply_stages + apply_transforms, texture uploads excluded */
    PC_TEX_US,      /* texture conversion + glTexImage2D */
    PC_PACK_US,     /* copying vertices into the per-attribute arrays */
    PC_GL_US,       /* inside glDrawElements/glDrawArrays (vitaGL: shaders, uniforms, vertex copies) */
    PC_2D_US,       /* 2D surface blits to the render target (outside D) */
    PC_TEX_N,       /* textures uploaded */
    PC_TEX_SKIP,    /* dirty textures whose pixels turned out unchanged (upload skipped) */
    PC_TEX_BYTES,   /* RGBA bytes uploaded */
    PC_VERTS,       /* vertices sent to GL */
    PC_INDICES,     /* indices sent to GL (0 for glDrawArrays) */
    PC_2D_N,        /* 2D blits */
    PC_2D_BYTES,    /* RGBA bytes converted for 2D blits */
    PC_READBACK_N,  /* render target read backs (glReadPixels) */
    PC_COUNT
};
static uint64_t pc_frame[PC_COUNT];

static int diag_mode;

/* ---- pack thread (render.h) -------------------------------------------------
 * The draw front end below (batching, packing, near-plane clipping) runs on the
 * game thread, or with g_pack_thread on the render thread only. There it never
 * reads g_rs: the game thread sends a snapshot of the state (PkState) whenever
 * a draw needs a different one, and the front end reads it through the cur_*
 * accessors. */
int g_pack_thread;

/* What the vertex layout of a draw depends on besides its vertex format. */
typedef struct LayoutIn {
    int stages;                       /* active_stages() */
    uint32_t tci[MAX_STAGES];         /* texture coordinate index of each stage */
    uint32_t fog, fogtable, fogvertex;
} LayoutIn;

typedef struct PkState {
    uint32_t serial;                  /* g_rs_serial when taken */
    LayoutIn li;
    DrawCmd d;                        /* the render state part (from zenable on) */
} PkState;

/* Render thread (pack thread on). */
static PkState rs_cur;                /* state of the draws being executed */
static int rs_cur_used;               /* a draw went to GL with rs_cur */
static int rs_diag, rs_trace;         /* of the draw being executed */
static uint32_t rs_frame;             /* frames ended so far */
static uint64_t rs_pc[PC_COUNT];      /* counters of the frame being executed */
static uint32_t rs_gpu_draws;
static uint64_t rs_total_draws, rs_total_verts;   /* since the start (the 300-frame report) */
/* Published at the end of each executed frame, collected by the game thread. */
static _Atomic uint32_t rs_pub_gpu_draws, rs_pub_verts, rs_pub_indices, rs_pub_pack_us;

static int batch_enabled = -1;      /* PUN_BATCH=0: no draw batching */

/* Game thread (pack thread on). */
static int pk_pending;                /* draws recorded since the last flush command */
static int pk_snap_valid;             /* the render thread has the state for g_rs_serial */
static uint32_t pk_snap_serial;

static int cur_diag(void)
{
    return g_pack_thread ? rs_diag : diag_mode;
}

static int cur_trace(void)
{
    return g_pack_thread ? rs_trace : g_trace_next_frame == 2;
}

static uint32_t cur_serial(void)
{
    return g_pack_thread ? rs_cur.serial : g_rs_serial;
}

/* Per-frame counters the front end adds to (the render thread has its own). */
#define PCR (g_pack_thread ? rs_pc : pc_frame)

/* The sampling profiler's section markers belong to the game thread: the front
 * end only sets them when it runs there. */
#if defined(PUN_PROFILE)
#define PROF_RS(id)                                                     \
    const uint32_t prof_hprev = g_pack_thread ? rt_prof_render : rt_prof_cur; \
    if (!g_pack_thread)                                                 \
        rt_prof_cur = (id);                                             \
    else                                                                \
        rt_prof_render = (id)
#define PROF_RS_END                      \
    do {                                 \
        if (!g_pack_thread)              \
            rt_prof_cur = prof_hprev;    \
        else                             \
            rt_prof_render = prof_hprev; \
    } while (0)
#else
#define PROF_RS(id) ((void)0)
#define PROF_RS_END ((void)0)
#endif

int render_diag_mode(void)
{
    return diag_mode;
}

void render_pk_draw_begin(int diag, int trace)
{
    rs_diag = diag;
    rs_trace = trace;
}

/* 4x4 matrix product (as the backend computes it), for the near-plane tests and traces. */
static void mat_mul(const float *a, const float *b, float *out)
{
    float r[16];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            r[i * 4 + j] = a[i * 4 + 0] * b[0 * 4 + j] + a[i * 4 + 1] * b[1 * 4 + j] +
                           a[i * 4 + 2] * b[2 * 4 + j] + a[i * 4 + 3] * b[3 * 4 + j];
    memcpy(out, r, sizeof(r));
}

static int rt_w = 640, rt_h = 480;       /* game resolution */
static Surface *rtt_cur;                 /* render target texture, NULL: the back buffer */
static int fb_w = 640, fb_h = 480;       /* drawable size in pixels */
static int vp_x, vp_y, vp_w = 640, vp_h = 480;   /* game image inside the drawable (aspect kept) */

/* Output framing: 1 = stretch to fill the display, 0 = keep 4:3 with black bars.
 * PUN_ASPECT=fill|keep on desktop, "aspect=fill|keep" in ux0:data/punisher/punisher.cfg on the Vita. */
static int aspect_fill = -1;

/* Culling override for diagnosis: 0 normal, 1 off, 2 flipped (cull=off|flip). */
static int cull_override;
/* Live diagnostic mode (Vita: L+R+SELECT cycles it), shown on the overlay; diag_mode
 * is declared above, the modes in render_backend.h. */
static const char *const diag_names[DIAG_COUNT] = { "NORMAL", "NO BATCH", "NO CULL", "FLIP ZREMAP",
                                                     "NO 2D VERTS", "NO 3D VERTS", "DEPTH LEQUAL", "NO COMPACT",
                                                     "USEPROGRAM", "ZERO UV", "LEVEL0",
                                                     "NO NEARCLIP", "NO VB CACHE", "VBO", "NO BLENDED",
                                                     "NO FOG", "NO TEXTURE", "NO ALPHATEST", "NO LIGHTING" };
int render_diag_no_vb_cache(void)
{
    return diag_mode == DIAG_NO_VB_CACHE;
}

int render_diag_no_compact(void)
{
    return cur_diag() == DIAG_NO_COMPACT;
}

int render_pk_no_compact(void)
{
    return diag_mode == DIAG_NO_COMPACT;
}

void render_diag_set(int mode)
{
    if (mode < 0 || mode >= DIAG_COUNT)
        return;
    diag_mode = mode;
    g_tex_epoch++;
    rt_log("diagnostic mode %d: %s", diag_mode, diag_names[diag_mode]);
}

/* A screenshot named `name` of the next presented frame (QA scripts). Desktop:
 * <name>.bmp in the current directory. Vita: ux0:data/punisher/shot_now.txt holds the
 * name while the frame is on screen, for a capture of the Vita3K window
 * (tools/qa_vita3k.sh): Vita3K does not read rendered frames back. */
static char shot_request[512];

void render_shot_request(const char *name)
{
    snprintf(shot_request, sizeof(shot_request), "%s", name);
}

void render_diag_cycle(void)
{
    diag_mode = (diag_mode + 1) % DIAG_COUNT;
    g_tex_epoch++;
    rt_log("diagnostic mode %d: %s", diag_mode, diag_names[diag_mode]);
}
/* 1: remap D3D clip z [0,w] to GL [-w,w] (desktop GL). zremap=0 in punisher.cfg disables it.
 * GXM clips z to [0,w] like D3D, so on the Vita the remap would clip away the
 * near half of the depth range: clip z stays in D3D form there and the depth
 * range is widened instead (see d3d_depth_range). */
#if defined(__vita__)
static int z_remap = 0;
#else
static int z_remap = 1;
#endif

static void load_aspect_setting(void)
{
    const char *v = getenv("PUN_ASPECT");
    const char *cv = getenv("PUN_CULL");
#if defined(__vita__)
    aspect_fill = 1;
    static char line[128], cline[128];
    FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
    if (f) {
        char buf[128];
        while (fgets(buf, sizeof(buf), f)) {
            if (strncmp(buf, "aspect=", 7) == 0) {
                memcpy(line, buf, sizeof(line));
                v = line + 7;
            } else if (strncmp(buf, "zremap=", 7) == 0) {
                z_remap = buf[7] != '0';
                rt_log("zremap=%d", z_remap);
            } else if (strncmp(buf, "cull=", 5) == 0) {
                memcpy(cline, buf, sizeof(cline));
                cv = cline + 5;
            }
        }
        fclose(f);
    }
#else
    aspect_fill = 0;
#endif
    if (v)
        aspect_fill = strncmp(v, "fill", 4) == 0;
    if (cv)
        cull_override = strncmp(cv, "off", 3) == 0 ? 1 : strncmp(cv, "flip", 4) == 0 ? 2 : 0;
    if (cull_override)
        rt_log("culling override: %s", cull_override == 1 ? "off" : "flipped");
}

static void update_letterbox(void)
{
    if (aspect_fill < 0)
        load_aspect_setting();
    platform_get_drawable_size(&fb_w, &fb_h);
    if (aspect_fill) {
        vp_w = fb_w;
        vp_h = fb_h;
    } else if ((int64_t)fb_w * rt_h > (int64_t)fb_h * rt_w) {
        vp_h = fb_h;
        vp_w = (int)((int64_t)fb_h * rt_w / rt_h);
    } else {
        vp_w = fb_w;
        vp_h = (int)((int64_t)fb_w * rt_h / rt_w);
    }
    vp_x = (fb_w - vp_w) / 2;
    vp_y = (fb_h - vp_h) / 2;
}

/* The backend's copy of the settings above (and fine timing), sent when they change. */
static FrameParams params_sent;
static int params_sent_valid;

static void send_params(void)
{
    FrameParams f = { rt_w, rt_h, fb_w, fb_h, vp_x, vp_y, vp_w, vp_h, diag_mode, cull_override, z_remap,
                      fine_timing > 0 && !rq_on };
    const int *a = (const int *)(const void *)&f, *b = (const int *)(const void *)&params_sent;
    int diff = !params_sent_valid;
    for (size_t i = 0; i < sizeof(f) / sizeof(int); i++)
        diff |= a[i] != b[i];
    if (!diff)
        return;
    params_sent = f;
    params_sent_valid = 1;
    rq_exec(bk_params, &f, sizeof(f));
}

/* Paint the area outside the game image black. */
static void draw_bars(void)
{
    if (vp_w == fb_w && vp_h == fb_h)
        return;
    send_params();
    rq_exec(bk_bars, NULL, 0);
}

/* ---- present draws ---------------------------------------------------------
 * Draws over the finished frame on the screen: the bars outside the game image,
 * the F10 settings overlay (ui_cmd), the draws registered with
 * render_add_present_draw and, on the Vita, the perf overlay. On the Vita they
 * run where the screen's GXM scene still holds the frame (see screen_rebound),
 * so they must only queue backend commands and set every state they use,
 * viewport included (the backend's vp is the game image: B.vp_x/y/w/h). */
#define MAX_PRESENT_DRAWS 8
static void (*present_draws[MAX_PRESENT_DRAWS])(void);
static int n_present_draws;

void render_add_present_draw(void (*draw)(void))
{
    for (int i = 0; i < n_present_draws; i++)
        if (present_draws[i] == draw)
            return;
    if (n_present_draws < MAX_PRESENT_DRAWS)
        present_draws[n_present_draws++] = draw;
    else
        rt_log("render: more than %d present draws", MAX_PRESENT_DRAWS);
}

static void ui_cmd(const void *unused);
#if defined(__vita__)
static void perf_overlay_draw(void);
#endif

static void screen_end_draws(void)
{
    draw_bars();
    for (int i = 0; i < n_present_draws; i++)
        present_draws[i]();
    rq_exec(ui_cmd, NULL, 0);
#if defined(__vita__)
    if (render_overlay_enabled())
        perf_overlay_draw();
#endif
}

static GLuint white_tex;
static GLuint blit_tex;
static uint32_t *conv_buf;
static size_t conv_cap;

/* Scratch for converted pixels; while recording, memory of the frame (uploaded
 * from there without another copy: q_glTexImage2D_owned). */
static uint32_t *conv(size_t n)
{
    if (rq_on)
        return rq_data(n * 4u);
    if (n > conv_cap) {
        conv_cap = n;
        conv_buf = realloc(conv_buf, n * 4u);
    }
    return conv_buf;
}

#if defined(__vita__) && defined(PUN_PROFILE)
/* Phase markers inside a private vitaGL built with PROF_HOOKS=1 (absent otherwise). */
extern volatile uint32_t *vgl_prof_slot __attribute__((weak));
extern uint32_t vgl_prof_base __attribute__((weak));
#endif

#if defined(__vita__) && defined(PUN_PROFILE)
/* vitaGL's phase markers while it runs on the render thread (not sampled): they
 * must not land in the game thread's rt_prof_cur. */
#define render_thread_prof rt_prof_render
#endif

/* The pack thread is on with the render thread unless pack_thread=0 (punisher.cfg) or
 * PUN_PACK_THREAD=0: the D3D8 front end records its draws (render_pk_prepare)
 * and the render thread decodes and packs them. */
static int want_pack_thread(void)
{
    int on = 1;
    const char *e = getenv("PUN_PACK_THREAD");
    if (e)
        on = e[0] != '0';
#if defined(__vita__)
    FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
    if (f) {
        char buf[128];
        while (fgets(buf, sizeof(buf), f))
            if (strncmp(buf, "pack_thread=", 12) == 0)
                on = buf[12] != '0';
        fclose(f);
    }
#endif
    return on;
}

#if defined(__vita__)
static int arena_ready(void);
#endif

void render_init(int w, int h)
{
    render_flush();
    rq_start();
    static int pack_decided;
    if (!pack_decided) {
        pack_decided = 1;
        g_pack_thread = rq_on && want_pack_thread();
        rt_log("pack thread: %s", g_pack_thread ? "on" : "off");
        const char *e = getenv("PUN_BATCH");
        batch_enabled = !(e && e[0] == '0');
#if defined(__vita__)
        /* The render thread only rotates the arena: its GPU memory and buffer
         * names come from here. */
        if (g_pack_thread)
            arena_ready();
#endif
    }
    pk_snap_valid = 0;
#if defined(__vita__) && defined(PUN_PROFILE)
    if (&vgl_prof_slot && &vgl_prof_base) {
        vgl_prof_base = PROF_H_VGL;
        vgl_prof_slot = rq_on ? &render_thread_prof : &rt_prof_cur;
    }
#endif
    rt_w = w;
    rt_h = h;
    update_letterbox();
    if (!white_tex) {
        uint32_t white = 0xFFFFFFFFu;
        glGenTextures(1, &white_tex);
        glBindTexture(GL_TEXTURE_2D, white_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glGenTextures(1, &blit_tex);
    }
    /* D3D defaults. */
    memset(&g_rs, 0, sizeof(g_rs));
    g_rs_serial++;
    g_light_serial++;
    g_rs.rs[7] = 1;          /* ZENABLE */
    g_rs.rs[14] = 1;         /* ZWRITEENABLE */
    g_rs.rs[19] = 2;         /* SRCBLEND ONE */
    g_rs.rs[20] = 1;         /* DESTBLEND ZERO */
    g_rs.rs[22] = 3;         /* CULLMODE CCW */
    g_rs.rs[23] = 4;         /* ZFUNC LESSEQUAL */
    g_rs.rs[25] = 8;         /* ALPHAFUNC ALWAYS */
    g_rs.rs[137] = 1;        /* LIGHTING */
    g_rs.rs[141] = 1;        /* COLORVERTEX */
    g_rs.rs[145] = 1;        /* DIFFUSEMATERIALSOURCE = COLOR1 */
    g_rs.rs[146] = 2;
    g_rs.rs[60] = 0xFFFFFFFFu;
    g_rs.rs[171] = 1;        /* BLENDOP ADD */
    for (int i = 0; i < 16; i += 5) {
        g_rs.world[i] = g_rs.view[i] = g_rs.proj[i] = 1.0f;
    }
    for (int s = 0; s < MAX_STAGES; s++) {
        StageState *st = &g_rs.stage[s];
        st->colorop = s == 0 ? 4u : 1u;      /* MODULATE / DISABLE */
        st->colorarg1 = 2;                   /* TEXTURE */
        st->colorarg2 = 1;                   /* CURRENT */
        st->alphaop = s == 0 ? 2u : 1u;      /* SELECTARG1 / DISABLE */
        st->alphaarg1 = 2;
        st->alphaarg2 = 1;
        st->texcoordindex = (uint32_t)s;
        st->addressu = st->addressv = 1;
        st->magfilter = 1;
        st->minfilter = 1;
        st->mipfilter = 1;
    }
    g_rs.vp_w = w;
    g_rs.vp_h = h;
    g_rs.vp_maxz = 1.0f;
    g_rs.mat_diffuse[0] = g_rs.mat_diffuse[1] = g_rs.mat_diffuse[2] = g_rs.mat_diffuse[3] = 1.0f;
    fine_now();   /* reads the timing setting */
    send_params();
    rq_exec(bk_init, NULL, 0);
}

void render_begin_frame(void)
{
    if (!rtt_cur)
        update_letterbox();
}

/* ---- render to texture ---------------------------------------------------
 * While a texture is the render target, the game resolution, drawable and game
 * image rectangle are the texture's own size, so every draw, clear and viewport
 * maps onto it exactly as it would onto the screen; the backend draws into a
 * framebuffer object holding the texture (bk_target) and flips v when it later
 * samples it (GL rows go up, D3D rows go down). */
/* Render target textures are drawn at the output's resolution: the game's size
 * times the screen's scale (game image in pixels / game resolution) times the
 * render scale setting, at most RTT_MAX pixels a side. The game keeps its own
 * coordinates (rt_w/rt_h); the viewport maps them onto the larger texture, and
 * sampling it is in normalized coordinates, so nothing else sees the change. */
#define RTT_MAX 8192
static float rtt_scale(const int *scr)
{
    float k = (float)scr[7] / (float)(scr[1] > 0 ? scr[1] : 1);
    if (k < 1.0f)
        k = 1.0f;
    k *= (float)g_settings.render_scale / 100.0f;
    if (k < 0.5f)
        k = 0.5f;
    if (k > 8.0f)
        k = 8.0f;
    return k;
}

#if defined(__vita__)
/* The frame's end draws on the screen (the bars outside the game image, the perf
 * overlay) on the Vita. vitaGL starts a new GXM scene on the screen each time the
 * screen framebuffer is bound again, and a scene does not load what the screen
 * held: it is drawn over a blank picture, and is only started by a draw. The game
 * presents with its scene texture still the target (dev_Present binds the screen
 * again for the frame's end work), so a draw at the present was the one draw of a
 * fresh scene: the screen showed it over black (the overlay's numbers alone). They
 * are drawn instead when the game leaves the screen for a texture, the screen's
 * scene still open with the frame's image in it, and at the present only when the
 * screen stayed bound. */
static int screen_rebound;   /* the screen bound again, nothing drawn into it since */
#endif

/* The back buffer's settings while a render target is current (render_set_target). */
static int scr[8];

/* The widening the backend gives a perspective view of the game screen
 * (render_backend.c, load_transforms): projected x times *sx, y times *sy (hor+
 * at a window wider than 4:3 with the widescreen setting, then the field of
 * view setting). 1, 1: the game's own view. Game thread. */
void render_view_scale(float *sx, float *sy)
{
    const int gw = rtt_cur ? scr[0] : rt_w, gh = rtt_cur ? scr[1] : rt_h;
    const int ww = rtt_cur ? scr[2] : fb_w, wh = rtt_cur ? scr[3] : fb_h;
    const float sf = 100.0f / (float)(g_settings.fov > 0 ? g_settings.fov : 100);
    float x = 1.0f;
    if (g_settings.widescreen && gw > 0 && gh > 0 && ww > 0 && wh > 0 && (int64_t)ww * 3 > (int64_t)wh * 4 + wh / 50)
        x = ((float)gw * (float)wh) / ((float)gh * (float)ww);
    *sx = x * sf;
    *sy = sf;
}

void render_set_target(Surface *s)
{
    if (s == rtt_cur)
        return;
    render_flush();
    if (g_trace_next_frame == 2)
        rt_log("trace target: %s (%ux%u) after %u draws", s ? "texture" : "back buffer", s ? s->w : 0u,
               s ? s->h : 0u, perf_gpu_draws);
#if defined(__vita__)
    if (s && !rtt_cur && !screen_rebound)
        screen_end_draws();
    screen_rebound = !s;
#endif
    if (!rtt_cur) {
        const int v[8] = { rt_w, rt_h, fb_w, fb_h, vp_x, vp_y, vp_w, vp_h };
        memcpy(scr, v, sizeof(scr));
    }
    TargetCmd t = { 0, 0, 0, 0, 0 };
    if (s) {
        if (!s->gl_tex) {
            GLuint name;
            glGenTextures(1, &name);
            s->gl_tex = name;
        }
        s->rtt = 1;
        t.tex = s->gl_tex;
        float k = rtt_scale(scr);
        float big = (float)(s->w > s->h ? s->w : s->h);
        if (big * k > RTT_MAX)
            k = RTT_MAX / big;
        t.w = (int)((float)s->w * k + 0.5f);
        t.h = (int)((float)s->h * k + 0.5f);
        rt_w = (int)s->w;
        rt_h = (int)s->h;
        t.post = rt_w == scr[0] && rt_h == scr[1];
        /* widescreen: the full-size targets at the window's aspect ratio (wider) */
        if (t.post && g_settings.widescreen && (int64_t)scr[2] * 3 > (int64_t)scr[3] * 4 + scr[3] / 50) {
            int ww = (int)((int64_t)t.h * scr[2] / scr[3]);
            if (ww > RTT_MAX)
                ww = RTT_MAX;
            t.w = ww;
            t.wide = 1;
        }
        fb_w = vp_w = t.w;
        fb_h = vp_h = t.h;
        vp_x = vp_y = 0;
    } else {
        rt_w = scr[0]; rt_h = scr[1]; fb_w = scr[2]; fb_h = scr[3];
        vp_x = scr[4]; vp_y = scr[5]; vp_w = scr[6]; vp_h = scr[7];
    }
    rtt_cur = s;
    rq_exec(bk_target, &t, sizeof(t));
    send_params();
}

#if defined(__vita__)
static int shot_hold = -1;   /* benchmark frame to hold on screen after its swap */
#endif

/* PUN_SHOT=N: save every Nth presented frame as shot_<frame>.bmp (debugging aid); the
 * benchmark's screenshots go to bench_shot_<measured frame>.bmp. */
static void maybe_screenshot(void)
{
    static int every = -1;
    static unsigned frame;
    if (shot_request[0]) {
#if defined(__vita__)
        FILE *sf = fopen("ux0:data/punisher/shot_now.txt", "w");
        if (sf) {
            fputs(shot_request, sf);
            fclose(sf);
        }
        rt_log("shot %s requested (external capture)", shot_request);
        shot_request[0] = 0;
#else
        uint8_t *spx = malloc((size_t)fb_w * (size_t)fb_h * 4u);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(0, 0, fb_w, fb_h, GL_BGRA, GL_UNSIGNED_BYTE, spx);
        char sname[520];
        snprintf(sname, sizeof(sname), "%s.bmp", shot_request);
        FILE *sf = fopen(sname, "wb");
        if (sf) {
            uint32_t size = 54u + (uint32_t)fb_w * (uint32_t)fb_h * 4u;
            uint8_t h[54] = { 'B', 'M' };
            memcpy(h + 2, &size, 4);
            h[10] = 54;
            h[14] = 40;
            int32_t w = fb_w, hh = fb_h;
            memcpy(h + 18, &w, 4);
            memcpy(h + 22, &hh, 4);
            h[26] = 1;
            h[28] = 32;
            fwrite(h, 1, 54, sf);
            fwrite(spx, 1, (size_t)fb_w * (size_t)fb_h * 4u, sf);
            fclose(sf);
        }
        free(spx);
        rt_log("shot %s saved", sname);
        shot_request[0] = 0;
#endif
    }
    if (every < 0) {
        const char *e = getenv("PUN_SHOT");
        every = e ? atoi(e) : 0;
    }
    frame++;
    int forced = g_trace_next_frame == 2;
    int bench_shot = bench_shot_due();
    const char *tick_shot = tick_test_shot_due();
#if defined(__vita__)
    /* Vita3K does not write rendered frames back to guest memory (read backs come
     * out black): the frame is held on screen instead for an external window
     * capture (tools/bench_vita3k.sh with SHOT set). */
    if (bench_shot >= 0) {
        shot_hold = bench_shot;
        bench_shot = -1;
    }
#endif
    if (!forced && bench_shot < 0 && !tick_shot && (every <= 0 || frame % (unsigned)every))
        return;
    uint8_t *px = malloc((size_t)fb_w * (size_t)fb_h * 4u);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, fb_w, fb_h, GL_BGRA, GL_UNSIGNED_BYTE, px);
    char name[640];
#if defined(__vita__)
    const char *dir = "ux0:data/punisher/";
#else
    const char *dir = "";
#endif
    if (tick_shot)
        snprintf(name, sizeof(name), "%s", tick_shot);
    else if (bench_shot >= 0)
        snprintf(name, sizeof(name), "%sbench_shot_%05d.bmp", dir, bench_shot);
    else
        snprintf(name, sizeof(name), "%sshot_%05u.bmp", dir, frame);
    FILE *f = fopen(name, "wb");
    if (f) {
        uint32_t size = 54u + (uint32_t)fb_w * (uint32_t)fb_h * 4u;
        uint8_t h[54] = { 'B', 'M' };
        memcpy(h + 2, &size, 4);
        h[10] = 54;
        h[14] = 40;
        int32_t w = fb_w, hh = fb_h;
        memcpy(h + 18, &w, 4);
        memcpy(h + 22, &hh, 4);
        h[26] = 1;
        h[28] = 32;
        fwrite(h, 1, 54, f);
        fwrite(px, 4, (size_t)fb_w * (size_t)fb_h, f);
        fclose(f);
    }
    free(px);
}

static void pk_frame_cmd(const void *unused);

/* diag_cycle=1 in punisher.cfg (Vita) or PUN_DIAG_CYCLE=1: the modes that leave a part of
 * the drawing out, 4 s each in turn (normal between them), so the fps per mode in
 * punisher.log (overlay=1) shows what a slow scene spends its GPU time on. */
static void diag_auto_cycle(void)
{
    static int on = -1, step;
    static uint64_t next;
    static const int seq[] = { DIAG_NONE, DIAG_NO_3D, DIAG_NONE, DIAG_NO_SCREEN, DIAG_NONE, DIAG_NO_BLENDED,
                               DIAG_NONE, DIAG_NO_FOG, DIAG_NONE, DIAG_NO_TEXTURE, DIAG_NONE, DIAG_NO_ALPHATEST,
                               DIAG_NONE, DIAG_NO_LIGHTING };
    if (on < 0) {
        on = 0;
#if defined(__vita__)
        FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
        if (f) {
            char buf[128];
            while (fgets(buf, sizeof(buf), f))
                if (!strncmp(buf, "diag_cycle=1", 12))
                    on = 1;
            fclose(f);
        }
#else
        const char *e = getenv("PUN_DIAG_CYCLE");
        on = e && e[0] == '1';
#endif
    }
    if (!on)
        return;
    uint64_t now = win32_perf_counter();
    if (now < next)
        return;
    next = now + 4000000u;
    render_diag_set(seq[step]);
    step = (step + 1) % (int)(sizeof(seq) / sizeof(seq[0]));
}

#if defined(__vita__)
void render_freeze_save(Surface *s)
{
    if (s != rtt_cur || !s->gl_tex)
        return;
    render_flush();
    const GLuint t = s->gl_tex;
    rq_exec(bk_freeze_save, &t, sizeof(t));
}

void render_freeze_restore(Surface *s)
{
    if (s != rtt_cur || !s->gl_tex)
        return;
    render_flush();
    const GLuint t = s->gl_tex;
    rq_exec(bk_freeze_restore, &t, sizeof(t));
}
#endif

/* ---- kept frames -------------------------------------------------------------
 * A D3D back buffer keeps its pixels across Present; GL's do not, and the device
 * starts every frame black. The game relies on it on its loading screens: the
 * picture is drawn once, then each frame only draws the progress bar over it,
 * without a Clear. So a frame that draws without any colour Clear first
 * starts with the previous frame drawn back (bk_keep_restore: on the Vita a GPU
 * blit of the front buffer; on the desktop the copy bk_keep_save made of it). */
static int keep_valid;
static int frame_cleared, frame_based, frame_drew;
static unsigned st_kept;

void render_frame_draw(void)
{
#if defined(__vita__)
    screen_rebound = 0;   /* the screen's scene holds the frame's draws */
#endif
    frame_drew = 1;
    if (frame_based)
        return;
    frame_based = 1;
    if (keep_valid) {
        render_flush();
        send_params();
        rq_exec(bk_keep_restore, NULL, 0);
        st_kept++;
    }
}

/* Before the swap: a frame that drew nothing still shows the previous one; this
 * one is kept for the next. */
static void keep_frame(void)
{
    if (!frame_based && keep_valid) {
        render_frame_draw();
        frame_drew = 0;
    }
    keep_valid = 1;
#if !defined(__vita__)
    rq_exec(bk_keep_save, NULL, 0);
#endif
    frame_cleared = frame_based = frame_drew = 0;
    static unsigned frames;
    if (++frames % 600u == 0u && st_kept) {
        rt_log("frames drawn over the previous frame (600 frames): %u", st_kept);
        st_kept = 0;
    }
}

/* The F10 settings overlay and the FPS counter, over the finished frame (before
 * the screenshot, so QA shots show it). Runs on the GL thread. */
static void ui_cmd(const void *unused)
{
    (void)unused;
#if !defined(__vita__)
    int dw, dh, ww, wh;
    platform_get_drawable_size(&dw, &dh);
    platform_get_window_points(&ww, &wh);
    overlay_render(dw, dh, ww, wh);
    post_gpu_timer_frame();
#endif
}

void render_present(void)
{
    render_flush();
#if defined(__vita__)
    rq_exec(bk_clear_flush, NULL, 0);   /* (a deferred clear of the window, nothing drawn after it) */
#endif
    if (g_pack_thread)
        rq_exec(pk_frame_cmd, NULL, 0);
    keep_frame();
    g_frame_serial++;
    diag_auto_cycle();
    /* PUN_TRACE_EVERY=N: trace (log every draw + save the image of) every Nth frame. */
    static int trace_every = -1;
    static unsigned present_count;
    if (trace_every < 0) {
        const char *e = getenv("PUN_TRACE_EVERY");
        trace_every = e ? atoi(e) : 0;
    }
    if (trace_every > 0 && ++present_count % (unsigned)trace_every == 0 && !g_trace_next_frame)
        g_trace_next_frame = 1;
    platform_scripted_input();   /* cutscenes present frames without pumping messages */
#if defined(__vita__)
    if (!screen_rebound)
        screen_end_draws();
#else
    screen_end_draws();
#endif
    maybe_screenshot();   /* before the trace state advances: saves the traced frame */
    if (g_trace_next_frame == 2) {
        g_trace_next_frame = 0;
        rt_log("---- frame trace end ----");
    } else if (g_trace_next_frame == 1) {
        g_trace_next_frame = 2;
        rt_log("---- frame trace begin ----");
    }
    perf_frame_begin_swap();
    perf_swap();
#if defined(__vita__)
    if (shot_hold >= 0) {
        rq_sync();                       /* the render thread has swapped it */
        sceKernelDelayThread(1000000);   /* until the frame is on screen */
        /* A file of its own: Vita3K only writes punisher.log out when it is closed. */
        FILE *f = fopen("ux0:data/punisher/bench_shot_now.txt", "w");
        if (f) {
            fprintf(f, "%d\n", shot_hold);
            fclose(f);
        }
        sceKernelDelayThread(3000000);   /* while it is captured */
        shot_hold = -1;
    }
#endif
    platform_pump();
    render_begin_frame();
}

/* Game pixel rectangle -> GL window rectangle (y up). */
static void to_fb(int32_t x, int32_t y, int32_t w, int32_t h, GLint *ox, GLint *oy, GLsizei *ow, GLsizei *oh)
{
    int32_t x0 = (int32_t)((int64_t)x * vp_w / rt_w);
    int32_t x1 = (int32_t)((int64_t)(x + w) * vp_w / rt_w);
    int32_t y0 = (int32_t)((int64_t)y * vp_h / rt_h);
    int32_t y1 = (int32_t)((int64_t)(y + h) * vp_h / rt_h);
    *ox = vp_x + x0;
    *oy = vp_y + vp_h - y1;
    *ow = x1 - x0;
    *oh = y1 - y0;
}

void render_clear(uint32_t nrects, const Rect *rects, uint32_t flags, uint32_t color, float z)
{
    render_flush();
    ClearCmd c;
    c.mask = 0;
    if (flags & 1u) {
        c.mask |= GL_COLOR_BUFFER_BIT;
        c.color[0] = ((color >> 16) & 0xFFu) / 255.0f;
        c.color[1] = ((color >> 8) & 0xFFu) / 255.0f;
        c.color[2] = (color & 0xFFu) / 255.0f;
        c.color[3] = (color >> 24) / 255.0f;
    }
    if (flags & 2u) {
        c.mask |= GL_DEPTH_BUFFER_BIT;
        c.z = z;
    }
    if (!c.mask)
        return;
    /* Any colour Clear (cutscenes clear only their letterboxed viewport): the frame
     * is not drawn over the previous one; its bars stay the black it starts with. */
    if (flags & 1u)
        frame_cleared = frame_based = 1;
    c.restore_mask = !(flags & 2u);
    uint32_t n = nrects ? nrects : 1u;
    if (n > CLEAR_MAX_RECTS)
        n = CLEAR_MAX_RECTS;
    c.n = n;
    for (uint32_t i = 0; i < n; i++) {
        int32_t l, t, rr, b;
        if (nrects) {
            l = rects[i].l; t = rects[i].t; rr = rects[i].r; b = rects[i].b;
        } else {
            l = g_rs.vp_x; t = g_rs.vp_y; rr = g_rs.vp_x + g_rs.vp_w; b = g_rs.vp_y + g_rs.vp_h;
        }
        int full = l <= 0 && t <= 0 && rr >= rt_w && b >= rt_h;
        c.r[i].full = full && vp_w == fb_w && vp_h == fb_h;

        to_fb(l, t, rr - l, b - t, &c.r[i].x, &c.r[i].y, &c.r[i].w, &c.r[i].h);
    }
    if (g_trace_next_frame == 2)
        rt_log("trace clear: %s, %s%s, %u rect(s), first %d,%d %dx%d%s, after %u draws", rtt_cur ? "texture" : "back buffer",
               (flags & 1u) ? "colour " : "", (flags & 2u) ? "depth" : "", n, c.r[0].x, c.r[0].y, c.r[0].w,
               c.r[0].h, c.r[0].full ? " (full)" : "", perf_gpu_draws);
    send_params();
    rq_exec(bk_clear, &c, offsetof(ClearCmd, r) + n * sizeof(c.r[0]));
}

/* The black a new D3D back buffer starts with (not a Clear of the game's: the
 * frame still counts as drawn over the previous one). */
void render_clear_new_frame(uint32_t w, uint32_t h)
{
    int cleared = frame_cleared, based = frame_based;
    Rect all = { 0, 0, (int32_t)w, (int32_t)h };
    render_clear(1, &all, 3u, 0xFF000000u, 1.0f);
    frame_cleared = cleared;
    frame_based = based;
}

void render_fill(const Rect *r, uint32_t rgba)
{
    uint32_t argb = (rgba & 0xFF00FF00u) | ((rgba & 0xFFu) << 16) | ((rgba >> 16) & 0xFFu);
    render_clear(1, r, 1u, argb, 1.0f);
}

/* ---- textures ----------------------------------------------------------- */

/* 16-bit formats convert through a 65536-entry table built once per format:
 * no per-pixel math (the Vita's CPU has no hardware divide). */
typedef struct Lut16 {
    PixFmt pf;
    uint32_t *rgba;
} Lut16;

static const uint32_t *lut16(const PixFmt *pf)
{
    static Lut16 luts[6];
    for (int i = 0; i < 6; i++)
        if (luts[i].rgba && !memcmp(&luts[i].pf, pf, sizeof(*pf)))
            return luts[i].rgba;
    int slot = 0;
    while (slot < 5 && luts[slot].rgba)
        slot++;
    free(luts[slot].rgba);
    luts[slot].pf = *pf;
    luts[slot].rgba = malloc(65536u * 4u);
    for (uint32_t v = 0; v < 65536u; v++) {
        uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
        luts[slot].rgba[v] = pixel_to_rgba(pf, b);
    }
    return luts[slot].rgba;
}

/* Convert a w x h rectangle of a surface's guest pixels to tightly packed RGBA8;
 * color-keyed texels get alpha 0. The rectangle must lie inside the surface. */
/* ---- DXT (S3TC) blocks ---- */

static uint32_t rgb565_rgba(uint32_t c)
{
    uint32_t r = (c >> 11) & 31u, g = (c >> 5) & 63u, b = c & 31u;
    return ((r << 3) | (r >> 2)) | (((g << 2) | (g >> 4)) << 8) | (((b << 3) | (b >> 2)) << 16) | 0xFF000000u;
}

static uint32_t mix_rgba(uint32_t a, uint32_t b, uint32_t wa, uint32_t wb, uint32_t d)
{
    uint32_t out = 0xFF000000u;
    for (int sh = 0; sh < 24; sh += 8)
        out |= ((((a >> sh) & 0xFFu) * wa + ((b >> sh) & 0xFFu) * wb) / d) << sh;
    return out;
}

/* The 16 colors of a DXT color block (4 bytes of endpoints, 4 of indices). */
static void dxt_colors(const uint8_t *b, int dxt1, uint32_t *px)
{
    uint32_t c0 = (uint32_t)b[0] | ((uint32_t)b[1] << 8), c1 = (uint32_t)b[2] | ((uint32_t)b[3] << 8);
    uint32_t pal[4];
    pal[0] = rgb565_rgba(c0);
    pal[1] = rgb565_rgba(c1);
    if (c0 > c1 || !dxt1) {
        pal[2] = mix_rgba(pal[0], pal[1], 2, 1, 3);
        pal[3] = mix_rgba(pal[0], pal[1], 1, 2, 3);
    } else {
        pal[2] = mix_rgba(pal[0], pal[1], 1, 1, 2);
        pal[3] = 0;                      /* transparent black */
    }
    uint32_t bits = (uint32_t)b[4] | ((uint32_t)b[5] << 8) | ((uint32_t)b[6] << 16) | ((uint32_t)b[7] << 24);
    for (int i = 0; i < 16; i++)
        px[i] = pal[(bits >> (2 * i)) & 3u];
}

static void dxt5_alpha(const uint8_t *b, uint32_t *px)
{
    uint32_t a[8];
    a[0] = b[0];
    a[1] = b[1];
    if (a[0] > a[1]) {
        for (int i = 1; i < 7; i++)
            a[i + 1] = ((7u - (uint32_t)i) * a[0] + (uint32_t)i * a[1]) / 7u;
    } else {
        for (int i = 1; i < 5; i++)
            a[i + 1] = ((5u - (uint32_t)i) * a[0] + (uint32_t)i * a[1]) / 5u;
        a[6] = 0;
        a[7] = 255;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; i++)
        bits |= (uint64_t)b[2 + i] << (8 * i);
    for (int i = 0; i < 16; i++)
        px[i] = (px[i] & 0x00FFFFFFu) | (a[(bits >> (3 * i)) & 7u] << 24);
}

static void dxt_to_rgba(Surface *s, uint32_t *out)
{
    uint32_t code = s->pf.bits;
    uint32_t bw = (s->w + 3u) / 4u, bh = (s->h + 3u) / 4u;
    uint32_t bsize = code == FOURCC_DXT1 ? 8u : 16u;
    for (uint32_t by = 0; by < bh; by++) {
        const uint8_t *row = g_mem + s->mem + by * s->pitch;
        for (uint32_t bx = 0; bx < bw; bx++) {
            const uint8_t *b = row + bx * bsize;
            uint32_t px[16];
            if (code == FOURCC_DXT1) {
                dxt_colors(b, 1, px);
            } else {
                dxt_colors(b + 8, 0, px);
                if (code == FOURCC_DXT3) {
                    for (int i = 0; i < 16; i++) {
                        uint32_t a4 = (b[i / 2] >> (4 * (i & 1))) & 15u;
                        px[i] = (px[i] & 0x00FFFFFFu) | ((a4 * 17u) << 24);
                    }
                } else {
                    dxt5_alpha(b, px);
                }
            }
            for (uint32_t y = 0; y < 4u && by * 4u + y < s->h; y++)
                for (uint32_t x = 0; x < 4u && bx * 4u + x < s->w; x++)
                    out[(size_t)(by * 4u + y) * s->w + bx * 4u + x] = px[y * 4u + x];
        }
    }
}

static uint32_t *surface_rgba_rect(Surface *s, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h)
{
    surface_alloc_mem(s);
    if (surface_is_dxt(s)) {
        /* Whole surface only (textures). */
        uint32_t *out = conv((size_t)s->w * s->h);
        dxt_to_rgba(s, out);
        (void)x0, (void)y0, (void)w, (void)h;
        return out;
    }
    uint32_t *out = conv((size_t)w * h);
    uint32_t bpp = s->pf.bits / 8u;
    const uint32_t *lut = bpp == 2u ? lut16(&s->pf) : NULL;
    int plain32 = bpp == 4u && s->pf.r == 0x00FF0000u && s->pf.g == 0x0000FF00u && s->pf.b == 0x000000FFu;
    uint32_t alpha32 = (s->pf.flags & DDPF_ALPHAPIXELS) ? 0u : 0xFF000000u;
    /* Locals: stores through `out` could otherwise alias the surface fields. */
    const int has_ck = s->has_ck;
    const uint32_t ck_lo = s->ck_lo, ck_hi = s->ck_hi;
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *row = g_mem + s->mem + (y0 + y) * s->pitch + x0 * bpp;
        uint32_t *o = out + (size_t)y * w;
        if (lut) {
            if (has_ck) {
                for (uint32_t x = 0; x < w; x++) {
                    uint32_t raw = (uint32_t)row[x * 2u] | ((uint32_t)row[x * 2u + 1u] << 8);
                    uint32_t v = lut[raw];
                    if (raw >= ck_lo && raw <= ck_hi)
                        v &= 0x00FFFFFFu;
                    o[x] = v;
                }
            } else {
                for (uint32_t x = 0; x < w; x++)
                    o[x] = lut[(uint32_t)row[x * 2u] | ((uint32_t)row[x * 2u + 1u] << 8)];
            }
        } else if (plain32) {
            for (uint32_t x = 0; x < w; x++) {
                uint32_t raw;
                memcpy(&raw, row + x * 4u, 4);
                uint32_t v = ((raw >> 16) & 0xFFu) | (raw & 0xFF00FF00u) | ((raw & 0xFFu) << 16) | alpha32;
                if (has_ck && (raw & 0x00FFFFFFu) >= ck_lo && (raw & 0x00FFFFFFu) <= ck_hi)
                    v &= 0x00FFFFFFu;
                o[x] = v;
            }
        } else {
            for (uint32_t x = 0; x < w; x++) {
                const uint8_t *p = row + x * bpp;
                uint32_t v = pixel_to_rgba(&s->pf, p);
                if (has_ck) {
                    uint32_t raw = 0;
                    memcpy(&raw, p, bpp);
                    if (raw >= ck_lo && raw <= ck_hi)
                        v &= 0x00FFFFFFu;
                }
                o[x] = v;
            }
        }
    }
    return out;
}

static uint32_t *surface_rgba(Surface *s)
{
    return surface_rgba_rect(s, 0, 0, s->w, s->h);
}

static uint32_t *surface_rgba_void(void *s) { return surface_rgba((Surface *)s); }

/* Renderer scratch slots in Surface.priv (priv[0] = highest defined mip level). */
enum {
    TEXP_SAMPLER = 1,   /* signature of the sampler state last set on gl_tex (0 = unknown) */
    TEXP_HASH_LO = 2,   /* content hash of the pixels last uploaded from this level */
    TEXP_HASH_HI = 3,
    TEXP_HASH_OK = 4,   /* 1 if TEXP_HASH_* is valid */
    TEXP_REPLACED = 5,  /* 1 if gl_tex holds a replacement PNG (GL_GENERATE_MIPMAP on) */
};

/* vitaGL ignores the pixels of glTexImage2D levels > 0 and derives the whole
 * mip chain from level 0 on the GPU, so only level 0 is converted there. */
#if defined(__vita__)
#define UPLOAD_MIP_PIXELS 0
#else
#define UPLOAD_MIP_PIXELS 1
#endif

static Surface *next_mip(const Surface *m)
{
    return m->attached && m->attached->parent == m ? m->attached : NULL;
}

/* 64-bit hash of a surface's pixel memory, format and color key. Two independent
 * multiply chains: a single changed word always changes the result. */
static uint64_t surface_hash(Surface *s)
{
    surface_alloc_mem(s);
    const uint8_t *p = g_mem + s->mem;
    size_t n = surface_bytes(s);
    uint32_t a = 0x811C9DC5u ^ s->w ^ (s->pf.bits << 16) ^ s->pf.r ^ s->pf.flags;
    uint32_t b = 0x2545F491u ^ s->h ^ s->pf.g ^ (s->pf.b << 3) ^ s->pf.a;
    a = (a ^ (uint32_t)s->has_ck) * 0x9E3779B1u;
    b = (b ^ (s->has_ck ? s->ck_lo : 0u)) * 0x85EBCA77u;
    a = (a ^ (s->has_ck ? s->ck_hi : 0u)) * 0x9E3779B1u;
    size_t i = 0;
    for (; i + 8u <= n; i += 8u) {
        uint32_t w0, w1;
        memcpy(&w0, p + i, 4);
        memcpy(&w1, p + i + 4u, 4);
        a = (a ^ w0) * 0x9E3779B1u;
        b = (b ^ w1) * 0x85EBCA77u;
    }
    for (; i < n; i++)
        a = (a ^ p[i]) * 0x9E3779B1u;
    a ^= a >> 16;
    b ^= b >> 13;
    return ((uint64_t)(a ^ (b * 0xC2B2AE3Du)) << 32) | (uint64_t)(b ^ (a * 0x27D4EB2Fu));
}

static int hash_matches(const Surface *m, uint64_t h)
{
    return m->priv[TEXP_HASH_OK] && m->priv[TEXP_HASH_LO] == (uint32_t)h && m->priv[TEXP_HASH_HI] == (uint32_t)(h >> 32);
}

static void hash_store(Surface *m, uint64_t h)
{
    m->priv[TEXP_HASH_LO] = (uint32_t)h;
    m->priv[TEXP_HASH_HI] = (uint32_t)(h >> 32);
    m->priv[TEXP_HASH_OK] = 1;
}

uint32_t g_tex_epoch = 1;

void render_texture_release(Surface *s)
{
    g_tex_epoch++;
    if (g_pack_thread && s->gl_tex) {
        /* Recorded draws still to be drawn may use it. */
        render_flush();
        pk_snap_valid = 0;
    }
    if (s->gl_tex) {
        GLuint t = s->gl_tex;
        glDeleteTextures(1, &t);
        s->gl_tex = 0;
    }
    s->priv[TEXP_SAMPLER] = 0;
    for (Surface *m = s; m; m = next_mip(m))
        m->priv[TEXP_HASH_OK] = 0;
}

#define MAX_MIPS 16

static uint32_t texture_get(Surface *s);

uint32_t render_texture_get(Surface *s)
{
    PROF_SECTION(PROF_H_TEXTURE);
    uint32_t r = texture_get(s);
    PROF_SECTION_END;
    return r;
}

static uint32_t texture_get(Surface *s)
{
    if (!s)
        return white_tex;
    if (s->rtt && s->gl_tex)
        return s->gl_tex;   /* drawn by the GPU (render_set_target), never uploaded */
    if (s->clean_epoch == g_tex_epoch)
        return s->gl_tex;
    int levels_dirty = 0;
    for (Surface *m = s; m; m = next_mip(m))
        levels_dirty |= m->dirty;
    if (s->gl_tex && !levels_dirty && !(diag_mode != DIAG_LEVEL0 && s->priv[0] == 0 && next_mip(s))) {
        s->clean_epoch = g_tex_epoch;
        return s->gl_tex;
    }
    uint64_t t0 = fine_now();

    /* Lock/Unlock marks a texture dirty even when the game only read it or wrote
     * the same pixels: compare content hashes before converting and uploading. */
    Surface *lv[MAX_MIPS];
    uint64_t hv[MAX_MIPS];
    int n = 0, changed = !s->gl_tex;
    for (Surface *m = s; m && n < MAX_MIPS; m = next_mip(m), n++) {
        lv[n] = m;
        hv[n] = 0;
        if (n == 0 || UPLOAD_MIP_PIXELS) {
            hv[n] = surface_hash(m);
            if (!hash_matches(m, hv[n]))
                changed = 1;
        }
    }
#if defined(__vita__)
    /* Audit experiment (diagnostic mode 10): level 0 only. It did not fix the
     * see-through walls and is off by default. */
    if (diag_mode == DIAG_LEVEL0) {
        for (int i = 1; i < n; i++)
            lv[i]->dirty = 0;
        n = 1;
    }
    /* S3TC on the Vita: vitaGL's copy of a level smaller than a 4x4 block
     * (sceGxmTransferCopy of w/4 = 0 blocks) is not defined; the chain stops at
     * the last level of at least 4x4. */
    if (surface_is_dxt(s))
        while (n > 1 && (lv[n - 1]->w < 4 || lv[n - 1]->h < 4))
            lv[--n]->dirty = 0;
#endif
    if (s->priv[0] != (uint32_t)(n - 1))
        changed = 1;
    if (!changed) {
        for (int i = 0; i < n; i++)
            lv[i]->dirty = 0;
        pc_frame[PC_TEX_SKIP]++;
        pc_frame[PC_TEX_US] += fine_now() - t0;
        return s->gl_tex;
    }

    if (g_pack_thread) {
        /* Recorded draws still to be drawn may use the old pixels, and the
         * state snapshot holds the sampler state this upload resets. */
        render_flush();
        pk_snap_valid = 0;
    }
    if (!s->gl_tex) {
        GLuint t;
        glGenTextures(1, &t);
        s->gl_tex = t;
    }
    glBindTexture(GL_TEXTURE_2D, s->gl_tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    {
        /* texture_dump / texture_replacement, by the top level's hash */
        int rw = 0, rh = 0;
        const uint32_t *rep = texfile_replacement(hv[0], &rw, &rh);
        if (!rep)   /* pt-BR: our text over the game's (lang.c, texture_files.c) */
            rep = texfile_lang(hv[0], (int)s->w, (int)s->h, surface_rgba_void, s, &rw, &rh);
        if (g_settings.texture_dump && !rep)
            texfile_dump(hv[0], (int)s->w, (int)s->h, surface_rgba(s));
        if (rep) {
            uint32_t *px = conv((size_t)rw * (size_t)rh);
            memcpy(px, rep, (size_t)rw * (size_t)rh * 4u);
            glTexParameteri(GL_TEXTURE_2D, 0x8191 /* GL_GENERATE_MIPMAP */, n > 1 ? GL_TRUE : GL_FALSE);
            q_glTexImage2D_owned(GL_TEXTURE_2D, 0, GL_RGBA, rw, rh, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
            for (int i = 0; i < n; i++) {
                hash_store(lv[i], hv[i] ? hv[i] : surface_hash(lv[i]));
                lv[i]->dirty = 0;
            }
            s->priv[0] = (uint32_t)(n - 1);
            s->priv[TEXP_SAMPLER] = 0;
            s->priv[TEXP_REPLACED] = 1;
            pc_frame[PC_TEX_N]++;
            pc_frame[PC_TEX_US] += fine_now() - t0;
            return s->gl_tex;
        }
        if (s->priv[TEXP_REPLACED]) {   /* back to the game's own pixels */
            glTexParameteri(GL_TEXTURE_2D, 0x8191, GL_FALSE);
            s->priv[TEXP_REPLACED] = 0;
        }
    }
    if (surface_is_dxt(s)) {
        /* Block compressed: every level as it is in guest memory (the GPU decodes
         * S3TC), no conversion.
         * Vita: vitaGL grows the texture's block with a realloc for each level past
         * the ones it holds, and its copies of the blocks into the texture are
         * asynchronous (sceGxmTransferCopy); render_queue.c waits for them after
         * every compressed upload, so a realloc or free never races a copy (that
         * race corrupted vitaGL's heap in ff). Levels go 0, n-1, ..., 1: the block
         * is grown once, to the whole chain. */
        static const GLenum dxt_fmt[3] = { 0x83F1 /* RGBA_S3TC_DXT1 */, 0x83F2 /* DXT3 */, 0x83F3 /* DXT5 */ };
        GLenum ifmt = dxt_fmt[s->pf.bits == FOURCC_DXT1 ? 0 : s->pf.bits == FOURCC_DXT3 ? 1 : 2];
        for (int k = 0; k < n; k++) {
#if defined(__vita__)
            int level = k == 0 ? 0 : n - k;
#else
            int level = k;
#endif
            Surface *m = lv[level];
            surface_alloc_mem(m);
            uint32_t bytes = surface_bytes(m);
            const void *data = g_mem + m->mem;
            if (rq_on) {
                void *copy = rq_data(bytes);
                memcpy(copy, data, bytes);
                data = copy;
            }
            q_glCompressedTexImage2D_owned(GL_TEXTURE_2D, level, ifmt, (GLsizei)m->w, (GLsizei)m->h, (GLsizei)bytes, data);
            hash_store(m, hv[level] ? hv[level] : surface_hash(m));
            pc_frame[PC_TEX_BYTES] += bytes;
            m->dirty = 0;
        }
        s->priv[0] = (uint32_t)(n - 1);
        s->priv[TEXP_SAMPLER] = 0;
        pc_frame[PC_TEX_N]++;
        pc_frame[PC_TEX_US] += fine_now() - t0;
        return s->gl_tex;
    }
    for (int level = 0; level < n; level++) {
        Surface *m = lv[level];
        if (level == 0 || UPLOAD_MIP_PIXELS) {
            uint32_t *px = surface_rgba(m);
            q_glTexImage2D_owned(GL_TEXTURE_2D, level, GL_RGBA, (GLsizei)m->w, (GLsizei)m->h, 0, GL_RGBA,
                                 GL_UNSIGNED_BYTE, px);
            hash_store(m, hv[level]);
            pc_frame[PC_TEX_BYTES] += (uint64_t)m->w * m->h * 4u;
        }
        m->dirty = 0;
    }
#if !UPLOAD_MIP_PIXELS
    /* One call builds the whole chain (vitaGL regenerates every level below the
     * requested one, so level-by-level calls would redo the work n times). */
    if (n > 1)
        glTexImage2D(GL_TEXTURE_2D, n - 1, GL_RGBA, (GLsizei)lv[n - 1]->w, (GLsizei)lv[n - 1]->h, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, NULL);
#endif
    s->priv[0] = (uint32_t)(n - 1);   /* highest defined mip level */
    s->priv[TEXP_SAMPLER] = 0;        /* re-send the sampler state after an upload */
    pc_frame[PC_TEX_N]++;
    pc_frame[PC_TEX_US] += fine_now() - t0;
    return s->gl_tex;
}

/* ---- 2D ----------------------------------------------------------------- */

/* RGBA pixels drawn over the render target. owned: px is conv() memory (see
 * there); else it is copied for the render thread. */
static void draw_rgba_quad(const uint32_t *px, int owned, int w, int h, const Rect *sr, const Rect *dr, int blend)
{
    if (rq_on && !owned) {
        uint32_t *copy = rq_data((size_t)w * (size_t)h * 4u);
        memcpy(copy, px, (size_t)w * (size_t)h * 4u);
        px = copy;
    }
    QuadCmd q = { px, blit_tex, w, h, blend, *sr, *dr };
    send_params();
    rq_exec(bk_quad, &q, sizeof(q));
}

void render_blit(Surface *src, const Rect *sr, const Rect *dr, int use_ck)
{
    render_flush();
    uint64_t t0 = fine_now();
    pc_frame[PC_2D_N]++;
    VideoFrameSource *vs = NULL;   /* no AVI decoder writing into surfaces yet */
    if (vs) {
        /* Movie frame: convert it once, upload at native size, let the GPU scale. */
        const uint32_t *px = vs->rgba(vs);
        Rect vr = { (int32_t)((int64_t)sr->l * vs->width / (int32_t)src->w),
                    (int32_t)((int64_t)sr->t * vs->height / (int32_t)src->h),
                    (int32_t)((int64_t)sr->r * vs->width / (int32_t)src->w),
                    (int32_t)((int64_t)sr->b * vs->height / (int32_t)src->h) };
        draw_rgba_quad(px, 0, vs->width, vs->height, &vr, dr, 0);
        pc_frame[PC_2D_US] += fine_now() - t0;
        return;
    }
    int saved_ck = src->has_ck;
    if (!use_ck)
        src->has_ck = 0;
    if (sr->l >= 0 && sr->t >= 0 && sr->r > sr->l && sr->b > sr->t && sr->r <= (int32_t)src->w &&
        sr->b <= (int32_t)src->h) {
        /* Convert and upload only the source rectangle (HUD pieces of large surfaces). */
        uint32_t w = (uint32_t)(sr->r - sr->l), h = (uint32_t)(sr->b - sr->t);
        uint32_t *px = surface_rgba_rect(src, (uint32_t)sr->l, (uint32_t)sr->t, w, h);
        src->has_ck = saved_ck;
        Rect local = { 0, 0, (int32_t)w, (int32_t)h };
        draw_rgba_quad(px, 1, (int)w, (int)h, &local, dr, use_ck && saved_ck);
        pc_frame[PC_2D_BYTES] += (uint64_t)w * h * 4u;
    } else {
        uint32_t *px = surface_rgba(src);
        src->has_ck = saved_ck;
        draw_rgba_quad(px, 1, (int)src->w, (int)src->h, sr, dr, use_ck && saved_ck);
        pc_frame[PC_2D_BYTES] += (uint64_t)src->w * src->h * 4u;
    }
    pc_frame[PC_2D_US] += fine_now() - t0;
}

/* rgba_to_pixel() through per-channel tables: no per-pixel divisions (the
 * Vita's CPU has no hardware divide). Same results. */
typedef struct PixelPacker {
    uint32_t r[256], g[256], b[256], a[256];
} PixelPacker;

static void packer_init(PixelPacker *pk, const PixFmt *pf)
{
    for (uint32_t c = 0; c < 256u; c++) {
        pk->r[c] = rgba_to_pixel(pf, c) & pf->r;
        pk->g[c] = rgba_to_pixel(pf, c << 8) & pf->g;
        pk->b[c] = rgba_to_pixel(pf, c << 16) & pf->b;
        pk->a[c] = (pf->flags & DDPF_ALPHAPIXELS) ? rgba_to_pixel(pf, c << 24) & pf->a : 0u;
    }
}

void render_readback(Surface *s)
{
    render_flush();
    uint64_t t0 = fine_now();
    pc_frame[PC_READBACK_N]++;
    surface_alloc_mem(s);
    uint32_t *px = malloc((size_t)vp_w * (size_t)vp_h * 4u);
    if (rtt_cur)
        bk_resolve();
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(vp_x, vp_y, vp_w, vp_h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    uint32_t bpp = s->pf.bits / 8u;
    static PixelPacker pk;
    static PixFmt pk_fmt;
    static int pk_valid;
    if (!pk_valid || memcmp(&pk_fmt, &s->pf, sizeof(pk_fmt)) != 0) {
        packer_init(&pk, &s->pf);
        pk_fmt = s->pf;
        pk_valid = 1;
    }
    uint32_t *fx = malloc((size_t)s->w * sizeof(uint32_t));
    for (uint32_t x = 0; x < s->w; x++)
        fx[x] = (uint32_t)((uint64_t)x * (uint32_t)vp_w / s->w);
    for (uint32_t y = 0; y < s->h; y++) {
        uint32_t fy = (uint32_t)vp_h - 1u - (uint32_t)((uint64_t)y * (uint32_t)vp_h / s->h);
        const uint32_t *src = px + (size_t)fy * (uint32_t)vp_w;
        uint8_t *dst = g_mem + s->mem + y * s->pitch;
        for (uint32_t x = 0; x < s->w; x++) {
            uint32_t c = src[fx[x]];
            uint32_t v = pk.r[c & 0xFFu] | pk.g[(c >> 8) & 0xFFu] | pk.b[(c >> 16) & 0xFFu] | pk.a[c >> 24];
            memcpy(dst + x * bpp, &v, bpp);
        }
    }
    free(fx);
    free(px);
    pc_frame[PC_2D_US] += fine_now() - t0;
}

void render_writeback(Surface *s)
{
    render_flush();
    uint64_t t0 = fine_now();
    pc_frame[PC_2D_N]++;
    int ck = s->has_ck;
    s->has_ck = 0;
    uint32_t *px = surface_rgba(s);
    s->has_ck = ck;
    Rect r = { 0, 0, (int32_t)s->w, (int32_t)s->h };
    Rect d = { 0, 0, rt_w, rt_h };
    draw_rgba_quad(px, 1, (int)s->w, (int)s->h, &r, &d, 0);
    pc_frame[PC_2D_BYTES] += (uint64_t)s->w * s->h * 4u;
    pc_frame[PC_2D_US] += fine_now() - t0;
}

/* ---- 3D state ----------------------------------------------------------- */

static GLint wrap_mode(uint32_t a)
{
    switch (a) {
    case 2: return GL_MIRRORED_REPEAT;
    case 3: case 4: return GL_CLAMP_TO_EDGE;
    default: return GL_REPEAT;
    }
}

/* Lighting inputs last sent to the backend (g_light_serial then). */
static uint32_t light_sent_serial;
static int light_sent_valid;

static void send_lights(void)
{
    if (light_sent_valid && light_sent_serial == g_light_serial)
        return;
    light_sent_valid = 1;
    light_sent_serial = g_light_serial;
    const uint32_t *rs = g_rs.rs;
    LightSnapshot *cur = rq_begin_fast(bk_lights, sizeof(*cur));
    rt_fill_small((uint8_t *)cur, 0, sizeof(*cur));   /* also clears padding for memcmp; no SceLibc memset */
    cur->ambient = rs[139];
    cur->color_material = rs[141] && rs[145] == 1u;
    cur->normalize = rs[143] != 0;
    memcpy(cur->mat, g_rs.mat_diffuse, 16);
    memcpy(cur->mat + 4, g_rs.mat_ambient, 16);
    /* D3D adds specular lighting only with SPECULARENABLE; GL always does. */
    if (rs[29])
        memcpy(cur->mat + 8, g_rs.mat_specular, 16);
    memcpy(cur->mat + 12, g_rs.mat_emissive, 16);
    cur->mat[16] = g_rs.mat_power;
    memcpy(cur->view, g_rs.view, sizeof(cur->view));
    for (int i = 0; i < MAX_LIGHTS; i++)
        if (g_rs.lights[i].enabled)
            rt_copy_small(&cur->lights[i], &g_rs.lights[i], sizeof(Light));
    if (g_trace_next_frame == 2) {
        rt_log("lights: ambient %08X colorvertex %u diffsrc %u ambsrc %u specsrc %u emissrc %u specular %u normalize %u",
               rs[139], rs[141], rs[145], rs[147], rs[146], rs[148], rs[29], rs[143]);
        const float *m = cur->mat;
        rt_log("    material: diff %.2f %.2f %.2f %.2f amb %.2f %.2f %.2f %.2f spec %.2f %.2f %.2f %.2f "
               "emis %.2f %.2f %.2f %.2f power %.1f",
               (double)m[0], (double)m[1], (double)m[2], (double)m[3], (double)m[4], (double)m[5], (double)m[6],
               (double)m[7], (double)m[8], (double)m[9], (double)m[10], (double)m[11], (double)m[12], (double)m[13],
               (double)m[14], (double)m[15], (double)m[16]);
        for (int i = 0; i < MAX_LIGHTS; i++) {
            const Light *l = &cur->lights[i];
            if (l->enabled)
                rt_log("    light %d: type %u diff %.2f %.2f %.2f amb %.2f %.2f %.2f spec %.2f %.2f %.2f pos %.1f %.1f "
                       "%.1f dir %.2f %.2f %.2f range %.1f att %.4f %.6f %.8f theta %.2f phi %.2f falloff %.2f",
                       i, l->type, (double)l->diffuse[0], (double)l->diffuse[1], (double)l->diffuse[2],
                       (double)l->ambient[0], (double)l->ambient[1], (double)l->ambient[2], (double)l->specular[0],
                       (double)l->specular[1], (double)l->specular[2], (double)l->pos[0], (double)l->pos[1],
                       (double)l->pos[2], (double)l->dir[0], (double)l->dir[1], (double)l->dir[2], (double)l->range,
                       (double)l->att0, (double)l->att1, (double)l->att2, (double)l->theta, (double)l->phi,
                       (double)l->falloff);
        }
    }
    rq_end_fast();
}

/* A stage with no texture runs (as in D3D8) only when its colour does not read the texture. */
static int stage_runs_plain(const StageState *st)
{
    const uint32_t op = st->colorop;
    if (op < 2u || op > 10u)
        return 0;
    const int a1 = op != 3u, a2 = op != 2u;   /* the arguments the operation reads */
    if ((a1 && (st->colorarg1 & 0xFu) == 2u) || (a2 && (st->colorarg2 & 0xFu) == 2u))
        return 0;
    return 1;
}

/* The draw's texture stages: textures uploaded (and bound names), combiner
 * inputs, and the sampler state where it changed for the texture. */
static void stages_for_draw(DrawStage *out)
{
    int active = 0;
    for (int i = 0; i < MAX_STAGES; i++) {
        const StageState *st = &g_rs.stage[i];
        DrawStage *ds = &out[i];
        /* A stage without a texture passes the previous result through, as in D3D. */
        if (st->colorop == 1u || (i > 0 && active < i) || !st->texture) {
            ds->tex = 0;
            ds->sampler = 0;
            if (i > 0 && active == i && st->colorop != 1u && !st->texture && stage_runs_plain(st)) {
                /* D3D8 runs a stage without a texture on the diffuse colour, the factor and the
                 * previous stage (the game's fixed-function slaughter tint is such a stage). */
                ds->tex = DRAW_STAGE_PLAIN;
                ds->colorop = st->colorop;
                ds->colorarg1 = st->colorarg1;
                ds->colorarg2 = st->colorarg2;
                ds->alphaop = 2u;       /* the alpha goes through as it came */
                ds->alphaarg1 = 1u;
                ds->alphaarg2 = 1u;
            }
            continue;
        }
        active++;
        Surface *t = st->texture;
        ds->tex = render_texture_get(t);
        ds->colorop = st->colorop;
        ds->colorarg1 = st->colorarg1;
        ds->colorarg2 = st->colorarg2;
        ds->alphaop = st->alphaop;
        ds->alphaarg1 = st->alphaarg1;
        ds->alphaarg2 = st->alphaarg2;
        int mip = st->mipfilter > 1u && t->priv[0] > 1u;
        GLint minf = st->minfilter >= 2u ? (mip ? (st->mipfilter == 3u ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR_MIPMAP_NEAREST) : GL_LINEAR)
                                         : (mip ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST);
        GLint magf = st->magfilter >= 2u ? GL_LINEAR : GL_NEAREST;
        GLint ws = wrap_mode(st->addressu), wt = wrap_mode(st->addressv);
        /* Sampler state lives in the texture object: only changes are sent. */
        uint32_t sig = 1u | (uint32_t)(st->minfilter >= 2u) << 1 | (uint32_t)mip << 2 |
                       (uint32_t)(st->mipfilter == 3u) << 3 | (uint32_t)(magf == GL_LINEAR) << 4 |
                       (uint32_t)(ws == GL_REPEAT ? 0 : ws == GL_MIRRORED_REPEAT ? 1 : 2) << 5 |
                       (uint32_t)(wt == GL_REPEAT ? 0 : wt == GL_MIRRORED_REPEAT ? 1 : 2) << 7 |
                       (t->priv[0] & 0xFFu) << 9;
        ds->sampler = t->priv[TEXP_SAMPLER] != sig;
        ds->magf = magf;   /* also read by the screen projection (texel snap) */
        if (ds->sampler) {
            t->priv[TEXP_SAMPLER] = sig;
            ds->minf = minf;
            ds->wrap_s = ws;
            ds->wrap_t = wt;
            ds->max_level = (GLint)t->priv[0] - 1;
        }
    }
}

/* ---- vertex packing -------------------------------------------------------
 * Vertices are copied straight into one interleaved array holding only what
 * the draw uses. Batched draws are packed when they are queued, so every
 * vertex is read once and never copied as a whole RVertex.
 *
 * On the Vita the arrays (and the batch index lists) are written directly into
 * GPU-mapped memory and drawn from there through buffer objects: with client
 * arrays vitaGL copies every enabled attribute and the indices again on each
 * draw.
 */
/* Number of stages the backend enables for the current state (same rule as stages_for_draw). */
static int active_stages(void)
{
    int active = 0;
    for (int i = 0; i < MAX_STAGES; i++) {
        const StageState *st = &g_rs.stage[i];
        if (st->colorop == 1u || (i > 0 && active < i) || !st->texture)
            continue;
        active++;
    }
    return active;
}

static void layout_in_current(LayoutIn *li)
{
    li->stages = active_stages();
    for (int s = 0; s < MAX_STAGES; s++)
        li->tci[s] = g_rs.stage[s].texcoordindex;
    li->fog = g_rs.rs[28];
    li->fogtable = g_rs.rs[35];
    li->fogvertex = g_rs.rs[140];
}

static void layout_make(Layout *L, const LayoutIn *li, int pretransformed, int has_normal, int has_color,
                        int has_spec, int ntex);

static void layout_init(Layout *L, int pretransformed, int has_normal, int has_color, int has_spec, int ntex)
{
    LayoutIn cur;
    const LayoutIn *li = &rs_cur.li;
    if (!g_pack_thread) {
        layout_in_current(&cur);
        li = &cur;
    }
#if defined(__vita__)
    else {
        /* Render thread: the last layout is kept with its inputs (most draws repeat them). */
        static LayoutIn kin;
        static uint32_t kargs = 0xFFFFFFFFu;
        static Layout kout;
        _Static_assert(sizeof(Layout) <= 128u && sizeof(Layout) % 4u == 0, "Layout: rt_copy_small");
        _Static_assert(sizeof(LayoutIn) % 4u == 0, "LayoutIn: compared by words");
        const uint32_t args = (uint32_t)pretransformed | (uint32_t)has_normal << 1 | (uint32_t)has_color << 2 |
                              (uint32_t)has_spec << 3 | (uint32_t)ntex << 4;
        int same = args == kargs;
        const uint32_t *x = (const uint32_t *)(const void *)li, *y = (const uint32_t *)(const void *)&kin;
        for (uint32_t i = 0; same && i < sizeof(LayoutIn) / 4u; i++)
            same = x[i] == y[i];
        if (!same) {
            layout_make(&kout, li, pretransformed, has_normal, has_color, has_spec, ntex);
            rt_copy_small(&kin, li, sizeof(kin));
            kargs = args;
        }
        rt_copy_small(L, &kout, sizeof(*L));
        return;
    }
#endif
    layout_make(L, li, pretransformed, has_normal, has_color, has_spec, ntex);
}

static void layout_make(Layout *L, const LayoutIn *li, int pretransformed, int has_normal, int has_color,
                        int has_spec, int ntex)
{
    L->pretransformed = pretransformed;
    L->has_normal = has_normal;
    L->has_color = has_color;
    L->has_spec = has_spec;
    L->ntex = ntex;
    L->pos_size = pretransformed ? 4 : 3;
    L->use_color = has_color || pretransformed;
    L->use_fog = li->fog && (pretransformed || (!li->fogtable && !li->fogvertex)) && has_spec;
    L->stages = li->stages;
    for (int s = 0; s < MAX_STAGES; s++) {
        L->uv_src[s] = -1;
        uint32_t ci = li->tci[s] & 0xFFFFu;
        if (s < L->stages && (int)ci < ntex)
            L->uv_src[s] = ci < MAX_STAGES ? (int)ci : 0;
    }
#if defined(__vita__)
    /* vitaGL (tools/vitagl) reads the fog coordinate as a third texture coordinate
     * of the first unit: it follows uv0 there, and needs that unit. */
    L->use_fog &= L->uv_src[0] >= 0;
    const int fog_after_uv0 = 1;
#else
    const int fog_after_uv0 = 0;
#endif
    uint32_t o = (uint32_t)L->pos_size * 4u;
    L->off_col = o;
    o += L->use_color ? 4u : 0u;
    L->off_nrm = o;
    o += has_normal ? 12u : 0u;
    if (!fog_after_uv0) {
        L->off_fog = o;
        o += L->use_fog ? 4u : 0u;
    }
    for (int s = 0; s < MAX_STAGES; s++) {
        L->off_uv[s] = o;
        o += L->uv_src[s] >= 0 ? 8u : 0u;
        if (s == 0 && fog_after_uv0) {
            L->off_fog = o;
            o += L->use_fog ? 4u : 0u;
        }
    }
    L->stride = o;
}

/* ---- vertex/index storage of the draw or batch being built ------------------ */
#define BATCH_MAX_V 16384u
#define BATCH_MAX_I 49152u

static uint8_t *vtx;          /* interleaved vertices (layout stride) */
static uint32_t vtx_cap;      /* vertices that fit at vtx */
static uint16_t *idx_out;     /* batch index list */
static uint32_t idx_cap;      /* indices that fit at idx_out */
static int vtx_gpu;           /* vtx and idx_out are in the GPU arena */
/* The open batch draws from a resident vertex range (render_draw_resident):
 * its vertices are there, only its indices are in the stream storage. */
struct ResEnt;
static struct ResEnt *batch_res;
/* A resident batch of one draw whose indices are a resident list (not copied
 * unless the next draw joins it). */
static const struct IdxEnt *batch_ext;
#if defined(__vita__)
static const uint8_t *batch_map;
#define BATCH_MAPPED (batch_map != NULL)
static const struct IdxEnt *batch_map_ext;
#define BATCH_MAP_EXT_IS(e) (batch_map_ext == (e))
static void map_ready(void);
static void submit_map(void);
#else
#define BATCH_MAPPED 0
#define BATCH_MAP_EXT_IS(e) 0
#endif
static void submit_resident(void);
static int res_wanted(void);
static int res_pool_ready(void);

static uint8_t *heap_vtx;
static uint16_t *heap_idx;
static size_t heap_vtx_bytes, heap_idx_count;

/* Client arrays must outlive the draw call: the front end records for the render
 * thread (not with the pack thread, which runs the front end there). */
static int streams_recorded(void)
{
    return rq_on && !g_pack_thread;
}

#if defined(__vita__)
/* GPU-mapped arena, one segment per frame in flight rotated with vitaGL's frame
 * counter like its own temporary pool, so a segment is rewritten only once the
 * GPU is done with it. A draw that does not fit falls back to client arrays.
 * With the render thread the game records up to one frame ahead of vitaGL:
 * one more segment, rotated with the frames presented here. */
#define ARENA_SEGS 4u
#define ARENA_VTX_BYTES (12u << 20)
/* A segment holds a whole gameplay frame: when one fills, arena_next's glFinish
 * ends vitaGL's scene in the middle of the frame, and the scene's depth buffer
 * is not kept across it (vitaGL without STORE_DEPTH_STENCIL), so every later
 * draw lost the occlusion of the earlier ones (Gnucci Estate: the trees behind
 * the walls drawn over them). With 6 MiB / 1 MiB the indices filled in most
 * frames there, then (2 MiB) the vertices: a frame takes ~1.8 MiB of indices and
 * over 6 MiB of vertices. Only the loading screen's long frame still fills it. */
#define ARENA_IDX_BYTES (3u << 20)
static uint8_t *arena_vtx[ARENA_SEGS];
static uint16_t *arena_idx[ARENA_SEGS];
static uint32_t arena_vpos, arena_ipos, arena_seg, arena_frame;
static uint32_t arena_bumps;  /* segments moved on to inside a frame (arena_next) */
static int arena_state;       /* 0 untried, 1 ready, -1 unavailable */
static GLuint arena_vbo, arena_ibo;

static uint32_t arena_segs(void)
{
    return rq_on ? ARENA_SEGS : 3u;
}

static uint32_t arena_frame_number(void)
{
    if (g_pack_thread)
        return rs_frame;   /* the render thread writes the arena while it draws */
    return rq_on ? g_frame_serial : vglGetFrameNumber();
}

/* How fast the CPU reads and writes a block: logged once for ordinary memory and for the
 * vertex arena (GPU memory), to see whether reading what the render thread packed is slow. */
static void mem_probe(const char *name, void *mem)
{
    volatile uint32_t *p = mem;
    const uint32_t n = 65536u;   /* 256 KiB */
    uint32_t sum = 0;
    for (uint32_t i = 0; i < n; i++)
        p[i] = i;
    uint64_t t0 = rp_now_always();
    for (uint32_t i = 0; i < n; i++)
        p[i] = i * 3u;
    const uint64_t tw = rp_now_always() - t0;
    t0 = rp_now_always();
    for (uint32_t i = 0; i < n; i++)
        sum += p[i];
    const uint64_t tr = rp_now_always() - t0;
    rt_log("render: memory speed, %s: write %.0f MB/s, read %.0f MB/s (32-bit accesses, sum %u)", name,
           256.0 / 1024.0 / ((double)(tw ? tw : 1) / 1e6), 256.0 / 1024.0 / ((double)(tr ? tr : 1) / 1e6), sum);
}

static int arena_ready(void)
{
    if (arena_state == 0) {
        arena_state = -1;
        for (uint32_t s = 0; s < arena_segs(); s++) {
            arena_vtx[s] = vglForceAlloc(ARENA_VTX_BYTES);
            arena_idx[s] = vglForceAlloc(ARENA_IDX_BYTES);
            if (!arena_vtx[s] || !arena_idx[s]) {
                rt_log("render: no GPU memory for the vertex arena; using client arrays");
                return 0;
            }
        }
        {
            void *ord = malloc(262144u);
            if (ord) {
                mem_probe("malloc", ord);
                free(ord);
            }
            mem_probe("vertex arena", arena_vtx[0]);
        }
        arena_vbo = rq_gen_buffer_fresh();
        arena_ibo = rq_gen_buffer_fresh();
        if (g_pack_thread && res_wanted())
            res_pool_ready();   /* (reserved with the arena: see res_pool_ready) */
        map_ready();
        arena_frame = arena_frame_number();
        arena_seg = (arena_frame + arena_bumps) % arena_segs();
        arena_state = 1;
    }
    if (arena_state < 0)
        return 0;
    uint32_t f = arena_frame_number();
    if (f != arena_frame) {
        arena_frame = f;
        arena_seg = (f + arena_bumps) % arena_segs();
        arena_vpos = arena_ipos = 0;
    }
    return 1;
}

static void dyn_invalidate(void);

/* A frame that fills its segment goes on in the next one: once the GPU has
 * finished everything submitted (glFinish), no segment is in use any more. Only
 * where this code makes the GL calls (the pack thread on the render thread, or
 * no render thread); else the draw falls back to client arrays, which vitaGL
 * copies per attribute into its temporary pool (that overflowed into the newlib
 * heap: ~94 MiB in a heavy cutscene frame). */
static char arena_full_why;   /* 'v': the vertices filled, 'i': the indices */

static int arena_next(void)
{
    if (rq_on && !g_pack_thread)
        return 0;
    uint32_t full_v = arena_vpos, full_i = arena_ipos;
    glFinish();
    arena_bumps++;
    arena_seg = (arena_frame + arena_bumps) % arena_segs();
    arena_vpos = arena_ipos = 0;
    dyn_invalidate();
    static uint32_t logged;
    if (arena_bumps >= logged * 2u) {
        logged = arena_bumps;
        rt_log("render: vertex arena full (%s, at %u KiB vertices, %u KiB indices) in frame %u: GPU finished, next "
               "segment (%u times)", arena_full_why == 'v' ? "vertices" : "indices", full_v >> 10, full_i >> 10,
               arena_frame, arena_bumps);
    }
    return 1;
}
#endif

/* Opens storage for a draw or batch of this layout with room for at least
 * nv vertices and ni indices. */
static void stream_begin(const Layout *L, uint32_t nv, uint32_t ni)
{
#if defined(__vita__)
    if (arena_ready()) {
        uint32_t vpos = (arena_vpos + 15u) & ~15u;
        uint32_t vc = vpos < ARENA_VTX_BYTES ? (ARENA_VTX_BYTES - vpos) / L->stride : 0u;
        uint32_t ic = (ARENA_IDX_BYTES - arena_ipos) / 2u;
        if ((vc < nv || ic < ni) && (size_t)nv * L->stride <= ARENA_VTX_BYTES && ni * 2u <= ARENA_IDX_BYTES &&
            (arena_full_why = vc < nv ? 'v' : 'i', arena_next())) {
            vpos = 0;
            vc = ARENA_VTX_BYTES / L->stride;
            ic = ARENA_IDX_BYTES / 2u;
        }
        if (vc >= nv && ic >= ni) {
            /* Busiest frame so far, in 512 KiB steps (to size the arena). */
            static uint32_t peak_v, peak_i;
            uint32_t v_end = vpos + nv * L->stride, i_end = arena_ipos + ni * 2u;
            if (v_end > peak_v + (512u << 10) || i_end > peak_i + (512u << 10)) {
                peak_v = v_end > peak_v ? v_end : peak_v;
                peak_i = i_end > peak_i ? i_end : peak_i;
                rt_log("render: frame vertex arena use up to %u KiB vertices, %u KiB indices", peak_v >> 10, peak_i >> 10);
            }
            vtx = arena_vtx[arena_seg] + vpos;
            vtx_cap = vc < BATCH_MAX_V ? vc : BATCH_MAX_V;
            idx_out = arena_idx[arena_seg] + arena_ipos / 2u;
            idx_cap = ic < BATCH_MAX_I ? ic : BATCH_MAX_I;
            arena_vpos = vpos;
            vtx_gpu = 1;
            return;
        }
        static int reported;
        if (!reported) {
            reported = 1;
            rt_log("render: vertex arena full (frame %u); falling back to client arrays", arena_frame);
        }
    }
#endif
    uint32_t vn = nv > BATCH_MAX_V ? nv : BATCH_MAX_V;
    uint32_t in = ni > BATCH_MAX_I ? ni : BATCH_MAX_I;
    if (streams_recorded()) {
        /* Client arrays are read when the render thread draws: frame memory. */
        vtx = rq_vtx_reserve((size_t)vn * L->stride);
    } else if ((size_t)vn * L->stride > heap_vtx_bytes) {
        heap_vtx_bytes = (size_t)vn * L->stride;
        free(heap_vtx);
        heap_vtx = malloc(heap_vtx_bytes);
    }
    if (!streams_recorded())
        vtx = heap_vtx;
    if (in > heap_idx_count) {
        heap_idx_count = in;
        free(heap_idx);
        heap_idx = malloc(heap_idx_count * sizeof(uint16_t));
    }
    vtx_cap = vn;
    idx_out = heap_idx;
    idx_cap = in;
    vtx_gpu = 0;
}

/* The draw of the open storage went to GL: its memory stays in use this frame. */
static void stream_end(const Layout *L, uint32_t nv, uint32_t ni)
{
#if defined(__vita__)
    if (vtx_gpu) {
        arena_vpos += nv * L->stride;
        arena_ipos += (ni * 2u + 3u) & ~3u;
    }
#else
    (void)ni;
#endif
    if (!vtx_gpu && streams_recorded())
        rq_vtx_commit((size_t)nv * L->stride);
    vtx_gpu = 0;
}

/* Writes nv vertices at array position `base`. */
static void pack_vertices(const Layout *L, const RVertex *v, uint32_t nv, uint32_t base)
{
    PROF_RS(PROF_H_PACK);
    uint64_t t0 = g_pack_thread ? 0u : fine_now();
    const uint32_t st = L->stride;
    uint8_t *d0 = vtx + (size_t)base * st;
    uint8_t *d = d0;
    /* The objects' layout (position, normal, one or two texture coordinate sets,
     * no colour or fog): one pass over the vertices. */
    if (!L->pretransformed && L->has_normal && !L->use_color && !L->use_fog && L->off_nrm == 12u &&
        L->uv_src[0] >= 0 && L->off_uv[0] == 24u && (L->uv_src[1] < 0 ? st == 32u : L->off_uv[1] == 32u && st == 40u)) {
        const int k0 = L->uv_src[0], k1 = L->uv_src[1];
        float *p = (float *)(void *)d0;
        const uint32_t n = st / 4u;
        for (uint32_t i = 0; i < nv; i++, p += n) {
            const RVertex *s = &v[i];
            p[0] = s->x;
            p[1] = s->y;
            p[2] = s->z;
            p[3] = s->nx;
            p[4] = s->ny;
            p[5] = s->nz;
            p[6] = s->uv[k0][0];
            p[7] = s->uv[k0][1];
            if (k1 >= 0) {
                p[8] = s->uv[k1][0];
                p[9] = s->uv[k1][1];
            }
        }
        if (!g_pack_thread)
            pc_frame[PC_PACK_US] += fine_now() - t0;
        PROF_RS_END;
        return;
    }
    if (L->pretransformed) {
        for (uint32_t i = 0; i < nv; i++, d += st) {
            float w = v[i].w != 0.0f ? 1.0f / v[i].w : 1.0f;
            float *p = (float *)d;
            p[0] = v[i].x * w;
            p[1] = v[i].y * w;
            p[2] = v[i].z * w;
            p[3] = w;
        }
    } else {
        for (uint32_t i = 0; i < nv; i++, d += st) {
            float *p = (float *)d;
            p[0] = v[i].x;
            p[1] = v[i].y;
            p[2] = v[i].z;
        }
    }
    if (L->use_color) {
        d = d0 + L->off_col;
        for (uint32_t i = 0; i < nv; i++, d += st)
            *(uint32_t *)d = v[i].color;
    }
    if (L->has_normal) {
        d = d0 + L->off_nrm;
        for (uint32_t i = 0; i < nv; i++, d += st) {
            float *n = (float *)d;
            n[0] = v[i].nx;
            n[1] = v[i].ny;
            n[2] = v[i].nz;
        }
    }
    if (L->use_fog) {
        d = d0 + L->off_fog;
        for (uint32_t i = 0; i < nv; i++, d += st)
            *(float *)d = (float)(v[i].spec >> 24) * (1.0f / 255.0f);
    }
    for (int s = 0; s < MAX_STAGES; s++) {
        int k = L->uv_src[s];
        if (k < 0)
            continue;
        d = d0 + L->off_uv[s];
        for (uint32_t i = 0; i < nv; i++, d += st) {
            float *uv = (float *)d;
            uv[0] = v[i].uv[k][0];
            uv[1] = v[i].uv[k][1];
        }
    }
    if (!g_pack_thread)
        pc_frame[PC_PACK_US] += fine_now() - t0;
    PROF_RS_END;
}

static void submit_arrays(int prim, const Layout *L, uint32_t nv, const uint16_t *idx, uint32_t ni,
                          const DrawArrays *A);

/* Per-draw structures are cleared and copied inline (rt_fill_small, rt_copy_small):
 * GCC would call memset and memcpy, which on the Vita are SceLibc imports. */
_Static_assert(sizeof(DrawArrays) % 4u == 0 && sizeof(DrawArrays) <= 128u, "DrawArrays size");
_Static_assert(sizeof(Layout) % 4u == 0 && sizeof(Layout) <= 128u, "Layout size");
_Static_assert(sizeof(Light) % 4u == 0 && sizeof(Light) <= 128u, "Light size");

/* Draws the open storage (vtx) with indices idx (idx_out for batches). */
static void submit(int prim, const Layout *L, uint32_t nv, const uint16_t *idx, uint32_t ni)
{
    DrawArrays A;
    rt_fill_small((uint8_t *)&A, 0, sizeof(A));
    A.stride = (int)L->stride;
    uintptr_t b = (uintptr_t)vtx;
#if defined(__vita__)
    if (vtx_gpu) {
        /* The arena buffer objects point at this draw's data (no copy in vitaGL). */
        A.vbo = arena_vbo;
        A.vbo_data = vtx;
        b = 0;
        if (idx && idx == idx_out) {
            A.ibo = arena_ibo;
            A.ibo_data = idx_out;
        }
    }
#endif
    A.pos = (const void *)b;
    A.col = (const void *)(b + L->off_col);
    A.nrm = (const void *)(b + L->off_nrm);
    A.fog = (const void *)(b + L->off_fog);
    for (int s = 0; s < MAX_STAGES; s++)
        A.uv[s] = (const void *)(b + L->off_uv[s]);
    submit_arrays(prim, L, nv, idx, ni, &A);
    stream_end(L, nv, idx == idx_out ? ni : 0u);
}

/* The render state part of a draw command (transforms too unless pre-transformed). */
static void fill_state(DrawCmd *d, const DrawStage *stages, int with_transforms)
{
    const uint32_t *rs = g_rs.rs;
    d->zenable = rs[7];
    d->fillmode = rs[8];
    d->shademode = rs[9];
    d->zwrite = rs[14];
    d->alphatest = rs[15];
    d->srcblend = rs[19];
    d->destblend = rs[20];
    d->cullmode = rs[22];
    d->zfunc = rs[23];
    d->alpharef = rs[24];
    d->alphafunc = rs[25];
    d->blend = rs[27];
    d->fog = rs[28];
    d->fogcolor = rs[34];
    d->fogtablemode = rs[35];
    d->fogstart = rs[36];
    d->fogend = rs[37];
    d->fogdensity = rs[38];
    d->colorkey = rs[41];
    d->tfactor = rs[60];
    d->lighting = rs[137];
    d->fogvertexmode = rs[140];
    d->zbias = rs[47];
    d->blendop = rs[171];
    d->hud = rs[RS_HUD_ANCHOR];
    d->stage[0] = stages[0];
    d->stage[1] = stages[1];
    if (with_transforms) {
        d->vp_x = g_rs.vp_x;
        d->vp_y = g_rs.vp_y;
        d->vp_w = g_rs.vp_w;
        d->vp_h = g_rs.vp_h;
        d->vp_minz = g_rs.vp_minz;
        d->vp_maxz = g_rs.vp_maxz;
        memcpy(d->world, g_rs.world, sizeof(d->world));
        memcpy(d->view, g_rs.view, sizeof(d->view));
        memcpy(d->proj, g_rs.proj, sizeof(d->proj));
    }
}

/* Render thread: one draw with the snapshot's state, straight to the backend. */
static void submit_arrays_rs(int prim, const Layout *L, uint32_t nv, const uint16_t *idx, uint32_t ni,
                             const DrawArrays *A)
{
    rs_gpu_draws++;
    rs_total_draws++;
    rs_total_verts += nv;
    PROF_RS(PROF_H_STATE);
    DrawCmd *d = &rs_cur.d;
    d->prim = prim;
    d->nv = nv;
    d->ni = ni;
    d->idx = idx;   /* client indices are read during the call */
    rt_copy_small(&d->L, L, sizeof(*L));
    rt_copy_small(&d->A, A, sizeof(*A));
    bk_draw(d);
    /* Sampler state goes with the first draw after the texture's settings changed. */
    d->stage[0].sampler = d->stage[1].sampler = 0;
    rs_cur_used = 1;
    rs_pc[PC_VERTS] += nv;
    rs_pc[PC_INDICES] += idx || A->ibo ? ni : 0u;
    PROF_RS_END;
}

/* Sends one draw to the backend with the state it needs. */
static void submit_arrays(int prim, const Layout *L, uint32_t nv, const uint16_t *idx, uint32_t ni,
                          const DrawArrays *A)
{
    if (g_pack_thread) {
        submit_arrays_rs(prim, L, nv, idx, ni, A);
        return;
    }
    perf_gpu_draws++;
    PROF_SECTION(PROF_H_STATE);
    uint64_t t0 = fine_now();
    uint64_t tex_before = pc_frame[PC_TEX_US];
    /* Everything this records (texture uploads, lighting, settings) goes before the draw. */
    DrawStage stages[MAX_STAGES];
    stages_for_draw(stages);
    const uint32_t *rs = g_rs.rs;
    const int pretransformed = L->pretransformed;
    if (!pretransformed && rs[137] && L->has_normal)
        send_lights();
    send_params();
    if (idx && !A->ibo && rq_on) {
        /* Client indices are read when the render thread draws. */
        uint16_t *copy = rq_data((size_t)ni * sizeof(uint16_t));
        memcpy(copy, idx, (size_t)ni * sizeof(uint16_t));
        idx = copy;
    }
    DrawCmd *d = rq_begin_fast(bk_draw, pretransformed ? offsetof(DrawCmd, vp_x) : sizeof(DrawCmd));
    d->prim = prim;
    d->nv = nv;
    d->ni = ni;
    d->idx = idx;
    rt_copy_small(&d->L, L, sizeof(*L));
    rt_copy_small(&d->A, A, sizeof(*A));
    fill_state(d, stages, !pretransformed);
    uint64_t t1 = fine_now();
    pc_frame[PC_STATE_US] += (t1 - t0) - (pc_frame[PC_TEX_US] - tex_before);
    rq_end_fast();
    pc_frame[PC_GL_US] += fine_now() - t1;
    pc_frame[PC_VERTS] += nv;
    pc_frame[PC_INDICES] += idx || A->ibo ? ni : 0u;
    PROF_SECTION_END;
}

static void trace_draw(int prim, const RVertex *v, uint32_t nv, uint32_t ni, int pretransformed, int has_normal,
                       int has_color, int has_spec, int ntex)
{
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (uint32_t i = 0; i < nv; i++) {
        x0 = v[i].x < x0 ? v[i].x : x0;
        y0 = v[i].y < y0 ? v[i].y : y0;
        x1 = v[i].x > x1 ? v[i].x : x1;
        y1 = v[i].y > y1 ? v[i].y : y1;
    }
    if (g_pack_thread) {
        /* On the render thread: the state snapshot (texture names, not surfaces). */
        const DrawCmd *d = &rs_cur.d;
        rt_log("draw prim %d nv %u ni %u tl %d n %d c %d s %d t %d box %.1f,%.1f-%.1f,%.1f col0 %08X | z %u/%u "
               "blend %u %u/%u op %u atest %u %u/%u ck %u fog %u light %u cull %u | s0 c%u(%X,%X) a%u(%X,%X) tex %u "
               "| s1 c%u a%u tex %u tf %08X | vp %d,%d %dx%d world %.1f %.1f %.1f | zf %u zb %u",
               prim, nv, ni, pretransformed, has_normal, has_color, has_spec, ntex, (double)x0, (double)y0,
               (double)x1, (double)y1, v[0].color, d->zenable, d->zwrite, d->blend, d->srcblend, d->destblend, d->blendop,
               d->alphatest, d->alphafunc, d->alpharef, d->colorkey, d->fog, d->lighting, d->cullmode,
               d->stage[0].colorop, d->stage[0].colorarg1, d->stage[0].colorarg2, d->stage[0].alphaop,
               d->stage[0].alphaarg1, d->stage[0].alphaarg2, d->stage[0].tex, d->stage[1].colorop,
               d->stage[1].alphaop, d->stage[1].tex, d->tfactor, d->vp_x, d->vp_y, d->vp_w, d->vp_h,
               (double)d->world[12], (double)d->world[13], (double)d->world[14], d->zfunc, d->zbias);
        float fs, fe, fd;
        memcpy(&fs, &d->fogstart, 4);
        memcpy(&fe, &d->fogend, 4);
        memcpy(&fd, &d->fogdensity, 4);
        uint32_t smin = 0xFFu, smax = 0u;
        for (uint32_t i = 0; i < nv; i++) {
            uint32_t a = v[i].spec >> 24;
            smin = a < smin ? a : smin;
            smax = a > smax ? a : smax;
        }
        rt_log("    fog: table %u vertex %u start %.1f end %.1f density %.5f color %08X spec alpha %u..%u",
               d->fogtablemode, d->fogvertexmode, (double)fs, (double)fe, (double)fd, d->fogcolor, smin, smax);
        if (!pretransformed) {
            /* the draw's depth (clip z/w through the game's matrices) and its viewport depth range */
            float m[16], zmin = 1e30f, zmax = -1e30f, wmin = 1e30f, wmax = -1e30f;
            mat_mul(d->world, d->view, m);
            mat_mul(m, d->proj, m);
            for (uint32_t i = 0; i < nv; i++) {
                float cz = v[i].x * m[2] + v[i].y * m[6] + v[i].z * m[10] + m[14];
                float w = v[i].x * m[3] + v[i].y * m[7] + v[i].z * m[11] + m[15];
                float z = w != 0.0f ? cz / w : 0.0f;
                zmin = z < zmin ? z : zmin;
                zmax = z > zmax ? z : zmax;
                wmin = w < wmin ? w : wmin;
                wmax = w > wmax ? w : wmax;
            }
            rt_log("    depth: z %.6f..%.6f w %.3f..%.3f range %.4f..%.4f proj z %.5f %.5f",
                   (double)zmin, (double)zmax, (double)wmin, (double)wmax, (double)d->vp_minz, (double)d->vp_maxz,
                   (double)d->proj[10], (double)d->proj[14]);
        }
        return;
    }
    const StageState *s0 = &g_rs.stage[0], *s1 = &g_rs.stage[1];
    rt_log("draw prim %d nv %u ni %u tl %d n %d c %d s %d t %d box %.1f,%.1f-%.1f,%.1f col0 %08X | z %u/%u "
           "blend %u %u/%u atest %u %u/%u ck %u fog %u light %u cull %u | s0 c%u(%X,%X) a%u(%X,%X) tex %ux%u/%ubpp ck%d "
           "| s1 c%u a%u tex %ux%u tf %08X | vp %d,%d %dx%d | zf %u zb %u w %.3f %.3f %.3f",
           prim, nv, ni, pretransformed, has_normal, has_color, has_spec, ntex, (double)x0, (double)y0, (double)x1,
           (double)y1, v[0].color, g_rs.rs[7], g_rs.rs[14], g_rs.rs[27], g_rs.rs[19], g_rs.rs[20], g_rs.rs[15],
           g_rs.rs[25], g_rs.rs[24], g_rs.rs[41], g_rs.rs[28], g_rs.rs[137], g_rs.rs[22], s0->colorop,
           s0->colorarg1, s0->colorarg2, s0->alphaop, s0->alphaarg1, s0->alphaarg2,
           s0->texture ? s0->texture->w : 0u, s0->texture ? s0->texture->h : 0u,
           s0->texture ? s0->texture->pf.bits : 0u, s0->texture ? s0->texture->has_ck : 0, s1->colorop,
           s1->alphaop, s1->texture ? s1->texture->w : 0u, s1->texture ? s1->texture->h : 0u, g_rs.rs[60],
           g_rs.vp_x, g_rs.vp_y, g_rs.vp_w, g_rs.vp_h, g_rs.rs[23], g_rs.rs[47], (double)g_rs.world[12],
           (double)g_rs.world[13], (double)g_rs.world[14]);
    /* Depth range of the draw: screen z / rhw for pre-transformed vertices, clip z/w and w otherwise. */
    float zmin = 1e30f, zmax = -1e30f, wmin = 1e30f, wmax = -1e30f;
    float m[16];
    mat_mul(g_rs.world, g_rs.view, m);
    mat_mul(m, g_rs.proj, m);
    for (uint32_t i = 0; i < nv; i++) {
        float z = v[i].z, w = v[i].w;
        if (!pretransformed) {
            float cz = v[i].x * m[2] + v[i].y * m[6] + v[i].z * m[10] + m[14];
            w = v[i].x * m[3] + v[i].y * m[7] + v[i].z * m[11] + m[15];
            z = w != 0.0f ? cz / w : 0.0f;
        }
        zmin = z < zmin ? z : zmin;
        zmax = z > zmax ? z : zmax;
        wmin = w < wmin ? w : wmin;
        wmax = w > wmax ? w : wmax;
    }
    rt_log("    depth: zfunc %u z %.6f..%.6f %s %.4f..%.4f range %.3f..%.3f fogcol %08X world %.1f %.1f %.1f tex %08X",
           g_rs.rs[23], (double)zmin, (double)zmax, pretransformed ? "rhw" : "w", (double)wmin, (double)wmax,
           (double)g_rs.vp_minz, (double)g_rs.vp_maxz, g_rs.rs[34], (double)g_rs.world[12], (double)g_rs.world[13],
           (double)g_rs.world[14], g_rs.stage[0].texture ? g_rs.stage[0].texture->mem : 0u);
    if (!pretransformed && nv <= 16) {
        for (uint32_t i = 0; i < nv; i++) {
            float cz = v[i].x * m[2] + v[i].y * m[6] + v[i].z * m[10] + m[14];
            float cw = v[i].x * m[3] + v[i].y * m[7] + v[i].z * m[11] + m[15];
            rt_log("    o%u: %.2f %.2f %.2f clip z %.4f w %.4f", i, (double)v[i].x, (double)v[i].y, (double)v[i].z,
                   (double)cz, (double)cw);
        }
    }
    if (pretransformed && nv <= 8) {
        for (uint32_t i = 0; i < nv; i++)
            rt_log("    v%u: %.1f %.1f z %.4f rhw %.4f col %08X spec %08X uv %.3f %.3f", i, (double)v[i].x,
                   (double)v[i].y, (double)v[i].z, (double)v[i].w, v[i].color, v[i].spec, (double)v[i].uv[0][0],
                   (double)v[i].uv[0][1]);
    }
}

/* Unbatched draw of the game's vertices as given. */
static void draw_now(int prim, const RVertex *v, uint32_t nv, const uint16_t *idx, uint32_t ni,
                     int pretransformed, int has_normal, int has_color, int has_spec, int ntex)
{
    if (!nv)
        return;
    if (cur_trace())
        trace_draw(prim, v, nv, ni, pretransformed, has_normal, has_color, has_spec, ntex);
    Layout L;
    layout_init(&L, pretransformed, has_normal, has_color, has_spec, ntex);
    stream_begin(&L, nv, idx ? ni : 0u);
    pack_vertices(&L, v, nv, 0);
    if (idx) {
        memcpy(idx_out, idx, ni * sizeof(uint16_t));
        idx = idx_out;
    }
    submit(prim, &L, nv, idx, ni);
}


/* A (near) zero rhw makes w effectively infinite. Hardware of the era interpolates
 * colors perspective-correctly (attribute * rhw), so such primitives come out fully
 * transparent; games relied on that for overlays with rhw left as garbage/zero. */
static int rhw_invisible(int prim, const RVertex *v, uint32_t nv)
{
    float min_rhw = 1e30f, max_rhw = 0.0f;
    for (uint32_t i = 0; i < nv; i++) {
        min_rhw = v[i].w < min_rhw ? v[i].w : min_rhw;
        max_rhw = v[i].w > max_rhw ? v[i].w : max_rhw;
    }
    if (max_rhw >= 1e-6f)
        return 0;
    static int reported;
    if (reported < 8) {
        reported++;
        rt_log("dropping pre-transformed prim %d (%u verts): rhw %g..%g, color %08X", prim, nv, (double)min_rhw,
               (double)max_rhw, v[0].color);
    }
    return 1;
}

/* ---- draw batching --------------------------------------------------------
 * Consecutive triangle draws with identical render state are merged into one
 * indexed triangle list: on the Vita every draw costs a round of vitaGL/GXM
 * state setup. PUN_BATCH=0 disables it.
 */
static uint32_t batch_nv, batch_ni;
static uint32_t batch_serial;
static Layout batch_layout;
static int batch_active;

/* ---- on-screen performance overlay ----------------------------------------
 * Per-frame averages over one second: total frame time, time spent submitting
 * draws to GL (D: render_draw plus batch flushes triggered elsewhere), time
 * blocked in the buffer swap, and the rest (game code), plus the counters in
 * pc_frame. Enabled by default on the Vita; PUN_OVERLAY=1 on desktop.
 */
static struct {
    uint64_t draw_us, swap_us, frame_start;
    uint64_t last_swap_us;   /* the previous buffer swap (part of this frame's time) */
    uint32_t draws, frames;
    uint64_t acc_frame, acc_draw, acc_swap, window_start;
    uint32_t acc_draws, acc_gpu_draws;
    uint32_t gpu_draws_per_frame;
    float fps, ms_frame, ms_draw, ms_swap, ms_game;
    uint32_t draws_per_frame;
    uint64_t acc_pc[PC_COUNT];
    float avg_pc[PC_COUNT];   /* per-frame averages of pc_frame */
    int enabled;
} perf = { .enabled = -1 };
static int in_render_draw;

static void flush_batch(void)
{
    batch_active = 0;
    if (batch_ext) {
        submit_resident();
        return;
    }
#if defined(__vita__)
    if (batch_map) {
        if (batch_ni)
            submit_map();
        batch_map = NULL;
        batch_nv = batch_ni = 0;
        return;
    }
#endif
    if (!batch_ni) {   /* nothing but degenerate triangles: the vertices are dropped too */
        batch_nv = 0;
        batch_res = NULL;
        return;
    }
    /* State setters flush before changing g_rs (render_state_changing), so the
     * current state is still the batch's. */
    if (batch_res)
        submit_resident();
    else
        submit(PRIM_TRIANGLES, &batch_layout, batch_nv, idx_out, batch_ni);
    batch_nv = batch_ni = 0;
    batch_res = NULL;
}

void render_state_changing(void)
{
    /* With the pack thread, recorded draws carry their state: the render thread
     * ends its batch when a draw comes with a new state snapshot. */
    if (!g_pack_thread)
        render_flush();
    g_rs_serial++;
}

/* Draws the batch of the front end (on the thread running it). */
static void flush_local(void)
{
    if (!batch_active)
        return;
    if (in_render_draw || g_pack_thread) {
        flush_batch();
        return;
    }
    /* Flushes from EndScene, Lock, Blt, Present...: still draw submission time. */
    uint64_t t0 = fine_now();
    flush_batch();
    perf.draw_us += fine_now() - t0;
}

static void pk_flush_cmd(const void *unused)
{
    (void)unused;
    flush_local();
}

void render_flush(void)
{
    if (!g_pack_thread) {
        flush_local();
        return;
    }
    /* Whatever is recorded next goes after the draws recorded so far. */
    if (pk_pending) {
        pk_pending = 0;
        rq_exec(pk_flush_cmd, NULL, 0);
    }
}

/* ---- near-plane clipping ---------------------------------------------------
 * Vita3K clamps negative depth to 0 instead of clipping at the near plane, so
 * triangles that pass between the camera and the near plane came out in front
 * of everything (room interiors through walls, floors over floors). Triangles
 * crossing the D3D near plane (clip z = 0) are clipped here on the CPU; draws
 * entirely in front of it pass through untouched.
 */
#if defined(__vita__)
/* Bitwise equality and copy of 4x4 matrices, inline (no SceLibc calls). */
static inline int mat16_equal(const float *a, const float *b)
{
    const uint32_t *x = (const uint32_t *)(const void *)a, *y = (const uint32_t *)(const void *)b;
    uint32_t d = 0;
    for (int i = 0; i < 16; i++)
        d |= x[i] ^ y[i];
    return d == 0;
}

static inline void mat16_copy(float *d, const float *s)
{
    uint32_t *x = (uint32_t *)(void *)d;
    const uint32_t *y = (const uint32_t *)(const void *)s;
    for (int i = 0; i < 16; i++)
        x[i] = y[i];
}

/* Clip-space z of object-space vertices: z = x*c[0] + y*c[1] + z*c[2] + c[3], the
 * third column of world * view * proj. Every near-plane test of a draw needs it
 * and the transforms change between many draws: one shared copy, made again
 * when a state serial comes with other matrices, and only the 80 products that
 * column needs (the same arithmetic as mat_mul's, so the same values). */
/* Near-plane clipping on the CPU: off by default, punisher.cfg near_clip=1 turns
 * it on. It was added for an older Vita3K that clamped negative depth instead of
 * clipping (igi's render_gl.c). GXM clips clip z to [0, w] like D3D, and the
 * current Vita3K draws the first mission's alley and mission 5's courtyard the
 * same without it (walls and floors near the camera), while it cost ~13 ms of
 * the render thread's 35 a frame at 240 MHz: every draw without bounds had its
 * vertices tested, and the ones crossing went through decode and clipping. */
static int near_clip_wanted(void)
{
    static int on = -1;
    if (on < 0) {
        on = 0;
        FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
        if (f) {
            char buf[128];
            while (fgets(buf, sizeof(buf), f))
                if (!strncmp(buf, "near_clip=", 10))
                    on = buf[10] == '1';
            fclose(f);
        }
        rt_log("render: near-plane clipping on the CPU %s", on ? "on (near_clip=1)" : "off");
    }
    return on && cur_diag() != DIAG_NO_NEARCLIP;
}

static const float *clip_z_column(void)
{
    static float c[4];
    static uint32_t serial;
    static int valid;
    static float kw[16], kv[16], kp[16];   /* the matrices c was made from */
    if (!valid || serial != cur_serial()) {
        const float *w = g_rs.world, *v = g_rs.view, *p = g_rs.proj;
        if (g_pack_thread) {
            w = rs_cur.d.world;
            v = rs_cur.d.view;
            p = rs_cur.d.proj;
        }
        serial = cur_serial();
        /* Most state changes leave the transforms as they were (a texture change). */
        if (valid && mat16_equal(kw, w) && mat16_equal(kv, v) && mat16_equal(kp, p))
            return c;
        mat16_copy(kw, w);
        mat16_copy(kv, v);
        mat16_copy(kp, p);
        for (int i = 0; i < 4; i++) {
            float wv[4];
            for (int j = 0; j < 4; j++)
                wv[j] = w[i * 4 + 0] * v[0 * 4 + j] + w[i * 4 + 1] * v[1 * 4 + j] + w[i * 4 + 2] * v[2 * 4 + j] +
                        w[i * 4 + 3] * v[3 * 4 + j];
            c[i] = wv[0] * p[0 * 4 + 2] + wv[1] * p[1 * 4 + 2] + wv[2] * p[2 * 4 + 2] + wv[3] * p[3 * 4 + 2];
        }
        valid = 1;
    }
    return c;
}

static RVertex nc_lerp(const RVertex *a, const RVertex *b, float t)
{
    RVertex r;
    const float *fa = &a->x, *fb = &b->x;
    float *fr = &r.x;
    for (int i = 0; i < 7; i++)   /* x y z w nx ny nz */
        fr[i] = fa[i] + (fb[i] - fa[i]) * t;
    for (int s = 0; s < MAX_STAGES; s++)
        for (int k = 0; k < 2; k++)
            r.uv[s][k] = a->uv[s][k] + (b->uv[s][k] - a->uv[s][k]) * t;
    uint32_t c = 0, sp = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        float ca = (float)((a->color >> sh) & 0xFFu), cb = (float)((b->color >> sh) & 0xFFu);
        float sa = (float)((a->spec >> sh) & 0xFFu), sb = (float)((b->spec >> sh) & 0xFFu);
        c |= (uint32_t)(ca + (cb - ca) * t + 0.5f) << sh;
        sp |= (uint32_t)(sa + (sb - sa) * t + 0.5f) << sh;
    }
    r.color = c;
    r.spec = sp;
    return r;
}

/* Returns 1 when some vertex is behind the near plane, with the clipped triangles
 * as an indexed list: out_idx[0 .. *nidx) index the draw's vertices (below nv) and
 * the new vertices out_v[0 .. *nnew) (from nv on). Triangles in front keep their
 * vertices, so only the edges crossing the plane make new ones. */
static int near_clip_impl(int prim, const RVertex *v, uint32_t nv, const uint16_t *idx, uint32_t ni, RVertex **out_v,
                          uint32_t *nnew, const uint32_t **out_idx, uint32_t *nidx);

static int near_clip(int prim, const RVertex *v, uint32_t nv, const uint16_t *idx, uint32_t ni, RVertex **out_v,
                     uint32_t *nnew, const uint32_t **out_idx, uint32_t *nidx)
{
    PROF_RS(PROF_H_NEARCLIP);
    int r = near_clip_impl(prim, v, nv, idx, ni, out_v, nnew, out_idx, nidx);
    PROF_RS_END;
    return r;
}

static int near_clip_impl(int prim, const RVertex *v, uint32_t nv, const uint16_t *idx, uint32_t ni, RVertex **out_v,
                          uint32_t *nnew, const uint32_t **out_idx, uint32_t *nidx)
{
    static float *d;
    static uint8_t *fr;   /* 1: vertex in front of the plane (d >= 0) */
    static uint32_t d_cap;
    static RVertex *ob;
    static uint32_t *oi;
    static uint32_t ob_cap, oi_cap;
    if (nv > d_cap) {
        d_cap = nv + 1024u;
        d = realloc(d, d_cap * sizeof(float));
        fr = realloc(fr, d_cap);
    }
    const float *m = clip_z_column();
    int any = 0;
    for (uint32_t i = 0; i < nv; i++) {
        d[i] = v[i].x * m[0] + v[i].y * m[1] + v[i].z * m[2] + m[3];
        fr[i] = d[i] >= 0.0f;
        any |= d[i] < 0.0f;
    }
    if (!any)
        return 0;
    uint32_t n = idx ? ni : nv;
    uint32_t tris = prim == PRIM_TRIANGLES ? n / 3u : (n >= 3u ? n - 2u : 0u);
    if (tris * 2u > ob_cap) {   /* a clipped triangle makes at most 2 new vertices */
        ob_cap = tris * 2u + 1024u;
        ob = realloc(ob, ob_cap * sizeof(RVertex));
    }
    if (tris * 6u > oi_cap) {   /* and at most 2 triangles */
        oi_cap = tris * 6u + 1024u;
        oi = realloc(oi, oi_cap * sizeof(uint32_t));
    }
    uint32_t no = 0, nn = 0;
    for (uint32_t t = 0; t < tris; t++) {
        uint32_t k[3];
        if (prim == PRIM_TRIANGLES) {
            k[0] = t * 3u; k[1] = t * 3u + 1u; k[2] = t * 3u + 2u;
        } else if (prim == PRIM_TRIANGLE_STRIP) {
            k[0] = t; k[1] = (t & 1u) ? t + 2u : t + 1u; k[2] = (t & 1u) ? t + 1u : t + 2u;
        } else {
            k[0] = 0; k[1] = t + 1u; k[2] = t + 2u;
        }
        uint32_t vi[3];
        for (int j = 0; j < 3; j++) {
            vi[j] = idx ? idx[k[j]] : k[j];
            if (vi[j] >= nv)
                vi[j] = nv - 1u;
        }
        uint32_t f = fr[vi[0]] | (uint32_t)fr[vi[1]] << 1 | (uint32_t)fr[vi[2]] << 2;
        if (f == 7u) {          /* in front: as is */
            oi[no++] = vi[0];
            oi[no++] = vi[1];
            oi[no++] = vi[2];
            continue;
        }
        if (f == 0u)            /* behind */
            continue;
        uint32_t poly[4];
        int np = 0;
        for (int j = 0; j < 3; j++) {
            uint32_t a = vi[j], b = vi[(j + 1) % 3];
            if (fr[a])
                poly[np++] = a;
            if (fr[a] != fr[b]) {
                float da = d[a], db = d[b];
                ob[nn] = nc_lerp(&v[a], &v[b], da / (da - db));
                poly[np++] = nv + nn++;
            }
        }
        for (int j = 1; j + 1 < np; j++) {
            oi[no++] = poly[0];
            oi[no++] = poly[j];
            oi[no++] = poly[j + 1];
        }
    }
    *out_v = ob;
    *nnew = nn;
    *out_idx = oi;
    *nidx = no;
    return 1;
}
#endif

static void batch_draw_impl(int prim, const RVertex *v, uint32_t nv, const uint16_t *idx, uint32_t ni,
                            int pretransformed, int has_normal, int has_color, int has_spec, int ntex);

static float bounds_lo[3], bounds_hi[3];
static int bounds_valid;

void render_set_bounds(const float *lo, const float *hi)
{
    bounds_valid = lo && hi;
    if (bounds_valid) {
        memcpy(bounds_lo, lo, sizeof(bounds_lo));
        memcpy(bounds_hi, hi, sizeof(bounds_hi));
    }
}

#if defined(__vita__)
/* True when the whole bounding box is in front of the near plane. */
static int bounds_in_front(void)
{
    if (!bounds_valid)
        return 0;
    const float *m = clip_z_column();
    for (int c = 0; c < 8; c++) {
        float x = (c & 1) ? bounds_hi[0] : bounds_lo[0], y = (c & 2) ? bounds_hi[1] : bounds_lo[1];
        float z = (c & 4) ? bounds_hi[2] : bounds_lo[2];
        if (x * m[0] + y * m[1] + z * m[2] + m[3] < 0.0f)
            return 0;
    }
    return 1;
}
#endif

/* Appends `tris` triangles of a list/strip/fan (vertex numbers from `idx` if
 * set), offset by `base`, to the batch index list. Indexed strips drop their
 * degenerate triangles (two equal vertex numbers: the stitches between strips),
 * which draw nothing. */
static uint32_t append_indices_to(uint16_t *const out0, int prim, const uint16_t *idx, uint32_t tris,
                                  uint32_t base)
{
    uint16_t *out = out0;
    const uint16_t bo = (uint16_t)base;
    if (prim == PRIM_TRIANGLES) {
        const uint32_t n = tris * 3u;
        if (idx) {
            for (uint32_t i = 0; i < n; i++)
                out[i] = (uint16_t)(bo + idx[i]);
        } else {
            for (uint32_t i = 0; i < n; i++)
                out[i] = (uint16_t)(bo + i);
        }
        out += n;
    } else if (prim == PRIM_TRIANGLE_STRIP) {
        if (idx) {
            /* Alternate winding so every triangle keeps the strip's orientation. */
            uint32_t p0 = idx[0], p1 = idx[1];
            for (uint32_t t = 0; t < tris; t++) {
                const uint32_t p2 = idx[t + 2u];
                if (p0 != p1 && p1 != p2 && p0 != p2) {
                    out[0] = (uint16_t)(bo + ((t & 1u) ? p1 : p0));
                    out[1] = (uint16_t)(bo + ((t & 1u) ? p0 : p1));
                    out[2] = (uint16_t)(bo + p2);
                    out += 3;
                }
                p0 = p1;
                p1 = p2;
            }
        } else {
            for (uint32_t t = 0; t < tris; t++) {
                out[0] = (uint16_t)(bo + ((t & 1u) ? t + 1u : t));
                out[1] = (uint16_t)(bo + ((t & 1u) ? t : t + 1u));
                out[2] = (uint16_t)(bo + t + 2u);
                out += 3;
            }
        }
    } else {
        const uint32_t c0 = idx ? idx[0] : 0u;
        for (uint32_t t = 0; t < tris; t++) {
            out[0] = (uint16_t)(bo + c0);
            out[1] = (uint16_t)(bo + (idx ? idx[t + 1u] : t + 1u));
            out[2] = (uint16_t)(bo + (idx ? idx[t + 2u] : t + 2u));
            out += 3;
        }
    }
    return (uint32_t)(out - out0);
}

static void append_indices(int prim, const uint16_t *idx, uint32_t tris, uint32_t base)
{
    batch_ni += append_indices_to(&idx_out[batch_ni], prim, idx, tris, base);
}

static void batch_draw(int prim, const RVertex *v, uint32_t nv, const uint16_t *idx, uint32_t ni,
                       int pretransformed, int has_normal, int has_color, int has_spec, int ntex)
{
    PROF_RS(PROF_H_BATCH);
    batch_draw_impl(prim, v, nv, idx, ni, pretransformed, has_normal, has_color, has_spec, ntex);
    PROF_RS_END;
}

/* ---- the viewport's clip of the 2D ----------------------------------------
 * Direct3D's rasterizer keeps a pre-transformed draw inside the viewport; the
 * game counts on it: its 2D clip window (f_00510870) is a viewport, and the
 * HUD's health bar is its whole picture drawn in a window as wide as the health
 * left (f_0046A4D0). GL draws the 2D with the screen's ortho, so the viewport is
 * applied here, on the CPU (no scissor: vitaGL's left the menus' sides white on
 * the console): each axis-aligned quad's corners moved to the viewport's edges,
 * its texture coordinates and colours with them (bilinear in the quad: exact for
 * a sprite). A quad of the draw that is not axis-aligned is left whole. */

/* The viewport smaller than the game's screen: its edges, in the screen's
 * pixels (centres at integers: the edges half a pixel out). */
static int vp_clip_rect(float *lx, float *ly, float *hx, float *hy)
{
    /* the draw's viewport: the pack thread's snapshot (pk_xf_cmd), or the game's now */
    const int32_t x = g_pack_thread ? rs_cur.d.vp_x : g_rs.vp_x, y = g_pack_thread ? rs_cur.d.vp_y : g_rs.vp_y;
    const int32_t w = g_pack_thread ? rs_cur.d.vp_w : g_rs.vp_w, h = g_pack_thread ? rs_cur.d.vp_h : g_rs.vp_h;
    if ((x <= 0 && y <= 0 && x + w >= rt_w && y + h >= rt_h) || w <= 0 || h <= 0)
        return 0;
    *lx = (float)x - 0.5f;
    *ly = (float)y - 0.5f;
    *hx = (float)(x + w) - 0.5f;
    *hy = (float)(y + h) - 0.5f;
    return 1;
}

static float lerp_f(float a, float b, float t) { return a + (b - a) * t; }

static uint32_t lerp_rgba(uint32_t a, uint32_t b, float t)
{
    uint32_t r = 0;
    for (int k = 0; k < 32; k += 8) {
        const float ca = (float)((a >> k) & 0xFFu), cb = (float)((b >> k) & 0xFFu);
        r |= (uint32_t)(lerp_f(ca, cb, t) + 0.5f) << k;
    }
    return r;
}

/* The vertex at (x, y) of the quad c[4] (corners: min x min y, max x min y,
 * min x max y, max x max y): its attributes bilinear between them. */
static void quad_at(const RVertex *c, float x, float y, float x0, float y0, float x1, float y1, RVertex *out)
{
    const float tx = x1 > x0 ? (x - x0) / (x1 - x0) : 0.0f, ty = y1 > y0 ? (y - y0) / (y1 - y0) : 0.0f;
    for (int st = 0; st < MAX_STAGES; st++)
        for (int k = 0; k < 2; k++)
            out->uv[st][k] = lerp_f(lerp_f(c[0].uv[st][k], c[1].uv[st][k], tx), lerp_f(c[2].uv[st][k], c[3].uv[st][k], tx), ty);
    out->color = lerp_rgba(lerp_rgba(c[0].color, c[1].color, tx), lerp_rgba(c[2].color, c[3].color, tx), ty);
    out->spec = lerp_rgba(lerp_rgba(c[0].spec, c[1].spec, tx), lerp_rgba(c[2].spec, c[3].spec, tx), ty);
    out->x = x;
    out->y = y;
}

/* The n vertices q[] of one quad (4, or 6 for two listed triangles) clipped in place. */
static void clip_quad(RVertex *q, uint32_t n, float lx, float ly, float hx, float hy)
{
    float x0 = q[0].x, x1 = q[0].x, y0 = q[0].y, y1 = q[0].y;
    for (uint32_t i = 1; i < n; i++) {
        x0 = q[i].x < x0 ? q[i].x : x0;
        x1 = q[i].x > x1 ? q[i].x : x1;
        y0 = q[i].y < y0 ? q[i].y : y0;
        y1 = q[i].y > y1 ? q[i].y : y1;
    }
    if (x0 >= lx && x1 <= hx && y0 >= ly && y1 <= hy)
        return;   /* inside */
    RVertex c[4];
    int found = 0;
    for (uint32_t i = 0; i < n; i++) {
        const int ex = q[i].x == x0 ? 0 : q[i].x == x1 ? 1 : -1, ey = q[i].y == y0 ? 0 : q[i].y == y1 ? 2 : -1;
        if (ex < 0 || ey < 0)
            return;   /* not axis-aligned */
        c[ex + ey] = q[i];
        found |= 1 << (ex + ey);
    }
    if (found != 15)
        return;
    const float cx0 = x0 < lx ? lx : x0 > hx ? hx : x0, cx1 = x1 > hx ? hx : x1 < lx ? lx : x1;
    const float cy0 = y0 < ly ? ly : y0 > hy ? hy : y0, cy1 = y1 > hy ? hy : y1 < ly ? ly : y1;
    for (uint32_t i = 0; i < n; i++) {
        const float x = q[i].x == x0 ? cx0 : cx1, y = q[i].y == y0 ? cy0 : cy1;
        quad_at(c, x, y, x0, y0, x1, y1, &q[i]);
    }
}

/* A pre-transformed draw's quads clipped to the viewport: a copy of v (v itself
 * when there is nothing to clip or no quads to find). */
static const RVertex *vp_clip_2d(int prim, const RVertex *v, uint32_t nv, const uint16_t *idx, uint32_t ni)
{
    static RVertex *buf;
    static uint32_t cap;
    float lx, ly, hx, hy;
    if (!vp_clip_rect(&lx, &ly, &hx, &hy))
        return v;
    uint32_t group;
    if ((prim == PRIM_TRIANGLE_STRIP || prim == PRIM_TRIANGLE_FAN) && !idx && nv == 4u)
        group = 4u;
    else if (prim == PRIM_TRIANGLES && idx && nv % 4u == 0u && ni == nv / 4u * 6u)
        group = 4u;
    else if (prim == PRIM_TRIANGLES && !idx && nv % 6u == 0u)
        group = 6u;
    else
        return v;
    if (idx)   /* each quad's triangles within its four vertices */
        for (uint32_t i = 0; i < ni; i++)
            if (idx[i] / 4u != i / 6u)
                return v;
    if (nv > cap) {
        RVertex *nb = realloc(buf, (size_t)nv * sizeof(RVertex));
        if (!nb)
            return v;
        buf = nb;
        cap = nv;
    }
    memcpy(buf, v, (size_t)nv * sizeof(RVertex));
    for (uint32_t i = 0; i < nv; i += group)
        clip_quad(buf + i, group, lx, ly, hx, hy);
    return buf;
}

static void batch_draw_impl(int prim, const RVertex *v, uint32_t nv, const uint16_t *idx, uint32_t ni,
                            int pretransformed, int has_normal, int has_color, int has_spec, int ntex)
{
    if (!nv)
        return;
    if (pretransformed)
        v = vp_clip_2d(prim, v, nv, idx, ni);
    if (pretransformed && rhw_invisible(prim, v, nv))
        return;
    if ((cur_diag() == DIAG_NO_SCREEN && pretransformed) || (cur_diag() == DIAG_NO_3D && !pretransformed))
        return;
    if (batch_enabled < 0) {
        const char *e = getenv("PUN_BATCH");
        batch_enabled = !(e && e[0] == '0');
    }
    /* Vertices made by near-plane clipping, drawn after the draw's own (nex of them). */
    const RVertex *ex = NULL;
    uint32_t nex = 0;
#if defined(__vita__)
    if (!pretransformed && near_clip_wanted() && !bounds_in_front() &&
        (prim == PRIM_TRIANGLES || prim == PRIM_TRIANGLE_STRIP || prim == PRIM_TRIANGLE_FAN)) {
        RVertex *cv;
        const uint32_t *ci;
        uint32_t cn, cni;
        if (near_clip(prim, v, nv, idx, ni, &cv, &cn, &ci, &cni)) {
            if (!cni)
                return;
            if (batch_enabled && cur_diag() != DIAG_NO_BATCH && nv + cn <= BATCH_MAX_V && cni <= BATCH_MAX_I &&
                !cur_trace()) {
                /* Indexed: the draw's vertices plus the new ones. */
                static uint16_t *ci16;
                static uint32_t ci16_cap;
                if (cni > ci16_cap) {
                    ci16_cap = cni + 1024u;
                    ci16 = realloc(ci16, ci16_cap * sizeof(uint16_t));
                }
                for (uint32_t i = 0; i < cni; i++)
                    ci16[i] = (uint16_t)ci[i];
                ex = cv;
                nex = cn;
                idx = ci16;
                ni = cni;
            } else {
                /* A plain triangle list, as the clipper's output used to be. */
                static RVertex *flat;
                static uint32_t flat_cap;
                if (cni > flat_cap) {
                    flat_cap = cni + 1024u;
                    flat = realloc(flat, flat_cap * sizeof(RVertex));
                }
                for (uint32_t i = 0; i < cni; i++)
                    flat[i] = ci[i] < nv ? v[ci[i]] : cv[ci[i] - nv];
                v = flat;
                nv = cni;
                idx = NULL;
                ni = 0;
            }
            prim = PRIM_TRIANGLES;
        }
    }
#endif
    uint32_t n = idx ? ni : nv;
    int batchable = batch_enabled && cur_diag() != DIAG_NO_BATCH &&
                    (prim == PRIM_TRIANGLES || prim == PRIM_TRIANGLE_STRIP || prim == PRIM_TRIANGLE_FAN);
    uint32_t tris = prim == PRIM_TRIANGLES ? n / 3u : (n >= 3u ? n - 2u : 0u);
    if (!nex && (!batchable || nv > BATCH_MAX_V || tris * 3u > BATCH_MAX_I || cur_trace())) {
        flush_local();
        draw_now(prim, v, nv, idx, ni, pretransformed, has_normal, has_color, has_spec, ntex);
        return;
    }
    if (!tris)
        return;
    const Layout *bl = &batch_layout;
    if (batch_active &&
        (batch_res || BATCH_MAPPED || batch_nv + nv + nex > vtx_cap || batch_ni + tris * 3u > idx_cap || bl->pretransformed != pretransformed ||
         bl->has_normal != has_normal || bl->has_color != has_color || bl->has_spec != has_spec || bl->ntex != ntex ||
         cur_serial() != batch_serial))
        flush_local();
    if (!batch_active) {
        batch_active = 1;
        batch_serial = cur_serial();
        layout_init(&batch_layout, pretransformed, has_normal, has_color, has_spec, ntex);
        stream_begin(&batch_layout, nv + nex, tris * 3u);
        batch_nv = batch_ni = 0;
    }
    /* Same state as the batch start, so the layout (active stages, uv sets) holds. */
    uint32_t base = batch_nv;
    pack_vertices(&batch_layout, v, nv, base);
    if (nex)
        pack_vertices(&batch_layout, ex, nex, base + nv);
    batch_nv += nv + nex;
    append_indices(prim, idx, tris, base);
}

/* ---- static vertex buffers in GPU memory ----------------------------------
 * Vertex buffers the game leaves unchanged are uploaded once to a GL buffer
 * object with every attribute they have; their draws then only send indices
 * (no decode, packing, index scan or per-draw vertex copy in vitaGL). Draws
 * that could cross the near plane still take the CPU path (near_clip).
 */
typedef struct VBGL {
    GLuint buf;
    uint32_t gen, count;
    int has_normal, has_color, has_spec, ntex;
    size_t off_col, off_nrm, off_fog, off_uv[MAX_STAGES];
    float lo[3], hi[3];   /* object-space bounds */
} VBGL;

void render_vb_release(void **slot)
{
    VBGL *g = *slot;
    if (!g)
        return;
    render_flush();
    GLuint b = g->buf;
    glDeleteBuffers(1, &b);
    free(g);
    *slot = NULL;
}

static VBGL *vb_upload(void **slot, uint32_t gen, const RVertex *v, uint32_t count, int has_normal, int has_color,
                       int has_spec, int ntex)
{
    VBGL *g = *slot;
    if (g && g->gen == gen && g->count == count && g->has_normal == has_normal && g->has_color == has_color &&
        g->has_spec == has_spec && g->ntex == ntex)
        return g;
    if (!g) {
        g = calloc(1, sizeof(*g));
        GLuint b;
        glGenBuffers(1, &b);
        g->buf = b;
        *slot = g;
    }
    g->gen = gen;
    g->count = count;
    g->has_normal = has_normal;
    g->has_color = has_color;
    g->has_spec = has_spec;
    g->ntex = ntex;
    size_t n = count, o = n * 12u;
    g->off_col = o;
    o += has_color ? n * 4u : 0u;
    g->off_nrm = o;
    o += has_normal ? n * 12u : 0u;
    g->off_fog = o;
    o += has_spec ? n * 4u : 0u;
    for (int s = 0; s < MAX_STAGES; s++) {
        g->off_uv[s] = o;
        o += s < ntex ? n * 8u : 0u;
    }
    uint8_t *data = malloc(o);
    float *pos = (float *)data;
    for (int k = 0; k < 3; k++) {
        g->lo[k] = 1e30f;
        g->hi[k] = -1e30f;
    }
    for (uint32_t i = 0; i < count; i++) {
        const float *p = &v[i].x;
        for (int k = 0; k < 3; k++) {
            pos[i * 3u + (uint32_t)k] = p[k];
            g->lo[k] = p[k] < g->lo[k] ? p[k] : g->lo[k];
            g->hi[k] = p[k] > g->hi[k] ? p[k] : g->hi[k];
        }
        if (has_color)
            memcpy(data + g->off_col + i * 4u, &v[i].color, 4);
        if (has_normal)
            memcpy(data + g->off_nrm + i * 12u, &v[i].nx, 12);
        if (has_spec) {
            float f = (float)(v[i].spec >> 24) * (1.0f / 255.0f);
            memcpy(data + g->off_fog + i * 4u, &f, 4);
        }
        for (int s = 0; s < MAX_STAGES && s < ntex; s++)
            memcpy(data + g->off_uv[s] + i * 8u, v[i].uv[s], 8);
    }
    glBindBuffer(GL_ARRAY_BUFFER, g->buf);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)o, data, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    free(data);
    PCR[PC_TEX_BYTES] += o;
    return g;
}

#if defined(__vita__)
/* True when every corner of the bounds is in front of the near plane (clip z >= 0). */
static int vb_in_front(const VBGL *g)
{
    const float *m = clip_z_column();
    for (int c = 0; c < 8; c++) {
        float x = (c & 1) ? g->hi[0] : g->lo[0], y = (c & 2) ? g->hi[1] : g->lo[1], z = (c & 4) ? g->hi[2] : g->lo[2];
        if (x * m[0] + y * m[1] + z * m[2] + m[3] < 0.0f)
            return 0;
    }
    return 1;
}
#endif

int render_draw_vb(void **slot, uint32_t gen, const RVertex *all, uint32_t count, uint32_t start, int prim,
                   uint32_t nv, const uint16_t *idx, uint32_t ni, int has_normal, int has_color, int has_spec,
                   int ntex)
{
    /* Off by default: unbatched buffer-object draws raised the GPU draw count
     * and cost more in vitaGL than the packing they saved (diagnostic mode 13).
     * Not with the pack thread (the game thread would draw past its batches). */
    if (g_pack_thread || cur_diag() != DIAG_VBO || cur_diag() == DIAG_ZERO_UV || cur_diag() == DIAG_NO_3D ||
        cur_diag() == DIAG_NO_COMPACT || cur_trace() || !nv || start + nv > count)
        return 0;
    if (prim != PRIM_TRIANGLES && prim != PRIM_TRIANGLE_STRIP && prim != PRIM_TRIANGLE_FAN)
        return 0;
    if (in_render_draw)
        return 0;
    PROF_RS(PROF_H_TEXTURE);
    VBGL *g = vb_upload(slot, gen, all, count, has_normal, has_color, has_spec, ntex);
    PROF_RS_END;
#if defined(__vita__)
    if (near_clip_wanted() && !vb_in_front(g))
        return 0;
#endif
    Layout L;
    layout_init(&L, 0, has_normal, has_color, has_spec, ntex);
    L.use_color = has_color;
#if defined(__vita__)
    if (L.use_fog)
        return 0;   /* the fog coordinate must follow uv0 (layout_init): not in these arrays */
#endif
    flush_local();
    uint64_t t0 = fine_now_fe();
    perf.draws++;
    DrawArrays A;
    rt_fill_small((uint8_t *)&A, 0, sizeof(A));
    A.vbo = g->buf;
    A.pos = (const void *)(uintptr_t)(start * 12u);
    A.col = (const void *)(g->off_col + start * 4u);
    A.nrm = (const void *)(g->off_nrm + start * 12u);
    A.fog = (const void *)(g->off_fog + start * 4u);
    for (int s = 0; s < MAX_STAGES; s++) {
        int k = L.uv_src[s] < 0 ? 0 : L.uv_src[s];
        A.uv[s] = (const void *)(g->off_uv[k] + start * 8u);
    }
    static uint16_t *ib;
    static uint32_t ib_cap;
    const uint16_t *ip = idx;
    if (idx && ((uintptr_t)idx & 1u)) {
        if (ni > ib_cap) {
            ib_cap = ni + 1024u;
            ib = realloc(ib, ib_cap * sizeof(uint16_t));
        }
        memcpy(ib, idx, ni * sizeof(uint16_t));
        ip = ib;
    }
    submit_arrays(prim, &L, nv, ip, ni, &A);
    perf.draw_us += fine_now_fe() - t0;
    return 1;
}

/* ---- guest-layout fast path ------------------------------------------------ */

static uint32_t d3dcolor_rgba(uint32_t argb)
{
    return (argb & 0xFF00FF00u) | ((argb & 0xFFu) << 16) | ((argb >> 16) & 0xFFu);
}

/* Same as pack_vertices, reading the game's vertex layout directly, into d0. */
static void pack_guest_to(uint8_t *d0, const Layout *L, const GuestVerts *g, uint32_t nv)
{
    PROF_RS(PROF_H_PACK);
    const uint8_t *vb = g->base;
    const uint32_t stride = g->stride;
    const uint32_t *src = g->src;
    const uint32_t st = L->stride;
    uint8_t *d = d0;
    /* The terrain's layout (pre-transformed, colour, desktop fog factor, one
     * texture coordinate set): one pass over the vertices. */
    const uint32_t fog = L->use_fog ? 1u : 0u;
    /* Fog factor before uv0 (desktop) or after it (Vita): word indices. */
    const uint32_t fi = L->off_fog / 4u, ui = L->off_uv[0] / 4u;
    int one_uv = L->uv_src[0] == 0 && g->uv_bytes[0] == 8u && (fog ? (fi == 5u && ui == 6u) || (ui == 5u && fi == 7u) : ui == 5u);
    for (int s = 1; s < MAX_STAGES; s++)
        one_uv &= L->uv_src[s] < 0;
    if (L->pretransformed && !src && L->use_color && g->has_color && !L->has_normal && L->off_col == 16u &&
        (!fog || g->has_spec) && st == 28u + 4u * fog && one_uv &&
        (((uintptr_t)vb | stride | g->uv_off[0]) & 3u) == 0) {
        const uint32_t col = g->col_off, spec = g->spec_off, uv = g->uv_off[0];
        float *p = (float *)d;
        for (uint32_t i = 0; i < nv; i++, p += 7u + fog, vb += stride) {
            uint32_t c;
            memcpy(&c, vb + col, 4);
            /* Word-aligned here: direct float loads (memcpy into an array went
             * through the stack, which cost more than the division). */
            const float *v = (const float *)(const void *)vb, *t = (const float *)(const void *)(vb + uv);
            float w = v[3] != 0.0f ? 1.0f / v[3] : 1.0f;
            p[0] = v[0] * w;
            p[1] = v[1] * w;
            p[2] = v[2] * w;
            p[3] = w;
            ((uint32_t *)p)[4] = d3dcolor_rgba(c);
            if (fog) {
                uint32_t s;
                memcpy(&s, vb + spec, 4);
                p[fi] = (float)(s >> 24) * (1.0f / 255.0f);
            }
            p[ui] = t[0];
            p[ui + 1u] = t[1];
        }
        PROF_RS_END;
        return;
    }
    /* The objects' layout (position, normal, one or two texture coordinate sets
     * of two floats, no colour or fog): one pass, the attributes copied as words. */
    if (!L->pretransformed && L->has_normal && !L->use_color && !L->use_fog && L->off_nrm == 12u &&
        L->uv_src[0] >= 0 && L->off_uv[0] == 24u && g->uv_bytes[L->uv_src[0]] == 8u &&
        (L->uv_src[1] < 0 ? st == 32u : L->off_uv[1] == 32u && st == 40u && g->uv_bytes[L->uv_src[1]] == 8u) &&
        (((uintptr_t)vb | stride | g->nrm_off | g->uv_off[L->uv_src[0]] |
          (L->uv_src[1] < 0 ? 0u : g->uv_off[L->uv_src[1]])) & 3u) == 0) {
        const uint32_t no = g->nrm_off / 4u, u0 = g->uv_off[L->uv_src[0]] / 4u;
        const int two = L->uv_src[1] >= 0;
        const uint32_t u1 = two ? g->uv_off[L->uv_src[1]] / 4u : 0u;
        uint32_t *p = (uint32_t *)(void *)d0;
        const uint32_t n = st / 4u;
#if defined(__arm__) && defined(__ARM_NEON)
        if (no == 3u && u0 == 6u && (!two || u1 == 8u)) {
            /* position, normal and the texture coordinates are the first 8 (10) words of the vertex as
             * the game has them: two (and a half) vector copies */
            for (uint32_t i = 0; i < nv; i++, p += n) {
                const uint32_t *s = (const uint32_t *)(const void *)(vb + (size_t)(src ? src[i] : i) * stride);
                vst1q_u32(p, vld1q_u32(s));
                vst1q_u32(p + 4, vld1q_u32(s + 4));
                if (two)
                    vst1_u32(p + 8, vld1_u32(s + 8));
            }
            PROF_RS_END;
            return;
        }
#endif
        for (uint32_t i = 0; i < nv; i++, p += n) {
            const uint32_t *s = (const uint32_t *)(const void *)(vb + (size_t)(src ? src[i] : i) * stride);
            p[0] = s[0];
            p[1] = s[1];
            p[2] = s[2];
            p[3] = s[no];
            p[4] = s[no + 1u];
            p[5] = s[no + 2u];
            p[6] = s[u0];
            p[7] = s[u0 + 1u];
            if (two) {
                p[8] = s[u1];
                p[9] = s[u1 + 1u];
            }
        }
        PROF_RS_END;
        return;
    }
    if (L->pretransformed) {
        for (uint32_t i = 0; i < nv; i++, d += st) {
            float v[4];
            memcpy(v, vb + (size_t)(src ? src[i] : i) * stride, 16);
            float w = v[3] != 0.0f ? 1.0f / v[3] : 1.0f;
            float *p = (float *)d;
            p[0] = v[0] * w;
            p[1] = v[1] * w;
            p[2] = v[2] * w;
            p[3] = w;
        }
    } else {
        for (uint32_t i = 0; i < nv; i++, d += st)
            memcpy(d, vb + (size_t)(src ? src[i] : i) * stride, 12);
    }
    if (L->use_color) {
        const uint32_t off = g->col_off;
        d = d0 + L->off_col;
        if (!g->has_color) {   /* pre-transformed without diffuse: white */
            for (uint32_t i = 0; i < nv; i++, d += st)
                *(uint32_t *)d = 0xFFFFFFFFu;
        } else {
            for (uint32_t i = 0; i < nv; i++, d += st) {
                uint32_t v;
                memcpy(&v, vb + (size_t)(src ? src[i] : i) * stride + off, 4);
                *(uint32_t *)d = d3dcolor_rgba(v);
            }
        }
    }
    if (L->has_normal) {
        const uint32_t off = g->nrm_off;
        d = d0 + L->off_nrm;
        for (uint32_t i = 0; i < nv; i++, d += st)
            memcpy(d, vb + (size_t)(src ? src[i] : i) * stride + off, 12);
    }
    if (L->use_fog) {
        const uint32_t off = g->spec_off;
        d = d0 + L->off_fog;
        for (uint32_t i = 0; i < nv; i++, d += st) {
            uint32_t v;
            memcpy(&v, vb + (size_t)(src ? src[i] : i) * stride + off, 4);
            *(float *)d = (float)(v >> 24) * (1.0f / 255.0f);
        }
    }
    for (int s = 0; s < MAX_STAGES; s++) {
        int k = L->uv_src[s];
        if (k < 0)
            continue;
        const uint32_t off = g->uv_off[k];
        d = d0 + L->off_uv[s];
        if (g->uv_bytes[k] == 8u) {
            for (uint32_t i = 0; i < nv; i++, d += st)
                memcpy(d, vb + (size_t)(src ? src[i] : i) * stride + off, 8);
        } else {
            for (uint32_t i = 0; i < nv; i++, d += st) {
                memcpy(d, vb + (size_t)(src ? src[i] : i) * stride + off, 4);
                ((float *)d)[1] = 0.0f;
            }
        }
    }
    PROF_RS_END;
}

static void pack_guest(const Layout *L, const GuestVerts *g, uint32_t nv, uint32_t base)
{
    pack_guest_to(vtx + (size_t)base * L->stride, L, g, nv);
}

int render_draw_guest(int prim, const GuestVerts *g, uint32_t nv, const uint16_t *idx, uint32_t ni)
{
    if (!nv || cur_trace() || cur_diag() == DIAG_NO_3D || cur_diag() == DIAG_NO_BATCH ||
        cur_diag() == DIAG_ZERO_UV)
        return 0;
    if (prim != PRIM_TRIANGLES && prim != PRIM_TRIANGLE_STRIP && prim != PRIM_TRIANGLE_FAN)
        return 0;
    float lx, ly, hx, hy;
    if (g->pretransformed && vp_clip_rect(&lx, &ly, &hx, &hy))
        return 0;   /* the general path clips it to the viewport (vp_clip_2d) */
    uint32_t n = idx ? ni : nv;
    uint32_t tris = prim == PRIM_TRIANGLES ? n / 3u : (n >= 3u ? n - 2u : 0u);
    if (nv > BATCH_MAX_V || tris * 3u > BATCH_MAX_I)
        return 0;
    if (batch_enabled < 0) {
        const char *e = getenv("PUN_BATCH");
        batch_enabled = !(e && e[0] == '0');
    }
    if (!batch_enabled)
        return 0;
    if (g->pretransformed) {
        if (cur_diag() == DIAG_NO_SCREEN)
            return 1;
        /* rhw_invisible: all rhw ~0 means the primitive is fully transparent. */
        float max_rhw = 0.0f;
        for (uint32_t i = 0; i < nv; i++) {
            float w;
            memcpy(&w, g->base + (size_t)(g->src ? g->src[i] : i) * g->stride + 12u, 4);
            max_rhw = w > max_rhw ? w : max_rhw;
        }
        if (max_rhw < 1e-6f)
            return 1;
    }
#if defined(__vita__)
    if (!g->pretransformed && near_clip_wanted()) {
        /* Any vertex behind the near plane: the general path clips on the CPU. */
        PROF_RS(PROF_H_NEARCLIP);
        const float *m = clip_z_column();
        int behind = 0;
        /* Every corner of the vertices' bounds in front: so is every vertex. */
        int all_front = g->has_bounds;
        for (int k = 0; k < 8 && all_front; k++) {
            float x = (k & 1) ? g->hi[0] : g->lo[0], y = (k & 2) ? g->hi[1] : g->lo[1];
            float z = (k & 4) ? g->hi[2] : g->lo[2];
            all_front = x * m[0] + y * m[1] + z * m[2] + m[3] >= 0.0f;
        }
        for (uint32_t i = 0; i < nv && !all_front; i++) {
            float x[3];
            memcpy(x, g->base + (size_t)(g->src ? g->src[i] : i) * g->stride, 12);
            behind |= x[0] * m[0] + x[1] * m[1] + x[2] * m[2] + m[3] < 0.0f;
        }
        PROF_RS_END;
        if (behind)
            return 0;
    }
#endif
    uint64_t t0 = fine_now_fe();
    PROF_RS(PROF_H_BATCH);
    if (tris) {
        const Layout *bl = &batch_layout;
        if (batch_active &&
            (batch_res || BATCH_MAPPED || batch_nv + nv > vtx_cap || batch_ni + tris * 3u > idx_cap ||
             bl->pretransformed != g->pretransformed ||
             bl->has_normal != g->has_normal || bl->has_color != g->has_color || bl->has_spec != g->has_spec ||
             bl->ntex != g->ntex || cur_serial() != batch_serial))
            flush_local();
        if (!batch_active) {
            batch_active = 1;
            batch_serial = cur_serial();
            layout_init(&batch_layout, g->pretransformed, g->has_normal, g->has_color, g->has_spec, g->ntex);
            stream_begin(&batch_layout, nv, tris * 3u);
            batch_nv = batch_ni = 0;
        }
        uint32_t base = batch_nv;
        pack_guest(&batch_layout, g, nv, base);
        batch_nv += nv;
        append_indices(prim, idx, tris, base);
    }
    PROF_RS_END;
    if (!g_pack_thread) {   /* the game thread counts recorded draws */
        perf.draw_us += fine_now() - t0;
        perf.draws++;
    }
    return 1;
}

/* ---- pre-transformed vertex buffers drawn several times per lock -----------
 * The terrain fills one pre-transformed vertex buffer per frame and draws it
 * with one indexed draw per texture batch, each referencing vertices spread
 * over the whole buffer. Rather than scanning, compacting and packing the
 * referenced vertices for every draw, the range is packed once per lock (and
 * layout) and every draw only copies its indices. */
static struct {
    uint32_t lock_id, start, nv, frame;
    Layout L;
    uint8_t *data;
    int valid;
} dyn;
#if defined(__vita__)
static void dyn_invalidate(void) { dyn.valid = 0; }
#endif
#if !defined(__vita__)
static uint8_t *dyn_heap;
static size_t dyn_heap_bytes;
static uint16_t *dyn_idx_heap;
static uint32_t dyn_idx_cap;
#endif

static int layout_equal(const Layout *a, const Layout *b)
{
    const uint32_t *x = (const uint32_t *)(const void *)a, *y = (const uint32_t *)(const void *)b;
    uint32_t d = 0;
    for (size_t i = 0; i < sizeof(Layout) / 4u; i++)
        d |= x[i] ^ y[i];
    return d == 0;
}

/* Copies n indices and returns the largest. */
static uint32_t copy_indices_max(uint16_t *d, const uint16_t *s, uint32_t n)
{
    uint32_t i = 0, mx = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    uint16x8_t m = vdupq_n_u16(0);
    for (; i + 8u <= n; i += 8u) {
        uint16x8_t v = vld1q_u16(s + i);
        vst1q_u16(d + i, v);
        m = vmaxq_u16(m, v);
    }
    uint16x4_t m4 = vmax_u16(vget_low_u16(m), vget_high_u16(m));
    m4 = vpmax_u16(m4, m4);
    m4 = vpmax_u16(m4, m4);
    mx = vget_lane_u16(m4, 0);
#endif
    for (; i < n; i++) {
        d[i] = s[i];
        mx = s[i] > mx ? s[i] : mx;
    }
    return mx;
}

/* Packs the range for this lock and layout unless that is already done; returns 0
 * when there is no room. Vertices no draw references may hold anything. */
static int dyn_prepare(uint32_t lock_id, uint32_t start, const GuestVerts *g, uint32_t nv, const Layout *L)
{
    uint32_t frame = g_pack_thread ? rs_frame : g_frame_serial;
#if defined(__vita__)
    if (!arena_ready())
        return 0;
    frame = arena_frame;
#endif
    if (dyn.valid && dyn.lock_id == lock_id && dyn.nv == nv && dyn.frame == frame && dyn.start == start &&
        layout_equal(&dyn.L, L))
        return 1;
    dyn.valid = 0;
#if defined(__vita__)
    uint32_t vpos = (arena_vpos + 15u) & ~15u;
    if (vpos > ARENA_VTX_BYTES || (ARENA_VTX_BYTES - vpos) / L->stride < nv)
        return 0;
    dyn.data = arena_vtx[arena_seg] + vpos;
    arena_vpos = vpos + nv * L->stride;
#else
    if (streams_recorded()) {
        dyn.data = rq_data((size_t)nv * L->stride);
    } else {
        if ((size_t)nv * L->stride > dyn_heap_bytes) {
            dyn_heap_bytes = (size_t)nv * L->stride;
            free(dyn_heap);
            dyn_heap = malloc(dyn_heap_bytes);
        }
        dyn.data = dyn_heap;
    }
#endif
    pack_guest_to(dyn.data, L, g, nv);
    PCR[PC_VERTS] += nv;
    dyn.lock_id = lock_id;
    dyn.start = start;
    dyn.nv = nv;
    dyn.frame = frame;
    rt_copy_small(&dyn.L, L, sizeof(*L));
    dyn.valid = 1;
    return 1;
}

int render_draw_dynvb(uint32_t lock_id, uint32_t start, const GuestVerts *g, uint32_t nv, int prim,
                      const uint16_t *idx, uint32_t ni)
{
    if (!nv || !ni || nv > 65536u || prim != PRIM_TRIANGLES || !g->pretransformed || g->src ||
        ((uintptr_t)idx & 1u) || cur_trace() || cur_diag() != DIAG_NONE)
        return 0;
    if (batch_enabled < 0) {
        const char *e = getenv("PUN_BATCH");
        batch_enabled = !(e && e[0] == '0');
    }
    if (!batch_enabled || ni < 3u)
        return 0;
    /* rhw_invisible drops a draw whose vertices all have rhw below 1e-6: one
     * vertex of the first triangle above it shows the draw is kept, otherwise
     * the general path decides. */
    int visible = 0;
    for (int k = 0; k < 3; k++) {
        float w;
        if (idx[k] >= nv)
            return 0;
        memcpy(&w, g->base + (size_t)idx[k] * g->stride + 12u, 4);
        visible |= w >= 1e-6f;
    }
    if (!visible)
        return 0;
    /* Whatever is batched comes first, and its storage must be closed before
     * the arena is used here. */
    flush_local();
    uint64_t t0 = fine_now_fe();
    PROF_RS(PROF_H_BATCH);
    Layout L;
    layout_init(&L, 1, g->has_normal, g->has_color, g->has_spec, g->ntex);
    if (!dyn_prepare(lock_id, start, g, nv, &L)) {
        PROF_RS_END;
        return 0;
    }
    uint16_t *ip;
#if defined(__vita__)
    uint32_t ibytes = (ni * 2u + 3u) & ~3u;
    if (ibytes > ARENA_IDX_BYTES - arena_ipos) {
        PROF_RS_END;
        return 0;
    }
    ip = arena_idx[arena_seg] + arena_ipos / 2u;
#else
    if (ni > dyn_idx_cap) {
        dyn_idx_cap = ni + 4096u;
        free(dyn_idx_heap);
        dyn_idx_heap = malloc(dyn_idx_cap * sizeof(uint16_t));
    }
    ip = dyn_idx_heap;
#endif
    uint32_t tris = ni / 3u;
    if (!tris || copy_indices_max(ip, idx, tris * 3u) >= nv) {
        PROF_RS_END;
        return 0;   /* the general path clamps out-of-range indices */
    }
    DrawArrays A;
    rt_fill_small((uint8_t *)&A, 0, sizeof(A));
    A.stride = (int)L.stride;
    uintptr_t b = (uintptr_t)dyn.data;
#if defined(__vita__)
    arena_ipos += ibytes;
    A.vbo = arena_vbo;
    A.ibo = arena_ibo;
    A.vbo_data = dyn.data;
    A.ibo_data = ip;
    b = 0;
#endif
    A.pos = (const void *)b;
    A.col = (const void *)(b + L.off_col);
    A.nrm = (const void *)(b + L.off_nrm);
    A.fog = (const void *)(b + L.off_fog);
    for (int s = 0; s < MAX_STAGES; s++)
        A.uv[s] = (const void *)(b + L.off_uv[s]);
    submit_arrays(PRIM_TRIANGLES, &L, nv, ip, tris * 3u, &A);
    PCR[PC_VERTS] -= nv;   /* counted once, when packed */
    PROF_RS_END;
    if (!g_pack_thread) {   /* the game thread counts recorded draws */
        perf.draw_us += fine_now() - t0;
        perf.draws++;
    }
    return 1;
}

/* ---- resident vertex ranges ------------------------------------------------
 * Most of an alley frame's vertices (~200000 of ~250000) come from vertex
 * buffers the game does not touch between frames, yet every draw packed its
 * vertices again (and compacted its indices first). A draw of such a buffer
 * (read in place: its version `gen` says whether it changed) now packs the
 * buffer's whole range once, the same bytes pack_guest_to writes for a batch,
 * into memory the GPU reads (vitaGL's pool on the Vita, client memory on the
 * Mac); its draws then only append indices, and consecutive draws of the same
 * range and state make one GL draw. punisher.cfg gpu_vb=0 turns it off on the
 * Vita; on the desktop it is off unless PUN_GPU_VB=1 (A/B checks). Render
 * thread (pack thread) only. */
typedef struct ResEnt {
    const uint8_t *ptr;   /* guest vertices (key) */
    uint32_t nv, gen, stride;
    Layout L;
    uint8_t *data;        /* packed vertices (Vita: GPU-mapped) */
    uint32_t bytes, last; /* size, last frame drawn */
} ResEnt;
#define RES_SLOTS 4096u
/* One block reserved up front (vitaGL's allocator, when its pools run short,
 * waits for its garbage collector, which runs on this very thread: a hang),
 * handed out in 64-byte units from a list of free extents. */
#define RES_BYTES_MAX (16u << 20)
#define RES_UNIT 64u
static ResEnt *res_tab;
static uint32_t res_bytes, res_count;
/* Index lists of unchanged index buffers, converted once (16 bits, rebased on the
 * draw's first vertex, strips and fans as lists): their draws copy nothing. */
typedef struct IdxEnt {
    const uint8_t *src;   /* guest indices (key, with the rest up to prim) */
    uint32_t ni, nv, min, gen;
    uint8_t wide, prim;
    uint16_t *data;       /* the triangle list (Vita: GPU-mapped) */
    uint32_t nout, bytes, last;
} IdxEnt;
#define IDX_SLOTS 8192u
static IdxEnt *idx_tab;
static uint32_t idx_count;
static uint32_t idx_stat_draws;   /* (32 bits: a 64-bit % is a library call on the Vita) */
static uint64_t idx_stat_packs;
static uint8_t *res_pool;
#define RES_FREE_MAX 1024u
static struct { uint32_t off, len; } res_free_ext[RES_FREE_MAX];   /* sorted by offset */
static uint32_t res_nfree;
/* Freed extents the GPU may still read: back in the free list once the GPU has
 * finished the last scene that could draw them (and a few frames have gone by). */
#define RES_DEFER 512u
static struct { uint32_t off, len, frame, fence; } res_defer[RES_DEFER];
#if defined(__vita__)
/* vitaGL's scene fence: every sceGxmEndScene raises `value` and the GPU writes it
 * to `*address` once that scene's fragment work is done (vitaGL's query sync). */
extern SceGxmNotification query_fence;
/* The fence of the scene open now: what a draw recorded now is part of. */
static uint32_t res_fence_now(void)
{
    return query_fence.value + 1u;
}
static int res_fence_done(uint32_t f)
{
    return (int32_t)(*(volatile uint32_t *)query_fence.address - f) >= 0;
}
#else
static uint32_t res_fence_now(void)
{
    return 0;
}
static int res_fence_done(uint32_t f)
{
    (void)f;
    return 1;
}
#endif
static uint32_t res_ndefer;
#if defined(__vita__)
static GLuint res_vbo, res_ibo;
#endif

static int res_pool_ready(void)
{
    static int state;   /* 0 untried, 1 ready, -1 unavailable */
    if (!state) {
        state = -1;
#if defined(__vita__)
        res_pool = vglForceAlloc(RES_BYTES_MAX);
        res_vbo = rq_gen_buffer_fresh();
        res_ibo = rq_gen_buffer_fresh();
#else
        res_pool = malloc(RES_BYTES_MAX);
#endif
        if (res_pool) {
            res_free_ext[0].off = 0;
            res_free_ext[0].len = RES_BYTES_MAX;
            res_nfree = 1;
            state = 1;
        } else {
            rt_log("render: no memory for resident vertex ranges");
        }
    }
    return state > 0;
}

static uint8_t *res_alloc(uint32_t len)
{
    for (uint32_t i = 0; i < res_nfree; i++) {
        if (res_free_ext[i].len < len)
            continue;
        uint32_t off = res_free_ext[i].off;
        res_free_ext[i].off += len;
        res_free_ext[i].len -= len;
        if (!res_free_ext[i].len) {
            memmove(&res_free_ext[i], &res_free_ext[i + 1], (res_nfree - i - 1u) * sizeof(res_free_ext[0]));
            res_nfree--;
        }
        return res_pool + off;
    }
    return NULL;
}

/* Returns an extent to the free list, merged with its neighbours (0: the list is full). */
static int res_release(uint32_t off, uint32_t len)
{
    uint32_t i = 0;
    while (i < res_nfree && res_free_ext[i].off < off)
        i++;
    const int prev = i > 0 && res_free_ext[i - 1].off + res_free_ext[i - 1].len == off;
    const int next = i < res_nfree && off + len == res_free_ext[i].off;
    if (prev && next) {
        res_free_ext[i - 1].len += len + res_free_ext[i].len;
        memmove(&res_free_ext[i], &res_free_ext[i + 1], (res_nfree - i - 1u) * sizeof(res_free_ext[0]));
        res_nfree--;
    } else if (prev) {
        res_free_ext[i - 1].len += len;
    } else if (next) {
        res_free_ext[i].off = off;
        res_free_ext[i].len += len;
    } else {
        if (res_nfree == RES_FREE_MAX)
            return 0;
        memmove(&res_free_ext[i + 1], &res_free_ext[i], (res_nfree - i) * sizeof(res_free_ext[0]));
        res_free_ext[i].off = off;
        res_free_ext[i].len = len;
        res_nfree++;
    }
    return 1;
}

static void res_collect(void)
{
    uint32_t k = 0;
    for (uint32_t i = 0; i < res_ndefer; i++) {
        /* Reused only once the GPU has signalled the scene the extent was last
         * drawable in (a count of frames alone assumes how far the GPU lags);
         * the frame count stays as a floor. */
        if (rs_frame - res_defer[i].frame > 6u && res_fence_done(res_defer[i].fence) &&
            res_release(res_defer[i].off, res_defer[i].len))
            continue;
        res_defer[k++] = res_defer[i];
    }
    res_ndefer = k;
}

static uint32_t res_defer_bytes(void)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < res_ndefer; i++)
        n += res_defer[i].len;
    return n;
}
static uint32_t res_stat_draws;
static uint64_t res_stat_packs, res_stat_verts, res_stat_evict;

static int res_wanted(void)
{
    static int on = -1;
    if (on < 0) {
        /* Off on the desktop unless PUN_GPU_VB=1: nothing needs it there, the
         * ranges are client arrays (GL copies them at every draw), and with it
         * gameplay.sh's mission load took 16-23 s against 8-9 (its gameplay
         * segment the same: 8.6 ms average, p95 9.8). */
#if defined(__vita__)
        on = 1;
#else
        on = 0;
#endif
        const char *e = getenv("PUN_GPU_VB");
        if (e)
            on = e[0] != '0';
#if defined(__vita__)
        FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
        if (f) {
            char buf[128];
            while (fgets(buf, sizeof(buf), f))
                if (!strncmp(buf, "gpu_vb=", 7))
                    on = buf[7] != '0';
            fclose(f);
        }
#endif
        rt_log("render: resident vertex ranges %s", on ? "on" : "off");
    }
    return on;
}

/* Memory the GPU may still read goes back to the pool a few frames later. */
static void res_defer_ext(uint8_t *p, uint32_t len)
{
    /* (a full deferral list leaks the extent until the pool is gone: not seen) */
    if (res_ndefer < RES_DEFER) {
        res_defer[res_ndefer].off = (uint32_t)(p - res_pool);
        res_defer[res_ndefer].len = len;
        res_defer[res_ndefer].frame = rs_frame;
        res_defer[res_ndefer].fence = res_fence_now();
        res_ndefer++;
    }
}

static void res_free_data(ResEnt *e)
{
    if (batch_active && batch_res == e)
        flush_local();   /* (its draws read this memory) */
    res_defer_ext(e->data, e->bytes);
    res_bytes -= e->bytes;
    res_count--;
    e->ptr = NULL;
    e->data = NULL;
}

static void idx_free_data(IdxEnt *e)
{
    if (batch_active && (batch_ext == e || BATCH_MAP_EXT_IS(e)))
        flush_local();   /* (its draw reads this list) */
    res_defer_ext((uint8_t *)e->data, e->bytes);
    res_bytes -= e->bytes;
    idx_count--;
    e->src = NULL;
    e->data = NULL;
}

/* Room for `need` more bytes: the ranges not drawn for the longest go (none drawn
 * in the last two frames is kept out of it); their memory comes back a few frames
 * later (res_collect). */
static int res_make_room(uint32_t need)
{
    while (res_bytes + res_defer_bytes() + need > RES_BYTES_MAX) {
        ResEnt *old = NULL;
        IdxEnt *oldi = NULL;
        for (uint32_t i = 0; res_tab && i < RES_SLOTS; i++)
            if (res_tab[i].ptr && rs_frame - res_tab[i].last > 2u && (!old || res_tab[i].last < old->last))
                old = &res_tab[i];
        for (uint32_t i = 0; idx_tab && i < IDX_SLOTS; i++)
            if (idx_tab[i].src && rs_frame - idx_tab[i].last > 2u && (!oldi || idx_tab[i].last < oldi->last))
                oldi = &idx_tab[i];
        if (oldi && (!old || oldi->last < old->last)) {
            idx_free_data(oldi);
        } else if (old) {
            res_free_data(old);
        } else {
            return 0;
        }
        res_stat_evict++;
    }
    return 1;
}

static ResEnt *res_get(const GuestVerts *g, uint32_t gen, uint32_t nv, const Layout *L)
{
    if (!res_tab) {
        res_tab = calloc(RES_SLOTS, sizeof(ResEnt));
        if (!res_tab)
            return NULL;
    }
    if (!res_pool_ready())
        return NULL;
    if (res_ndefer)
        res_collect();
    uint32_t h = ((uint32_t)(uintptr_t)g->base * 0x9E3779B1u ^ nv * 0x85EBCA6Bu ^ (uint32_t)L->stride * 0xC2B2AE35u) &
                 (RES_SLOTS - 1u);
    ResEnt *stale = NULL, *empty = NULL;
    for (uint32_t probe = 0; probe < 16u; probe++) {
        ResEnt *e = &res_tab[(h + probe) & (RES_SLOTS - 1u)];
        if (!e->ptr) {
            if (!empty)
                empty = e;
            continue;
        }
        if (e->ptr == g->base && e->nv == nv && e->stride == g->stride && layout_equal(&e->L, L)) {
            if (e->gen == gen) {
                e->last = rs_frame;
                return e;
            }
            if (!stale)
                stale = e;   /* the buffer was written: packed again below */
        }
    }
    ResEnt *e = stale ? stale : empty;
    if (!e)
        return NULL;   /* (a full neighbourhood: the draw packs as before) */
    const uint32_t bytes = (nv * L->stride + RES_UNIT - 1u) & ~(RES_UNIT - 1u);
    if (e->ptr)
        res_free_data(e);
    if (bytes > RES_BYTES_MAX / 4u || !res_make_room(bytes))
        return NULL;
    uint8_t *d = res_alloc(bytes);
    if (!d)
        return NULL;   /* (fragmented, or freed memory still in use: the draw packs as before) */
    pack_guest_to(d, L, g, nv);
    e->data = d;
    e->ptr = g->base;
    e->nv = nv;
    e->gen = gen;
    e->stride = g->stride;
    rt_copy_small(&e->L, L, sizeof(*L));
    e->bytes = bytes;
    e->last = rs_frame;
    res_bytes += bytes;
    res_count++;
    res_stat_packs++;
    res_stat_verts += nv;
    return e;
}

/* Draws the open resident batch: its range's vertices, the batch's indices. */
static inline void rt_copy_idx(uint16_t *d, const uint16_t *src, uint32_t n)
{
    memcpy(d, src, (size_t)n * sizeof(uint16_t));
}

/* One GL draw of a resident range: indices from the stream storage (the batch's,
 * idx_out) or from a resident list (`ext`). */
static void submit_res_draw(const ResEnt *e, const Layout *L, const struct IdxEnt *ext, const uint16_t *idx,
                            uint32_t ni)
{
    DrawArrays A;
    rt_fill_small((uint8_t *)&A, 0, sizeof(A));
    A.stride = (int)L->stride;
    uintptr_t b = (uintptr_t)e->data;
#if defined(__vita__)
    A.vbo = res_vbo;
    A.vbo_data = e->data;
    b = 0;
    if (ext) {
        A.ibo = res_ibo;
        A.ibo_data = idx;
    } else if (vtx_gpu) {
        A.ibo = arena_ibo;
        A.ibo_data = idx;
    }
#else
    (void)ext;
#endif
    A.pos = (const void *)b;
    A.col = (const void *)(b + L->off_col);
    A.nrm = (const void *)(b + L->off_nrm);
    A.fog = (const void *)(b + L->off_fog);
    for (int s = 0; s < MAX_STAGES; s++)
        A.uv[s] = (const void *)(b + L->off_uv[s]);
    submit_arrays(PRIM_TRIANGLES, L, e->nv, idx, ni, &A);
}

/* Draws the open resident batch: its range's vertices, the batch's indices, or
 * the one resident list it holds so far (batch_ext: nothing copied). */
static void submit_resident(void)
{
    if (batch_ext) {
        submit_res_draw(batch_res, &batch_layout, batch_ext, batch_ext->data, batch_ext->nout);
    } else {
        submit_res_draw(batch_res, &batch_layout, NULL, idx_out, batch_ni);
        stream_end(&batch_layout, 0u, batch_ni);   /* (only indices were written there) */
    }
    batch_res = NULL;
    batch_ext = NULL;
}

int render_resident_on(void)
{
    return g_pack_thread && res_wanted();
}

#if defined(__vita__)
/* Whether a frame waits on the GPU (log every 300 frames): at each frame end, is
 * the GPU still on the scenes of the frame before (vitaGL's scene fence)? Then
 * the GPU, not this thread, sets the pace; and the time inside the clears, where
 * a new scene waits for its target, says how long the render thread waited. */
extern uint64_t bk_clear_us_total;
static void gpu_report_frame(void)
{
    static uint32_t prev_fence, frames, behind, scenes_start;
    static uint64_t clear_last, clear_max, clear_start;
    const uint32_t done = *(volatile uint32_t *)query_fence.address;
    if (frames && (int32_t)(done - prev_fence) < 0)
        behind++;
    prev_fence = query_fence.value;
    const uint64_t c = bk_clear_us_total - clear_last;
    clear_last = bk_clear_us_total;
    if (c > clear_max)
        clear_max = c;
    if (++frames == 300u) {
        static uint64_t draws_start, verts_start;
        rt_log("render (300 frames): GPU still on the frame before at %u frame ends; %.2f scenes a frame; clears "
               "%.2f ms a frame (max %.2f); %.0f GL draws and %.0f vertices a frame",
               behind, (double)(query_fence.value - scenes_start) / 300.0,
               (double)(bk_clear_us_total - clear_start) / 300000.0, (double)clear_max / 1000.0,
               (double)(rs_total_draws - draws_start) / 300.0, (double)(rs_total_verts - verts_start) / 300.0);
        draws_start = rs_total_draws;
        verts_start = rs_total_verts;
        /* The GPU's memory pools: a texture that finds CDRAM full goes to slower memory (the
         * console's jungle mission ran at 5-12 fps; Vita3K cannot show this). */
        rt_log("render: vitaGL free: cdram %u KiB, ram %u KiB, slow %u KiB, external %u KiB",
               (unsigned)(vglMemFree(VGL_MEM_VRAM) / 1024u), (unsigned)(vglMemFree(VGL_MEM_RAM) / 1024u),
               (unsigned)(vglMemFree(VGL_MEM_SLOW) / 1024u), (unsigned)(vglMemFree(VGL_MEM_EXTERNAL) / 1024u));
        scenes_start = query_fence.value;
        frames = behind = 0;
        clear_max = 0;
        clear_start = bk_clear_us_total;
    }
}
#else
static void gpu_report_frame(void)
{
}
#endif

#if defined(__vita__)
/* punisher.cfg gpu_vb_settle=1 (off by default; the Vita3K QA runs turn it on):
 * the resident draws held off for a while after each load. In Vita3K the first
 * shot after a scene loads (mission 0's street after its opening: every run)
 * draws stretched triangles and false colours with the resident ranges, from a
 * few seconds in (2 s held was not enough there; 10 s is), and is right with
 * them off; a real Vita draws the shot right. The cause is not found (not the
 * pool's memory: 16 MiB taken without the pool leaves the shot right). A load
 * shows as a long frame on the render thread; the resident draws come back
 * RES_HOLD_FRAMES later (slower then: see docs/VITA_PERF.md). */
#define RES_HOLD_GAP_US 250000u
#define RES_HOLD_FRAMES 300u
static uint32_t res_hold_until;   /* rs_frame */
static uint32_t res_hold_count;
static int res_settle_wanted(void)
{
    static int on = -1;
    if (on < 0) {
        on = 0;
        FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
        if (f) {
            char buf[128];
            while (fgets(buf, sizeof(buf), f))
                if (!strncmp(buf, "gpu_vb_settle=", 14))
                    on = buf[14] != '0';
            fclose(f);
        }
        rt_log("render: resident ranges held after loads %s", on ? "on (gpu_vb_settle=1)" : "off");
    }
    return on;
}
static void res_hold_frame(void)
{
    static uint64_t last;
    if (!res_settle_wanted())
        return;
    const uint64_t now = sceKernelGetProcessTimeWide();
    if (last && now - last > RES_HOLD_GAP_US) {
        res_hold_until = rs_frame + RES_HOLD_FRAMES;
        if (++res_hold_count <= 200u || res_hold_count % 100u == 0)
            rt_log("render: resident ranges held for %u frames after a %u ms frame (%u holds)", RES_HOLD_FRAMES,
                   (unsigned)((now - last) / 1000u), res_hold_count);
    }
    last = now;
}
static int res_held(void)
{
    return (int32_t)(res_hold_until - rs_frame) > 0;
}
#else
static void res_hold_frame(void)
{
}
static int res_held(void)
{
    return 0;
}
#endif

static int res_eligible(int prim, const GuestVerts *g, uint32_t ni)
{
    if (!g_pack_thread || !ni || g->src || g->pretransformed || !res_wanted() || res_held() || cur_trace() ||
        cur_diag() == DIAG_NO_3D || cur_diag() == DIAG_NO_BATCH || cur_diag() == DIAG_ZERO_UV)
        return 0;
    if (prim != PRIM_TRIANGLES && prim != PRIM_TRIANGLE_STRIP && prim != PRIM_TRIANGLE_FAN)
        return 0;
#if defined(__vita__)
    if (near_clip_wanted())
        return 0;   /* (the draws are clipped on the CPU: render_draw_guest) */
#endif
    return 1;
}

/* The index list of a draw from an unchanged index buffer (src: its first index,
 * `igen` its version), converted on first use. NULL: not cacheable now. */
static IdxEnt *idx_get(int prim, const uint8_t *src, int wide, uint32_t min, uint32_t igen, uint32_t ni, uint32_t nv,
                       uint32_t tris)
{
    if (!idx_tab) {
        idx_tab = calloc(IDX_SLOTS, sizeof(IdxEnt));
        if (!idx_tab)
            return NULL;
    }
    if (!res_pool_ready())
        return NULL;
    uint32_t h = ((uint32_t)(uintptr_t)src * 0x9E3779B1u ^ ni * 0x85EBCA6Bu ^ min * 0xC2B2AE35u) & (IDX_SLOTS - 1u);
    IdxEnt *stale = NULL, *empty = NULL;
    for (uint32_t probe = 0; probe < 16u; probe++) {
        IdxEnt *e = &idx_tab[(h + probe) & (IDX_SLOTS - 1u)];
        if (!e->src) {
            if (!empty)
                empty = e;
            continue;
        }
        if (e->src == src && e->ni == ni && e->nv == nv && e->min == min && e->wide == (uint8_t)wide &&
            e->prim == (uint8_t)prim) {
            if (e->gen == igen) {
                e->last = rs_frame;
                return e;
            }
            if (!stale)
                stale = e;
        }
    }
    IdxEnt *e = stale ? stale : empty;
    if (!e)
        return NULL;
    if (e->src)
        idx_free_data(e);
    /* The game's indices, rebased (every one must fall in the range). */
    static uint16_t *tmp;
    static uint32_t tmp_cap;
    if (ni > tmp_cap) {
        tmp_cap = ni + 1024u;
        tmp = realloc(tmp, tmp_cap * sizeof(uint16_t));
    }
    uint32_t over = 0;
    if (wide) {
        for (uint32_t i = 0; i < ni; i++) {
            uint32_t v;
            memcpy(&v, src + 4u * i, 4);
            v -= min;
            over |= v >= nv;
            tmp[i] = (uint16_t)v;
        }
    } else {
        for (uint32_t i = 0; i < ni; i++) {
            uint16_t v16;
            memcpy(&v16, src + 2u * i, 2);
            uint32_t v = (uint32_t)v16 - min;
            over |= v >= nv;
            tmp[i] = (uint16_t)v;
        }
    }
    if (over)
        return NULL;
    uint32_t bytes = (tris * 3u * 2u + RES_UNIT - 1u) & ~(RES_UNIT - 1u);
    if (bytes > RES_BYTES_MAX / 8u || !res_make_room(bytes))
        return NULL;
    uint16_t *d = (uint16_t *)(void *)res_alloc(bytes);
    if (!d)
        return NULL;
    const uint32_t nout = append_indices_to(d, prim, tmp, tris, 0u);
    /* (strips lose their degenerate triangles: the tail goes back at once, unused) */
    const uint32_t used = (nout * 2u + RES_UNIT - 1u) & ~(RES_UNIT - 1u);
    if (used < bytes && res_release((uint32_t)((uint8_t *)d - res_pool) + used, bytes - used))
        bytes = used;
    e->src = src;
    e->ni = ni;
    e->nv = nv;
    e->min = min;
    e->gen = igen;
    e->wide = (uint8_t)wide;
    e->prim = (uint8_t)prim;
    e->data = d;
    e->nout = nout;
    e->bytes = bytes;
    e->last = rs_frame;
    res_bytes += bytes;
    idx_count++;
    idx_stat_packs++;
    return e;
}

int render_draw_resident_ib(int prim, const GuestVerts *g, uint32_t gen, uint32_t nv, const uint8_t *isrc, int wide,
                            uint32_t min, uint32_t igen, uint32_t ni)
{
    if (!res_eligible(prim, g, ni))
        return 0;
    const uint32_t tris = prim == PRIM_TRIANGLES ? ni / 3u : (ni >= 3u ? ni - 2u : 0u);
    if (!tris || nv > 65536u)
        return 0;
    Layout L;
    layout_init(&L, 0, g->has_normal, g->has_color, g->has_spec, g->ntex);
    PROF_RS(PROF_H_BATCH);
    ResEnt *e = res_get(g, gen, nv, &L);
    IdxEnt *ie = e ? idx_get(prim, isrc, wide, min, igen, ni, nv, tris) : NULL;
    if (!ie) {
        PROF_RS_END;
        return 0;
    }
    if (ie->nout) {
        /* Joins the open batch when it draws the same range with the same state:
         * the lists are copied into the stream storage then (one GL draw). */
        if (batch_active && batch_res == e && batch_serial == cur_serial() && layout_equal(&batch_layout, &L)) {
            if (batch_ext) {
                const IdxEnt *x = batch_ext;
                batch_ext = NULL;
                stream_begin(&batch_layout, 0u, x->nout + ie->nout);
                rt_copy_idx(idx_out, x->data, x->nout);
                batch_ni = x->nout;
            }
            if (batch_ni + ie->nout <= idx_cap) {
                rt_copy_idx(&idx_out[batch_ni], ie->data, ie->nout);
                batch_ni += ie->nout;
                goto done;
            }
        }
        flush_local();
        batch_active = 1;
        batch_serial = cur_serial();
        rt_copy_small(&batch_layout, &L, sizeof(L));
        batch_nv = batch_ni = 0;
        batch_res = e;
        batch_ext = ie;
    }
done:
    idx_stat_draws++;
    if (idx_stat_draws % 200000u == 0)
        rt_log("render: 200000 draws from resident index lists: %llu lists converted, %u resident; pool %u KiB used",
               (unsigned long long)idx_stat_packs, idx_count, res_bytes >> 10);
    PROF_RS_END;
    return 1;
}

/* ---- vertex copies read by the GPU in place (Vita) --------------------------
 * Vertex buffers the game rewrites while recorded draws still read them (the
 * skinned meshes: copy_draws in d3d8.c) are copied when a draw is recorded, and
 * then packed again by the render thread for each of the draws reading the copy
 * (~200 strip runs a frame in Grey's Funeral Home, each naming its whole mesh).
 * On the Vita that copy goes into a GPU-mapped ring instead, and a draw whose
 * attributes the GPU can read as they are (float3 position and normal, float2
 * texture coordinates, no D3DCOLOR or fog) points the GL arrays at it with the
 * game's stride: only its indices are rebased. Consecutive draws of one copy and
 * state make one GL draw. punisher.cfg gpu_map=0 turns it off. */
#if defined(__vita__)
#define MAP_SEGS 5u                 /* recorded frames that may still be read: see map_alloc */
#define MAP_SEG_BYTES (3u << 20)    /* Grey's Funeral Home: ~1.3 MiB of copies, ~0.6 MiB of lists */
static _Atomic(uint8_t *) map_mem;  /* published by the render thread (map_ready) */
static GLuint map_vbo;
/* batch_map_ext: a batch of one draw whose indices are a resident list (`igen`:
 * d3d_draw_strips' lists kept by mesh), not copied unless the next draw joins it. */
/* The open batch draws from a copy in the ring (map_*: its arrays). */
static uint32_t batch_map_nv;
static DrawArrays batch_map_A;

static int map_wanted(void)
{
    static int on = -1;
    if (on < 0) {
        on = 1;
        FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
        if (f) {
            char buf[128];
            while (fgets(buf, sizeof(buf), f))
                if (!strncmp(buf, "gpu_map=", 8))
                    on = buf[8] != '0';
            fclose(f);
        }
        rt_log("render: vertex copies read in place by the GPU %s", on ? "on" : "off (gpu_map=0)");
    }
    return on;
}

/* Render thread, with the arena (start-up): the ring. */
static void map_ready(void)
{
    if (atomic_load(&map_mem) || !g_pack_thread || !map_wanted())
        return;
    uint8_t *m = vglForceAlloc(MAP_SEGS * MAP_SEG_BYTES);
    if (!m) {
        rt_log("render: no GPU memory for the vertex copies");
        return;
    }
    map_vbo = rq_gen_buffer_fresh();
    atomic_store(&map_mem, m);
}

/* Game thread: room for a recorded draw's vertex copy in the segment of the
 * frame being recorded, or NULL. The game records at most one frame ahead of the
 * render thread and the GPU finishes a frame within the arena's rotation
 * (ARENA_SEGS frames), so a segment is rewritten MAP_SEGS frames later. */
void *render_map_alloc(uint32_t bytes, uint32_t frame, uint32_t align)
{
    static uint32_t cur = ~0u, pos;
    uint8_t *m = atomic_load_explicit(&map_mem, memory_order_acquire);
    if (!m)
        return NULL;
    if (frame != cur) {
        cur = frame;
        pos = 0;
    }
    const uint32_t at = (pos + align - 1u) & ~(align - 1u);
    if (at + bytes > MAP_SEG_BYTES) {
        static uint32_t full;
        if (++full % 2000u == 1u)
            rt_log("render: vertex copy ring full in frame %u (%u times): copies in the frame's memory", frame, full);
        return NULL;
    }
    pos = at + bytes;
    return m + (frame % MAP_SEGS) * MAP_SEG_BYTES + at;
}

static int map_contains(const void *p)
{
    const uint8_t *m = atomic_load_explicit(&map_mem, memory_order_relaxed);
    return m && (const uint8_t *)p >= m && (const uint8_t *)p < m + MAP_SEGS * MAP_SEG_BYTES;
}

/* The GL arrays of a copy in the ring: the game's own layout and stride. */
static void map_arrays(DrawArrays *A, const GuestVerts *g, const Layout *L)
{
    rt_fill_small((uint8_t *)A, 0, sizeof(*A));
    A->stride = (int)g->stride;
    A->vbo = map_vbo;
    A->vbo_data = g->base;
    A->pos = (const void *)0;
    A->nrm = (const void *)(uintptr_t)g->nrm_off;
    for (int s = 0; s < MAX_STAGES; s++)
        A->uv[s] = (const void *)(uintptr_t)(L->uv_src[s] >= 0 ? g->uv_off[L->uv_src[s]] : 0u);
}

static void submit_map(void)
{
    if (batch_map_ext) {
        batch_map_A.ibo = res_ibo;
        batch_map_A.ibo_data = batch_map_ext->data;
        submit_arrays(PRIM_TRIANGLES, &batch_layout, batch_map_nv, batch_map_ext->data, batch_map_ext->nout,
                      &batch_map_A);
        batch_map = NULL;
        batch_map_ext = NULL;
        return;
    }
    batch_map_A.ibo = 0;
    batch_map_A.ibo_data = NULL;
    if (vtx_gpu) {
        batch_map_A.ibo = arena_ibo;
        batch_map_A.ibo_data = idx_out;
    }
    submit_arrays(PRIM_TRIANGLES, &batch_layout, batch_map_nv, idx_out, batch_ni, &batch_map_A);
    stream_end(&batch_layout, 0u, batch_ni);
    batch_map = NULL;
}
#endif

#if !defined(__vita__)
void *render_map_alloc(uint32_t bytes, uint32_t frame, uint32_t align)
{
    (void)bytes, (void)frame, (void)align;
    return NULL;
}
#endif

int render_draw_mapped(int prim, const GuestVerts *g, uint32_t nv, const uint8_t *isrc, int wide, uint32_t min,
                       uint32_t ni, uint32_t igen)
{
#if defined(__vita__)
    if (!map_contains(g->base) || !isrc || g->has_color || !res_eligible(prim, g, ni) || nv > 65536u)
        return 0;
    const uint32_t tris = prim == PRIM_TRIANGLES ? ni / 3u : (ni >= 3u ? ni - 2u : 0u);
    if (!tris || tris * 3u > BATCH_MAX_I)
        return 0;
    Layout L;
    layout_init(&L, 0, g->has_normal, g->has_color, g->has_spec, g->ntex);
    if (L.use_color || L.use_fog)
        return 0;
    for (int s = 0; s < MAX_STAGES; s++)
        if (L.uv_src[s] >= 0 && g->uv_bytes[L.uv_src[s]] != 8u)
            return 0;
    PROF_RS(PROF_H_BATCH);
    IdxEnt *ie = igen ? idx_get(prim, isrc, wide, min, igen, ni, nv, tris) : NULL;
    if (ie) {
        /* A list kept across frames, resident: drawn from the pool, or copied with
         * the next one into the stream storage when that one joins it. */
        if (!ie->nout) {
            PROF_RS_END;
            return 1;
        }
        if (batch_active && batch_map == g->base && batch_map_nv == nv && batch_serial == cur_serial() &&
            layout_equal(&batch_layout, &L) && batch_map_A.stride == (int)g->stride) {
            if (batch_map_ext) {
                const IdxEnt *x = batch_map_ext;
                batch_map_ext = NULL;
                stream_begin(&batch_layout, 0u, x->nout + ie->nout);
                rt_copy_idx(idx_out, x->data, x->nout);
                batch_ni = x->nout;
            }
            if (batch_ni + ie->nout <= idx_cap) {
                rt_copy_idx(&idx_out[batch_ni], ie->data, ie->nout);
                batch_ni += ie->nout;
                PROF_RS_END;
                return 1;
            }
        }
        flush_local();
        batch_active = 1;
        batch_serial = cur_serial();
        rt_copy_small(&batch_layout, &L, sizeof(L));
        batch_nv = 0;
        batch_ni = ie->nout;
        batch_map = g->base;
        batch_map_nv = nv;
        batch_map_ext = ie;
        map_arrays(&batch_map_A, g, &L);
        PROF_RS_END;
        return 1;
    }
    /* The game's indices, rebased on the copy's first vertex (all inside it). */
    static uint16_t *tmp;
    static uint32_t tmp_cap;
    if (ni > tmp_cap) {
        tmp_cap = ni + 1024u;
        tmp = realloc(tmp, tmp_cap * sizeof(uint16_t));
    }
    uint32_t over = 0;
    if (wide) {
        for (uint32_t i = 0; i < ni; i++) {
            uint32_t v;
            memcpy(&v, isrc + 4u * i, 4);
            v -= min;
            over |= v >= nv;
            tmp[i] = (uint16_t)v;
        }
    } else {
        for (uint32_t i = 0; i < ni; i++) {
            uint16_t v16;
            memcpy(&v16, isrc + 2u * i, 2);
            const uint32_t v = (uint32_t)v16 - min;
            over |= v >= nv;
            tmp[i] = (uint16_t)v;
        }
    }
    if (over) {
        PROF_RS_END;
        return 0;
    }
    if (batch_active && (batch_map != g->base || batch_map_ext || batch_map_nv != nv || batch_serial != cur_serial() ||
                         !layout_equal(&batch_layout, &L) || batch_map_A.stride != (int)g->stride ||
                         batch_ni + tris * 3u > idx_cap))
        flush_local();
    if (!batch_active) {
        batch_active = 1;
        batch_serial = cur_serial();
        rt_copy_small(&batch_layout, &L, sizeof(L));
        stream_begin(&batch_layout, 0u, tris * 3u);
        batch_nv = batch_ni = 0;
        batch_map = g->base;
        batch_map_nv = nv;
        map_arrays(&batch_map_A, g, &L);
    }
    append_indices(prim, tmp, tris, 0u);
    PROF_RS_END;
    return 1;
#else
    (void)prim, (void)g, (void)nv, (void)isrc, (void)wide, (void)min, (void)ni, (void)igen;
    return 0;
#endif
}

int render_draw_resident(int prim, const GuestVerts *g, uint32_t gen, uint32_t nv, const uint16_t *idx, uint32_t ni)
{
    if (!idx || !res_eligible(prim, g, ni))
        return 0;
    const uint32_t tris = prim == PRIM_TRIANGLES ? ni / 3u : (ni >= 3u ? ni - 2u : 0u);
    if (!tris || nv > 65536u || tris * 3u > BATCH_MAX_I)
        return 0;
    Layout L;
    layout_init(&L, 0, g->has_normal, g->has_color, g->has_spec, g->ntex);
    PROF_RS(PROF_H_BATCH);
    ResEnt *e = res_get(g, gen, nv, &L);
    if (!e) {
        PROF_RS_END;
        return 0;
    }
    if (batch_active && (batch_res != e || batch_ext || BATCH_MAPPED || batch_serial != cur_serial() || !layout_equal(&batch_layout, &L) ||
                         batch_ni + tris * 3u > idx_cap))
        flush_local();
    if (!batch_active) {
        batch_active = 1;
        batch_serial = cur_serial();
        rt_copy_small(&batch_layout, &L, sizeof(L));
        stream_begin(&batch_layout, 0u, tris * 3u);
        batch_nv = batch_ni = 0;
        batch_res = e;
    }
    append_indices(prim, idx, tris, 0u);
    res_stat_draws++;
    if (res_stat_draws % 200000u == 0)
        rt_log("render: 200000 draws from resident vertex ranges: %llu ranges packed (%llu vertices), %u resident "
               "(%u KiB), %llu evicted",
               (unsigned long long)res_stat_packs, (unsigned long long)res_stat_verts, res_count, res_bytes >> 10,
               (unsigned long long)res_stat_evict);
    PROF_RS_END;
    return 1;
}

void render_draw(int prim, const RVertex *v, uint32_t nv, const uint16_t *idx, uint32_t ni,
                 int pretransformed, int has_normal, int has_color, int has_spec, int ntex)
{
    uint64_t t0 = fine_now_fe();
    in_render_draw = 1;
    batch_draw(prim, v, nv, idx, ni, pretransformed, has_normal, has_color, has_spec, ntex);
    in_render_draw = 0;
    bounds_valid = 0;
    if (!g_pack_thread) {   /* the game thread counts recorded draws */
        perf.draw_us += fine_now() - t0;
        perf.draws++;
    }
}

/* ---- pack thread: state snapshots and frame ends -------------------------- */

/* Render thread: the state for the draws recorded next. */
static void pk_state_cmd(const void *p)
{
    flush_local();
    /* A texture's new sampler settings go with the first draw of the snapshot
     * that found them changed: if none of its draws reached GL, send them now. */
    if (!rs_cur_used)
        for (int i = 0; i < MAX_STAGES; i++)
            if (rs_cur.d.stage[i].tex && rs_cur.d.stage[i].sampler)
                bk_sampler(&rs_cur.d.stage[i]);
    memcpy(&rs_cur, p, sizeof(rs_cur));
    rs_cur_used = 0;
}

/* Render thread: the frame's draws are done (the arena moves on to the next
 * segment); its counters go to the game thread. */
static void pk_frame_cmd(const void *unused)
{
    (void)unused;
    flush_local();
    rs_frame++;
    res_hold_frame();
    gpu_report_frame();
    atomic_fetch_add(&rs_pub_gpu_draws, rs_gpu_draws);
    atomic_fetch_add(&rs_pub_verts, (uint32_t)rs_pc[PC_VERTS]);
    atomic_fetch_add(&rs_pub_indices, (uint32_t)rs_pc[PC_INDICES]);
    atomic_fetch_add(&rs_pub_pack_us, (uint32_t)rs_pc[PC_PACK_US]);
    rs_gpu_draws = 0;
    memset(rs_pc, 0, sizeof(rs_pc));
}

/* Game thread: the counters of the frames the render thread finished. */
static void pk_collect(void)
{
    perf_gpu_draws += atomic_exchange(&rs_pub_gpu_draws, 0);
    pc_frame[PC_VERTS] += atomic_exchange(&rs_pub_verts, 0);
    pc_frame[PC_INDICES] += atomic_exchange(&rs_pub_indices, 0);
    pc_frame[PC_PACK_US] += atomic_exchange(&rs_pub_pack_us, 0);
}

/* A texture of the current stages needs an upload (texture_get would convert it). */
static int stage_textures_dirty(void)
{
    int active = 0;
    for (int i = 0; i < MAX_STAGES; i++) {
        const StageState *st = &g_rs.stage[i];
        if (st->colorop == 1u || (i > 0 && active < i) || !st->texture)
            continue;
        active++;
        Surface *s = st->texture;
        if (s->clean_epoch == g_tex_epoch)
            continue;
        if (!s->gl_tex || (diag_mode != DIAG_LEVEL0 && s->priv[0] == 0 && next_mip(s)))
            return 1;
        for (const Surface *m = s; m; m = next_mip(m))
            if (m->dirty)
                return 1;
        s->clean_epoch = g_tex_epoch;
    }
    return 0;
}

/* Partial snapshots: only the parts of the state that changed (most draws change
 * the world matrix and little else). */
#define RS_WORDS 25u   /* DrawCmd zenable .. hud */
_Static_assert(offsetof(DrawCmd, hud) - offsetof(DrawCmd, zenable) == (RS_WORDS - 1u) * 4u,
               "DrawCmd render states must be contiguous");

typedef struct PkRs {
    uint32_t serial;
    uint32_t fog, fogtable, fogvertex;   /* LayoutIn */
    uint32_t v[RS_WORDS];
} PkRs;

typedef struct PkStages {
    uint32_t serial;
    int stages;
    uint32_t tci[MAX_STAGES];
    DrawStage st[MAX_STAGES];
} PkStages;

typedef struct PkXf {
    uint32_t serial;
    int32_t vp_x, vp_y, vp_w, vp_h;
    float vp_minz, vp_maxz;
    float world[16], view[16], proj[16];
} PkXf;

typedef struct PkWorld {
    uint32_t serial;
    float world[16];
} PkWorld;

typedef struct Mat4f {
    float m[16];
} Mat4f;

static void mat4_copy(float *d, const float *s)
{
    *(Mat4f *)(void *)d = *(const Mat4f *)(const void *)s;
}

/* Render thread: a new state serial (the batch so far is drawn with the old state). */
static void rs_new_serial(uint32_t serial)
{
    flush_local();
    rs_cur.serial = serial;
}

static void pk_serial_cmd(const void *p)
{
    rs_new_serial(*(const uint32_t *)p);
}

static void pk_rs_cmd(const void *p)
{
    const PkRs *r = p;
    rs_new_serial(r->serial);
    rs_cur.li.fog = r->fog;
    rs_cur.li.fogtable = r->fogtable;
    rs_cur.li.fogvertex = r->fogvertex;
    uint32_t *d = &rs_cur.d.zenable;
    for (uint32_t i = 0; i < RS_WORDS; i++)
        d[i] = r->v[i];
}

static void pk_stages_cmd(const void *p)
{
    const PkStages *s = p;
    rs_new_serial(s->serial);
    if (!rs_cur_used)
        for (int i = 0; i < MAX_STAGES; i++)
            if (rs_cur.d.stage[i].tex && rs_cur.d.stage[i].sampler)
                bk_sampler(&rs_cur.d.stage[i]);
    rs_cur_used = 0;
    rs_cur.li.stages = s->stages;
    for (int i = 0; i < MAX_STAGES; i++) {
        rs_cur.li.tci[i] = s->tci[i];
        rs_cur.d.stage[i] = s->st[i];
    }
}

static void pk_xf_cmd(const void *p)
{
    const PkXf *x = p;
    rs_new_serial(x->serial);
    DrawCmd *d = &rs_cur.d;
    d->vp_x = x->vp_x;
    d->vp_y = x->vp_y;
    d->vp_w = x->vp_w;
    d->vp_h = x->vp_h;
    d->vp_minz = x->vp_minz;
    d->vp_maxz = x->vp_maxz;
    mat4_copy(d->world, x->world);
    mat4_copy(d->view, x->view);
    mat4_copy(d->proj, x->proj);
}

static void pk_world_cmd(const void *p)
{
    const PkWorld *w = p;
    rs_new_serial(w->serial);
    mat4_copy(rs_cur.d.world, w->world);
}

/* Game thread: sends the parts of the state that changed since the last snapshot. */
static void pk_send_parts(uint32_t parts)
{
    const uint32_t serial = g_rs_serial;
    if (parts & RS_PART_STAGE) {
        PkStages *s = rq_begin_fast(pk_stages_cmd, sizeof(PkStages));
        s->serial = serial;
        s->stages = active_stages();
        for (int i = 0; i < MAX_STAGES; i++)
            s->tci[i] = g_rs.stage[i].texcoordindex;
        stages_for_draw(s->st);   /* no uploads: stage_textures_dirty() said so */
        rq_end_fast();
    }
    if (parts & RS_PART_RS) {
        const uint32_t *rs = g_rs.rs;
        PkRs *r = rq_begin_fast(pk_rs_cmd, sizeof(PkRs));
        r->serial = serial;
        r->fog = rs[28];
        r->fogtable = rs[35];
        r->fogvertex = rs[140];
        /* Per draw when objects set their own fog range: constant indices, no loop. */
#define RS_COPY(i, n) r->v[i] = rs[n]
        RS_COPY(0, 7), RS_COPY(1, 8), RS_COPY(2, 9), RS_COPY(3, 14), RS_COPY(4, 15), RS_COPY(5, 19);
        RS_COPY(6, 20), RS_COPY(7, 22), RS_COPY(8, 23), RS_COPY(9, 24), RS_COPY(10, 25), RS_COPY(11, 27);
        RS_COPY(12, 28), RS_COPY(13, 34), RS_COPY(14, 35), RS_COPY(15, 36), RS_COPY(16, 37), RS_COPY(17, 38);
        RS_COPY(18, 41), RS_COPY(19, 137), RS_COPY(20, 140), RS_COPY(21, 60), RS_COPY(22, 47);
        RS_COPY(23, 171), RS_COPY(24, RS_HUD_ANCHOR);
#undef RS_COPY
        _Static_assert(RS_WORDS == 25u, "RS_COPY list");
        rq_end_fast();
    }
    if (parts & RS_PART_XF) {
        PkXf *x = rq_begin_fast(pk_xf_cmd, sizeof(PkXf));
        x->serial = serial;
        x->vp_x = g_rs.vp_x;
        x->vp_y = g_rs.vp_y;
        x->vp_w = g_rs.vp_w;
        x->vp_h = g_rs.vp_h;
        x->vp_minz = g_rs.vp_minz;
        x->vp_maxz = g_rs.vp_maxz;
        mat4_copy(x->world, g_rs.world);
        mat4_copy(x->view, g_rs.view);
        mat4_copy(x->proj, g_rs.proj);
        rq_end_fast();
    } else if (parts & RS_PART_WORLD) {
        PkWorld *w = rq_begin_fast(pk_world_cmd, sizeof(PkWorld));
        w->serial = serial;
        mat4_copy(w->world, g_rs.world);
        rq_end_fast();
    }
    if (!parts) {
        uint32_t *s = rq_begin_fast(pk_serial_cmd, sizeof(uint32_t));
        *s = serial;
        rq_end_fast();
    }
}

void render_pk_prepare(int pretransformed, int has_normal)
{
    if (!pk_snap_valid || stage_textures_dirty()) {
        /* Draws recorded with the previous state are drawn before the uploads. */
        render_flush();
        DrawStage stages[MAX_STAGES];
        stages_for_draw(stages);
        send_params();
        PkState *s = rq_begin_fast(pk_state_cmd, sizeof(PkState));
        s->serial = g_rs_serial;
        layout_in_current(&s->li);
        fill_state(&s->d, stages, 1);
        rq_end_fast();
        pk_snap_valid = 1;
        pk_snap_serial = g_rs_serial;
        g_rs_parts = 0;
    } else if (pk_snap_serial != g_rs_serial) {
        pk_send_parts(g_rs_parts);
        pk_snap_serial = g_rs_serial;
        g_rs_parts = 0;
    }
    if (!pretransformed && has_normal && g_rs.rs[137] && (!light_sent_valid || light_sent_serial != g_light_serial)) {
        render_flush();
        send_lights();
    }
}
void render_pk_recorded(void)
{
    pk_pending = 1;
    perf.draws++;
}

/* Overlay lines (per-frame averages over the last second):
 *   F fps | T frame ms | G game ms | D draw submission ms | S swap ms
 *   N game draws  B GPU draws (after batching)
 *   V vertices  I indices sent to GL
 *   DS state setup ms  DT texture upload ms       (parts of D; DT also counts PreLoad)
 *   DP vertex packing ms  DG inside glDraw* ms  DO rest of D (batching, rhw scan)
 *   U textures uploaded  K unchanged dirty textures skipped  KB uploaded
 *   2D blits  ms  KB converted (inside G)  R render target read backs
 */

extern uint64_t g_idle_us;   /* kernel32: waiting for the game's 30 fps cap */
static float overlay_wait_ms;

/* Overlay line 1: T = time per frame (33.3 at the game's 30 fps), B = busy
 * (T minus the game's wait for its next 30 Hz step), W = that wait. */
static void perf_overlay_draw(void)
{
    const float *a = perf.avg_pc;
    float ds = a[PC_STATE_US] / 1000.0f, dt = a[PC_TEX_US] / 1000.0f, dp = a[PC_PACK_US] / 1000.0f;
    float dg = a[PC_GL_US] / 1000.0f;
    float dother = perf.ms_draw - ds - dt - dp - dg;
    OverlayCmd o;
    memset(&o, 0, sizeof(o));
    char (*lines)[40] = o.lines;
    snprintf(lines[0], sizeof(lines[0]), "F %.1f", (double)perf.fps);
    snprintf(lines[1], sizeof(lines[1]), "T %.1f B %.1f W %.1f", (double)perf.ms_frame,
             (double)(perf.ms_frame - overlay_wait_ms), (double)overlay_wait_ms);
    snprintf(lines[2], sizeof(lines[2]), "G %.1f", (double)perf.ms_game);
    snprintf(lines[3], sizeof(lines[3]), "D %.1f", (double)perf.ms_draw);
    snprintf(lines[4], sizeof(lines[4]), "S %.1f", (double)perf.ms_swap);
    snprintf(lines[5], sizeof(lines[5]), "N %u B %u", perf.draws_per_frame, perf.gpu_draws_per_frame);
    snprintf(lines[6], sizeof(lines[6]), "V %u I %u", (unsigned)a[PC_VERTS], (unsigned)a[PC_INDICES]);
    snprintf(lines[7], sizeof(lines[7]), "DS %.1f DT %.1f", (double)ds, (double)dt);
    snprintf(lines[8], sizeof(lines[8]), "DP %.1f DG %.1f DO %.1f", (double)dp, (double)dg,
             (double)(dother > 0.0f ? dother : 0.0f));
    snprintf(lines[9], sizeof(lines[9]), "U %.1f K %.1f KB %u", (double)a[PC_TEX_N], (double)a[PC_TEX_SKIP],
             (unsigned)(a[PC_TEX_BYTES] / 1024.0f));
    snprintf(lines[10], sizeof(lines[10]), "2D %.1f %.1f KB %u R %.1f", (double)a[PC_2D_N],
             (double)(a[PC_2D_US] / 1000.0f), (unsigned)(a[PC_2D_BYTES] / 1024.0f), (double)a[PC_READBACK_N]);
    snprintf(lines[11], sizeof(lines[11]), "M %d %s", diag_mode, diag_names[diag_mode]);
    send_params();
    rq_exec(bk_overlay, &o, sizeof(o));
}

/* The debug pad combos (diagnostic modes, frame traces) only work with the overlay on. */
int render_overlay_enabled(void)
{
    return perf.enabled > 0;
}

static void perf_frame_begin_swap(void)
{
    if (perf.enabled < 0) {
        const char *e = getenv("PUN_OVERLAY");
#if defined(__vita__)
        perf.enabled = e && e[0] == '1';
        FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");   /* overlay=1 shows it */
        if (f) {
            char buf[128];
            while (fgets(buf, sizeof(buf), f))
                if (strncmp(buf, "overlay=", 8) == 0)
                    perf.enabled = buf[8] != '0';
            fclose(f);
        }
#else
        perf.enabled = e && e[0] == '1';
#endif
    }
    platform_frame_time(FT_GAME, UINT64_MAX);   /* QA frame-time summary (host clock) */
    uint64_t now = win32_perf_counter();
    if (!perf.frame_start) {
        perf.frame_start = now;
        perf.window_start = now;
    }
    if (g_pack_thread)
        pk_collect();
    if (fine_timing > 0 && !rq_on) {
        uint64_t st, gl;
        bk_take_timing(&st, &gl);
        pc_frame[PC_STATE_US] += st;
        pc_frame[PC_GL_US] += gl;
    }
    bench_frame(now, now - perf.frame_start, perf.draw_us, perf.last_swap_us, perf.draws, perf_gpu_draws,
                (uint32_t)pc_frame[PC_VERTS]);
    perf.acc_frame += now - perf.frame_start;
    perf.acc_draw += perf.draw_us;
    perf.acc_draws += perf.draws;
    perf.acc_gpu_draws += perf_gpu_draws;
    for (int i = 0; i < PC_COUNT; i++) {
        perf.acc_pc[i] += pc_frame[i];
        pc_frame[i] = 0;
    }
    perf_gpu_draws = 0;
    perf.frames++;
    perf.draw_us = 0;
    perf.draws = 0;
    perf.frame_start = now;
    if (now - perf.window_start >= 1000000u && perf.frames) {
        float n = (float)perf.frames;
        perf.fps = n * 1e6f / (float)(now - perf.window_start);
        perf.ms_frame = (float)perf.acc_frame / n / 1000.0f;
        perf.ms_draw = (float)perf.acc_draw / n / 1000.0f;
        perf.ms_swap = (float)perf.acc_swap / n / 1000.0f;
        perf.ms_game = perf.ms_frame - perf.ms_draw - perf.ms_swap;
        /* Time the game spent waiting for its own 30 fps step (kernel32 g_idle_us). */
        static uint64_t idle_at_window;
        overlay_wait_ms = (float)(g_idle_us - idle_at_window) / n / 1000.0f;
        idle_at_window = g_idle_us;
        perf.draws_per_frame = perf.acc_draws / perf.frames;
        perf.gpu_draws_per_frame = perf.acc_gpu_draws / perf.frames;
        for (int i = 0; i < PC_COUNT; i++) {
            perf.avg_pc[i] = (float)perf.acc_pc[i] / n;
            perf.acc_pc[i] = 0;
        }
        const float *a = perf.avg_pc;
        /* Once a second into punisher.log, only while measuring: each log line is
         * flushed to the memory card, which can stall the game on the Vita. */
        if (perf.enabled || bench_enabled()) {
        rt_log("perf: %.1f fps, frame %.1f ms = game %.1f + draw %.1f + swap %.1f, %u draws -> %u gpu draws; "
               "render thread busy %.1f ms",
               (double)perf.fps, (double)perf.ms_frame, (double)perf.ms_game, (double)perf.ms_draw,
               (double)perf.ms_swap, perf.draws_per_frame, perf.gpu_draws_per_frame,
               (double)rq_take_busy_us() / n / 1000.0);
        rt_log("perf: waits for the skinning worker: game thread %.2f ms, render thread %.2f ms a frame",
               (double)rt_skin_take_wait_us(0) / n / 1000.0, (double)rt_skin_take_wait_us(1) / n / 1000.0);
#if defined(__vita__)
        /* What the GPU's memory pools have left: textures that do not fit in CDRAM go
         * to slower memory, which can make the GPU (and every thread waiting for it) slow. */
        rt_log("perf: vitaGL free: cdram %u KiB, ram %u KiB, phycont %u KiB, newlib %u KiB",
               (unsigned)(vglMemFree(VGL_MEM_VRAM) / 1024u), (unsigned)(vglMemFree(VGL_MEM_RAM) / 1024u),
               (unsigned)(vglMemFree(VGL_MEM_SLOW) / 1024u), (unsigned)(vglMemFree(VGL_MEM_EXTERNAL) / 1024u));
#endif
        rt_log("perf: draw = state %.2f + tex %.2f + pack %.2f + gl %.2f ms (+ rest); %.0f verts %.0f idx; "
               "tex %.1f uploads %.1f skipped %.0f KB; 2d %.1f blits %.2f ms %.0f KB; %.1f readbacks",
               (double)(a[PC_STATE_US] / 1000.0f), (double)(a[PC_TEX_US] / 1000.0f),
               (double)(a[PC_PACK_US] / 1000.0f), (double)(a[PC_GL_US] / 1000.0f), (double)a[PC_VERTS],
               (double)a[PC_INDICES], (double)a[PC_TEX_N], (double)a[PC_TEX_SKIP],
               (double)(a[PC_TEX_BYTES] / 1024.0f), (double)a[PC_2D_N], (double)(a[PC_2D_US] / 1000.0f),
               (double)(a[PC_2D_BYTES] / 1024.0f), (double)a[PC_READBACK_N]);
        }
        perf.acc_frame = perf.acc_draw = perf.acc_swap = 0;
        perf.acc_draws = perf.acc_gpu_draws = 0;
        perf.frames = 0;
        perf.window_start = now;
    }
#if defined(__vita__)
    if (perf.enabled && !screen_rebound)
        perf_overlay_draw();
#else
    if (perf.enabled)
        perf_overlay_draw();
#endif
}

/* With the render thread: the time the game waited for the previous frame. */
static void perf_swap(void)
{
    perf.last_swap_us = rq_swap_end_frame();
    perf.acc_swap += perf.last_swap_us;
}

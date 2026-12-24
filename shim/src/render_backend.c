/* GL backend of the renderer: sets GL state through caches and draws, from the
 * commands render_gl.c sends (render_backend.h). It runs on the render thread
 * (or inline without it) and only ever uses its own copies of the front end's
 * state, so it never reads g_rs. */
#if defined(__arm__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include "menu_art.h"
#include "platform.h"
#include "runtime.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(__vita__)
#include <psp2/kernel/processmgr.h>
#endif

#if defined(__APPLE__)
#define GL_SILENCE_DEPRECATION
#include <OpenGL/gl.h>
#elif defined(__vita__)
#include <vitaGL.h>
#else
#include <GL/gl.h>
#endif
/* Direct GL calls: this code is what the render thread runs. */
#define RQ_NO_REDIRECT
#include "render_queue.h"
#include "render_backend.h"
#include "rprof.h"
#include "settings.h"
#include "post_aa.h"

extern uint64_t win32_perf_counter(void);   /* microseconds (the game's clock: single thread only) */

static FrameParams B;

void bk_params(const void *p)
{
    B = *(const FrameParams *)p;
}

/* State setup and draw-call time (single thread with timing on). */
static uint64_t t_state_us, t_gl_us;

static uint64_t bk_now(void)
{
    return B.timing ? win32_perf_counter() : 0u;
}

void bk_take_timing(uint64_t *state_us, uint64_t *gl_us)
{
    *state_us = t_state_us;
    *gl_us = t_gl_us;
    t_state_us = t_gl_us = 0;
}

/* ---- GL state cache ------------------------------------------------------
 * D3D state is re-applied before every draw. Forwarding redundant calls is
 * cheap on desktop GL but on vitaGL most of them invalidate the generated
 * fixed-function shaders, so only real changes reach GL.
 */
#define CACHE_SLOTS 128
typedef struct CacheSlot {
    uint32_t key;
    int valid;
    uint32_t w[4];   /* the float values' bits */
} CacheSlot;
static CacheSlot cache[CACHE_SLOTS];
static GLenum cur_unit = GL_TEXTURE0, cur_client_unit = GL_TEXTURE0;

/* Changes of the state apply_states sets (capabilities other than texturing,
 * blend/depth/alpha/cull/shading/polygon settings, fog): apply_states is skipped
 * while its inputs and this count are what they were after its last run. */
static uint32_t rs_changes;

static inline int rs_key(uint32_t key)
{
    uint32_t fam = key >> 28;
    return (fam == 1u && (key & 0xFFFFu) != GL_TEXTURE_2D) || fam == 3u || fam == 5u;
}

/* Returns 1 if the value changed (and records it). Called dozens of times per
 * draw with a constant n: inlined, and the values compare as words. */
static inline __attribute__((always_inline)) int cache_set(uint32_t key, const float *v, int n)
{
    uint32_t w[4];
    memcpy(w, v, (size_t)n * sizeof(float));
    uint32_t h = (key * 2654435761u) >> 25;   /* 7 bits */
    for (uint32_t i = 0; i < CACHE_SLOTS; i++) {
        CacheSlot *s = &cache[(h + i) % CACHE_SLOTS];
        if (s->valid && s->key == key) {
            int same = 1;
            for (int k = 0; k < n; k++)
                same &= s->w[k] == w[k];
            if (same)
                return 0;
            for (int k = 0; k < n; k++)
                s->w[k] = w[k];
            rs_changes += (uint32_t)rs_key(key);
            return 1;
        }
        if (!s->valid) {
            s->valid = 1;
            s->key = key;
            for (int k = 0; k < 4; k++)
                s->w[k] = k < n ? w[k] : 0u;
            rs_changes += (uint32_t)rs_key(key);
            return 1;
        }
    }
    rs_changes++;
    return 1;   /* table full: never skip */
}

static uint32_t unit_key(GLenum cap)
{
    /* Per-unit capabilities carry the unit in the high bits. */
    if (cap == GL_TEXTURE_2D)
        return cap | ((uint32_t)(cur_unit - GL_TEXTURE0) << 24);
    if (cap == GL_TEXTURE_COORD_ARRAY)
        return cap | ((uint32_t)(cur_client_unit - GL_TEXTURE0) << 24);
    return cap;
}

/* The capabilities and client arrays set for every draw have their own slots
 * (0 unknown, 1 off, 2 on): no hashing on the way. Others use the cache. */
static uint8_t enable_slots[11], client_slots[6];

static int enable_slot(GLenum cap)
{
    switch (cap) {
    case GL_DEPTH_TEST: return 0;
    case GL_BLEND: return 1;
    case GL_ALPHA_TEST: return 2;
    case GL_CULL_FACE: return 3;
    case GL_FOG: return 4;
    case GL_LIGHTING: return 5;
    case GL_COLOR_MATERIAL: return 6;
    case GL_NORMALIZE: return 7;
    case GL_SCISSOR_TEST: return 8;
    case GL_TEXTURE_2D: return cur_unit == GL_TEXTURE0 ? 9 : cur_unit == GL_TEXTURE1 ? 10 : -1;
    default: return -1;
    }
}

static int client_slot(GLenum cap)
{
    switch (cap) {
    case GL_VERTEX_ARRAY: return 0;
    case GL_NORMAL_ARRAY: return 1;
    case GL_COLOR_ARRAY: return 2;
#if defined(GL_FOG_COORDINATE_ARRAY)
    case GL_FOG_COORDINATE_ARRAY: return 3;
#endif
    case GL_TEXTURE_COORD_ARRAY:
        return cur_client_unit == GL_TEXTURE0 ? 4 : cur_client_unit == GL_TEXTURE1 ? 5 : -1;
    default: return -1;
    }
}

/* Depth state calls that reached vitaGL (each is several sceGxm calls there). */
static uint32_t n_gl_depth;

static void c_enable(GLenum cap, int on)
{
    const int slot = enable_slot(cap);
    if (slot >= 0) {
        const uint8_t want = on ? 2u : 1u;
        if (enable_slots[slot] == want)
            return;
        enable_slots[slot] = want;
        rs_changes += cap != GL_TEXTURE_2D;
    } else {
        float v = (float)on;
        if (!cache_set(0x10000000u ^ unit_key(cap), &v, 1))
            return;
    }
    if (cap == GL_DEPTH_TEST || cap == GL_POLYGON_OFFSET_FILL)
        n_gl_depth++;
    if (on)
        (glEnable)(cap);
    else
        (glDisable)(cap);
}

static void c_client(GLenum cap, int on)
{
    const int slot = client_slot(cap);
    if (slot >= 0) {
        const uint8_t want = on ? 2u : 1u;
        if (client_slots[slot] == want)
            return;
        client_slots[slot] = want;
    } else {
        float v = (float)on;
        if (!cache_set(0x20000000u ^ unit_key(cap), &v, 1))
            return;
    }
    if (on)
        (glEnableClientState)(cap);
    else
        (glDisableClientState)(cap);
}

static void c_blend(GLenum s, GLenum d)
{
    float v[2] = { (float)s, (float)d };
    if (cache_set(0x30000001u, v, 2))
        (glBlendFunc)(s, d);
}

static void c_blendeq(GLenum e)
{
    float v = (float)e;
    if (cache_set(0x30000009u, &v, 1))
        (glBlendEquation)(e);
}

static void c_depthfunc(GLenum f)
{
    float v = (float)f;
    if (cache_set(0x30000002u, &v, 1)) {
        n_gl_depth++;
        (glDepthFunc)(f);
    }
}

static void c_depthmask(GLboolean m)
{
    float v = (float)m;
    if (cache_set(0x30000003u, &v, 1)) {
        n_gl_depth++;
        (glDepthMask)(m);
    }
}

/* (vitaGL sets the GXM depth bias again on every call.) */
static void c_polygonoffset(GLfloat factor, GLfloat units)
{
    float v[2] = { factor, units };
    if (cache_set(0x30000010u, v, 2)) {
        n_gl_depth++;
        (glPolygonOffset)(factor, units);
    }
}

static void c_alphafunc(GLenum f, GLfloat ref)
{
    float v[2] = { (float)f, ref };
    if (cache_set(0x30000004u, v, 2)) {
        (glAlphaFunc)(f, ref);
#if defined(__vita__)
        /* Audit experiment (diagnostic mode 8): refresh fragment uniforms through
         * glUseProgram(0). Off by default: together with modes 9 and 10 it turned
         * the terrain and sky white. */
        if (B.diag == DIAG_USEPROGRAM)
            glUseProgram(0);
#endif
    }
}

static void c_cullface(GLenum m)
{
    float v = (float)m;
    if (cache_set(0x30000005u, &v, 1))
        (glCullFace)(m);
}

static void c_frontface(GLenum m)
{
    float v = (float)m;
    if (cache_set(0x30000006u, &v, 1))
        (glFrontFace)(m);
}

static void c_shademodel(GLenum m)
{
    float v = (float)m;
    if (cache_set(0x30000007u, &v, 1))
        (glShadeModel)(m);
}

static void c_polygonmode(GLenum face, GLenum m)
{
    float v = (float)m;
    (void)face;
    if (cache_set(0x30000008u, &v, 1))
        (glPolygonMode)(GL_FRONT_AND_BACK, m);
}

static void c_activetexture(GLenum u)
{
    if (u != cur_unit) {
        cur_unit = u;
        (glActiveTexture)(u);
    }
}

static void c_clientactivetexture(GLenum u)
{
    if (u != cur_client_unit) {
        cur_client_unit = u;
        (glClientActiveTexture)(u);
    }
}

/* Combiner setup last sent to each texture unit by apply_stages (see there). */
static struct {
    int valid;
    uint32_t colorop, colorarg1, colorarg2, alphaop, alphaarg1, alphaarg2, factor;
} stage_env[MAX_STAGES];
static int in_stage_env;   /* apply_stages is sending a combiner setup */

static void stage_env_touched(void)
{
    uint32_t u = (uint32_t)(cur_unit - GL_TEXTURE0);
    if (!in_stage_env && u < MAX_STAGES)
        stage_env[u].valid = 0;
}

static void c_texenvi(GLenum target, GLenum pname, GLint value)
{
    stage_env_touched();
    float v = (float)value;
    if (cache_set(0x40000000u ^ ((uint32_t)(cur_unit - GL_TEXTURE0) << 20) ^ pname, &v, 1))
        (glTexEnvi)(target, pname, value);
}

static void c_texenvfv(GLenum target, GLenum pname, const GLfloat *value)
{
    stage_env_touched();
    if (cache_set(0x40000000u ^ ((uint32_t)(cur_unit - GL_TEXTURE0) << 20) ^ pname, value, 4)) {
        GLfloat v[4];   /* vitaGL takes a non-const pointer */
        memcpy(v, value, sizeof(v));
        (glTexEnvfv)(target, pname, v);
#if defined(__vita__)
        if (B.diag == DIAG_USEPROGRAM)
            glUseProgram(0);   /* refresh fragment uniforms (combiner scale/color) */
#endif
    }
}

static void c_fogi(GLenum pname, GLint value)
{
    float v = (float)value;
    if (cache_set(0x50000000u ^ pname, &v, 1))
        (glFogi)(pname, value);
}

static void c_fogf(GLenum pname, GLfloat value)
{
    if (cache_set(0x50000000u ^ pname, &value, 1))
        (glFogf)(pname, value);
}

static void c_fogfv(GLenum pname, const GLfloat *value)
{
    if (cache_set(0x50000000u ^ pname, value, 4))
        (glFogfv)(pname, value);
}

#define glEnable(c) c_enable(c, 1)
#define glDisable(c) c_enable(c, 0)
#define glEnableClientState(c) c_client(c, 1)
#define glDisableClientState(c) c_client(c, 0)
#define glBlendFunc c_blend
#define glDepthFunc c_depthfunc
#define glDepthMask c_depthmask
#define glPolygonOffset c_polygonoffset
#define glAlphaFunc c_alphafunc
#define glCullFace c_cullface
#define glFrontFace c_frontface
#define glShadeModel c_shademodel
#define glPolygonMode c_polygonmode
#define glActiveTexture c_activetexture
#define glClientActiveTexture c_clientactivetexture
#define glTexEnvi c_texenvi
#define glTexEnvfv c_texenvfv
#define glFogi c_fogi
#define glFogf c_fogf
#define glFogfv c_fogfv

/* Viewport, depth range and matrices: vitaGL recomputes the MVP (and the normal
 * matrix when lighting) and re-uploads the vertex uniforms after every load, so
 * identical reloads between draws are skipped. All matrix loads must go
 * through c_load_matrix (no glLoadIdentity/glOrtho/glMultMatrix elsewhere). */
static struct {
    int vp_valid, dr_valid, proj_valid, mv_valid, mode_valid;
    GLint vp[4];
    float dr[2];
    float proj[16], mv[16];
    GLenum mode;
} mcache;

static void c_viewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (mcache.vp_valid && mcache.vp[0] == x && mcache.vp[1] == y && mcache.vp[2] == w && mcache.vp[3] == h)
        return;
    mcache.vp_valid = 1;
    mcache.vp[0] = x;
    mcache.vp[1] = y;
    mcache.vp[2] = w;
    mcache.vp[3] = h;
    (glViewport)(x, y, w, h);
}

static void c_depthrange(float n, float f)
{
    if (mcache.dr_valid && mcache.dr[0] == n && mcache.dr[1] == f)
        return;
    mcache.dr_valid = 1;
    mcache.dr[0] = n;
    mcache.dr[1] = f;
    (glDepthRange)(n, f);
}

/* 4x4 matrices copied and compared inline: on the Vita memcpy and memset are
 * calls into SceLibKernel, several per draw otherwise. */
typedef struct Mat4 {
    float m[16];
} Mat4;

static inline void mat_copy(float *d, const float *s)
{
    *(Mat4 *)d = *(const Mat4 *)s;
}

static inline int mat_equal(const float *a, const float *b)
{
#if defined(__arm__) && defined(__ARM_NEON)
    const uint32x4_t d = vorrq_u32(vorrq_u32(veorq_u32(vld1q_u32((const uint32_t *)a), vld1q_u32((const uint32_t *)b)),
                                             veorq_u32(vld1q_u32((const uint32_t *)a + 4), vld1q_u32((const uint32_t *)b + 4))),
                                   vorrq_u32(veorq_u32(vld1q_u32((const uint32_t *)a + 8), vld1q_u32((const uint32_t *)b + 8)),
                                             veorq_u32(vld1q_u32((const uint32_t *)a + 12), vld1q_u32((const uint32_t *)b + 12))));
    const uint32x2_t m = vorr_u32(vget_low_u32(d), vget_high_u32(d));
    return (vget_lane_u32(m, 0) | vget_lane_u32(m, 1)) == 0;
#else
    const uint32_t *x = (const uint32_t *)a, *y = (const uint32_t *)b;
    uint32_t diff = 0;
    for (int i = 0; i < 16; i++)
        diff |= x[i] ^ y[i];
    return diff == 0;
#endif
}

#if defined(__arm__) && defined(__ARM_NEON)
/* The Vita: a row of the product is a's row weighting b's rows, accumulated in the scalar
 * version's order (vmla rounds after the multiply, as the scalar code does on the A9: the
 * same bits; the scalar version below is the reference). Rows are loaded before any store:
 * `out` may be a or b. */
static void mat_mul(const float *a, const float *b, float *out)
{
    const float32x4_t b0 = vld1q_f32(b), b1 = vld1q_f32(b + 4), b2 = vld1q_f32(b + 8), b3 = vld1q_f32(b + 12);
    const float32x4_t a0 = vld1q_f32(a), a1 = vld1q_f32(a + 4), a2 = vld1q_f32(a + 8), a3 = vld1q_f32(a + 12);
#define MM_ROW(ai) \
    vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(b0, vget_low_f32(ai), 0), b1, vget_low_f32(ai), 1), \
                                  b2, vget_high_f32(ai), 0), b3, vget_high_f32(ai), 1)
    const float32x4_t r0 = MM_ROW(a0), r1 = MM_ROW(a1), r2 = MM_ROW(a2), r3 = MM_ROW(a3);
#undef MM_ROW
    vst1q_f32(out, r0);
    vst1q_f32(out + 4, r1);
    vst1q_f32(out + 8, r2);
    vst1q_f32(out + 12, r3);
}
#else
static void mat_mul(const float *a, const float *b, float *out)
{
    float r[16];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            r[i * 4 + j] = a[i * 4 + 0] * b[0 * 4 + j] + a[i * 4 + 1] * b[1 * 4 + j] +
                           a[i * 4 + 2] * b[2 * 4 + j] + a[i * 4 + 3] * b[3 * 4 + j];
    mat_copy(out, r);
}
#endif

/* Loads `m` into the projection or modelview matrix; leaves that matrix mode current. */
static void c_load_matrix(GLenum mode, const float *m)
{
    int proj = mode == GL_PROJECTION;
    float *slot = proj ? mcache.proj : mcache.mv;
    int *valid = proj ? &mcache.proj_valid : &mcache.mv_valid;
    if (!mcache.mode_valid || mcache.mode != mode) {
        mcache.mode_valid = 1;
        mcache.mode = mode;
        glMatrixMode(mode);
    }
    if (*valid && mat_equal(slot, m))
        return;
    mat_copy(slot, m);
    *valid = 1;
    glLoadMatrixf(m);
}

/* Column-major glOrtho matrix (computed in double like the GL call). */
static void ortho_matrix(double l, double r, double b, double t, double n, double f, float *m)
{
    memset(m, 0, 16 * sizeof(float));
    m[0] = (float)(2.0 / (r - l));
    m[5] = (float)(2.0 / (t - b));
    m[10] = (float)(-2.0 / (f - n));
    m[12] = (float)(-(r + l) / (r - l));
    m[13] = (float)(-(t + b) / (t - b));
    m[14] = (float)(-(f + n) / (f - n));
    m[15] = 1.0f;
}

static const float identity_matrix[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };

/* Current color (vitaGL re-uploads fragment uniforms on every change). GL leaves
 * the current color undefined after a draw with a color array, so such draws
 * reset the cache (color_cache_valid = 0). */
static float color_cache[4];
static int color_cache_valid;

static void c_color(float r, float g, float b, float a)
{
    if (color_cache_valid && color_cache[0] == r && color_cache[1] == g && color_cache[2] == b && color_cache[3] == a)
        return;
    color_cache_valid = 1;
    color_cache[0] = r;
    color_cache[1] = g;
    color_cache[2] = b;
    color_cache[3] = a;
    (glColor4f)(r, g, b, a);
}
#define glColor4f c_color

/* Paint the area outside the game image black (glClear alone is not reliable
 * outside the viewport on vitaGL). */
/* ---- render to texture (render_set_target): the targets ------------------ */

#define MAX_RTT 16
/* A render target texture is drawn through a framebuffer holding it (fbo), or
 * with MSAA through a multisampled one (msfbo). Its texture is made ready when
 * it is next sampled or read, once for all the draws since (rtt_finish): the
 * multisampled image resolved into it, then the post anti-aliasing of the
 * scene's target. */
static struct {
    GLuint tex, fbo, depth;
    GLuint msfbo, mscolor, msdepth;
    int w, h, samples, post, dirty;
    int scene;   /* 3D drawn into it (depth tested, not pretransformed) since its last finish */
    int wide;    /* made at the window's aspect ratio (widescreen) */
    GLuint depth_tex;          /* the scene's depth as a texture (ambient occlusion), else 0 */
    float ao_a, ao_b, ao_px, ao_py;   /* its last perspective (D3D _33, _43, and x/y scales as drawn) */
    float vp[16];              /* its camera this frame: view * projection (D3D, unjittered), for TAA */
    float vp_prev[16];         /* the last frame's */
    int vp_ok, vp_prev_ok;
    int scene_done;            /* the scene stage (AO, TAA) ran for this 3D */
} rtt[MAX_RTT];
static unsigned taa_frame;     /* the jitter sequence's position */
static int mat_invert(const float *m, float *out);
static int n_rtt;
static int cur_rtt = -1;     /* the bound target, -1: the window */

/* index + 1 of the target holding texture real, 0 if none */
static int rtt_index(GLuint real)
{
    for (int i = 0; i < n_rtt; i++)
        if (rtt[i].tex == real)
            return i + 1;
    return 0;
}

static int is_rtt(GLuint real) { return rtt_index(real) != 0; }

#if defined(__vita__)
/* Deferred full clears (punisher.cfg lazy_clear=0 turns them off). On the Vita a
 * glClear is a full-screen quad, and on a target with nothing drawn yet it opens
 * a GXM scene. The game clears its back buffer and then draws the frame into a
 * texture first (a scene holding nothing but that clear), and clears colour and
 * depth of a texture separately (two quads where one does). A full clear is kept
 * as pending for its target and done (colour and depth in one glClear) right
 * before the first draw on it; a later full clear of the same target before any
 * draw replaces what it covers. A texture's is done at the latest when another
 * target is bound (bk_target); the window's waits for its first draw. */
#define PEND_SCREEN 0xFFFFFFFFu
static struct PendClear {
    GLuint key;   /* the target's texture, PEND_SCREEN: the window */
    GLbitfield mask;
    float color[4];
    float z;
} pend[MAX_RTT + 1];
static int n_pend;
static uint32_t pend_merged, pend_done, pend_sampled;

static int lazy_clear_on(void)
{
    static int on = -1;
    if (on < 0) {
        on = 1;
        FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
        if (f) {
            char buf[128];
            while (fgets(buf, sizeof(buf), f))
                if (!strncmp(buf, "lazy_clear=", 11))
                    on = buf[11] != '0';
            fclose(f);
        }
        rt_log("render: deferred clears %s", on ? "on" : "off (lazy_clear=0)");
    }
    return on;
}

static GLuint pend_key_cur(void)
{
    return cur_rtt < 0 ? PEND_SCREEN : rtt[cur_rtt].tex;
}

static struct PendClear *pend_find(GLuint key)
{
    for (int i = 0; i < n_pend; i++)
        if (pend[i].key == key)
            return &pend[i];
    return NULL;
}

/* The clear, on the bound target (`e` is its entry); the entry goes. */
static void pend_run(struct PendClear *e)
{
    const GLbitfield mask = e->mask;
    if (mask & GL_COLOR_BUFFER_BIT) {
        glClearColor(e->color[0], e->color[1], e->color[2], e->color[3]);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }
    if (mask & GL_DEPTH_BUFFER_BIT) {
        glClearDepth(e->z);
        glDepthMask(GL_TRUE);
    }
    *e = pend[--n_pend];
    glDisable(GL_SCISSOR_TEST);
    glClear(mask);
    pend_done++;
    /* (depth mask and colour mask: re-applied from the render state by the next draw) */
}

/* Before anything drawn on the bound target. */
static void pend_flush_cur(void)
{
    if (!n_pend)
        return;
    struct PendClear *e = pend_find(pend_key_cur());
    if (e)
        pend_run(e);
}

/* Before a draw samples texture `real` (a target with its clear pending). */
static void pend_flush_sampled(GLuint real)
{
    struct PendClear *e = n_pend ? pend_find(real) : NULL;
    if (!e)
        return;
    const int i = rtt_index(real) - 1;
    if (i < 0) {
        *e = pend[--n_pend];
        return;
    }
    if (pend_sampled++ < 20u)
        rt_log("render: deferred clear done for a target sampled before drawn (%ux%u)", rtt[i].w, rtt[i].h);
    glBindFramebuffer(GL_FRAMEBUFFER, rtt[i].fbo);
    pend_run(e);
    glBindFramebuffer(GL_FRAMEBUFFER, cur_rtt < 0 ? 0 : rtt[cur_rtt].fbo);
}

/* A target made again or gone: its pending clear goes with it. */
static void pend_drop(GLuint key)
{
    struct PendClear *e = n_pend ? pend_find(key) : NULL;
    if (e)
        *e = pend[--n_pend];
}

void bk_clear_flush(const void *unused)
{
    (void)unused;
    pend_flush_cur();
}
#else
static void pend_flush_cur(void)
{
}
void bk_clear_flush(const void *unused)
{
    (void)unused;
}
#endif

static int wide_drawn;   /* the window got a draw over its whole width this frame */

void bk_bars(const void *unused)
{
    (void)unused;
    pend_flush_cur();
    if (wide_drawn) {
        wide_drawn = 0;
        return;
    }
    if (B.vp_w == B.fb_w && B.vp_h == B.fb_h)
        return;
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);
    glActiveTexture(GL_TEXTURE1);
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glDisable(GL_TEXTURE_2D);
    c_viewport(0, 0, B.fb_w, B.fb_h);
    float m[16];
    ortho_matrix(0, B.fb_w, 0, B.fb_h, -1, 1, m);
    c_load_matrix(GL_PROJECTION, m);
    c_load_matrix(GL_MODELVIEW, identity_matrix);
    c_color(0, 0, 0, 1);
    float x0 = (float)B.vp_x, x1 = (float)(B.vp_x + B.vp_w), y0 = (float)B.vp_y, y1 = (float)(B.vp_y + B.vp_h);
    float w = (float)B.fb_w, h = (float)B.fb_h;
    const float quads[4][4] = { { 0, 0, x0, h }, { x1, 0, w, h }, { 0, 0, w, y0 }, { 0, y1, w, h } };
    glBegin(GL_QUADS);
    for (int i = 0; i < 4; i++) {
        glVertex2f(quads[i][0], quads[i][1]);
        glVertex2f(quads[i][2], quads[i][1]);
        glVertex2f(quads[i][2], quads[i][3]);
        glVertex2f(quads[i][0], quads[i][3]);
    }
    glEnd();
}

void bk_init(const void *unused)
{
    (void)unused;
    c_viewport(0, 0, B.fb_w, B.fb_h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

/* Game pixel rectangle -> GL window rectangle (y up). Every 3D draw asks for the
 * same rectangle: the last result is kept (the 64-bit divisions are library
 * calls on the Vita). */
static void to_fb(int32_t x, int32_t y, int32_t w, int32_t h, GLint *ox, GLint *oy, GLsizei *ow, GLsizei *oh)
{
    static int32_t key[10], out[4];
    static int valid;
    const int32_t k[10] = { x, y, w, h, B.vp_x, B.vp_y, B.vp_w, B.vp_h, B.rt_w, B.rt_h };
    int same = valid;
    for (int i = 0; i < 10; i++)
        same &= k[i] == key[i];
    if (same) {
        *ox = out[0];
        *oy = out[1];
        *ow = out[2];
        *oh = out[3];
        return;
    }
    int32_t x0 = (int32_t)((int64_t)x * B.vp_w / B.rt_w);
    int32_t x1 = (int32_t)((int64_t)(x + w) * B.vp_w / B.rt_w);
    int32_t y0 = (int32_t)((int64_t)y * B.vp_h / B.rt_h);
    int32_t y1 = (int32_t)((int64_t)(y + h) * B.vp_h / B.rt_h);
    *ox = B.vp_x + x0;
    *oy = B.vp_y + B.vp_h - y1;
    *ow = x1 - x0;
    *oh = y1 - y0;
    for (int i = 0; i < 10; i++)
        key[i] = k[i];
    out[0] = *ox;
    out[1] = *oy;
    out[2] = *ow;
    out[3] = *oh;
    valid = 1;
}

static int use_z_remap(void)
{
    return B.z_remap != (B.diag == DIAG_FLIP_ZREMAP);
}

/* Depth range for clip z in D3D form ([0,w]): GL maps NDC [-1,1] to [n,f], so
 * NDC [0,1] lands on [minz,maxz] with n = 2 minz - maxz. */
static void d3d_depth_range(float minz, float maxz)
{
    c_depthrange(2.0f * minz - maxz, maxz);
}

/* Orthographic projection over the whole render target in D3D pixel coordinates.
 * D3D samples pixel centers at integer coordinates, GL at +0.5, so the image is
 * moved by half a pixel. When the game image is scaled up, though, every window
 * pixel samples the texture, not just the game pixel's center: a point-sampled
 * texture mapped one texel per pixel (font glyphs) then shows half a texel of the
 * neighbouring glyph along the edges. Such draws (texel_snap) skip the offset, so
 * each game pixel covers exactly one texel; they end up half a game pixel lower
 * and to the right. */
/* ---- widescreen (hor+) ----------------------------------------------------
 * The game draws for a 4:3 screen. With the widescreen setting the window, and
 * the full-size targets made at its aspect ratio (TargetCmd.wide), have two
 * regions: the whole width, where the 3D goes (its perspective widened to the
 * region's aspect, more field of view to the sides) and the game's full-screen
 * passes over it; and the centred 4:3 one, for the rest of the 2D (HUD, menus,
 * movies, and the sprites the game projects itself for 4:3). */
typedef struct Region {
    GLint x, y;
    GLsizei w, h;
} Region;

static int target_wide(void)
{
    if (cur_rtt >= 0)
        return rtt[cur_rtt].wide;
    return g_settings.widescreen && (int64_t)B.fb_w * 3 > (int64_t)B.fb_h * 4 + B.fb_h / 50;
}

static Region region_full(void)
{
    Region r = { B.vp_x, B.vp_y, B.vp_w, B.vp_h };
    if (cur_rtt < 0 && target_wide()) {
        r.x = 0;
        r.y = 0;
        r.w = B.fb_w;
        r.h = B.fb_h;
    }
    return r;
}

static Region region_43(void)
{
    Region r = { B.vp_x, B.vp_y, B.vp_w, B.vp_h };
    if (cur_rtt >= 0 && rtt[cur_rtt].wide) {
        r.w = (GLsizei)((int64_t)B.vp_h * B.rt_w / B.rt_h);
        r.x = B.vp_x + (B.vp_w - r.w) / 2;
    }
    return r;
}

/* The side of a draw's anchor (hud_anchor.c, render.h): HUD_LEFT or HUD_RIGHT
 * for a piece at that edge, 0 for the 4:3 middle. */
static uint32_t anchor_side(uint32_t anchor)
{
    switch (anchor) {
    case HUD_LEFT: case SUB_LEFT: case MENU_LEFT:
        return HUD_LEFT;
    case HUD_RIGHT: case SUB_RIGHT: case MENU_RIGHT:
        return HUD_RIGHT;
    default:
        return 0;
    }
}

/* The 4:3 region of a draw anchored at a side (hud_anchor.c): moved to that
 * side of the wide region, hud_margin % of its width away from the edge (never
 * past where the game put it). */
static Region region_hud(uint32_t anchor)
{
    Region r = region_43(), f = region_full();
    int m = g_settings.hud_margin < 0 ? 0 : g_settings.hud_margin > 15 ? 15 : g_settings.hud_margin;
    GLint margin = (GLint)((int64_t)f.w * m / 100);
    if (anchor == HUD_LEFT) {
        GLint x = f.x + margin;
        r.x = x < r.x ? x : r.x;
    } else {
        GLint x = f.x + f.w - r.w - margin;
        r.x = x > r.x ? x : r.x;
    }
    return r;
}

/* A pre-transformed draw over the whole game screen that shows a render target
 * (the scene, its glow) or no texture (fades, flashes) takes the whole width;
 * any other 2D the 4:3 region. Reads the positions of client arrays, and of the
 * Vita's GPU arena (vbo_data: CPU-visible, the positions at offset A.pos), where
 * every packed draw goes: without it the game's full-screen passes stayed 4:3
 * there (a lighter band in the middle of the 16:9 screen). */
static int draw_is_fullscreen_pass(const DrawCmd *d)
{
    if (d->nv < 3 || d->nv > 64)
        return 0;
    const uint8_t *p;
    if (d->A.vbo) {
        if (!d->A.vbo_data)
            return 0;
        p = (const uint8_t *)d->A.vbo_data + (uintptr_t)d->A.pos;
    } else {
        if (!d->A.pos)
            return 0;
        p = d->A.pos;
    }
    if (d->stage[0].tex && !is_rtt(rq_tex_name(d->stage[0].tex)))
        return 0;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (uint32_t i = 0; i < d->nv; i++) {
        const float *v = (const float *)(const void *)(p + (size_t)i * (size_t)d->A.stride);
        x0 = v[0] < x0 ? v[0] : x0;
        x1 = v[0] > x1 ? v[0] : x1;
        y0 = v[1] < y0 ? v[1] : y0;
        y1 = v[1] > y1 ? v[1] : y1;
    }
    return x0 <= 1.0f && y0 <= 1.0f && x1 >= (float)B.rt_w - 1.0f && y1 >= (float)B.rt_h - 1.0f;
}

static void load_screen_matrix(float *m)
{
    if (use_z_remap()) {
        c_depthrange(0.0f, 1.0f);
    } else {
        m[10] = 1.0f;   /* clip z = screen z */
        m[14] = 0.0f;
        d3d_depth_range(0.0f, 1.0f);
    }
    c_load_matrix(GL_PROJECTION, m);
    c_load_matrix(GL_MODELVIEW, identity_matrix);
}

static void load_screen_ortho_in(Region r, int texel_snap)
{
    c_viewport(r.x, r.y, r.w, r.h);
    double off = texel_snap && (r.w != B.rt_w || r.h != B.rt_h) ? 0.0 : 0.5;
    float m[16];
    ortho_matrix(-off, B.rt_w - off, B.rt_h - off, -off, 0.0, -1.0, m);
    if (use_z_remap()) {
        c_depthrange(0.0f, 1.0f);
    } else {
        m[10] = 1.0f;   /* clip z = screen z */
        m[14] = 0.0f;
        d3d_depth_range(0.0f, 1.0f);
    }
    c_load_matrix(GL_PROJECTION, m);
    c_load_matrix(GL_MODELVIEW, identity_matrix);
}

/* The wide screen's side beyond the 4:3 region's left (left) or right edge, from
 * inset game pixels inside that edge (a band's mirror: its edge column not
 * twice; a picture's backdrop starts at the edge, the picture whole, as in 4:3):
 * its viewport, 0 if there is no side. */
static int side_viewport(int left, int inset, Region *v)
{
    const Region r = region_43(), f = region_full();
    const GLint in = (GLint)((int64_t)inset * r.w / B.rt_w);
    v->x = left ? f.x : r.x + r.w - in;
    v->w = left ? r.x + in - f.x : f.x + f.w - v->x;
    v->y = r.y;
    v->h = r.h;
    if (v->w <= in)
        return 0;
    c_viewport(v->x, v->y, v->w, v->h);
    return 1;
}

/* A side (side_viewport) showing the game's screen mirrored at x = inset (left)
 * or its width - inset (right): a band (a header's, a cutscene's bars) goes on
 * past the 4:3 edge, without its edge's last column twice. */
static void load_side_mirror(int left, int inset, const Region *v)
{
    const double s = (double)region_43().w / (double)B.rt_w, span = (double)v->w / s;
    float m[16];
    if (left)
        ortho_matrix(inset + span, inset, B.rt_h - 0.5, -0.5, 0.0, -1.0, m);
    else
        ortho_matrix(B.rt_w - inset, B.rt_w - inset - span, B.rt_h - 0.5, -0.5, 0.0, -1.0, m);
    load_screen_matrix(m);
}

/* A side (side_viewport) showing the game's screen scaled to cover the whole
 * wide width (cropped above and below), moved by (dx, dy) game pixels: a
 * picture's backdrop, blurred by passes at a few offsets. */
static void load_side_cover(const Region *v, double dx, double dy)
{
    const Region f = region_full();
    const double cs = (double)f.w / (double)B.rt_w;
    const double l = (double)(v->x - f.x) / cs + dx, r = (double)(v->x + v->w - f.x) / cs + dx;
    const double half = (double)v->h / cs / 2.0, mid = (double)B.rt_h / 2.0 + dy;
    float m[16];
    ortho_matrix(l, r, mid + half, mid - half, 0.0, -1.0, m);
    load_screen_matrix(m);
}

static void load_screen_ortho(int texel_snap)
{
    load_screen_ortho_in(region_43(), texel_snap);
}

#if defined(__vita__)
/* vitaGL applies a scissor region only when it draws (a stencil pass that also
 * obeys the depth state), not to glClear, which then clears the whole screen
 * (the cutscene's white background over its black bars). A partial clear is a
 * quad instead: the colour, and the depth at c->z, written over the rectangle. */
static void clear_rect_quad(const ClearCmd *c, uint32_t i)
{
    const GLboolean cm = (c->mask & GL_COLOR_BUFFER_BIT) ? GL_TRUE : GL_FALSE;
    glColorMask(cm, cm, cm, cm);
    if (c->mask & GL_DEPTH_BUFFER_BIT) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_ALWAYS);
        glDepthMask(GL_TRUE);
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    glDisable(GL_SCISSOR_TEST);
    glActiveTexture(GL_TEXTURE1);
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_POLYGON_OFFSET_FILL);
    c_viewport(0, 0, B.fb_w, B.fb_h);
    c_depthrange(0.0f, 1.0f);
    float m[16];
    ortho_matrix(0, B.fb_w, 0, B.fb_h, -1, 1, m);
    c_load_matrix(GL_MODELVIEW, identity_matrix);
    c_load_matrix(GL_PROJECTION, m);
    c_color(c->color[0], c->color[1], c->color[2], c->color[3]);
    /* window depth z: ndc 2z - 1, eye -(2z - 1) under this ortho */
    const float z = 1.0f - 2.0f * c->z;
    const float x0 = (float)c->r[i].x, y0 = (float)c->r[i].y;
    const float x1 = x0 + (float)c->r[i].w, y1 = y0 + (float)c->r[i].h;
    glBegin(GL_QUADS);
    glVertex3f(x0, y0, z);
    glVertex3f(x1, y0, z);
    glVertex3f(x1, y1, z);
    glVertex3f(x0, y1, z);
    glEnd();
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}
#endif

static uint64_t bk_clock_us(void)
{
#if defined(__vita__)
    return sceKernelGetProcessTimeWide();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000ull + (uint64_t)t.tv_nsec / 1000ull;
#endif
}

/* Time inside the clears since start (render_gl.c's GPU report: on the Vita a
 * clear that opens a scene waits there for the GPU to give the target back). */
uint64_t bk_clear_us_total;

void bk_clear(const void *p)
{
    const ClearCmd *c = p;
    /* Count of the clears (logged every 2000): calls, rectangles, how drawn, time. */
    static uint32_t n_calls, n_full, n_quad;
    static uint64_t us, t_first;
    const uint64_t t0 = bk_clock_us();
    if (!t_first)
        t_first = t0;
    n_calls++;
    for (uint32_t i = 0; i < c->n; i++) {
        if (c->r[i].full)
            n_full++;
        else
            n_quad++;
    }
#if defined(__vita__)
    int all_full = c->n > 0;
    for (uint32_t i = 0; i < c->n; i++)
        all_full &= c->r[i].full;
    if (all_full && lazy_clear_on()) {
        const GLuint key = pend_key_cur();
        struct PendClear *e = pend_find(key);
        if (e)
            pend_merged++;
        else {
            e = &pend[n_pend++];
            e->key = key;
            e->mask = 0;
        }
        if (c->mask & GL_COLOR_BUFFER_BIT)
            memcpy(e->color, c->color, sizeof(e->color));
        if (c->mask & GL_DEPTH_BUFFER_BIT)
            e->z = c->z;
        e->mask |= c->mask;
        goto counted;
    }
    pend_flush_cur();
#endif
    if (c->mask & GL_COLOR_BUFFER_BIT) {
        glClearColor(c->color[0], c->color[1], c->color[2], c->color[3]);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }
    if (c->mask & GL_DEPTH_BUFFER_BIT) {
        glClearDepth(c->z);
        glDepthMask(GL_TRUE);
    }
    /* vitaGL emulates the scissor by drawing a full-screen quad that obeys the
     * current depth state, so scissoring must never happen with depth writes on
     * unless depth is being cleared anyway, and is skipped for full clears. */
    for (uint32_t i = 0; i < c->n; i++) {
        if (c->r[i].full) {
            glDisable(GL_SCISSOR_TEST);
            glClear(c->mask);
            continue;
        }
#if defined(__vita__)
        clear_rect_quad(c, i);
        continue;
#endif
        if (c->restore_mask)
            glDepthMask(GL_FALSE);
        glEnable(GL_SCISSOR_TEST);
        glScissor(c->r[i].x, c->r[i].y, c->r[i].w, c->r[i].h);
        glClear(c->mask);
        glDisable(GL_SCISSOR_TEST);
    }
#if defined(__vita__)
counted:;
#endif
    const uint64_t dt = bk_clock_us() - t0;
    us += dt;
    bk_clear_us_total += dt;
    if (n_calls == 2000u) {
        rt_log("render: 2000 clears in %.1f s: %u full, %u as quads, %.2f ms inside", (double)(t0 - t_first) / 1e6,
               n_full, n_quad, (double)us / 1000.0);
#if defined(__vita__)
        if (lazy_clear_on())
            rt_log("render: deferred clears: %u done, %u merged into another, %u for a sampled target", pend_done,
                   pend_merged, pend_sampled);
        pend_done = pend_merged = 0;
#endif
        n_calls = n_full = n_quad = 0;
        us = 0;
        t_first = t0;
    }
    /* Depth mask is re-applied from the render state on the next draw. */
}

/* ---- 2D ----------------------------------------------------------------- */

static int blit_tex_w, blit_tex_h;

void bk_quad(const void *p)
{
    const QuadCmd *q = p;
    pend_flush_cur();
    const int w = q->w, h = q->h;
    glBindTexture(GL_TEXTURE_2D, rq_tex_name(q->tex));
#if defined(__vita__)
    /* vitaGL's glTexSubImage2D writes in place while earlier draws of this frame are
     * still queued on the GPU; a full glTexImage2D gets fresh storage. */
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, q->px);
    blit_tex_w = w;
    blit_tex_h = h;
#else
    if (w != blit_tex_w || h != blit_tex_h) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, q->px);
        blit_tex_w = w;
        blit_tex_h = h;
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, q->px);
    }
#endif
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glActiveTexture(GL_TEXTURE1);
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);
    glDisable(GL_SCISSOR_TEST);
    if (q->blend) {
        glEnable(GL_ALPHA_TEST);
        glAlphaFunc(GL_GREATER, 0.0f);
    } else {
        glDisable(GL_ALPHA_TEST);
    }
    glDisable(GL_BLEND);
    load_screen_ortho(0);
    float m[16];
    ortho_matrix(0, B.rt_w, B.rt_h, 0, -1, 1, m);
    c_load_matrix(GL_PROJECTION, m);
    const Rect *sr = &q->sr, *dr = &q->dr;
    float u0 = (float)sr->l / (float)w, u1 = (float)sr->r / (float)w;
    float v0 = (float)sr->t / (float)h, v1 = (float)sr->b / (float)h;
    glBegin(GL_QUADS);
    glTexCoord2f(u0, v0);
    glVertex2f((float)dr->l, (float)dr->t);
    glTexCoord2f(u1, v0);
    glVertex2f((float)dr->r, (float)dr->t);
    glTexCoord2f(u1, v1);
    glVertex2f((float)dr->r, (float)dr->b);
    glTexCoord2f(u0, v1);
    glVertex2f((float)dr->l, (float)dr->b);
    glEnd();
}

#if defined(__vita__)
/* The paused game's 3D (render_gl.c, the frozen pause): the scene target's colour
 * kept in a texture of its own when the pause menu is first drawn over it
 * (bk_freeze_save), then drawn back each frame in place of the scene
 * (bk_freeze_restore). Both are draws (a full-screen quad): the copy reads the
 * target in a scene after its own, as the game's composite does. */
static GLuint frz_tex, frz_fbo, frz_src;
static int frz_w, frz_h;

static void frz_copy(GLuint src, int w, int h)
{
    glActiveTexture(GL_TEXTURE1);
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, src);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_BLEND);
    c_viewport(0, 0, w, h);
    float m[16];
    ortho_matrix(0, 1, 0, 1, -1, 1, m);
    c_load_matrix(GL_PROJECTION, m);
    c_load_matrix(GL_MODELVIEW, identity_matrix);
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, 0.0f);
    glVertex2f(0.0f, 0.0f);
    glTexCoord2f(1.0f, 0.0f);
    glVertex2f(1.0f, 0.0f);
    glTexCoord2f(1.0f, 1.0f);
    glVertex2f(1.0f, 1.0f);
    glTexCoord2f(0.0f, 1.0f);
    glVertex2f(0.0f, 1.0f);
    glEnd();
    /* (the next draw sets its own viewport, matrices and state) */
}

void bk_freeze_save(const void *p)
{
    const GLuint real = rq_tex_name(*(const GLuint *)p);
    const int i = rtt_index(real) - 1;
    frz_src = 0;
    if (i < 0 || i != cur_rtt)
        return;
    pend_flush_cur();
    const int w = rtt[i].w, h = rtt[i].h;
    if (!frz_tex || frz_w != w || frz_h != h) {
        if (!frz_tex) {
            glGenTextures(1, &frz_tex);
            glGenFramebuffers(1, &frz_fbo);
        }
        glBindTexture(GL_TEXTURE_2D, frz_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindFramebuffer(GL_FRAMEBUFFER, frz_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, frz_tex, 0);
        frz_w = w;
        frz_h = h;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, frz_fbo);
    frz_copy(real, w, h);
    glBindFramebuffer(GL_FRAMEBUFFER, rtt[i].fbo);
    frz_src = real;
}

void bk_freeze_restore(const void *p)
{
    const GLuint real = rq_tex_name(*(const GLuint *)p);
    const int i = rtt_index(real) - 1;
    if (!frz_src || real != frz_src || i < 0 || i != cur_rtt)
        return;
    pend_flush_cur();
    frz_copy(frz_tex, rtt[i].w, rtt[i].h);   /* (stretched if the target was made again at another size) */
}
#endif

/* The game image's GL rectangle (y up). */
static void game_rect(GLint *x, GLint *y, GLsizei *w, GLsizei *h)
{
    *x = B.vp_x;
    *y = B.vp_y;
    *w = B.vp_w;
    *h = B.vp_h;
}

#if !defined(__vita__)
static GLuint keep_tex;
static int keep_tex_w, keep_tex_h;

void bk_keep_save(const void *unused)
{
    (void)unused;
    GLint x, y;
    GLsizei w, h;
    game_rect(&x, &y, &w, &h);
    if (!keep_tex)
        glGenTextures(1, &keep_tex);
    glBindTexture(GL_TEXTURE_2D, keep_tex);
    if (w != keep_tex_w || h != keep_tex_h) {
        glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, x, y, w, h, 0);
        keep_tex_w = w;
        keep_tex_h = h;
    } else {
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, x, y, w, h);
    }
}
#else
void bk_keep_save(const void *unused) { (void)unused; }
#endif

void bk_keep_restore(const void *unused)
{
    (void)unused;
    pend_flush_cur();
    GLint x, y;
    GLsizei w, h;
    game_rect(&x, &y, &w, &h);
#if defined(__vita__)
    /* A GPU copy of the frame on screen (vitaGL reads the display's front buffer). */
    glReadBuffer(GL_FRONT);
    glBlitFramebuffer(x, y, x + w, y + h, x, y, x + w, y + h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glReadBuffer(GL_BACK);
#else
    if (!keep_tex || keep_tex_w != w || keep_tex_h != h)
        return;
    glBindTexture(GL_TEXTURE_2D, keep_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glActiveTexture(GL_TEXTURE1);
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_BLEND);
    load_screen_ortho(0);
    float m[16];
    ortho_matrix(0, B.rt_w, B.rt_h, 0, -1, 1, m);
    c_load_matrix(GL_PROJECTION, m);
    /* The copy is bottom-up. */
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, 1.0f);
    glVertex2f(0.0f, 0.0f);
    glTexCoord2f(1.0f, 1.0f);
    glVertex2f((float)B.rt_w, 0.0f);
    glTexCoord2f(1.0f, 0.0f);
    glVertex2f((float)B.rt_w, (float)B.rt_h);
    glTexCoord2f(0.0f, 0.0f);
    glVertex2f(0.0f, (float)B.rt_h);
    glEnd();
#endif
}

/* ---- 3D state ----------------------------------------------------------- */

static GLenum gl_blend(uint32_t b)
{
    switch (b) {
    case 1: return GL_ZERO;
    case 2: return GL_ONE;
    case 3: return GL_SRC_COLOR;
    case 4: return GL_ONE_MINUS_SRC_COLOR;
    case 5: return GL_SRC_ALPHA;
    case 6: return GL_ONE_MINUS_SRC_ALPHA;
    case 7: return GL_DST_ALPHA;
    case 8: return GL_ONE_MINUS_DST_ALPHA;
    case 9: return GL_DST_COLOR;
    case 10: return GL_ONE_MINUS_DST_COLOR;
    case 11: return GL_SRC_ALPHA_SATURATE;
    default: return GL_ONE;
    }
}

/* D3DBLENDOP: ADD 1, SUBTRACT 2, REVSUBTRACT 3, MIN 4, MAX 5. */
static GLenum gl_blend_op(uint32_t op)
{
    switch (op) {
    case 2: return GL_FUNC_SUBTRACT;
    case 3: return GL_FUNC_REVERSE_SUBTRACT;
    case 4: return GL_MIN;
    case 5: return GL_MAX;
    default: return GL_FUNC_ADD;
    }
}

static GLenum gl_cmp(uint32_t f)
{
    switch (f) {
    case 1: return GL_NEVER;
    case 2: return GL_LESS;
    case 3: return GL_EQUAL;
    case 4: return GL_LEQUAL;
    case 5: return GL_GREATER;
    case 6: return GL_NOTEQUAL;
    case 7: return GL_GEQUAL;
    default: return GL_ALWAYS;
    }
}

static void color4(uint32_t argb, float *out)
{
    out[0] = ((argb >> 16) & 0xFFu) / 255.0f;
    out[1] = ((argb >> 8) & 0xFFu) / 255.0f;
    out[2] = (argb & 0xFFu) / 255.0f;
    out[3] = (argb >> 24) / 255.0f;
}

/* D3DTA_* -> GL combiner source/operand. */
static void ta_to_gl(uint32_t ta, int alpha, GLenum *src, GLenum *op)
{
    switch (ta & 0xFu) {
    case 0: *src = GL_PRIMARY_COLOR; break;
    case 1: *src = GL_PREVIOUS; break;
    case 2: *src = GL_TEXTURE; break;
    case 3: *src = GL_CONSTANT; break;
    default: *src = GL_PRIMARY_COLOR; break;   /* SPECULAR: not supported as a combiner input */
    }
    int comp = (ta & 0x10u) != 0;
    int rep = (ta & 0x20u) != 0 || alpha;
    if (rep)
        *op = comp ? GL_ONE_MINUS_SRC_ALPHA : GL_SRC_ALPHA;
    else
        *op = comp ? GL_ONE_MINUS_SRC_COLOR : GL_SRC_COLOR;
}

static void setup_combiner(int alpha, uint32_t op, uint32_t a1, uint32_t a2)
{
    GLenum combine = alpha ? GL_COMBINE_ALPHA : GL_COMBINE_RGB;
    GLenum src0 = alpha ? GL_SRC0_ALPHA : GL_SRC0_RGB, src1 = alpha ? GL_SRC1_ALPHA : GL_SRC1_RGB;
    GLenum src2 = alpha ? GL_SRC2_ALPHA : GL_SRC2_RGB;
    GLenum op0 = alpha ? GL_OPERAND0_ALPHA : GL_OPERAND0_RGB, op1 = alpha ? GL_OPERAND1_ALPHA : GL_OPERAND1_RGB;
    GLenum op2 = alpha ? GL_OPERAND2_ALPHA : GL_OPERAND2_RGB;
    GLenum scale = alpha ? GL_ALPHA_SCALE : GL_RGB_SCALE;
    GLenum s, o;
    GLenum mode = GL_MODULATE;
    float sc = 1.0f;
    uint32_t first = a1, second = a2;
    switch (op) {
    case 2: mode = GL_REPLACE; break;
    case 3: mode = GL_REPLACE; first = a2; break;
    case 4: mode = GL_MODULATE; break;
    case 5: mode = GL_MODULATE; sc = 2.0f; break;
    case 6: mode = GL_MODULATE; sc = 4.0f; break;
    case 7: mode = GL_ADD; break;
    case 8: mode = GL_ADD_SIGNED; break;
    case 9: mode = GL_ADD_SIGNED; sc = 2.0f; break;
    case 10: mode = GL_SUBTRACT; break;
    case 12: case 13: case 14: case 16:
        mode = GL_INTERPOLATE;
        break;
    default: mode = GL_MODULATE; break;
    }
    glTexEnvi(GL_TEXTURE_ENV, combine, (GLint)mode);
    ta_to_gl(first, alpha, &s, &o);
    glTexEnvi(GL_TEXTURE_ENV, src0, (GLint)s);
    glTexEnvi(GL_TEXTURE_ENV, op0, (GLint)o);
    ta_to_gl(second, alpha, &s, &o);
    glTexEnvi(GL_TEXTURE_ENV, src1, (GLint)s);
    glTexEnvi(GL_TEXTURE_ENV, op1, (GLint)o);
    if (mode == GL_INTERPOLATE) {
        GLenum is = op == 12 ? GL_PRIMARY_COLOR : op == 13 ? GL_TEXTURE : op == 14 ? GL_CONSTANT : GL_PREVIOUS;
        glTexEnvi(GL_TEXTURE_ENV, src2, (GLint)is);
        glTexEnvi(GL_TEXTURE_ENV, op2, GL_SRC_ALPHA);
    }
    /* glTexEnvfv: vitaGL only marks the scale uniform dirty through the vector form. */
    if (B.diag == DIAG_USEPROGRAM) {
        const GLfloat scv[4] = { sc, sc, sc, sc };
        glTexEnvfv(GL_TEXTURE_ENV, scale, scv);
    } else {
        glTexEnvf(GL_TEXTURE_ENV, scale, sc);
    }
}

/* Returns the number of active texture stages. */
/* ---- render to texture (render_set_target) ------------------------------ */

/* MSAA samples for the render targets: the setting, at most what GL allows. */
static int msaa_samples(void)
{
#if defined(__vita__)
    return 0;
#else
    static GLint max_samples = -1;
    if (max_samples < 0) {
        glGetIntegerv(GL_MAX_SAMPLES, &max_samples);
        rt_log("render to texture: up to %d MSAA samples", max_samples);
    }
    int n = g_settings.msaa;
    if (n > max_samples)
        n = max_samples;
    return n > 1 ? n : 0;
#endif
}

/* The scene stage of a post target: ambient occlusion and TAA, on the 3D alone.
 * Runs when the 3D is over: at the first 2D draw after it (the HUD and the
 * game's full-screen passes are drawn into the same target and must not be
 * occluded or reprojected), or when the target is sampled. */
static void rtt_scene_post(int i)
{
#if !defined(__vita__)
    if (!rtt[i].post || !rtt[i].scene || rtt[i].scene_done)
        return;
    rtt[i].scene_done = 1;
    int with_ao = g_settings.ao && rtt[i].depth_tex && rtt[i].ao_px != 0.0f;
    int with_taa = g_settings.post_aa == 3 && rtt[i].depth_tex && rtt[i].vp_ok;
    if (!with_ao && !with_taa)
        return;
    GLint draw_fbo = 0, read_fbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fbo);
    if (rtt[i].samples) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, rtt[i].msfbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, rtt[i].fbo);
        glBlitFramebuffer(0, 0, rtt[i].w, rtt[i].h, 0, 0, rtt[i].w, rtt[i].h, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT,
                          GL_NEAREST);
    }
    PostAO ao = { rtt[i].depth_tex, with_ao ? g_settings.ao_strength : 0, rtt[i].ao_a, rtt[i].ao_b, rtt[i].ao_px,
                  rtt[i].ao_py, { 0 }, 1 };
    if (with_taa) {
        /* this frame's clip space -> the last frame's: inverse(VP) * VP_prev */
        float inv[16];
        if (rtt[i].vp_prev_ok && mat_invert(rtt[i].vp, inv)) {
            mat_mul(inv, rtt[i].vp_prev, ao.reproj);
            ao.taa_reset = 0;
        }
        memcpy(rtt[i].vp_prev, rtt[i].vp, sizeof(rtt[i].vp));
        rtt[i].vp_prev_ok = 1;
        rtt[i].vp_ok = 0;
        taa_frame++;
    }
    post_aa_run(rtt[i].tex, rtt[i].fbo, rtt[i].w, rtt[i].h, with_taa ? 3 : 0, 0, 0, &ao,
                rtt[i].samples ? rtt[i].msfbo : 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw_fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_fbo);
#else
    (void)i;
#endif
}

static void rtt_finish(int i)
{
#if !defined(__vita__)
    if (!rtt[i].dirty)
        return;
    rtt[i].dirty = i == cur_rtt;   /* still bound: more draws may come */
    rtt_scene_post(i);
    int mode = g_settings.post_aa == 3 ? 0 : g_settings.post_aa;   /* TAA ran in the scene stage */
    int post = rtt[i].post && rtt[i].scene && (mode || g_settings.sharpen || g_settings.brightness_boost);
    rtt[i].scene = 0;
    rtt[i].scene_done = 0;
    if (!rtt[i].samples && !post)
        return;
    GLint draw_fbo = 0, read_fbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fbo);
    if (rtt[i].samples) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, rtt[i].msfbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, rtt[i].fbo);
        glBlitFramebuffer(0, 0, rtt[i].w, rtt[i].h, 0, 0, rtt[i].w, rtt[i].h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    if (post)
        post_aa_run(rtt[i].tex, rtt[i].fbo, rtt[i].w, rtt[i].h, mode, g_settings.sharpen, g_settings.brightness_boost,
                    NULL, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw_fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_fbo);
#else
    (void)i;
#endif
}

void bk_resolve(void)
{
#if !defined(__vita__)
    if (cur_rtt < 0)
        return;
    rtt_finish(cur_rtt);
    /* the read that follows comes from the texture */
    glBindFramebuffer(GL_READ_FRAMEBUFFER, rtt[cur_rtt].fbo);
#endif
}

static void rtt_free(int i)
{
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &rtt[i].fbo);
    if (rtt[i].depth)
        glDeleteRenderbuffers(1, &rtt[i].depth);
    if (rtt[i].depth_tex)
        glDeleteTextures(1, &rtt[i].depth_tex);
    if (rtt[i].msfbo) {
        glDeleteFramebuffers(1, &rtt[i].msfbo);
        glDeleteRenderbuffers(1, &rtt[i].mscolor);
        glDeleteRenderbuffers(1, &rtt[i].msdepth);
    }
}

void bk_target(const void *p)
{
    const TargetCmd *t = p;
#if defined(__vita__)
    /* A texture's deferred clear is done before leaving it: done later, when the
     * texture is sampled, it would rebind its target in the middle of another
     * target's scene. The window's waits (the window is never sampled). */
    if (n_pend && cur_rtt >= 0)
        pend_flush_cur();
#endif
    if (!t->tex) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        cur_rtt = -1;
        return;
    }
    GLuint real = rq_tex_name(t->tex);
    int samples = msaa_samples();
    int i;
    for (i = 0; i < n_rtt; i++)
        if (rtt[i].tex == real)
            break;
    if (i < n_rtt && (rtt[i].w != t->w || rtt[i].h != t->h || rtt[i].samples != samples)) {
        /* The same texture at another size or MSAA (the output or a setting
         * changed): made again. */
#if defined(__vita__)
        pend_drop(rtt[i].tex);
#endif
        rtt_free(i);
        rtt[i] = rtt[--n_rtt];
        if (cur_rtt == n_rtt)
            cur_rtt = i;
        i = n_rtt;
    }
    if (i == n_rtt) {
        if (n_rtt == MAX_RTT) {
            rt_log("render to texture: more than %d targets", MAX_RTT);
            return;
        }
        n_rtt++;
        memset(&rtt[i], 0, sizeof(rtt[i]));
        rtt[i].tex = real;
        rtt[i].w = t->w;
        rtt[i].h = t->h;
        rtt[i].samples = samples;
        glBindTexture(GL_TEXTURE_2D, real);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, t->w, t->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glGenFramebuffers(1, &rtt[i].fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, rtt[i].fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, real, 0);
#if !defined(__vita__)
        if (t->post) {
            /* the scene's depth as a texture, for the ambient occlusion */
            glGenTextures(1, &rtt[i].depth_tex);
            glBindTexture(GL_TEXTURE_2D, rtt[i].depth_tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, t->w, t->h, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_TEXTURE_MODE, GL_LUMINANCE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
            glBindTexture(GL_TEXTURE_2D, real);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, rtt[i].depth_tex, 0);
        } else
#endif
        {
            glGenRenderbuffers(1, &rtt[i].depth);
            glBindRenderbuffer(GL_RENDERBUFFER, rtt[i].depth);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, t->w, t->h);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rtt[i].depth);
        }
        GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER), mst = 0;
#if !defined(__vita__)
        if (samples) {
            glGenFramebuffers(1, &rtt[i].msfbo);
            glBindFramebuffer(GL_FRAMEBUFFER, rtt[i].msfbo);
            glGenRenderbuffers(1, &rtt[i].mscolor);
            glBindRenderbuffer(GL_RENDERBUFFER, rtt[i].mscolor);
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_RGBA8, t->w, t->h);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rtt[i].mscolor);
            glGenRenderbuffers(1, &rtt[i].msdepth);
            glBindRenderbuffer(GL_RENDERBUFFER, rtt[i].msdepth);
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_DEPTH_COMPONENT24, t->w, t->h);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rtt[i].msdepth);
            mst = glCheckFramebufferStatus(GL_FRAMEBUFFER);
            if (mst != GL_FRAMEBUFFER_COMPLETE) {
                rt_log("render to texture: %dx MSAA target incomplete (%04X), drawn without", samples, mst);
                glDeleteFramebuffers(1, &rtt[i].msfbo);
                glDeleteRenderbuffers(1, &rtt[i].mscolor);
                glDeleteRenderbuffers(1, &rtt[i].msdepth);
                rtt[i].msfbo = 0;
                rtt[i].samples = 0;
            }
        }
#endif
        rt_log("render to texture: target %d is %dx%d, %dx MSAA, recorder %u real %u (framebuffer status %04X %04X)", i,
               t->w, t->h, rtt[i].samples, t->tex, real, st, mst);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, rtt[i].samples ? rtt[i].msfbo : rtt[i].fbo);
    rtt[i].post = t->post;
    rtt[i].wide = t->wide;
    rtt[i].dirty = 1;
    cur_rtt = i;
}

/* Texture matrix of each unit: v flipped while it samples a render target texture. */
static int unit_flip[MAX_STAGES];

static void set_unit_flip(int unit, int flip)
{
    static int mode = -1;   /* PUN_RTT_FLIP=0: never flip (diagnostic) */
    if (mode < 0) {
        const char *e = getenv("PUN_RTT_FLIP");
        mode = e ? atoi(e) : 1;
    }
    if (!mode)
        flip = 0;
    else if (mode == 2)
        flip = 1;   /* PUN_RTT_FLIP=2: every texture (diagnostic) */
    if (unit_flip[unit] == flip)
        return;
    unit_flip[unit] = flip;
    static const float flip_m[16] = { 1, 0, 0, 0, 0, -1, 0, 0, 0, 0, 1, 0, 0, 1, 0, 1 };
    glMatrixMode(GL_TEXTURE);
    if (flip)
        glLoadMatrixf(flip_m);
    else
        glLoadIdentity();
    glMatrixMode(mcache.mode_valid ? mcache.mode : GL_MODELVIEW);
}

/* Anisotropic filtering (the anisotropic_filtering setting) on every filtered
 * texture, set when the texture is bound with another value than it has. */
static void apply_aniso(GLuint real, GLint minf)
{
#if !defined(__vita__)
    static GLfloat max_aniso = -1.0f;
    static uint8_t has[65536];
    if (max_aniso < 0.0f) {
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &max_aniso);
        rt_log("textures: anisotropic filtering up to %.0fx", (double)max_aniso);
    }
    if (real >= 65536u)
        return;
    int want = minf == GL_NEAREST || minf == GL_NEAREST_MIPMAP_NEAREST ? 1 : g_settings.aniso;
    if (want > (int)max_aniso)
        want = (int)max_aniso;
    if (want < 1)
        want = 1;
    if (has[real] == want)
        return;
    has[real] = (uint8_t)want;
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, (GLfloat)want);
#else
    (void)real; (void)minf;
#endif
}

static int apply_stages(const DrawCmd *d)
{
    int active = 0;
    float tf[4];
    color4(d->tfactor, tf);
    for (int i = 0; i < MAX_STAGES; i++) {
        const DrawStage *st = &d->stage[i];
        glActiveTexture(GL_TEXTURE0 + (GLenum)i);
        glClientActiveTexture(GL_TEXTURE0 + (GLenum)i);
        /* A stage without a texture passes the previous result through, as in D3D
         * (the front end leaves tex 0 for every stage that is off). */
        if (!st->tex || B.diag == DIAG_NO_TEXTURE) {
            glDisable(GL_TEXTURE_2D);
            glDisableClientState(GL_TEXTURE_COORD_ARRAY);
            continue;
        }
        active++;
        const int plain = st->tex == DRAW_STAGE_PLAIN;
        glEnable(GL_TEXTURE_2D);
        GLuint real;
        if (plain) {
            /* No texture: a white texel the combiner never reads (see stage_runs_plain). */
            static GLuint white;
            if (!white) {
                const uint32_t texel = 0xFFFFFFFFu;
                glGenTextures(1, &white);
                glBindTexture(GL_TEXTURE_2D, white);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &texel);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            }
            real = white;
            glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        } else {
            real = rq_tex_name(st->tex);
        }
        glBindTexture(GL_TEXTURE_2D, real);
        if (!plain)
            apply_aniso(real, st->minf);
        int target = n_rtt && !plain ? rtt_index(real) : 0;
        if (target && rtt[target - 1].dirty && target - 1 != cur_rtt)
            rtt_finish(target - 1);
        set_unit_flip(i, target != 0);
        static int rtt_debug = -1;
        if (rtt_debug < 0)
            rtt_debug = getenv("PUN_RTT_DEBUG") != NULL;
        if (rtt_debug) {
            static GLuint seen[64];
            static int nseen;
            int k;
            for (k = 0; k < nseen && seen[k] != real; k++) {}
            if (k == nseen && nseen < 64) {
                seen[nseen++] = real;
                rt_log("rtt debug: unit %d samples recorder %u real %u (target: %d)", i, st->tex, real, is_rtt(real));
            }
        }
        /* Sampler state lives in the texture object: only changes are sent. */
        if (st->sampler) {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, st->minf);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, st->magf);
#if !defined(__vita__)
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, st->max_level);
#endif
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, st->wrap_s);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, st->wrap_t);
        }
        /* The combiner setup is a dozen texenv calls: skipped while this unit's
         * inputs are the ones it was last sent with. */
        if (!stage_env[i].valid || stage_env[i].colorop != st->colorop || stage_env[i].colorarg1 != st->colorarg1 ||
            stage_env[i].colorarg2 != st->colorarg2 || stage_env[i].alphaop != st->alphaop ||
            stage_env[i].alphaarg1 != st->alphaarg1 || stage_env[i].alphaarg2 != st->alphaarg2 ||
            stage_env[i].factor != d->tfactor) {
            in_stage_env = 1;
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
            glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, tf);
            setup_combiner(0, st->colorop, st->colorarg1, st->colorarg2);
            setup_combiner(1, st->alphaop == 1u ? 3u : st->alphaop, st->alphaarg1,
                           st->alphaop == 1u ? 1u : st->alphaarg2);
            in_stage_env = 0;
            stage_env[i].valid = 1;
            stage_env[i].colorop = st->colorop;
            stage_env[i].colorarg1 = st->colorarg1;
            stage_env[i].colorarg2 = st->colorarg2;
            stage_env[i].alphaop = st->alphaop;
            stage_env[i].alphaarg1 = st->alphaarg1;
            stage_env[i].alphaarg2 = st->alphaarg2;
            stage_env[i].factor = d->tfactor;
        }
    }
    glActiveTexture(GL_TEXTURE0);
    glClientActiveTexture(GL_TEXTURE0);
    return active;
}

void bk_sampler(const void *draw_stage)
{
    const DrawStage *st = draw_stage;
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, rq_tex_name(st->tex));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, st->minf);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, st->magf);
#if !defined(__vita__)
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, st->max_level);
#endif
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, st->wrap_s);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, st->wrap_t);
}

/* Lighting inputs: the latest from the front end, and what was last sent to GL.
 * vitaGL re-uploads its uniforms (and transforms light positions) on every
 * glLight/glMaterial call, so the whole setup is skipped while they match. */
static LightSnapshot light_in, light_snap;
static int light_in_new, light_snap_valid;

#if defined(__vita__)
/* Snapshots are copied and compared here word by word: a structure copy or a
 * memcmp of their ~1 KiB is a SceLibc call billed by the byte, ~37 times a frame
 * in Grey's Funeral Home (each object's material). */
_Static_assert(sizeof(LightSnapshot) % 16u == 0, "LightSnapshot: copied 16 bytes at a time");
static void light_copy(LightSnapshot *d, const LightSnapshot *s)
{
    uint8_t *o = (uint8_t *)d;
    const uint8_t *i = (const uint8_t *)s;
    for (uint32_t k = 0; k < sizeof(*d); k += 16u)
        vst1q_u8(o + k, vld1q_u8(i + k));
}

static int words_equal(const void *a, const void *b, uint32_t bytes)
{
    const uint32_t *x = a, *y = b;
    for (uint32_t i = 0; i < bytes / 4u; i++)
        if (x[i] != y[i])
            return 0;
    return 1;
}
#endif

void bk_lights(const void *p)
{
#if defined(__vita__)
    light_copy(&light_in, (const LightSnapshot *)p);
#else
    light_in = *(const LightSnapshot *)p;
#endif
    light_in_new = 1;
}

/* Profiler: which part of bk_draw the render thread is in (PUN_PROFILE). */
#ifdef PUN_PROFILE
#define BK_PROF(id) do { if (rq_on) rt_prof_render = (id); } while (0)
#else
#define BK_PROF(id) ((void)0)
#endif
/* (ids past recomp.h's list, named in profile.c) */
#define PROF_H_BK_FOG 0xFD000017u
#define PROF_H_BK_LIGHTS 0xFD000018u
#define PROF_H_BK_DEPTH 0xFD000019u
#define PROF_H_BK_BLEND 0xFD00001Au
#define PROF_H_BK_CULL 0xFD00001Bu
/* How often the render states and the lights are really sent (logged with stats). */
static uint32_t n_states_sent, n_lights_sent, n_draws_seen;

static void apply_lights(void)
{
    if (!light_in_new)
        return;
    light_in_new = 0;
    const LightSnapshot *cur = &light_in;
#if defined(__vita__)
    if (light_snap_valid && words_equal(cur, &light_snap, sizeof(*cur)))
        return;
    /* Objects mostly change their material only: the lights (and the view they
     * are placed with) are sent again only when they differ from what was sent. */
    static Light light_sent[MAX_LIGHTS];
    static int light_sent_ok;
    const int mat_same = light_snap_valid && words_equal(cur, &light_snap, offsetof(LightSnapshot, view));
    const int view_same = light_snap_valid && words_equal(cur->view, light_snap.view, sizeof(cur->view));
    light_copy(&light_snap, cur);
#else
    if (light_snap_valid && !memcmp(cur, &light_snap, sizeof(*cur)))
        return;
    light_snap = *cur;
#endif
    light_snap_valid = 1;
    n_lights_sent++;
#if defined(__vita__)
    if (!mat_same) {
#endif

    float amb[4];
    color4(cur->ambient, amb);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, cur->mat);
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, cur->mat + 4);
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, cur->mat + 8);
    glMaterialfv(GL_FRONT_AND_BACK, GL_EMISSION, cur->mat + 12);
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, cur->mat[16] > 128.0f ? 128.0f : cur->mat[16]);
    if (cur->color_material)
        glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE);
    if (cur->normalize)
        glEnable(GL_NORMALIZE);
    else
        glDisable(GL_NORMALIZE);
#if defined(__vita__)
    }
    int loaded = 0;
#else
    /* Light positions are transformed by the modelview matrix current at glLight time. */
    c_load_matrix(GL_MODELVIEW, cur->view);
#endif
#if defined(__vita__)
    /* Lighting with no light still gives emissive + ambient * material in D3D and GL;
     * vitaGL then skips lighting altogether (the vertex color shows instead, often
     * white). A black directional light keeps its lighting path on. */
    int any = 0;
    for (int i = 0; i < MAX_LIGHTS; i++)
        any |= cur->lights[i].enabled;
    static const Light black_light = { .type = 3u, .dir = { 0.0f, 0.0f, 1.0f }, .enabled = 1 };
#endif
    for (int i = 0; i < MAX_LIGHTS; i++) {
        const Light *l = &cur->lights[i];
        GLenum gl = GL_LIGHT0 + (GLenum)i;
#if defined(__vita__)
        if (!any && i == 0)
            l = &black_light;
        if (view_same && light_sent_ok & (1 << i) && words_equal(l, &light_sent[i], sizeof(Light)))
            continue;
        rt_copy_small(&light_sent[i], l, sizeof(Light));
        light_sent_ok |= 1 << i;
        if (!loaded && l->enabled) {
            /* Light positions are transformed by the modelview matrix current at glLight time. */
            c_load_matrix(GL_MODELVIEW, cur->view);
            loaded = 1;
        }
#endif
        if (!l->enabled) {
            glDisable(gl);
            continue;
        }
        glEnable(gl);
        glLightfv(gl, GL_DIFFUSE, l->diffuse);
        glLightfv(gl, GL_SPECULAR, l->specular);
        glLightfv(gl, GL_AMBIENT, l->ambient);
        float p[4];
        if (l->type == 3u) {
            p[0] = -l->dir[0];
            p[1] = -l->dir[1];
            p[2] = -l->dir[2];
            p[3] = 0.0f;
        } else {
            p[0] = l->pos[0];
            p[1] = l->pos[1];
            p[2] = l->pos[2];
            p[3] = 1.0f;
        }
        glLightfv(gl, GL_POSITION, p);
#if defined(__vita__)
        /* vitaGL takes attenuation only through glLightfv; it has no spot lights. */
        /* Directional lights (and degenerate all-zero factors) get no attenuation;
         * the slot may still hold a previous point light's factors. */
        int unatt = l->type == 3u || (l->att0 == 0.0f && l->att1 == 0.0f && l->att2 == 0.0f);
        GLfloat a0[4] = { unatt ? 1.0f : l->att0, 0, 0, 0 };
        GLfloat a1[4] = { unatt ? 0.0f : l->att1, 0, 0, 0 };
        GLfloat a2[4] = { unatt ? 0.0f : l->att2, 0, 0, 0 };
        glLightfv(gl, GL_CONSTANT_ATTENUATION, a0);
        glLightfv(gl, GL_LINEAR_ATTENUATION, a1);
        glLightfv(gl, GL_QUADRATIC_ATTENUATION, a2);
#else
        glLightf(gl, GL_CONSTANT_ATTENUATION, l->att0);
        glLightf(gl, GL_LINEAR_ATTENUATION, l->att1);
        glLightf(gl, GL_QUADRATIC_ATTENUATION, l->att2);
        if (l->type == 2u) {
            glLightfv(gl, GL_SPOT_DIRECTION, l->dir);
            glLightf(gl, GL_SPOT_CUTOFF, l->phi * 0.5f * 57.29578f);
            glLightf(gl, GL_SPOT_EXPONENT, l->falloff);
        } else {
            glLightf(gl, GL_SPOT_CUTOFF, 180.0f);
        }
#endif
    }
}

static void apply_states_now(const DrawCmd *d);

/* Consecutive draws mostly differ in texture or transforms only: the render
 * states are applied again only when an input differs from the last run or a
 * cached setting changed since (rs_changes). */
_Static_assert(offsetof(DrawCmd, fogvertexmode) - offsetof(DrawCmd, zenable) == 20 * sizeof(uint32_t),
               "apply_states compares zenable .. fogvertexmode as 21 consecutive words");
static void apply_states(const DrawCmd *d)
{
    /* The render states of a draw are 21 consecutive words (zenable .. fogvertexmode) plus
     * zbias and blendop, compared in place with the copy kept from the last apply (a key of 28
     * words built for every draw was ~200 instructions of the backend's ~3700 a draw), and a
     * few flags made from the layout. */
    static uint32_t prev_blk[21], prev_zb, prev_bop, prev_flags[5];
    static int valid;
    const uint32_t flags[5] = { (uint32_t)d->L.pretransformed,
                                (uint32_t)d->L.has_normal << 1 | (uint32_t)d->L.has_color,
                                (uint32_t)d->L.use_fog, (uint32_t)B.diag, (uint32_t)B.cull_override };
    static uint32_t changes_after;
    const uint32_t *blk = &d->zenable;
    const int lit = !d->L.pretransformed && d->lighting && d->L.has_normal;
    uint32_t diff = !valid || changes_after != rs_changes || (lit && light_in_new);
#if defined(__arm__) && defined(__ARM_NEON)
    uint32x4_t acc = veorq_u32(vld1q_u32(blk), vld1q_u32(prev_blk));
    acc = vorrq_u32(acc, veorq_u32(vld1q_u32(blk + 4), vld1q_u32(prev_blk + 4)));
    acc = vorrq_u32(acc, veorq_u32(vld1q_u32(blk + 8), vld1q_u32(prev_blk + 8)));
    acc = vorrq_u32(acc, veorq_u32(vld1q_u32(blk + 12), vld1q_u32(prev_blk + 12)));
    acc = vorrq_u32(acc, veorq_u32(vld1q_u32(blk + 16), vld1q_u32(prev_blk + 16)));
    const uint32x2_t acc2 = vorr_u32(vget_low_u32(acc), vget_high_u32(acc));
    diff |= vget_lane_u32(acc2, 0) | vget_lane_u32(acc2, 1) | (blk[20] ^ prev_blk[20]);
#else
    for (int i = 0; i < 21; i++)
        diff |= blk[i] ^ prev_blk[i];
#endif
    diff |= d->zbias ^ prev_zb;
    diff |= d->blendop ^ prev_bop;
    for (int i = 0; i < 5; i++)
        diff |= flags[i] ^ prev_flags[i];
    if (++n_draws_seen == 20000u) {
        rt_log("backend: of %u draws, render states sent for %u, lights for %u; %u depth state calls to GL",
               n_draws_seen, n_states_sent, n_lights_sent, n_gl_depth);
        n_draws_seen = n_states_sent = n_lights_sent = n_gl_depth = 0;
    }
    if (!diff)
        return;
    n_states_sent++;
    apply_states_now(d);
    for (int i = 0; i < 21; i++)
        prev_blk[i] = blk[i];
    prev_zb = d->zbias;
    prev_bop = d->blendop;
    for (int i = 0; i < 5; i++)
        prev_flags[i] = flags[i];
    changes_after = rs_changes;
    valid = 1;
}

/* Polygon offset units of a D3D ZBIAS: 84 per step (5e-6 of the depth range in
 * 24 bits). On the Vita (GXM depth bias) the same scale removed the decal
 * z-fighting in a sweep of 2..84 in Vita3K (tools/qa_vita3k.sh); punisher.cfg can
 * override it there (zbias_units=, zbias_max= a cap). */
static float zbias_units(int zbias)
{
    static float per = -1.0f, cap = 0.0f;
    if (per < 0.0f) {
#if defined(__vita__)
        per = 84.0f;
        cap = 0.0f;
        FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
        if (f) {
            char buf[128];
            while (fgets(buf, sizeof(buf), f)) {
                if (!strncmp(buf, "zbias_units=", 12))
                    per = strtof(buf + 12, NULL);
                else if (!strncmp(buf, "zbias_max=", 10))
                    cap = strtof(buf + 10, NULL);
            }
            fclose(f);
        }
#else
        per = 84.0f;
        cap = 0.0f;
#endif
        rt_log("zbias: %.1f depth units per step%s", (double)per, cap > 0.0f ? " (capped)" : "");
    }
    float u = per * (float)zbias;
    return cap > 0.0f && u > cap ? cap : u;
}

#if defined(__vita__)
/* Window-depth shift per ZBIAS step on the Vita. GXM's depth bias (what vitaGL
 * makes of glPolygonOffset: integer factor and units) does not keep decals in
 * front there (the living room's rug flickered in stripes in Vita3K), so decals
 * also get their depth range moved toward the viewer: vitaGL turns glDepthRange
 * into the viewport's z offset, exact everywhere. punisher.cfg: zbias_depth=. */
static float zbias_depth_step(void)
{
    static float step = -1.0f;
    if (step < 0.0f) {
        step = 2e-5f;
        FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
        if (f) {
            char buf[128];
            while (fgets(buf, sizeof(buf), f))
                if (!strncmp(buf, "zbias_depth=", 12))
                    step = strtof(buf + 12, NULL);
            fclose(f);
        }
        rt_log("zbias: depth range shift %g per step", (double)step);
    }
    return step;
}
#endif
static float decal_dz;   /* depth range shift of the current draw (Vita) */

/* punisher.cfg cutout_blend=0 (PUN_CUTOUT_BLEND=0 on the desktop): the alpha-tested draws that
 * write depth (the jungle's foliage: alpha test >= 160 and a blend on top) are drawn without
 * the blend: the leaves' edges, 63-100 % covered, become fully covered. For the console, where
 * a blended and alpha-tested pixel costs more than Vita3K shows; the default (1) is the game's. */
static int cutout_noblend(void)
{
    static int off = -1;
    if (off < 0) {
        off = 0;
#if defined(__vita__)
        FILE *f = fopen("ux0:data/punisher/punisher.cfg", "r");
        if (f) {
            char buf[128];
            while (fgets(buf, sizeof(buf), f))
                if (!strncmp(buf, "cutout_blend=0", 14))
                    off = 1;
            fclose(f);
        }
#else
        const char *e = getenv("PUN_CUTOUT_BLEND");
        off = e && e[0] == '0';
#endif
        if (off)
            rt_log("render: alpha-tested draws that write depth are drawn without their blend (cutout_blend=0)");
    }
    return off;
}

static void apply_states_now(const DrawCmd *d)
{
    const int pretransformed = d->L.pretransformed;
    BK_PROF(PROF_H_BK_DEPTH);
    if (B.diag == DIAG_DEPTH_LEQUAL && !pretransformed) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
    } else if (d->zenable) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(gl_cmp(d->zfunc));
        if (cur_rtt >= 0 && !pretransformed)
            rtt[cur_rtt].scene = 1;
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    glDepthMask(d->zwrite ? GL_TRUE : GL_FALSE);
    /* D3DRS_ZBIAS (0..16): coplanar decals (shadows, light, dirt) drawn over a
     * surface win the depth test. One ZBIAS step is 5e-6 of the depth range (as
     * Wine's d3d8 maps it), about 84 units of a 24-bit depth buffer. */
    /* (Not EQUAL draws: later passes over a surface, which need its exact depths.)
     * Draws that test with LESSEQUAL and either blend without writing
     * depth or cut out with the alpha test are decals laid over a surface (the
     * floor's window light, shadows, rugs, stains): at least one step, since their
     * own vertices do not land on exactly the surface's depths. */
    int zb = (int)d->zbias;
    if (!zb && d->zenable && d->zfunc == 4u &&
        ((d->blend && !d->zwrite) || (d->alphatest && d->alpharef)))
        zb = 1;
    if (zb && !pretransformed) {
        glEnable(GL_POLYGON_OFFSET_FILL);
        /* Slope-scaled too: at grazing angles (a floor seen from low) a constant
         * offset is less than the depth change across a pixel. */
        glPolygonOffset(-1.0f, -zbias_units(zb));
    } else {
        glDisable(GL_POLYGON_OFFSET_FILL);
    }
#if defined(__vita__)
    decal_dz = zb && !pretransformed ? zbias_depth_step() * (float)zb : 0.0f;
#endif
    BK_PROF(PROF_H_BK_BLEND);
    if (d->blend && !(d->alphatest && d->zwrite && d->zenable && cutout_noblend())) {
        glEnable(GL_BLEND);
        uint32_t sb = d->srcblend, db = d->destblend;
        if (sb == 12u) {          /* BOTHSRCALPHA */
            sb = 5;
            db = 6;
        } else if (sb == 13u) {   /* BOTHINVSRCALPHA */
            sb = 6;
            db = 5;
        }
        glBlendFunc(gl_blend(sb), gl_blend(db));
        /* D3DRS_BLENDOP: the projected shadows are SRCALPHA/ONE with REVSUBTRACT. */
        c_blendeq(gl_blend_op(d->blendop));
    } else {
        glDisable(GL_BLEND);
    }
    if (B.diag == DIAG_NO_ALPHATEST) {
        glDisable(GL_ALPHA_TEST);
    } else if (d->alphatest) {
        glEnable(GL_ALPHA_TEST);
        glAlphaFunc(gl_cmp(d->alphafunc), (d->alpharef & 0xFFu) / 255.0f);
    } else if (d->colorkey) {
        /* Color-keyed texels were uploaded with alpha 0. */
        glEnable(GL_ALPHA_TEST);
        glAlphaFunc(GL_GREATER, 0.0f);
    } else {
        glDisable(GL_ALPHA_TEST);
    }
    BK_PROF(PROF_H_BK_CULL);
    if (d->cullmode == 1u || pretransformed || B.cull_override == 1 || B.diag == DIAG_NO_CULL) {
        glDisable(GL_CULL_FACE);
    } else {
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glFrontFace((d->cullmode == 3u) != (B.cull_override == 2) ? GL_CW : GL_CCW);
    }
    glShadeModel(d->shademode == 1u ? GL_FLAT : GL_SMOOTH);
    glPolygonMode(GL_FRONT_AND_BACK, d->fillmode == 2u ? GL_LINE : d->fillmode == 1u ? GL_POINT : GL_FILL);

    BK_PROF(PROF_H_BK_FOG);
    if (d->fog && B.diag != DIAG_NO_FOG) {
        glEnable(GL_FOG);
        float fc[4];
        color4(d->fogcolor, fc);
        glFogfv(GL_FOG_COLOR, fc);
        uint32_t mode = d->fogtablemode ? d->fogtablemode : d->fogvertexmode;
        float start, end, dens;
        memcpy(&start, &d->fogstart, 4);
        memcpy(&end, &d->fogend, 4);
        memcpy(&dens, &d->fogdensity, 4);
        if (pretransformed || !mode) {
#if defined(__vita__) && !defined(GL_FOG_COORDINATE_SOURCE)
            /* The SDK's vitaGL has no fog coordinates: game-computed vertex fog is not drawn. */
            glDisable(GL_FOG);
#else
            /* Vertex fog computed by the game: the factor is in the specular alpha
             * (no factor in the vertices: no fog, like a factor of 1). */
            if (d->L.use_fog) {
                glFogi(GL_FOG_COORDINATE_SOURCE, GL_FOG_COORDINATE);
#if !defined(__vita__)
                glFogi(GL_FOG_MODE, GL_LINEAR);
                glFogf(GL_FOG_START, 1.0f);
                glFogf(GL_FOG_END, 0.0f);
#endif
                /* The private vitaGL uses the coordinate as the fog factor whatever
                 * the mode and range (tools/vitagl), which then stay as they are. */
            } else {
#if defined(__vita__)
                glDisable(GL_FOG);
#else
                glFogi(GL_FOG_COORDINATE_SOURCE, GL_FOG_COORDINATE);
                glFogi(GL_FOG_MODE, GL_LINEAR);
                glFogf(GL_FOG_START, 1.0f);
                glFogf(GL_FOG_END, 0.0f);
#endif
            }
#endif
        } else {
#if defined(GL_FOG_COORDINATE_SOURCE)
            glFogi(GL_FOG_COORDINATE_SOURCE, GL_FRAGMENT_DEPTH);
#endif
            glFogi(GL_FOG_MODE, mode == 1u ? GL_EXP : mode == 2u ? GL_EXP2 : GL_LINEAR);
            glFogf(GL_FOG_START, start);
            glFogf(GL_FOG_END, end);
            glFogf(GL_FOG_DENSITY, dens);
        }
    } else {
        glDisable(GL_FOG);
    }

    BK_PROF(PROF_H_BK_LIGHTS);
    if (!pretransformed && d->lighting && d->L.has_normal && B.diag != DIAG_NO_LIGHTING) {
        glEnable(GL_LIGHTING);
        apply_lights();
        /* D3D takes the material color from the vertex only when the vertex has
         * one; otherwise the material's own colors apply. (vitaGL's color
         * material without a color array came out black.) */
        static int color_material = -1;
        int want = light_snap.color_material && d->L.has_color;
        if (want != color_material) {
            color_material = want;
            if (want)
                glEnable(GL_COLOR_MATERIAL);
            else
                glDisable(GL_COLOR_MATERIAL);
        }
    } else {
        glDisable(GL_LIGHTING);
    }
}

/* 4x4 inverse (cofactors); 0 when singular. */
static int mat_invert(const float *m, float *out)
{
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (det == 0.0f)
        return 0;
    det = 1.0f / det;
    for (int i = 0; i < 16; i++)
        out[i] = inv[i] * det;
    return 1;
}

static void apply_transforms(const DrawCmd *d)
{
    const int wide = target_wide();
    if (d->L.pretransformed) {
        const int snap = d->stage[0].tex && d->stage[0].magf == GL_NEAREST;
        if (wide && draw_is_fullscreen_pass(d)) {
            load_screen_ortho_in(region_full(), snap);
            if (cur_rtt < 0)
                wide_drawn = 1;
        } else if (wide && anchor_side(d->hud)) {
            load_screen_ortho_in(region_hud(anchor_side(d->hud)), snap);
        } else {
            load_screen_ortho(snap);
        }
        return;
    }
    GLint x, y;
    GLsizei w, h;
    Region full = region_full();
    if (wide) {
        /* the game's viewport mapped onto the whole width (the last mapping kept:
         * four 64-bit divisions a draw were ~1 ms a frame at 240 MHz) */
        static int32_t key[8], out[4];
        static int valid;
        const int32_t k[8] = { d->vp_x, d->vp_y, d->vp_w, d->vp_h, full.w, full.h, B.rt_w, B.rt_h };
        int same = valid;
        for (int i = 0; i < 8; i++)
            same &= k[i] == key[i];
        if (!same) {
            out[0] = (int32_t)((int64_t)d->vp_x * full.w / B.rt_w);
            out[1] = (int32_t)((int64_t)d->vp_w * full.w / B.rt_w);
            out[2] = (int32_t)((int64_t)d->vp_y * full.h / B.rt_h);
            out[3] = (int32_t)((int64_t)d->vp_h * full.h / B.rt_h);
            for (int i = 0; i < 8; i++)
                key[i] = k[i];
            valid = 1;
        }
        x = full.x + (GLint)out[0];
        w = (GLsizei)out[1];
        GLint y0 = (GLint)out[2];
        h = (GLsizei)out[3];
        y = full.y + full.h - y0 - h;
        if (cur_rtt < 0)
            wide_drawn = 1;
    } else {
        to_fb(d->vp_x, d->vp_y, d->vp_w, d->vp_h, &x, &y, &w, &h);
    }
    c_viewport(x, y, w, h);
    /* D3D clip-space z is [0, w]; GL wants [-w, w]: z' = 2z - w. */
    float p[16];
    mat_copy(p, d->proj);
    if (d->proj[11] != 0.0f && d->proj[15] == 0.0f && (wide || cur_rtt < 0 || rtt[cur_rtt].post)) {
        /* A perspective view of the game screen: hor+ (x widened by the region's
         * aspect over 4:3) and the field of view setting. */
        float sx = 1.0f, sf = 100.0f / (float)(g_settings.fov > 0 ? g_settings.fov : 100);
        if (wide)
            sx = ((float)B.rt_w * (float)full.h) / ((float)B.rt_h * (float)full.w);
        for (int r = 0; r < 4; r++) {
            p[r * 4 + 0] *= sx * sf;
            p[r * 4 + 1] *= sf;
        }
        if (cur_rtt >= 0 && rtt[cur_rtt].post && d->vp_w == B.rt_w && d->vp_h == B.rt_h) {
            /* the scene's perspective, for the ambient occlusion and TAA (full viewport only) */
            rtt[cur_rtt].ao_a = d->proj[10];
            rtt[cur_rtt].ao_b = d->proj[14];
            rtt[cur_rtt].ao_px = p[0];
            rtt[cur_rtt].ao_py = p[5];
            mat_mul(d->view, p, rtt[cur_rtt].vp);
            rtt[cur_rtt].vp_ok = 1;
        }
#if !defined(__vita__)
        if (g_settings.post_aa == 3 && cur_rtt >= 0 && rtt[cur_rtt].post) {
            /* TAA: this frame's sub-pixel offset (Halton 2,3; 8 frames), the same for
             * every perspective draw of the scene */
            static const float hx[8] = { 0.5f, 0.25f, 0.75f, 0.125f, 0.625f, 0.375f, 0.875f, 0.0625f };
            static const float hy[8] = { 0.3333f, 0.6667f, 0.1111f, 0.4444f, 0.7778f, 0.2222f, 0.5556f, 0.8889f };
            float jx = (hx[taa_frame & 7u] - 0.5f) * 2.0f / (float)rtt[cur_rtt].w;
            float jy = (hy[taa_frame & 7u] - 0.5f) * 2.0f / (float)rtt[cur_rtt].h;
            for (int r = 0; r < 4; r++) {
                p[r * 4 + 0] += jx * p[r * 4 + 3];
                p[r * 4 + 1] += jy * p[r * 4 + 3];
            }
        }
#endif
    }
    int remap = use_z_remap();
    if (remap)
        c_depthrange(d->vp_minz - decal_dz, d->vp_maxz - decal_dz);
    else
        d3d_depth_range(d->vp_minz - decal_dz, d->vp_maxz - decal_dz);
    if (remap)
        for (int r = 0; r < 4; r++)
            p[r * 4 + 2] = 2.0f * d->proj[r * 4 + 2] - d->proj[r * 4 + 3];
    c_load_matrix(GL_PROJECTION, p);
    /* Consecutive draws often differ in texture only: the product is kept with its factors. */
    static float last_w[16], last_v[16], wv[16];
    static int wv_valid;
    if (!wv_valid || !mat_equal(last_w, d->world) || !mat_equal(last_v, d->view)) {
        mat_copy(last_w, d->world);
        mat_copy(last_v, d->view);
        mat_mul(d->world, d->view, wv);
        wv_valid = 1;
    }
    c_load_matrix(GL_MODELVIEW, wv);
}

static GLenum gl_prim(int prim)
{
    switch (prim) {
    case PRIM_POINTS: return GL_POINTS;
    case PRIM_LINES: return GL_LINES;
    case PRIM_LINE_STRIP: return GL_LINE_STRIP;
    case PRIM_TRIANGLE_STRIP: return GL_TRIANGLE_STRIP;
    case PRIM_TRIANGLE_FAN: return GL_TRIANGLE_FAN;
    default: return GL_TRIANGLES;
    }
}

/* Client array pointers: re-sent only when they change (GL reads them at draw
 * time). The key includes the buffer object the pointer is an offset into. */
enum { PTR_VERTEX, PTR_COLOR, PTR_NORMAL, PTR_FOG, PTR_TEX0, PTR_COUNT = PTR_TEX0 + MAX_STAGES };
static struct {
    const void *p;
    GLuint vbo;
    int size, stride;
} ptr_cache[PTR_COUNT];

/* Forgets every cached pointer (after pointer calls made elsewhere). */
static void ptr_cache_reset(void)
{
    for (int i = 0; i < PTR_COUNT; i++)
        ptr_cache[i].size = -1;
}

static int ptr_changed(int slot, GLuint vbo, const void *p, int size, int stride)
{
    if (ptr_cache[slot].p == p && ptr_cache[slot].vbo == vbo && ptr_cache[slot].size == size &&
        ptr_cache[slot].stride == stride)
        return 0;
    ptr_cache[slot].p = p;
    ptr_cache[slot].vbo = vbo;
    ptr_cache[slot].size = size;
    ptr_cache[slot].stride = stride;
    return 1;
}

/* The GL draw call of a draw, its arrays set; the index buffer left bound
 * unless last (it is drawn again, mirrored). */
static void issue_draw(const DrawCmd *d, int last)
{
    const DrawArrays *A = &d->A;
    const uint32_t nv = d->nv, ni = d->ni;
    if (A->ibo) {
        if (!A->ibo_data)
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, rq_buf_name(A->ibo));
        glDrawRangeElements(gl_prim(d->prim), 0, nv - 1u, (GLsizei)ni, GL_UNSIGNED_SHORT, (const void *)0);
        if (last)
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    } else if (d->idx) {
        glDrawRangeElements(gl_prim(d->prim), 0, nv - 1u, (GLsizei)ni, GL_UNSIGNED_SHORT, d->idx);
    } else {
        glDrawArrays(gl_prim(d->prim), 0, (GLsizei)nv);
    }
}

void bk_draw(const void *cmd)
{
    const DrawCmd *d = cmd;
    const Layout *L = &d->L;
    const DrawArrays *A = &d->A;
    if (B.diag == DIAG_NO_BLENDED && d->blend)
        return;
    uint64_t t0 = bk_now();
    const uint64_t rp0 = rp_now();
    BK_PROF(PROF_H_BK_BUF);
#if defined(__vita__)
    if (n_pend) {
        for (int s = 0; s < MAX_STAGES; s++)
            if (d->stage[s].tex && d->stage[s].tex != DRAW_STAGE_PLAIN)   /* PLAIN is no name: rq_tex_name looped on it */
                pend_flush_sampled(rq_tex_name(d->stage[s].tex));
        pend_flush_cur();
    }
    /* The arena buffer objects point at this draw's data (no copy in vitaGL). */
    if (A->vbo_data) {
        glBindBuffer(GL_ARRAY_BUFFER, rq_buf_name(A->vbo));
        vglBufferData(GL_ARRAY_BUFFER, A->vbo_data);
    }
    if (A->ibo_data) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, rq_buf_name(A->ibo));
        vglBufferData(GL_ELEMENT_ARRAY_BUFFER, A->ibo_data);
    }
#endif
#if !defined(__vita__)
    if (L->pretransformed && cur_rtt >= 0 && rtt[cur_rtt].scene && !rtt[cur_rtt].scene_done)
        rtt_scene_post(cur_rtt);   /* 2D after the 3D: AO and TAA on the 3D alone */
#endif
    BK_PROF(PROF_H_BK_STATES);
    uint64_t rpt = rp_now();
    apply_states(d);
    rp_add(RP_STATES, rpt);
    BK_PROF(PROF_H_BK_STAGES);
    rpt = rp_now();
    int stages = apply_stages(d);
    rp_add(RP_STAGES, rpt);
    BK_PROF(PROF_H_BK_XFORM);
    rpt = rp_now();
    apply_transforms(d);
    rp_add(RP_XFORM, rpt);
    BK_PROF(PROF_H_BK_PTRS);

    /* Pointers are offsets into A->vbo while it is bound (vitaGL and GL record
     * the binding with each pointer). */
    const GLuint vbo = A->vbo;
    const int st = A->stride;
    if (vbo)
        glBindBuffer(GL_ARRAY_BUFFER, rq_buf_name(vbo));
    glEnableClientState(GL_VERTEX_ARRAY);
    if (ptr_changed(PTR_VERTEX, vbo, A->pos, L->pos_size, st))
        glVertexPointer(L->pos_size, GL_FLOAT, st, A->pos);
    if (L->use_color) {
        glEnableClientState(GL_COLOR_ARRAY);
        if (ptr_changed(PTR_COLOR, vbo, A->col, 4, st))
            glColorPointer(4, GL_UNSIGNED_BYTE, st, A->col);
    } else {
        glDisableClientState(GL_COLOR_ARRAY);
        glColor4f(1, 1, 1, 1);
    }
    if (L->has_normal) {
        glEnableClientState(GL_NORMAL_ARRAY);
        if (ptr_changed(PTR_NORMAL, vbo, A->nrm, 3, st))
            glNormalPointer(GL_FLOAT, st, A->nrm);
    } else {
        glDisableClientState(GL_NORMAL_ARRAY);
    }
#if !defined(__vita__)
    if (L->use_fog) {
        glEnableClientState(GL_FOG_COORDINATE_ARRAY);
        if (ptr_changed(PTR_FOG, vbo, A->fog, 1, st))
            glFogCoordPointer(GL_FLOAT, st, A->fog);
    } else {
        glDisableClientState(GL_FOG_COORDINATE_ARRAY);
        glFogCoordf(1.0f);
    }
#endif
    for (int s = 0; s < stages; s++) {
        glClientActiveTexture(GL_TEXTURE0 + (GLenum)s);
        if (s < L->stages && L->uv_src[s] >= 0) {
            glEnableClientState(GL_TEXTURE_COORD_ARRAY);
#if defined(__vita__)
            /* The fog coordinate rides along as uv0's third component (layout_init). */
            const int uv_size = s == 0 && L->use_fog ? 3 : 2;
#else
            const int uv_size = 2;
#endif
            if (ptr_changed(PTR_TEX0 + s, vbo, A->uv[s], uv_size, st))
                glTexCoordPointer(uv_size, GL_FLOAT, st, A->uv[s]);
        } else {
#if defined(__vita__)
            /* Audit experiment (diagnostic mode 9): zero texcoord array on units
             * without texture coordinates. Off by default. */
            if (B.diag != DIAG_ZERO_UV) {
                glDisableClientState(GL_TEXTURE_COORD_ARRAY);
                ptr_cache[PTR_TEX0 + s].size = -1;
            } else {
                static float *zero_uv;
                static uint32_t zero_uv_cap;
                if (d->nv > zero_uv_cap) {
                    zero_uv_cap = d->nv + 1024u;
                    free(zero_uv);
                    zero_uv = calloc(zero_uv_cap, 8u);
                }
                if (vbo)
                    glBindBuffer(GL_ARRAY_BUFFER, 0);
                glEnableClientState(GL_TEXTURE_COORD_ARRAY);
                glTexCoordPointer(2, GL_FLOAT, 0, zero_uv);
                ptr_cache[PTR_TEX0 + s].size = -1;
                if (vbo)
                    glBindBuffer(GL_ARRAY_BUFFER, rq_buf_name(vbo));
            }
#else
            glDisableClientState(GL_TEXTURE_COORD_ARRAY);
            glMultiTexCoord2f(GL_TEXTURE0 + (GLenum)s, 0, 0);
#endif
        }
    }
    glClientActiveTexture(GL_TEXTURE0);
    if (vbo)
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    uint64_t t1 = bk_now();
    t_state_us += t1 - t0;
    BK_PROF(PROF_H_BK_DRAW);

#ifdef PUN_PROFILE
    if (!rq_on)
        rt_prof_cur = PROF_H_GLDRAW;   /* single thread: the game thread is billed */
#endif
    /* The index range is known: glDrawRangeElements spares vitaGL a scan of the
     * indices for the highest one before copying the vertex arrays. */
    const int mirror = (d->hud == BG_L || d->hud == BG_R || d->hud == BG_LR || d->hud == BG_FULL) && L->pretransformed && target_wide() &&
                       !draw_is_fullscreen_pass(d);
    rpt = rp_now();
    issue_draw(d, !mirror);
    rp_add(RP_GLDRAW, rpt);
    /* A menu background (hud_anchor.c) into the wide screen's sides, never its
     * edge stretched nor its content twice (the war zone's map has its minimap
     * in it): a band (the header's, the footer's, a cutscene's bars) mirrored
     * from a little inside the 4:3 edge, continuous; a picture (a menu's
     * background) behind, scaled to cover the width, blurred (passes at offsets
     * averaged by their alpha: the game's 2D blends by source alpha) and dimmed.
     * Pre-transformed draws are not culled. */
    if (mirror) {
        const int textured = d->stage[0].tex != 0, band = d->hud == BG_LR || !textured;
        const int blur = !band && d->blend && d->srcblend == 5 && d->destblend == 6;
        static const signed char offs[16][2] = { { 0, 0 }, { 9, 0 }, { -9, 0 }, { 0, 9 }, { 0, -9 }, { 6, 6 },
                                                 { -6, 6 }, { 6, -6 }, { -6, -6 }, { 18, 0 }, { -18, 0 },
                                                 { 0, 18 }, { 0, -18 }, { 13, 13 }, { -13, -13 }, { 13, -13 } };
        const int passes = blur ? 16 : 1;
        const int inset = B.rt_w / 48;
        if (!band)
            glDisableClientState(GL_COLOR_ARRAY);
        for (int side = 0; side < 2; side++) {
            Region v;
            if ((side == 0 ? d->hud == BG_R : d->hud == BG_L) || !side_viewport(side == 0, band ? inset : 0, &v))
                continue;
            for (int i = 0; i < passes; i++) {
                if (band) {
                    load_side_mirror(side == 0, inset, &v);
                } else {
                    load_side_cover(&v, offs[i][0], offs[i][1]);
                    glColor4f(0.42f, 0.42f, 0.42f, blur ? 1.0f / (float)(i + 1) : 1.0f);
                }
                issue_draw(d, 0);
            }
        }
        if (A->ibo)
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        if (!band) {
            if (L->use_color)
                glEnableClientState(GL_COLOR_ARRAY);
            else
                glColor4f(1, 1, 1, 1);
        }
        apply_transforms(d);
    }
    if (L->use_color)
        color_cache_valid = 0;   /* GL leaves the current color undefined after a color array */
    t_gl_us += bk_now() - t1;
    rp_add(RP_BKDRAW, rp0);
    BK_PROF(PROF_H_STATE);
}

/* ---- on-screen performance overlay ---------------------------------------- */

/* 3x5 pixel glyphs, one bit per pixel (4 = left column), rows top to bottom. */
static const uint16_t *glyph(char ch)
{
    static const uint16_t digits[10][5] = {
        { 7, 5, 5, 5, 7 }, { 2, 6, 2, 2, 7 }, { 7, 1, 7, 4, 7 }, { 7, 1, 7, 1, 7 }, { 5, 5, 7, 1, 1 },
        { 7, 4, 7, 1, 7 }, { 7, 4, 7, 5, 7 }, { 7, 1, 1, 1, 1 }, { 7, 5, 7, 5, 7 }, { 7, 5, 7, 1, 7 },
    };
    static const uint16_t letters[26][5] = {
        { 2, 5, 7, 5, 5 }, { 6, 5, 6, 5, 6 }, { 3, 4, 4, 4, 3 }, { 6, 5, 5, 5, 6 }, { 7, 4, 6, 4, 7 },   /* A-E */
        { 7, 4, 6, 4, 4 }, { 7, 4, 5, 5, 7 }, { 5, 5, 7, 5, 5 }, { 7, 2, 2, 2, 7 }, { 1, 1, 1, 5, 2 },   /* F-J */
        { 5, 5, 6, 5, 5 }, { 4, 4, 4, 4, 7 }, { 5, 7, 7, 5, 5 }, { 5, 7, 7, 7, 5 }, { 2, 5, 5, 5, 2 },   /* K-O */
        { 6, 5, 6, 4, 4 }, { 2, 5, 5, 6, 3 }, { 6, 5, 6, 5, 5 }, { 7, 4, 7, 1, 7 }, { 7, 2, 2, 2, 2 },   /* P-T */
        { 5, 5, 5, 5, 7 }, { 5, 5, 5, 5, 2 }, { 5, 5, 7, 7, 5 }, { 5, 5, 2, 5, 5 }, { 5, 5, 2, 2, 2 },   /* U-Y */
        { 7, 1, 2, 4, 7 },                                                                             /* Z */
    };
    static const uint16_t dot[5] = { 0, 0, 0, 0, 2 };
    if (ch >= '0' && ch <= '9')
        return digits[ch - '0'];
    if (ch >= 'A' && ch <= 'Z')
        return letters[ch - 'A'];
    if (ch == '.')
        return dot;
    return NULL;
}

/* Overlay quads as a vertex array (immediate mode is a call per vertex in vitaGL),
 * rebuilt only when the text changes. */
#define OVERLAY_MAX_VERTS 32768
static float ov_verts[OVERLAY_MAX_VERTS * 2];
static int ov_count;

static void ov_quad(float x0, float y0, float x1, float y1)
{
    if (ov_count + 4 > OVERLAY_MAX_VERTS)
        return;
    float *v = &ov_verts[ov_count * 2];
    v[0] = x0; v[1] = y0; v[2] = x1; v[3] = y0; v[4] = x1; v[5] = y1; v[6] = x0; v[7] = y1;
    ov_count += 4;
}

static void overlay_text(float x, float y, float px, const char *s)
{
    for (; *s; s++, x += 4.0f * px) {
        const uint16_t *g = glyph(*s);
        if (!g)
            continue;
        for (int row = 0; row < 5; row++)
            for (int col = 0; col < 3; col++)
                if (g[row] & (4u >> col)) {
                    float x0 = x + (float)col * px, y0 = y + (float)row * px;
                    ov_quad(x0, y0, x0 + px, y0 + px);
                }
    }
}

void bk_overlay(const void *p)
{
    const OverlayCmd *o = p;
    pend_flush_cur();
    size_t width = 0;
    for (int i = 0; i < OVERLAY_LINES; i++) {
        size_t l = strlen(o->lines[i]);
        width = l > width ? l : width;
    }
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);
    glActiveTexture(GL_TEXTURE1);
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glDisable(GL_TEXTURE_2D);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_NORMAL_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    c_viewport(0, 0, B.fb_w, B.fb_h);
    float m[16];
    ortho_matrix(0, B.fb_w, B.fb_h, 0, -1, 1, m);
    c_load_matrix(GL_PROJECTION, m);
    c_load_matrix(GL_MODELVIEW, identity_matrix);
    float px = (float)B.fb_h / 181.0f;   /* ~3 px per font pixel at 544 lines */
    float bw = px * (float)(width * 4u + 2u), bh = px * (float)(OVERLAY_LINES * 6 + 1);
    static char prev[OVERLAY_LINES][40];
    static float prev_px;
    if (memcmp(prev, o->lines, sizeof(prev)) || prev_px != px) {
        memcpy(prev, o->lines, sizeof(prev));
        prev_px = px;
        ov_count = 0;
        ov_quad(0, 0, bw, bh);   /* background: first quad */
        for (int i = 0; i < OVERLAY_LINES; i++)
            overlay_text(px, px * (1.0f + 6.0f * (float)i), px, o->lines[i]);
    }
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, ov_verts);
    ptr_cache_reset();
    glColor4f(0, 0, 0, 1);
    glDrawArrays(GL_QUADS, 0, 4);
    glColor4f(1, 1, 0, 1);
    if (ov_count > 4)
        glDrawArrays(GL_QUADS, 4, ov_count - 4);
    glColor4f(1, 1, 1, 1);
}

/* ---- the port's menu art (menu_art.c), over the finished frame ------------- */

static GLuint art_tex;
static float *art_buf;
static uint32_t art_buf_quads;

void bk_art(const void *p)
{
    const ArtCmd *c = p;
    if (c->atlas && !art_tex) {
        glGenTextures(1, &art_tex);
        glBindTexture(GL_TEXTURE_2D, art_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, c->atlas_w, c->atlas_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, c->atlas);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        g_menu_art_uploaded = 1;   /* glTexImage2D copied the pixels: the game thread frees them */
    }
    if (!art_tex || !c->n)
        return;
    if (art_buf_quads < c->n) {
        free(art_buf);
        art_buf_quads = c->n < 1024u ? 1024u : c->n;
        /* per quad: 4 vertices x (2 position + 2 uv floats + 1 packed colour) */
        art_buf = malloc(art_buf_quads * 4u * 5u * sizeof(float));
        if (!art_buf) {
            art_buf_quads = 0;
            return;
        }
    }
    float *pos = art_buf, *uv = art_buf + c->n * 8u;
    uint32_t *col = (uint32_t *)(art_buf + c->n * 16u);
    const float iw = 1.0f / (float)c->atlas_w, ih = 1.0f / (float)c->atlas_h;
    for (uint32_t i = 0; i < c->n; i++) {
        const ArtQuad *q = &c->q[i];
        const float xs[4] = { q->x0, q->x1, q->x1, q->x0 }, ys[4] = { q->y0, q->y0, q->y1, q->y1 };
        const float us[4] = { q->u0 * iw, q->u1 * iw, q->u1 * iw, q->u0 * iw };
        const float vs[4] = { q->v0 * ih, q->v0 * ih, q->v1 * ih, q->v1 * ih };
        /* GL wants R, G, B, A bytes in memory order */
        uint32_t a = q->argb >> 24, r = (q->argb >> 16) & 0xFFu, g = (q->argb >> 8) & 0xFFu, b = q->argb & 0xFFu;
        uint32_t rgba = r | g << 8 | b << 16 | a << 24;
        for (int v = 0; v < 4; v++) {
            pos[i * 8u + (uint32_t)v * 2u] = xs[v];
            pos[i * 8u + (uint32_t)v * 2u + 1u] = ys[v];
            uv[i * 8u + (uint32_t)v * 2u] = us[v];
            uv[i * 8u + (uint32_t)v * 2u + 1u] = vs[v];
            col[i * 4u + (uint32_t)v] = rgba;
        }
    }
    /* the menus' 4:3 picture: the middle of the game's rectangle (wider with widescreen) */
    GLint gx, gy;
    GLsizei gw, gh;
    game_rect(&gx, &gy, &gw, &gh);
    if ((int64_t)gw * 3 > (int64_t)gh * 4) {
        GLsizei w43 = (GLsizei)((int64_t)gh * 4 / 3);
        gx += (gw - w43) / 2;
        gw = w43;
    }
    if (c->clip[2] > 0 && c->clip[3] > 0) {
        /* menu rectangle -> GL scissor (y up) */
        float sx = (float)gw / (float)c->space_w, sy = (float)gh / (float)c->space_h;
        GLint x0 = gx + (GLint)((float)c->clip[0] * sx);
        GLint y1 = gy + gh - (GLint)((float)c->clip[1] * sy);
        GLint x1 = gx + (GLint)((float)(c->clip[0] + c->clip[2]) * sx + 0.999f);
        GLint y0 = gy + gh - (GLint)((float)(c->clip[1] + c->clip[3]) * sy + 0.999f);
        glEnable(GL_SCISSOR_TEST);
        glScissor(x0, y0, x1 - x0, y1 - y0);
    } else {
        glDisable(GL_SCISSOR_TEST);
    }
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glActiveTexture(GL_TEXTURE1);
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, art_tex);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    set_unit_flip(0, 0);   /* the atlas is a plain texture: no render target flip */
    c_viewport(gx, gy, gw, gh);
    float m[16];
    ortho_matrix(0, c->space_w, c->space_h, 0, -1, 1, m);
    c_load_matrix(GL_PROJECTION, m);
    c_load_matrix(GL_MODELVIEW, identity_matrix);
    glDisableClientState(GL_NORMAL_ARRAY);
    glClientActiveTexture(GL_TEXTURE1);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glClientActiveTexture(GL_TEXTURE0);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    (glBindBuffer)(GL_ARRAY_BUFFER, 0);
    glVertexPointer(2, GL_FLOAT, 0, pos);
    glTexCoordPointer(2, GL_FLOAT, 0, uv);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
    ptr_cache_reset();
    glDrawArrays(GL_QUADS, 0, (GLsizei)(c->n * 4u));
    glDisableClientState(GL_COLOR_ARRAY);
    color_cache_valid = 0;   /* GL leaves the current color undefined after a color array */
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
}

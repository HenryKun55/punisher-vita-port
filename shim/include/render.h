/* Direct3D 7 fixed-function state as consumed by the GL renderer. */
#ifndef PUN_RENDER_H
#define PUN_RENDER_H

#include "ddraw_priv.h"

#define MAX_STAGES 2
#define MAX_LIGHTS 8

typedef struct RVertex {
    float x, y, z, w;          /* object space (w = 1) or pre-transformed screen space with rhw */
    float nx, ny, nz;
    uint32_t color;            /* RGBA8, R in the low byte */
    uint32_t spec;
    float uv[MAX_STAGES][2];
} RVertex;

typedef struct StageState {
    uint32_t colorop, colorarg1, colorarg2;
    uint32_t alphaop, alphaarg1, alphaarg2;
    uint32_t texcoordindex;
    uint32_t addressu, addressv;
    uint32_t magfilter, minfilter, mipfilter;
    Surface *texture;
} StageState;

typedef struct Light {
    uint32_t type;
    float diffuse[4], specular[4], ambient[4];
    float pos[3], dir[3];
    float range, falloff, att0, att1, att2, theta, phi;
    int enabled;
} Light;

typedef struct RenderState {
    uint32_t rs[256];
    StageState stage[MAX_STAGES];
    float world[16], view[16], proj[16];
    int32_t vp_x, vp_y, vp_w, vp_h;
    float vp_minz, vp_maxz;
    float mat_diffuse[4], mat_ambient[4], mat_specular[4], mat_emissive[4], mat_power;
    Light lights[MAX_LIGHTS];
    /* d3d8.c set_tss: [stage][type] = value | 1 << 32 once the stage state holds that value, so the
     * generated code skips a SetTextureStageState that changes nothing (cleared with the state). */
    uint64_t tss_hit[8][29];
} RenderState;

extern RenderState g_rs;
/* A render state slot of the port's own (D3D8's end at 174): the anchor of a
 * HUD draw with widescreen (hud_anchor.c), 0 = not the HUD. */
#define RS_HUD_ANCHOR 250u
/* HUD_*: the HUD's pieces, SUB_*: the subtitles' and messages', MENU_*: a menu
 * header's or footer's, at that side's edge; BG_*: a menu background mirrored
 * into the wide screen's left, right or both sides; BG_FULL: a full-screen one,
 * mirrored from a little inside its edges (over the dark border the art has). */
enum { HUD_NONE, HUD_LEFT, HUD_CENTER, HUD_RIGHT, SUB_LEFT, SUB_RIGHT, MENU_LEFT, MENU_RIGHT, BG_L, BG_R, BG_LR, BG_FULL };
void d3d_set_hud_anchor(uint32_t anchor);
/* Bumped whenever g_rs actually changes (draw batching compares it instead of the whole state). */
extern uint32_t g_rs_serial;
/* Call before changing g_rs: draws the pending batch with the old state and bumps g_rs_serial. */
void render_state_changing(void);
/* Bumped with g_rs_serial when an input of the fixed-function lighting changes
 * (lights, material, view matrix, ambient/color material/normalize states). */
extern uint32_t g_light_serial;
/* Parts of g_rs changed since the pack thread's last state snapshot (set with
 * every g_rs_serial bump; material and lights are sent on their own). */
extern uint32_t g_rs_parts;
enum { RS_PART_WORLD = 1, RS_PART_XF = 2, RS_PART_RS = 4, RS_PART_STAGE = 8 };
/* Presented frames so far. */
extern uint32_t g_frame_serial;

enum {
    PRIM_POINTS = 1, PRIM_LINES, PRIM_LINE_STRIP, PRIM_TRIANGLES, PRIM_TRIANGLE_STRIP, PRIM_TRIANGLE_FAN
};

/* Draw vertices; `pretransformed` means x/y are screen pixels, z depth, w = rhw. */
void render_draw(int prim, const RVertex *v, uint32_t nv, const uint16_t *idx, uint32_t ni,
                 int pretransformed, int has_normal, int has_color, int has_spec, int ntex);
/* Diagnostic mode: decode whole index ranges instead of only the used vertices. */
int render_diag_no_compact(void);
/* Diagnostic mode: decode vertex buffers on every draw instead of caching them. */
int render_diag_no_vb_cache(void);
/* Object-space bounds of the next render_draw's vertices (NULL: unknown); lets
 * the near-plane test skip the per-vertex check. Cleared by render_draw. */
void render_set_bounds(const float *lo, const float *hi);

/* Untransformed vertices still in the game's own layout (guest memory). */
typedef struct GuestVerts {
    const uint8_t *base;
    uint32_t stride;
    const uint32_t *src;        /* vertex i is base + src[i] * stride; NULL: consecutive */
    uint32_t nrm_off, col_off, spec_off, uv_off[MAX_STAGES], uv_bytes[MAX_STAGES];
    int pretransformed;         /* x, y, z, rhw screen-space positions */
    int has_normal, has_color, has_spec, ntex;
    int has_bounds;             /* lo/hi: bounds of the positions (spares the near-plane scan) */
    float lo[3], hi[3];
} GuestVerts;
/* Packs straight from guest memory into the draw batch (no RVertex step).
 * Returns 0 when the draw needs the general path (near-plane clipping, big
 * or non-triangle draws, diagnostics). */
int render_draw_guest(int prim, const GuestVerts *g, uint32_t nv, const uint16_t *idx, uint32_t ni);
/* Resident vertex ranges (render_gl.c): on with the pack thread unless punisher.cfg
 * gpu_vb=0 (PUN_GPU_VB=0). */
int render_resident_on(void);
/* Indexed triangles from an unchanged vertex buffer range (g->base, nv vertices,
 * version gen) and an unchanged index buffer (isrc: the draw's first index, 16 or
 * 32 bits, version igen; min: the range's first vertex): the range is packed and
 * the index list converted once per version, and the draw copies nothing.
 * Returns 0 when it does not apply. */
int render_draw_resident_ib(int prim, const GuestVerts *g, uint32_t gen, uint32_t nv, const uint8_t *isrc, int wide,
                            uint32_t min, uint32_t igen, uint32_t ni);
/* The same with indices that change (idx: rebased, below nv): only they are
 * appended to the batch. */
int render_draw_resident(int prim, const GuestVerts *g, uint32_t gen, uint32_t nv, const uint16_t *idx, uint32_t ni);
/* Vita: GPU-mapped memory for a recorded draw's vertex copy or index list (game
 * thread; frame: rq_rec_frame(); align: a power of two), NULL when there is none or no room; render_draw_mapped draws
 * from such a copy without packing it, its indices from the resident lists when
 * igen names a list kept across frames (0: not applicable). Desktop: NULL / 0. */
void *render_map_alloc(uint32_t bytes, uint32_t frame, uint32_t align);
int render_draw_mapped(int prim, const GuestVerts *g, uint32_t nv, const uint8_t *isrc, int wide, uint32_t min,
                       uint32_t ni, uint32_t igen);
/* Indexed triangle list from a pre-transformed vertex buffer drawn several times
 * per writable Lock (lock_id: unique per Lock; start: first vertex, g->base points
 * at it): packs the nv vertices once for all such draws. Returns 0 when the draw
 * needs the general path. */
int render_draw_dynvb(uint32_t lock_id, uint32_t start, const GuestVerts *g, uint32_t nv, int prim,
                      const uint16_t *idx, uint32_t ni);
/* Draws from a GPU copy of an unchanged vertex buffer (`all`: the whole buffer decoded,
 * `gen`: its version). Returns 0 when the draw must take the normal path. */
int render_draw_vb(void **slot, uint32_t gen, const RVertex *all, uint32_t count, uint32_t start, int prim,
                   uint32_t nv, const uint16_t *idx, uint32_t ni, int has_normal, int has_color, int has_spec,
                   int ntex);
void render_vb_release(void **slot);
void render_clear(uint32_t nrects, const Rect *rects, uint32_t flags, uint32_t color, float z);
/* Before every draw into the back buffer: a frame that draws without clearing
 * first is drawn over the previous one (kept by render_present). */
void render_frame_draw(void);
/* A draw over the finished frame on the screen (game thread, once per frame: it
 * queues backend commands, rq_exec, setting every state it uses, viewport
 * included). On the Vita it runs before the present, where the screen still
 * holds the frame: a draw made at the present itself would show over black. */
void render_add_present_draw(void (*draw)(void));
/* The widening the backend gives the game's perspective: x by *sx, y by *sy
 * (widescreen hor+ and the field of view setting; 1, 1 = the game's). */
void render_view_scale(float *sx, float *sy);
/* Direct3D 8 SetRenderTarget: draw into texture surface s (NULL: the back buffer again). */
void render_set_target(Surface *s);
#if defined(__vita__)
void render_freeze_save(Surface *s);      /* the bound target's colour kept (d3d8.c: the frozen pause) */
void render_freeze_restore(Surface *s);   /* ... drawn back into it */
#endif
/* After Present: the new frame's back buffer black, as D3D's start. */
void render_clear_new_frame(uint32_t w, uint32_t h);

/* ---- pack thread ------------------------------------------------------------
 * With the render thread on, the game thread only records each draw: copies of
 * the game's vertex and index bytes the draw reads (or a reference to an
 * immutable decoded copy of an unchanged vertex buffer) and, when the state
 * changed, a snapshot of it. The render thread then runs the whole draw front end
 * (index scan and rebasing, decoding, rhw and near-plane tests, clipping, batching
 * and packing into GPU memory) before the GL calls. pack_thread=0 in punisher.cfg or
 * PUN_PACK_THREAD=0 keeps that work on the game thread. */
extern int g_pack_thread;   /* decided by render_init; never changes afterwards */
/* Game thread, before recording a draw: sends the state snapshot (and texture
 * uploads, lighting) the draw needs unless the render thread has it already. */
void render_pk_prepare(int pretransformed, int has_normal);
/* Game thread: a draw was recorded (statistics, and render_flush has work to end). */
void render_pk_recorded(void);
/* Render thread, at the start of a recorded draw: the diagnostic mode and trace
 * flag the game thread had when recording it. */
void render_pk_draw_begin(int diag, int trace);
int render_diag_mode(void);
/* From render_queue.h (which needs the GL headers). */
void rq_exec(void (*fn)(const void *args), const void *args, size_t size);
void *rq_begin(void (*fn)(const void *args), size_t size);
void rq_end(void);
#include "rq_fast.h"
void *rq_data(size_t n);
uint64_t rq_mark(void);
uint32_t rq_rec_frame(void);   /* the frame being recorded (render_queue.h) */
int rq_passed(uint64_t mark);
void rq_sync(void);
/* Game thread: the diagnostic mode that decodes whole index ranges is on. */
int render_pk_no_compact(void);

#endif

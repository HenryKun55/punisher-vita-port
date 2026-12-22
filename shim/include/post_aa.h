/* Post anti-aliasing of a render target texture (shim/src/post_aa.cpp). */
#pragma once

/* Screen-space ambient occlusion inputs: the scene's depth texture and its
 * perspective (D3D: z_view = b / (depth - a); x_view = ndc_x * z / px). */
typedef struct PostAO {
    unsigned depth_tex;
    int strength;          /* %, 0 = off */
    float a, b, px, py;
    /* temporal AA (mode 3): this frame's clip space (D3D, depth 0..1) to the last
     * frame's, row-vector order; taa_reset when there is no usable history */
    float reproj[16];
    int taa_reset;
} PostAO;

/* Processes tex (w x h, attached to tex_fbo) in place: ambient occlusion first
 * (ao NULL or strength 0 = none), then mode 1 FXAA, 2 SMAA or 3 TAA (needs ao's
 * depth and reprojection), then sharpen % and extra brightness % (a gamma
 * curve). ms_fbo: a multisampled buffer the target goes on being drawn in,
 * which gets the result too (0 = none). GL thread only; returns 0 when it could
 * not run (tex untouched). */
#if defined(__vita__)
static inline int post_aa_run(unsigned tex, unsigned tex_fbo, int w, int h, int mode, int sharpen, int brightness,
                              const PostAO *ao, unsigned ms_fbo)
{
    (void)tex; (void)tex_fbo; (void)w; (void)h; (void)mode; (void)sharpen; (void)brightness; (void)ao; (void)ms_fbo;
    return 0;
}
static inline void post_gpu_timer_frame(void) {}
#else
int post_aa_run(unsigned tex, unsigned tex_fbo, int w, int h, int mode, int sharpen, int brightness,
                const PostAO *ao, unsigned ms_fbo);
/* PUN_GPU_TIME=1: logs the GPU time a frame takes; called once a frame. */
void post_gpu_timer_frame(void);
#endif

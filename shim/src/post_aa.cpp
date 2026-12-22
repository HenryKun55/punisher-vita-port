/* Post anti-aliasing of the 3D scene's render target: SMAA 1x or FXAA.
 *
 * SMAA is the reference shader (third_party/smaa, the Black recomp's copy)
 * compiled as GLSL 1.20 for the GL 2.1 legacy context through SMAA_CUSTOM_SL:
 * texture2DLod (ARB_shader_texture_lod) for its level-zero reads, offsets
 * applied in texels by hand. Three passes as the reference: luma edges, blend
 * weights (area and search lookups), neighbourhood blending. FXAA is the
 * classic 5-tap version (NVIDIA FXAA 2, Timothy Lottes), one pass.
 *
 * The result goes to an RGBA8 texture of the port and is blitted back into the
 * target's texture, so the game samples it as before. GL state the passes touch
 * is saved and put back (attributes, program, framebuffers, the units' textures
 * and the source texture's filter and wrap). Runs on the GL thread. */
#if !defined(__vita__)
#define GL_SILENCE_DEPRECATION
#if defined(__APPLE__)
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#else
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>
#endif
#include <string>

#include "../../third_party/smaa/smaa_shader.h"
#include "../../third_party/smaa/smaa_textures.h"

#include <cstdlib>

extern "C" {
#include "post_aa.h"
#include "runtime.h"
#include "settings.h"
}

namespace {

const char *kHeader = "#version 120\n"
                      "#extension GL_ARB_shader_texture_lod : enable\n"
                      "uniform vec4 metrics;\n"
                      "#define SMAA_RT_METRICS metrics\n";

const char *kSmaaConfig = R"(
#define SMAA_CUSTOM_SL
#define SMAA_THRESHOLD 0.05
#define SMAA_MAX_SEARCH_STEPS 16
#define SMAA_MAX_SEARCH_STEPS_DIAG 8
#define SMAA_CORNER_ROUNDING 25
#define SMAA_AREATEX_SELECT(sample) sample.ra
#define SMAATexture2D(tex) sampler2D tex
#define SMAATexturePass2D(tex) tex
#define SMAASampleLevelZero(tex, coord) texture2DLod(tex, coord, 0.0)
#define SMAASampleLevelZeroPoint(tex, coord) texture2DLod(tex, coord, 0.0)
#define SMAASampleLevelZeroOffset(tex, coord, offset) texture2DLod(tex, (coord) + vec2(offset) * SMAA_RT_METRICS.xy, 0.0)
#define SMAASample(tex, coord) texture2D(tex, coord)
#define SMAASamplePoint(tex, coord) texture2D(tex, coord)
#define SMAASampleOffset(tex, coord, offset) texture2D(tex, (coord) + vec2(offset) * SMAA_RT_METRICS.xy)
#define SMAA_FLATTEN
#define SMAA_BRANCH
#define lerp(a, b, t) mix(a, b, t)
#define saturate(a) clamp(a, 0.0, 1.0)
#define mad(a, b, c) (a * b + c)
#define round(x) floor((x) + 0.5)
#define float2 vec2
#define float3 vec3
#define float4 vec4
#define int2 ivec2
#define int3 ivec3
#define int4 ivec4
#define bool2 bvec2
#define bool3 bvec3
#define bool4 bvec4
)";

/* gl_Vertex: one triangle over the viewport, (-1,-1) (3,-1) (-1,3); uv 0 at row 0. */
const char *kCorner = "vec2 Corner() { gl_Position = vec4(gl_Vertex.xy, 0.0, 1.0); return gl_Vertex.xy * 0.5 + 0.5; }\n";

const char *kSmaaVertex[3] = {
    R"(
varying vec2 v_uv;
varying vec4 v_o[3];
void main() {
    vec4 o[3];
    v_uv = Corner();
    SMAAEdgeDetectionVS(v_uv, o);
    v_o[0] = o[0]; v_o[1] = o[1]; v_o[2] = o[2];
}
)",
    R"(
varying vec2 v_uv;
varying vec2 v_pix;
varying vec4 v_o[3];
void main() {
    vec4 o[3];
    vec2 pix;
    v_uv = Corner();
    SMAABlendingWeightCalculationVS(v_uv, pix, o);
    v_pix = pix;
    v_o[0] = o[0]; v_o[1] = o[1]; v_o[2] = o[2];
}
)",
    R"(
varying vec2 v_uv;
varying vec4 v_o;
void main() {
    vec4 o;
    v_uv = Corner();
    SMAANeighborhoodBlendingVS(v_uv, o);
    v_o = o;
}
)"};

const char *kSmaaPixel[3] = {
    R"(
uniform sampler2D tex0;
varying vec2 v_uv;
varying vec4 v_o[3];
void main() {
    vec4 o[3];
    o[0] = v_o[0]; o[1] = v_o[1]; o[2] = v_o[2];
    gl_FragColor = vec4(SMAALumaEdgeDetectionPS(v_uv, o, tex0), 0.0, 0.0);
}
)",
    R"(
uniform sampler2D tex0;
uniform sampler2D tex1;
uniform sampler2D tex2;
varying vec2 v_uv;
varying vec2 v_pix;
varying vec4 v_o[3];
void main() {
    vec4 o[3];
    o[0] = v_o[0]; o[1] = v_o[1]; o[2] = v_o[2];
    gl_FragColor = SMAABlendingWeightCalculationPS(v_uv, v_pix, o, tex0, tex1, tex2, vec4(0.0));
}
)",
    R"(
uniform sampler2D tex0;
uniform sampler2D tex1;
varying vec2 v_uv;
varying vec4 v_o;
void main() {
    gl_FragColor = SMAANeighborhoodBlendingPS(v_uv, v_o, tex0, tex1);
}
)"};

const char *kFxaaVertex = R"(
varying vec2 v_uv;
void main() { v_uv = Corner(); }
)";

const char *kFxaaPixel = R"(
uniform sampler2D tex0;
varying vec2 v_uv;
float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
vec3 at(vec2 uv) { return texture2DLod(tex0, uv, 0.0).rgb; }
void main() {
    vec2 px = metrics.xy;
    vec3 nw = at(v_uv + vec2(-1.0, -1.0) * px), ne = at(v_uv + vec2(1.0, -1.0) * px);
    vec3 sw = at(v_uv + vec2(-1.0, 1.0) * px), se = at(v_uv + vec2(1.0, 1.0) * px);
    vec4 m = texture2DLod(tex0, v_uv, 0.0);
    float lnw = luma(nw), lne = luma(ne), lsw = luma(sw), lse = luma(se), lm = luma(m.rgb);
    float lmin = min(lm, min(min(lnw, lne), min(lsw, lse)));
    float lmax = max(lm, max(max(lnw, lne), max(lsw, lse)));
    if (lmax - lmin < max(0.0312, lmax * 0.125)) { gl_FragColor = m; return; }
    vec2 dir = vec2(-((lnw + lne) - (lsw + lse)), (lnw + lsw) - (lne + lse));
    float reduce = max((lnw + lne + lsw + lse) * (0.25 / 8.0), 1.0 / 128.0);
    float rcp_min = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
    dir = clamp(dir * rcp_min, vec2(-8.0), vec2(8.0)) * px;
    vec3 a = 0.5 * (at(v_uv + dir * (1.0 / 3.0 - 0.5)) + at(v_uv + dir * (2.0 / 3.0 - 0.5)));
    vec3 b = a * 0.5 + 0.25 * (at(v_uv - dir * 0.5) + at(v_uv + dir * 0.5));
    float lb = luma(b);
    gl_FragColor = vec4((lb < lmin || lb > lmax) ? a : b, m.a);
}
)";

/* The last pass: contrast-adaptive sharpening (AMD's CAS, its cross-shaped
 * variant) and the extra brightness (a gamma curve), when either is on. */
const char *kFinishPixel = R"(
uniform sampler2D tex0;
uniform vec2 finish;   /* sharpen 0..1, gamma exponent */
varying vec2 v_uv;
vec3 at(vec2 o) { return texture2DLod(tex0, v_uv + o * metrics.xy, 0.0).rgb; }
void main() {
    vec4 m = texture2DLod(tex0, v_uv, 0.0);
    vec3 e = m.rgb;
    if (finish.x > 0.0) {
        vec3 b = at(vec2(0.0, -1.0)), d = at(vec2(-1.0, 0.0)), f = at(vec2(1.0, 0.0)), h = at(vec2(0.0, 1.0));
        vec3 mn = min(min(min(b, d), min(f, h)), e), mx = max(max(max(b, d), max(f, h)), e);
        vec3 amp = sqrt(clamp(min(mn, 2.0 - mx) / max(mx, vec3(1.0 / 255.0)), 0.0, 1.0));
        vec3 w = amp * (-1.0 / mix(8.0, 5.0, finish.x));
        e = clamp((b * w + d * w + f * w + h * w + e) / (1.0 + 4.0 * w), 0.0, 1.0);
    }
    gl_FragColor = vec4(pow(e, vec3(finish.y)), m.a);
}
)";

/* Screen-space ambient occlusion from the depth alone (an alchemy/SAO-style
 * estimator): view positions rebuilt from depth and the scene's perspective,
 * the normal from their screen derivatives, 12 samples on a spiral turned per
 * pixel over a radius of ~0.6 world units, a 4-tap smoothing of the result's
 * noise by the following AA; the scene colour multiplied by it. */
const char *kAoPixel = R"(
uniform sampler2D tex0;    /* scene colour */
uniform sampler2D tex1;    /* scene depth */
uniform vec4 proj;         /* a, b, px, py */
uniform float strength;
varying vec2 v_uv;
vec3 view_at(vec2 uv) {
    float d = texture2DLod(tex1, uv, 0.0).r;
    float z = proj.y / max(d - proj.x, 1e-6);
    vec2 ndc = uv * 2.0 - 1.0;
    return vec3(ndc.x * z / proj.z, ndc.y * z / proj.w, z);
}
void main() {
    vec4 col = texture2DLod(tex0, v_uv, 0.0);
    float d0 = texture2DLod(tex1, v_uv, 0.0).r;
    if (d0 >= 0.9999) { gl_FragColor = col; return; }
    vec3 p = view_at(v_uv);
    vec3 n = normalize(cross(dFdy(p), dFdx(p)));
    float radius = 0.6;
    float r_px = radius * proj.z * 0.5 * metrics.z / p.z;   /* the radius in pixels */
    r_px = clamp(r_px, 3.0, 120.0);
    vec2 pix = floor(v_uv * metrics.zw);
    float turn = fract(sin(dot(mod(pix, 4.0), vec2(12.9898, 78.233))) * 43758.5453) * 6.2831853;
    float ao = 0.0;
    for (int i = 0; i < 12; i++) {
        float t = (float(i) + 0.5) / 12.0;
        float ang = t * 6.2831853 * 3.0 + turn;
        vec2 off = vec2(cos(ang), sin(ang)) * t * r_px * metrics.xy;
        vec3 v = view_at(v_uv + off) - p;
        float vv = dot(v, v);
        float vn = dot(v, n);
        ao += max(0.0, vn - 0.02 * p.z) / (vv + 0.01) * step(vv, radius * radius * 4.0);
    }
    ao = max(0.0, 1.0 - 2.0 * strength * ao / 12.0);
    gl_FragColor = vec4(col.rgb * ao, col.a);
}
)";

/* Temporal AA: the frame was drawn with a sub-pixel jitter (render_backend.c);
 * each pixel's last-frame position comes from its depth and the two frames'
 * camera matrices (static scenery exact, moving characters not: no motion
 * vectors), the history there is clamped to the 3x3 neighbourhood's colour
 * range (variance clipping in YCoCg, the nearest depth of the 3x3 for edges)
 * and blended with 10-25 % of the new frame. */
const char *kTaaPixel = R"(
uniform sampler2D tex0;    /* this frame */
uniform sampler2D tex1;    /* history */
uniform sampler2D tex2;    /* depth */
uniform mat4 reproj;
uniform float valid;
varying vec2 v_uv;
vec3 ycocg(vec3 c) { return vec3(dot(c, vec3(0.25, 0.5, 0.25)), dot(c, vec3(0.5, 0.0, -0.5)), dot(c, vec3(-0.25, 0.5, -0.25))); }
vec3 rgb(vec3 c) { return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }
void main() {
    vec4 cur = texture2DLod(tex0, v_uv, 0.0);
    vec3 m1 = vec3(0.0), m2 = vec3(0.0);
    float dmin = 2.0;
    vec2 dofs = vec2(0.0);
    for (int y = -1; y <= 1; y++)
        for (int x = -1; x <= 1; x++) {
            vec2 o = vec2(float(x), float(y));
            vec3 c = ycocg(texture2DLod(tex0, v_uv + o * metrics.xy, 0.0).rgb);
            m1 += c;
            m2 += c * c;
            float d = texture2DLod(tex2, v_uv + o * metrics.xy, 0.0).r;
            if (d < dmin) { dmin = d; dofs = o; }
        }
    vec3 mu = m1 / 9.0, sigma = sqrt(abs(m2 / 9.0 - mu * mu));
    vec3 lo = mu - 1.25 * sigma, hi = mu + 1.25 * sigma;
    vec4 clip = reproj * vec4(v_uv * 2.0 - 1.0, dmin, 1.0);
    vec2 puv = clip.xy / clip.w * 0.5 + 0.5;
    if (valid < 0.5 || clip.w <= 0.0 || puv.x < 0.0 || puv.y < 0.0 || puv.x > 1.0 || puv.y > 1.0) {
        gl_FragColor = cur;
        return;
    }
    vec3 hist = clamp(ycocg(texture2DLod(tex1, puv, 0.0).rgb), lo, hi);
    float moved = length((v_uv - puv) * metrics.zw);
    float a = mix(0.1, 0.25, clamp(moved / 16.0, 0.0, 1.0));
    gl_FragColor = vec4(clamp(rgb(mix(hist, ycocg(cur.rgb), a)), 0.0, 1.0), cur.a);
}
)";

/* A plain copy (the processed scene back into a multisampled target). */
const char *kCopyPixel = R"(
uniform sampler2D tex0;
varying vec2 v_uv;
void main() { gl_FragColor = texture2DLod(tex0, v_uv, 0.0); }
)";

enum { EDGES, WEIGHTS, OUT, HISTORY, TARGETS };
enum { P_EDGES, P_WEIGHTS, P_BLEND, P_FXAA, P_FINISH, P_AO, P_TAA, P_COPY, PROGRAMS };

struct State {
    bool tried = false, ok = false;
    GLuint prog[PROGRAMS] = {};
    GLint metrics[PROGRAMS] = { -1, -1, -1, -1, -1, -1, -1, -1 };
    GLint finish = -1, ao_proj = -1, ao_strength = -1, taa_reproj = -1, taa_valid = -1;
    bool history = false;   /* HISTORY holds the last frame's result */
    GLuint history_of = 0;  /* the target texture it was made from */
    GLuint area = 0, search = 0;
    GLuint tex[TARGETS] = {}, fbo[TARGETS] = {};
    int w = 0, h = 0;
} g;

GLuint compile(GLenum type, const std::string &text, const char *what)
{
    GLuint s = glCreateShader(type);
    const char *p = text.c_str();
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        rt_log("post aa: %s %s shader: %s", what, type == GL_VERTEX_SHADER ? "vertex" : "pixel", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

GLuint program(int pass)
{
    std::string vs, ps;
    const char *what = pass == P_FXAA ? "FXAA" : pass == P_FINISH ? "sharpen" : pass == P_AO ? "AO"
                     : pass == P_TAA ? "TAA" : pass == P_COPY ? "copy" : "SMAA";
    if (pass >= P_FXAA) {
        vs = std::string(kHeader) + kCorner + kFxaaVertex;
        ps = std::string(kHeader) + (pass == P_FXAA ? kFxaaPixel : pass == P_AO ? kAoPixel
                                     : pass == P_TAA ? kTaaPixel : pass == P_COPY ? kCopyPixel : kFinishPixel);
    } else {
        vs = std::string(kHeader) + kSmaaConfig + "#define SMAA_INCLUDE_PS 0\n" + gpu::kSmaaHlsl + kCorner +
             kSmaaVertex[pass];
        ps = std::string(kHeader) + kSmaaConfig + "#define SMAA_INCLUDE_VS 0\n" + gpu::kSmaaHlsl + kSmaaPixel[pass];
    }
    GLuint v = compile(GL_VERTEX_SHADER, vs, what), f = compile(GL_FRAGMENT_SHADER, ps, what), p = 0;
    if (v && f) {
        p = glCreateProgram();
        glAttachShader(p, v);
        glAttachShader(p, f);
        glLinkProgram(p);
        GLint ok = 0;
        glGetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[2048];
            glGetProgramInfoLog(p, sizeof(log), nullptr, log);
            rt_log("post aa: %s pass %d link: %s", what, pass, log);
            glDeleteProgram(p);
            p = 0;
        }
    }
    if (v)
        glDeleteShader(v);
    if (f)
        glDeleteShader(f);
    if (!p)
        return 0;
    glUseProgram(p);
    const char *names[3] = { "tex0", "tex1", "tex2" };
    for (int i = 0; i < 3; i++) {
        GLint loc = glGetUniformLocation(p, names[i]);
        if (loc >= 0)
            glUniform1i(loc, i);
    }
    g.metrics[pass] = glGetUniformLocation(p, "metrics");
    if (pass == P_FINISH)
        g.finish = glGetUniformLocation(p, "finish");
    if (pass == P_TAA) {
        g.taa_reproj = glGetUniformLocation(p, "reproj");
        g.taa_valid = glGetUniformLocation(p, "valid");
    }
    if (pass == P_AO) {
        g.ao_proj = glGetUniformLocation(p, "proj");
        g.ao_strength = glGetUniformLocation(p, "strength");
    }
    return p;
}

void tex_params(void)
{
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

GLuint lookup(GLenum internal, GLenum format, int w, int h, const uint8_t *px)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    tex_params();
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, (GLint)internal, w, h, 0, format, GL_UNSIGNED_BYTE, px);
    return t;
}

bool init(void)
{
    if (g.tried)
        return g.ok;
    g.tried = true;
    for (int i = 0; i < PROGRAMS; i++) {
        g.prog[i] = program(i);
        if (!g.prog[i])
            return false;
    }
    /* area: two channels read as .ra (luminance = R, alpha = G); search: one, read as .r */
    g.area = lookup(GL_LUMINANCE8_ALPHA8, GL_LUMINANCE_ALPHA, 160, 560, gpu::kSmaaArea);
    g.search = lookup(GL_LUMINANCE8, GL_LUMINANCE, 64, 16, gpu::kSmaaSearch);
    g.ok = true;
    rt_log("post aa: SMAA, FXAA and sharpen ready");
    return true;
}

bool targets(int w, int h)
{
    if (g.tex[0] && g.w == w && g.h == h)
        return true;
    if (g.tex[0]) {
        glDeleteFramebuffers(TARGETS, g.fbo);
        glDeleteTextures(TARGETS, g.tex);
    }
    glGenTextures(TARGETS, g.tex);
    glGenFramebuffers(TARGETS, g.fbo);
    for (int i = 0; i < TARGETS; i++) {
        glBindTexture(GL_TEXTURE_2D, g.tex[i]);
        tex_params();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindFramebuffer(GL_FRAMEBUFFER, g.fbo[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g.tex[i], 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            rt_log("post aa: no %dx%d target %d", w, h, i);
            g.tex[0] = 0;
            return false;
        }
    }
    g.w = w;
    g.h = h;
    g.history = false;
    return true;
}

void draw(int pass, GLuint fbo, std::initializer_list<GLuint> textures)
{
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, g.w, g.h);
    glUseProgram(g.prog[pass]);
    glUniform4f(g.metrics[pass], 1.0f / (float)g.w, 1.0f / (float)g.h, (float)g.w, (float)g.h);
    int unit = 0;
    for (GLuint t : textures) {
        glActiveTexture(GL_TEXTURE0 + unit++);
        glBindTexture(GL_TEXTURE_2D, t);
    }
    glBegin(GL_TRIANGLES);
    glVertex2f(-1.0f, -1.0f);
    glVertex2f(3.0f, -1.0f);
    glVertex2f(-1.0f, 3.0f);
    glEnd();
}

} // namespace

extern "C" int post_aa_run(unsigned tex, unsigned tex_fbo, int w, int h, int mode, int sharpen, int brightness,
                           const PostAO *ao, unsigned ms_fbo)
{
    int finish = sharpen > 0 || brightness > 0;
    int with_ao = ao && ao->strength > 0 && ao->depth_tex && ao->px != 0.0f;
    int with_taa = mode == 3 && ao && ao->depth_tex;
    if ((mode <= 0 && !finish && !with_ao) || (mode == 3 && !with_taa && !finish && !with_ao) || !tex || w <= 0 ||
        h <= 0)
        return 0;
    GLint prog = 0, draw_fbo = 0, read_fbo = 0, active = 0, bound[3] = {};
    glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fbo);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    for (int i = 0; i < 3; i++) {
        glActiveTexture(GL_TEXTURE0 + i);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound[i]);
    }
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glActiveTexture(GL_TEXTURE0);
    bool ok = init() && targets(w, h);
    if (ok) {
        GLint src_param[4];
        glBindTexture(GL_TEXTURE_2D, tex);
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &src_param[0]);
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &src_param[1]);
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &src_param[2]);
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &src_param[3]);
        tex_params();
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_ALPHA_TEST);
        glDisable(GL_FOG);
        glDepthMask(GL_FALSE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        int result = -1;   /* the target holding the result, -1 = still tex */
        GLuint src = tex;
        if (with_ao) {
            glUseProgram(g.prog[P_AO]);
            glUniform4f(g.ao_proj, ao->a, ao->b, ao->px, ao->py);
            glUniform1f(g.ao_strength, (float)ao->strength / 100.0f);
            draw(P_AO, g.fbo[WEIGHTS], { tex, ao->depth_tex });
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, 0);
            glActiveTexture(GL_TEXTURE0);
            result = WEIGHTS;
            src = g.tex[WEIGHTS];
        }
        if (with_taa) {
            bool valid = g.history && g.history_of == tex && !ao->taa_reset;
            glUseProgram(g.prog[P_TAA]);
            glUniformMatrix4fv(g.taa_reproj, 1, GL_FALSE, ao->reproj);
            glUniform1f(g.taa_valid, valid ? 1.0f : 0.0f);
            draw(P_TAA, g.fbo[OUT], { src, g.tex[HISTORY], ao->depth_tex });
            for (int u = 2; u >= 1; u--) {
                glActiveTexture(GL_TEXTURE0 + u);
                glBindTexture(GL_TEXTURE_2D, 0);
            }
            glActiveTexture(GL_TEXTURE0);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, g.fbo[OUT]);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g.fbo[HISTORY]);
            glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            g.history = true;
            g.history_of = tex;
            result = OUT;
        } else if (mode == 1) {
            draw(P_FXAA, g.fbo[OUT], { src });
            result = OUT;
        } else if (mode == 2) {
            if (with_ao) {   /* the weights target holds the occluded scene: it goes to OUT first */
                glBindFramebuffer(GL_READ_FRAMEBUFFER, g.fbo[WEIGHTS]);
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g.fbo[OUT]);
                glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
                src = g.tex[OUT];
            }
            glBindFramebuffer(GL_FRAMEBUFFER, g.fbo[EDGES]);
            glClearColor(0, 0, 0, 0);
            glClear(GL_COLOR_BUFFER_BIT);   /* the edge pass discards where there are none */
            draw(P_EDGES, g.fbo[EDGES], { src });
            draw(P_WEIGHTS, g.fbo[WEIGHTS], { g.tex[EDGES], g.area, g.search });
            if (with_ao) {
                /* the blend reads src (OUT) and writes the result: into EDGES, free now */
                draw(P_BLEND, g.fbo[EDGES], { src, g.tex[WEIGHTS] });
                result = EDGES;
            } else {
                draw(P_BLEND, g.fbo[OUT], { src, g.tex[WEIGHTS] });
                result = OUT;
            }
        }
        if (finish) {
            int to = result == OUT ? EDGES : OUT;
            if (result == EDGES)
                to = OUT;
            glUseProgram(g.prog[P_FINISH]);
            glUniform2f(g.finish, (float)sharpen / 100.0f, 1.0f / (1.0f + (float)brightness / 100.0f));
            draw(P_FINISH, g.fbo[to], { result < 0 ? tex : g.tex[result] });
            result = to;
        }
        if (result >= 0) {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, g.fbo[result]);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, tex_fbo);
            glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            if (ms_fbo) {
                /* the target goes on being drawn multisampled: the result back there
                 * (a blit cannot write a multisampled buffer) */
                draw(P_COPY, ms_fbo, { g.tex[result] });
            }
        }
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, src_param[0]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, src_param[1]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, src_param[2]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, src_param[3]);
    }
    glPopAttrib();
    for (int i = 0; i < 3; i++) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, (GLuint)bound[i]);
    }
    glActiveTexture((GLenum)active);
    glUseProgram((GLuint)prog);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw_fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_fbo);
    return ok;
}

/* PUN_GPU_TIME=1: GPU time of every frame (GL_TIME_ELAPSED between two calls,
 * read a few frames late so it never stalls), logged as an average every 240
 * frames with the settings that cost it. */
extern "C" void post_gpu_timer_frame(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("PUN_GPU_TIME") && atoi(getenv("PUN_GPU_TIME")) > 0;
    if (!on)
        return;
    enum { RING = 4 };
    static GLuint q[RING];
    static int n, running;
    static double sum;
    static int count;
    if (!q[0])
        glGenQueries(RING, q);
    if (running)
        glEndQuery(GL_TIME_ELAPSED_EXT);
    int slot = n % RING;
    if (n >= RING) {
        GLuint64EXT ns = 0;
        glGetQueryObjectui64vEXT(q[slot], GL_QUERY_RESULT, &ns);
        sum += (double)ns / 1e6;
        if (++count == 240) {
            rt_log("gpu: %.2f ms a frame (msaa %d, post_aa %d, render_scale %d, aniso %d)", sum / count,
                   g_settings.msaa, g_settings.post_aa, g_settings.render_scale, g_settings.aniso);
            sum = 0;
            count = 0;
        }
    }
    glBeginQuery(GL_TIME_ELAPSED_EXT, q[slot]);
    running = 1;
    n++;
}
#endif

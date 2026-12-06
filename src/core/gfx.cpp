#include "gfx.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>
#include <wayland-client.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_PNM // desktop snapshots from grim (fast, uncompressed)
#include "../../third_party/stb_image.h"
#define NANOSVG_IMPLEMENTATION
#define NANOSVGRAST_IMPLEMENTATION
#include "../../third_party/nanosvg.h"
#include "../../third_party/nanosvgrast.h"

namespace {

EGLDisplay gDisplay = EGL_NO_DISPLAY;
EGLConfig gConfig = nullptr;
EGLContext gContext = EGL_NO_CONTEXT;

const char* kVertex = R"(#version 300 es
layout(location = 0) in vec2 a_pos;
uniform vec4 u_rect;   // x, y, w, h (logical px)
uniform vec2 u_view;   // surface size (logical px)
uniform vec3 u_xform;  // scale, translate x, translate y
out vec2 v_px;         // px inside the rect
out vec2 v_uv;
void main() {
    v_uv = a_pos;
    v_px = a_pos * u_rect.zw;
    vec2 ndc = ((u_rect.xy + v_px) * u_xform.x + u_xform.yz) / u_view * 2.0 - 1.0;
    gl_Position = vec4(ndc.x, -ndc.y, 0.0, 1.0);
}
)";

// All shapes share one fragment shader; u_mode picks the distance function.
const char* kFragment = R"(#version 300 es
precision highp float;
in vec2 v_px;
in vec2 v_uv;
uniform int u_mode;        // 0 rect, 1 polar shape, 2 ring, 3 image, 4 corner fill
uniform vec4 u_rect;
uniform vec4 u_color;      // straight alpha
uniform vec4 u_radii;      // rect: tl tr br bl | ring: radius width from to
uniform vec4 u_params;     // shape: n amp phase - | rect: border width | corner: index
uniform vec4 u_uv;         // image: u0 v0 u1 v1
uniform float u_scale;
uniform float u_alpha;
uniform sampler2D u_tex;
out vec4 fragColor;
const float TAU = 6.28318530718;

float roundedBox(vec2 p, vec2 hs, vec4 r) {
    float rr = p.x < 0.0 ? (p.y < 0.0 ? r.x : r.w) : (p.y < 0.0 ? r.y : r.z);
    vec2 q = abs(p) - hs + rr;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - rr;
}

void main() {
    vec2 size = u_rect.zw;
    vec2 p = v_px - size * 0.5;
    float d;
    vec4 col = u_color;
    if (u_mode == 0) {
        d = roundedBox(p, size * 0.5, u_radii);
        if (u_params.x > 0.0) d = max(d, -(d + u_params.x));
    } else if (u_mode == 1) {
        vec2 q = p / size.x * 100.0;
        float t = atan(q.y, q.x);
        float R = 49.0 - u_params.y;
        float r = R + u_params.y * cos(u_params.x * t + u_params.z);
        d = (length(q) - r) * size.x / 100.0;
    } else if (u_mode == 2) {
        float radius = u_radii.x, width = u_radii.y;
        float mid = radius - width * 0.5;
        float a = fract(atan(p.x, -p.y) / TAU + 1.0);
        if (a >= u_radii.z && a <= u_radii.w) {
            d = abs(length(p) - mid) - width * 0.5;
        } else {
            vec2 e0 = mid * vec2(sin(u_radii.z * TAU), -cos(u_radii.z * TAU));
            vec2 e1 = mid * vec2(sin(u_radii.w * TAU), -cos(u_radii.w * TAU));
            d = min(length(p - e0), length(p - e1)) - width * 0.5;
        }
    } else if (u_mode == 3) {
        vec2 uv = mix(u_uv.xy, u_uv.zw, v_uv);
        col = texture(u_tex, uv);                 // premultiplied
        d = roundedBox(p, size * 0.5, u_radii);
        float aa = clamp(0.5 - d * u_scale, 0.0, 1.0) * u_alpha;
        fragColor = col * aa;
        return;
    } else {
        float s = size.x;
        int i = int(u_params.x);
        vec2 c = i == 0 ? vec2(s, s) : i == 1 ? vec2(0.0, s) : i == 2 ? vec2(0.0) : vec2(s, 0.0);
        d = s - length(v_px - c);
    }
    float aa = clamp(0.5 - d * u_scale, 0.0, 1.0) * col.a;
    fragColor = vec4(col.rgb * aa, aa);
}
)";

const char* kGlyphVertex = R"(#version 300 es
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_color;
uniform vec2 u_view;
uniform vec3 u_xform;
out vec2 v_uv;
out vec4 v_color;
void main() {
    v_uv = a_uv;
    v_color = a_color;
    vec2 ndc = (a_pos * u_xform.x + u_xform.yz) / u_view * 2.0 - 1.0;
    gl_Position = vec4(ndc.x, -ndc.y, 0.0, 1.0);
}
)";
const char* kGlyphFragment = R"(#version 300 es
precision mediump float;
in vec2 v_uv;
in vec4 v_color;
uniform sampler2D u_tex;
out vec4 fragColor;
void main() {
    float a = texture(u_tex, v_uv).r * v_color.a;
    fragColor = vec4(v_color.rgb * a, a);
}
)";

// Dual Kawase blur, sampling with half-texel offsets.
const char* kBlurVertex = R"(#version 300 es
layout(location = 0) in vec2 a_pos;
out vec2 v_uv;
void main() { v_uv = a_pos; gl_Position = vec4(a_pos * 2.0 - 1.0, 0.0, 1.0); }
)";
const char* kBlurDown = R"(#version 300 es
precision mediump float;
in vec2 v_uv; uniform sampler2D u_tex; uniform vec2 u_half; out vec4 o;
void main() {
    vec4 s = texture(u_tex, v_uv) * 4.0;
    s += texture(u_tex, v_uv - u_half);
    s += texture(u_tex, v_uv + u_half);
    s += texture(u_tex, v_uv + vec2(u_half.x, -u_half.y));
    s += texture(u_tex, v_uv - vec2(u_half.x, -u_half.y));
    o = s / 8.0;
}
)";
const char* kBlurUp = R"(#version 300 es
precision mediump float;
in vec2 v_uv; uniform sampler2D u_tex; uniform vec2 u_half; out vec4 o;
void main() {
    vec4 s = texture(u_tex, v_uv + vec2(-u_half.x * 2.0, 0.0));
    s += texture(u_tex, v_uv + vec2(-u_half.x, u_half.y)) * 2.0;
    s += texture(u_tex, v_uv + vec2(0.0, u_half.y * 2.0));
    s += texture(u_tex, v_uv + vec2(u_half.x, u_half.y)) * 2.0;
    s += texture(u_tex, v_uv + vec2(u_half.x * 2.0, 0.0));
    s += texture(u_tex, v_uv + vec2(u_half.x, -u_half.y)) * 2.0;
    s += texture(u_tex, v_uv + vec2(0.0, -u_half.y * 2.0));
    s += texture(u_tex, v_uv + vec2(-u_half.x, -u_half.y)) * 2.0;
    o = s / 12.0;
}
)";

GLuint compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        std::fprintf(stderr, "shader: %s\n", log);
    }
    return s;
}

GLuint link(const char* vs, const char* fs) {
    GLuint p = glCreateProgram();
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(p, sizeof log, nullptr, log);
        std::fprintf(stderr, "link: %s\n", log);
    }
    return p;
}

struct Programs {
    GLuint shape = 0, glyph = 0, down = 0, up = 0;
    GLint rect, view, mode, color, radii, params, uv, scale, alpha, tex;
    GLint gView, gTex, dHalf, uHalf, xform, gXform;
};

Programs& programs() {
    static Programs p;
    if (!p.shape) {
        p.shape = link(kVertex, kFragment);
        p.rect = glGetUniformLocation(p.shape, "u_rect");
        p.view = glGetUniformLocation(p.shape, "u_view");
        p.mode = glGetUniformLocation(p.shape, "u_mode");
        p.color = glGetUniformLocation(p.shape, "u_color");
        p.radii = glGetUniformLocation(p.shape, "u_radii");
        p.params = glGetUniformLocation(p.shape, "u_params");
        p.uv = glGetUniformLocation(p.shape, "u_uv");
        p.scale = glGetUniformLocation(p.shape, "u_scale");
        p.alpha = glGetUniformLocation(p.shape, "u_alpha");
        p.tex = glGetUniformLocation(p.shape, "u_tex");
        p.xform = glGetUniformLocation(p.shape, "u_xform");
        p.glyph = link(kGlyphVertex, kGlyphFragment);
        p.gView = glGetUniformLocation(p.glyph, "u_view");
        p.gTex = glGetUniformLocation(p.glyph, "u_tex");
        p.gXform = glGetUniformLocation(p.glyph, "u_xform");
        p.down = link(kBlurVertex, kBlurDown);
        p.up = link(kBlurVertex, kBlurUp);
        p.dHalf = glGetUniformLocation(p.down, "u_half");
        p.uHalf = glGetUniformLocation(p.up, "u_half");
    }
    return p;
}

const GLfloat kQuad[] = {0, 0, 1, 0, 0, 1, 1, 1};

struct GlyphVertex { float x, y, u, v, r, g, b, a; };
std::vector<GlyphVertex> gGlyphs;
GLuint gGlyphAtlas = 0;
float gXform[3] = {1, 0, 0};

} // namespace

namespace gfx {

bool init(wl_display* display) {
    gDisplay = eglGetDisplay(reinterpret_cast<EGLNativeDisplayType>(display));
    if (gDisplay == EGL_NO_DISPLAY || !eglInitialize(gDisplay, nullptr, nullptr)) return false;
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLint n = 0;
    if (!eglChooseConfig(gDisplay, attrs, &gConfig, 1, &n) || n < 1) return false;
    const EGLint ctx[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE};
    gContext = eglCreateContext(gDisplay, gConfig, EGL_NO_CONTEXT, ctx);
    if (gContext == EGL_NO_CONTEXT) return false;
    // Surfaceless so textures can be prepared before any window exists.
    eglMakeCurrent(gDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, gContext);
    return true;
}
EGLDisplay display() { return gDisplay; }
EGLConfig config() { return gConfig; }
EGLContext context() { return gContext; }

} // namespace gfx

namespace {
// Box-filters RGBA pixels down by an integer factor.
std::vector<unsigned char> shrink(const unsigned char* px, int w, int h, int f, int& ow, int& oh) {
    ow = w / f, oh = h / f;
    std::vector<unsigned char> out(size_t(ow) * oh * 4);
    for (int y = 0; y < oh; ++y)
        for (int x = 0; x < ow; ++x) {
            unsigned sum[4] = {0, 0, 0, 0};
            for (int dy = 0; dy < f; ++dy) {
                const unsigned char* row = px + (size_t(y * f + dy) * w + size_t(x) * f) * 4;
                for (int dx = 0; dx < f; ++dx)
                    for (int c = 0; c < 4; ++c) sum[c] += row[dx * 4 + c];
            }
            for (int c = 0; c < 4; ++c) out[(size_t(y) * ow + x) * 4 + c] = static_cast<unsigned char>(sum[c] / (f * f));
        }
    return out;
}
} // namespace

Image decodeImage(const std::string& path, int maxSide, Color* average) {
    Image out;
    int w = 0, h = 0, n;
    unsigned char* raw = nullptr;
    std::vector<unsigned char> svgPixels;
    const bool svg = path.size() > 4 && path.compare(path.size() - 4, 4, ".svg") == 0;
    if (svg) {
        NSVGimage* img = nsvgParseFromFile(path.c_str(), "px", 96);
        if (!img || img->width <= 0 || img->height <= 0) {
            if (img) nsvgDelete(img);
            return {};
        }
        const int side = maxSide > 0 ? maxSide : 256;
        const float sc = side / std::max(img->width, img->height);
        w = std::max(1, int(img->width * sc)), h = std::max(1, int(img->height * sc));
        svgPixels.resize(size_t(w) * h * 4);
        NSVGrasterizer* r = nsvgCreateRasterizer();
        nsvgRasterize(r, img, 0, 0, sc, svgPixels.data(), w, h, w * 4);
        nsvgDeleteRasterizer(r);
        nsvgDelete(img);
    } else {
        raw = stbi_load(path.c_str(), &w, &h, &n, 4);
        if (!raw) return {};
    }
    unsigned char* px = svg ? svgPixels.data() : raw;
    std::vector<unsigned char> small;
    if (!svg && maxSide > 0 && std::max(w, h) >= maxSide * 2) {
        int ow, oh;
        small = shrink(px, w, h, std::max(w, h) / maxSide, ow, oh);
        px = small.data(), w = ow, h = oh;
    }
    double sum[3] = {0, 0, 0}, wsum = 0;
    for (int i = 0; i < w * h; ++i) { // premultiply
        unsigned char* p = px + i * 4;
        p[0] = p[0] * p[3] / 255;
        p[1] = p[1] * p[3] / 255;
        p[2] = p[2] * p[3] / 255;
        if (average && i % 7 == 0) sum[0] += p[0], sum[1] += p[1], sum[2] += p[2], wsum += p[3];
    }
    if (average && wsum > 0) *average = {float(sum[0] / wsum), float(sum[1] / wsum), float(sum[2] / wsum), 1};
    out.w = w, out.h = h;
    out.pixels.assign(px, px + size_t(w) * h * 4);
    if (raw) stbi_image_free(raw);
    return out;
}

Texture uploadImage(const Image& img) {
    if (img.pixels.empty()) return {};
    Texture t{0, img.w, img.h};
    glGenTextures(1, &t.id);
    glBindTexture(GL_TEXTURE_2D, t.id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, img.w, img.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.pixels.data());
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

Texture loadImage(const std::string& path, int maxSide, Color* average) {
    return uploadImage(decodeImage(path, maxSide, average));
}

void freeTexture(Texture& t) {
    if (t.id) glDeleteTextures(1, &t.id);
    t = {};
}

namespace {
Texture makeTarget(int w, int h, GLuint& fbo) {
    Texture t{0, w, h};
    glGenTextures(1, &t.id);
    glBindTexture(GL_TEXTURE_2D, t.id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.id, 0);
    return t;
}
} // namespace

Texture blurTexture(const Texture& src, int down, int passes) {
    auto& p = programs();
    GLint prevFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glDisable(GL_BLEND);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, kQuad);
    glEnableVertexAttribArray(0);

    std::vector<Texture> chain{src};
    std::vector<GLuint> fbos{0};
    for (int i = 1; i <= down; ++i) {
        GLuint fbo;
        chain.push_back(makeTarget(std::max(1, src.w >> i), std::max(1, src.h >> i), fbo));
        fbos.push_back(fbo);
    }
    auto pass = [&](GLuint prog, GLint half, const Texture& from, int to) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbos[to]);
        glViewport(0, 0, chain[to].w, chain[to].h);
        glUseProgram(prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, from.id);
        glUniform2f(half, 0.5f / from.w, 0.5f / from.h);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    };
    for (int k = 0; k < std::max(1, passes); ++k) {
        for (int i = 1; i <= down; ++i) pass(p.down, p.dHalf, chain[i - 1], i);
        for (int i = down - 1; i >= 1; --i) pass(p.up, p.uHalf, chain[i + 1], i);
        if (k + 1 < passes) chain[0] = chain[1]; // repeat from the half-size result
    }
    Texture result = chain[1];
    for (int i = 2; i <= down; ++i) glDeleteTextures(1, &chain[i].id);
    for (size_t i = 1; i < fbos.size(); ++i) glDeleteFramebuffers(1, &fbos[i]);
    glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
    return result;
}

void Painter::begin(int w, int h, int scale) {
    w_ = w, h_ = h, scale_ = scale;
    gXform[0] = 1, gXform[1] = gXform[2] = 0;
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, w * scale, h * scale);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    auto& p = programs();
    glUseProgram(p.shape);
    glUniform2f(p.view, w, h);
    glUniform1f(p.scale, scale);
    glUniform3f(p.xform, 1, 0, 0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, kQuad);
    glEnableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glDisableVertexAttribArray(2);
}

void Painter::clear(Color c) {
    glClearColor(c.r * c.a, c.g * c.a, c.b * c.a, c.a);
    glClear(GL_COLOR_BUFFER_BIT);
}

namespace {
void useShape(int w, int h, int scale) {
    auto& p = programs();
    glUseProgram(p.shape);
    glUniform2f(p.view, w, h);
    glUniform1f(p.scale, scale * gXform[0]);
    glUniform3f(p.xform, gXform[0], gXform[1], gXform[2]);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, kQuad);
    glEnableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glDisableVertexAttribArray(2);
}
} // namespace

void Painter::transform(float s, float tx, float ty) {
    flushGlyphs();
    gXform[0] = s, gXform[1] = tx, gXform[2] = ty;
    useShape(w_, h_, scale_);
}

void Painter::clip(float x, float y, float w, float h) {
    flushGlyphs();
    glEnable(GL_SCISSOR_TEST);
    const float s = float(scale_);
    const int x0 = int(std::floor(x * s)), y1 = int(std::ceil((y + h) * s));
    glScissor(x0, h_ * scale_ - y1, std::max(0, int(std::ceil((x + w) * s)) - x0),
              std::max(0, y1 - int(std::floor(y * s))));
}

void Painter::unclip() {
    flushGlyphs();
    glDisable(GL_SCISSOR_TEST);
}

void Painter::rect4(float x, float y, float w, float h, float tl, float tr, float br, float bl, Color c) {
    if (c.a <= 0 || w <= 0 || h <= 0) return;
    flushGlyphs();
    auto& p = programs();
    const float m = std::min(w, h) / 2;
    glUniform1i(p.mode, 0);
    glUniform4f(p.rect, x, y, w, h);
    glUniform4f(p.radii, std::min(tl, m), std::min(tr, m), std::min(br, m), std::min(bl, m));
    glUniform4f(p.params, 0, 0, 0, 0);
    glUniform4f(p.color, c.r, c.g, c.b, c.a);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void Painter::border(float x, float y, float w, float h, float r, float width, Color c) {
    flushGlyphs();
    auto& p = programs();
    r = std::min(r, std::min(w, h) / 2);
    glUniform1i(p.mode, 0);
    glUniform4f(p.rect, x, y, w, h);
    glUniform4f(p.radii, r, r, r, r);
    glUniform4f(p.params, width, 0, 0, 0);
    glUniform4f(p.color, c.r, c.g, c.b, c.a);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void Painter::shape(float x, float y, float size, float n, float amp, float phase, Color c) {
    if (c.a <= 0) return;
    flushGlyphs();
    auto& p = programs();
    glUniform1i(p.mode, 1);
    glUniform4f(p.rect, x, y, size, size);
    glUniform4f(p.params, n, amp, phase, 0);
    glUniform4f(p.color, c.r, c.g, c.b, c.a);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void Painter::ring(float cx, float cy, float radius, float width, float from, float to, Color c) {
    if (to <= from || c.a <= 0) return;
    flushGlyphs();
    auto& p = programs();
    glUniform1i(p.mode, 2);
    glUniform4f(p.rect, cx - radius, cy - radius, radius * 2, radius * 2);
    glUniform4f(p.radii, radius, width, from, std::min(to, 0.9999f));
    glUniform4f(p.color, c.r, c.g, c.b, c.a);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void Painter::image(const Texture& t, float x, float y, float w, float h, float radius, float alpha, bool cover) {
    if (!t) return;
    flushGlyphs();
    auto& p = programs();
    float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
    if (cover) {
        const float sa = float(t.w) / t.h, da = w / h;
        if (sa > da) { const float k = da / sa; u0 = (1 - k) / 2; u1 = 1 - u0; }
        else { const float k = sa / da; v0 = (1 - k) / 2; v1 = 1 - v0; }
    }
    radius = std::min(radius, std::min(w, h) / 2);
    glUniform1i(p.mode, 3);
    glUniform4f(p.rect, x, y, w, h);
    glUniform4f(p.radii, radius, radius, radius, radius);
    glUniform4f(p.uv, u0, v0, u1, v1);
    glUniform1f(p.alpha, alpha);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, t.id);
    glUniform1i(p.tex, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void Painter::imagePart(const Texture& t, float ax, float ay, float aw, float ah, float x, float y, float w, float h,
                        float radius, float alpha) {
    if (!t || w <= 0 || h <= 0) return;
    flushGlyphs();
    auto& p = programs();
    // UVs of the whole area (cover-fitted), then the sub-rectangle's share of them.
    float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
    const float sa = float(t.w) / t.h, da = aw / ah;
    if (sa > da) { const float k = da / sa; u0 = (1 - k) / 2; u1 = 1 - u0; }
    else { const float k = sa / da; v0 = (1 - k) / 2; v1 = 1 - v0; }
    auto U = [&](float px) { return u0 + (u1 - u0) * (px - ax) / aw; };
    auto V = [&](float py) { return v0 + (v1 - v0) * (py - ay) / ah; };
    radius = std::min(radius, std::min(w, h) / 2);
    glUniform1i(p.mode, 3);
    glUniform4f(p.rect, x, y, w, h);
    glUniform4f(p.radii, radius, radius, radius, radius);
    glUniform4f(p.uv, U(x), V(y), U(x + w), V(y + h));
    glUniform1f(p.alpha, alpha);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, t.id);
    glUniform1i(p.tex, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void Painter::cornerFill(float x, float y, float size, int corner, Color c) {
    flushGlyphs();
    auto& p = programs();
    glUniform1i(p.mode, 4);
    glUniform4f(p.rect, x, y, size, size);
    glUniform4f(p.params, corner, 0, 0, 0);
    glUniform4f(p.color, c.r, c.g, c.b, c.a);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void Painter::glyph(GLuint atlas, float x, float y, float w, float h, float u0, float v0, float u1, float v1,
                    Color c) {
    if (gGlyphAtlas != atlas) flushGlyphs();
    gGlyphAtlas = atlas;
    const GlyphVertex q[6] = {
        {x, y, u0, v0, c.r, c.g, c.b, c.a},         {x + w, y, u1, v0, c.r, c.g, c.b, c.a},
        {x, y + h, u0, v1, c.r, c.g, c.b, c.a},     {x + w, y, u1, v0, c.r, c.g, c.b, c.a},
        {x + w, y + h, u1, v1, c.r, c.g, c.b, c.a}, {x, y + h, u0, v1, c.r, c.g, c.b, c.a},
    };
    gGlyphs.insert(gGlyphs.end(), q, q + 6);
}

void Painter::flushGlyphs() {
    if (gGlyphs.empty()) return;
    auto& p = programs();
    glUseProgram(p.glyph);
    glUniform2f(p.gView, w_, h_);
    glUniform3f(p.gXform, gXform[0], gXform[1], gXform[2]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, gGlyphAtlas);
    glUniform1i(p.gTex, 0);
    const auto stride = sizeof(GlyphVertex);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, stride, &gGlyphs[0].x);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, &gGlyphs[0].u);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, stride, &gGlyphs[0].r);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glEnableVertexAttribArray(2);
    glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(gGlyphs.size()));
    gGlyphs.clear();
    useShape(w_, h_, scale_);
}

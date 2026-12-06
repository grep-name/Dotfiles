#pragma once
#include <vector>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <string>

#include "color.hpp"

struct wl_display;

// One EGL display and context shared by every surface.
namespace gfx {
bool init(wl_display* display);
EGLDisplay display();
EGLConfig config();
EGLContext context();
}

struct Texture {
    GLuint id = 0;
    int w = 0, h = 0;
    explicit operator bool() const { return id != 0; }
};

// PNG, JPEG or SVG; premultiplied RGBA. Large images are shrunk toward maxSide.
Texture loadImage(const std::string& path, int maxSide = 0, Color* average = nullptr);
// The CPU half of loadImage (safe on any thread) and the GL half (render thread only).
struct Image {
    int w = 0, h = 0;
    std::vector<unsigned char> pixels; // premultiplied RGBA
};
Image decodeImage(const std::string& path, int maxSide = 0, Color* average = nullptr);
Texture uploadImage(const Image& img);
void freeTexture(Texture& t);

// Kawase blur on the GPU; returns a new texture at 1/2^down of the source size.
Texture blurTexture(const Texture& src, int down, int passes);

// Immediate-mode painter. Coordinates are logical pixels from the top-left.
class Painter {
public:
    void begin(int w, int h, int scale);
    void clear(Color c);

    // Rounded rectangle; radii are top-left, top-right, bottom-right, bottom-left.
    void rect(float x, float y, float w, float h, float r, Color c) { rect4(x, y, w, h, r, r, r, r, c); }
    void rect4(float x, float y, float w, float h, float tl, float tr, float br, float bl, Color c);
    void border(float x, float y, float w, float h, float r, float width, Color c);

    // Material 3 style polar shape: r(t) = R + amp*cos(n*t + phase) in a 100x100 box.
    void shape(float x, float y, float size, float n, float amp, float phase, Color c);
    void circle(float cx, float cy, float r, Color c) { shape(cx - r, cy - r, 2 * r, 0, 0, 0, c); }

    // Ring arc for gauges. Angles in turns (0..1) from 12 o'clock, clockwise.
    void ring(float cx, float cy, float radius, float width, float from, float to, Color c);

    void image(const Texture& t, float x, float y, float w, float h, float radius = 0, float alpha = 1,
               bool cover = true);
    // Draws the piece (x, y, w, h) of an image that is cover-fitted over the area
    // (ax, ay, aw, ah), so pieces line up with where the full image would be.
    void imagePart(const Texture& t, float ax, float ay, float aw, float ah, float x, float y, float w, float h,
                   float radius = 0, float alpha = 1);
    // Fills the screen-corner cut-outs ("fake rounded screen corners").
    void cornerFill(float x, float y, float size, int corner, Color c);

    // Used by the text renderer: draws an alpha-mask glyph quad.
    void glyph(GLuint atlas, float x, float y, float w, float h, float u0, float v0, float u1, float v1, Color c);
    void flushGlyphs();

    // Scales everything drawn after this by s, then moves it by (tx, ty).
    void transform(float s, float tx, float ty);
    // Restricts drawing to a rectangle (untransformed logical px).
    void clip(float x, float y, float w, float h);
    void unclip();

    int width() const { return w_; }
    int height() const { return h_; }
    int scale() const { return scale_; }

private:
    int w_ = 0, h_ = 0, scale_ = 1;
};

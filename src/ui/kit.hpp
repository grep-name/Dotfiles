#pragma once
#include <chrono>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

#include "../core/gfx.hpp"
#include "../core/text.hpp"
#include "../core/theme.hpp"

namespace kit {

inline double nowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

// Material 3 "emphasized" easing, cubic-bezier(0.2, 0, 0, 1).
inline float emphasized(float t) {
    if (t <= 0) return 0;
    if (t >= 1) return 1;
    // Solve x(s) = t for the bezier parameter s, then return y(s).
    auto bx = [](float s) { return 3 * (1 - s) * (1 - s) * s * 0.2f + 3 * (1 - s) * s * s * 0.0f + s * s * s; };
    auto by = [](float s) { return 3 * (1 - s) * s * s * 1.0f + s * s * s; };
    float lo = 0, hi = 1, s = t;
    for (int i = 0; i < 20; ++i) {
        s = (lo + hi) / 2;
        if (bx(s) < t) lo = s; else hi = s;
    }
    return by(s);
}

// A value that eases toward its target over `ms`.
struct Anim {
    float from = 0, to = 0;
    double start = 0;
    float ms = 300;
    void snap(float v) { from = to = v; start = 0; }
    void set(float v) {
        if (v == to) return;
        from = value();
        to = v;
        start = nowMs();
    }
    float progress() const { return start == 0 ? 1.f : float(std::min(1.0, (nowMs() - start) / ms)); }
    float value() const { return from + (to - from) * emphasized(progress()); }
    bool running() const { return progress() < 1.f; }
};

// Rectangles registered while painting; the pointer is tested against them.
struct Hits {
    struct Hit { float x, y, w, h; std::function<void()> fn; int id; };
    std::vector<Hit> list;
    int hovered = -1;
    void clear() { list.clear(); }
    void add(int id, float x, float y, float w, float h, std::function<void()> fn) {
        list.push_back({x, y, w, h, std::move(fn), id});
    }
    int at(double px, double py) const {
        for (auto it = list.rbegin(); it != list.rend(); ++it)
            if (px >= it->x && px < it->x + it->w && py >= it->y && py < it->y + it->h) return it->id;
        return -1;
    }
    bool click(double px, double py) {
        const int id = at(px, py);
        if (id < 0) return false;
        for (auto& h : list)
            if (h.id == id) {
                if (h.fn) { auto fn = h.fn; fn(); }
                return true;
            }
        return false;
    }
    // Returns true if the hovered item changed.
    bool move(double px, double py) {
        const int id = at(px, py);
        if (id == hovered) return false;
        hovered = id;
        return true;
    }
};

// Material 3 expressive shapes as polar curves.
struct ShapeDef { float n, amp, phase; };
constexpr ShapeDef kCircle{0, 0, 0};
constexpr ShapeDef kCookie{9, 3.5f, 0};
constexpr ShapeDef kClover{5, 9, 3.14159265f / 2};  // 5-leaf clover
constexpr ShapeDef kSun{12, 2.5f, 0};
constexpr ShapeDef kFlower{8, 6, 0};
constexpr ShapeDef kScallop6{6, 6, 0};
constexpr ShapeDef kPentagon{5, 2.5f, 3.14159265f / 2}; // soft pentagon: the "off" shape
constexpr ShapeDef kGem{5, 5, 3.14159265f / 2};

// Slow spin for shapes that are "on": one turn every 14 s.
inline float spin() { return float(std::fmod(nowMs() / 14000.0, 1.0) * 6.28318530718); }

// rot rotates the shape clockwise by that many radians.
inline void shape(Painter& p, float x, float y, float size, ShapeDef s, Color c, float rot = 0) {
    p.shape(x, y, size, s.n, s.amp, s.phase - s.n * rot, c);
}

// Morphs a -> b through a circle (t in 0..1), so the lobe count never
// has to take fractional values.
// rot spins only the target shape b, so "off" shapes stay still.
inline void morph(Painter& p, float x, float y, float size, ShapeDef a, ShapeDef b, float t, Color c, float rot = 0) {
    if (t < 0.5f) {
        const float k = 1 - t * 2;
        p.shape(x, y, size, a.n, a.amp * k, a.phase, c);
    } else {
        const float k = t * 2 - 1;
        p.shape(x, y, size, b.n, b.amp * k, b.phase - b.n * rot, c);
    }
}

// Quick-settings toggle: soft pentagon when off, its own shape in primary when on.
inline void toggle(Painter& p, float x, float y, float size, ShapeDef on, float t, const std::string& icon, bool hover,
                   float fade = 1) {
    const auto& th = Theme::get();
    Color bg = th.surfaceContainerHighest.mix(th.primary, t);
    if (hover) bg = bg.mix(th.onSurface, 0.08f);
    morph(p, x, y, size, kPentagon, on, t, bg.alpha(fade), spin());
    const Color fg = th.onSurfaceVariant.mix(th.onPrimary, t);
    text::icon(p, icon, x + size / 2, y + size / 2, size * 0.43f, fg.alpha(fade), t, 500);
}

// Ring gauge: track circle, value arc and an icon in the middle.
inline void gauge(Painter& p, float cx, float cy, float size, float value, const std::string& icon, Color arc, Color track,
                  Color iconColor) {
    p.circle(cx, cy, size / 2, track);
    if (value > 0.005f) p.ring(cx, cy, size / 2, 2, 0, std::min(value, 1.f), arc);
    text::icon(p, icon, cx, cy, size * 0.54f, iconColor, 1, 500);
}

// Small-caps style label: uppercase with letter spacing.
inline std::string upper(std::string s) {
    for (auto& c : s) if (c >= 'a' && c <= 'z') c = char(c - 32);
    return s;
}

} // namespace kit

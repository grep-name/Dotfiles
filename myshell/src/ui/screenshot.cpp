#include "screenshot.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <linux/input-event-codes.h>
#include <thread>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <zlib.h>

#include "../core/loop.hpp"
#include "../services/hypr.hpp"
#include "../services/sys.hpp"
#include "../wl/layer-shell.hpp"
#include "cursor-shape-v1-client-protocol.h"

namespace {
constexpr int kFull = 1, kClose = 2;
constexpr float kBarH = 56;

std::string runtimeDir() {
    const char* d = getenv("XDG_RUNTIME_DIR");
    return d && *d ? d : "/tmp";
}

// "key: value" from a hyprctl text block.
std::string field(const std::string& block, const char* key) {
    const std::string k = std::string("\n\t") + key + ": ";
    const size_t p = block.find(k);
    if (p == std::string::npos) return {};
    const size_t s = p + k.size();
    return block.substr(s, block.find('\n', s) - s);
}

std::vector<std::string> blocks(const std::string& text) {
    std::vector<std::string> out;
    size_t s = 0;
    while (s < text.size()) {
        size_t e = text.find("\n\n", s);
        if (e == std::string::npos) e = text.size();
        if (e > s) out.push_back(text.substr(s, e - s) + "\n");
        s = e + 2;
    }
    return out;
}

// RGB rows -> PNG (Sub filter, zlib).
bool writePng(const std::string& path, const std::vector<unsigned char>& rgb, int w, int h) {
    std::vector<unsigned char> raw;
    raw.reserve(size_t(w * 3 + 1) * h);
    for (int y = 0; y < h; ++y) {
        const unsigned char* row = rgb.data() + size_t(y) * w * 3;
        raw.push_back(1);
        for (int i = 0; i < w * 3; ++i) raw.push_back(i < 3 ? row[i] : (unsigned char)(row[i] - row[i - 3]));
    }
    uLongf len = compressBound(raw.size());
    std::vector<unsigned char> z(len);
    if (compress2(z.data(), &len, raw.data(), raw.size(), 6) != Z_OK) return false;
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    auto be32 = [](unsigned char* p, uint32_t v) { p[0] = v >> 24, p[1] = v >> 16, p[2] = v >> 8, p[3] = v; };
    auto chunk = [&](const char* type, const unsigned char* data, uint32_t n) {
        unsigned char hdr[8];
        be32(hdr, n);
        memcpy(hdr + 4, type, 4);
        fwrite(hdr, 1, 8, f);
        if (n) fwrite(data, 1, n, f);
        uLong crc = crc32(0, hdr + 4, 4);
        if (n) crc = crc32(crc, data, n);
        unsigned char c[4];
        be32(c, uint32_t(crc));
        fwrite(c, 1, 4, f);
    };
    static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    fwrite(sig, 1, 8, f);
    unsigned char ihdr[13];
    be32(ihdr, w), be32(ihdr + 4, h);
    ihdr[8] = 8, ihdr[9] = 2, ihdr[10] = ihdr[11] = ihdr[12] = 0; // 8-bit RGB
    chunk("IHDR", ihdr, 13);
    chunk("IDAT", z.data(), uint32_t(len));
    chunk("IEND", nullptr, 0);
    return fclose(f) == 0;
}

std::string dims(float w, float h) {
    return std::to_string(int(std::lround(w))) + " × " + std::to_string(int(std::lround(h)));
}
} // namespace

Screenshot::Screenshot(Output* o)
    : LayerSurface([&] {
          LayerConfig c;
          c.layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
          c.anchor = 15;
          c.exclusive = -1;
          c.keyboard = 1;
          c.ns = "myshell-shot";
          c.output = o;
          return c;
      }()) {
    for (auto* a : {&hx_, &hy_, &hw_, &hh_}) a->ms = 260;
}

Screenshot::~Screenshot() { freeTexture(tex_); }

uint32_t Screenshot::cursorShape() const { return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CROSSHAIR; }

void Screenshot::start() {
    if (busy()) return;
    const std::string name = output()->name;
    if (name.empty()) return;
    capturing_ = true;
    const std::string path = runtimeDir() + "/myshell-shot-" + std::to_string(getpid()) + ".ppm";
    // grim writes the file; its stdout is empty, so the callback fires when it exits.
    std::weak_ptr<int> alive = alive_;
    sys::run({"grim", "-t", "ppm", "-o", name, path}, [this, alive, path](std::string) {
        if (alive.expired()) return;
        capturing_ = false;
        frame_ = decodeImage(path);
        unlink(path.c_str());
        if (frame_.pixels.empty()) return;
        frameReady();
    });
}

void Screenshot::frameReady() {
    freeTexture(tex_);
    tex_ = uploadImage(frame_);
    glBindTexture(GL_TEXTURE_2D, tex_.id); // crisp pixels in the magnifier
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    loadWindows();
    closing_ = pressed_ = dragging_ = haveHl_ = false;
    hover_ = -1;
    toast_.clear();
    shot_ = {};
    flash_.snap(0);
    fade_.snap(0);
    fade_.ms = 260;
    fade_.set(1);
    show();
    redraw();
}

// Windows shown on this monitor, in monitor-local logical px, topmost first.
void Screenshot::loadWindows() {
    wins_.clear();
    int monId = -1;
    float mx = 0, my = 0;
    for (const auto& b : blocks(hypr::request("monitors"))) {
        if (!b.starts_with("Monitor " + output()->name + " ")) continue;
        if (size_t id = b.find("(ID "); id != std::string::npos) monId = atoi(b.c_str() + id + 4);
        if (size_t at = b.find(" at "); at != std::string::npos) {
            int x = 0, y = 0;
            if (sscanf(b.c_str() + at + 4, "%dx%d", &x, &y) == 2) mx = float(x), my = float(y);
        }
    }
    if (monId < 0) return;
    for (const auto& b : blocks(hypr::request("clients"))) {
        if (!b.starts_with("Window ")) continue;
        if (field(b, "mapped") != "1" || field(b, "hidden") == "1") continue;
        if (field(b, "visible") == "0" || atoi(field(b, "monitor").c_str()) != monId) continue;
        int x, y, w, h;
        if (sscanf(field(b, "at").c_str(), "%d,%d", &x, &y) != 2) continue;
        if (sscanf(field(b, "size").c_str(), "%d,%d", &w, &h) != 2 || w <= 0 || h <= 0) continue;
        int order = atoi(field(b, "focusHistoryID").c_str());
        if (field(b, "floating") == "1") order -= 1000;
        if (field(b, "fullscreen") != "0" && !field(b, "fullscreen").empty()) order -= 2000;
        wins_.push_back({float(x) - mx, float(y) - my, float(w), float(h), field(b, "class"), order});
    }
    std::sort(wins_.begin(), wins_.end(), [](const Win& a, const Win& b) { return a.order < b.order; });
}

void Screenshot::cancel() {
    if (!visible() || closing_) return;
    closing_ = true;
    fade_.ms = 200;
    fade_.set(0);
    redraw();
}

int Screenshot::windowAt(double x, double y) const {
    for (size_t i = 0; i < wins_.size(); ++i) {
        const auto& w = wins_[i];
        if (x >= w.x && x < w.x + w.w && y >= w.y && y < w.y + w.h) return int(i);
    }
    return -1;
}

Screenshot::Rect Screenshot::selection() const {
    const float x0 = float(std::min(ax_, cx_)), y0 = float(std::min(ay_, cy_));
    const float x1 = float(std::max(ax_, cx_)), y1 = float(std::max(ay_, cy_));
    return {std::round(x0), std::round(y0), std::round(x1) - std::round(x0), std::round(y1) - std::round(y0)};
}

void Screenshot::moveHighlight(Rect r, bool snap) {
    if (!haveHl_) {
        // grow out of the pointer
        hx_.snap(float(cx_)), hy_.snap(float(cy_)), hw_.snap(0), hh_.snap(0);
        haveHl_ = true;
    }
    if (snap) {
        hx_.snap(r.x), hy_.snap(r.y), hw_.snap(r.w), hh_.snap(r.h);
        return;
    }
    hx_.set(r.x), hy_.set(r.y), hw_.set(r.w), hh_.set(r.h);
}

std::string Screenshot::hexAt(double x, double y) const {
    if (frame_.pixels.empty() || width() <= 0) return {};
    const int ix = std::clamp(int(x * frame_.w / width()), 0, frame_.w - 1);
    const int iy = std::clamp(int(y * frame_.h / height()), 0, frame_.h - 1);
    const unsigned char* p = frame_.pixels.data() + (size_t(iy) * frame_.w + ix) * 4;
    char buf[8];
    snprintf(buf, sizeof buf, "#%02X%02X%02X", p[0], p[1], p[2]);
    return buf;
}

// Crop the frozen frame, encode it off the main loop and hand it to wl-copy.
void Screenshot::take(Rect r) {
    const float W = float(width()), H = float(height());
    r.w = std::min(r.x + r.w, W) - std::max(r.x, 0.f);
    r.h = std::min(r.y + r.h, H) - std::max(r.y, 0.f);
    r.x = std::max(r.x, 0.f), r.y = std::max(r.y, 0.f);
    if (r.w < 1 || r.h < 1 || frame_.pixels.empty()) return cancel();
    const double sx = frame_.w / W, sy = frame_.h / H;
    const int x0 = std::clamp(int(std::lround(r.x * sx)), 0, frame_.w - 1);
    const int y0 = std::clamp(int(std::lround(r.y * sy)), 0, frame_.h - 1);
    const int cw = std::clamp(int(std::lround(r.w * sx)), 1, frame_.w - x0);
    const int ch = std::clamp(int(std::lround(r.h * sy)), 1, frame_.h - y0);
    std::vector<unsigned char> rgb(size_t(cw) * ch * 3);
    for (int y = 0; y < ch; ++y) {
        const unsigned char* src = frame_.pixels.data() + (size_t(y0 + y) * frame_.w + x0) * 4;
        unsigned char* dst = rgb.data() + size_t(y) * cw * 3;
        for (int x = 0; x < cw; ++x) dst[x * 3] = src[x * 4], dst[x * 3 + 1] = src[x * 4 + 1], dst[x * 3 + 2] = src[x * 4 + 2];
    }
    const std::string path = runtimeDir() + "/myshell-shot-" + std::to_string(getpid()) + ".png";
    std::thread([rgb = std::move(rgb), cw, ch, path] {
        if (writePng(path, rgb, cw, ch)) (void)!std::system(("wl-copy -t image/png < '" + path + "'").c_str());
        unlink(path.c_str());
    }).detach();

    shot_ = r;
    moveHighlight(r, true);
    flash_.ms = 520;
    flash_.snap(1);
    flash_.set(0);
    closing_ = true;
    fade_.ms = 420;
    fade_.set(0);
    redraw();
}

void Screenshot::finish() {
    hide();
    freeTexture(tex_);
    frame_ = {};
    wins_.clear();
}

void Screenshot::paintLabel(Painter& p, const Rect& r, const std::string& s, float w, float h) {
    const auto& th = Theme::get();
    const float f = fade_.value();
    TextStyle st{Font::Sans, 13, 650, th.onPrimary.alpha(f)};
    const float tw = text::width(s, st), pw = tw + 24, ph = 28;
    float x = r.x + r.w / 2 - pw / 2, y = r.y + r.h + 10;
    if (y + ph > h - 8) y = r.y + r.h - ph - 10;   // no room below: inside
    x = std::clamp(x, 8.f, w - pw - 8);
    p.rect(x, y, pw, ph, ph / 2, th.primary.alpha(f));
    text::draw(p, s, x + 12, y + (ph - text::capHeight(st)) / 2 - (text::ascent(st) - text::capHeight(st)), st);
}

void Screenshot::paintLoupe(Painter& p, float w, float h) {
    const auto& th = Theme::get();
    const float f = fade_.value();
    constexpr float R = 62, k = 8, off = 26, chipH = 32;
    // centre on the pixel under the pointer so the grid lines up
    const float sx = frame_.w / w, sy = frame_.h / h;
    const float pcx = (std::floor(float(cx_) * sx) + 0.5f) / sx, pcy = (std::floor(float(cy_) * sy) + 0.5f) / sy;
    float lx = float(cx_) + off + R, ly = float(cy_) + off + R;
    if (lx + R > w - 12) lx = float(cx_) - off - R;
    if (ly + R + chipH + 12 > h - 12) ly = float(cy_) - off - R - chipH - 12;

    p.circle(lx, ly + 3, R + 5, Color{0, 0, 0, 0.30f * f}); // soft drop
    p.circle(lx, ly, R + 5, th.surfaceContainerHigh.alpha(f));
    p.imagePart(tex_, lx - pcx * k, ly - pcy * k, w * k, h * k, lx - R, ly - R, 2 * R, 2 * R, R, f);
    // pixel cursor in the middle
    const float px = k / sx;
    p.border(lx - px / 2 - 1.5f, ly - px / 2 - 1.5f, px + 3, px + 3, 2, 1.5f, Color{0, 0, 0, 0.6f * f});
    p.border(lx - px / 2 - 0.5f, ly - px / 2 - 0.5f, px + 1, px + 1, 1.5f, 1.5f, Color{1, 1, 1, 0.95f * f});
    p.border(lx - R - 2, ly - R - 2, 2 * R + 4, 2 * R + 4, R + 2, 3, th.primary.alpha(f));

    // colour chip under the loupe
    const std::string hex = hexAt(cx_, cy_);
    TextStyle st{Font::Sans, 13, 600, th.onSurface.alpha(f)};
    const float cw = text::width(hex, st) + 44;
    const float x = lx - cw / 2, y = ly + R + 12;
    p.rect(x, y, cw, chipH, chipH / 2, th.surfaceContainerHigh.alpha(f));
    Color sw = th.onSurface;
    if (hex.size() == 7) {
        const unsigned v = unsigned(strtoul(hex.c_str() + 1, nullptr, 16));
        sw = {((v >> 16) & 255) / 255.f, ((v >> 8) & 255) / 255.f, (v & 255) / 255.f, 1};
    }
    p.circle(x + 16, y + chipH / 2, 8, th.outline.alpha(f));
    p.circle(x + 16, y + chipH / 2, 7, sw.alpha(f));
    text::draw(p, hex, x + 30, y + (chipH - text::capHeight(st)) / 2 - (text::ascent(st) - text::capHeight(st)), st);
}

void Screenshot::paintToolbar(Painter& p, float w) {
    const auto& th = Theme::get();
    const float f = fade_.value();
    // fade the bar out of the way when a selection runs under it
    float a = f;
    if (dragging_) {
        const Rect s = selection();
        if (s.y < 20 + kBarH + 16) a *= 0.25f;
    }
    const std::string hint = "Drag to select · click a window";
    TextStyle st{Font::Sans, 15, 550, th.onSurface.alpha(a)};
    const float lead = 40, btn = 40, tw = text::width(hint, st);
    const float bw = 8 + lead + 14 + tw + 18 + 1 + 10 + btn + 4 + btn + 8;
    const float x = std::round(w / 2 - bw / 2), y = 20 - (1 - f) * 18;
    p.rect(x, y + 3, bw, kBarH, kBarH / 2, Color{0, 0, 0, 0.22f * a});
    p.rect(x, y, bw, kBarH, kBarH / 2, th.surfaceContainer.alpha(0.97f * a));
    float cx = x + 8;
    kit::shape(p, cx, y + 8, lead, kit::kCookie, th.primary.alpha(a), kit::spin());
    text::icon(p, "screenshot_region", cx + lead / 2, y + kBarH / 2, 22, th.onPrimary.alpha(a), 1, 500);
    cx += lead + 14;
    text::draw(p, hint, cx, y + (kBarH - text::capHeight(st)) / 2 - (text::ascent(st) - text::capHeight(st)), st);
    cx += tw + 18;
    p.rect(cx, y + 16, 1, kBarH - 32, 0, th.outlineVariant.alpha(a));
    cx += 1 + 10;
    auto button = [&](int id, const char* icon, Color bg, Color fg) {
        const bool hov = hits_.hovered == id && !dragging_;
        if (hov) bg = bg.mix(th.onSurface, 0.12f);
        p.circle(cx + btn / 2, y + kBarH / 2, btn / 2, bg.alpha(a));
        text::icon(p, icon, cx + btn / 2, y + kBarH / 2, 22, fg.alpha(a), hov ? 1 : 0, 500);
        hits_.add(id, cx, y + 8, btn, btn, nullptr);
        cx += btn + 4;
    };
    button(kFull, "fullscreen", th.secondaryContainer, th.onSecondaryContainer);
    button(kClose, "close", th.surfaceContainerHighest, th.onSurfaceVariant);

    // key hints along the bottom
    struct K { const char* key; const char* what; };
    static const K keys[] = {{"Enter", "Whole screen"}, {"C", "Copy colour"}, {"Esc", "Cancel"}};
    TextStyle ks{Font::Sans, 12, 700, th.onSurface.alpha(a)};
    TextStyle ls{Font::Sans, 13, 500, th.onSurfaceVariant.alpha(a)};
    float total = 0;
    for (const auto& k : keys) total += std::max(26.f, text::width(k.key, ks) + 16) + 8 + text::width(k.what, ls) + 20;
    total += 8;
    const float hh = 44, hy = float(height()) - 24 - hh + (1 - f) * 18;
    float hx = std::round(w / 2 - total / 2);
    float ha = a;
    if (cy_ > hy - 40 && pointerIn_) ha *= 0.3f; // out of the way near the pointer
    ks.color = ks.color.alpha(ha / std::max(a, 0.001f));
    ls.color = ls.color.alpha(ha / std::max(a, 0.001f));
    p.rect(hx, hy, total, hh, hh / 2, th.surfaceContainer.alpha(0.92f * ha));
    hx += 14;
    for (const auto& k : keys) {
        const float kw = std::max(26.f, text::width(k.key, ks) + 16);
        p.rect(hx, hy + 9, kw, 26, 8, th.surfaceContainerHighest.alpha(ha));
        text::draw(p, k.key, hx + (kw - text::width(k.key, ks)) / 2,
                   hy + 9 + (26 - text::capHeight(ks)) / 2 - (text::ascent(ks) - text::capHeight(ks)), ks);
        hx += kw + 8;
        text::draw(p, k.what, hx, hy + (hh - text::capHeight(ls)) / 2 - (text::ascent(ls) - text::capHeight(ls)), ls);
        hx += text::width(k.what, ls) + 20;
    }
}

void Screenshot::paint(Painter& p) {
    const float w = float(width()), h = float(height());
    const auto& th = Theme::get();
    const float f = fade_.value();
    p.clear({0, 0, 0, 0});
    if (closing_ && !fade_.running() && !flash_.running()) {
        Loop::get().defer([this] {
            if (closing_) finish();
        });
        return;
    }
    hits_.clear();
    // The frozen frame: fully there while open (it matches the live screen),
    // fading out on close so the live screen shows through.
    p.image(tex_, 0, 0, w, h, 0, closing_ ? f : 1, false);
    p.rect(0, 0, w, h, 0, Color{0, 0, 0, 0.52f * f});
    p.rect(0, 0, w, h, 0, th.primary.alpha(0.06f * f)); // wallpaper-coloured tint

    // highlighted area: drag selection, hovered window, or the area just taken
    Rect r;
    bool show = false, region = false;
    if (closing_ && shot_.w > 0) {
        r = shot_, show = true;
    } else if (dragging_) {
        r = selection(), show = r.w > 0 && r.h > 0, region = true;
    } else if (hover_ >= 0 && haveHl_) {
        r = {hx_.value(), hy_.value(), hw_.value(), hh_.value()}, show = true;
    }
    const bool windowHl = show && !region && !closing_;
    const float rad = windowHl ? 18 : 0;
    if (show) {
        p.imagePart(tex_, 0, 0, w, h, r.x, r.y, r.w, r.h, rad, closing_ ? f : 1);
        if (closing_) p.rect(r.x, r.y, r.w, r.h, 0, Color{1, 1, 1, 0.55f * flash_.value()});
        p.border(r.x - 3, r.y - 3, r.w + 6, r.h + 6, rad + 3, 3, th.primary.alpha(f));
        if (region) {
            const float s = 18;
            for (int i = 0; i < 4; ++i) {
                const float hx = (i & 1) ? r.x + r.w : r.x, hy = (i & 2) ? r.y + r.h : r.y;
                kit::shape(p, hx - s / 2, hy - s / 2, s, kit::kCookie, th.primary.alpha(f), kit::spin() * 3);
                p.circle(hx, hy, 3, th.onPrimary.alpha(f));
            }
            paintLabel(p, r, dims(r.w, r.h), w, h);
        } else if (windowHl && hover_ < int(wins_.size())) {
            const auto& win = wins_[size_t(hover_)];
            const std::string s = (win.cls.empty() ? "Window" : win.cls) + "  ·  " + dims(win.w, win.h);
            TextStyle st{Font::Sans, 13, 650, th.onPrimaryContainer.alpha(f)};
            const float tw = text::width(s, st), pw = tw + 48, ph = 32;
            const float lx = std::clamp(r.x + 14, 8.f, w - pw - 8), ly = std::clamp(r.y + 14, 8.f, h - ph - 8);
            p.rect(lx, ly, pw, ph, ph / 2, th.primaryContainer.alpha(f));
            text::icon(p, "web_asset", lx + 19, ly + ph / 2, 18, th.onPrimaryContainer.alpha(f), 1, 500);
            text::draw(p, s, lx + 34, ly + (ph - text::capHeight(st)) / 2 - (text::ascent(st) - text::capHeight(st)), st);
        }
    }

    if (!closing_ && pointerIn_) {
        // crosshair guides through the pointer
        const Color g = th.primary.alpha(0.45f * f);
        p.rect(0, std::floor(float(cy_)), w, 1, 0, g);
        p.rect(std::floor(float(cx_)), 0, 1, h, 0, g);
    }
    if (!closing_) paintToolbar(p, w);
    if (!closing_ && pointerIn_) paintLoupe(p, w, h);

    // toast for "copy colour"
    if (!toast_.empty() && !closing_) {
        const double age = kit::nowMs() - toastAt_;
        if (age > 1600) toast_.clear();
        else {
            const float a = f * float(std::min({1.0, age / 120, (1600 - age) / 250}));
            TextStyle st{Font::Sans, 14, 600, th.onPrimary.alpha(a)};
            const float tw = text::width(toast_, st), pw = tw + 52, ph = 40;
            const float x = std::round(w / 2 - pw / 2), y = 20 + kBarH + 14;
            p.rect(x, y, pw, ph, ph / 2, th.primary.alpha(a));
            text::icon(p, "check", x + 22, y + ph / 2, 20, th.onPrimary.alpha(a), 1, 600);
            text::draw(p, toast_, x + 38, y + (ph - text::capHeight(st)) / 2 - (text::ascent(st) - text::capHeight(st)), st);
        }
    }
    animate(fade_.running() || flash_.running() || hx_.running() || hw_.running() || hy_.running() || hh_.running() ||
            !closing_); // the toolbar shape spins while open
}

void Screenshot::pointerMotion(double x, double y) {
    if (closing_) return;
    cx_ = x, cy_ = y;
    pointerIn_ = true;
    hits_.move(x, y);
    if (pressed_ && !dragging_ && std::hypot(x - ax_, y - ay_) > 5) dragging_ = true;
    if (!dragging_) {
        const int hv = hits_.at(x, y) >= 0 ? -1 : windowAt(x, y);
        if (hv != hover_) {
            hover_ = hv;
            if (hv >= 0) {
                const auto& win = wins_[size_t(hv)];
                moveHighlight({win.x, win.y, win.w, win.h});
            } else {
                haveHl_ = false;
            }
        }
    }
    redraw();
}

void Screenshot::pointerLeave() {
    pointerIn_ = false;
    hits_.move(-1, -1);
    redraw();
}

void Screenshot::pointerButton(uint32_t button, bool pressed) {
    if (closing_) return;
    if (button == BTN_RIGHT) {
        if (pressed) cancel();
        return;
    }
    if (button != BTN_LEFT) return;
    const auto& a = App::get();
    if (pressed) {
        const int id = hits_.at(a.px, a.py);
        if (id == kFull) return take({0, 0, float(width()), float(height())});
        if (id == kClose) return cancel();
        pressed_ = true;
        ax_ = cx_ = a.px, ay_ = cy_ = a.py;
        return;
    }
    if (!pressed_) return;
    pressed_ = false;
    if (dragging_) {
        dragging_ = false;
        const Rect s = selection();
        if (s.w >= 4 && s.h >= 4) take(s);
        redraw();
        return;
    }
    // a click: the window under the pointer, or the whole screen over the desktop
    const int win = windowAt(a.px, a.py);
    if (win >= 0) {
        const auto& wd = wins_[size_t(win)];
        take({wd.x, wd.y, wd.w, wd.h});
    } else {
        take({0, 0, float(width()), float(height())});
    }
}

void Screenshot::key(xkb_keysym_t sym, const std::string&, uint32_t) {
    if (closing_) return;
    if (sym == XKB_KEY_Escape || sym == XKB_KEY_q) return cancel();
    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) return take({0, 0, float(width()), float(height())});
    if ((sym == XKB_KEY_c || sym == XKB_KEY_C) && pointerIn_) {
        const std::string hex = hexAt(cx_, cy_);
        if (hex.empty()) return;
        sys::spawn("wl-copy '" + hex + "'");
        toast_ = "Copied " + hex;
        toastAt_ = kit::nowMs();
        redraw();
    }
}

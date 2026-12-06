#include "media.hpp"

#include <cmath>
#include <filesystem>
#include <linux/input-event-codes.h>

#include "../core/loop.hpp"
#include "../services/dbus.hpp"
#include "../services/sys.hpp"
#include "../wl/layer-shell.hpp"

namespace {
LayerConfig popoutConfig(Output* o, int left) {
    LayerConfig c;
    c.layer = ZWLR_LAYER_SHELL_V1_LAYER_TOP;
    c.anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    c.width = MediaPopout::kW;
    c.height = MediaPopout::kH;
    c.exclusive = -1;
    c.margin[0] = 40; // touches the bar, so the pointer can move straight down into it
    c.margin[3] = left;
    c.ns = "myshell-media";
    c.output = o;
    return c;
}

std::string clock(int64_t us) {
    const int s = int(std::max<int64_t>(0, us) / 1000000);
    char buf[16];
    snprintf(buf, sizeof buf, "%d:%02d", s / 60, s % 60);
    return buf;
}

std::string urlDecode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) out += char(std::stoi(s.substr(i + 1, 2), nullptr, 16)), i += 2;
        else out += s[i];
    }
    return out;
}

// --- a small tonal scheme from one colour (like end4's AdaptedMaterialScheme) ---
void toHsl(Color c, float& h, float& s, float& l) {
    const float mx = std::max({c.r, c.g, c.b}), mn = std::min({c.r, c.g, c.b});
    l = (mx + mn) / 2;
    if (mx == mn) { h = s = 0; return; }
    const float d = mx - mn;
    s = l > 0.5f ? d / (2 - mx - mn) : d / (mx + mn);
    if (mx == c.r) h = (c.g - c.b) / d + (c.g < c.b ? 6 : 0);
    else if (mx == c.g) h = (c.b - c.r) / d + 2;
    else h = (c.r - c.g) / d + 4;
    h /= 6;
}
Color fromHsl(float h, float s, float l) {
    auto f = [&](float n) {
        const float k = std::fmod(n + h * 12, 12.f), a = s * std::min(l, 1 - l);
        return l - a * std::max(-1.f, std::min({k - 3, 9 - k, 1.f}));
    };
    return {f(0), f(8), f(4), 1};
}
struct Scheme { Color layer0, layer1, primary, onPrimary, secondaryContainer, onSecondaryContainer, text, subtext; };
Scheme schemeFrom(Color seed) {
    float h, s, l;
    toHsl(seed, h, s, l);
    const float sat = std::clamp(s, 0.25f, 0.6f);
    return {fromHsl(h, sat * 0.45f, 0.11f), fromHsl(h, sat * 0.4f, 0.17f), fromHsl(h, sat, 0.78f),
            fromHsl(h, sat, 0.18f),          fromHsl(h, sat * 0.6f, 0.28f), fromHsl(h, sat * 0.5f, 0.90f),
            fromHsl(h, 0.15f, 0.93f),        fromHsl(h, 0.12f, 0.75f)};
}

enum Id { kPrev = 1, kPlay, kNext, kSeek };
} // namespace

MediaPopout::MediaPopout(Output* o, int left) : LayerSurface(popoutConfig(o, left)) {}

MediaPopout::~MediaPopout() {
    if (timer_) Loop::get().cancelTimer(timer_);
    if (waveTimer_) Loop::get().cancelTimer(waveTimer_);
    for (auto& [k, a] : art_) freeTexture(a.tex), freeTexture(a.blur);
}

void MediaPopout::open() {
    closing_ = false;
    if (!visible()) {
        appear_.snap(0);
        show();
    }
    appear_.ms = 260;
    appear_.set(1);
    dbus::mediaPollPosition();
    if (!timer_)
        timer_ = Loop::get().addTimer(1000, true, [this] {
            if (dbus::media().playing) dbus::mediaPollPosition();
            redraw();
        });
    redraw();
}

void MediaPopout::close() {
    if (!visible() || closing_) return;
    closing_ = true;
    appear_.ms = 180;
    appear_.set(0);
    if (timer_) Loop::get().cancelTimer(timer_), timer_ = 0;
    redraw();
}

void MediaPopout::loadArt(const std::string& url, const std::string& file) {
    Art a;
    a.tex = loadImage(file, 320, &a.avg);
    if (a.tex) a.blur = blurTexture(a.tex, 3, 2);
    art_[url] = a;
    redraw();
}

const MediaPopout::Art* MediaPopout::art(const std::string& url) {
    if (url.empty()) return nullptr;
    if (auto it = art_.find(url); it != art_.end()) return it->second.tex ? &it->second : nullptr;
    if (url.starts_with("file://")) {
        loadArt(url, urlDecode(url.substr(7)));
        return art(url);
    }
    if ((url.starts_with("http://") || url.starts_with("https://")) && !pending_[url]) {
        pending_[url] = true;
        const std::string dir = homePath(".cache/myshell/art");
        std::filesystem::create_directories(dir);
        const std::string file = dir + "/" + std::to_string(std::hash<std::string>{}(url));
        if (std::filesystem::exists(file)) loadArt(url, file);
        else
            sys::run({"curl", "-sfL", "--max-time", "10", "-o", file, url},
                     [this, url, file](std::string) { loadArt(url, file); });
    }
    return nullptr;
}

void MediaPopout::paint(Painter& p) {
    const auto& th = Theme::get();
    p.clear({0, 0, 0, 0});
    hits_.clear();
    if (closing_ && !appear_.running()) {
        Loop::get().defer([this] { if (closing_) hide(); });
        return;
    }
    const auto& m = dbus::media();
    const float a = appear_.value();
    animate(appear_.running());
    if (!appear_.running() && m.playing && !waveTimer_) // the wave drifts at ~30 fps while playing
        waveTimer_ = Loop::get().addTimer(33, false, [this] { waveTimer_ = 0; if (visible()) redraw(); });
    auto C = [a](Color c) { return c.alpha(c.a * a); };

    const Art* ar = art(m.artUrl);
    const Scheme sc = ar ? schemeFrom(ar->avg)
                         : Scheme{th.background, th.surfaceContainerLow, th.primary, th.onPrimary, th.secondaryContainer,
                                  th.onSecondaryContainer, th.onSurface, th.onSurfaceVariant};

    // card, sliding down a little as it appears
    const float x = kMargin, y = kMargin - (1 - a) * 10, w = kW - 2 * kMargin, h = kH - 2 * kMargin, R = 19;
    p.rect(x - 2, y + 2, w + 4, h + 4, R + 2, Color{0, 0, 0, 0.2f * a}); // shadow
    p.rect(x, y, w, h, R, C(sc.layer0));
    if (ar && ar->blur) {
        p.image(ar->blur, x, y, w, h, R, a, true);
        p.rect(x, y, w, h, R, C(sc.layer0.alpha(0.7f)));
    }

    // art
    const float pad = 13, as = h - 2 * pad;
    if (ar) p.image(ar->tex, x + pad, y + pad, as, as, 8, a, true);
    else {
        p.rect(x + pad, y + pad, as, as, 8, C(sc.layer1.alpha(0.5f)));
        text::icon(p, "music_note", x + pad + as / 2, y + pad + as / 2, 40, C(sc.subtext), 1, 400);
    }

    // info column
    const float cx = x + pad + as + 15, cw = x + w - pad - cx;
    const TextStyle title{Font::Sans, 17, 500, C(sc.text)};
    const TextStyle artist{Font::Sans, 12, 400, C(sc.subtext)};
    const TextStyle small{Font::Sans, 15, 400, C(sc.subtext)};
    text::draw(p, text::elide(m.present ? m.title : "No media", title, cw), cx, y + pad, title);
    text::draw(p, text::elide(m.artist, artist, cw), cx, y + pad + 23, artist);

    // slider row at the bottom: prev, wavy slider, next
    const float rowCy = y + h - pad - 12;
    auto track = [&](int id, float bx, const char* icon, std::function<void()> fn) {
        if (hits_.hovered == id) p.circle(bx + 12, rowCy, 14, C(sc.secondaryContainer));
        text::icon(p, icon, bx + 12, rowCy, 22, C(sc.onSecondaryContainer), 1, 500);
        hits_.add(id, bx, rowCy - 14, 24, 28, std::move(fn));
    };
    track(kPrev, cx, "skip_previous", [] { dbus::mediaPrevious(); });
    track(kNext, x + w - pad - 24, "skip_next", [] { dbus::mediaNext(); });
    const float sx = cx + 24 + 8, sw = x + w - pad - 24 - 8 - sx;
    const int64_t pos = dbus::mediaPositionNow();
    const float frac = m.lengthUs > 0 ? std::clamp(float(pos) / float(m.lengthUs), 0.f, 1.f) : 0;
    const float hx = sx + sw * frac;
    const float phase = m.playing ? float(kit::nowMs() / 1000.0 * 6.28318530718 / 1.6) : 0;
    for (float px = sx + 2; px < hx - 5; px += 1.25f)
        p.circle(px, rowCy + (m.playing ? std::sin((px - sx) / 20 * 6.2831853f - phase) * 2.5f : 0), 1.8f, C(sc.primary));
    if (hx + 5 < sx + sw) p.rect(hx + 5, rowCy - 2, sx + sw - hx - 5, 4, 2, C(sc.secondaryContainer));
    p.rect(hx - 2, rowCy - 9, 4, 18, 2, C(sc.primary));
    hits_.add(kSeek, sx, rowCy - 12, sw, 24, [sx, sw] {
        const auto& mm = dbus::media();
        if (mm.lengthUs <= 0) return;
        const float f = std::clamp(float(App::get().px - sx) / sw, 0.f, 1.f);
        dbus::mediaSeekTo(int64_t(f * double(mm.lengthUs)));
    });

    // time, and the play button above the slider's right end
    const float aboveRow = rowCy - 14 - 5;
    if (m.present)
        text::drawBaseline(p, clock(pos) + " / " + clock(m.lengthUs), cx, aboveRow - 2, small);
    {
        const float b = 44, bx = x + w - pad - b, by = aboveRow - b;
        Color bg = m.playing ? sc.primary : sc.secondaryContainer;
        if (hits_.hovered == kPlay) bg = bg.mix(sc.text, 0.12f);
        p.rect(bx, by, b, b, m.playing ? 14 : b / 2, C(bg));
        text::icon(p, m.playing ? "pause" : "play_arrow", bx + b / 2, by + b / 2, 22,
                   C(m.playing ? sc.onPrimary : sc.onSecondaryContainer), 1, 500);
        hits_.add(kPlay, bx, by, b, b, [] { dbus::mediaPlayPause(); });
    }
}

void MediaPopout::pointerMotion(double x, double y) {
    if (!inside_) {
        inside_ = true;
        if (onHover) onHover(true);
    }
    if (hits_.move(x, y)) redraw();
}
void MediaPopout::pointerLeave() {
    hits_.move(-1, -1);
    inside_ = false;
    if (onHover) onHover(false);
}
void MediaPopout::pointerButton(uint32_t button, bool pressed) {
    if (!pressed || closing_) return;
    if (button == BTN_LEFT) hits_.click(App::get().px, App::get().py);
    redraw();
}

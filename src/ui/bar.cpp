#include "bar.hpp"

#include <cstdio>
#include <ctime>
#include <linux/input-event-codes.h>

#include "../services/dbus.hpp"
#include "../services/extra.hpp"
#include "../services/hypr.hpp"
#include "../services/icons.hpp"
#include "../services/sys.hpp"
#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "../core/loop.hpp"
#include "shell.hpp"
#include "../wl/layer-shell.hpp"

namespace {
LayerConfig barConfig(Output* o) {
    LayerConfig c;
    c.layer = ZWLR_LAYER_SHELL_V1_LAYER_TOP;
    c.anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    c.height = Bar::kHeight + Bar::kCorner;
    c.exclusive = Bar::kHeight;
    c.ns = "myshell-bar";
    c.output = o;
    c.inputHeight = Bar::kHeight;
    return c;
}

std::string fmtTime(const char* f) {
    char buf[64];
    const time_t t = time(nullptr);
    tm lt;
    localtime_r(&t, &lt);
    strftime(buf, sizeof buf, f, &lt);
    return buf;
}

std::string pct(float v) { return std::to_string(int(v * 100 + 0.5f)) + "%"; }

enum Id { kWsBase = 100, kMic = 1, kPerf, kQuick, kMedia };
} // namespace

Bar::Bar(Output* o) : LayerSurface(barConfig(o)), out_(o) { wsX_.ms = 350; }

void Bar::toggleMedia(float) {
    if (media_ && media_->isOpen()) {
        media_->close();
        return;
    }
    // Same spot as end4: the card's right edge sits just left of the screen centre.
    const int left = width() / 2 - 90 - MediaPopout::kW;
    if (!media_) {
        media_ = std::make_unique<MediaPopout>(out_, std::max(0, left));
        media_->onHover = [this](bool in) { hoverMedia(overMedia_, in); };
    }
    media_->open();
    redraw();
}

// Opens after a short hover; closes shortly after the pointer leaves both
// the bar item and the card, so moving between them doesn't flicker.
void Bar::hoverMedia(bool inBar, bool inPopout) {
    overMedia_ = inBar, overPopout_ = inPopout;
    // Like end4, there's nothing to show when no player has a track.
    const bool want = (inBar && dbus::media().present) || inPopout;
    const bool open = media_ && media_->isOpen();
    if (mediaTimer_) Loop::get().cancelTimer(mediaTimer_), mediaTimer_ = 0;
    if (want == open) return;
    mediaTimer_ = Loop::get().addTimer(want ? 150 : 300, false, [this, want] {
        mediaTimer_ = 0;
        if (want) toggleMedia(0);
        else if (media_) media_->close(), redraw();
    });
}
Bar::~Bar() { setInhibit(false); }

void Bar::setInhibit(bool on) {
    auto* mgr = App::get().idleInhibit();
    if (on && !inhibitor_ && mgr && surface_) inhibitor_ = zwp_idle_inhibit_manager_v1_create_inhibitor(mgr, surface_);
    if (!on && inhibitor_) zwp_idle_inhibitor_v1_destroy(inhibitor_), inhibitor_ = nullptr;
    if (surface_) wl_surface_commit(surface_);
}

void Bar::paint(Painter& p) {
    const auto& th = Theme::get();
    const float w = float(width());
    hits_.clear();
    p.clear({0, 0, 0, 0});

    // frame + fake rounded screen corners under it
    const Color layer0 = th.background.alpha(0.89f);
    p.rect(0, 0, w, kHeight, 0, layer0);
    p.cornerFill(0, kHeight, kCorner, 0, layer0);
    p.cornerFill(w - kCorner, kHeight, kCorner, 1, layer0);

    const Color inactive = th.onSurfaceVariant;
    const Color layer1 = th.surfaceContainerLow;
    const Color layer2 = th.surfaceContainerHigh;
    const auto& hs = hypr::state();
    const auto& st = sys::stats();
    const auto& media = dbus::media();

    // ---- centre groups ----
    const float g1w = 360, wsW = 10 * 26 + 10, g3w = 360, gap = 4;
    const float total = g1w + gap + wsW + gap + g3w;
    const float gx = std::floor((w - total) / 2);
    const float gy = 4, gh = 32, cy = 20;

    // group 1: resources + media
    p.rect(gx, gy, g1w, gh, 12, layer1);
    float x = gx + 10;
    const TextStyle val{Font::Sans, 15, 500, th.onSurface};
    auto drawGauge = [&](float v, const char* icon, const std::string& label) {
        kit::gauge(p, x + 13, cy, 26, v, icon, th.onSecondaryContainer, th.secondaryContainer, th.onSecondaryContainer);
        x += 26 + 4;
        const float tw = text::width(label, val);
        text::drawBaseline(p, label, x, cy + text::capHeight(val) / 2, val);
        x += tw + 12;
    };
    drawGauge(st.ram, "memory_alt", pct(st.ram));
    drawGauge(st.cpu, "memory", pct(st.cpu));
    drawGauge(std::min(st.tempC / 100.f, 1.f), "device_thermostat", std::to_string(int(st.tempC + 0.5f)) + "°");
    {
        const float prog = media.lengthUs > 0 ? float(media.positionUs) / float(media.lengthUs) : 0;
        kit::gauge(p, x + 13, cy, 26, media.present ? prog : 0, media.playing ? "music_note" : "pause",
                   th.onSecondaryContainer, th.secondaryContainer, th.onSecondaryContainer);
        const float mx = x;
        x += 26 + 6;
        std::string label = media.present ? media.title : "No media";
        if (media.present && !media.artist.empty()) label += " • " + media.artist;
        TextStyle ms = val;
        if (!media.present) ms.color = inactive;
        const float maxW = gx + g1w - 10 - x;
        text::drawBaseline(p, text::elide(label, ms, maxW), x, cy + text::capHeight(ms) / 2, ms);
        const float center = gx + g1w / 2;
        mediaCenter_ = center;
        hits_.add(kMedia, mx, gy, gx + g1w - mx, gh, [] { dbus::mediaPlayPause(); });
        if (media_ && media_->isOpen()) p.rect(mx - 4, gy + 2, gx + g1w - mx, gh - 4, 10, th.onSurface.alpha(0.06f));
        else if (hits_.hovered == kMedia) p.rect(mx - 4, gy + 2, gx + g1w - mx, gh - 4, 10, th.onSurface.alpha(0.05f));
    }

    // group 2: workspaces
    const float wx = gx + g1w + gap;
    p.rect(wx, gy, wsW, gh, 12, layer1);
    const int base = hs.active > 0 ? ((hs.active - 1) / 10) * 10 : 0;
    const float ix = wx + 5;
    for (int i = 0; i < 10; ++i) {
        if (!hs.occupied(base + i + 1)) continue;
        int j = i;
        while (j + 1 < 10 && hs.occupied(base + j + 2)) ++j;
        p.rect(ix + i * 26, cy - 13, (j - i + 1) * 26, 26, 13, th.secondaryContainer.alpha(0.6f));
        i = j;
    }
    const int activeIdx = hs.active - base - 1;
    if (!wsInit_ && hs.active > 0) wsX_.snap(float(activeIdx)), wsInit_ = true;
    wsX_.set(float(activeIdx));
    // Each occupied workspace shows the icon of its biggest window (end4 style).
    const float iconPx = 18;
    auto iconFor = [&](int id) -> const Texture* {
        for (auto& w : hs.workspaces)
            if (w.id == id && !w.mainClass.empty()) {
                const Texture& t = icons::forClass(w.mainClass, int(iconPx * scale_ * 2));
                return t ? &t : nullptr;
            }
        return nullptr;
    };
    for (int i = 0; i < 10; ++i) {
        const float cx = ix + i * 26 + 13;
        const int id = base + i + 1;
        const bool occ = hs.occupied(id);
        if (id != hs.active) {
            if (const Texture* t = occ ? iconFor(id) : nullptr)
                p.image(*t, cx - iconPx / 2, cy - iconPx / 2, iconPx, iconPx, 0, 1, false);
            else
                p.circle(cx, cy, 2.5f, occ ? th.onSecondaryContainer : inactive.alpha(0.6f));
        }
        hits_.add(kWsBase + i, ix + i * 26, 0, 26, kHeight, [id] { hypr::focusWorkspace(id); });
    }
    if (activeIdx >= 0 && activeIdx < 10) {
        const float ax = ix + wsX_.value() * 26 + 13;
        p.circle(ax, cy, 11, th.primary);
        const float ac = ix + activeIdx * 26 + 13;
        if (const Texture* t = iconFor(hs.active)) {
            const float s2 = 16;
            p.image(*t, ac - s2 / 2, cy - s2 / 2, s2, s2, 0, 1, false);
        } else {
            const TextStyle num{Font::Sans, 13, 700, th.onPrimary};
            const std::string n = std::to_string(hs.active);
            text::drawBaseline(p, n, ax - text::width(n, num) / 2, cy + text::capHeight(num) / 2, num);
        }
    }
    animate(wsX_.running());

    // group 3: clock + toggles + battery
    const float cx3 = wx + wsW + gap;
    p.rect(cx3, gy, g3w, gh, 12, layer1);
    x = cx3 + 12;
    const TextStyle clock{Font::Sans, 17, 600, th.onSurface};
    std::string t = fmtTime("%-I:%M %P");
    x += text::drawBaseline(p, t, x, cy + text::capHeight(clock) / 2, clock) + 8;
    x += text::drawBaseline(p, "•", x, cy + text::capHeight(val) / 2, TextStyle{Font::Sans, 15, 500, inactive}) + 8;
    text::drawBaseline(p, fmtTime("%a, %d/%m"), x, cy + text::capHeight(val) / 2, val);

    float rx = cx3 + g3w - 10;
    {
        const std::string b = st.battery >= 0 ? std::to_string(st.battery) + "%" : "AC";
        const float bw = text::width(b, val);
        rx -= bw;
        text::drawBaseline(p, b, rx, cy + text::capHeight(val) / 2, val);
        rx -= 4 + 26;
        const bool low = st.battery >= 0 && st.battery <= 20 && !st.charging;
        kit::gauge(p, rx + 13, cy, 26, st.battery >= 0 ? st.battery / 100.f : 1.f, st.charging ? "bolt" : "battery_full",
                   low ? th.error : th.onSecondaryContainer, th.secondaryContainer,
                   low ? th.error : th.onSecondaryContainer);
        rx -= 10;
    }
    auto button = [&](int id, const std::string& icon, std::function<void()> fn) {
        rx -= 26;
        const bool hov = hits_.hovered == id;
        p.circle(rx + 13, cy, 13, hov ? layer2.mix(th.onSurface, 0.08f) : layer2);
        text::icon(p, icon, rx + 13, cy, 16, th.onSurface, 0, 500);
        hits_.add(id, rx, gy, 26, gh, std::move(fn));
        rx -= 6;
    };
    const std::string prof = dbus::powerProfile();
    button(kPerf, prof == "performance" ? "local_fire_department" : prof == "power-saver" ? "energy_savings_leaf" : "airwave",
           [prof] {
               dbus::setPowerProfile(prof == "balanced" ? "performance" : prof == "performance" ? "power-saver" : "balanced");
           });
    const bool muted = toggles::state().micMuted;
    button(kMic, muted ? "mic_off" : "mic", [muted] { toggles::setMicMuted(!muted); });

    // ---- right side ----
    float r = w - 23;
    {
        const auto& net = dbus::network();
        const auto& bt = dbus::bluetooth();
        const std::string wifi = !net.connected ? (net.wifiEnabled ? "signal_wifi_0_bar" : "signal_wifi_off")
                                 : net.wireless ? "wifi" : "lan";
        const std::string bti = !bt.powered ? "bluetooth_disabled" : bt.device.empty() ? "bluetooth" : "bluetooth_connected";
        const float bw = 10 + 19 + 15 + 19 + 10;
        r -= bw;
        if (hits_.hovered == kQuick || hits_.hovered == kQuick + 10) p.rect(r, gy, bw, gh, 16, th.onSurface.alpha(0.08f));
        text::icon(p, wifi, r + 10 + 9.5f, cy, 19, th.onSurface, 0, 500);
        text::icon(p, bti, r + 10 + 19 + 15 + 9.5f, cy, 19, th.onSurface, 0, 500);
        // Left click flips the radio; right click opens its list in the panel.
        hits_.add(kQuick, r, 0, bw / 2, kHeight, [] { dbus::setWifi(!dbus::network().wifiEnabled); });
        hits_.add(kQuick + 10, r + bw / 2, 0, bw / 2, kHeight, [] { dbus::setBluetooth(!dbus::bluetooth().powered); });
        r -= 12;
    }
    if (const auto& wn = weather::now(); wn.valid) {
        const float tw = text::width(wn.temp, val);
        r -= tw;
        text::drawBaseline(p, wn.temp, r, cy + text::capHeight(val) / 2, val);
        r -= 4 + 18;
        text::icon(p, wn.icon, r + 9, cy, 18, th.onSurface, 0, 500);
        r -= 12;
    }

    // ---- left: active window ----
    {
        const float lx = 23, maxW = std::min(gx, r) - lx - 16;
        const TextStyle cls{Font::Sans, 12, 500, inactive};
        const TextStyle title{Font::Sans, 15, 500, th.onSurface};
        std::string c = hs.windowClass.empty() ? "Desktop" : hs.windowClass;
        std::string tt = hs.windowTitle.empty() ? "Workspace " + std::to_string(hs.active) : hs.windowTitle;
        if (maxW > 20) {
            text::draw(p, text::elide(c, cls, maxW), lx, 4, cls);
            text::draw(p, text::elide(tt, title, maxW), lx, 18, title);
        }
    }
}

void Bar::pointerMotion(double x, double y) {
    mx_ = x;
    if (hits_.move(x, y)) redraw();
    const bool over = hits_.hovered == kMedia;
    if (over != overMedia_) hoverMedia(over, overPopout_);
}
void Bar::pointerLeave() {
    if (hits_.move(-1, -1)) redraw();
    if (overMedia_) hoverMedia(false, overPopout_);
}
void Bar::pointerButton(uint32_t button, bool pressed) {
    if (!pressed) return;
    const auto& a = App::get();
    if (button == BTN_LEFT) hits_.click(a.px, a.py);
    else if (button == BTN_MIDDLE) dbus::mediaPlayPause();
    if (button != BTN_RIGHT) return;
    if (hits_.hovered == kMedia) dbus::mediaNext();
    else if (hits_.hovered == kQuick) shell::openPanelSheet(2);
    else if (hits_.hovered == kQuick + 10) shell::openPanelSheet(3);
    else shell::togglePanel();
}
void Bar::scroll(double dy) {
    const bool up = dy < 0;
    if (mx_ < width() / 2.0) backlight::change(up ? 5 : -5);
    else audio::change(up ? 2 : -2);
}

// ---------------- corners ----------------
Corner::Corner(Output* o, bool right)
    : LayerSurface([&] {
          LayerConfig c;
          c.layer = ZWLR_LAYER_SHELL_V1_LAYER_TOP;
          c.anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                     (right ? ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT : ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
          c.width = c.height = Bar::kCorner;
          c.exclusive = -1;
          c.ns = "myshell-corner";
          c.output = o;
          c.inputPassthrough = true;
          return c;
      }()),
      right_(right) {}

void Corner::paint(Painter& p) {
    p.clear({0, 0, 0, 0});
    p.cornerFill(0, 0, Bar::kCorner, right_ ? 2 : 3, {0, 0, 0, 1});
}

// ---------------- wallpaper ----------------
Wallpaper::Wallpaper(Output* o)
    : LayerSurface([&] {
          LayerConfig c;
          c.layer = ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND;
          c.anchor = 15;
          c.exclusive = -1;
          c.ns = "myshell-wallpaper";
          c.output = o;
          c.inputPassthrough = true;
          return c;
      }()),
      out_(o) {}

void Wallpaper::reload() {
    freeTexture(old_);
    old_ = tex_;
    tex_ = {};
    fade_.ms = 700;
    fade_.snap(0);
    fade_.set(1);
    redraw();
}

void Wallpaper::paint(Painter& p) {
    if (!tex_) {
        const int side = out_ ? std::max(out_->width, out_->height) : 0;
        tex_ = loadImage(Config::get().wallpaper, side);
        if (old_) fade_.snap(0), fade_.set(1); // start the fade after the (slow) decode
    }
    p.clear(Theme::get().background);
    const float w = float(width()), h = float(height());
    if (old_ && fade_.running()) {
        p.image(old_, 0, 0, w, h, 0, 1, true);
        p.image(tex_, 0, 0, w, h, 0, fade_.value(), true);
        animate(true);
        return;
    }
    if (old_) freeTexture(old_);
    animate(false);
    p.image(tex_, 0, 0, w, h, 0, 1, true);
}

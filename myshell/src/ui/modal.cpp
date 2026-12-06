#include "modal.hpp"

#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include "../core/loop.hpp"
#include "../wl/layer-shell.hpp"

Modal::Modal(Output* o, const char* ns)
    : LayerSurface([&] {
          LayerConfig c;
          c.layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
          c.anchor = 15;
          c.exclusive = -1;
          c.keyboard = 1;
          c.ns = ns;
          c.output = o;
          return c;
      }()) {}

void Modal::open() {
    closing_ = false;
    if (!visible()) {
        fade_.snap(0);
        show();
    }
    onOpen();
    fade_.ms = 380;
    zoomAmp_ = 0.08f;
    fade_.set(1);
    redraw();
}

void Modal::close() {
    if (!visible() || closing_) return;
    closing_ = true;
    fade_.ms = 180;
    zoomAmp_ = 0.04f;
    fade_.set(0);
    redraw();
}

void Modal::paint(Painter& p) {
    const float w = float(width()), h = float(height());
    fade_v_ = fade_.value();
    p.clear({0, 0, 0, 0});
    if (closing_ && !fade_.running()) {
        Loop::get().defer([this] { if (closing_) hide(); });
        return;
    }
    hits_.clear();
    p.rect(0, 0, w, h, 0, Color{0, 0, 0, 0.45f * fade_v_});
    const float zoom = 1 + zoomAmp_ * (1 - fade_v_);
    p.transform(zoom, w / 2 * (1 - zoom), h / 2 * (1 - zoom));
    cardSize(w, h, cw_, ch_);
    cx_ = std::round((w - cw_) / 2), cy_ = std::round((h - ch_) / 2);
    const auto& th = Theme::get();
    p.rect(cx_, cy_, cw_, ch_, 32, col(th.surfaceContainerLow.alpha(0.94f)));
    busy_ = false;
    paintCard(p, cx_, cy_, cw_, ch_);
    animate(fade_.running() || busy_);
}

void Modal::pointerMotion(double x, double y) {
    if (hits_.move(x, y)) redraw();
}
void Modal::pointerLeave() {
    if (hits_.move(-1, -1)) redraw();
}
void Modal::pointerButton(uint32_t button, bool pressed) {
    if (!pressed || closing_) return;
    const auto& a = App::get();
    if (button == BTN_RIGHT) {
        close();
        return;
    }
    if (button != BTN_LEFT) return;
    const bool inside = a.px >= cx_ && a.px < cx_ + cw_ && a.py >= cy_ && a.py < cy_ + ch_;
    if (!hits_.click(a.px, a.py) && !inside) close();
    redraw();
}

void Modal::key(xkb_keysym_t sym, const std::string& utf8, uint32_t mods) {
    if (closing_) return;
    if (onKey(sym, utf8, mods)) {
        redraw();
        return;
    }
    if (sym == XKB_KEY_Escape || sym == XKB_KEY_q) close();
}

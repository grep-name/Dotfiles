#include "osd.hpp"

#include <cmath>

#include "../core/loop.hpp"
#include "../wl/layer-shell.hpp"

namespace {
constexpr float kCardW = 180, kCardH = 48, kMargin = 10;
}

Osd::Osd(Output* o)
    : LayerSurface([&] {
          LayerConfig c;
          c.layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
          c.anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
          c.width = int(kCardW + 2 * kMargin);
          c.height = int(kCardH + 2 * kMargin);
          c.exclusive = -1;
          c.margin[0] = 40; // just under the bar
          c.ns = "myshell-osd";
          c.output = o;
          c.inputPassthrough = true;
          return c;
      }()) {
    value_.ms = 180;
    appear_.ms = 220;
}

void Osd::showValue(const std::string& icon, const std::string& name, float value) {
    icon_ = icon, name_ = name;
    if (!visible() || leaving_) {
        if (!visible()) {
            appear_.snap(0);
            value_.snap(value);
            show();
        }
        leaving_ = false;
        appear_.ms = 220;
        appear_.set(1);
    }
    value_.set(value);
    if (timer_) Loop::get().cancelTimer(timer_);
    timer_ = Loop::get().addTimer(1000, false, [this] {
        timer_ = 0;
        leaving_ = true;
        appear_.ms = 200;
        appear_.set(0);
        redraw();
    });
    redraw();
}

void Osd::paint(Painter& p) {
    const auto& th = Theme::get();
    p.clear({0, 0, 0, 0});
    const float a = appear_.value();
    if (leaving_ && !appear_.running()) {
        leaving_ = false;
        Loop::get().defer([this] { if (!timer_ && appear_.value() <= 0.001f) hide(); });
        return;
    }
    animate(appear_.running() || value_.running());
    auto C = [a](Color c) { return c.alpha(a); };
    const float x = kMargin, y = kMargin - (1 - a) * 12;
    // soft shadow, then the pill
    p.rect(x - 2, y + 1, kCardW + 4, kCardH + 4, kCardH / 2 + 2, Color{0, 0, 0, 0.18f * a});
    p.rect(x, y, kCardW, kCardH, kCardH / 2, C(th.background));
    text::icon(p, icon_, x + 10 + 15, y + kCardH / 2, 30, C(th.onSurface), 0, 400);

    const float v = std::clamp(value_.value(), 0.f, 1.f);
    const float cx = x + 50, cw = kCardW - 50 - 20;
    const TextStyle st{Font::Sans, 15, 500, C(th.onSurface)};
    const float barH = 4;
    const float colTop = y + (kCardH - (18 + 5 + barH)) / 2;
    const float base = colTop + 14;
    text::drawBaseline(p, name_, cx + barH / 2, base, st);
    const std::string num = std::to_string(int(std::lround(value_.to * 100)));
    text::drawBaseline(p, num, cx + cw - barH / 2 - text::width(num, st), base, st);
    // M3 linear progress: filled part, a gap, the track, and a stop dot
    const float by = colTop + 18 + 5;
    const float fill = cw * v;
    if (fill > 0) p.rect(cx, by, std::max(barH, fill), barH, barH / 2, C(th.primary));
    if (fill + 4 + barH < cw) {
        p.rect(cx + fill + 4, by, cw - fill - 4, barH, barH / 2, C(th.secondaryContainer));
        p.circle(cx + cw - barH / 2, by + barH / 2, barH / 2 * 0.8f, C(th.primary));
    }
}
